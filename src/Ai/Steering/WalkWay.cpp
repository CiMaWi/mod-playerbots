/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WalkWay.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BotTravel.h"
#include "CombatTarget.h"
#include "EngineRules.h"
#include "GameTime.h"
#include "Map.h"
#include "MapCollisionData.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PullBudgetRules.h"
#include "SteeringStore.h"
#include "ThreatWalkRules.h"
#include "Timer.h"
#include "WayCircleRules.h"

namespace Steering
{
namespace
{
using WayRoundRules::Spot;
using Clock = std::chrono::steady_clock;

enum RowOf : std::uint8_t
{
    ROW_FLOOR,     // the floor's points, about once every 15 yd of a walk
    ROW_LOOK,      // a step of the choice without its questions, and the test whether the walk source starts
    ROW_MARKING,   // the judgements of one look
    ROW_QUESTION,  // the search, its ground questions included
    ROW_CELLS,     // the floor's cells, inside ROW_FLOOR
    ROWS
};

PerformanceData* Row(RowOf which)
{
    static std::array<PerformanceData*, ROWS> const rows{sPerfMonitor.acquire(PERF_MON_VALUE, "steering way floor"),
                                                         sPerfMonitor.acquire(PERF_MON_VALUE, "steering way look"),
                                                         sPerfMonitor.acquire(PERF_MON_VALUE, "steering way marking"),
                                                         sPerfMonitor.acquire(PERF_MON_VALUE, "steering way question"),
                                                         sPerfMonitor.acquire(PERF_MON_TOTAL, "steering floor cells")};
    if (!PerfMonitor::IsEnabled())
        return nullptr;
    return rows[which];
}

void ReadFloor(Player* bot, Spot const& at, WayRoundRules::Floor& floor)
{
    PerfMonitorScope const scope(Row(ROW_FLOOR));
    PathRegion disc;
    disc.centre = G3D::Vector3(at.x, at.y, at.z);
    disc.greatest = WayRoundRules::FLOOR_RADIUS_YARDS;
    disc.below = WayCircleRules::FLOOR_BAND_YARDS;
    disc.above = WayCircleRules::FLOOR_BAND_YARDS;
    Map* const map = bot->GetMap();
    std::vector<PathRegion::Point> found =
        PathGenerator::FloorPoints(map, disc, WayRoundRules::FLOOR_STEP_YARDS, WayCircleRules::LatticeOffset(at.x),
                                   WayCircleRules::LatticeOffset(at.y));
    WayCircleRules::CutByHeight(found, at.z, [](PathRegion::Point const& point) { return point.at.z; });

    MMAP::MeshTables const* const tables = map->GetMapCollisionData().GetMMapData().GetMeshTables();
    auto const same = [tables](dtPolyRef a, dtPolyRef b) { return !tables || tables->cornerFloor.Same(a, b); };
    WayCircleRules::Pieces<dtPolyRef, decltype(same)> pieces(same);
    std::vector<WayRoundRules::FloorPoint> points;
    points.reserve(found.size());
    for (PathRegion::Point const& point : found)
        points.push_back({{point.at.x, point.at.y, point.at.z}, pieces.Of(point.ref)});
    {
        PerfMonitorScope const cells(Row(ROW_CELLS));
        floor.Build(at, points.data(), points.size());
    }
}

// ---- The judgements of one step

struct Marker
{
    PlayerbotAI* botAI;
    Player* bot;
    Store const& store;
    WayStore& way;
    WayRoundRules::Input const& in;
    std::uint32_t now;
    float pace = 0.0f;
    float petYards = -1.0f;

    bool Bare(std::size_t c) const { return (way.noted | way.players) >> c & 1u; }

    void Judge(WayMark& mark, std::uint64_t id)
    {
        // The attack door refuses one the engine dropped or the bot left as out of reach while its mark holds, and
        // no pull of it is asked about; the unit is looked up for a running mark alone
        std::uint64_t const nowMs = static_cast<std::uint64_t>(GameTime::GetGameTimeMS().count());
        Unit* const unit =
            botAI->EngineDropMarks().Holds(id, nowMs) ? ObjectAccessor::GetUnit(*bot, ObjectGuid(id)) : nullptr;
        bool const refused = unit && CombatTarget::Marked(botAI, unit);
        AwarenessRules::TargetAnswer const answer =
            Awareness::JudgeTarget(botAI, id, refused ? Awareness::PullAsk::None : Awareness::PullAsk::Kept);
        mark = WayMark{};
        mark.id = id;
        mark.judged = true;
        mark.pull = !answer.take && answer.planned && answer.pull;
        mark.take = (answer.take || mark.pull) && !refused;
        mark.asks = answer.asks;
        mark.unknown = answer.reason == AwarenessRules::TargetReason::Unknown && !answer.asks;
        if (mark.take)
        {
            if (pace <= 0.0f)
                pace = Awareness::MealPace(botAI);
            mark.fightSeconds =
                AwarenessRules::FightPriceOf(Awareness::FightSeconds(botAI) * answer.raise,
                                             mark.pull ? answer.points.healthLost : answer.healthLost, pace);
            // From where it is noticed to where it fights, and back to its way
            if (mark.pull)
                mark.fightSeconds +=
                    2.0f *
                    WayRoundRules::Yards({answer.points.openX, answer.points.openY, answer.points.openZ},
                                         {answer.points.standX, answer.points.standY, answer.points.standZ}) /
                    in.speed;
        }
    }

