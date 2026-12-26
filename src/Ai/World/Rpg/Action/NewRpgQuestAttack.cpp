/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The quest executor's target: which creature it holds, its engagement until the attack, and the attack
// itself (the quest status's target or the gather status's)

#include <algorithm>
#include <cmath>
#include <memory>
#include <string_view>
#include <vector>

#include "AttackersValue.h"
#include "Awareness.h"
#include "AwarenessRules.h"
#include "CombatTarget.h"
#include "Creature.h"
#include "GatherPassBy.h"
#include "GoToRules.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "MotionMaster.h"
#include "NewRpgAction.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgQuestCamp.h"
#include "NewRpgSoughtTarget.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpCover.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFieldExec.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

using NewRpgInternal::QUEST_SCAN_YARDS;
using NewRpgInternal::TRACED_ATTACK;

namespace
{
// WT35a: the executor's seek and engagement (adapted from mod-playerbots PR #2632, head d4e5d110; tuning values)
constexpr float QUEST_ENGAGE_YARDS = 30.0f;        // within this and in sight: the attack
constexpr float QUEST_TARGET_MOVED_YARDS = 10.0f;  // a held target that moved this far is walked to anew

// How many of the nearest candidates the pick orders by sight and height before it offers PICK_CANDIDATES
constexpr std::size_t ORDERED_CANDIDATES = AwarenessRules::PICTURE_SIZE;
// Questing-2 QS28: the attack calls per hold that write a row (the night check counts calls per kill)
constexpr uint8 ATTACK_ROWS = 10;

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
    // A transition of the executor: its next step in the same check when this one took no time (questing WQ55)
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ChainOn();
}
}  // namespace

// Ported/adapted from mod-playerbots PR #2632 (head d4e5d110): the targeted attack, of the quest status's target or
// the gather status's (professions WR20c)
Unit* NewRpgAttackQuestTargetAction::GetTarget()
{
    // Awareness AS18c: the creature the walk attacks (Steering::AttackOnWay), named while the walk's call runs
    ObjectGuid const walk(Steering::AttackOnWay(botAI));
    // Economy EC9b: the kill on the way, named while its attack runs
    ObjectGuid const way = GatherPassBy::WayTarget(botAI);
    ObjectGuid const target = !walk.IsEmpty() ? walk : !way.IsEmpty() ? way : SoughtTarget::Held(botAI->rpgInfo);
    if (!target.IsAnyTypeCreature())
        return nullptr;

    return botAI->GetUnit(target);
}

bool NewRpgAttackQuestTargetAction::Execute(Event /*event*/)
{
    verbose = false;
    if (refusesOwnFight && refusesOwnFight(botAI))
        return false;

    Unit* target = GetTarget();
    if (!target || !target->IsInWorld() || !target->IsAlive())
        return false;

    if (bot->IsFriendlyTo(target) || !bot->IsValidAttackTarget(target))
        return false;

    // Awareness AS18c: the attack door's first test that refuses the target (the same order as Attack); empty: none
    auto const refusal = [this, target]() -> char const*
    {
        CombatTarget::Cause const cause = CombatTarget::InvalidCause(botAI, target);
        if (bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
            return "flight";
        if (cause)
            return cause.Word();
        if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
            return "vehicle";
        if (AlreadyAttacking(target, AI_VALUE(Unit*, "current target"), ShouldMelee(target)))
            return "already";
        return "";
    };
    // The walk's attack (fix round) asks the door first: one it refuses (no line of sight over a rise, a target the
    // engine dropped) leaves the walk as it was, with no selection, halt or dismount (a halt at every look stopped the
    // walk until its trip gave the leg up, `no_walk`); the walk asks again at its next look
    if (Steering::AttackOnWay(botAI))
        if (char const* why = refusal(); *why)
        {
            Steering::NoteRefusedAttack(botAI, target, why);
            LOG_DEBUG("playerbots", "[New RPG] {} attack quest target {} ({}): refused {}", bot->GetName(),
                      target->GetName(), target->GetGUID().ToString(), why);
            return false;
        }

    bot->SetSelection(target->GetGUID());
    context->GetValue<Unit*>("current target")->Set(target);

    // Halt even when the attack is deferred: the in-flight spline ends on the mob itself.
    LastMovement& lastMovement = AI_VALUE(LastMovement&, "last movement");
    bool moveControlled = bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
    if (bot->isMoving() && lastMovement.priority < MovementPriority::MOVEMENT_COMBAT && !moveControlled)
    {
        lastMovement.clear();
        if (!Steering::Refuses(botAI))
        {
            bot->GetMotionMaster()->Clear(false);
            bot->StopMoving();
        }
    }

    // Off the mount and on with the attack in the same call: a melee bot some 25 yards from a target that stands still
    // would mount again before the next one (CheckMountStateAction's mount distance). The executor writes the row
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);

    bool result = Attack(target);
    // Awareness AS18c: a refused attack names the door's first test that refused it
    char const* why = "";
    if (!result)
        if (why = refusal(); !*why)
            why = "other";
    LOG_DEBUG("playerbots", "[New RPG] {} attack quest target {} ({}): {}{}{}", bot->GetName(), target->GetName(),
              target->GetGUID().ToString(), result ? "engaged" : "refused", result ? "" : " ", why);
    return result;
}

