/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FightCover.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "HiddenRules.h"
#include "Map.h"
#include "NamedPlaceRules.h"
#include "ObjectAccessor.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PvpValues.h"
#include "Steering.h"
#include "Timer.h"

namespace FightCover
{
namespace
{
using FightCoverRules::Cell;
using FightCoverRules::Point;

constexpr std::uint32_t FLOOR_MS = 1000;            // the floor is asked anew at most this often
constexpr std::uint32_t QUERY_FORGOTTEN_MS = 1000;  // a question nobody asked on for so long is over
constexpr float WALK_CHANGED_YARDS = 3.0f;    // the stands are solved anew when the walk that allows changed so much
constexpr float SPOT_EYE_YARDS = 1.0f;        // a spot is looked at this high over its ground
constexpr float STRAIGHT_SLACK_YARDS = 0.1f;  // a straight walk may end this short of its point ...
constexpr std::size_t STAND_RAYS = 3 * FightCoverRules::TRIES_MAX;
static_assert(STAND_RAYS <= FightCoverRules::RAYS_STEP, "a stand is solved within one step");

PerformanceData* RowOf(char const* name)
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, name) : nullptr;
}

Cell CellOf(WorldObject const* object)
{
    return {object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()};
}
Point PointOf(WorldObject const* object) { return {object->GetPositionX(), object->GetPositionY()}; }

Unit* UnitOf(Player* bot, std::uint64_t id)
{
    Unit* const unit = id ? ObjectAccessor::GetUnit(*bot, ObjectGuid(id)) : nullptr;
    return unit && unit->IsAlive() && !IsHiddenEnemyPlayer(bot, unit) ? unit : nullptr;
}

// The ground question: a straight walk from one place to the other stays on the bot's floor
struct Ground
{
    Player* bot;

    bool Straight(Cell from, Cell to) const
    {
        float const yards = FightCoverRules::Apart(FightCoverRules::Flat(from), FightCoverRules::Flat(to));
        if (yards < STRAIGHT_SLACK_YARDS)
            return true;
        SteeringRules::GroundAnswer const ground =
            Steering::GroundFrom(bot, from.x, from.y, from.z, std::atan2(to.y - from.y, to.x - from.x), yards);
        return ground.status == SteeringRules::Ground::Floor && ground.reached >= yards - STRAIGHT_SLACK_YARDS &&
               std::fabs(ground.endZ - to.z) <= FightCoverRules::START_HEIGHT;
    }
};

// The rays, from the bot's eye over a cell. Out of an enemy's sight always means its cast's, so a tree is no cover
struct Asks : Ground
{
    FightCoverRules::Floor const& floor;
    Unit const* enemy = nullptr;
    Unit const* anchor = nullptr;
    Unit const* healer = nullptr;
    Cell spot;
    std::size_t& rays;
    bool anchorByCast = false;    // Steering::ActsByCast on the anchor
    Cell const* watch = nullptr;  // looked for instead of the healer

    bool Ray(std::uint16_t cell, Unit const* unit, bool castSight) const
    {
        ++rays;
        Cell const& at = floor.cells[cell];
        return Steering::SeesFromPoint(bot, at.x, at.y, at.z, unit, castSight);
    }
    bool Hidden(std::uint16_t cell, std::size_t) const { return !Ray(cell, enemy, true); }
    bool SeesHealer(std::uint16_t cell) const
    {
        if (!watch)
            return Ray(cell, healer, true);
        ++rays;
        return FightCover::SeesSpot(bot, floor.cells[cell], *watch);
    }
    std::size_t Unseen(std::uint16_t cell) const
    {
        return anchor ? FightCover::Unseen(bot, floor.cells[cell], anchor, rays) : 0;
    }
    bool SeesAnchor(std::uint16_t cell) const
    {
        if (anchor)
            return Ray(cell, anchor, anchorByCast);  // the flags of the fight's own look
        ++rays;
        return FightCover::SeesPlace(bot, floor.cells[cell], spot);
    }
};

// The lattice's shift from `centre` to whole yards of the world, in [0, 1)
float Shift(float centre)
{
    float const shift = std::ceil(centre / FightCoverRules::CELL_YARDS) * FightCoverRules::CELL_YARDS - centre;
    return shift < FightCoverRules::CELL_YARDS ? shift : 0.0f;
}

