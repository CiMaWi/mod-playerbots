/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessInternal.h"
#include "Creature.h"
#include "CreatureGroups.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PullAsk.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldLog.h"

namespace Awareness
{
float AssistRadius() { return sWorld->getFloatConfig(CONFIG_CREATURE_FAMILY_ASSISTANCE_RADIUS); }

namespace
{
// AU5c: the clauses of Creature::CanAssistTo (its faction branch), line for line in its order, read for a hidden bot
AwarenessRules::AssistClauses ClausesOf(Creature const* callee, Creature const* caller, Unit const* enemy)
{
    AwarenessRules::AssistClauses clauses;
    clauses.aggressive = callee->HasReactState(REACT_AGGRESSIVE);
    clauses.alive = callee->IsAlive();
    clauses.evading = callee->IsInEvadeMode();
    clauses.enemyEvading = enemy->IsCreature() && enemy->ToCreature()->IsInEvadeMode();
    clauses.civilian = callee->IsCivilian();
    clauses.unselectable =
        callee->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE) || callee->IsImmuneToNPC();
    clauses.engaged = callee->IsEngaged();
    clauses.owned = !callee->GetCharmerOrOwnerGUID().IsEmpty();
    clauses.ignoresCalls =
        callee->GetCreatureTemplate()->HasFlagsExtra(CREATURE_FLAG_EXTRA_IGNORE_ALL_ASSISTANCE_CALLS);
    clauses.answersFaction = callee->GetFaction() == caller->GetFaction() && callee->RespondsToCallForHelp();
    clauses.hostile = callee->IsHostileTo(enemy);
    clauses.sees = callee->CanSeeOrDetect(enemy);
    clauses.seesUnhidden = callee->CanSeeOrDetect(enemy, true);
    return clauses;
}
}  // namespace

// The engine's part of one call (Creature::CallAssistance, AnyAssistCreatureInRangeCheck) without its sight: whether
// `callee` would assist `caller` against the bot
// AU5c (AU.15): asked as if the bot were seen. The engine answers first; only a refusal of a `hidden` bot (stealth or
// invisibility, which its attack breaks before the call) is asked again by the clauses with the sight clause unhidden.
// A core change to CanAssistTo can make that second answer drift only for a hidden bot, never for a seen one
bool AnswersUnsighted(Creature const* caller, Creature const* callee, Player const* bot, bool hidden)
{
    return callee->CanAssistTo(caller, bot) ||
           (hidden && AwarenessRules::AnswersAsSeen(ClausesOf(callee, caller, bot), true));
}

namespace
{
// AZ10: the clauses of a neutral creature that joins the bot's fight with `target` by sight, asked after the place test
AwarenessRules::SightJoinClauses SightClausesOf(Creature const* callee, Creature const* target, Player const* bot)
{
    AwarenessRules::SightJoinClauses clauses;
    clauses.friendly = callee->IsFriendlyTo(target);
    clauses.free = callee->IsAlive() && !callee->IsInEvadeMode() && !callee->IsEngaged();
    clauses.owned = !callee->GetCharmerOrOwnerGUID().IsEmpty();
    clauses.sees = callee->CanSeeOrDetect(bot, true);
    return clauses;
}

// AU5b: the one engine test of the call, asked per pair by the chain: that, and whether the one that calls sees it
// (`sight`: the caller, or the bot when the target calls from the bot's place). AZ10: a `neutral` callee answers no
// call and comes by sight
bool AnswersCall(Creature const* caller, Creature const* callee, WorldObject const* sight, Player const* bot,
                 bool hidden, bool neutral)
{
    bool const comes = neutral ? AwarenessRules::JoinsBySight(SightClausesOf(callee, caller, bot))
                               : AnswersUnsighted(caller, callee, bot, hidden);
    return comes && sight->IsWithinLOSInMap(callee);
}
}  // namespace

bool Hidden(Player const* bot) { return bot->HasStealthAura() || bot->HasInvisibilityAura(); }

