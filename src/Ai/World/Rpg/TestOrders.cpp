/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TestOrders.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "BattlegroundRV.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "BridgeGoals.h"
#include "CornerSearchTally.h"
#include "EventLog.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RpgSightFloor.h"
#include "TestConstraintStates.h"
#include "TestConstraints.h"
#include "TestOrderStatus.h"
#include "Timer.h"
#include "Transport.h"
#include "UpkeepRules.h"
#include "WorldLog.h"

using namespace NewRpgInternal;

namespace
{
constexpr uint32 TRAVEL_ORDER_TTL_MS = 60 * IN_MILLISECONDS;
std::mutex travelOrdersLock;
std::unordered_map<ObjectGuid, TravelOrder> travelOrders;  // guarded by travelOrdersLock
// `route transport` (PA166b): the trip ends when its first transport leg is done. A bot's flag is set with the post
// and moves to the trip's id when the order is applied; both guarded by arrivalLock, read only at a transport leg's end
std::mutex arrivalLock;
std::unordered_set<ObjectGuid> arrivalPosted;
std::unordered_map<ObjectGuid, uint32> arrivalTrips;

bool TakeArrivalFlag(ObjectGuid guid)
{
    std::lock_guard<std::mutex> guard(arrivalLock);
    return arrivalPosted.erase(guid) > 0;
}

// `route quest`: "do this quest" as the chat command and the bridge give it, past a hold (Planner::PlannerFree); a
// test's order alone also tries a quest listed as impossible (CN.79)
bool OrderQuest(PlayerbotAI* botAI, Player* bot, uint32 questId)
{
    using Planner::GoalApply::BridgeAnswer;
    // What the bot was doing when the order came: the engine, its target, its move
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    LastMovement const& lastMove = context->GetValue<LastMovement&>("last movement")->Get();
    std::string const doing = Acore::StringFormat(
        "engine {}, target {} {:.1f} yd, moving {}, move prio {}",
        botAI->GetState() == BOT_STATE_COMBAT ? "combat" : "noncombat", target ? target->GetEntry() : 0,
        target ? bot->GetDistance(target) : 0.0f, bot->isMoving() ? 1 : 0, static_cast<int>(lastMove.priority));
    BridgeAnswer const answer = Planner::DoOnlyQuest(botAI, bot, questId, true);
    switch (answer)
    {
        case BridgeAnswer::Done:
            LOG_INFO("playerbots", "[Route] {} quest {} ordered: {}", bot->GetName(), questId, doing);
            return true;
        case BridgeAnswer::NoSuchQuest:
            LOG_INFO("playerbots", "[Route] {} quest {} not in the log", bot->GetName(), questId);
            return false;
        default:
            LOG_INFO("playerbots", "[Route] {} quest {} refused: {}", bot->GetName(), questId,
                     answer == BridgeAnswer::NotPlanner ? "no planner bot"
                     : answer == BridgeAnswer::GoalHeld ? "its group holds its goal"
                                                        : "its route has nothing to do for it here");
            return false;
    }
}

// `route errand`: the entry real bots use (StartOrderedTrip), past the planner's hold and the errand row
bool OrderErrand(PlayerbotAI* botAI, Player* bot, Planner::Goals::ErrandPurpose purpose)
{
    bool const due = purpose == Planner::Goals::ErrandPurpose::None;
    char const* const word = due ? "due" : Planner::Goals::PurposeWord(purpose);
    NewRpgInternal::ErrandOrder errand;
    if (!due)
    {
        errand.reason = word;
        errand.strengthGear = purpose == Planner::Goals::ErrandPurpose::StrengthGear;
    }
    if (NewRpgInternal::StartOrderedTrip(botAI, errand))
    {
        LOG_INFO("playerbots", "[Route] {} errand {} ordered", bot->GetName(), word);
        return true;
    }
    char const* const blocked = NewRpgInternal::ErrandBlocked(botAI);
    LOG_INFO("playerbots", "[Route] {} errand {} refused{}{}", bot->GetName(), word, blocked ? ": " : "",
             blocked ? blocked : "");
    return false;
}

// A GM order taken on the bot's map thread: the state is checked again (the command saw it on the world thread)
bool ApplyTravelOrder(PlayerbotAI* botAI, Player* bot, TravelOrder const& order)
{
    bool const trip = TestConstraints::HasTrip(order);
    bool const constrained = order.on || order.off;
    // Before the constraints: the row's strategies and settings meet the skill the match plays with
    if (order.skill)
    {
        botAI->SetPvpSkill(order.skill->first, order.skill->second);
        LOG_INFO("playerbots", "[Route] {} skill: {}", bot->GetName(), order.skill->first);
    }
    if (constrained)
        TravelOrders::ApplyConstraints(botAI, bot, order, trip);
    if (order.forget)
    {
        Planner::ForgetFailures(botAI);
        LOG_INFO("playerbots", "[Route] {} forget: applied", bot->GetName());
    }
    // A memory after the constraints: a release in the same order forgets every memory (GoalApply::Release)
    bool const remembered = order.rememberNode && Planner::RememberNode(botAI, order.rememberNode, order.remember);
    if (order.rememberNode)
        LOG_INFO("playerbots", "[Route] {} remember node {} {}: {}", bot->GetName(), order.rememberNode, order.remember,
                 remembered ? "applied" : "refused");
    // A constraint change is applied whatever the strategy; the rest of the order needs the new rpg strategy
    if (TestConstraints::NeedsNewRpg(order) && !botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
    {
        LOG_INFO("playerbots", "[Route] {} order '{}' refused: the bot does not run the new rpg strategy",
                 bot->GetName(), order.errand ? "errand" : order.place);
        TakeArrivalFlag(bot->GetGUID());  // a refused order ends no trip: its posted flag is not left for the next one
        return constrained || remembered || order.skill || order.forget;
    }
    if (order.aboard)
        PlaceAboard(botAI, bot, order.aboard, order.aboardAt ? &*order.aboardAt : nullptr);
    if (order.flush)
        botAI->GetTravel().FlushMeshMoves(getMSTime());
    if (order.sight)
        SightFloor::Probe(bot, order.sight, order.sightObject);
    if (order.talkFlight)
        TalkFlightHere(botAI, bot, order.talkFlight);
    bool const applied = constrained || remembered || order.skill || order.aboard || order.flush || order.sight ||
                         order.talkFlight || order.forget;
    if (!trip)
        return applied;
    bool const endsAtArrival = TakeArrivalFlag(bot->GetGUID());
    if (order.stop)
    {
        if (!botAI->GetTravel().Trip())
        {
            LOG_INFO("playerbots", "[Route] {} stop: not travelling", bot->GetName());
            return applied;
        }
        botAI->GetTravel().CancelLootInteraction("order");
        RpgStatus::End(botAI, StatusEnd::Outcome::Ordered, {.source = "abort:stopped"});
        return true;
    }

    char const* refusal = nullptr;
    if (order.ghost && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
        refusal = "no ghost";
    else if (!order.ghost && !bot->IsAlive())
        refusal = "dead";
    else if (bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS))
        refusal = "sick";  // a sick bot rests (upkeep §3.5)
    else if (bot->IsInFlight())
        refusal = "in flight";
    else if (bot->GetMap()->Instanceable())
        refusal = "in an instance";
    if (refusal)
    {
        if (order.errand)
            LOG_INFO("playerbots", "[Route] {} errand refused: {}", bot->GetName(), refusal);
        else
            LOG_INFO("playerbots", "[Route] {} travel to {} refused: {}", bot->GetName(), order.place, refusal);
        return applied;
    }
    // A way (questing WQ20) rides on the field order's fields: place "way", minutes the allowance in yards
    if (order.field && order.place == "way")
        return StartWayOrder(botAI, bot, order.dest.GetPositionX(), order.dest.GetPositionY(),
                             order.dest.GetPositionZ(), order.minutes) ||
               applied;
    if (order.field)
        return StartFieldOrder(botAI, bot, order.dest.GetPositionX(), order.dest.GetPositionY(),
                               order.dest.GetPositionZ(), order.minutes, order.detour) ||
               applied;
    if (order.errand)
        return OrderErrand(botAI, bot, *order.errand) || applied;
    if (order.quest)
        return OrderQuest(botAI, bot, order.quest) || applied;
    if (!order.status.empty())
        return TravelOrders::StartStatus(botAI, bot, order) || applied;
    LOG_INFO("playerbots", "[Route] {} travel to {} ({}, {:.0f}, {:.0f}, {:.0f}) ordered", bot->GetName(), order.place,
             order.dest.GetMapId(), order.dest.GetPositionX(), order.dest.GetPositionY(), order.dest.GetPositionZ());
    if (order.ghost)
    {
        // Its end stays unread (TakeGhostTripEnd): the order has no caller, and the next ghost trip replaces it
        bool const begun = RpgStatus::BeginGhostTrip(botAI, order.dest);
        LOG_INFO("playerbots", "[Route] {} ghost trip to {} {}", bot->GetName(), order.place,
                 begun ? "begun" : "refused: one is held, or a failed attempt forbids it");
        return begun || applied;
    }
    botAI->GetTravel().CancelLootInteraction("order");
    RpgStatus::Start(botAI, RpgStatus::TripTo(order.dest, order.place), "order", StatusEnd::Outcome::Ordered);
    if (endsAtArrival)
        if (HeldTrip const* const held = botAI->GetTravel().Trip())
        {
            std::lock_guard<std::mutex> guard(arrivalLock);
            arrivalTrips[bot->GetGUID()] = held->tripId;
        }
    return true;
}

// The bot's order when it may take it now (TestConstraints::TakeNow); the bot's hint stays while its order waits.
// Orders nobody took in time are dropped on any take, and logged: the bot logged out or fought for a minute
bool TakeOrder(PlayerbotAI* botAI, ObjectGuid bot, bool inCombat, TravelOrder& order)
{
    std::lock_guard<std::mutex> guard(travelOrdersLock);
    for (auto it = travelOrders.begin(); it != travelOrders.end();)
    {
        if (GetMSTimeDiffToNow(it->second.postedMs) <= TRAVEL_ORDER_TTL_MS)
        {
            ++it;
            continue;
        }
        LOG_INFO("playerbots", "[Route] order '{}' for bot {} dropped: not taken within {} s", it->second.place,
                 it->first.GetCounter(), TRAVEL_ORDER_TTL_MS / IN_MILLISECONDS);
        TakeArrivalFlag(
            it->first);  // lock order: travelOrdersLock, then arrivalLock (nothing takes them the other way)
        it = travelOrders.erase(it);
    }
    auto const found = travelOrders.find(bot);
    bool const taken = found != travelOrders.end() && TestConstraints::TakeNow(found->second, inCombat);
    bool const waiting = found != travelOrders.end() && !taken;
    if (taken)
    {
        order = std::move(found->second);
        travelOrders.erase(found);
    }
    botAI->SetWork(BotWork::Order, waiting);
    return taken;
}

// A corner walk (TestOrders.h, `route corner`). An entry is written by the bot's map thread, by the world thread that
// posts it and by the search hook on the bot's thread during the order; no call is made while the lock is held
struct CornerWalk
{
    float x = 0.0f, y = 0.0f, z = 0.0f;              // the ordered point
    bool ordered = false;                            // MovePoint was called
    bool judged = false;                             // the order's first search was read: found, the walk goes on
    float lastX = 0.0f, lastY = 0.0f, lastZ = 0.0f;  // the bot's place at its last update
    float mapYards = 0.0f, yards = 0.0f;             // walked since the order: on the map, and with heights
    float searchMapYards = 0.0f;                     // the last search's way on the map
    uint32 searches = 0, status = 0, microseconds = 0, orderedMs = 0;
    uint64 nodes = 0;
    uint32 checked = 0;  // the searches whose way was read against the Ring of Valor's pillars (CheckPillarWay)
};
constexpr float CORNER_ARRIVED_YARDS = 1.5f;
constexpr uint32 CORNER_WALK_TTL_MS = 20 * MINUTE * IN_MILLISECONDS;
constexpr uint32 CORNER_FOUND = 1;  // Acore::CornerPath::Status::FOUND
std::mutex cornerWalksLock;
std::unordered_map<ObjectGuid, CornerWalk> cornerWalks;  // guarded by cornerWalksLock
std::atomic<uint32> cornerWalkCount{0};                  // cornerWalks' size

bool ReadCornerWalk(ObjectGuid bot, CornerWalk& walk)
{
    std::lock_guard<std::mutex> guard(cornerWalksLock);
    auto const found = cornerWalks.find(bot);
    if (found == cornerWalks.end())
        return false;
    walk = found->second;
    return true;
}

void EndCornerWalk(Player* bot, CornerWalk const& walk, char const* source, char const* word)
{
    {
        std::lock_guard<std::mutex> guard(cornerWalksLock);
        cornerWalks.erase(bot->GetGUID());
        cornerWalkCount.store(static_cast<uint32>(cornerWalks.size()), std::memory_order_relaxed);
    }
    LOG_INFO(
        "playerbots",
        "[Route] {} corner {}: walked_map {:.1f} walked {:.1f} search_map {:.1f} searches {} nodes {} search_us {} "
        "seconds {:.1f} end_yd {:.1f}",
        bot->GetName(), word, walk.mapYards, walk.yards, walk.searchMapYards, walk.searches, walk.nodes,
        walk.microseconds, GetMSTimeDiffToNow(walk.orderedMs) / 1000.0f, bot->GetExactDist2d(walk.x, walk.y));
    EventLog::Emit(bot, EventLog::EventType::Travel, source, walk.searches,
                   static_cast<int64_t>(std::lround(walk.mapYards * 10.0f)));
}

// A corner walk in the Ring of Valor (pathing PA157): the way of a new search, from the bot's point on, read against
// the pillars' places (0.5 yd steps). One Travel row per pillar it passes, id = its entry, amount = the search's
// number: corner:over while its pair rests (its top is floor), corner:crosses while it is away (rising, raised or
// lowering)
void CheckPillarWay(Player* bot, uint32 searches)
{
    BattlegroundRV* valor = dynamic_cast<BattlegroundRV*>(bot->GetBattleground());
    if (!valor || bot->movespline->Finalized())
        return;

    constexpr float STEP_YARDS = 0.5f;
    uint16 const away = valor->GetMovingFloorsAway();
    auto const& path = bot->movespline->_Spline().getPoints();
    std::vector<uint32> passed;
    size_t const first = size_t(std::max<int32>(0, bot->movespline->currentPathIdx()));
    for (size_t i = first; i + 1 < path.size(); ++i)
    {
        G3D::Vector3 const from =
            i == first ? G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) : path[i];
        G3D::Vector3 const leg = path[i + 1] - from;
        uint32 const steps = std::max<uint32>(1, uint32(leg.length() / STEP_YARDS));
        for (uint32 step = 0; step <= steps; ++step)
        {
            G3D::Vector3 const at = from + leg * (float(step) / float(steps));
            Position place(at.x, at.y, at.z);
            GameObject* pillar = valor->GetPillarAtPosition(&place);
            if (!pillar || std::find(passed.begin(), passed.end(), pillar->GetEntry()) != passed.end())
                continue;

            passed.push_back(pillar->GetEntry());
            uint32 const entry = pillar->GetEntry();
            uint16 const kind = entry == BG_RV_OBJECT_TYPE_PILAR_1 || entry == BG_RV_OBJECT_TYPE_PILAR_3
                                    ? NAV_MOVING_FLOOR_1
                                    : NAV_MOVING_FLOOR_2;
            char const* source = (away & kind) ? "corner:crosses" : "corner:over";
            LOG_INFO("playerbots", "[Route] {} {}: pillar {} search {} at ({:.1f}, {:.1f}, {:.1f}) away {:#04x}",
                     bot->GetName(), source, entry, searches, at.x, at.y, at.z, away);
            EventLog::Emit(bot, EventLog::EventType::Travel, source, entry, searches);
        }
    }
}

// On the bot's map thread, at every AI update of a bot with a corner walk: the order, then the walk followed to its
// end. True while the walk goes on
bool UpdateCornerWalk(Player* bot)
{
    ObjectGuid const guid = bot->GetGUID();
    CornerWalk walk;
    if (!ReadCornerWalk(guid, walk))
        return false;

    if (!walk.ordered)
    {
        // The engine's own order: one search inside MovePoint, counted to the entry by the hook
        bot->GetMotionMaster()->MovePoint(0, walk.x, walk.y, walk.z, FORCED_MOVEMENT_NONE, 0.0f, 0.0f, true, false);
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        {
            BotMotionRules::Order order;
            order.owner = BotMotionRules::Owner::Test;
            order.place = {walk.x, walk.y, walk.z};
            BotMotion::NoteLaunch(botAI, *bot, order, "route corner");
        }
        {
            std::lock_guard<std::mutex> guard(cornerWalksLock);
            CornerWalk& kept = cornerWalks[guid];
            kept.ordered = true;
            kept.lastX = bot->GetPositionX();
            kept.lastY = bot->GetPositionY();
            kept.lastZ = bot->GetPositionZ();
            kept.orderedMs = getMSTime();
            walk = kept;
        }
    }

    // The order is judged by its first search (pathing PA115d2, G501). MovePoint searches at once for a bot that can
    // move; one that cannot yet (it casts, it is stunned) gets its generator without a search, which then comes
    // with the generator's first update. Until it has come the walk only waits, bounded as every walk below.
    if (!walk.judged && walk.searches)
    {
        if (walk.status != CORNER_FOUND)
        {
            {
                std::lock_guard<std::mutex> guard(cornerWalksLock);
                cornerWalks.erase(guid);
                cornerWalkCount.store(static_cast<uint32>(cornerWalks.size()), std::memory_order_relaxed);
            }
            LOG_INFO("playerbots",
                     "[Route] {} corner noway: status {} searches {} nodes {} search_us {} to ({:.1f}, "
                     "{:.1f}, {:.1f})",
                     bot->GetName(), CornerSearchTally::StatusWord(walk.status), walk.searches, walk.nodes,
                     walk.microseconds, walk.x, walk.y, walk.z);
            EventLog::Emit(bot, EventLog::EventType::Travel, "corner:noway", walk.searches, walk.status);
            return false;
        }
        {
            std::lock_guard<std::mutex> guard(cornerWalksLock);
            cornerWalks[guid].judged = true;
            cornerWalks[guid].checked = walk.searches;
        }
        LOG_INFO("playerbots",
                 "[Route] {} corner order: status found searches {} nodes {} search_us {} search_map "
                 "{:.1f} from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, {:.1f})",
                 bot->GetName(), walk.searches, walk.nodes, walk.microseconds, walk.searchMapYards, walk.lastX,
                 walk.lastY, walk.lastZ, walk.x, walk.y, walk.z);
        EventLog::Emit(bot, EventLog::EventType::Travel, "corner:order", walk.searches,
                       static_cast<int64_t>(std::lround(walk.searchMapYards * 10.0f)));
        CheckPillarWay(bot, walk.searches);
        return true;
    }

    float const dx = bot->GetPositionX() - walk.lastX;
    float const dy = bot->GetPositionY() - walk.lastY;
    float const dz = bot->GetPositionZ() - walk.lastZ;
    {
        std::lock_guard<std::mutex> guard(cornerWalksLock);
        CornerWalk& kept = cornerWalks[guid];
        kept.mapYards += std::sqrt(dx * dx + dy * dy);
        kept.yards += std::sqrt(dx * dx + dy * dy + dz * dz);
        kept.lastX = bot->GetPositionX();
        kept.lastY = bot->GetPositionY();
        kept.lastZ = bot->GetPositionZ();
        walk = kept;
        kept.checked = kept.searches;
    }
    // A search since the last update (a replan: MotionMaster::FloorMoved, a speed change): its way is read too
    if (walk.judged && walk.searches != walk.checked)
        CheckPillarWay(bot, walk.searches);

    if (bot->GetExactDist2d(walk.x, walk.y) <= CORNER_ARRIVED_YARDS)
    {
        EndCornerWalk(bot, walk, "corner:arrived", "arrived");
        return false;
    }
    // On an arc over a connection of its way the order waits below the jump
    MotionMaster* const motion = bot->GetMotionMaster();
    bool const goesOn = motion->IsArcInFlight() || motion->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE;
    if (!goesOn || GetMSTimeDiffToNow(walk.orderedMs) > CORNER_WALK_TTL_MS)
    {
        EndCornerWalk(bot, walk, "corner:stopped", "stopped");
        return false;
    }
    return true;
}
}  // namespace