// The floor points of one part (FightCoverRules::PartOf) of the floor round `centre`, added to `cells`
void AskPoints(Player* bot, Cell const& centre, float yards, std::size_t part, std::vector<Cell>& cells)
{
    FightCoverRules::Ring const ring = FightCoverRules::PartOf(yards, part);
    PathRegion region;
    region.centre = G3D::Vector3(centre.x, centre.y, centre.z);
    region.least = ring.least;
    region.greatest = ring.greatest;
    region.below = region.above = FightCoverRules::FLOOR_BAND_YARDS;
    std::vector<PathRegion::Point> const points = PathGenerator::FloorPoints(
        bot->GetMap(), region, FightCoverRules::CELL_YARDS, Shift(centre.x), Shift(centre.y));
    cells.reserve(cells.size() + points.size());
    for (PathRegion::Point const& point : points)
        if (FightCoverRules::InPart({point.at.x, point.at.y}, FightCoverRules::Flat(centre), yards, part))
            cells.push_back({point.at.x, point.at.y, point.at.z});
}

void TakeFloor(Store& store, std::span<Cell const> cells, Cell const& centre, float yards, std::uint32_t nowMs)
{
    FightCoverRules::Build(store.floor, cells, FightCoverRules::Flat(centre), centre.z,
                           FightCoverRules::CellsFor(yards));
    store.hasFloor = !cells.empty();
    store.floorYards = yards;
    store.floorMs = nowMs;
    store.main.live = store.caster.live = false;  // their cells are the old floor's
    store.solve = {};
}

void AskFloor(Player* bot, Store& store, std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover floor"));
    std::vector<Cell> cells;
    AskPoints(bot, CellOf(bot), FightCoverRules::FLOOR_YARDS, 0, cells);
    TakeFloor(store, cells, CellOf(bot), FightCoverRules::FLOOR_YARDS, nowMs);
}

// Whether the bot has come so far that the floor no longer holds walks of `searchYards` from where it stands
bool Left(Player* bot, Store const& store, float searchYards)
{
    return FightCoverRules::Apart(store.floor.centre, PointOf(bot)) >= store.floorYards - searchYards ||
           std::fabs(store.floor.z - bot->GetPositionZ()) >= FightCoverRules::FLOOR_MOVED_YARDS;
}

// The floor for stands up to `walk` away; false: not yet whole. A caster's look goes on on the old one
bool GrowFloor(Player* bot, Store& store, float walk, std::uint32_t nowMs)
{
    float const yards = FightCoverRules::FloorYards(walk);
    Growth& growth = store.growth;
    bool const fresh = store.floorMs && getMSTimeDiff(store.floorMs, nowMs) < FLOOR_MS;
    if (store.floorYards >= yards &&
        (fresh || (store.hasFloor && !Left(bot, store, FightCoverRules::SearchYards(walk)))))
    {
        growth = {};
        return store.hasFloor;
    }
    PerfMonitorScope const scope(RowOf("steering cover floor"));
    if (!growth.live || growth.yards != yards ||
        FightCoverRules::Apart(growth.centre, CellOf(bot)) >= 2.0f * FightCoverRules::FLOOR_MOVED_YARDS)
        growth = {{}, CellOf(bot), yards, 0, true};
    if (growth.part < FightCoverRules::PartsOf(yards))
    {
        AskPoints(bot, growth.centre, yards, growth.part++, growth.cells);
        return false;
    }
    if (store.caster.live)
        return false;
    TakeFloor(store, growth.cells, growth.centre, yards, nowMs);
    growth = {};
    return store.hasFloor;
}

void KeepFloor(Player* bot, Store& store, std::uint32_t nowMs)
{
    bool const asked = store.floorMs != 0;
    if (asked && getMSTimeDiff(store.floorMs, nowMs) < FLOOR_MS)
        return;
    if (!store.hasFloor || Left(bot, store, FightCoverRules::SEARCH_WALK_YARDS))
        AskFloor(bot, store, nowMs);
}

