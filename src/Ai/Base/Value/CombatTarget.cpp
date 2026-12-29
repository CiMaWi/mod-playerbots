/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatTarget.h"

#include "AttackersValue.h"
#include "BotRpgState.h"
#include "ControlRules.h"
#include "GameTime.h"
#include "GroupClaimsBot.h"
#include "NewRpgSoughtTarget.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"
#include "PvpValues.h"
#include "SearchBound.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "WorldLog.h"
#include "WorldPvp.h"

using EngineRules::Refusal;

namespace
{
// Whether the unit's victim is the bot, a member of its group or a unit one of them controls
bool FightsOurSide(Unit const* unit, Player const* bot)
{
    Unit const* const victim = unit->GetVictim();
    Player const* const side = victim ? victim->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return side && (side == bot || (bot->GetGroup() && bot->GetGroup() == side->GetGroup()));
}
}  // namespace

Refusal CombatTarget::PossibleRefusal(Unit* attacker, Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return Refusal::NoAi;

    // Basic check
    if (!attacker)
        return Refusal::Unavailable;

    // Validity checks
    if (!attacker->IsInWorld())
        return Refusal::Unavailable;

    if (attacker->GetMapId() != bot->GetMapId())
        return Refusal::OtherMap;

    if (!attacker->IsVisible())
        return Refusal::Unseen;

    if (attacker->isDead() || attacker->HasSpiritOfRedemptionAura())
        return Refusal::Dead;

    // Dropped by the engine rule while its mark lasts (step 6, CF9d): a lasting refusal, before the acceptance of a
    // unit the bot is in combat with below, so one still on the bot's references is refused too (I5)
    // The master's order lifts the mark for its unit (CF.88)
    if (Marked(botAI, attacker) && !Ordered(botAI, attacker))
        return Refusal::Dropped;

    // Flag checks
    if (attacker->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NON_ATTACKABLE_2))
        return Refusal::Untargetable;

    if (attacker->HasUnitFlag(UNIT_FLAG_IMMUNE_TO_PC) || attacker->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
        return Refusal::Untargetable;

    // Skip targets that are immune to all damage (e.g., Ice Block, Divine Shield)
    if (attacker->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL) && attacker->IsImmunedToDamage(SPELL_SCHOOL_MASK_MAGIC))
        return Refusal::Immune;

    // Relationship checks
    if (attacker->IsFriendlyTo(bot))
        return Refusal::Friendly;

    // Critter exception; not for the critter a quest holds while its attack starts the fight: a player's attack puts
    // no one in combat until it lands, and the drop in between undid every call (questing-2 QS28)
    if (attacker->GetCreatureType() == CREATURE_TYPE_CRITTER && !attacker->IsInCombat() &&
        !SoughtTarget::Engaging(botAI->rpgInfo, attacker->GetGUID()))
        return Refusal::Critter;

    // Visibility check
    if (!bot->CanSeeOrDetect(attacker))
        return Refusal::Unseen;

    // PvP prohibition checks (skip for duels)
    if ((attacker->GetGUID().IsPlayer() || attacker->GetGUID().IsPet()) &&
        (!bot->duel || bot->duel->Opponent != attacker) &&
        (sPlayerbotAIConfig.IsPvpProhibited(attacker->GetZoneId(), attacker->GetAreaId()) ||
         sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId())))
    {
        // This will stop aggresive pets from starting an attack.
        // This will stop currently attacking pets from continuing their attack.
        // This will first require the bot to change from a combat strat. It will
        // not be reached if the bot only switches targets, including NPC targets.
        for (Unit::ControlSet::const_iterator itr = bot->m_Controlled.begin(); itr != bot->m_Controlled.end(); ++itr)
        {
            Creature* creature = dynamic_cast<Creature*>(*itr);
            if (creature && creature->GetVictim() == attacker)
            {
                creature->AttackStop();
                if (CharmInfo* charmInfo = creature->GetCharmInfo())
                    charmInfo->SetIsCommandAttack(false);
            }
        }

        return Refusal::PvpProhibited;
    }

    // Unflagged player check
    if (attacker->IsPlayer() && !attacker->IsPvP() && !attacker->IsFFAPvP() &&
        (!bot->duel || bot->duel->Opponent != attacker))
        return Refusal::Unflagged;

    // Creature-specific checks
    Creature* c = attacker->ToCreature();
    if (c)
    {
        if (c->IsInEvadeMode())
            return Refusal::Evading;

        bool leaderHasThreat = false;
        if (bot->GetGroup() && botAI->GetMaster())
            leaderHasThreat = attacker->GetThreatMgr().GetThreat(botAI->GetMaster());

        // A player claims a creature by damaging it or landing a hostile spell on it, which is what
        // sets its loot recipient. The below code covers anti-kill-stealing mechanics.
        //
        // (1) Whatever the claim, the bot may attack if it (a) is in a raid/group and has a master
        //     holding nonzero threat on the creature, (b) has, or has a raid/group member that has,
        //     already tapped it, or (c) is already in combat with the creature.
        if (leaderHasThreat || c->isTappedBy(bot) || c->IsInCombatWith(bot))
            return Refusal::None;

        // (2) Nobody has claimed the creature, so ask who it is attacking. If it is not attacking
        //     anything, or if it is attacking (a) something with no player behind it (e.g., a
        //     critter), (b) the bot, (c) the bot's master, or (d) a member of the bot's raid/group,
        //     then the victim is considered to belong to the bot and may be attacked. Clauses (b)
        //     through (d) also include a player's pets, guardians, totems, and charms.
        if (!c->hasLootRecipient())
        {
            Unit* victim = c->GetVictim();
            Player* victimOwner = victim ? victim->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
            if (!victim || !victimOwner || victimOwner == bot || victimOwner == botAI->GetMaster() ||
                (bot->GetGroup() && bot->GetGroup() == victimOwner->GetGroup()))
                return Refusal::None;
        }

        // (3) Last because it is applied automatically only in battlegrounds and arenas: the
        //     "attack tagged" strategy always allows for attacking of creatures.
        return botAI->HasStrategy("attack tagged", BOT_STATE_NON_COMBAT) ? Refusal::None : Refusal::Tapped;
    }

    return Refusal::None;
}

