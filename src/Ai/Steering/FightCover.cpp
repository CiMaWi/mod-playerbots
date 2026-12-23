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

constexpr std::uint32_t FLOOR_MS = 1000;      // the floor is asked anew at most this often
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
        PathGenerator::StraightLine const line = PathGenerator::StraightStep(
            bot, G3D::Vector3(from.x, from.y, from.z), std::atan2(to.y - from.y, to.x - from.x), yards);
        return line.ground == Acore::Straight::Ground::FLOOR && line.yards >= yards - STRAIGHT_SLACK_YARDS &&
               std::fabs(line.end.z - to.z) <= FightCoverRules::START_HEIGHT;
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

    bool Ray(std::uint16_t cell, Unit const* unit, bool castSight) const
    {
        ++rays;
        Cell const& at = floor.cells[cell];
        return Steering::SeesFromPoint(bot, at.x, at.y, at.z, unit, castSight);
    }
    bool Hidden(std::uint16_t cell, std::size_t) const { return !Ray(cell, enemy, true); }
    bool SeesHealer(std::uint16_t cell) const { return Ray(cell, healer, true); }
    bool SeesAnchor(std::uint16_t cell) const
    {
        if (anchor)
            return Ray(cell, anchor, bot->IsFriendlyTo(anchor));  // the flags of the fight's own look
        ++rays;
        Cell const& at = floor.cells[cell];
        return bot->GetMap()->isInLineOfSight(at.x, at.y, at.z + bot->GetCollisionHeight(), spot.x, spot.y,
                                              spot.z + SPOT_EYE_YARDS, bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                              VMAP::ModelIgnoreFlags::M2);
    }
};

// The lattice's shift from `centre` to whole yards of the world, in [0, 1)
float Shift(float centre)
{
    float const shift = std::ceil(centre / FightCoverRules::CELL_YARDS) * FightCoverRules::CELL_YARDS - centre;
    return shift < FightCoverRules::CELL_YARDS ? shift : 0.0f;
}

void AskFloor(Player* bot, Store& store, std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover floor"));
    PathRegion region;
    region.centre = G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    region.greatest = FightCoverRules::FLOOR_YARDS;
    region.below = region.above = FightCoverRules::FLOOR_BAND_YARDS;
    std::vector<PathRegion::Point> const points = PathGenerator::FloorPoints(
        bot->GetMap(), region, FightCoverRules::CELL_YARDS, Shift(bot->GetPositionX()), Shift(bot->GetPositionY()));
    std::vector<Cell> cells;
    cells.reserve(points.size());
    for (PathRegion::Point const& point : points)
        cells.push_back({point.at.x, point.at.y, point.at.z});
    FightCoverRules::Build(store.floor, cells, PointOf(bot), bot->GetPositionZ());
    store.hasFloor = !cells.empty();
    store.floorMs = nowMs;
    store.main.live = store.caster.live = false;  // their cells are the old floor's
}

void KeepFloor(Player* bot, Store& store, std::uint32_t nowMs)
{
    bool const asked = store.floorMs != 0;
    if (asked && getMSTimeDiff(store.floorMs, nowMs) < FLOOR_MS)
        return;
    if (!store.hasFloor ||
        FightCoverRules::Apart(store.floor.centre, PointOf(bot)) >= FightCoverRules::FLOOR_MOVED_YARDS ||
        std::fabs(store.floor.z - bot->GetPositionZ()) >= FightCoverRules::FLOOR_MOVED_YARDS)
        AskFloor(bot, store, nowMs);
}