// The engine's questions on the place test's answers (AwarenessRules::CallChain): the target's call at its place, and
// with `reach` Chain (AU5b, AU.15, the take) every creature the calls reach from there and from the bot's place when
// it opens from range, each looked up once. Slots of `picture`, which must be the bot's current picture
AwarenessRules::UnitList JoinersIn(Player* bot, Picture const& picture, std::int16_t slot,
                                   AwarenessRules::CallReach reach)
{
    AwarenessRules::UnitList joiners;
    if (slot < 0 || slot >= picture.count)
        return joiners;
    Seen const& centre = picture.units[slot];
    Creature* target = ObjectAccessor::GetCreature(*bot, ObjectGuid(centre.guid));
    // The engine calls no help for a pet or a charmed creature
    if (!target || target->IsPet() || target->IsCharmed())
        return joiners;
    std::array<Creature*, AwarenessRules::PICTURE_SIZE> creatures{};
    creatures[static_cast<std::size_t>(slot)] = target;
    std::uint32_t found = AwarenessRules::UnitBit(static_cast<std::size_t>(slot));
    auto creatureAt = [&](std::int16_t ref)
    {
        std::size_t const at = static_cast<std::size_t>(ref);
        if (!(found & AwarenessRules::UnitBit(at)))
        {
            found |= AwarenessRules::UnitBit(at);
            creatures[at] = ObjectAccessor::GetCreature(*bot, ObjectGuid(picture.units[at].guid));
        }
        return creatures[at];
    };
    bool const hidden = Hidden(bot);
    auto asks = [&](std::int16_t callerRef, std::int16_t calleeRef, bool atBot)
    {
        Creature const* caller = creatureAt(callerRef);
        Creature const* callee = creatureAt(calleeRef);
        bool const neutral = picture.units[static_cast<std::size_t>(calleeRef)].side != Side::Enemy;
        return caller && callee &&
               AnswersCall(caller, callee, atBot ? static_cast<WorldObject const*>(bot) : caller, bot, hidden, neutral);
    };
    bool const fromBot = reach == AwarenessRules::CallReach::Chain && AwarenessRules::OpensFromRange(picture.self.role);
    joiners = AwarenessRules::CallChain(picture, slot, AssistRadius(), reach, fromBot, asks);
    // AT6a (AT.9): the target's formation, whatever its members' side and place (AwarenessRules::JoinFormation). Its
    // rule is the target's own row's, as the engine reads it at the engage; read through the group, never the
    // formation manager's map (its operator[] inserts)
    CreatureGroup const* formation = target->GetFormation();
    if (!formation)
        return joiners;
    CreatureGroup::CreatureGroupMemberType const& members = formation->GetMembers();
    auto const own = members.find(target);
    if (own == members.end())
        return joiners;
    AwarenessRules::UnitList inPicture;
    for (auto const& entry : members)
    {
        Creature* member = entry.first;
        if (!member || member == target || inPicture.size >= AwarenessRules::PICTURE_SIZE)
            continue;
        std::int16_t const ref = AwarenessRules::SlotOf(picture, member->GetGUID().GetRawValue());
        if (ref >= 0 && member->IsValidAttackTarget(bot))
            inPicture.refs[inPicture.size++] = ref;
    }
    AwarenessRules::JoinFormation(picture, slot, joiners, inPicture, own->second.groupAI,
                                  formation->GetLeader() == target);
    return joiners;
}

// AT1b (AT.5): of the units whose join on the bot's approach to `slot` hangs on the approach's end seeing them
// (AwarenessRules::EndRaysWanted), those the engine says do not see the target's place: AsTaken's `endBlind`. A
// creature the bot cannot find keeps the picture's word. Slots of `picture`, the bot's current picture
std::uint32_t EndBlindIn(Player* bot, Picture const& picture, std::int16_t slot, AwarenessRules::UnitList const& joins)
{
    std::uint32_t const wanted = AwarenessRules::EndRaysWanted(picture, slot, joins);
    if (!wanted)
        return 0;
    Seen const& aim = picture.units[slot];
    std::uint32_t blind = 0;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        if (!(wanted & AwarenessRules::UnitBit(i)))
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(picture.units[i].guid));
        // IsWithinLOS raises the point by the asker's height: the line ends at the bot's eyes at the target's place
        if (creature &&
            !creature->IsWithinLOS(aim.x, aim.y, aim.z + bot->GetCollisionHeight() - creature->GetCollisionHeight()))
            blind |= AwarenessRules::UnitBit(i);
    }
    return blind;
}

namespace
{
// AS9: one `end` row for an order's wait clock that ends (cleared, or replaced by a new clock), by the order's owner
void WaitEndRow(Store const& store, Player* bot, AwarenessRules::WaitClock const& next)
{
    if (!bot || !AwarenessRules::EndRowDue(store.waitClock, next, store.waitOwner, store.waitRowed))
        return;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "end", "order",
                       static_cast<float>(static_cast<std::int64_t>(GetEpochTime().count()) - store.waitClock.since));
}
}  // namespace

