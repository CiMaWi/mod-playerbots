/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Steering.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CellImpl.h"
#include "Chat.h"
#include "Creature.h"
#include "GridNotifiers.h"
#include "Log.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "MovementGenerator.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"

namespace Steering
{
namespace
{
using SteeringRules::Entry;

// An order under way is renewed when this little of it is left: a step and a margin, so a late update finds the bot
// still moving (§7: the order is two to three steps long)
constexpr std::uint32_t RENEW_MS = STEP_MS + 50;
// The test source renews its entries at every step with this lapse; a source that stops renewing lapses by it
constexpr std::uint32_t RENEW_LAPSE_MS = 1000;
// "Hold still": within a fraction of a yard of the bot's own point (§4)
constexpr float HOLD_STILL_YARDS = 0.3f;
// The layer's own order is known by its end
constexpr float SAME_END_YARDS = 0.1f;
// A test post its constraint never reached is dropped (as TravelOrders drops an order not taken in a minute)
constexpr std::uint32_t POST_TTL_MS = 60 * 1000;
constexpr float DEGREE = SteeringRules::TWO_PI / 360.0f;

// Server-wide counters (§13); refused raw orders stay 0 until the refusal (AS5c)
std::atomic<std::uint64_t> stepsAll{0};
std::atomic<std::uint64_t> ordersAll{0};
std::atomic<std::uint64_t> groundAll{0};
std::atomic<std::uint64_t> refusedRawAll{0};

// The four rows (§13), named once
PerformanceData* Row(int which)
{
    static PerformanceData* const nearRow = sPerfMonitor.acquire(PERF_MON_VALUE, "steering near");
    static PerformanceData* const decideRow = sPerfMonitor.acquire(PERF_MON_VALUE, "steering decide");
    static PerformanceData* const groundRow = sPerfMonitor.acquire(PERF_MON_VALUE, "steering ground");
    static PerformanceData* const orderRow = sPerfMonitor.acquire(PERF_MON_VALUE, "steering order");
    if (!PerfMonitor::IsEnabled())
        return nullptr;
    switch (which)
    {
        case 0:
            return nearRow;
        case 1:
            return decideRow;
        case 2:
            return groundRow;
        default:
            return orderRow;
    }
}

// The test source's posts: `aw steer` on the world thread, taken on the bot's map thread at its next update
struct Item
{
    enum class What : std::uint8_t
    {
        Place,    // place <x> <y> <range>
        Away,     // away <degrees> <yards> <range>: a place from where the bot stands at the take
        Farther,  // farther <entry> <yards>: the nearest creature of the entry, at the take
        Within,   // within <entry> <yards>
        Hold      // hold: still, at the bot's place at the take
    };
    What what = What::Place;
    float a = 0.0f;
    float b = 0.0f;
    float c = 0.0f;
    std::uint32_t entry = 0;
};

struct Post
{
    bool clear = false;
    bool once = false;
    std::uint32_t lapseMs = 0;
    std::vector<Item> items;
    std::uint32_t postedMs = 0;
};

std::mutex postsLock;
std::unordered_map<std::uint64_t, std::vector<Post>> posts;
std::atomic<std::uint32_t> postCount{0};

Store& StoreOf(PlayerbotAI* botAI)
{
    if (!botAI->steering)
        botAI->steering = std::make_unique<Store>();
    return *botAI->steering;
}

// Death, a teleport, a change of map (§10): the list and the test source's entries go
void Empty(Store& store)
{
    SteeringRules::Empty(store.list);
    store.testCount = 0;
    store.testRenew = false;
    store.memory = SteeringRules::Memory{};
    store.ordered = false;
    store.last.report = SteeringRules::Report{};
    store.last.decision = SteeringRules::Decision{};
}

bool CanMove(Unit const* unit)
{
    return unit->IsAlive() && !unit->IsRooted() &&
           !unit->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING);
}

// Walk, run or mounted as it moves now, with the effects on it (the engine's speeds); 0 if it cannot move
float AllowedSpeed(Unit const* unit)
{
    if (!CanMove(unit))
        return 0.0f;
    return unit->GetSpeed(unit->IsWalking() ? MOVE_WALK : MOVE_RUN);
}

bool CastsByClass(std::uint8_t playerClass)
{
    return playerClass == CLASS_HUNTER || playerClass == CLASS_MAGE || playerClass == CLASS_PRIEST ||
           playerClass == CLASS_WARLOCK || playerClass == CLASS_DRUID || playerClass == CLASS_SHAMAN;
}

// One grid visit of the near radius: enemies, and the units an entry names (§3); the nearest UNITS_MAX are kept
struct NearWorker
{
    Player* bot;
    std::array<std::uint64_t, SteeringRules::LIST_MAX> named{};
    std::size_t namedCount = 0;
    std::array<Unit*, SteeringRules::UNITS_MAX> kept{};
    std::array<float, SteeringRules::UNITS_MAX> keptDistance{};
    std::size_t keptCount = 0;