void BeginLook(Player* bot, Store& store, Look& look, Unit const* enemy, std::span<FightCoverRules::Circle const> shut,
               float searchYards, std::uint32_t nowMs)
{
    if (!store.hasFloor)
        return;
    FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, store.walks, searchYards);
    FightCoverRules::Begin(look.sweep, store.floor, store.walks, enemy->GetGUID().GetRawValue(), PointOf(enemy),
                           enemy->GetPositionZ(), &look != &store.caster);
    look.botAt = PointOf(bot);
    look.beganMs = nowMs;
    look.live = true;
}

bool Moved(Point from, Point to) { return FightCoverRules::Apart(from, to) >= FightCoverRules::SWEEP_MOVED_YARDS; }

// The look at the main enemy is worn: it is another one, or one of the two has moved since
bool Worn(Player* bot, Look const& look, Unit const* enemy, std::uint32_t nowMs)
{
    if (!look.live || look.sweep.enemy != enemy->GetGUID().GetRawValue())
        return true;
    return look.sweep.done && getMSTimeDiff(look.beganMs, nowMs) >= FightCoverRules::SWEEP_MS &&
           (Moved(look.botAt, PointOf(bot)) || Moved(look.sweep.at, PointOf(enemy)));
}

void Ask(Player* bot, Store& store, Look& look, Unit const* enemy, std::size_t left, std::uint32_t nowMs,
         std::size_t& rays)
{
    Asks const asks{{bot}, store.floor, enemy, nullptr, nullptr, {}, rays};
    FightCoverRules::Advance(look.sweep, store.floor, store.walks, left - rays, nowMs,
                             [&asks](std::uint16_t cell) { return !asks.Hidden(cell, 0); });
}

void SolveExit(Player* bot, Store& store, Look& look, Unit const* enemy, std::span<FightCoverRules::Circle const> shut,
               bool held, std::size_t left, std::size_t& rays)
{
    std::uint64_t const id = enemy->GetGUID().GetRawValue();
    // The enemy that casts stands, so its sweep holds while the bot walks: only the way is drawn anew
    bool const moved =
        !held && store.exitKnown && FightCoverRules::Apart(store.exitAt, PointOf(bot)) >= FightCoverRules::CELL_YARDS;
    bool const known = store.exitKnown && store.exitFrom == id && store.exitSweepMs == look.beganMs && !moved;
    if (!look.live || !look.sweep.halved || (known && (store.exitWhole || !look.sweep.done)) ||
        left - rays < FightCoverRules::TRIES_MAX)
        return;
    FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, store.walks);
    std::array<FightCoverRules::Sweep*, 1> const sweeps{&look.sweep};
    Asks const asks{{bot}, store.floor, enemy, nullptr, nullptr, {}, rays};
    store.exit = FightCoverRules::Exit(store.floor, store.walks, sweeps, shut, asks);
    store.exitKnown = true;
    store.exitFrom = id;
    store.exitSweepMs = look.beganMs;
    store.exitWhole = look.sweep.done;
    store.exitAt = PointOf(bot);
}

// An enemy the stands keep off has moved since they were solved, or it is another set of them
bool ThreatsMoved(Store const& store, FightCoverRules::Wish const& wish)
{
    return !std::equal(wish.threats.begin(), wish.threats.end(), store.solvedThreats.begin(), store.solvedThreats.end(),
                       [](FightCoverRules::Threat const& threat, Point was) { return !Moved(was, threat.at); });
}
}  // namespace

std::size_t Unseen(Player* bot, Cell const& at, Unit const* anchor, std::size_t& rays)
{
    constexpr float BESIDE_YARDS = 1.0f;  // ground that ends nearer than that leaves the anchor where it is
    Cell const from = CellOf(anchor);
    std::size_t unseen = 0;
    bool const byCast = Steering::ActsByCast(bot, anchor);
    for (Point const side : FightCoverRules::SidesOf(FightCoverRules::Flat(at), FightCoverRules::Flat(from)))
    {
        SteeringRules::GroundAnswer const ground =
            Steering::GroundFrom(bot, from.x, from.y, from.z, std::atan2(side.y, side.x), FightCoverRules::SIDE_YARDS);
        if (ground.status != SteeringRules::Ground::Floor || ground.reached < BESIDE_YARDS)
            continue;
        ++rays;
        // The flags of the anchor's own sight (SeesAnchor)
        unseen += !bot->GetMap()->isInLineOfSight(
            at.x, at.y, at.z + bot->GetCollisionHeight(), ground.endX, ground.endY,
            ground.endZ + anchor->GetCollisionHeight(), bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
            byCast ? VMAP::ModelIgnoreFlags::M2 : VMAP::ModelIgnoreFlags::Nothing);
    }
    return unseen;
}