// A clock event of the pick's wait (AwarenessRules::ClockAfter): the wait ends, and its rows may come again
void EndWait(Store& store, Player* bot, AwarenessRules::ClockEvent event)
{
    WaitEndRow(store, bot, AwarenessRules::ClockAfter(store.waitClock, event));
    store.waitClock = AwarenessRules::ClockAfter(store.waitClock, event);
    store.waiting = false;
    store.waitRowed = false;
    store.crowdedRowed = false;
    store.holdLook = 0;
}

namespace
{
// The store after a wait's answer by `caller` (the pick's GRIND_WAIT, the hold's HoldOwner): a new clock (set,
// cleared, or begun again) or another caller makes the rows due again (AwarenessRules::RowAfter). True when this
// answer's `wait` or `crowded` row is due (the first of its kind on this clock by this caller)
bool KeepWait(Store& store, Player* bot, std::uint32_t caller, AwarenessRules::WaitClock const& clock, bool wait,
              bool crowded, float x, float y, float z)
{
    WaitEndRow(store, bot, clock);
    bool const newClock = store.waitClock.set != clock.set || store.waitClock.since != clock.since;
    AwarenessRules::RowStep const rows =
        AwarenessRules::RowAfter(AwarenessRules::WaitRows{store.waitRowed, store.crowdedRowed, store.waitOwner},
                                 newClock, caller, wait, crowded);
    store.waitRowed = rows.rows.waitRowed;
    store.crowdedRowed = rows.rows.crowdedRowed;
    store.waitOwner = rows.rows.owner;
    store.waitClock = clock;
    store.waitMapId = bot->GetMapId();
    store.waitInstanceId = bot->GetInstanceId();
    store.waiting = wait;
    if (wait)
    {
        store.waitX = x;
        store.waitY = y;
        store.waitZ = z;
    }
    return rows.due;
}
}  // namespace

// The take's target and its joiners kept for the fight that opens on it (OnFightOpen marks them in its rows): the
// pick's and the walk's attack's, each overwriting the last
void KeepNamed(Store& store, Picture const& picture, std::uint64_t target, AwarenessRules::UnitList const& joins)
{
    store.namedTarget = target;
    store.namedCount = 0;
    for (std::uint8_t i = 0; i < joins.size && store.namedCount < NAMED_KEPT; ++i)
    {
        std::int16_t const ref = joins.refs[i];
        if (ref >= 0 && ref < picture.count)
            store.namedJoiners[store.namedCount++] = picture.units[ref].guid;
    }
}