Refusal CombatTarget::ValidRefusal(Unit* attacker, Player* bot)
{
    EngineRules::Refusal const possible = PossibleRefusal(attacker, bot);
    if (possible != Refusal::None)
        return possible;
    return Steering::SeesToAct(bot, attacker) ? Refusal::None : Refusal::LineOfSight;
}

Refusal CombatTarget::Refusal(Player* bot, Unit* target)
{
    if (IsUnavailableCombatTarget(bot, target))
        return Refusal::Unavailable;

    if (target->GetMapId() != bot->GetMapId())
        return Refusal::OtherMap;

    if (target->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE) || target->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) ||
        target->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2))
        return Refusal::Untargetable;

    if (!target->IsVisible())
        return Refusal::Unseen;

    if (!target->IsAlive())
        return Refusal::Dead;

    // only a mind-controlled teammate is off limits
    if (target->IsCharmed() && target->IsPlayer() && target->ToPlayer()->GetTeamId(true) == bot->GetTeamId(true))
        return Refusal::CharmedAlly;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (botAI && RefusedForControl(botAI, target))
        return Refusal::Cc;

    if (target->IsFriendlyTo(bot))
        return Refusal::Friendly;

    return ValidRefusal(target, bot);
}

CombatTarget::Cause CombatTarget::InvalidCause(PlayerbotAI* botAI, Unit* target)
{
    Player* const bot = botAI->GetBot();
    if (IsUnavailableCombatTarget(bot, target))
        return {Clause::Unavailable};

    // A test bot under nofight (TestConstraints) fights no creature: one it held as its target when the constraint
    // came on is dropped, or its combat engine waits on it for good (WR14e: wr-gather bots idle for 20 minutes)
    Player* const side = target->GetCharmerOrOwnerPlayerOrPlayerItself();
    if (!side && !TestConstraints::StartsFights(botAI->testConstraints) && !bot->IsValidAttackTarget(target))
        return {Clause::NoFight};

    // World PvP (WP24): a bot that left its fight by its enthusiasm leaves alone a unit that does not attack it, a
    // player or a player's pet
    if (side && WorldPvp::LeftAlone(botAI, target))
        return {Clause::LeftAlone};

    // No approach is asked over the search bound's range (MovementAction::ReachCombatTo)
    float const distance = bot->GetExactDist2d(target);
    bool const beyondSight = distance > sPlayerbotAIConfig.SightDistance;
    bool const overRange = Acore::CornerPath::OverRange(distance);
    if ((overRange || beyondSight) && !FightsOurSide(target, bot) &&
        (overRange || CombatTarget::LeftBehind(beyondSight, bot->IsInCombatWith(target), Ordered(botAI, target))))
        return {Clause::Range};

    EngineRules::Refusal const refusal = CombatTarget::Refusal(bot, target);
    if (refusal == EngineRules::Refusal::None)
        return {};
    return {Clause::Predicate, refusal};
}

