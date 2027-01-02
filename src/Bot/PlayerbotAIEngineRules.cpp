/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The engine rule's ask (EngineRules.h, combat-foundation CF9e): its facts from the core's own references, its step
// and what steps 1 to 6 do
#include <algorithm>
#include <variant>
#include <vector>

#include "AiObjectContext.h"
#include "AttackAction.h"
#include "Awareness.h"
#include "BotEvents.h"
#include "BotMotion.h"
#include "CastBreakRules.h"
#include "ChooseTargetActions.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "Creature.h"
#include "EngineRules.h"
#include "GameTime.h"
#include "ItemUse.h"
#include "Map.h"
#include "MotionMaster.h"
#include "NewRpgInfo.h"
#include "PartyMemberToHeal.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "QuestUseExecRules.h"
#include "RouteRules.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "UpkeepNeedRules.h"
#include "WaitForAttackStrategy.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
constexpr uint32 HEARTHSTONE_SPELL = 8690;  // the stone's spell
constexpr float HIDE_WALK_YARDS = 14.0f;    // to a place out of a shooter's sight: 2 s under its fire, and 2 s find it

// A cast that takes the bot away: the hearthstone and the route planner's class teleports (KG.2)
bool IsWayOut(uint32 spellId)
{
    return spellId == HEARTHSTONE_SPELL ||
           std::ranges::any_of(TravelRoute::CLASS_TELEPORTS,
                               [spellId](TravelRoute::ClassTeleportSpell const& t) { return t.spell == spellId; });
}

// A bot this hurt heals before it walks up to a shooter (EngineRules::AnswersShooter): from here on the tables' own
// heals are due. Not MediumHealth: a healer whose instant heals only make up for the shots would stand under them for
// good. Above it the walk, a few seconds, delays only a healer's heals with a cast time
bool HealsFirst(Player const* bot) { return bot->GetHealthPct() < sPlayerbotAIConfig.LowHealth; }

// A hold's channel (step 3, channel): the tests of NewRpgErrandsAction::HoldTameChannel and
// NewRpgDoQuestAction::HoldUseChannel while their channel runs, without their stops (those run in UpdateAI's cast
// wait). Tame Beast's channel holds until the break-off health; the quest use's while its use is pending
bool HoldsChannel(PlayerbotAI* botAI, Player* bot, Spell const* channel)
{
    if (!channel || channel->getState() != SPELL_STATE_CASTING)
        return false;
    bool const breaksOff = UpkeepNeeds::TameBreaksOff(bot->GetHealthPct());
    if (channel->GetSpellInfo()->Id == UpkeepNeeds::SPELL_TAME_BEAST)
        return !breaksOff;
    auto const* data = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return Planner::QuestExec::HoldsUseChannel(data && data->held.usePending && ItemUse::Pending(bot), true, breaksOff);
}

// What holds the bot (step 3), the first that applies
EngineRules::Held HeldOf(PlayerbotAI* botAI, Player* bot, bool holdsChannel)
{
    TestConstraints::Set const constraints = botAI->testConstraints;
    // leaving: a flight under way, the judgement's leave not yet taken, world PvP's leave, constraints flee,
    // nofight, passive
    if (Awareness::Fleeing(botAI) || Awareness::LeaveWaits(botAI) || WorldPvp::LeavesFlee(botAI) ||
        TestConstraints::Flees(constraints) || !TestConstraints::StartsFights(constraints) ||
        !TestConstraints::ActsOnItsOwn(constraints))
        return EngineRules::Held::Leaving;
    // order: a strategy that holds the bot passive, by name (pull's multiplier is named passive and is no order)
    for (BotState const state : {BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT})
        if (botAI->HasStrategy("passive", state) || botAI->HasStrategy("move from group", state))
            return EngineRules::Held::Order;
    // carried: the attack action's own refusals (a taxi flight, a vehicle seat without the attack flag)
    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE ||
        bot->HasUnitState(UNIT_STATE_IN_FLIGHT) || (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true)))
        return EngineRules::Held::Carried;
    return holdsChannel ? EngineRules::Held::Channel : EngineRules::Held::None;
}

// The stall row's victim word (CF.101): whom the creature attacks, seen from the bot
char const* StallVictim(Player* bot, Unit const* victim)
{
    if (!victim)
        return "none";
    if (victim == bot)
        return "bot";
    Player const* player = victim->GetCharmerOrOwnerPlayerOrPlayerItself();
    return player && (player == bot || player->IsInSameRaidWith(bot)) ? "side" : "other";
}