TargetPick PickTarget(PlayerbotAI* botAI, TargetOffer const* offers, std::size_t count, bool waits)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness target", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    TargetPick pick;
    if (!bot || !bot->IsInWorld())
    {
        if (pmo)
            pmo->finish();
        return pick;
    }
    Store& store = *botAI->awareness;
    if (waits && store.waitClock.set &&
        (store.waitMapId != bot->GetMapId() || store.waitInstanceId != bot->GetInstanceId()))
        EndWait(store, bot, AwarenessRules::ClockEvent::MapChange);

    // The joiners on this same picture (as JudgeTarget)
    std::array<AwarenessRules::PickCandidate, AwarenessRules::PICK_CANDIDATES> candidates{};
    count = std::min(count, candidates.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        std::int16_t const slot = AwarenessRules::SlotOf(picture, offers[i].guid);
        AwarenessRules::UnitList const joins = JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain);
        candidates[i] =
            AwarenessRules::PickCandidate{slot, offers[i].tier, joins, EndBlindIn(bot, picture, slot, joins)};
    }
    std::int64_t const now = static_cast<std::int64_t>(GetEpochTime().count());
    // AU2, AX28a: a clock that ran out is its last owner's: the grind's pick begins a clock of its own
    if (waits && store.waitClock.set &&
        !AwarenessRules::ClockForOwner(store.waitClock, AwarenessRules::GRIND_WAIT, store.waitOwner, now).set)
        EndWait(store, bot, AwarenessRules::ClockEvent::RanOut);
    // FindSafePoint reads the picture again: the rules ask it after every judgement, and no slot is read after it
    auto const clearPoint = [botAI, waits](float x, float y, float z)
    {
        return waits ? FindSafePoint(botAI, Position(x, y, z), AwarenessRules::RISE_YARDS)
                     : AwarenessRules::SafePoint{};
    };
    AwarenessRules::WaitClock const before = waits ? store.waitClock : AwarenessRules::WaitClock{};
    // AW55: careful in the stretch after a death (CareStretch), for every caller
    pick.careful = CareStretch(botAI);
    // AV8 (AV.53): a candidate left as `many` may be drawn out of its group: what is kept of that, no call; else one
    // of its neighbours may be held first (AX7d2)
    auto const pulls = [botAI, offers](std::size_t i, AwarenessRules::TargetAnswer& answer)
    { AnswerCompany(botAI, offers[i].guid, answer, false); };
    pick.answer =
        AwarenessRules::PickTarget(picture, candidates.data(), count, pick.careful, before, now, clearPoint, {}, pulls);
    // The times decide only between two, and the meal's pace reads what the bot carries: asked only then
    AwarenessRules::PickCosts costs;
    if (std::count_if(pick.answer.answers.begin(), pick.answer.answers.begin() + pick.answer.judged,
                      [](AwarenessRules::TargetAnswer const& answer)
                      { return answer.take || answer.pull || answer.asks; }) > 1)
    {
        costs = {FightSeconds(botAI), MealPace(botAI)};
        AwarenessRules::ChoosePick(picture, candidates.data(), now, clearPoint, costs, pick.answer);
    }
    if (pmo)
        pmo->finish();
    // One call for a pick (INTERFACE.md §5), outside the pick's cost row: the plan that is begun, else the candidate
    // that could be quickest; none while a pull is carried out
    bool const calls = pick.answer.act == AwarenessRules::PickAct::Ask && !Steering::Pulls(botAI);
    if (calls)
    {
        std::size_t called = static_cast<std::size_t>(pick.answer.ask);
        if (std::uint64_t const open = Steering::StandsForPull(botAI))
            for (std::size_t i = 0; i < pick.answer.judged; ++i)
                if (offers[i].guid == open && pick.answer.answers[i].asks)
                    called = i;
        pick.answer.answers[called] = JudgeTarget(botAI, offers[called].guid, PullAsk::Now);
        // The call may have made the picture anew, which renumbers its slots
        Picture const& after = Look(botAI);
        for (std::size_t i = 0; i < pick.answer.judged; ++i)
        {
            candidates[i].slot = AwarenessRules::SlotOf(after, offers[i].guid);
            candidates[i].joins = JoinersIn(bot, after, candidates[i].slot, AwarenessRules::CallReach::Chain);
            AwarenessRules::TargetAnswer& judged = pick.answer.answers[i];
            // One gone from the picture is unknown, and asked about no more
            if (candidates[i].slot < 0)
                judged = AwarenessRules::TargetAnswer{};
        }
        AwarenessRules::ChoosePick(after, candidates.data(), now, clearPoint, costs, pick.answer);
    }

    for (std::size_t i = 0; i < pick.answer.judged; ++i)
    {
        AwarenessRules::TargetAnswer const& judged = pick.answer.answers[i];
        if (judged.take || judged.pull || judged.reason == AwarenessRules::TargetReason::Unknown)
            continue;
        if (pick.smallestReason == AwarenessRules::TargetReason::Unknown || judged.weight < pick.smallest)
        {
            pick.smallest = judged.weight;
            pick.smallestReason = judged.reason;
        }
    }
    if (pick.answer.act == AwarenessRules::PickAct::Take)
    {
        // After a call the answers' slots may be those of an older picture: judged again for the joiners' names
        Picture const& seen = Look(botAI);
        AwarenessRules::PickCandidate const& won = candidates[pick.answer.index];
        KeepNamed(
            store, seen, offers[pick.answer.index].guid,
            calls ? AwarenessRules::JudgeTarget(seen, AwarenessRules::THE_BOT, won.slot, won.joins, pick.careful).joins
                  : pick.answer.answers[pick.answer.index].joins);
        KeepHold(botAI, offers[pick.answer.index].guid, pick.answer.answers[pick.answer.index]);
    }
    // Nothing was decided: the wait and its clock stay as they are
    if (pick.answer.act == AwarenessRules::PickAct::Ask)
        return pick;
    if (waits)
        pick.rowDue = KeepWait(
            store, bot, AwarenessRules::GRIND_WAIT, pick.answer.clock, pick.answer.act == AwarenessRules::PickAct::Wait,
            pick.answer.act == AwarenessRules::PickAct::Crowded, pick.answer.x, pick.answer.y, pick.answer.z);
    else if (pick.answer.act == AwarenessRules::PickAct::Take && store.waitClock.set)
        EndWait(store, bot, AwarenessRules::ClockEvent::Take);  // AW54d: the quest executor's take ends its hold's wait
    return pick;
}