    // The circle as its mark says; true when its pull may be asked about
    bool Put(std::size_t c)
    {
        WayRoundRules::Circle& circle = way.circles[c];
        WayMark const& mark = way.marks[c];
        if (petYards < 0.0f)
            petYards = way.players ? PetYards(bot) : 0.0f;
        bool const barred =
            (mark.take || mark.asks) && way.players &&
            SteeringRules::InThreatReach({circle.at.x, circle.at.y}, store.units.data(), store.unitCount, petYards);
        circle.entry = mark.take && !barred ? WayRoundRules::Entry::Fight : WayRoundRules::Entry::Shut;
        circle.fightSeconds = mark.fightSeconds;
        if (mark.unknown)
            way.moves |= 1u << c;
        return mark.asks && !barred;
    }

    // Those the marking left out
    std::uint32_t Rest()
    {
        std::uint32_t moves = 0;
        for (std::size_t c = 0; c < way.circleCount; ++c)
        {
            if (Bare(c) || way.marks[c].judged)
                continue;
            Judge(way.marks[c], way.circles[c].id);
            Put(c);
            moves |= way.moves & 1u << c;
        }
        return moves;
    }
};

// What WalkChoiceRules::Step asks for
struct WayAsks
{
    PlayerbotAI* botAI;
    Player* bot;
    WayStore& way;
    Marker& marker;
    WayRouteRules::Route const& route;  // the walk's own
    Clock::duration spent{};

    float Ground(Spot const& a, Spot const& b) const { return WayGround(bot, a, b, way.floor->dry); }

    std::uint32_t JudgeAll()
    {
        Awareness::AskedBy const asked(Awareness::Asker::Marking);
        Clock::time_point const began = Clock::now();
        std::uint32_t moves = 0;
        {
            PerfMonitorScope const scope(Row(ROW_MARKING));
            moves = marker.Rest();
        }
        spent += Clock::now() - began;
        return moves;
    }

    WayRoundRules::Answer Way(WayRoundRules::Input const& in, WayRoundRules::Walk& walk)
    {
        Clock::time_point const began = Clock::now();
        // One that swims already goes on, as in the layer's ground
        bool const dry = !bot->IsInWater() && WalksDry(bot, route);
        // What the floor keeps of the ground's answers holds for the one kind of walk
        if (way.floor && way.floor->dry != dry)
            way.floor.reset();
        FloorAt(bot, in.bot, way.floor);
        way.floor->dry = dry;
        auto const ground = [this](Spot const& a, Spot const& b) { return Ground(a, b); };
        WayRoundRules::Answer answer;
        {
            PerfMonitorScope const scope(Row(ROW_QUESTION));
            answer = WayRoundRules::Ask(in, *way.floor, walk, SearchScratch(), ground);
        }
        spent += Clock::now() - began;
        return answer;
    }