    void Visit(PlayerMapType& m)
    {
        for (PlayerMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
            Offer(itr->GetSource());
    }

    void Visit(CreatureMapType& m)
    {
        for (CreatureMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
            Offer(itr->GetSource());
    }

    template <class NOT_INTERESTED>
    void Visit(GridRefMgr<NOT_INTERESTED>&)
    {
    }

    bool Named(std::uint64_t id) const
    {
        for (std::size_t i = 0; i < namedCount; ++i)
            if (named[i] == id)
                return true;
        return false;
    }

    // An enemy: a creature that would attack the bot on sight (none attacks a unit immune to creatures) or fights the
    // bot's side; a hostile player or pet
    bool Enemy(Unit* unit, Creature* creature) const
    {
        if ((creature && creature->IsTrigger()) || unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) ||
            unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2))
            return false;
        bool const hostile = unit->IsHostileTo(bot);
        if (unit->IsControlledByPlayer())
            return hostile;
        Unit* victim = unit->GetVictim();
        if (unit->IsInCombat() && victim && (victim == bot || victim->IsFriendlyTo(bot)))
            return true;
        return hostile && creature && !bot->IsImmuneToNPC() && creature->HasReactState(REACT_AGGRESSIVE) &&
               !creature->IsCivilian() && !creature->IsImmuneToPC() && !unit->IsCritter();
    }