void TravelOrders::PostCornerWalk(PlayerbotAI* botAI, float x, float y, float z)
{
    {
        std::lock_guard<std::mutex> guard(cornerWalksLock);
        CornerWalk walk;
        walk.x = x;
        walk.y = y;
        walk.z = z;
        cornerWalks[botAI->GetBot()->GetGUID()] = walk;
        cornerWalkCount.store(static_cast<uint32>(cornerWalks.size()), std::memory_order_relaxed);
    }
    botAI->AddWork(BotWork::Order);
}

bool TravelOrders::CornerWalking(PlayerbotAI* botAI)
{
    if (!(botAI->GetWork() & BotWork::Order) || !cornerWalkCount.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> guard(cornerWalksLock);
    return cornerWalks.count(botAI->GetBot()->GetGUID()) != 0;
}

void TravelOrders::CountCornerSearch(uint64 guid, uint32 status, uint64 nodes, uint32 microseconds, float mapYards)
{
    if (!cornerWalkCount.load(std::memory_order_relaxed))
        return;
    std::lock_guard<std::mutex> guard(cornerWalksLock);
    auto const found = cornerWalks.find(ObjectGuid(guid));
    if (found == cornerWalks.end())
        return;
    CornerWalk& walk = found->second;
    ++walk.searches;
    walk.status = status;
    walk.nodes += nodes;
    walk.microseconds += microseconds;
    walk.searchMapYards = mapYards;
}

void TravelOrders::EndAtArrival(PlayerbotAI* botAI)
{
    std::lock_guard<std::mutex> guard(arrivalLock);
    arrivalPosted.insert(botAI->GetBot()->GetGUID());
}

bool TravelOrders::EndsAtArrival(Player const* bot, uint32 tripId)
{
    std::lock_guard<std::mutex> guard(arrivalLock);
    auto const found = arrivalTrips.find(bot->GetGUID());
    return found != arrivalTrips.end() && found->second == tripId;
}

void TravelOrders::Post(PlayerbotAI* botAI, TravelOrder order)
{
    std::lock_guard<std::mutex> guard(travelOrdersLock);
    // A hold and a trip posted before the bot's next update both stay (TestConstraints::Merge)
    auto const [it, added] = travelOrders.try_emplace(botAI->GetBot()->GetGUID(), order);
    if (!added)
        TestConstraints::Merge(it->second, std::move(order));
    botAI->AddWork(BotWork::Order);
}

bool TravelOrders::TakeAndApply(PlayerbotAI* botAI, Player* bot)
{
    if (!(botAI->GetWork() & BotWork::Order))
        return false;
    // A corner walk is ordered and followed here; it keeps the work bit, which TakeOrder clears when no order waits
    bool const walking = cornerWalkCount.load(std::memory_order_relaxed) && UpdateCornerWalk(bot);
    TravelOrder order;
    bool const taken = TakeOrder(botAI, bot->GetGUID(), bot->IsInCombat(), order);
    if (walking)
        botAI->AddWork(BotWork::Order);
    return taken && ApplyTravelOrder(botAI, bot, order);
}