    WalkChoiceRules::NoPast RunPast(std::uint64_t creature, WayRoundRules::Way const& next) const
    {
        return Awareness::JudgeRunPast(botAI, creature, next, way.pastHealth);
    }
};

// The marks that hold go on, the others are begun anew; false when none is new
bool KeepMarks(WayStore& way, std::uint32_t now)
{
    bool const kept = way.markCount && getMSTimeDiff(way.markedMs, now) < WalkChoiceRules::WATCH_MS;
    std::array<WayMark, WayRoundRules::CIRCLES_MAX> const before = way.marks;
    auto const end = before.begin() + static_cast<std::ptrdiff_t>(kept ? way.markCount : 0);
    if (!kept)
        way.markedMs = now;
    way.markCount = way.circleCount;
    bool fresh = false;
    for (std::size_t c = 0; c < way.circleCount; ++c)
    {
        WayMark& mark = way.marks[c];
        mark = WayMark{};
        if ((way.noted | way.players) >> c & 1u)
            continue;
        std::uint64_t const id = way.circles[c].id;
        auto const held = std::find_if(before.begin(), end, [id](WayMark const& one) { return one.id == id; });
        if (held != end)
            mark = *held;
        else
        {
            mark.id = id;
            fresh = true;
        }
    }
    return fresh;
}

// The marking that judges what the step reads (WalkChoiceRules::Reads); the rest at a question, by Marker::Rest
void MarkRead(Marker& marker, WalkChoiceRules::WalkIn const& in)
{
    WayStore& way = marker.way;
    way.pullNext = 0;
    if (!way.circleCount)
    {
        way.markCount = 0;
        return;
    }
    // One picture for all judgements of these marks, as old as they are
    if (KeepMarks(way, marker.now))
        Awareness::Read(marker.botAI, true);
    bool unjudged = false;
    for (std::size_t c = 0; c < way.circleCount && !unjudged; ++c)
        unjudged = !marker.Bare(c) && !way.marks[c].judged;
    std::uint32_t const reads =
        unjudged
            ? WalkChoiceRules::Reads(way.state, in, WalkChoiceRules::WATCH_MS - getMSTimeDiff(way.markedMs, marker.now))
            : 0;
    std::array<PullBudgetRules::Wish, WayRoundRules::CIRCLES_MAX> wishes;
    std::size_t wishCount = 0;
    for (std::size_t c = 0; c < way.circleCount; ++c)
    {
        if (marker.Bare(c))
            continue;
        if (!way.marks[c].judged && (reads >> c & 1u))
            marker.Judge(way.marks[c], way.circles[c].id);
        // Only a creature that is in the way is asked about
        if (way.marks[c].judged && marker.Put(c) &&
            WayRoundRules::Meets(in.way, WayRoundRules::MEET_YARDS, in.way.numbers.sightYards, 1u << c))
        {
            way.moves |= 1u << c;
            wishes[wishCount++] = {way.circles[c].id, WayRoundRules::Yards(way.circles[c].at, in.way.bot)};
        }
    }
    way.pullNext = PullBudgetRules::Next(std::span(wishes).first(wishCount));
}

}  // namespace

void FloorAt(Player* bot, Spot const& at, std::shared_ptr<WayRoundRules::Floor>& floor)
{
    if (floor && WayRoundRules::Yards(floor->middle, at) <= WayRoundRules::FLOOR_MOVE_YARDS)
        return;
    if (!floor)
        floor = std::make_shared<WayRoundRules::Floor>();
    ReadFloor(bot, at, *floor);
}

float WayGround(Player* bot, Spot const& a, Spot const& b, bool dry)
{
    G3D::Vector3 const from(a.x, a.y, a.z);
    SteeringRules::GroundAnswer const answer =
        GroundOnWay(bot, from, std::atan2(b.y - a.y, b.x - a.x), WayRoundRules::Yards(a, b), b.z);
    return dry && answer.reached > 0.0f ? KeptDry(bot, from, answer).reached : answer.reached;
}

WayRoundRules::Scratch& SearchScratch()
{
    thread_local std::unique_ptr<WayRoundRules::Scratch> const scratch = std::make_unique<WayRoundRules::Scratch>();
    return *scratch;
}

void ReadCircles(PlayerbotAI* botAI, Player* bot, Store const& store, std::span<std::uint64_t const> wanted,
                 WayStore& way, WayRoundRules::Input const& in, std::uint32_t now)
{
    Awareness::AskedBy const asked(Awareness::Asker::Walk);
    AwarenessRules::Picture const& picture = Awareness::Look(botAI);
    float const age = static_cast<float>(getMSTimeDiff(picture.builtMs, now)) / 1000.0f;
    float const petYards = PetYards(bot);
    way.circleCount = 0;
    way.hidden = 0;
    way.moves = 0;
    way.noted = 0;
    way.players = 0;
    // The players come first, so the bound never drops one; the near picture holds a few of them at most
    // (WorldPvp::NearThreats)
    bool const straight = store.threatStop.passes && store.threatStop.straight;
    for (std::size_t i = 0; !straight && i < store.unitCount && way.circleCount < way.circles.size(); ++i)
    {
        SteeringRules::Unit const& unit = store.units[i];
        if (!WayCircleRules::HasCircle(unit))
            continue;
        SteeringRules::Point const velocity = SteeringRules::Velocity(unit);
        way.players |= 1u << way.circleCount;
        WayRoundRules::Circle& circle = way.circles[way.circleCount++] = WayCircleRules::CircleOf(unit, petYards);
        WalkChoiceRules::MovesOn(circle, velocity.x, velocity.y, in);
    }
    // Awareness-supervised AV8c: creatures ignore an immune bot (a test's `nofight`; no bot outside a test is one),
    // so none of them is in its way
    bool const ignored = bot->IsImmuneToNPC();
    for (std::uint8_t i = 0; !ignored && i < picture.count && way.circleCount < way.circles.size(); ++i)
    {
        AwarenessRules::Seen const& seen = picture.units[i];
        // The picture counts players too: theirs are made above
        if (ObjectGuid(seen.guid).IsPlayer() || !WayCircleRules::HasCircle(seen) ||
            std::find(wanted.begin(), wanted.end(), seen.guid) != wanted.end())
            continue;
        SteeringRules::Unit const* const end = store.units.data() + store.unitCount;
        SteeringRules::Unit const* const close = std::find_if(
            store.units.data(), end, [&seen](SteeringRules::Unit const& unit) { return unit.id == seen.guid; });
        // Since the picture was made it began a fight, ran home or no longer attacks
        if (close != end && (close->side != SteeringRules::Side::Enemy || close->aggroReach <= 0.0f ||
                             SteeringRules::Fights(*close) || SteeringRules::Busy(*close)))
            continue;
        Spot const place = close != end ? Spot{close->x, close->y, close->z} : Spot{};
        std::uint32_t const bit = 1u << way.circleCount;
        way.circles[way.circleCount++] = WayCircleRules::CircleOf(seen, close != end ? &place : nullptr, age, petYards);
        SteeringRules::SightMemo const* const memoEnd = store.sight.data() + store.sightCount;
        SteeringRules::SightMemo const* const memo = std::find_if(
            store.sight.data(), memoEnd, [&seen](SteeringRules::SightMemo const& one) { return one.id == seen.guid; });
        if (WayCircleRules::Hidden(seen, memo != memoEnd ? memo : nullptr))
            way.hidden |= bit;
        if (WayCircleRules::Moves(seen))
            way.moves |= bit;
    }
    // AV5a: what shut a way lately stays, as circles not seen now
    for (BlockedWay::Spot const& spot : botAI->GetTravel().BlockedSpots())
    {
        auto const end = way.circles.begin() + static_cast<std::ptrdiff_t>(way.circleCount);
        if (way.circleCount >= way.circles.size() || spot.mapId != bot->GetMapId() ||
            std::find(wanted.begin(), wanted.end(), spot.id) != wanted.end() ||
            std::any_of(way.circles.begin(), end,
                        [&spot](WayRoundRules::Circle const& circle) { return circle.id == spot.id; }))
            continue;
        WayRoundRules::Circle circle;
        circle.id = spot.id;
        circle.at = {spot.x, spot.y, spot.z};
        circle.radius = spot.radius;
        circle.bandYards = spot.bandYards;
        circle.entry = WayRoundRules::Entry::Unseen;
        way.noted |= 1u << way.circleCount;
        way.circles[way.circleCount++] = circle;
    }
}

void MarkCircles(PlayerbotAI* botAI, Player* bot, Store const& store, WayStore& way,
                 WalkChoiceRules::WalkIn const& walk, std::uint32_t now)
{
    Awareness::AskedBy const asked(Awareness::Asker::Marking);
    PerfMonitorScope const scope(way.circleCount ? Row(ROW_MARKING) : nullptr);
    Marker marker{botAI, bot, store, way, walk.way, now};
    MarkRead(marker, walk);
}

void WayStore::Forget(std::uint64_t id)
{
    if (auto const mark = std::ranges::find(marks, id, &WayMark::id); mark != marks.end())
        *mark = WayMark{};
}

bool WayMeets(WayRoundRules::Input const& in)
{
    PerfMonitorScope const scope(Row(ROW_LOOK));
    return WayRoundRules::Meets(in, WayRoundRules::MEET_YARDS, in.numbers.sightYards);
}

WalkChoiceRules::WalkOut StepWay(PlayerbotAI* botAI, Player* bot, Store const& store, WayStore& way,
                                 WalkChoiceRules::WalkIn const& in, WayRouteRules::Route const& route)
{
    Marker marker{botAI, bot, store, way, in.way, in.nowMs};
    WayAsks asks{botAI, bot, way, marker, route};
    Clock::time_point const began = Clock::now();
    WalkChoiceRules::WalkOut const out = WalkChoiceRules::Step(way.state, in, asks);
    if (PerformanceData* const row = Row(ROW_LOOK))
        row->RecordNs(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - began - asks.spent).count()));
    return out;
}

void FreeWay(WayStore& way)
{
    way.floor.reset();
    way.markCount = 0;
}
}  // namespace Steering