bool SeesSpot(Player* bot, Cell const& from, Cell const& spot)
{
    return bot->GetMap()->isInLineOfSight(from.x, from.y, from.z + bot->GetCollisionHeight(), spot.x, spot.y,
                                          spot.z + SPOT_EYE_YARDS, bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                          VMAP::ModelIgnoreFlags::M2);
}

bool SeesPlace(Player* bot, Cell const& from, Cell const& spot)
{
    return NamedPlaceRules::Level(from, spot) && SeesSpot(bot, from, spot);
}

bool PathTo(Player* bot, FightCoverRules::Place& way, bool& cut)
{
    PerfMonitorScope const scope(RowOf("steering cover way"));
    PathGenerator path(bot);
    path.SetUseStraightPath(true);
    path.CalculatePath(way.at.x, way.at.y, way.z);
    Movement::PointsArray const& points = path.GetPath();
    if (path.GetPathType() != PATHFIND_NORMAL || points.size() < 2)
        return false;
    std::size_t const count = std::min(points.size() - 1, FightCoverRules::WAY_CORNERS);
    way.from = {points[0].x, points[0].y};
    way.cornerCount = static_cast<std::uint8_t>(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        way.corners[i] = {points[i + 1].x, points[i + 1].y};
        way.heights[i] = points[i + 1].z;
    }
    cut = count + 1 < points.size();
    return true;
}