void BeginLook(Player* bot, Store& store, Look& look, Unit const* enemy, std::span<FightCoverRules::Circle const> shut,
               std::uint32_t nowMs)
{
    KeepFloor(bot, store, nowMs);
    if (!store.hasFloor)
        return;
    FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, store.walks);
    FightCoverRules::Begin(look.sweep, store.floor, store.walks, enemy->GetGUID().GetRawValue(), PointOf(enemy),
                           enemy->GetPositionZ());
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
}  // namespace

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

    // What the bot no longer perceives goes with its answers
    if (!enemy)
        store.main.live = false;
    if (!caster || caster == enemy)
        store.caster.live = false;
    if (!caster || store.exitFrom != wants.caster)
        store.exitKnown = false;
    bool const canStand = wants.stand && (anchor || !wants.anchor);
    std::uint64_t const hidesFrom = enemy ? wants.mainEnemy : 0;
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
    if (caster && caster != enemy && (!store.caster.live || store.caster.sweep.enemy != wants.caster || again))
    {
        store.exitKnown = false;
        BeginLook(bot, store, store.caster, caster, shut, nowMs);
    }
    if (enemy && (Worn(bot, store.main, enemy, nowMs) || (again && caster == enemy)))
    {
        BeginLook(bot, store, store.main, enemy, shut, nowMs);
        store.hereDue = store.bestDue = true;
        if (again && caster == enemy)
            store.exitKnown = false;
    }
    if (caster)
    {
        Look& look = caster == enemy ? store.main : store.caster;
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
    std::uint64_t const healerId = wish.hasHealer && healer ? wants.healer : 0;
    bool const healerMoved = store.solvedHealer != healerId || (healerId && Moved(store.solvedHealerAt, wish.healer));
    if (wants.standAgain ||
        (waited && (Moved(store.solvedAnchor, wish.anchor) || healerMoved || (!enemy && Moved(store.solvedAt, at)))))
        store.hereDue = store.bestDue = true;
    if (enemy && (!store.main.live || !store.main.sweep.done))
        return rays;
    if (!enemy)
        KeepFloor(bot, store, nowMs);
    if (!store.hasFloor)
        return rays;

    FightCoverRules::Sweep* const sweep = enemy ? &store.main.sweep : nullptr;
    FightCoverRules::Wish asked = wish;
    asked.hasHealer = healerId != 0;
    Asks const asks{{bot}, store.floor, enemy, anchor, healer, {wish.anchor.x, wish.anchor.y, wants.spotZ}, rays};
    if (store.bestDue && left - rays >= STAND_RAYS)
    {
        FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, store.walks);
        store.best = FightCoverRules::Best(store.floor, store.walks, sweep, shut, asked, asks);
        store.bestDue = false;
        store.solvedMs = nowMs;
        store.solvedAt = at;
        store.solvedAnchor = wish.anchor;
        store.solvedHealer = healerId;
        store.solvedHealerAt = wish.healer;
    }
    if (store.hereDue && rays < left)
    {
        bool healerSees = true;
        if (asked.hasHealer && asked.healerCost > 0.0f)
        {
            ++rays;
            healerSees = Steering::SeesFromPoint(bot, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
                                                 healer, true);
        }
        store.here =
            FightCoverRules::Judge(store.floor, anchorSeen ? sweep : nullptr, CellOf(bot), healerSees, asked, shut);
        store.hereDue = false;
    }
    store.searched = store.searched || (!store.hereDue && !store.bestDue);
    return rays;
}

FightCoverRules::Aimed AimOn(Player* bot, FightCoverRules::Place const& place, float radius)
{
    return FightCoverRules::Aim(place, CellOf(bot), radius, Ground{bot});
}

bool DrawAgain(Player* bot, Store& store, FightCoverRules::Place& way, std::span<FightCoverRules::Circle const> shut)
{
    using FightCoverRules::Drawn;
    PerfMonitorScope const scope(RowOf("steering cover"));
    // Walks of its own: a sweep under way goes by the store's
    FightCoverRules::Walks walks;
    FightCoverRules::Place place;
    std::size_t ground = 0;
    for (std::size_t tries = 0; tries < FightCoverRules::TRIES_MAX; ++tries)
    {
        FightCoverRules::WalkFrom(store.floor, CellOf(bot), shut, walks);
        std::uint16_t const cell = FightCoverRules::CellNear(store.floor, {way.at.x, way.at.y, way.z});
        if (cell == FightCoverRules::NO_CELL || walks.yards[cell] >= FightCoverRules::NO_WAY)
            return false;
        Drawn const drawn = FightCoverRules::Draw(store.floor, walks, cell, shut, Ground{bot}, ground, place);
        if (drawn == Drawn::Yes)
            way = place;
        if (drawn != Drawn::Closed)
            return drawn == Drawn::Yes;
    }
    return false;
}

bool Over(Player* bot, Query const& query, std::uint32_t nowMs)
{
    constexpr std::uint32_t forgottenMs = 1000;
    return !query.live || getMSTimeDiff(query.askedMs, nowMs) > forgottenMs ||
           FightCoverRules::Apart(query.from, PointOf(bot)) >= FightCoverRules::FLOOR_MOVED_YARDS;
}

void Begin(Player* bot, Query& query, std::span<std::uint64_t const> enemies, std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover"));
    query.count = std::min(enemies.size(), HIDDEN_ENEMIES);
    std::copy_n(enemies.begin(), query.count, query.enemies.begin());
    query.begun = query.rounds = 0;
    query.spoilt = false;
    query.live = true;
    query.from = PointOf(bot);
    query.askedMs = nowMs;
    AskFloor(bot, query.search, nowMs);
}

Answer Ask(Player* bot, Query& query, HiddenRules::Memory const* memory, std::span<FightCoverRules::Circle const> shut,
           FightCoverRules::Place& place, std::size_t& rays, std::uint32_t nowMs)
{
    PerfMonitorScope const scope(RowOf("steering cover"));
    query.askedMs = nowMs;
    FightCoverRules::Floor& floor = query.search.floor;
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
            FightCoverRules::WalkFrom(floor, CellOf(bot), shut, query.search.walks);
            FightCoverRules::Begin(sweep, floor, query.search.walks, query.enemies[i], PointOf(enemy),
                                   enemy->GetPositionZ());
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
    FightCoverRules::WalkFrom(floor, CellOf(bot), shut, query.search.walks);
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
}  // namespace FightCover