// The night trace (CF.101): the nearest creature on the bot's PvE references and what holds it, in one row per stall
void WriteStall(Player* bot)
{
    Creature* nearest = nullptr;
    float nearestDistance = 0.0f;
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
    {
        Unit* other = ref->GetOther(bot);
        Creature* creature = other ? other->ToCreature() : nullptr;
        if (!creature)
            continue;
        float const distance = bot->GetDistance(creature);
        if (!nearest || distance < nearestDistance)
        {
            nearest = creature;
            nearestDistance = distance;
        }
    }
    if (!nearest)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Engine, "stall", "no_ref", 0.0f, {}, 0);
        return;
    }
    CombatManager const& combat = nearest->GetCombatManager();
    WorldLogFormat::Alternatives const alternatives = {
        {"mark", nearest->GetCannotReachTarget() == bot->GetGUID() ? 1.0f : 0.0f},
        {"entry", nearest->GetThreatMgr().IsThreatenedBy(bot, false) ? 1.0f : 0.0f},
        {"move", static_cast<float>(nearest->GetMotionMaster()->GetCurrentMovementGeneratorType())},
        {"evade", combat.IsInEvadeMode() ? 1.0f : 0.0f},
        {"regen", combat.IsEvadeRegen() ? 1.0f : 0.0f}};
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Engine, "stall", StallVictim(bot, nearest->GetVictim()),
                       nearestDistance, alternatives, nearest->GetEntry());
}
}  // namespace

void PlayerbotAI::DueEngineAsk(uint32 inMs)
{
    uint32 const atMs = getMSTime() + inMs;
    if (!engineAskDue || static_cast<int32>(atMs - engineAskAtMs) < 0)
        engineAskAtMs = atMs;
    engineAskDue = true;
}

// Until combat begins, or while the bot walks up to one that shoots it (awareness-9 BE4b). Its health is read here too:
// the rule asks once in ASK_MS, and a bot hurt since then stops for its heals
bool PlayerbotAI::ChosenNotBegun() const
{
    return !chosenNotBegun.IsEmpty() && currentState == BOT_STATE_COMBAT &&
           (!bot->IsInCombat() || (engineMemory.answers && !HealsFirst(bot)));
}

void PlayerbotAI::NoteWay(ObjectGuid creature, bool noWay)
{
    EngineRules::NoteWay(engineMemory.noWay, creature.GetRawValue(), noWay, getMSTime());
}