std::size_t Step(Player* bot, Store& store, Wants const& wants, FightCoverRules::Wish const& wish,
                 std::span<FightCoverRules::Circle const> shut, bool anchorSeen, std::size_t left, std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover"));
    left = std::min(left, FightCoverRules::RAYS_STEP);
    std::size_t rays = 0;
    Unit* const enemy = UnitOf(bot, wants.mainEnemy);
    Unit* const caster = UnitOf(bot, wants.caster);
    Unit* const anchor = UnitOf(bot, wants.anchor);
    Unit* const healer = UnitOf(bot, wants.healer);

    bool const farWalk = FightCoverRules::Far(wants.walk);
    store.searchYards = FightCoverRules::SearchYards(wants.walk);

    // What the bot no longer perceives goes with its answers
    // ... and so does the look at an enemy that is no longer the main one: a larger floor may keep the new one waiting
    if (!enemy || store.main.sweep.enemy != wants.mainEnemy)
        store.main.live = false;
    // The main enemy's own cast is judged by its sweep. With a longer walk that takes seconds: unless it is done, or
    // when the place it gave is bad, the cast gets one of its own, as short as ever
    bool const swept = store.main.live && store.main.sweep.halved && store.main.sweep.enemy == wants.caster;
    bool const own = caster && (caster != enemy || (farWalk && (store.caster.live || !swept || wants.casterAgain)));
    if (!own)
        store.caster.live = false;
    if (!caster || store.exitFrom != wants.caster)
        store.exitKnown = false;
    bool const canStand = wants.stand && (anchor || !wants.anchor);
    // For stands that count no exit the enemy is only swept for a hide
    bool const covers = enemy && FightCoverRules::AsksCover(wish);
    std::uint64_t const hidesFrom = covers ? wants.mainEnemy : 0;
    if (!canStand || wants.standAgain || store.anchor != wants.anchor)
        store.solve = {};
    if (!canStand)
        store.searched = store.hereDue = store.bestDue = false;
    else if ((!store.searched && !store.hereDue && !store.bestDue) || store.anchor != wants.anchor ||
             store.hidesFrom != hidesFrom)
    {
        store.searched = false;
        store.hereDue = store.bestDue = true;
        store.anchor = wants.anchor;
        store.hidesFrom = hidesFrom;
    }

    // The caster first: its cast runs
    bool const again = wants.casterAgain && store.exitKnown;
    if (own && (!store.caster.live || store.caster.sweep.enemy != wants.caster || again))
    {
        store.exitKnown = false;
        KeepFloor(bot, store, nowMs);
        BeginLook(bot, store, store.caster, caster, shut, FightCoverRules::SEARCH_WALK_YARDS, nowMs);
    }
    bool const againMain = again && !own;
    // Nor is a sweep that took longer than SWEEP_MS, or whose stands are asked over several steps, made anew before
    // they are
    bool const wide = wish.sideCost > 0.0f;
    bool const over = wide || wants.watches;
    bool const solving = store.bestDue && store.main.sweep.done &&
                         (over || wants.walk >= FightCoverRules::SOLVE_FIRST_YARDS ||
                          FightCoverRules::Outlasts(store.main.sweep, store.main.beganMs));
    bool const casts = caster && !own && FightCoverRules::KeptInCast(store.main.sweep, wants.caster, PointOf(caster));
    bool const holds =
        (wants.underway || solving || casts) && store.main.live && store.main.sweep.enemy == wants.mainEnemy;
    if (enemy && ((!holds && Worn(bot, store.main, enemy, nowMs)) || againMain))
    {
        // Until a larger floor is whole the last answers stand
        if (!farWalk)
            KeepFloor(bot, store, nowMs);
        if (!farWalk || GrowFloor(bot, store, wants.walk, nowMs))
        {
            BeginLook(bot, store, store.main, enemy, shut, store.searchYards, nowMs);
            store.hereDue = store.bestDue = true;
            store.solve = {};
            if (againMain)
                store.exitKnown = false;
        }
    }
    if (caster)
    {
        Look& look = own ? store.caster : store.main;
        if (look.live)
            Ask(bot, store, look, caster, left, nowMs, rays);
        SolveExit(bot, store, look, caster, shut, wants.exitHeld, left, rays);
    }
    if (store.main.live)
        Ask(bot, store, store.main, enemy, left, nowMs, rays);
    if (!canStand)
        return rays;

    Point const at = PointOf(bot);
    bool const waited = getMSTimeDiff(store.solvedMs, nowMs) >= FightCoverRules::SWEEP_MS;
    // The healer's sight is part of a stand's cost: it walks out of it while all others stand still
    constexpr std::uint64_t WATCH_ID = ~std::uint64_t{0};
    std::uint64_t const healerId = !wish.hasHealer ? 0 : wants.watches ? WATCH_ID : healer ? wants.healer : 0;
    bool const healerMoved = store.solvedHealer != healerId || (healerId && Moved(store.solvedHealerAt, wish.healer));
    if (wants.standAgain ||
        (waited && (Moved(store.solvedAnchor, wish.anchor) || healerMoved ||
                    (!covers && !wants.underway && (Moved(store.solvedAt, at) || ThreatsMoved(store, wish))) ||
                    std::fabs(store.solvedWalk - wish.walk) >= WALK_CHANGED_YARDS)))
        store.hereDue = store.bestDue = true;
    if (enemy && (!store.main.live || !store.main.sweep.done))
        return rays;
    if (!enemy && !farWalk)
        KeepFloor(bot, store, nowMs);
    else if (!enemy && (store.hereDue || store.bestDue) && !GrowFloor(bot, store, wants.walk, nowMs))
        return rays;
    if (!store.hasFloor)
        return rays;

    FightCoverRules::Sweep* const sweep = covers ? &store.main.sweep : nullptr;
    FightCoverRules::Wish asked = wish;
    asked.hasHealer = healerId != 0;
    bool const anchorByCast = anchor && Steering::ActsByCast(bot, anchor);
    Cell const spot{wish.anchor.x, wish.anchor.y, wants.spotZ};
    Cell const* const watch = wants.watches ? &wants.watch : nullptr;
    Asks const asks{{bot}, store.floor, enemy, anchor, healer, spot, rays, anchorByCast, watch};
    if (store.bestDue && left - rays >= STAND_RAYS)
    {
        std::span<FightCoverRules::Circle const> const beside = wants.beside.empty() ? shut : wants.beside;
        FightCoverRules::WalkFrom(store.floor, CellOf(bot), beside, store.walks, store.searchYards);
        FightCoverRules::Stand best;
        if (!over)
            best = FightCoverRules::Best(store.floor, store.walks, sweep, beside, asked, asks);
        if (!over || FightCoverRules::BestOver(store.floor, store.walks, sweep, beside, asked, asks, store.solve, best))
        {
            store.best = best;
            store.bestDue = false;
            store.solvedMs = nowMs;
            store.solvedAt = at;
            store.solvedAnchor = wish.anchor;
            store.solvedHealer = healerId;
            store.solvedHealerAt = wish.healer;
            store.solvedWalk = wish.walk;
            store.solvedThreats.clear();
            for (FightCoverRules::Threat const& threat : wish.threats)
                store.solvedThreats.push_back(threat.at);
        }
    }
    if (store.hereDue && rays + (wide ? FightCoverRules::SIDES : 0) < left)
    {
        std::size_t unseen = 0;
        bool healerSees = true;
        if (asked.hasHealer && asked.healerCost > 0.0f)
        {
            ++rays;
            healerSees = watch ? SeesSpot(bot, CellOf(bot), *watch)
                               : Steering::SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                         bot->GetPositionZ(), healer, true);
        }
        // Who does not see the anchor sees neither side of it
        if (wide && anchor)
            unseen = anchorSeen ? Unseen(bot, CellOf(bot), anchor, rays) : FightCoverRules::SIDES;
        store.here = FightCoverRules::Judge(store.floor, anchorSeen ? sweep : nullptr, CellOf(bot), healerSees, asked,
                                            shut, unseen);
        store.hereDue = false;
    }
    store.searched = store.searched || (!store.hereDue && !store.bestDue);
    return rays;
}