    void Offer(Unit* unit)
    {
        if (unit == bot || !unit->IsInWorld() || !unit->IsAlive() || !unit->InSamePhase(bot))
            return;
        float const distance = unit->GetExactDist2d(bot);
        if (distance > NEAR_YARDS)
            return;
        bool const isNamed = Named(unit->GetGUID().GetRawValue());
        if (!isNamed && (!Enemy(unit, unit->ToCreature()) || !bot->CanSeeOrDetect(unit)))
            return;
        // A named unit is kept before any other
        float const rank = isNamed ? -1.0f : distance;
        if (keptCount < kept.size())
        {
            kept[keptCount] = unit;
            keptDistance[keptCount++] = rank;
            return;
        }
        std::size_t farthest = 0;
        for (std::size_t i = 1; i < keptCount; ++i)
            if (keptDistance[i] > keptDistance[farthest])
                farthest = i;
        if (rank < keptDistance[farthest])
        {
            kept[farthest] = unit;
            keptDistance[farthest] = rank;
        }
    }
};

SteeringRules::Unit Describe(Player* bot, Unit* unit)
{
    SteeringRules::Unit seen;
    Creature* creature = unit->ToCreature();
    Player* player = unit->ToPlayer();
    bool const pet = !player && unit->IsControlledByPlayer();
    bool const npc = creature && !pet;
    seen.id = unit->GetGUID().GetRawValue();
    seen.side =
        !unit->IsHostileTo(bot) && unit->IsFriendlyTo(bot) ? SteeringRules::Side::Ally : SteeringRules::Side::Enemy;
    seen.x = unit->GetPositionX();
    seen.y = unit->GetPositionY();
    seen.z = unit->GetPositionZ();
    seen.facing = unit->GetOrientation();
    seen.allowedSpeed = AllowedSpeed(unit);

    // The direction of the server's current move; a client's player from its movement keys and facing
    Movement::MoveSpline const* spline = unit->movespline;
    if (spline && spline->Initialized() && !spline->Finalized())
    {
        G3D::Vector3 const next = spline->CurrentDestination();
        float const dx = next.x - seen.x;
        float const dy = next.y - seen.y;
        if (dx * dx + dy * dy > 0.01f)
        {
            seen.moving = true;
            seen.moveAngle = std::atan2(dy, dx);
        }
    }
    else if (player)
    {
        float const ahead = (unit->HasUnitMovementFlag(MOVEMENTFLAG_FORWARD) ? 1.0f : 0.0f) -
                            (unit->HasUnitMovementFlag(MOVEMENTFLAG_BACKWARD) ? 1.0f : 0.0f);
        float const left = (unit->HasUnitMovementFlag(MOVEMENTFLAG_STRAFE_LEFT) ? 1.0f : 0.0f) -
                           (unit->HasUnitMovementFlag(MOVEMENTFLAG_STRAFE_RIGHT) ? 1.0f : 0.0f);
        if (ahead != 0.0f || left != 0.0f)
        {
            seen.moving = true;
            seen.moveAngle = seen.facing + std::atan2(left, ahead);
        }
    }

    Unit* victim = unit->GetVictim();
    if (seen.side == SteeringRules::Side::Enemy)
        seen.targetsBot = player ? player->GetTarget() == bot->GetGUID() : victim == bot;
    if (creature && creature->IsInEvadeMode())
        seen.state = SteeringRules::UnitState::RunsHome;
    else if (unit->IsInCombat() && victim)
        seen.state = victim == bot ? SteeringRules::UnitState::FightsBot : SteeringRules::UnitState::FightsOther;

    // The engine's proximity aggro (Creature::CanStartAttack), as the first plan reads it (Awareness.cpp)
    if (npc && !bot->IsImmuneToNPC() && unit->IsHostileTo(bot) && creature->HasReactState(REACT_AGGRESSIVE) &&
        !creature->IsCivilian() && !creature->IsImmuneToPC())
        seen.aggroReach = creature->GetAggroRange(bot) + creature->m_CombatDistance;
    seen.strikeReach = unit->GetMeleeRange(bot);
    seen.attacksFromRange = player ? CastsByClass(player->getClass()) : unit->GetMaxPower(POWER_MANA) > 0;

    // Home (§4): the idle generator's reset point (a patroller: where it left its path), else the home position
    seen.homeX = seen.x;
    seen.homeY = seen.y;
    if (npc)
    {
        float x = 0.0f, y = 0.0f, z = 0.0f, o = 0.0f;
        MovementGenerator* idle = creature->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_IDLE);
        if (!idle || !idle->GetResetPosition(x, y, z))
            creature->GetHomePosition(x, y, z, o);
        seen.homeX = x;
        seen.homeY = y;
    }
    return seen;
}

void FillNear(Player* bot, Store& store)
{
    PerfMonitorScope const scope(Row(0));
    NearWorker worker{bot};
    for (std::size_t i = 0; i < store.list.count; ++i)
    {
        Entry const& entry = store.list.entries[i];
        if (entry.anchor != SteeringRules::Anchor::Point && entry.unitId && worker.namedCount < worker.named.size() &&
            !worker.Named(entry.unitId))
            worker.named[worker.namedCount++] = entry.unitId;
    }
    Cell::VisitObjects(bot, worker, NEAR_YARDS);
    store.unitCount = worker.keptCount;
    for (std::size_t i = 0; i < worker.keptCount; ++i)
        store.units[i] = Describe(bot, worker.kept[i]);
}