namespace
{
EngineRules::Spot SpotOf(Unit const* unit)
{
    return {unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()};
}

// Whether the unit fights somebody and is not marked as unable to reach him
bool ReachesVictim(Unit const* unit)
{
    Creature const* creature = unit->ToCreature();
    Unit const* victim = unit->GetVictim();
    return victim && !(creature && creature->GetCannotReachTarget() == victim->GetGUID());
}
}  // namespace

bool CombatTarget::Marked(PlayerbotAI* botAI, Unit const* unit)
{
    EngineRules::DropMarks const& marks = botAI->EngineDropMarks();
    if (marks.Empty())
        return false;

    Player* const bot = botAI->GetBot();
    return marks.Holds(
        unit->GetGUID().GetRawValue(), static_cast<uint64>(GameTime::GetGameTimeMS().count()), [bot, unit]
        { return EngineRules::Now{{SpotOf(unit), SpotOf(bot)}, ReachesVictim(unit), bot->IsWithinMeleeRange(unit)}; });
}

void CombatTarget::LeaveUnreached(PlayerbotAI* botAI, Unit* unit, char const* place)
{
    botAI->rpgState->engineDropMarks.AddUnreached(unit->GetGUID().GetRawValue(),
                                                  static_cast<uint64>(GameTime::GetGameTimeMS().count()),
                                                  {SpotOf(unit), SpotOf(botAI->GetBot())});
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Engine, "mark", place,
                       botAI->GetBot()->GetDistance(unit), {}, unit->GetEntry());
}

void CombatTarget::LeaveTooDeep(PlayerbotAI* botAI, Unit* unit)
{
    if (unit->IsCreature() && !botAI->GetBot()->IsFriendlyTo(unit) && !ReachesVictim(unit) && !Marked(botAI, unit))
        LeaveUnreached(botAI, unit, "deep");
}

void CombatTarget::NoteClockEnd(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    auto const& end = bot->GetCombatManager().GetClockEnd();
    // Only in the update the record was made in (Unit::ClearInCombat calls the leave-combat hook again without an edge)
    if (!end || end->Reason != Acore::CombatClock::EndReason::Unreachable ||
        end->GameTimeMs != uint32(GameTime::GetGameTimeMS().count()))
        return;

    // The record names the creature's entry alone: its reach mark, which ended the fight, still names the bot
    auto const ended = [bot, &end](Unit* unit)
    {
        return unit && unit->IsCreature() && unit->GetEntry() == end->Entry &&
               unit->ToCreature()->GetCannotReachTarget() == bot->GetGUID();
    };
    Unit* const held[] = {bot->GetVictim(), botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get(),
                          bot->GetSelectedUnit()};
    for (Unit* unit : held)
    {
        if (ended(unit))
        {
            LeaveUnreached(botAI, unit, "clock");
            return;
        }
    }
    // The flight after the engine's own leave let the target go, and the bot has moved: where it is now counts as well
    std::uint64_t const left = botAI->EngineDropMarks().FirstOf(
        [bot, &ended](std::uint64_t guid) { return ended(ObjectAccessor::GetUnit(*bot, ObjectGuid(guid))); });
    if (left)
    {
        LeaveUnreached(botAI, ObjectAccessor::GetUnit(*bot, ObjectGuid(left)), "clock");
        return;
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Engine, "mark", "unknown", 0.0f, {}, end->Entry);
}

void CombatTarget::LeaveAlone(PlayerbotAI* botAI, Unit* unit, std::uint32_t lastMs)
{
    if (botAI && unit)
        botAI->rpgState->engineDropMarks.Add(unit->GetGUID().GetRawValue(),
                                             static_cast<uint64>(GameTime::GetGameTimeMS().count()), lastMs);
}