bool WaitPoint(PlayerbotAI* botAI, Position& point)
{
    Store const* store = botAI ? botAI->awareness.get() : nullptr;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !AwarenessRules::GrindWalks(store->waiting, store->waitOwner) ||
        store->waitMapId != bot->GetMapId() || store->waitInstanceId != bot->GetInstanceId() ||
        !AwarenessRules::WaitOpen(store->waitClock, static_cast<std::int64_t>(GetEpochTime().count())))
        return false;
    point.Relocate(store->waitX, store->waitY, store->waitZ);
    return true;
}

AwarenessRules::HoldAct HoldOff(PlayerbotAI* botAI, bool left, std::uint32_t look, std::uint32_t order, Position& point)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld() || !botAI->awareness)
        return AwarenessRules::HoldAct::None;
    Store& store = *botAI->awareness;
    // Nothing left and no wait: the rule changes nothing (every executor tick without a leave stops here)
    if (!left && !store.waiting)
        return AwarenessRules::HoldAct::None;
    std::int64_t const now = static_cast<std::int64_t>(GetEpochTime().count());
    bool const sameMap = store.waitMapId == bot->GetMapId() && store.waitInstanceId == bot->GetInstanceId();
    std::uint32_t const owner = AwarenessRules::HoldOwner(order);
    // The look already answered, its wait open: the same point, the walk there goes on (the next look asks again)
    if (left && store.waiting && store.waitOwner == owner && store.holdLook == look && sameMap &&
        AwarenessRules::WaitOpen(store.waitClock, now))
    {
        point.Relocate(store.waitX, store.waitY, store.waitZ);
        return AwarenessRules::HoldAct::Wait;
    }
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness hold", nullptr) : nullptr;
    if (store.waitClock.set && !sameMap)
        EndWait(store, bot, AwarenessRules::ClockEvent::MapChange);
    // AU2: a clock that ran out is its last owner's: another order's first look begins a clock of its own
    if (store.waitClock.set && !AwarenessRules::ClockForOwner(store.waitClock, owner, store.waitOwner, now).set)
        EndWait(store, bot, AwarenessRules::ClockEvent::RanOut);
    auto const clearPoint = [botAI](float x, float y, float z)
    { return FindSafePoint(botAI, Position(x, y, z), AwarenessRules::RISE_YARDS); };
    AwarenessRules::HoldStep const hold =
        AwarenessRules::HoldAnswer(left, store.waiting, store.waitClock, now, bot->GetPositionX(), bot->GetPositionY(),
                                   bot->GetPositionZ(), clearPoint);
    bool const due = KeepWait(store, bot, owner, hold.clock, hold.act == AwarenessRules::HoldAct::Wait,
                              hold.act == AwarenessRules::HoldAct::Crowded, hold.x, hold.y, hold.z);
    store.holdLook = look;
    if (hold.act == AwarenessRules::HoldAct::Wait)
        point.Relocate(hold.x, hold.y, hold.z);
    // AS13 (AS.37): the wait ran out: the order's `wait_out` danger, on which the caller ends it
    if (hold.act == AwarenessRules::HoldAct::Crowded)
        RaiseOrderDanger(botAI, AwarenessRules::DangerCause::WaitOut, order);
    if (due)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, AwarenessRules::Word(hold.act), "order",
                           hold.clock.set ? static_cast<float>(now - hold.clock.since) : 0.0f, {},
                           WorthHundredths(botAI));
    if (pmo)
        pmo->finish();
    return hold.act;
}

std::optional<std::int64_t> WaitSecondsLeft(PlayerbotAI* botAI)
{
    Store const* const store = botAI ? botAI->awareness.get() : nullptr;
    if (!store || !store->waiting || !store->waitClock.set)
        return std::nullopt;
    if (botAI->GetBot()->GetExactDist2d(store->waitX, store->waitY) > AwarenessRules::WAIT_ARRIVED_YARDS)
        return 0;
    std::int64_t const waited = static_cast<std::int64_t>(GetEpochTime().count()) - store->waitClock.since;
    return std::max<std::int64_t>(AwarenessRules::TARGET_WAIT_SECONDS - waited, 0);
}
}  // namespace Awareness