FightCoverRules::Aimed AimOn(Player* bot, FightCoverRules::Place const& place, float radius)
{
    return FightCoverRules::Aim(place, CellOf(bot), radius, Ground{bot});
}

bool DrawAgain(Player* bot, Store& store, FightCoverRules::Place& way, std::span<FightCoverRules::Circle const> shut,
               bool exact)
{
    using FightCoverRules::Drawn;
    PerfMonitorScope const scope(RowOf("steering cover"));
    // Walks of its own: a sweep under way goes by the store's
    FightCoverRules::Walks walks;
    FightCoverRules::Place place;
    std::size_t ground = 0;
    for (std::size_t tries = 0; tries < FightCoverRules::TRIES_MAX; ++tries)
    {
        FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, walks, store.searchYards);
        std::uint16_t const cell = FightCoverRules::CellNear(store.floor, {way.at.x, way.at.y, way.z});
        if (cell == FightCoverRules::NO_CELL || walks.yards[cell] >= FightCoverRules::NO_WAY)
            return false;
        Drawn const drawn = FightCoverRules::Draw(store.floor, walks, cell, shut, Ground{bot}, ground, place);
        if (drawn == Drawn::Yes)
        {
            if (exact)
                FightCoverRules::EndAt(place, {way.at.x, way.at.y, way.z}, shut, Ground{bot});
            way = place;
        }
        if (drawn != Drawn::Closed)
            return drawn == Drawn::Yes;
    }
    return false;
}

FightCoverRules::Place WayTo(Player* bot, Store& store, FightCoverRules::Cell to,
                             std::span<FightCoverRules::Circle const> shut, std::uint32_t nowMs)
{
    KeepFloor(bot, store, nowMs);
    FightCoverRules::Place place;
    place.at = FightCoverRules::Flat(to);
    place.z = to.z;
    place.found = store.hasFloor && DrawAgain(bot, store, place, shut, true);
    return place;
}