bool OwnOrderRuns(Player* bot, Store const& store)
{
    Movement::MoveSpline const* spline = bot->movespline;
    if (!store.ordered || spline->Finalized())
        return false;
    G3D::Vector3 const end = spline->FinalDestination();
    float const dx = end.x - store.orderX;
    float const dy = end.y - store.orderY;
    return dx * dx + dy * dy < SAME_END_YARDS * SAME_END_YARDS;
}

// The order (§7): on a change of the decision or when the order under way is nearly used up, a bare straight move to
// the end the ground gave; a decision to stand stops a moving bot once
void Order(Player* bot, Store& store, SteeringRules::Decision const& decision)
{
    PerfMonitorScope const scope(Row(3));
    if (decision.move == SteeringRules::Move::Stand)
    {
        if (!bot->movespline->Finalized() && !store.stopped)
        {
            bot->StopMoving();
            store.stopped = true;
            ++store.stops;
        }
        store.ordered = false;
        return;
    }
    if (decision.move != SteeringRules::Move::Go)
        return;
    if (OwnOrderRuns(bot, store) && decision.candidate == store.orderedCandidate &&
        bot->movespline->Duration() - bot->movespline->timePassed() > static_cast<std::int32_t>(RENEW_MS))
        return;

    // A generator still on the stack (chase, follow, point) would overwrite the spline at its next update
    MotionMaster* motion = bot->GetMotionMaster();
    if (motion->GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE)
        motion->Clear();
    Movement::MoveSplineInit init(bot);
    init.MoveTo(decision.endX, decision.endY, decision.endZ, false, false);
    if (!init.Launch())
    {
        ++store.refusedLaunches;
        store.ordered = false;
        return;
    }
    store.ordered = true;
    store.stopped = false;
    store.orderedCandidate = decision.candidate;
    store.orderX = decision.endX;
    store.orderY = decision.endY;
    store.orderZ = decision.endZ;
    ++store.orders;
    ordersAll.fetch_add(1, std::memory_order_relaxed);
}