bool NewRpgDoQuestAction::ValidTarget(NewRpgInfo::DoQuest& data, Creature* creature,
                                      Planner::NodeTargets const* nodes) const
{
    // Open (alive, not tapped by another: its kill would bring no credit, not friendly), not passed over and not one
    // the attack door refuses by its mark (KE2e)
    if (!SoughtTarget::Open(bot, creature) || Planner::QuestExec::Remembered(data.passed, creature->GetGUID()) ||
        CombatTarget::Marked(botAI, creature))
        return false;
    // WT35g: what a use brought forth is killed when it is hostile; a neutral one the use made (a cured beast) is left
    // The same for what a script's act brings out or turns on the bot (QuestActRules.h)
    using Planner::QuestExec::Work;
    Work const work = static_cast<Work>(data.work);
    if ((work == Work::Use || work == Work::Cast || work == Work::Talk || work == Work::Object) &&
        !SoughtTarget::Turned(bot, creature))
        return false;
    if (SkipListed(data, creature))
        return false;
    // questing WQ20: on an order a creature the order does not take (QuestFieldExec::OnOrder: before the arrival not
    // of its place and beyond the way's allowance) is left, though nearer than the one the look picked
    if (!OnOrder(data, creature, nodes))
        return false;
    // A test's nofight bot is immune to NPCs, so it can attack none: it still holds the objective's creature and its
    // attack is refused, so the order runs without progress (the give-up case, WT35c) instead of finding no target
    return !TestConstraints::StartsFights(botAI->testConstraints) || bot->IsValidAttackTarget(creature);
}