FightCoverRules::Place TowardEnemy(Player* bot, Store& store, FightCoverRules::Toward const& wish, Unit const* target,
                                   Unit const* mate, FightCoverRules::Refused& refused,
                                   std::span<FightCoverRules::Circle const> shut, std::size_t rays, std::size_t& asked,
                                   std::uint32_t nowMs)
{
    struct Rays
    {
        Player* bot;
        FightCoverRules::Floor const& floor;
        Unit const* target;
        Unit const* mate;
        std::size_t& asked;

        bool Sees(std::uint16_t cell, Unit const* unit, bool castSight) const
        {
            ++asked;
            Cell const& at = floor.cells[cell];
            return Steering::SeesFromPoint(bot, at.x, at.y, at.z, unit, castSight);
        }
        // The sight "cc ready" asks for (SeesToAct)
        bool SeesTarget(std::uint16_t cell) const { return Sees(cell, target, Steering::ActsByCast(bot, target)); }
        bool SeesMate(std::uint16_t cell) const { return Sees(cell, mate, true); }
    };
    KeepFloor(bot, store, nowMs);
    FightCoverRules::Place place;
    if (!store.hasFloor)
        return place;
    PerfMonitorScope const scope(RowOf("steering cover"));
    FightCoverRules::Walks walks;
    FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, walks, wish.walk);
    std::uint16_t const cell =
        FightCoverRules::Nearest(store.floor, walks, wish, refused, rays, Rays{bot, store.floor, target, mate, asked});
    if (cell == FightCoverRules::NO_CELL)
        return place;
    place.at = FightCoverRules::Flat(store.floor.cells[cell]);
    place.z = store.floor.cells[cell].z;
    place.found = DrawAgain(bot, store, place, shut, false);
    // No walk leads there after all
    if (!place.found && refused.count < FightCoverRules::REFUSED_MAX)
        refused.at[refused.count++] = place.at;
    return place;
}

bool Over(Player* bot, Query const& query, float walk, bool healers, std::uint32_t nowMs)
{
    return !query.live || query.walk != walk || query.healers != healers ||
           getMSTimeDiff(query.askedMs, nowMs) > QUERY_FORGOTTEN_MS ||
           FightCoverRules::Apart(query.from, PointOf(bot)) >= FightCoverRules::FLOOR_MOVED_YARDS;
}

void Begin(Player* bot, Query& query, std::span<std::uint64_t const> enemies, float walk, bool healers, bool slices,
           std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover"));
    query.count = std::min(enemies.size(), HIDDEN_ENEMIES);
    std::copy_n(enemies.begin(), query.count, query.enemies.begin());
    query.begun = query.rounds = 0;
    query.spoilt = false;
    query.live = true;
    query.from = PointOf(bot);
    query.walk = walk;
    query.healers = healers;
    query.slices = slices;
    // A larger floor comes in parts, a call each. A bot that asks on keeps it, and the parts it has of the next one
    if (getMSTimeDiff(query.askedMs, nowMs) > QUERY_FORGOTTEN_MS)
    {
        query.search.growth = {};
        query.search.hasFloor = false;
        query.search.floorMs = 0;
    }
    query.askedMs = nowMs;
    query.floored = FightCoverRules::PartsOf(FightCoverRules::FloorYards(FightCoverRules::HiddenStandWalk(walk))) == 1;
    if (query.floored)
        AskFloor(bot, query.search, nowMs);
}