void Step(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t now)
{
    store.due = false;
    store.nextStepMs = now + STEP_MS;
    if (store.testRenew && store.testCount && TestConstraints::Steers(botAI->testConstraints))
        SteeringRules::Replace(store.list, SourceValue(Source::Test), store.testEntries.data(), store.testCount, now,
                               RENEW_LAPSE_MS);
    SteeringRules::Lapse(store.list, now);
    if (!SteeringRules::Active(store.list))
    {
        // The lapse: the layer's own order under way ends with it
        if (OwnOrderRuns(bot, store))
        {
            bot->StopMoving();
            ++store.stops;
        }
        Empty(store);
        return;
    }
    ++store.steps;
    if (store.steps > 1)
    {
        store.walkedYards += bot->GetExactDist2d(store.lastX, store.lastY);
        if (!bot->movespline->Finalized())
            store.movingMs += getMSTimeDiff(store.lastStepMs, now);
    }
    store.lastX = bot->GetPositionX();
    store.lastY = bot->GetPositionY();
    store.lastStepMs = now;
    stepsAll.fetch_add(1, std::memory_order_relaxed);
    FillNear(bot, store);

    SteeringRules::Input in;
    in.bot.x = bot->GetPositionX();
    in.bot.y = bot->GetPositionY();
    in.bot.facing = bot->GetOrientation();
    in.bot.canMove = CanMove(bot) && !bot->IsInFlight() && !bot->GetVehicle();
    in.bot.speed = in.bot.canMove ? AllowedSpeed(bot) : 0.0f;
    in.units = store.units.data();
    in.unitCount = store.unitCount;
    in.entries = store.list.entries.data();
    in.entryCount = store.list.count;
    in.defaultRank = RankValue(Rank::DefaultKeepOut);
    in.memory = store.memory;
    in.nowMs = now;

    G3D::Vector3 const from(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    auto ground = [bot, &from](float angle, float yards)
    {
        PerfMonitorScope const scope(Row(2));
        PathGenerator::StraightLine const line = PathGenerator::StraightStep(bot, from, angle, yards);
        SteeringRules::GroundAnswer answer;
        switch (line.ground)
        {
            case Acore::Straight::Ground::FLOOR:
                answer.status = SteeringRules::Ground::Floor;
                break;
            case Acore::Straight::Ground::NO_FLOOR:
                answer.status = SteeringRules::Ground::NoFloor;
                break;
            default:
                answer.status = SteeringRules::Ground::Unknown;
                break;
        }
        answer.reached = line.yards;
        answer.endX = line.end.x;
        answer.endY = line.end.y;
        answer.endZ = line.end.z;
        return answer;
    };
    {
        PerfMonitorScope const scope(Row(1));
        store.last = SteeringRules::Decide(in, ground);
    }
    store.stepped = true;
    store.memory = store.last.memory;
    store.groundTests += store.last.groundTests;
    groundAll.fetch_add(store.last.groundTests, std::memory_order_relaxed);
    Order(bot, store, store.last.decision);
}

// The test source takes its posts: a set waits for its constraint (posted with it), a clear never does
void TakePosts(PlayerbotAI* botAI, Player* bot, std::uint32_t now)
{
    std::vector<Post> taken;
    {
        std::lock_guard<std::mutex> guard(postsLock);
        auto const found = posts.find(bot->GetGUID().GetRawValue());
        if (found == posts.end())
            return;
        std::vector<Post>& waiting = found->second;
        bool const steers = TestConstraints::Steers(botAI->testConstraints);
        std::vector<Post> left;
        for (Post& post : waiting)
        {
            if (post.clear || steers)
                taken.push_back(std::move(post));
            else if (getMSTimeDiff(post.postedMs, now) < POST_TTL_MS)
                left.push_back(std::move(post));
        }
        waiting = std::move(left);
        if (waiting.empty())
        {
            posts.erase(found);
            postCount.store(static_cast<std::uint32_t>(posts.size()), std::memory_order_relaxed);
        }
    }
    for (Post const& post : taken)
    {
        if (post.clear)
        {
            if (botAI->steering)
            {
                botAI->steering->testCount = 0;
                botAI->steering->testRenew = false;
                Clear(botAI, Source::Test);
            }
            continue;
        }
        std::array<Entry, SteeringRules::LIST_MAX> entries{};
        std::size_t count = 0;
        for (Item const& item : post.items)
        {
            if (count == entries.size())
                break;
            Entry entry;
            entry.kind = SteeringRules::Kind::Within;
            switch (item.what)
            {
                case Item::What::Place:
                    entry.x = item.a;
                    entry.y = item.b;
                    entry.range = item.c;
                    entry.rank = RankValue(Rank::TestPlace);
                    break;
                case Item::What::Away:
                {
                    float const angle = item.a * DEGREE;
                    entry.x = bot->GetPositionX() + std::cos(angle) * item.b;
                    entry.y = bot->GetPositionY() + std::sin(angle) * item.b;
                    entry.range = item.c;
                    entry.rank = RankValue(Rank::TestPlace);
                    break;
                }
                case Item::What::Hold:
                    entry.x = bot->GetPositionX();
                    entry.y = bot->GetPositionY();
                    entry.range = HOLD_STILL_YARDS;
                    entry.rank = RankValue(Rank::TestHoldStill);
                    break;
                case Item::What::Farther:
                case Item::What::Within:
                {
                    Creature* creature = bot->FindNearestCreature(item.entry, NEAR_YARDS);
                    if (!creature)
                    {
                        LOG_INFO("playerbots", "[AW] {} steer: no creature {} within {} yd", bot->GetName(), item.entry,
                                 NEAR_YARDS);
                        continue;
                    }
                    entry.anchor = SteeringRules::Anchor::Unit;
                    entry.unitId = creature->GetGUID().GetRawValue();
                    entry.kind = item.what == Item::What::Farther ? SteeringRules::Kind::FartherThan
                                                                  : SteeringRules::Kind::Within;
                    entry.range = item.a;
                    entry.rank = RankValue(item.what == Item::What::Farther ? Rank::TestKeepOut : Rank::TestBand);
                    break;
                }
            }
            entries[count++] = entry;
        }
        if (!count)
            continue;
        Set(botAI, Source::Test, entries.data(), count, post.once ? post.lapseMs : RENEW_LAPSE_MS);
        Store& store = *botAI->steering;
        std::copy_n(entries.begin(), count, store.testEntries.begin());
        store.testCount = post.once ? 0 : count;
        store.testRenew = !post.once;
        LOG_INFO("playerbots", "[AW] {} steer: {} entries taken{}", bot->GetName(), count,
                 post.once ? " with one lifetime" : ", renewed");
    }
}

bool PostWaits(std::uint64_t guid)
{
    std::lock_guard<std::mutex> guard(postsLock);
    return posts.count(guid) != 0;
}

char const* StateName(SteeringRules::State state)
{
    switch (state)
    {
        case SteeringRules::State::Inactive:
            return "inactive";
        case SteeringRules::State::Held:
            return "held";
        case SteeringRules::State::Pressed:
            return "pressed";
        case SteeringRules::State::Blocked:
            return "blocked";
        case SteeringRules::State::NoProgress:
            return "no progress";
        case SteeringRules::State::CannotMove:
            return "cannot move";
        case SteeringRules::State::NoGround:
            return "no ground";
    }
    return "?";
}

char const* RankName(std::uint8_t rank)
{
    switch (static_cast<Rank>(rank))
    {
        case Rank::TestKeepOut:
            return "TestKeepOut";
        case Rank::TestHoldStill:
            return "TestHoldStill";
        case Rank::DefaultKeepOut:
            return "DefaultKeepOut";
        case Rank::TestBand:
            return "TestBand";
        case Rank::TestPlace:
            return "TestPlace";
        default:
            return "?";
    }
}

std::string EntryText(Entry const& entry, SteeringRules::EntryReport const& report)
{
    std::string text = RankName(entry.rank);
    text += entry.source == SteeringRules::DEFAULT_SOURCE ? " (default)" : "";
    if (entry.anchor == SteeringRules::Anchor::Point)
        text += Acore::StringFormat(" point {:.1f} {:.1f}", entry.x, entry.y);
    else
        text += Acore::StringFormat(" unit {}", ObjectGuid(entry.unitId).ToString());
    switch (entry.kind)
    {
        case SteeringRules::Kind::FartherThan:
            text += Acore::StringFormat(" farther than {:.1f}", entry.range);
            break;
        case SteeringRules::Kind::Within:
            text += Acore::StringFormat(" within {:.1f}", entry.range);
            break;
        default:
            text += " override";
            break;
    }
    switch (report.state)
    {
        case SteeringRules::EntryState::Holds:
            return text + ": holds";
        case SteeringRules::EntryState::BreaksIn:
            return text + Acore::StringFormat(": breaks in {:.1f} s", report.seconds);
        case SteeringRules::EntryState::Broken:
            return text + Acore::StringFormat(": broken by {:.1f} yd, {}", report.yards,
                                              report.closing ? "closing" : "opening");
        case SteeringRules::EntryState::NoAnchor:
            return text + ": no anchor";
        case SteeringRules::EntryState::Override:
            return text + ": override";
    }
    return text;
}

std::vector<std::string> PrintLines(PlayerbotAI* botAI, Player* bot, std::string_view tag)
{
    std::vector<std::string> lines;
    std::string const name = tag.empty() ? bot->GetName() : bot->GetName() + " " + std::string(tag);
    std::string const all =
        Acore::StringFormat("server: steps {} orders {} ground tests {} raw orders denied {}", stepsAll.load(),
                            ordersAll.load(), groundAll.load(), refusedRawAll.load());
    Store const* store = botAI->steering.get();
    if (!store)
    {
        lines.push_back(Acore::StringFormat("[AW] {} steer: no store (never steered); {}", name, all));
        return lines;
    }
    SteeringRules::Output const& last = store->last;
    SteeringRules::Decision const& decision = last.decision;
    char const* move = decision.move == SteeringRules::Move::Go      ? "go"
                       : decision.move == SteeringRules::Move::Stand ? "stand"
                                                                     : "none";
    lines.push_back(Acore::StringFormat(
        "[AW] {} steer: active {} state {} at {:.1f} {:.1f} moving {} list {} units {} decision {} {:.0f} deg "
        "{:.1f} yd quiet {} ms stuck {} ms; steps {} orders {} stops {} ground tests {} launches lost {} walked {:.1f} "
        "yd "
        "moving {} ms; {}",
        name, SteeringRules::Active(store->list) ? "true" : "false", StateName(last.report.state), bot->GetPositionX(),
        bot->GetPositionY(), bot->movespline->Finalized() ? "no" : "yes", store->list.count, store->unitCount, move,
        decision.angle / DEGREE, decision.yards, last.report.quietMs, last.report.stuckMs, store->steps, store->orders,
        store->stops, store->groundTests, store->refusedLaunches, store->walkedYards, store->movingMs, all));
    if (!SteeringRules::Active(store->list))
        return lines;
    SteeringRules::Prepared const& prepared = last.prepared;
    for (std::size_t i = 0; i < prepared.entryCount; ++i)
        lines.push_back(Acore::StringFormat("[AW] {} steer entry {}: {}", bot->GetName(), i,
                                            EntryText(prepared.entries[i], last.report.entries[i])));
    return lines;
}

bool ParseFloat(std::vector<std::string_view> const& words, std::size_t& at, float& value)
{
    if (at >= words.size())
        return false;
    std::string const word(words[at++]);
    char* end = nullptr;
    value = std::strtof(word.c_str(), &end);
    return end && !*end;
}

bool ParseItems(std::vector<std::string_view> const& words, std::size_t at, Post& post)
{
    if (at < words.size() && words[at] == "once")
    {
        float ms = 0.0f;
        ++at;
        if (!ParseFloat(words, at, ms) || ms <= 0.0f)
            return false;
        post.once = true;
        post.lapseMs = static_cast<std::uint32_t>(ms);
    }
    while (at < words.size())
    {
        Item item;
        std::string_view const what = words[at++];
        if (what == "place" || what == "away")
        {
            item.what = what == "place" ? Item::What::Place : Item::What::Away;
            if (!ParseFloat(words, at, item.a) || !ParseFloat(words, at, item.b) || !ParseFloat(words, at, item.c))
                return false;
        }
        else if (what == "farther" || what == "within")
        {
            item.what = what == "farther" ? Item::What::Farther : Item::What::Within;
            float entry = 0.0f;
            if (!ParseFloat(words, at, entry) || entry <= 0.0f || !ParseFloat(words, at, item.a))
                return false;
            item.entry = static_cast<std::uint32_t>(entry);
        }
        else if (what == "hold")
            item.what = Item::What::Hold;
        else
            return false;
        post.items.push_back(item);
    }
    return !post.items.empty() && post.items.size() <= SteeringRules::LIST_MAX;
}
}  // namespace