void PlayerbotAI::AskEngineRules()
{
    uint32 const nowMs = getMSTime();
    bool const due = engineAskDue && static_cast<int32>(nowMs - engineAskAtMs) >= 0;
    bool const engineInCombat = currentState == BOT_STATE_COMBAT;
    if (!EngineRules::AskNow(due, inCombat || engineInCombat, getMSTimeDiff(engineAskedMs, nowMs), engineInCombat,
                             bot->IsInCombat(), Steering::AwaitedGiveUp(this) != 0))
        return;
    engineAskDue = false;
    if (EngineRules::Rested(engineAskedMs, nowMs))
        engineVictim.Clear();
    engineVictimFallMs =
        EngineRules::StillSince(engineVictimFallMs, engineAskedMs, nowMs, BotMotion::StoreOf(*this).breath.holding);
    engineAskedMs = nowMs;
    if (!bot->IsAlive())
    {
        engineMemory = EngineRules::Memory{};
        engineVictim.Clear();
        chosenNotBegun.Clear();
        return;
    }

    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_TOTAL, "EngineRules ask", nullptr) : nullptr;

    // The attackers: on the bot's PvE references, alive, not in their evade state, not a player's, striking the bot or
    // a unit it owns (a victimless creature is none); each judged by the predicate, then the reach mark on its victim
    // (CF.101, KD.1: left after 5 s, before the core's clock ends such a reference), then the rule's own tests
    EngineRules::Facts facts;
    std::vector<Creature*> units;
    ObjectGuid const own = bot->GetGUID();
    std::uint64_t const gameMs = static_cast<std::uint64_t>(GameTime::GetGameTimeMS().count());
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
    {
        Unit* other = ref->GetOther(bot);
        Creature* creature = other ? other->ToCreature() : nullptr;
        if (!creature || !creature->IsAlive() || creature->IsInEvadeMode() ||
            creature->GetCharmerOrOwnerPlayerOrPlayerItself())
            continue;
        Unit const* victim = creature->GetVictim();
        if (!victim || (victim != bot && victim->GetCharmerOrOwnerGUID() != own))
            continue;
        float const distance = bot->GetDistance(creature);
        // The mark may be stale: beside the bot and in sight the creature reaches it (awareness-9 BE8)
        bool const marked = creature->GetCannotReachTarget() == victim->GetGUID();
        bool const inMelee =
            marked &&
            EngineRules::InMeleeYards({bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                      {creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ()},
                                      bot->GetMeleeRange(creature));
        bool const reachesVictim =
            EngineRules::ReachesVictim(marked, inMelee, inMelee && bot->IsWithinLOSInMap(creature));
        EngineRules::Refusal refusal = CombatTarget::Refusal(bot, creature);
        // The predicate tested line of sight (AttackersValue::IsValidTarget): a unit it accepts is in sight
        if (refusal == EngineRules::Refusal::None)
            refusal = EngineRules::Judge(refusal, reachesVictim, bot->IsValidAttackTarget(creature), true,
                                         distance <= sPlayerbotAIConfig.SightDistance);
        EngineRules::Attacker attacker;
        attacker.refusal = refusal;
        attacker.distance = distance;
        attacker.height = creature->GetPositionZ() - bot->GetPositionZ();
        attacker.strikes = reachesVictim;
        if (refusal == EngineRules::Refusal::Dropped)
        {
            if (std::optional<std::uint64_t> const lifted = engineDropMarks.LiftedMs(guid.GetRawValue(), gameMs))
                attacker.sinceLiftMs = gameMs - *lifted;
            attacker.aside = engineDropMarks.Aside(guid.GetRawValue(), gameMs);
        }
        facts.attackers.push_back(attacker);
        units.push_back(creature);
    }

    facts.engineInCombat = currentState == BOT_STATE_COMBAT;
    facts.flag = bot->IsInCombat();
    facts.instanced = bot->GetMap()->Instanceable();
    facts.noRetreat = !TestConstraints::Retreats(testConstraints);
    facts.hides = Steering::Hides(this);
    facts.unseen = facts.hides && Steering::StaysHidden(this);
    facts.there = facts.hides && Steering::AtHide(this);

    // The running cast: a cast in its cast time, else a channel
    Spell* generic = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    Spell* channel = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    CurrentSpellTypes container = CURRENT_GENERIC_SPELL;
    Spell* cast = nullptr;
    if (generic && generic->getState() == SPELL_STATE_PREPARING)
    {
        cast = generic;
        facts.cast.state = EngineRules::CastState::Preparing;
    }
    else if (channel && channel->getState() == SPELL_STATE_CASTING)
    {
        cast = channel;
        container = CURRENT_CHANNELED_SPELL;
        facts.cast.state = EngineRules::CastState::Running;
    }
    if (cast)
        facts.cast.msLeft = static_cast<std::uint32_t>(std::max(0, cast->GetCastTimeRemaining()));
    // A heal in preparation runs on (CF.286), and so does a way out (KG.2)
    facts.cast.heal = cast && cast == generic && PartyMemberToHeal::Heals(generic->GetSpellInfo());
    facts.cast.wayOut = cast && cast == generic && IsWayOut(generic->GetSpellInfo()->Id);
    bool const holdsChannel = HoldsChannel(this, bot, channel);
    facts.cast.hold = holdsChannel && cast == channel;
    facts.held = HeldOf(this, bot, holdsChannel);

    // The measured unit (CF.101): the victim, or in combat without one the engine's target if a creature; its health at
    // its pick and when it last fell (I4's fight in progress, step 6)
    Unit* victim = bot->GetVictim();
    Unit* target =
        victim || !facts.engineInCombat ? nullptr : aiObjectContext->GetValue<Unit*>("current target")->Get();
    bool const targetCreature = target && target->IsCreature() && target->IsAlive();
    EngineRules::Measure const measure = EngineRules::Measured(facts.engineInCombat, victim, targetCreature);
    if (measure == EngineRules::Measure::Target)
        victim = target;
    if (!victim)
        engineVictim.Clear();
    else
    {
        bool const picked = victim->GetGUID() != engineVictim;
        bool const fell = !picked && victim->GetHealth() < engineVictimHealth;
        engineMemory.victimFell = fell || (engineMemory.victimFell && !picked);
        if (picked || fell)
        {
            engineVictim = victim->GetGUID();
            engineVictimFallMs = nowMs;
        }
        engineVictimHealth = victim->GetHealth();
        facts.victim = true;
        facts.victimCreature = victim->IsCreature() && !victim->GetCharmerOrOwnerPlayerOrPlayerItself();
        facts.victimMarked = victim->IsCreature() && victim->ToCreature()->IsEvadingAttacks();
        facts.victimStillMs = getMSTimeDiff(engineVictimFallMs, nowMs);
        // A long approach is no fight that fails to begin: its clock starts within the spell reach
        bool const toldToWait = WaitForAttackStrategy::ShouldWait(this);
        bool const holdPending = Awareness::HoldPending(this);
        facts.waits = toldToWait || holdPending;
        engineReadyMs = EngineRules::ReadySince(engineReadyMs, nowMs, toldToWait,
                                                bot->IsWithinCombatRange(victim, GetRange("spell")), holdPending);
        facts.readyMs = getMSTimeDiff(engineReadyMs, nowMs);
        facts.pulls = Steering::Pulls(this);
        facts.victimFell = engineMemory.victimFell;
        facts.victimFought = engineMemory.victimFell || victim->GetVictim();
        facts.wayClosed = Steering::WayClosed(this, victim->GetGUID().GetRawValue());
        facts.noWayMs = EngineRules::NoWayMs(engineMemory.noWay, victim->GetGUID().GetRawValue(), nowMs);
        for (std::size_t i = 0; i < units.size(); ++i)
        {
            facts.attackers[i].measured = units[i] == victim;
            facts.attackers[i].noWay = facts.attackers[i].measured && facts.noWayMs >= EngineRules::NO_WAY_MS;
        }
        facts.walkBlocked = Steering::AttackBlocked(this, victim->GetGUID().GetRawValue());
        facts.stealthed = bot->HasStealthAura();
        // awareness-8 BA3: who shoots the bot, and who fights it in melee, is asked only before a closed way
        facts.melee = facts.victimCreature && (facts.wayClosed || facts.noWayMs >= EngineRules::NO_WAY_MS) &&
                      TestConstraints::AnswersShot(testConstraints) && IsMelee(bot);
        if (facts.melee)
        {
            facts.victimShoots = victim->GetVictim() == bot && Awareness::CastingOf(victim->ToCreature()).casts;
            for (std::size_t i = 0; facts.victimShoots && i < units.size(); ++i)
                facts.attackers[i].inReach = bot->IsWithinMeleeRange(units[i]) ||
                                             (facts.attackers[i].strikes && !Awareness::CastingOf(units[i]).casts);
        }
    }
    // awareness-9 BE4b: who is near a bot that fights from afar, and its health, are asked only before a shooter it did
    // no harm to
    std::uint64_t const measured = victim ? victim->GetGUID().GetRawValue() : 0;
    if (facts.victimCreature && facts.flag && !facts.melee &&
        (facts.victimStillMs >= EngineRules::UNANSWERED_MS || engineMemory.shooter == measured) &&
        TestConstraints::AnswersShot(testConstraints) && !IsMelee(bot))
    {
        facts.victimShoots = victim->GetVictim() == bot && Awareness::CastingOf(victim->ToCreature()).casts;
        facts.alone = facts.victimShoots && GetNearGroupMemberCount(sPlayerbotAIConfig.SightDistance) <= 1;
        facts.hurt = HealsFirst(bot);
        facts.beside = bot->IsWithinMeleeRange(victim);
    }
    engineMemory.answers = EngineRules::AnswersShooter(facts, engineMemory, measured);
    bool const walksUp = engineMemory.answers || EngineRules::ChosenNotBegun(facts);
    chosenNotBegun = walksUp ? victim->GetGUID() : ObjectGuid::Empty;

    // awareness-8 BA3b: a place none of the attackers that shoot sees. The search takes several asks
    Steering::HiddenWish hideFrom{.walk = HIDE_WALK_YARDS};
    if (EngineRules::Seeks(facts, engineMemory, gameMs) && !HasStrategy("stay", BOT_STATE_COMBAT) &&
        !bot->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_CONTROLLED))
    {
        std::size_t count = 0;
        hideFrom.from[count++] = victim->GetGUID().GetRawValue();
        for (std::size_t i = 0; i < units.size() && count < hideFrom.from.size(); ++i)
            if (units[i] != victim && Awareness::CastingOf(units[i]).casts)
                hideFrom.from[count++] = units[i]->GetGUID().GetRawValue();
        Position place;
        Steering::Asked const asked = Steering::HiddenPlace(this, place, hideFrom);
        facts.shelter = asked == Steering::Asked::Found;
        facts.seeks = asked == Steering::Asked::Pending;
        if (facts.seeks)
            DueEngineAsk(BotEvents::ASKING_LOOK_MS);
    }

    EngineRules::Decision const decision = EngineRules::Next(facts, engineMemory, gameMs);
    if (EngineRules::StallDue(facts, engineMemory, gameMs))
        WriteStall(bot);
    // Its own moves and the AI's are refused while it hides, so the hide ends before what follows it
    if (facts.hides && !decision.hides)
        Steering::LeaveHide(this);
    Creature* unit = decision.unit >= 0 ? units[decision.unit] : nullptr;
    // The row's reference: the unit, or the measured unit for a drop (read before the drop lets it go)
    uint32 const ref =
        unit ? unit->GetEntry() : (decision.unit == EngineRules::VICTIM && victim ? victim->GetEntry() : 0);
    // Read before an interrupt lets the spell go
    uint32 const spellId = cast ? cast->GetSpellInfo()->Id : 0;
    bool row = decision.row;
    bool enteredByBreak = false;
    bool took = false;
    // The measured unit is let go: the drop-target action when it is the engine's target, else the bot only stops
    // attacking. It ends the master's order on the unit (CF.88)
    auto const letGo = [&]
    {
        ObjectGuid const ordered = aiObjectContext->GetValue<ObjectGuid>("ordered target")->Get();
        if (ordered && !EngineRules::OrderAfterDrop(ordered.GetRawValue(), victim->GetGUID().GetRawValue()))
            aiObjectContext->GetValue<ObjectGuid>("ordered target")->Set(ObjectGuid::Empty);
        if (aiObjectContext->GetValue<Unit*>("current target")->Get() == victim)
        {
            DropTargetAction drop(this);
            drop.Execute(Event());
        }
        else
            bot->AttackStop();
    };
    switch (decision.act)
    {
        case EngineRules::Act::Interrupt:
            CombatRecord::StopOwnCast(bot, cast,
                                      decision.step == EngineRules::Step::StuckCast ? CastBreak::Reason::Stuck
                                                                                    : CastBreak::Reason::NonCombatCast);
            if (decision.enter)
            {
                // The same ask enters the fight (KG.3). A refusal writes no enter row; the next ask tries again
                AttackAction attack(this, "attack");
                enteredByBreak = attack.EnterFight(unit);
            }
            break;
        case EngineRules::Act::Enter:
        {
            // A refusal of the attack action writes no row; the next ask tries again
            AttackAction attack(this, "attack");
            row = row && attack.EnterFight(unit);
            break;
        }
        case EngineRules::Act::Leave:
            // Remembered first (KE2e), so no pick chooses it again while neither moves
            if (unit && decision.refusal == EngineRules::Refusal::Unreachable)
                CombatTarget::LeaveUnreached(this, unit, "leave");
            took = Awareness::TakeFlight(this, Awareness::FlightCause::Unfightable);
            // One that follows the bot onto open ground is fought there: its mark ends when it alone attacks. One the
            // bot hid from has its mark
            if (took && decision.step == EngineRules::Step::Shot && !unit)
                engineDropMarks.SetAside(victim->GetGUID().GetRawValue(), gameMs);
            break;
        case EngineRules::Act::Switch:
        {
            // A refusal of the attack action writes no row; the next ask tries again
            AttackAction attack(this, "attack");
            took = attack.EnterFight(unit);
            row = row && took;
            if (took)
                engineDropMarks.SetAside(victim->GetGUID().GetRawValue(), gameMs);
            break;
        }
        case EngineRules::Act::Hide:
            took = Steering::GoHide(this, hideFrom);
            if (!took)
                break;
            for (std::uint64_t const shooter : hideFrom.from)
                if (shooter)
                    engineDropMarks.SetAside(shooter, gameMs);
            letGo();
            break;
        case EngineRules::Act::Again:
        case EngineRules::Act::StepUp:
        {
            // awareness-8 BA9: the attack takes the unit though a corner hides it; the approach then walks into its
            // sight. A refusal is tried again at the next ask
            if (decision.act == EngineRules::Act::Again)
            {
                if (facts.attackers[decision.unit].aside)
                    engineDropMarks.End(unit->GetGUID().GetRawValue());
                else
                    engineDropMarks.Lift(unit->GetGUID().GetRawValue(), gameMs);
            }
            AttackAction attack(this, "attack");
            took = attack.StepUp(unit);
            break;
        }
        case EngineRules::Act::Drop:
        {
            // Marked first, so no action enters it again while the mark lasts (I5: CombatTarget::PossibleRefusal),
            // then dropped. One that does not fight the bot's side loses the bot by the core's clock; one that attacks
            // again is left by step 5. The unit is the measured one (victim): the bot's victim or the engine's target
            engineDropMarks.Add(victim->GetGUID().GetRawValue(), gameMs);
            letGo();
            break;
        }
        default:
            break;
    }

    if (row)
    {
        char const* reason = EngineRules::Word(decision.refusal);
        float value = static_cast<float>(decision.valueMs) / 1000.0f;
        WorldLogFormat::Alternatives alternatives;
        switch (decision.step)
        {
            case EngineRules::Step::StuckCast:
            case EngineRules::Step::NonCombatCast:
                reason = container == CURRENT_CHANNELED_SPELL ? "channel" : "cast";
                value = static_cast<float>(decision.valueMs);
                alternatives.Add({"spell", static_cast<float>(spellId)});
                break;
            case EngineRules::Step::Held:
                reason = EngineRules::Word(decision.held);
                value = 0.0f;
                break;
            case EngineRules::Step::Enter:
                value = unit ? facts.attackers[decision.unit].distance : 0.0f;
                break;
            case EngineRules::Step::Drop:
                reason = decision.wayClosed ? "way_closed" : "no_progress";
                // which unit (CF.113): 1 the bot's victim, 2 the engine's target the core refuses, 3 one it does not
                alternatives.Add({"measure", measure == EngineRules::Measure::Victim    ? 1.0f
                                             : victim->ToCreature()->IsEvadingAttacks() ? 2.0f
                                                                                        : 3.0f});
                if (facts.noWayMs)
                    alternatives.Add({"no_way", static_cast<float>(facts.noWayMs) / 1000.0f});
                break;
            case EngineRules::Step::Shot:
            {
                // The measured unit; at a hide's end, where the bot has none, the one it hid from
                Unit const* const shooter = victim ? victim : unit;
                reason = "shot";
                alternatives.Add({"shooter", static_cast<float>(shooter->GetEntry())});
                alternatives.Add({"dist", bot->GetDistance(shooter)});
                alternatives.Add({"dz", bot->GetPositionZ() - shooter->GetPositionZ()});
                alternatives.Add({"no_way", static_cast<float>(facts.noWayMs) / 1000.0f});
                alternatives.Add({"took", took ? 1.0f : 0.0f});
                break;
            }
            case EngineRules::Step::NoneFightable:
                // where the bot stands against the attacker it waits on or leaves (CF.113, CF13g's stall trace)
                if (unit)
                {
                    alternatives.Add({"dist", facts.attackers[decision.unit].distance});
                    alternatives.Add({"dz", bot->GetPositionZ() - unit->GetPositionZ()});
                    alternatives.Add({"reach", unit->GetMeleeRange(bot)});
                    alternatives.Add({"combat", facts.engineInCombat ? 1.0f : 0.0f});
                    // a row holds five: whether the attack took the unit says more than the target after it
                    if (decision.act == EngineRules::Act::StepUp || decision.act == EngineRules::Act::Again)
                        alternatives.Add({"took", took ? 1.0f : 0.0f});
                    else
                        alternatives.Add({"target", aiObjectContext->GetValue<Unit*>("current target")->Get() == unit
                                                        ? 1.0f
                                                        : 0.0f});
                }
                break;
            default:
                break;
        }
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Engine, EngineRules::Choice(decision), reason, value,
                           alternatives, ref);
        // The break's enter, its row as step 4's
        if (enteredByBreak)
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Engine, EngineRules::Choice({EngineRules::Step::Enter}),
                EngineRules::Word(EngineRules::Refusal::None), facts.attackers[decision.unit].distance, {}, ref);
        // CF.246 (2) i: a traced bot's wait, its units by the engine's facts and the bot's state
        if (decision.step == EngineRules::Step::NoneFightable && !decision.leave &&
            decision.act == EngineRules::Act::Nothing && CombatRecord::Any() && combatRecord)
        {
            for (std::size_t i = 0; i < units.size(); ++i)
                CombatRecord::WaitUnitRow(this, units[i], EngineRules::Word(facts.attackers[i].refusal),
                                          facts.attackers[i].distance);
            CombatRecord::WaitBotRow(this);
        }
    }

    if (pmo)
        pmo->finish();
}