bool NewRpgDoQuestAction::SeekTarget(NewRpgInfo::DoQuest& data, float maxYards, uint32 only, bool switching)
{
    // AV8c: a seek beside a held target (a switch, an act's foes) neither begins nor ends a look's asking
    bool const beside = !data.targetGuid.IsEmpty();
    Quest const* quest = data.quest;
    int32 const slot = data.objectiveIdx;
    // QuestExec::SeekCreatures: a loot objective: the creatures its item drops from (QuestIndex.h SeekEntries); a kill
    // or a chain's kill step: KillEntries (WT35g: the creatures whose kill credits an unspawned objective, what an
    // event's use summons)
    std::vector<uint32> entries;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
    if (record && objective < Planner::QuestExec::ObjectiveCount(*record))
    {
        Planner::QuestObjective const& work = Planner::QuestExec::ObjectiveAt(*record, objective);
        entries =
            Planner::QuestExec::SeekCreatures(work, static_cast<Planner::QuestExec::Work>(data.work), data.bringing);
    }
    if (entries.empty() && quest && slot >= 0 && slot < QUEST_OBJECTIVES_COUNT && quest->RequiredNpcOrGo[slot] > 0)
        entries.push_back(static_cast<uint32>(quest->RequiredNpcOrGo[slot]));
    Planner::QuestFieldExec::Narrow(entries, only,
                                    data.order && data.work == static_cast<uint8>(Planner::QuestExec::Work::Loot));
    if (entries.empty())
        return false;

    float const range = std::min({maxYards, QUEST_SCAN_YARDS, sPlayerbotAIConfig.SightDistance});
    std::size_t candidates = 0;
    // Questing-2 QS16a, awareness AW54 (AW.38): of the valid ones nearest first, one Judge does not ask about (Unasked:
    // friendly, an idle critter) is taken as before when nothing nearer is asked; else awareness's pick over the asked
    // ones nearer than it, at most PICK_CANDIDATES, one class and no wait. When the pick takes none, Judge on each
    // keeps the left rows and the order's judgements, and the unasked one is taken
    std::shared_ptr<Planner::NodeTargets const> const nodes = data.order ? Planner::Nodes() : nullptr;  // QS25a: once
    // Groups-guilds WS17f (WS.49): a look kept to the group's spot (LookOrder's Take) seeks within helpYards of it, and
    // so does the switch of a target taken at the spot (EngageHeld's look on its way; run 7: a member walking to a spot
    // target switched to one 63 yd from the spot)
    bool const spotHeld = spotBusyMs && !data.targetGuid.IsEmpty() && data.order && spotNode == data.order->order.node;
    bool const atSpot = spotHeld || spotWord == 1 + static_cast<uint8>(Planner::QuestFieldExec::SpotWord::Take);
    auto const valid = [this, &data, &nodes, atSpot](Creature* creature)
    {
        return ValidTarget(data, creature, nodes.get()) &&
               (!atSpot || std::hypot(creature->GetPositionX() - spotX, creature->GetPositionY() - spotY) <=
                               AwarenessRules::STRENGTH.helpYards) &&
               !LeavesCovered(creature);
    };
    std::vector<Creature*> asked;
    Creature* unasked = nullptr;
    auto const collect = [this, &asked, &unasked](Creature* creature)
    {
        if (bot->IsFriendlyTo(creature) || (creature->IsCritter() && !creature->IsInCombat()))
        {
            unasked = creature;
            return true;
        }
        asked.push_back(creature);
        return asked.size() >= ORDERED_CANDIDATES;
    };
    SoughtTarget::Nearest(bot, entries, range, valid, collect, candidates);
    // Planner-3 PV4: the targets the bot can see at its own height first, from the awareness picture's sight and the
    // creature's height (no ray per candidate); one outside is held only after its approach found a way, below
    auto const tierOf = [this](Creature* creature) -> uint8
    {
        AwarenessRules::Picture const& picture = Awareness::Look(botAI);
        std::int16_t const at = AwarenessRules::SlotOf(picture, creature->GetGUID().GetRawValue());
        bool const known = at >= 0 && picture.units[at].known == AwarenessRules::Known::Seen;
        return Planner::QuestExec::TargetTier(known, known && picture.units[at].inSight,
                                              bot->GetPositionZ() - creature->GetPositionZ(), INTERACTION_DISTANCE);
    };
    Planner::QuestExec::OrderCandidates(asked, AwarenessRules::PICK_CANDIDATES, tierOf);
    if (switching)
        asked.erase(
            std::remove_if(asked.begin(), asked.end(), [&tierOf](Creature* creature) { return tierOf(creature) != 0; }),
            asked.end());
    Creature* target = nullptr;
    // Awareness-supervised AV7c, AV8: the picked one is drawn out of its group, not attacked
    bool pulls = false;
    if (!asked.empty())
    {
        std::vector<Awareness::TargetOffer> offers;
        offers.reserve(asked.size());
        for (Creature* creature : asked)
            offers.push_back(Awareness::TargetOffer{creature->GetGUID().GetRawValue(), tierOf(creature)});
        Awareness::TargetPick const pick = Awareness::PickTarget(botAI, offers.data(), offers.size(), false);
        if (pick.answer.act == AwarenessRules::PickAct::Ask && !beside && !data.askMs)
            data.askMs = std::max<uint32>(getMSTime(), 1);
        if (pick.answer.act == AwarenessRules::PickAct::Take)
        {
            target = asked[pick.answer.index];
            pulls = pick.answer.answers[pick.answer.index].pull;
        }
        // The order's counts and rows of what it leaves; while the pick still asks, nothing counts as left (AV8)
        else if (pick.answer.act != AwarenessRules::PickAct::Ask)
            for (Creature* creature : asked)
                Judge(data, creature);
    }
    if (!target && !(switching && unasked && tierOf(unasked) != 0))
        target = unasked;
    if (!target)
        return false;
    float const targetYards = bot->GetDistance(target);

    data.targetGuid = target->GetGUID();
    data.targetPos =
        WorldPosition(bot->GetMapId(), target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());
    data.targetPull = pulls;
    // A target taken ends the asking here: the caller reads no data after it (the status may end)
    if (!beside)
        data.askMs = 0;
    data.engagedMs = 0;
    data.ticking = false;
    data.traced = static_cast<uint8>(data.traced & ~TRACED_ATTACK);
    data.attackCalls = 0;
    data.attackedAt = 0;
    ResetWalk(data);
    // PV4: a target below, above or out of sight is held only when the approach's region search finds a way to it (the
    // search the walk's first tick would run); else it is passed over for the next look
    if (tierOf(target) != 0 &&
        Approach(data.targetGuid, INTERACTION_DISTANCE, false, false, data.SightAvoid()) == ::GoTo::Answer::Failed)
    {
        Trace(bot, "pass_over", "way", targetYards, data.questId, {{"entry", static_cast<float>(target->GetEntry())}});
        Planner::QuestExec::Remember(data.passed, data.passedNext, data.targetGuid);
        ClearTarget(data);
        data.lastScan = getMSTime();
        // It counts against the need as the walk's refused stand point would (WQ33). A lone quest's last refusal ends
        // the status and data with it: the look is over, and the caller returns at once
        bool const ends = !data.order && data.standRefusals + 1 == Planner::QuestFieldExec::STAND_REFUSALS;
        StandRefusal(data);
        return ends;
    }
    bool const seen = bot->IsWithinLOSInMap(target);
    LOG_DEBUG("playerbots", "[New RPG] {} holds quest target {} ({} yd) for quest {} objective {}", bot->GetName(),
              data.targetGuid.ToString(), targetYards, data.questId, data.objectiveIdx);
    // Groups-guilds WS17f: the target's x, y (alternatives 3, 4), so a hold reads against its group's spot row; round
    // 9: `spot` (alternative 5) what kept the seek, 1 the group's spot (a Take, or the switch of a spot take), 2 none
    // with the spot to follow the take (Move), 0 none (no spot: not a group's held stop, or no look)
    uint8 const kept =
        atSpot ? 1 : (spotWord == 1 + static_cast<uint8>(Planner::QuestFieldExec::SpotWord::Move) ? 2 : 0);
    Trace(bot, "hold", seen ? "los" : "no_los", targetYards, data.questId,
          {{"entry", static_cast<float>(target->GetEntry())},
           {"candidates", static_cast<float>(candidates)},
           {"x", target->GetPositionX()},
           {"y", target->GetPositionY()},
           {"spot", static_cast<float>(kept)}});
    return true;
}