void CombatTarget::EndLeaveAlone(PlayerbotAI* botAI, Unit* unit)
{
    if (botAI && unit)
        botAI->rpgState->engineDropMarks.End(unit->GetGUID().GetRawValue());
}

bool CombatTarget::Ordered(PlayerbotAI* botAI, Unit* unit)
{
    ObjectGuid const ordered = botAI->GetAiObjectContext()->GetValue<ObjectGuid>("ordered target")->Get();
    return EngineRules::Exempts(ordered.GetRawValue(), unit->GetGUID().GetRawValue());
}

namespace
{
constexpr uint64 BANISH_MASK = uint64(1) << MECHANIC_BANISH;

void AddControl(CombatTarget::ControlOn& on, Aura const* aura)
{
    if (!aura)
        return;
    int32 const left = aura->GetDuration();
    if (!on.present)
    {
        on.present = true;
        on.leftMs = left;
    }
    else if (on.leftMs >= 0 && (left < 0 || left > on.leftMs))
        on.leftMs = left;
}
}  // namespace

Aura const* CombatTarget::CappedHoldOn(Unit const* unit)
{
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(SPELL_AURA_TRANSFORM))
        if (GroupClaims::CappedHold(effect->GetSpellInfo()))
            return effect->GetBase();
    return nullptr;
}

CombatTarget::ControlOn CombatTarget::ReadControl(Unit* unit)
{
    ControlOn on;
    for (AuraType const type : {SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_CHARM})
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
            AddControl(on, effect->GetBase());
    AddControl(on, CappedHoldOn(unit));
    for (auto const& [spellId, application] : unit->GetAppliedAuras())
    {
        Aura const* aura = application->GetBase();
        SpellInfo const* info = aura->GetSpellInfo();
        if (info->Mechanic == MECHANIC_BANISH || (info->GetAllEffectsMechanicMask() & BANISH_MASK))
            AddControl(on, aura);
    }
    return on;
}

bool CombatTarget::BreakableAura(Unit const* unit)
{
    return unit->HasBreakableByDamageCrowdControlAura() || CappedHoldOn(unit);
}

bool CombatTarget::BreakableControl(PlayerbotAI* botAI, Unit* unit)
{
    // The aura first; the other bots' claims only for a unit without one and a grouped bot (CF.141 (1), I-CC2, I-CC3)
    bool const auraBreakable = BreakableAura(unit);
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    bool const grouped = bot && bot->GetGroup();
    if (!ControlRules::ReadsClaims(auraBreakable, grouped))
        return auraBreakable;
    return ControlRules::ControlledBy(auraBreakable, grouped, GroupClaims::SeenControl(botAI, unit).breaks);
}

bool CombatTarget::RefusedForControl(PlayerbotAI* botAI, Unit* unit)
{
    // The unit's own state first, so a free unit costs no value read
    bool const banished = unit->HasUnitState(UNIT_STATE_ISOLATED);
    bool const breakable = !banished && BreakableControl(botAI, unit);
    if (!banished && !breakable)
        return false;
    bool const freeEnemy = banished || AttackersValue::FreeEnemy(botAI);
    bool const ordered = !banished && Ordered(botAI, unit);
    // CF.154: with no free enemy the unit is still refused while the bot uses the time (a heal to give, a bandage);
    // read only in that branch, once per update
    bool const usesTime = ControlRules::NeedsTimeUse(breakable, banished, freeEnemy, ordered) &&
                          botAI->GetAiObjectContext()->GetValue<bool>("uses time")->Get();
    return EngineRules::RefusedForControl(breakable, banished, freeEnemy || usesTime, ordered);
}

bool CombatTarget::EvadesSpell(Player const* bot, Unit const* unit, SpellInfo const* spellInfo)
{
    Creature const* const creature = unit->ToCreature();
    if (!creature || !creature->IsEvadingAttacks())
        return false;
    if ((spellInfo->IsPositive() || spellInfo->HasEffect(SPELL_EFFECT_DISPEL)) && !bot->IsHostileTo(unit))
        return false;
    return !spellInfo->HasAura(SPELL_AURA_CONTROL_VEHICLE) && !spellInfo->HasAttribute(SPELL_ATTR0_CU_IGNORE_EVADE) &&
           !spellInfo->HasAttribute(SPELL_ATTR1_AURA_STAYS_AFTER_COMBAT);
}