void Set(PlayerbotAI* botAI, Source source, Entry const* entries, std::size_t count, std::uint32_t lapseMs)
{
    Store& store = StoreOf(botAI);
    // An empty list takes the bot's map now: a store kept since entries on another map or instance must not empty the
    // new ones at the next update
    if (!SteeringRules::Active(store.list))
    {
        Player* bot = botAI->GetBot();
        store.mapId = bot->GetMapId();
        store.instanceId = bot->GetInstanceId();
    }
    SteeringRules::Replace(store.list, SourceValue(source), entries, count, getMSTime(), lapseMs);
    store.due = true;
    botAI->AddWork(BotWork::Steer);
}

void Clear(PlayerbotAI* botAI, Source source)
{
    if (!botAI->steering)
        return;
    SteeringRules::Clear(botAI->steering->list, SourceValue(source));
    botAI->steering->due = true;
}

SteeringRules::Report const* Read(PlayerbotAI const* botAI)
{
    return botAI->steering ? &botAI->steering->last.report : nullptr;
}

bool Active(PlayerbotAI const* botAI) { return botAI->steering && SteeringRules::Active(botAI->steering->list); }

void Update(PlayerbotAI* botAI, Player* bot)
{
    std::uint32_t const now = getMSTime();
    if (postCount.load(std::memory_order_relaxed))
        TakePosts(botAI, bot, now);
    if (Store* store = botAI->steering.get())
    {
        if (!bot->IsAlive() || bot->GetMapId() != store->mapId || bot->GetInstanceId() != store->instanceId)
        {
            Empty(*store);
            store->mapId = bot->GetMapId();
            store->instanceId = bot->GetInstanceId();
        }
        if (store->due || SteeringRules::Ended(store->nextStepMs, now))
            Step(botAI, bot, *store, now);
        if (SteeringRules::Active(store->list))
            return;
    }
    botAI->EndWork(BotWork::Steer);
    if (postCount.load(std::memory_order_relaxed) && PostWaits(bot->GetGUID().GetRawValue()))
        botAI->AddWork(BotWork::Steer);
}