bool NewRpgDoQuestAction::EngageTarget(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::Pause;
    // A fight or a pause holds the pursuit's clock, never restarts it (QuestExecRules.h); the combat actions fight
    bool const inCombat = bot->IsInCombat();
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    Unit* unit = inCombat ? nullptr : botAI->GetUnit(data.targetGuid);
    Creature* creature = unit ? unit->ToCreature() : nullptr;
    float const yards = creature ? bot->GetDistance(creature) : 0.0f;
    // In reach, so no walk (below): only such a tick counts toward the pursuit
    bool const inReach = creature && yards <= QUEST_ENGAGE_YARDS;
    // As the walk's opener (Steering's AttackWalk) and the attack door ask it, or the one opens what the other walks to
    bool const inSight = inReach && Steering::SeesToAct(bot, creature);
    Pause const pause = Planner::QuestExec::Pursue(data.engagedMs, data.ticking, inCombat, inSight, sinceLast);
    if (pause != Pause::None)
        Trace(bot, "pause", pause == Pause::Combat ? "combat" : "gap", data.engagedMs / 1000.0f, data.questId,
              {{"entry", static_cast<float>(data.targetGuid.GetEntry())}, {"gap", sinceLast / 1000.0f}});
    if (inCombat)
        return false;
    data.lastEngage = getMSTime();
    data.chainUse.Engaged(data.questId, Planner::QuestExec::ObjectiveOf(data.place), data.lastEngage);
    // Awareness-supervised AV7c: the layer carries the pull out
    if (Steering::Pulls(botAI))
        return true;

    if (!creature || !creature->IsAlive())
    {
        ClearTarget(data);  // killed (its corpse goes to the loot) or gone: the log says whether it counted
        return true;
    }
    if (data.assist)
    {
        if (EndAssist(data, creature))
            return true;
    }
    else if (!ValidTarget(data, creature, data.order ? Planner::Nodes().get() : nullptr))
    {
        PassOver(data, "invalid");
        return true;
    }
    if (Planner::QuestExec::PursuitOver(data.engagedMs))
    {
        PassOver(data, "clock");
        return true;
    }

    if (creature->GetExactDist(data.targetPos) > QUEST_TARGET_MOVED_YARDS)
        data.targetPos = WorldPosition(bot->GetMapId(), creature->GetPositionX(), creature->GetPositionY(),
                                       creature->GetPositionZ());

    // Awareness-supervised AV7c: a target to pull is asked about all the way, or the bot walks into its group: the pull
    // begins as soon as its plan is found, and without one the target is left
    if (data.targetPull)
    {
        switch (Judge(data, creature))
        {
            case Planner::TargetJudgement::Pull:
                if (Steering::BeginPull(botAI, creature->GetGUID().GetRawValue()))
                    return true;
                break;
            case Planner::TargetJudgement::Asked:
                return true;
            case Planner::TargetJudgement::Left:
                PassOver(data, "left");
                return true;
            case Planner::TargetJudgement::Take:
                data.targetPull = false;
                break;
            default:
                break;
        }
    }

    // A switch needs a target twice as close, so equally near creatures do not take turns; on an order only to one of
    // the held kind, which its pick chose by worth (questing-2 QS25b). Groups-guilds WS18e: a mate's foe is not
    // switched from; a held target of the order's own gives way to a mate's fight beside the member (it comes first)
    if (yards > QUEST_ENGAGE_YARDS && !data.assist &&
        Planner::QuestFieldExec::LookDue(data.lastScan, GetMSTimeDiffToNow(data.lastScan)))
    {
        data.lastScan = getMSTime();
        if (data.order && TakeAssist(data))
            return true;
        ObjectGuid const held = data.targetGuid;
        cover = WorldPvp::LookForCover(botAI);
        leavesCovered = true;
        if (SeekTarget(data, yards * 0.5f, data.order ? creature->GetEntry() : 0, true) && data.targetGuid != held)
            return true;
    }

    // Planner-3 PV4: a kill or loot target reached and not seen (a use or cast has its own sight handling, QS29); a
    // mate's foe (WS18e) is the mate's fight, not the order's work, and is not passed over for it
    bool const killOrLoot = !data.assist && (data.work == static_cast<uint8>(Planner::QuestExec::Work::Kill) ||
                                             data.work == static_cast<uint8>(Planner::QuestExec::Work::Bring) ||
                                             data.work == static_cast<uint8>(Planner::QuestExec::Work::Loot));
    if (inReach && killOrLoot && Planner::QuestExec::BlindReached(yards, INTERACTION_DISTANCE, inSight))
    {
        PassOver(data, "sight");
        return true;
    }
    if (!inReach || !inSight)
        return WalkOn(data, data.targetPos, yards, true, creature->GetEntry(), INTERACTION_DISTANCE);
    // Questing-2 QS16a: the fight is asked once more as it begins (others may have come near since the hold): one
    // awareness leaves is passed over as a stalled one; an unknown answer keeps the hold's. A mate's foe is asked
    // without the order's counts and danger entry (WS18e, JudgeAssist)
    // Awareness-supervised AV7b: one it still looks for a pull for is held without an attack
    // AX4 (AX.9): the bot looks around anew as it attacks. While the pull is still looked for it keeps that look for
    // its normal age, so the search does not rebuild the picture at every check
    if (data.askedLook != data.targetGuid)
        Awareness::LookNow(botAI);
    Planner::TargetJudgement const judged = data.assist ? JudgeAssist(creature) : Judge(data, creature);
    data.askedLook = judged == Planner::TargetJudgement::Asked ? data.targetGuid : ObjectGuid::Empty;
    if (judged == Planner::TargetJudgement::Asked)
        return true;
    if (judged == Planner::TargetJudgement::Pull)
    {
        // Others have come near since the hold
        data.targetPull = true;
        Steering::BeginPull(botAI, creature->GetGUID().GetRawValue());
        return true;
    }
    if (judged == Planner::TargetJudgement::Left)
    {
        PassOver(data, "left");
        return true;
    }
    // Questing-2 QS28: the executor attacks only what the combat engine keeps; one it would drop at its first check
    // (in evade, fighting another's party, a critter whose attack did not start the fight) is passed over, or the
    // attack and the drop take turns at every check
    if (!AttackersValue::IsPossibleTarget(creature, bot))
    {
        PassOver(data, "invalid");
        return true;
    }
    ResetWalk(data);
    // The company of the target on the picture just judged, before the attack can move anyone
    AwarenessRules::Picture const& picture = Awareness::Look(botAI);
    uint32 const company = AwarenessRules::EnemiesNear(
        picture, AwarenessRules::SlotOf(picture, creature->GetGUID().GetRawValue()), AwarenessRules::COMPANY_YARDS);
    bool const mounted = bot->IsMounted();
    bool const attacked = botAI->DoSpecificAction("new rpg attack quest target", Event(), true);
    if (mounted && !bot->IsMounted())
        // Not Trace: this check's step has just run, no further executor step follows from the dismount
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "dismount", "attack", yards, {}, data.questId);
    if (attacked)
        StandWorked(data);
    if (attacked && data.attackCalls < ATTACK_ROWS)
    {
        if (!data.attackedAt)
            data.attackedAt = std::max<uint32>(getMSTime(), 1);
        ++data.attackCalls;
        // Not Trace: an attack hands the bot to the combat engine, no step of the executor follows in this check
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "attack",
                           creature->IsCritter() ? "critter" : "creature", static_cast<float>(data.attackCalls),
                           {{"entry", static_cast<float>(creature->GetEntry())},
                            {"judged", static_cast<float>(judged)},
                            {"joins", static_cast<float>(judgedJoins)},
                            {"near", static_cast<float>(company)}},
                           data.questId);
    }
    if (!attacked && !(data.traced & TRACED_ATTACK))
    {
        data.traced |= TRACED_ATTACK;
        Trace(bot, "attack_refused", bot->IsMounted() ? "mounted" : "attack", yards, data.questId,
              {{"entry", static_cast<float>(creature->GetEntry())}});
    }
    return attacked;
}