Answer Ask(Player* bot, Query& query, HiddenRules::Memory const* memory, std::span<FightCoverRules::Circle const> shut,
           FightCoverRules::Place& place, std::size_t& rays, std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover"));
    query.askedMs = nowMs;
    FightCoverRules::Floor& floor = query.search.floor;
    float const standWalk = FightCoverRules::HiddenStandWalk(query.walk);
    float const most = FightCoverRules::SearchYards(standWalk);
    if (!query.floored)
    {
        query.floored = GrowFloor(bot, query.search, standWalk, nowMs);
        if (!query.floored && query.search.growth.live)
            return Answer::Pending;
    }
    if (!query.search.hasFloor)
    {
        query.live = false;
        return Answer::None;
    }
    std::array<Unit const*, HIDDEN_ENEMIES> units{};
    std::array<FightCoverRules::Sweep*, HIDDEN_ENEMIES> sweeps{};
    std::size_t count = 0;
    for (std::size_t i = 0; i < query.count; ++i)
    {
        Unit const* const enemy = UnitOf(bot, query.enemies[i]);
        if (!enemy)
        {
            // The memory has it from now on: its discs are laid out anew
            query.spoilt = query.spoilt && !query.enemies[i];
            query.enemies[i] = 0;
            query.begun = std::max(query.begun, i + 1);
            continue;
        }
        FightCoverRules::Sweep& sweep = query.sweeps[i];
        if (i >= query.begun)
        {
            FightCoverRules::WalkFrom(floor, CellOf(bot), shut, query.search.walks, most);
            FightCoverRules::Begin(sweep, floor, query.search.walks, query.enemies[i], PointOf(enemy),
                                   enemy->GetPositionZ(), query.slices);
            query.begun = i + 1;
        }
        Asks const asks{{bot}, floor, enemy, nullptr, nullptr, {}, rays};
        FightCoverRules::Advance(sweep, floor, query.search.walks, FightCoverRules::RAYS_STEP - rays, nowMs,
                                 [&asks](std::uint16_t cell) { return !asks.Hidden(cell, 0); });
        if (!sweep.done)
            return Answer::Pending;
        units[count] = enemy;
        sweeps[count++] = &sweep;
    }
    FightCoverRules::WalkFrom(floor, CellOf(bot), shut, query.search.walks, most);
    if (!count)
    {
        // Nobody to hide from: an empty sweep, for the memory's discs
        FightCoverRules::Sweep& sweep = query.sweeps[0];
        if (!query.spoilt || sweep.enemy)
        {
            FightCoverRules::Begin(sweep, floor, query.search.walks, 0, PointOf(bot), bot->GetPositionZ());
            sweep.sight.assign(floor.cells.size(), FightCoverRules::Sight::Hidden);
            sweep.halved = sweep.done = true;
            query.spoilt = false;
        }
        sweeps[count++] = &sweep;
    }
    std::size_t const tries = FightCoverRules::TriesFor(count);
    if (FightCoverRules::RAYS_STEP - rays < tries * count)
        return Answer::Pending;
    if (memory && !query.spoilt)
        for (FightCoverRules::Sweep* const sweep : std::span(sweeps).first(count))
            FightCoverRules::Spoil(
                *sweep, floor, [memory](Cell const& cell) { return HiddenRules::HoldsRest(*memory, cell.x, cell.y); });
    query.spoilt = true;

    // Each enemy's ray to the place itself, from where it stands now
    struct AllAsks : Ground
    {
        FightCoverRules::Floor const& floor;
        std::array<Unit const*, HIDDEN_ENEMIES> const& units;
        std::size_t& rays;

        bool Hidden(std::uint16_t cell, std::size_t sweep) const
        {
            if (!units[sweep])
                return true;
            ++rays;
            Cell const& at = floor.cells[cell];
            return !Steering::SeesFromPoint(bot, at.x, at.y, at.z, units[sweep], true);
        }
    };
    std::size_t const before = rays;
    place = FightCoverRules::Exit(floor, query.search.walks, std::span(sweeps).first(count), shut,
                                  AllAsks{{bot}, floor, units, rays}, tries);
    // A false candidate is marked as seen: with the tries spent the next call goes on from there
    if (!place.found && rays > before && ++query.rounds < FightCoverRules::TRIES_MAX)
        return Answer::Pending;
    query.live = false;
    return place.found ? Answer::Found : Answer::None;
}

FightCoverRules::Held Holds(Player* bot, FightCoverRules::Cell const& at, std::span<std::uint64_t const> enemies,
                            HiddenRules::Memory const* memory, std::span<FightCoverRules::Circle const> shut,
                            std::size_t& rays)
{
    PerfMonitorScope const scope(RowOf("steering cover"));
    return FightCoverRules::Holds(FightCoverRules::Flat(at), shut,
                                  memory && HiddenRules::HoldsRest(*memory, at.x, at.y), enemies.size(),
                                  [&](std::size_t i)
                                  {
                                      Unit const* const enemy = UnitOf(bot, enemies[i]);
                                      if (!enemy)
                                          return true;
                                      ++rays;
                                      return !Steering::SeesFromPoint(bot, at.x, at.y, at.z, enemy, true);
                                  });
}
}  // namespace FightCover