void Teleported(PlayerbotAI* botAI)
{
    if (botAI->steering)
        Empty(*botAI->steering);
}

bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    Player* bot = botAI->GetBot();
    std::vector<std::string_view> words;
    for (std::size_t at = 0; at < rest.size();)
    {
        std::size_t const start = rest.find_first_not_of(' ', at);
        if (start == std::string_view::npos)
            break;
        std::size_t const end = std::min(rest.find(' ', start), rest.size());
        words.push_back(rest.substr(start, end - start));
        at = end;
    }

    // The print reads the store here: console commands and the map updates run in different phases of the tick. Its
    // tag tells two prints of one scenario step apart
    if (words.empty() || words[0] == "print")
    {
        for (std::string const& line : PrintLines(botAI, bot, words.size() > 1 ? words[1] : std::string_view()))
        {
            handler->PSendSysMessage("{}", line);
            LOG_INFO("playerbots", "{}", line);
        }
        return true;
    }

    Post post;
    post.postedMs = getMSTime();
    if (words[0] == "clear")
        post.clear = true;
    else if (words[0] != "set" || !ParseItems(words, 1, post))
    {
        handler->SendErrorMessage(
            "Usage: .playerbots aw steer <bot> [print [<tag>] | clear | set [once <ms>] <item> ..]; items: place <x> "
            "<y> <range> | "
            "away <degrees> <yd> <range> | farther <entry> <yd> | within <entry> <yd> | hold");
        return false;
    }
    bool const clear = post.clear;
    {
        std::lock_guard<std::mutex> guard(postsLock);
        posts[bot->GetGUID().GetRawValue()].push_back(std::move(post));
        postCount.store(static_cast<std::uint32_t>(posts.size()), std::memory_order_relaxed);
    }
    botAI->AddWork(BotWork::Steer);
    if (!clear)
    {
        // The constraints with the entries: the post waits for steer, the bot's own AI stays still under passive
        TravelOrder order;
        order.on = TestConstraints::PASSIVE | TestConstraints::STEER;
        order.place = "aw steer";
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
    }
    handler->PSendSysMessage("AW steer: {} {} posted; `playerbots aw steer {}` prints the report", bot->GetName(),
                             std::string(rest), bot->GetName());
    return true;
}
}  // namespace Steering
