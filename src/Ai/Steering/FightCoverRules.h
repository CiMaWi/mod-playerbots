/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTCOVERRULES_H
#define _PLAYERBOT_FIGHTCOVERRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "FightPlaceRules.h"
#include "SteeringRules.h"

// The place search (positioning INTERFACE.md section 1.4, VP12): where near the bot an enemy does not see it, and the
// way there. Game-free: the floor's points come in, rays and ground questions are asked of the caller. FightCover asks
// the live map, tests/fight-cover-selftest.cpp a drawn floor, tools/nav/cover a map's files.
//
// A floor (Build) is a lattice of points with its joins; WalkFrom measures the walk to each. A sweep (Begin, Next,
// Answer; Advance does all three) finds which of them the enemy sees with few rays: sectors as the enemy sees them,
// halved from the far end, those of a higher enemy in slices. It believes that an obstacle hides all behind it, so Exit
// and Best ask a ray of the very cell they answer. Distances and radii are centre distances in yards, a walk's length
// counts the height.
//
// Choices the design leaves open:
// - A diagonal join needs a side cell joined to both its ends. The mesh stands 0.53 yd off each side of a wall, so a
//   step along the lattice (1 yd) never crosses one, but a diagonal (1.41 yd) could cross a thin wall.
// - Shut ground is closed to cells so near a circle that a step between two free ones never cuts it (ShutYards).
// - `walk` and `edge` are measured on the drawn way, not on the lattice, which is up to 8 % longer.
// - Place::corners holds the way's points, the place itself the last of them.
// - Aim points a yard past a corner, so that the bot runs through it and sees the next point before it is there.
// - A stand's way keeps the anchor in sight where it is asked (SeesOnWay): else the fight's path to sight takes the bot
//   back on it, and the two take turns.
// - A stand's cost may count what it sees of the ground beside its anchor (Wish::sideCost, SidesOf). Such a solve asks
//   more than a step's rays, so it goes over several (BestOver); the others are done in one (Best).
// - How far a stand may lie is a value of the request (Wish::walk); the walk searched, the floor's radius, its cells
//   and the parts it is asked in follow from it (SearchYards to PartOf). STAND_WALK_YARDS and the three beside it are
//   what a bot without a longer walk has.
// - A stand may cost by its distance to enemies (Wish::threats, KeepOffCost). With `budget` EXIT_FAR_YARDS
//   its exit costs nothing: then a place is judged by its distance alone, asks no ray for cover and knows no exit, also
//   when there is a sweep, which a hide keeps (AsksCover).
namespace FightCoverRules
{
using SteeringRules::Point;

constexpr float CELL_YARDS = 1.0f;
constexpr std::size_t CELLS_MAX = 1100;  // a full disc of FLOOR_YARDS is 1,018
constexpr float FLOOR_YARDS = 18.0f;
constexpr float FLOOR_BAND_YARDS = 6.0f;
constexpr float FLOOR_MOVED_YARDS = 4.0f;
constexpr float JOIN_SLOPE = 1.2f;  // two cells join up to this many yards of height a yard of distance
constexpr float SEARCH_WALK_YARDS = 14.0f;
constexpr float STAND_WALK_YARDS = 8.0f;
constexpr float SECTOR_YARDS = 1.5f;  // at the bot
// An enemy so much higher than the bot sees the ground behind a shadow again: its sectors are cut into slices so deep
constexpr float ABOVE_YARDS = 3.0f;
constexpr float SLICE_YARDS = 5.0f;
constexpr std::size_t SLICES_MAX = 64;
constexpr std::size_t EDGE_RAYS = 12;
constexpr float DEPTH_YARDS = 2.0f;
constexpr float CORNER_RADIUS = 0.25f;
constexpr std::array<float, 2> AIM_PAST{1.0f, 0.5f};  // yards past a corner, the first the ground allows
constexpr float LEFT_YARDS = 2.0f;
constexpr float EXIT_FAR_YARDS = 14.0f;
constexpr std::uint32_t SWEEP_MS = 1600;
constexpr std::uint32_t SOLVE_MS =
    400;  // its stands are solved within so long of a sweep's end: a step with all rays free
constexpr float SWEEP_MOVED_YARDS = 2.0f;
constexpr std::uint32_t CHECK_MS = 500;
constexpr std::size_t RAYS_STEP = 12;
constexpr std::size_t TRIES_MAX = 4;
constexpr std::size_t GROUND_MAX = 12;
constexpr std::size_t WAY_CORNERS = 4;
// With a longer walk a sweep takes more than SWEEP_MS (28 yd: 2.0 s on average), as with a higher enemy (2.3 s), so a
// new one waits for its stands (Outlasts)
constexpr float SOLVE_FIRST_YARDS = 20.0f;
constexpr float WAY_SIGHT_YARDS = 3.0f;  // a stand's way is asked for its anchor's sight this far apart
constexpr std::size_t WAY_RAYS = 3;      // kept for the way of a stand that waits
constexpr float SIDE_YARDS = 5.0f;       // so far to each side of its anchor a stand is asked for its sight too
constexpr std::size_t SIDES = 2;         // a ray each
constexpr std::size_t SOLVE_STEPS = 4;   // BestOver: at most so many steps a solve, the last for the ways alone
constexpr float WALK_WEIGHT = 0.35f;
constexpr float EXIT_WEIGHT = 1.5f;
constexpr float DEPTH_WEIGHT = 2.0f;
// [E] What an enemy player near a stand costs. Most spells that control, silence or interrupt reach 20 or 30 yd, so one
// that fights from afar costs by the yard within KEEP_OFF_YARDS, a yard more than 30, and a step more where the short
// ones reach too. A melee one costs less and only near by. One that stands 5 yd inside the 31 is worth the walk out
constexpr float KEEP_OFF_YARDS = 31.0f;
constexpr float KEEP_OFF_NEAR_YARDS = 21.0f;
constexpr float KEEP_OFF_WEIGHT = 1.0f;
constexpr float KEEP_OFF_NEAR_COST = 4.0f;
constexpr float KEEP_OFF_MELEE_YARDS = 12.0f;
constexpr float KEEP_OFF_MELEE_WEIGHT = 0.8f;
constexpr float START_YARDS = 1.5f;    // the bot stands on the floor when a cell is this near ...
constexpr float START_HEIGHT = 2.0f;   // ... and this near in height
constexpr float BARRED_YARDS = 0.05f;  // a cell is barred from a place, not from ground farther off than this
constexpr float SAMPLE_YARDS = 0.5f;   // the way's sight is read this far apart
constexpr float NO_WAY = 1.0e9f;
constexpr std::uint16_t NO_CELL = 0xFFFF;

#ifdef FIGHT_COVER_RULES_MUTANTS
// The selftest's wrong rules, one per invariant (section 1.15); none of it exists outside the test's build
enum class Mutant : std::uint8_t
{
    None,
    ThroughShut,       // 1: ways cross shut ground
    TrustsSweep,       // 13: an answered place was not asked itself
    SweepsNearFirst,   // 14: a sector is judged by its nearest cell
    SweepsWhole,       // 14: a sector is not cut, though the enemy stands higher
    RaysUnbounded,     // 16: a step asks every sector
    ShutByChaser,      // 19: an enemy as fast as the bot shuts the ground round it
    ForgetsPace,       // 19: a slower one counts its reach only
    WayUnseen,         // 13: a stand's way may leave its anchor's sight
    CornerRadiusWide,  // 20: a corner is a point like the last one
    SweepsInCast,      // 14: the caster's sweep is made anew while its cast runs
    CutsCorners,       // a diagonal join needs no side cell: ways through thin walls
    ForgetsHealer,     // VP16: a stand out of the own healer's sight costs no more
    AsksBeside,        // VP16: a stand the healer does not see is taken up before others are asked
    ForgetsDiscs,      // VP17: a hidden place may lie where a hidden enemy is suspected
    SearchesNear,      // FAR: the walks end at SEARCH_WALK_YARDS whatever walk is asked for
    FloorAtOnce,       // FAR: a large floor is asked in one part
    RingsOverlap,      // FAR: a point on the line between two parts is in both
    WayOutOfReach,     // FAR: a long way may leave its anchor's reach
    HidesNear,         // HIDDEN: a hidden place is looked for as near as ever, whatever walk is asked for
    AsksHealers,       // HIDDEN: a healer takes one of the places asked for though it is to be left out
    GuessesHealer,     // HIDDEN: a class that can heal is a healer, seen healing or not
    HoldsInShut,       // HIDDEN: a held place is good in shut ground
    HoldsHalfSeen,     // HIDDEN: ... and when only the nearest enemy does not see it
    ForgetsSides,      // WIDE: a stand that loses its anchor within a few yards costs no more
    ForgetsAnswers,    // WIDE: a solve begins anew in each of its steps
    SolvesAtOnce,      // WIDE: a solve asks all its rays in one step
    ForgetsThreats,    // OFF: a stand near an enemy costs no more
    FearsMelee,        // OFF: a melee enemy costs as much as a caster
    ReadsSweep,        // OFF: exits that count for nothing are asked all the same
    TrustsOldRays,     // WIDE: a covered place the sweep asked is not asked again, though its enemy may have moved
    GivesUpAtFirst,    // a way whose first cell the bot cannot walk to is given up, though another is open
    TowardBlind,       // OUT: a point toward an enemy is not asked whether it sees it
    TowardFar,         // OUT: ... may lie farther than its walk
    TowardLeavesMate,  // OUT: ... or out of the mate's reach
    TowardForgets      // OUT: what the looks before refused is asked again
};
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
#define FIGHT_COVER_RIGHT
#endif

struct Cell
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Circle  // shut ground
{
    Point at;
    float radius = 0.0f;
};

struct Floor  // floor points a yard apart, the lattice fixed in the world, each with its up to 8 walkable neighbours
{
    Point centre;
    float z = 0.0f;
    std::vector<Cell> cells;                          // at most Build's `most`, the nearest kept
    std::vector<std::array<std::uint16_t, 8>> joins;  // by direction (STEPS)
    // The lattice's index: the first cell over each of its places, the next storey of each cell
    std::int32_t firstX = 0;
    std::int32_t firstY = 0;
    std::int32_t across = 0;
    std::int32_t up = 0;
    std::vector<std::uint16_t> heads;
    std::vector<std::uint16_t> storeys;
    // The cells no straight walk leads to from `barredFrom`, by a ground question (Bar)
    Point barredFrom;
    std::vector<std::uint16_t> barred;
};

struct Walks  // from the bot, by joins, up to `most` yards
{
    std::vector<float> yards;
    std::vector<std::uint16_t> from;
    Cell bot;
    float most = SEARCH_WALK_YARDS;
};

enum class Sight : std::uint8_t
{
    Unknown,
    Seen,
    Hidden
};

struct Sweep  // one enemy's sight of the cells the bot can walk to
{
    std::uint64_t enemy = 0;
    Point at;  // the enemy's place it was asked for
    float z = 0.0f;
    std::uint32_t doneMs = 0;
    bool done = false;
    bool halved = false;  // every sector is; what is left are the rays along the shadows' edges (EdgeCell)
    std::size_t edgeRays = 0;
    std::vector<Sight> sight;
    std::vector<std::uint8_t> asked;  // a ray answered this very cell
    struct Sector                     // the halving's two ends: cells before `seen` are seen, from `hidden` on hidden
    {
        std::uint16_t first = 0;
        std::uint16_t count = 0;
        std::uint16_t seen = 0;
        std::uint16_t hidden = 0;
    };
    std::vector<Sector> sectors;
    std::vector<std::uint16_t> order;     // the cells by sector, nearest to the enemy first
    std::vector<std::uint16_t> sectorOf;  // by cell
};

struct Place
{
    bool found = false;
    Point at;
    float z = 0.0f;
    float walk = 0.0f;  // yards from the bot to it
    float edge = 0.0f;  // yards until the way is out of that sight for good
    std::array<Point, WAY_CORNERS> corners{};
    std::uint8_t cornerCount = 0;
    std::array<float, WAY_CORNERS> heights{};  // the corners' ground
    Point from;                                // where the way begins
};

struct Threat  // an enemy player a stand keeps off
{
    Point at;
    bool melee = false;
};

struct Stand
{
    Place place;
    float exitYards = EXIT_FAR_YARDS;
    bool healerSees = true;
    std::size_t unseen = 0;  // of the places beside its anchor (SidesOf)
    float off = 0.0f;        // what of the cost is its nearness to enemies (Wish::threats)
    float cost = 0.0f;
    float farther = NO_WAY;  // the least cost of a place with an exit beyond Wish::walk but within Wish::longest, by
                             // the sweep alone: it says why there is none, and nobody goes there
    // The covered place exitYards away; not known without an exit
    bool exitKnown = false;
    Cell exit;
};

struct Wish  // what a stand must have and what it costs
{
    Point anchor;
    float most = 0.0f;   // within this of the anchor
    float least = 0.0f;  // and farther than this
    float budget = 0.0f;
    bool hasLeft = false;  // no candidate within LEFT_YARDS of `left`, the place that just failed
    Point left;
    bool hasHealer = false;
    Point healer;
    float healerMost = 0.0f;
    float healerCost = 0.0f;
    float walk = STAND_WALK_YARDS;    // no stand farther than this
    float longest = 0.0f;             // what it may be at another moment (Stand::farther)
    float sideCost = 0.0f;            // for each place beside the anchor a stand does not see; 0: not asked
    std::span<Threat const> threats;  // the enemies a stand keeps off; the caller's, for the call
};

// Whether the exit counts for a stand at all; where not, a sweep is not read either
inline bool AsksCover(Wish const& wish)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::ReadsSweep))
        return true;
#endif
    return wish.budget < EXIT_FAR_YARDS;
}

// ---- What a stand's walk brings with it ----

// Whether a walk is longer than a bot's without the far keys
inline bool Far(float walk) { return walk > STAND_WALK_YARDS; }
// The walks searched for it: its exit lies beyond the stand
inline float SearchYards(float walk) { return SEARCH_WALK_YARDS - STAND_WALK_YARDS + walk; }
// The floor's radius: FLOOR_MOVED_YARDS more, until it is asked anew
inline float FloorYards(float walk) { return FLOOR_YARDS - STAND_WALK_YARDS + walk; }
// The cells a floor of that radius keeps
inline std::size_t CellsFor(float floorYards)
{
    float const times = floorYards / FLOOR_YARDS;
    return std::min<std::size_t>(NO_CELL - 1, static_cast<std::size_t>(static_cast<float>(CELLS_MAX) * times * times));
}

// Asking for a floor costs by its area, and a few milliseconds on large polygons for a disc of FLOOR_YARDS. So a
// larger one is asked as rings of equal area, none larger than that disc, one a step
inline std::size_t PartsOf(float floorYards)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::FloorAtOnce))
        return 1;
#endif
    float const times = floorYards / FLOOR_YARDS;
    return std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(times * times - 0.001f)));
}

struct Ring
{
    float least = 0.0f;
    float greatest = 0.0f;
};

// Where the first `rings` parts end
inline float PartEnd(float floorYards, std::size_t rings)
{
    return floorYards * std::sqrt(static_cast<float>(rings) / static_cast<float>(PartsOf(floorYards)));
}

// The ring to ask for. It overlaps the ones beside it by a hair, for the caller rounds a distance in its own way;
// InPart then says which part a point near the line belongs to
inline Ring PartOf(float floorYards, std::size_t part)
{
    constexpr float hair = 0.01f;
    return {part ? PartEnd(floorYards, part) - hair : 0.0f,
            part + 1 < PartsOf(floorYards) ? PartEnd(floorYards, part + 1) + hair : floorYards};
}

inline bool InPart(Point at, Point centre, float floorYards, std::size_t part)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::RingsOverlap))
        return true;
#endif
    float const yards = SteeringRules::Length(SteeringRules::Sub(at, centre));
    return (!part || yards > PartEnd(floorYards, part)) &&
           (part + 1 >= PartsOf(floorYards) || yards <= PartEnd(floorYards, part + 1));
}

// The lattice's eight directions; the opposite of k is (k + 4) % 8, the sides of an odd (diagonal) one k - 1 and k + 1
constexpr std::array<std::pair<int, int>, 8> STEPS{
    {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}}};

inline Point Flat(Cell cell) { return {cell.x, cell.y}; }
inline float Apart(Point a, Point b) { return SteeringRules::Length(SteeringRules::Sub(a, b)); }
inline float Apart(Cell a, Cell b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

// Shut to cells: from two cells at this distance or farther, a step between them stays out of the circle
inline float ShutYards(Circle const& circle)
{
    return std::sqrt(circle.radius * circle.radius + 0.5f * CELL_YARDS * CELL_YARDS);
}

inline bool Shut(Point at, std::span<Circle const> shut)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::ThroughShut))
        return false;
#endif
    return std::any_of(shut.begin(), shut.end(),
                       [at](Circle const& circle) { return Apart(at, circle.at) < ShutYards(circle); });
}

// Shut to a way that begins at `bot`: a circle the bot stands in only closes behind it (WalkFrom)
inline bool ShutAhead(Point at, Point bot, std::span<Circle const> shut)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::ThroughShut))
        return false;
#endif
    return std::any_of(shut.begin(), shut.end(), [at, bot](Circle const& circle)
                       { return Apart(at, circle.at) < ShutYards(circle) && Apart(bot, circle.at) >= circle.radius; });
}

// A straight piece of a way stays out of shut ground; out of a circle it begins in, it leaves for good
inline bool PieceFree(Point a, Point b, std::span<Circle const> shut)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::ThroughShut))
        return true;
#endif
    return std::none_of(shut.begin(), shut.end(),
                        [a, b](Circle const& circle)
                        {
                            Point const from = SteeringRules::Sub(a, circle.at);
                            return SteeringRules::Length(from) >= circle.radius &&
                                   SteeringRules::SegmentMin(from, SteeringRules::Sub(b, circle.at)) < circle.radius;
                        });
}

// The ground the enemy the bot steps back from (Steering::BackEnemy) shuts round itself: as far as the bot can keep
// away from it. One after the bot and as fast comes along to every place, so it shuts nothing. `pace`: the enemy's
// facts of FillEnemyPace, the bot's speed, enemyReach and nextCastSeconds
inline std::optional<Circle> EnemyGround(FightPlaceRules::Facts const& pace, Point enemy, bool afterBot)
{
    float yards = pace.enemyReach + FightPlaceRules::BACK_MARGIN_YARDS;
    if (!afterBot)
        return Circle{enemy, yards};
    bool asFast = FightPlaceRules::FollowSpeed(pace) >= pace.speed;
    float way = FightPlaceRules::ReturnSpeed(pace) * pace.nextCastSeconds;
#ifndef FIGHT_COVER_RIGHT
    asFast = asFast && !Wrong(Mutant::ShutByChaser);
    if (Wrong(Mutant::ForgetsPace))
        way = 0.0f;
#endif
    if (asFast)
        return std::nullopt;
    return Circle{enemy, yards + way};
}

// ---- The floor ----

// The lattice's place of a world coordinate
inline std::int32_t Index(float at) { return static_cast<std::int32_t>(std::lround(at / CELL_YARDS)); }

inline std::uint16_t HeadAt(Floor const& floor, std::int32_t x, std::int32_t y)
{
    x -= floor.firstX;
    y -= floor.firstY;
    if (x < 0 || y < 0 || x >= floor.across || y >= floor.up)
        return NO_CELL;
    return floor.heads[static_cast<std::size_t>(y) * floor.across + x];
}

// The cell over a lattice place nearest in height, within `most`
inline std::uint16_t CellAt(Floor const& floor, std::int32_t x, std::int32_t y, float z, float most)
{
    std::uint16_t best = NO_CELL;
    for (std::uint16_t c = HeadAt(floor, x, y); c != NO_CELL; c = floor.storeys[c])
        if (float const apart = std::fabs(floor.cells[c].z - z); apart <= most)
        {
            best = c;
            most = apart;
        }
    return best;
}

// The cell nearest to a place on the floor, NO_CELL without one within START_YARDS
inline std::uint16_t CellNear(Floor const& floor, Cell at)
{
    std::uint16_t best = NO_CELL;
    float bestYards = START_YARDS;
    for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy)
        {
            std::uint16_t const c = CellAt(floor, Index(at.x) + dx, Index(at.y) + dy, at.z, START_HEIGHT);
            if (c == NO_CELL)
                continue;
            if (float const yards = Apart(Flat(floor.cells[c]), Flat(at)); yards < bestYards)
            {
                best = c;
                bestYards = yards;
            }
        }
    return best;
}

// `cells`: floor points whose x and y are whole CELL_YARDS of the world
inline void Build(Floor& floor, std::span<Cell const> cells, Point centre, float z, std::size_t most = CELLS_MAX)
{
    floor.centre = centre;
    floor.z = z;
    floor.barred.clear();
    floor.cells.assign(cells.begin(), cells.end());
    if (floor.cells.size() > most)
    {
        Cell const middle{centre.x, centre.y, z};
        std::nth_element(floor.cells.begin(), floor.cells.begin() + most, floor.cells.end(),
                         [middle](Cell a, Cell b) { return Apart(a, middle) < Apart(b, middle); });
        floor.cells.resize(most);
    }
    std::size_t const n = floor.cells.size();
    floor.joins.resize(n);
    floor.storeys.assign(n, NO_CELL);
    floor.heads.clear();
    floor.across = floor.up = 0;
    for (auto& joins : floor.joins)
        joins.fill(NO_CELL);
    if (!n)
        return;

    auto const [west, east] =
        std::minmax_element(floor.cells.begin(), floor.cells.end(), [](Cell a, Cell b) { return a.x < b.x; });
    auto const [south, north] =
        std::minmax_element(floor.cells.begin(), floor.cells.end(), [](Cell a, Cell b) { return a.y < b.y; });
    floor.firstX = Index(west->x);
    floor.firstY = Index(south->y);
    floor.across = Index(east->x) - floor.firstX + 1;
    floor.up = Index(north->y) - floor.firstY + 1;
    floor.heads.assign(static_cast<std::size_t>(floor.across) * floor.up, NO_CELL);
    for (std::size_t c = 0; c < n; ++c)
    {
        std::uint16_t& head =
            floor.heads[static_cast<std::size_t>(Index(floor.cells[c].y) - floor.firstY) * floor.across +
                        (Index(floor.cells[c].x) - floor.firstX)];
        floor.storeys[c] = head;
        head = static_cast<std::uint16_t>(c);
    }

    // Straight joins first: a diagonal one needs them. Of two storeys each takes the nearest, and only both ways
    auto const nearest = [&floor](std::uint16_t c, std::size_t k)
    {
        auto const [dx, dy] = STEPS[k];
        Cell const& cell = floor.cells[c];
        float const slope = JOIN_SLOPE * CELL_YARDS * (k % 2 ? 1.41421356f : 1.0f);
        return CellAt(floor, Index(cell.x) + dx, Index(cell.y) + dy, cell.z, slope);
    };
    for (std::size_t const diagonal : {0u, 1u})
        for (std::size_t c = 0; c < n; ++c)
            for (std::size_t k = diagonal; k < 4; k += 2)
            {
                std::uint16_t const own = static_cast<std::uint16_t>(c);
                std::uint16_t const other = nearest(own, k);
                if (other == NO_CELL || nearest(other, k + 4) != own)
                    continue;
                auto const joined = [&floor, own, other](std::size_t first, std::size_t second)
                {
                    std::uint16_t const side = floor.joins[own][first];
                    return side != NO_CELL && floor.joins[side][second] == other;
                };
                bool around = !diagonal || joined(k - 1, k + 1) || joined(k + 1, k - 1);
#ifndef FIGHT_COVER_RIGHT
                around = around || Wrong(Mutant::CutsCorners);
#endif
                if (!around)
                    continue;
                floor.joins[own][k] = other;
                floor.joins[other][k + 4] = own;
            }
}

// A ground question found no way between them
inline void Close(Floor& floor, std::uint16_t a, std::uint16_t b)
{
    std::replace(floor.joins[a].begin(), floor.joins[a].end(), b, NO_CELL);
    std::replace(floor.joins[b].begin(), floor.joins[b].end(), a, NO_CELL);
}

// A ground question found no straight walk from the bot to the cell its way begins with
inline void Bar(Floor& floor, Point bot, std::uint16_t cell)
{
    if (Apart(floor.barredFrom, bot) >= BARRED_YARDS)
        floor.barred.clear();
    floor.barredFrom = bot;
    floor.barred.push_back(cell);
}

inline bool Barred(Floor const& floor, Point bot, std::uint16_t cell)
{
    return !floor.barred.empty() && Apart(floor.barredFrom, bot) < BARRED_YARDS &&
           std::find(floor.barred.begin(), floor.barred.end(), cell) != floor.barred.end();
}

// ---- Walks ----

// The shortest walks outward from the cells whose yards are below NO_WAY, up to `most`; may(a, b): the step is open
template <class May>
void Spread(Floor const& floor, std::vector<float>& yards, std::vector<std::uint16_t>& from, float most, May const& may)
{
    using Open = std::pair<float, std::uint16_t>;
    auto const later = [](Open const& a, Open const& b) { return a > b; };
    std::vector<Open> open;
    open.reserve(yards.size());
    for (std::size_t c = 0; c < yards.size(); ++c)
        if (yards[c] < NO_WAY)
            open.emplace_back(yards[c], static_cast<std::uint16_t>(c));
    std::make_heap(open.begin(), open.end(), later);
    while (!open.empty())
    {
        std::pop_heap(open.begin(), open.end(), later);
        auto const [walked, cell] = open.back();
        open.pop_back();
        if (walked > yards[cell])
            continue;
        for (std::uint16_t const next : floor.joins[cell])
        {
            if (next == NO_CELL)
                continue;
            float const there = walked + Apart(floor.cells[cell], floor.cells[next]);
            if (there > most || there >= yards[next] || !may(cell, next))
                continue;
            yards[next] = there;
            from[next] = cell;
            open.emplace_back(there, next);
            std::push_heap(open.begin(), open.end(), later);
        }
    }
}

// The walks from the bot, up to `most` yards. Into shut ground none leads; one may begin in a circle the bot stands in
// and leaves it once
inline void WalkFrom(Floor const& floor, Cell bot, std::span<Circle const> shut, Walks& walks,
                     float most = SEARCH_WALK_YARDS)
{
    std::size_t const n = floor.cells.size();
    walks.bot = bot;
    walks.most = most;
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::SearchesNear))
        most = SEARCH_WALK_YARDS;
#endif
    walks.yards.assign(n, NO_WAY);
    walks.from.assign(n, NO_CELL);
    std::uint16_t const start = CellNear(floor, bot);
    if (start == NO_CELL)
        return;

    enum Ground : std::uint8_t
    {
        FREE,
        OWN,
        CLOSED
    };
    std::vector<std::uint8_t> ground(n, FREE);
    if (!shut.empty())
        for (std::size_t c = 0; c < n; ++c)
        {
            Point const at = Flat(floor.cells[c]);
            if (Shut(at, shut))
                ground[c] = ShutAhead(at, Flat(bot), shut) ? CLOSED : OWN;
        }

    auto const begin = [&](std::uint16_t c)
    {
        if (c != NO_CELL && ground[c] != CLOSED && !Barred(floor, Flat(bot), c) &&
            PieceFree(Flat(bot), Flat(floor.cells[c]), shut))
            walks.yards[c] = Apart(floor.cells[c], bot);
    };
    begin(start);
    for (std::uint16_t const next : floor.joins[start])
        begin(next);
    // Something stands between the bot and the nearest cell, so that one's joins say nothing about the bot's side of it
    if (Barred(floor, Flat(bot), start))
        for (auto const& [dx, dy] : STEPS)
            begin(
                CellAt(floor, Index(floor.cells[start].x) + dx, Index(floor.cells[start].y) + dy, bot.z, START_HEIGHT));
    Spread(floor, walks.yards, walks.from, most,
           [&](std::uint16_t a, std::uint16_t b)
           {
               return ground[b] == FREE || (ground[b] == OWN && ground[a] == OWN &&
                                            PieceFree(Flat(floor.cells[a]), Flat(floor.cells[b]), shut));
           });
}

// ---- The sweep ----

// `slices`: whether the sectors of a higher enemy are cut; it takes some three times the rays, too long for a cast's
// sweep
inline void Begin(Sweep& sweep, Floor const& floor, Walks const& walks, std::uint64_t enemy, Point at, float z,
                  bool slices = true)
{
    std::size_t const n = floor.cells.size();
    sweep.enemy = enemy;
    sweep.at = at;
    sweep.z = z;
    sweep.doneMs = 0;
    sweep.edgeRays = 0;
    sweep.sight.assign(n, Sight::Unknown);
    sweep.asked.assign(n, 0);
    sweep.sectorOf.assign(n, NO_CELL);
    sweep.sectors.clear();
    sweep.order.clear();

    float const apart = std::max(CELL_YARDS, Apart(at, Flat(walks.bot)));
    std::size_t const count = static_cast<std::size_t>(SteeringRules::TWO_PI * apart / SECTOR_YARDS);
    bool sliced = slices && z - walks.bot.z >= ABOVE_YARDS;
#ifndef FIGHT_COVER_RIGHT
    sliced = sliced && !Wrong(Mutant::SweepsWhole);
#endif
    std::vector<std::pair<std::uint32_t, float>> keys(n);
    for (std::size_t c = 0; c < n; ++c)
    {
        if (walks.yards[c] >= NO_WAY)
            continue;
        Point const to = SteeringRules::Sub(Flat(floor.cells[c]), at);
        float const turn = (std::atan2(to.y, to.x) + FightPlaceRules::PI) / SteeringRules::TWO_PI;
        std::size_t const sector = std::min(count - 1, static_cast<std::size_t>(turn * static_cast<float>(count)));
        float const yards = SteeringRules::Length(to);
        std::size_t const slice = sliced ? static_cast<std::size_t>(yards / SLICE_YARDS) : 0;
        keys[c] = {static_cast<std::uint32_t>(sector * SLICES_MAX + std::min(slice, SLICES_MAX - 1)), yards};
        sweep.order.push_back(static_cast<std::uint16_t>(c));
    }
    std::sort(sweep.order.begin(), sweep.order.end(),
              [&keys](std::uint16_t a, std::uint16_t b) { return keys[a] != keys[b] ? keys[a] < keys[b] : a < b; });
    for (std::size_t i = 0; i < sweep.order.size(); ++i)
    {
        if (!i || keys[sweep.order[i]].first != keys[sweep.order[i - 1]].first)
            sweep.sectors.push_back({static_cast<std::uint16_t>(i), 0, 0, 0});
        Sweep::Sector& sector = sweep.sectors.back();
        sector.hidden = ++sector.count;
        sweep.sectorOf[sweep.order[i]] = static_cast<std::uint16_t>(sweep.sectors.size() - 1);
    }
    sweep.halved = sweep.done = sweep.sectors.empty();
}

// A sweep that leaves no time to solve its stands before the next is due: made anew then it would never give them
inline bool Outlasts(Sweep const& sweep, std::uint32_t beganMs)
{
    return sweep.done && sweep.doneMs - beganMs + SOLVE_MS >= SWEEP_MS;
}

// The place in its order a sector asks next: its farthest cell first, then the middle of what is open
inline std::uint16_t Due(Sweep::Sector const& sector)
{
    bool ends = sector.hidden == sector.count;
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::SweepsNearFirst))
        return sector.first;
#endif
    std::uint16_t const at = ends ? sector.count - 1 : static_cast<std::uint16_t>((sector.seen + sector.hidden) / 2);
    return static_cast<std::uint16_t>(sector.first + at);
}

// A sector takes the ground beside a shadow for a part of it or the other way round. So a sweep's last rays, EDGE_RAYS
// at most, go to the cells it believes seen without a ray beside one it believes hidden, the nearest to the bot first:
// a wrong one there spoils the hidden cells round it. The next cell to ask, NO_CELL for none
inline std::uint16_t EdgeCell(Sweep const& sweep, Floor const& floor, Walks const& walks)
{
    std::uint16_t best = NO_CELL;
    for (std::uint16_t const cell : sweep.order)
    {
        if (sweep.sight[cell] != Sight::Seen || sweep.asked[cell] ||
            (best != NO_CELL && walks.yards[cell] >= walks.yards[best]))
            continue;
        auto const& joins = floor.joins[cell];
        if (std::any_of(joins.begin(), joins.end(),
                        [&sweep](std::uint16_t next) { return next != NO_CELL && sweep.sight[next] == Sight::Hidden; }))
            best = cell;
    }
    return best;
}

// The cells whose rays are due now, at most one a sector, then one along an edge; the number written, 0: the sweep has
// all it asks for
inline std::size_t Next(Sweep const& sweep, Floor const& floor, Walks const& walks, std::span<std::uint16_t> cells)
{
    std::size_t n = 0;
    if (sweep.halved && !cells.empty() && sweep.edgeRays < EDGE_RAYS)
    {
        cells[0] = EdgeCell(sweep, floor, walks);
        return cells[0] == NO_CELL ? 0 : 1;
    }
    for (Sweep::Sector const& sector : sweep.sectors)
    {
        if (n == cells.size())
            break;
        if (sector.seen < sector.hidden)
            cells[n++] = sweep.order[Due(sector)];
    }
    return n;
}

// A ray's answer for a cell of Next
inline void Answer(Sweep& sweep, std::uint16_t cell, bool seen)
{
    sweep.asked[cell] = 1;
    if (sweep.halved)
    {
        ++sweep.edgeRays;
        sweep.sight[cell] = seen ? Sight::Seen : Sight::Hidden;
        return;
    }
    Sweep::Sector& sector = sweep.sectors[sweep.sectorOf[cell]];
    std::uint16_t const at = static_cast<std::uint16_t>(Due(sector) - sector.first);
    if (seen)
        sector.seen = static_cast<std::uint16_t>(at + 1);
    else
        sector.hidden = at;
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::SweepsNearFirst))
        (seen ? sector.seen : sector.hidden) = seen ? sector.count : 0;
#endif
    if (sector.seen < sector.hidden)
        return;
    for (std::uint16_t i = 0; i < sector.count; ++i)
        sweep.sight[sweep.order[sector.first + i]] = i < sector.seen ? Sight::Seen : Sight::Hidden;
    sweep.halved = std::all_of(sweep.sectors.begin(), sweep.sectors.end(),
                               [](Sweep::Sector const& one) { return one.seen >= one.hidden; });
}

// Asks a sweep on with at most `rays` rays; sees(cell): the enemy sees it. `nowMs` stamps its end. Returns the rays
template <class Sees>
std::size_t Advance(Sweep& sweep, Floor const& floor, Walks const& walks, std::size_t rays, std::uint32_t nowMs,
                    Sees const& sees)
{
    std::size_t asked = 0;
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::RaysUnbounded))
        rays = std::numeric_limits<std::size_t>::max();
#endif
    std::array<std::uint16_t, RAYS_STEP> due;
    while (!sweep.done && asked < rays)
    {
        std::size_t const n = Next(sweep, floor, walks, std::span(due).first(std::min(due.size(), rays - asked)));
        for (std::size_t i = 0; i < n; ++i)
            Answer(sweep, due[i], sees(due[i]));
        asked += n;
        if (n)
            continue;
        sweep.done = true;
        sweep.doneMs = nowMs;
    }
    return asked;
}

// Out of the enemy's sight with all round it, as far as the sweep knows
inline bool Covered(Floor const& floor, Sweep const& sweep, std::uint16_t cell)
{
    auto const& joins = floor.joins[cell];
    return sweep.sight[cell] == Sight::Hidden &&
           std::none_of(joins.begin(), joins.end(),
                        [&sweep](std::uint16_t next) { return next != NO_CELL && sweep.sight[next] == Sight::Seen; });
}

// Cells no answer may lie on or beside, whoever sees them; near(cell) says which. Of a sweep that is halved
template <class Near>
void Spoil(Sweep& sweep, Floor const& floor, Near const& isNear)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::ForgetsDiscs))
        return;
#endif
    for (std::size_t c = 0; c < floor.cells.size(); ++c)
        if (isNear(floor.cells[c]))
            sweep.sight[c] = Sight::Seen;
}

// How many tries of Exit a step's rays allow with so many sweeps
inline std::size_t TriesFor(std::size_t sweeps)
{
    return std::clamp<std::size_t>(RAYS_STEP / std::max<std::size_t>(sweeps, 1), 1, TRIES_MAX);
}

// ---- A place out of the sight of all (Steering::HiddenPlace) ----

constexpr float HIDDEN_WALK_MOST = 24.0f;  // the longest walk to one that may be asked for

// The stand's walk that brings a search of `walk` yards with it: the floor, its cells and its parts follow from that
// (SearchYards to PartOf); for SEARCH_WALK_YARDS they are the constants
inline float HiddenStandWalk(float walk)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::HidesNear))
        return STAND_WALK_YARDS;
#endif
    return STAND_WALK_YARDS + std::clamp(walk, 0.0f, HIDDEN_WALK_MOST) - SEARCH_WALK_YARDS;
}

// An enemy player the bot perceives
struct Foe
{
    float yards = 0.0f;
    std::uint64_t id = 0;
    bool healer = false;  // ShownHealer
};

// Whether an enemy is a healer, by what a player sees of it. In doubt it is none: a damage dealer taken for a healer
// would not be hidden from, a healer taken for a damage dealer costs a longer walk at most
inline bool ShownHealer(bool canHeal, bool damageForm, bool healForm, bool healSeen)
{
#ifndef FIGHT_COVER_RIGHT
    healSeen = healSeen || Wrong(Mutant::GuessesHealer);
#endif
    return canHeal && !damageForm && (healForm || healSeen);
}

// Whom a place is to be hidden from: the nearest first, as many as `ids` holds, the healers only if wanted
inline std::size_t HidesFrom(std::span<Foe> foes, bool healers, std::span<std::uint64_t> ids)
{
    std::sort(foes.begin(), foes.end(),
              [](Foe const& a, Foe const& b) { return a.yards != b.yards ? a.yards < b.yards : a.id < b.id; });
#ifndef FIGHT_COVER_RIGHT
    healers = healers || Wrong(Mutant::AsksHealers);
#endif
    std::size_t count = 0;
    for (Foe const& foe : foes)
        if (count < ids.size() && (healers || !foe.healer))
            ids[count++] = foe.id;
    return count;
}

enum class Held : std::uint8_t
{
    Holds,
    Shut,       // in shut ground now
    Suspected,  // a hidden enemy may be near it
    Seen        // one of the enemies sees it
};

// Whether a place the bot has still serves; hidden(i): a ray, enemy i does not see it. No search, at most a ray an
// enemy
template <class Hidden>
Held Holds(Point at, std::span<Circle const> shut, bool suspected, std::size_t enemies, Hidden const& hidden)
{
    bool closed = Shut(at, shut);
#ifndef FIGHT_COVER_RIGHT
    closed = closed && !Wrong(Mutant::HoldsInShut);
    if (Wrong(Mutant::HoldsHalfSeen))
        enemies = std::min<std::size_t>(enemies, 1);
#endif
    if (closed)
        return Held::Shut;
    if (suspected)
        return Held::Suspected;
    for (std::size_t i = 0; i < enemies; ++i)
        if (!hidden(i))
            return Held::Seen;
    return Held::Holds;
}

// Whether the look at the main enemy stays while that enemy casts at the bot: it stands, so only the way to the exit
// changes as the bot walks. Until a new sweep is halved the bot would have an exit drawn from where it was
inline bool KeptInCast(Sweep const& sweep, std::uint64_t caster, Point at)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::SweepsInCast))
        return false;
#endif
    return caster && sweep.enemy == caster && sweep.halved && Apart(sweep.at, at) < SWEEP_MOVED_YARDS;
}

// ---- The way ----

// Whether the lattice's own steps lead straight from a to b: no question, so it may miss a straight way by a wall
inline bool LatticeStraight(Floor const& floor, std::uint16_t a, std::uint16_t b)
{
    int const fromX = Index(floor.cells[a].x);
    int const fromY = Index(floor.cells[a].y);
    int const dx = Index(floor.cells[b].x) - fromX;
    int const dy = Index(floor.cells[b].y) - fromY;
    int const steps = std::max(std::abs(dx), std::abs(dy));
    int x = 0;
    int y = 0;
    for (int i = 1; i <= steps; ++i)
    {
        int const toX = static_cast<int>(std::lround(static_cast<float>(dx * i) / static_cast<float>(steps)));
        int const toY = static_cast<int>(std::lround(static_cast<float>(dy * i) / static_cast<float>(steps)));
        std::size_t k = 0;
        while (k < STEPS.size() && STEPS[k] != std::pair<int, int>{toX - x, toY - y})
            ++k;
        a = k < STEPS.size() ? floor.joins[a][k] : NO_CELL;
        if (a == NO_CELL)
            return false;
        x = toX;
        y = toY;
    }
    return a == b;
}

enum class Drawn : std::uint8_t
{
    Yes,
    No,     // too many corners or questions
    Closed  // a join was closed or a first cell barred: the walks changed
};

// The way to `cell` drawn tight into place.corners. `ground` counts the questions, GROUND_MAX in all
template <class Asks>
Drawn Draw(Floor& floor, Walks const& walks, std::uint16_t cell, std::span<Circle const> shut, Asks const& asks,
           std::size_t& ground, Place& place)
{
    std::vector<std::uint16_t> way;
    for (std::uint16_t c = cell; c != NO_CELL; c = walks.from[c])
        way.push_back(c);
    std::reverse(way.begin(), way.end());

    place = Place{};
    place.from = Flat(walks.bot);
    Cell at = walks.bot;
    std::size_t next = 0;  // the first cell of the way ahead of `at`
    while (next < way.size())
    {
        if (place.cornerCount == WAY_CORNERS)
            return Drawn::No;
        // The last cell up to `most` the lattice and the shut ground leave straight ahead; the next one always is
        auto const ahead = [&](std::size_t most)
        {
            while (most > next && (!LatticeStraight(floor, way[next ? next - 1 : 0], way[most]) ||
                                   !PieceFree(Flat(at), Flat(floor.cells[way[most]]), shut)))
                --most;
            return most;
        };
        std::size_t to = ahead(way.size() - 1);
        while (true)
        {
            if (ground == GROUND_MAX)
                return Drawn::No;
            ++ground;
            if (asks.Straight(at, floor.cells[way[to]]))
                break;
            if (to == next)
            {
#ifndef FIGHT_COVER_RIGHT
                if (!next && Wrong(Mutant::GivesUpAtFirst))
                    return Drawn::No;
#endif
                if (next)
                    Close(floor, way[next - 1], way[next]);
                else
                    Bar(floor, Flat(walks.bot), way[0]);
                return Drawn::Closed;
            }
            to = ahead(next + (to - next) / 2);
        }
        Cell const& end = floor.cells[way[to]];
        place.heights[place.cornerCount] = end.z;
        place.corners[place.cornerCount++] = Flat(end);
        place.walk += Apart(at, end);
        at = end;
        next = to + 1;
    }
    place.found = true;
    place.at = Flat(at);
    place.z = at.z;
    return Drawn::Yes;
}

// Ends a way on `end` itself instead of the cell nearest to it, where the ground leaves that: half a yard beside a
// place at the edge of a sight is out of it
template <class Asks>
void EndAt(Place& place, Cell end, std::span<Circle const> shut, Asks const& asks)
{
    if (!place.found || !place.cornerCount || Apart(place.at, Flat(end)) <= 0.0f)
        return;
    std::size_t const last = place.cornerCount - 1u;
    Point const from = last ? place.corners[last - 1] : place.from;
    // The way's first point has no height of its own; the last corner's is within the floor's band of it
    Cell const before{from.x, from.y, place.heights[last ? last - 1 : 0]};
    if (!PieceFree(from, Flat(end), shut) || !asks.Straight(before, end))
        return;
    place.walk += Apart(from, Flat(end)) - Apart(from, place.at);
    place.corners[last] = place.at = Flat(end);
    place.heights[last] = place.z = end.z;
}

// Where along a drawn way the enemies' sight of it ends for good
inline float EdgeOf(Floor const& floor, Place const& place, float z, std::span<Sweep* const> sweeps)
{
    float edge = 0.0f;
    float walked = 0.0f;
    Point at = place.from;
    float const flat = [&place]
    {
        float sum = 0.0f;
        Point last = place.from;
        for (std::size_t i = 0; i < place.cornerCount; ++i)
        {
            sum += Apart(last, place.corners[i]);
            last = place.corners[i];
        }
        return std::max(sum, 0.01f);
    }();
    for (std::size_t i = 0; i < place.cornerCount; ++i)
    {
        Point const to = SteeringRules::Sub(place.corners[i], at);
        float const length = SteeringRules::Length(to);
        for (float s = 0.0f; s < length; s += SAMPLE_YARDS)
        {
            Point const sample = SteeringRules::Add(at, SteeringRules::Scale(to, s / length));
            std::uint16_t const cell = CellNear(floor, {sample.x, sample.y, z});
            if (cell == NO_CELL)
                continue;
            z = floor.cells[cell].z;
            if (std::any_of(sweeps.begin(), sweeps.end(),
                            [cell](Sweep const* sweep) { return sweep->sight[cell] == Sight::Seen; }))
                edge = walked + s + SAMPLE_YARDS;
        }
        walked += length;
        at = place.corners[i];
    }
    return std::min(edge * place.walk / flat, place.walk);
}

// ---- The nearest point that reaches and sees an enemy (section 1.20) ----

struct Toward
{
    Point target;
    float most = 0.0f;  // within this of the target
    float walk = 0.0f;  // by this walk at most, and not farther than it from `from`
    Point from;
    bool hasMate = false;  // whom the bot serves: it stays in reach, and in sight where such a point is found too
    Point mate;
    float mateMost = 0.0f;
};

constexpr float REFUSED_YARDS = 3.0f;  // one refused point speaks for those within this
constexpr std::size_t REFUSED_MAX = 64;

// The points refused so far, kept over the looks until the target or the bot has moved
struct Refused
{
    Point target;
    Point bot;
    std::array<Point, REFUSED_MAX> at{};
    std::size_t count = 0;
};

// The nearest such cell by the walk; NO_CELL: none yet. `asks`, a ray each, `rays` at most:
//   bool SeesTarget(std::uint16_t cell), bool SeesMate(std::uint16_t cell)
template <class Asks>
std::uint16_t Nearest(Floor const& floor, Walks const& walks, Toward const& wish, Refused& refused, std::size_t rays,
                      Asks const& asks)
{
    bool forgets = Apart(refused.target, wish.target) >= SWEEP_MOVED_YARDS ||
                   Apart(refused.bot, Flat(walks.bot)) >= SWEEP_MOVED_YARDS;
    bool anyWalk = false;
    bool leavesMate = !wish.hasMate;
    bool blind = false;
#ifndef FIGHT_COVER_RIGHT
    forgets = forgets || Wrong(Mutant::TowardForgets);
    anyWalk = Wrong(Mutant::TowardFar);
    leavesMate = leavesMate || Wrong(Mutant::TowardLeavesMate);
    blind = Wrong(Mutant::TowardBlind);
#endif
    if (forgets)
        refused = Refused{wish.target, Flat(walks.bot), {}, 0};

    std::vector<std::uint16_t> cells;
    for (std::size_t c = 0; c < floor.cells.size(); ++c)
    {
        Point const at = Flat(floor.cells[c]);
        if (walks.yards[c] < NO_WAY && Apart(at, wish.target) <= wish.most &&
            (anyWalk || (walks.yards[c] <= wish.walk && Apart(at, wish.from) <= wish.walk)) &&
            (leavesMate || Apart(at, wish.mate) <= wish.mateMost))
            cells.push_back(static_cast<std::uint16_t>(c));
    }
    std::sort(cells.begin(), cells.end(), [&walks](std::uint16_t a, std::uint16_t b)
              { return walks.yards[a] != walks.yards[b] ? walks.yards[a] < walks.yards[b] : a < b; });

    std::uint16_t unseenByMate = NO_CELL;
    for (std::uint16_t const cell : cells)
    {
        Point const at = Flat(floor.cells[cell]);
        if (rays < 2 || refused.count == REFUSED_MAX)
            break;
        if (std::any_of(refused.at.begin(), refused.at.begin() + refused.count,
                        [at](Point other) { return Apart(at, other) < REFUSED_YARDS; }))
            continue;
        --rays;
        if (blind || asks.SeesTarget(cell))
        {
            if (!wish.hasMate)
                return cell;
            --rays;
            if (asks.SeesMate(cell))
                return cell;
            if (unseenByMate == NO_CELL)
                unseenByMate = cell;
        }
        refused.at[refused.count++] = at;
    }
    return unseenByMate;
}

// ---- The answers ----

// The nearest place out of the sight of every sweep's enemy. Every sweep is halved at least, and of this floor. `asks`:
//   bool Hidden(std::uint16_t cell, std::size_t sweep)  a ray: that sweep's enemy does not see the cell
//   bool Straight(Cell from, Cell to)                   a ground question: a straight walk leads there
// At most `triesMax` rays a sweep and GROUND_MAX ground questions
template <class Asks>
Place Exit(Floor& floor, Walks const& walks, std::span<Sweep* const> sweeps, std::span<Circle const> shut,
           Asks const& asks, std::size_t triesMax = TRIES_MAX)
{
    std::size_t const n = floor.cells.size();
    Walks redrawn;
    Walks const* from = &walks;
    std::vector<std::uint8_t> out(n, 0);
    std::vector<float> depth(n);
    std::vector<std::uint16_t> chain(n);
    std::uint16_t asked = NO_CELL;  // the last cell that passed its rays
    std::size_t ground = 0;
    for (std::size_t tries = 0; tries < triesMax;)
    {
        for (std::size_t c = 0; c < n; ++c)
            depth[c] = std::any_of(sweeps.begin(), sweeps.end(),
                                   [c](Sweep const* sweep) { return sweep->sight[c] == Sight::Seen; })
                           ? 0.0f
                           : NO_WAY;
        Spread(floor, depth, chain, DEPTH_YARDS, [](std::uint16_t, std::uint16_t) { return true; });

        std::uint16_t best = NO_CELL;
        float least = NO_WAY;
        for (std::size_t c = 0; c < n; ++c)
        {
            float const cost = from->yards[c] + DEPTH_WEIGHT * std::max(0.0f, DEPTH_YARDS - depth[c]);
            std::uint16_t const cell = static_cast<std::uint16_t>(c);
            if (cost >= least || out[c] || Shut(Flat(floor.cells[c]), shut) ||
                !std::all_of(sweeps.begin(), sweeps.end(),
                             [&floor, cell](Sweep const* sweep) { return Covered(floor, *sweep, cell); }))
                continue;
            best = cell;
            least = cost;
        }
        if (best == NO_CELL)
            return {};

        if (best != asked)
        {
            ++tries;
            bool hidden = true;
            for (std::size_t i = 0; i < sweeps.size() && hidden; ++i)
            {
#ifndef FIGHT_COVER_RIGHT
                if (Wrong(Mutant::TrustsSweep))
                    break;
#endif
                hidden = asks.Hidden(best, i);
                sweeps[i]->asked[best] = 1;
                if (!hidden)
                    sweeps[i]->sight[best] = Sight::Seen;
            }
            if (!hidden)
                continue;
            asked = best;
        }
        Place place;
        switch (Draw(floor, *from, best, shut, asks, ground, place))
        {
            case Drawn::Yes:
                place.edge = EdgeOf(floor, place, walks.bot.z, sweeps);
                return place;
            case Drawn::Closed:
                WalkFrom(floor, walks.bot, shut, redrawn, walks.most);
                from = &redrawn;
                break;
            case Drawn::No:
                if (ground >= GROUND_MAX)
                    return {};
                for (std::size_t c = 0; c < n; ++c)
                    if (Apart(floor.cells[c], floor.cells[best]) < LEFT_YARDS)
                        out[c] = 1;
                break;
        }
    }
    return {};
}

// Where a stand's anchor may be next: the directions to both sides of it across the line from the stand. The caller
// asks as far as the ground goes there, at most SIDE_YARDS, so a place inside a wall is never one of them
inline std::array<Point, SIDES> SidesOf(Point stand, Point anchor)
{
    Point const line = SteeringRules::Sub(anchor, stand);
    float const yards = SteeringRules::Length(line);
    Point const across = yards > 0.0f ? Point{-line.y / yards, line.x / yards} : Point{1.0f, 0.0f};
    return {across, SteeringRules::Scale(across, -1.0f)};
}

inline float Cost(float walk, float exitYards, bool healerSees, Wish const& wish, std::size_t unseen = 0)
{
#ifndef FIGHT_COVER_RIGHT
    healerSees = healerSees || Wrong(Mutant::ForgetsHealer);
    if (Wrong(Mutant::ForgetsSides))
        unseen = 0;
#endif
    return WALK_WEIGHT * walk + EXIT_WEIGHT * std::max(0.0f, std::min(exitYards, EXIT_FAR_YARDS) - wish.budget) +
           (healerSees ? 0.0f : wish.healerCost) + wish.sideCost * static_cast<float>(unseen);
}

// What the enemies near `at` make it cost more: distances only
inline float KeepOffCost(Point at, std::span<Threat const> threats)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::ForgetsThreats))
        return 0.0f;
#endif
    float cost = 0.0f;
    for (Threat const& threat : threats)
    {
        float const yards = Apart(at, threat.at);
        bool melee = threat.melee;
#ifndef FIGHT_COVER_RIGHT
        melee = melee && !Wrong(Mutant::FearsMelee);
#endif
        if (melee)
            cost += KEEP_OFF_MELEE_WEIGHT * std::max(0.0f, KEEP_OFF_MELEE_YARDS - yards);
        else if (yards < KEEP_OFF_YARDS)
            cost += KEEP_OFF_WEIGHT * std::max(0.0f, KEEP_OFF_YARDS - std::max(yards, KEEP_OFF_NEAR_YARDS)) +
                    (yards < KEEP_OFF_NEAR_YARDS ? KEEP_OFF_NEAR_COST : 0.0f);
    }
    return cost;
}

// The same for each cell within `walk`; empty without a threat
inline std::vector<float> KeepOffCosts(Floor const& floor, Walks const& walks, float walk,
                                       std::span<Threat const> threats)
{
    std::vector<float> costs;
    if (threats.empty())
        return costs;
    costs.assign(floor.cells.size(), 0.0f);
    for (std::size_t c = 0; c < costs.size(); ++c)
        if (walks.yards[c] <= walk)
            costs[c] = KeepOffCost(Flat(floor.cells[c]), threats);
    return costs;
}

// The enemies have moved since a stand was judged: its cost by where they are now
inline void KeepOffAnew(Stand& stand, std::span<Threat const> threats)
{
    float const off = KeepOffCost(stand.place.at, threats);
    stand.cost += off - stand.off;
    stand.off = off;
}

inline bool InReach(Point at, Wish const& wish)
{
    float const yards = Apart(at, wish.anchor);
    return yards <= wish.most && yards > wish.least;
}

inline bool HealerReaches(Point at, Wish const& wish)
{
    return !wish.hasHealer || wish.healerCost <= 0.0f || Apart(at, wish.healer) <= wish.healerMost;
}

// What the place `at` is worth when the bot stands there: no walk, no question. `sweep` nullptr: no main enemy, or the
// place does not serve (its anchor out of sight), so it costs as much as one without cover. `unseen`: of the places
// beside the anchor. Not found: no floor there
inline Stand Judge(Floor const& floor, Sweep const* sweep, Cell at, bool healerSees, Wish const& wish,
                   std::span<Circle const> shut = {}, std::size_t unseen = 0)
{
    if (!AsksCover(wish))
        sweep = nullptr;
    Stand stand;
    stand.place.found = CellNear(floor, at) != NO_CELL;
    stand.place.at = stand.place.from = Flat(at);
    stand.place.z = at.z;
    stand.healerSees = healerSees && HealerReaches(Flat(at), wish);
    if (sweep && sweep->halved && InReach(Flat(at), wish) && !Shut(Flat(at), shut))
    {
        Walks around;
        WalkFrom(floor, at, shut, around);
        for (std::size_t c = 0; c < floor.cells.size(); ++c)
            if (around.yards[c] < stand.exitYards && Covered(floor, *sweep, static_cast<std::uint16_t>(c)) &&
                !Shut(Flat(floor.cells[c]), shut))
            {
                stand.exitYards = around.yards[c];
                stand.exitKnown = true;
                stand.exit = floor.cells[c];
            }
    }
    stand.unseen = unseen;
    stand.off = KeepOffCost(Flat(at), wish.threats);
    stand.cost = Cost(0.0f, stand.exitYards, stand.healerSees, wish, unseen) + stand.off;
    return stand;
}

// Whether the anchor is in sight all along a drawn way: a ray at each corner and every WAY_SIGHT_YARDS between, the end
// left out, for it was asked. A narrower shadow slips through; the stance's own bound on turns holds then (VP13).
// `rays` counts to RAYS_STEP; with none left the answer is no
template <class Asks>
bool SeesOnWay(Floor const& floor, Place const& place, float z, Asks const& asks, std::size_t& rays)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::WayUnseen))
        return true;
#endif
    Point from = place.from;
    for (std::size_t i = 0; i < place.cornerCount; ++i)
    {
        Point const leg = SteeringRules::Sub(place.corners[i], from);
        int const parts = std::max(1, static_cast<int>(std::ceil(SteeringRules::Length(leg) / WAY_SIGHT_YARDS)));
        for (int k = 1; k <= parts; ++k)
        {
            if (k == parts && i + 1 == place.cornerCount)
                return true;
            Point const at =
                SteeringRules::Add(from, SteeringRules::Scale(leg, static_cast<float>(k) / static_cast<float>(parts)));
            std::uint16_t const cell = CellNear(floor, {at.x, at.y, k == parts ? place.heights[i] : z});
            if (cell == NO_CELL)
                continue;
            if (rays == RAYS_STEP)
                return false;
            ++rays;
            if (!asks.SeesAnchor(cell))
                return false;
            z = floor.cells[cell].z;
        }
        from = place.corners[i];
    }
    return true;
}

// Whether a drawn way stays within its anchor's reach: at its corners, for a straight piece between two such points
// does. Else the row that keeps the bot in reach pulls it back on a long way
inline bool WayInReach(Place const& place, Wish const& wish)
{
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::WayOutOfReach))
        return true;
#endif
    return std::all_of(place.corners.begin(), place.corners.begin() + place.cornerCount,
                       [&wish](Point corner) { return Apart(corner, wish.anchor) <= wish.most; });
}

// Stand::farther. `exits`: the walk from each cell to the nearest covered one
inline float FartherCost(Floor const& floor, Walks const& walks, std::span<float const> exits,
                         std::span<std::uint8_t const> closed, Wish const& wish)
{
    float least = NO_WAY;
    for (std::size_t c = 0; wish.longest > wish.walk && c < floor.cells.size(); ++c)
        if (walks.yards[c] > wish.walk && walks.yards[c] <= wish.longest && !closed[c] &&
            (exits[c] < EXIT_FAR_YARDS || !wish.threats.empty()) && InReach(Flat(floor.cells[c]), wish))
            least = std::min(
                least, Cost(walks.yards[c], exits[c], true, wish) + KeepOffCost(Flat(floor.cells[c]), wish.threats));
    return least;
}

// The cheapest place near the bot that serves the wish. `sweep`: the main enemy's, halved at least, or nullptr. `asks`
// as Exit's, and bool SeesAnchor(std::uint16_t cell), bool SeesHealer(std::uint16_t cell): a ray each. At most
// TRIES_MAX candidates, RAYS_STEP rays and GROUND_MAX ground questions
template <class Asks>
Stand Best(Floor& floor, Walks const& walks, Sweep* sweep, std::span<Circle const> shut, Wish const& wish,
           Asks const& asks)
{
    if (!AsksCover(wish))
        sweep = nullptr;
    std::size_t const n = floor.cells.size();
    Walks redrawn;
    Walks const* from = &walks;
    std::vector<std::uint8_t> out(n, 0);
    std::vector<float> exits(n, NO_WAY);
    std::vector<std::uint16_t> toward(n, NO_CELL);
    std::vector<std::uint8_t> closed(n, 0);
    for (std::size_t c = 0; c < n; ++c)
        closed[c] = Shut(Flat(floor.cells[c]), shut);
    std::vector<float> const offs = KeepOffCosts(floor, walks, wish.walk, wish.threats);
    auto const offOf = [&offs](std::size_t cell) { return offs.empty() ? 0.0f : offs[cell]; };

    // The walk from each cell to the nearest covered one: outward from all of them at once
    auto const flood = [&]
    {
        toward.assign(n, NO_CELL);
        for (std::size_t c = 0; c < n; ++c)
            exits[c] = sweep && !closed[c] && Covered(floor, *sweep, static_cast<std::uint16_t>(c)) ? 0.0f : NO_WAY;
        Spread(floor, exits, toward, EXIT_FAR_YARDS,
               [&closed](std::uint16_t, std::uint16_t next) { return !closed[next]; });
    };
    flood();

    Stand kept;
    kept.cost = NO_WAY;
    std::size_t ground = 0;
    std::size_t rays = 0;
    std::uint16_t asked = NO_CELL;  // the last cell that passed its rays
    bool healerSees = true;
    std::uint16_t cover = NO_CELL;  // the last covered cell a ray answered for
    // The cheapest candidate the healer does not see waits until no cheaper one is left, with the rays for its way; the
    // cells beside it count as in the same shadow, so that the tries go to other places
    std::uint16_t dim = NO_CELL;
    std::vector<std::uint8_t> dark(n, 0);
    for (std::size_t tries = 0;;)
    {
        std::uint16_t best = NO_CELL;
        float least = kept.cost;
        for (std::size_t c = 0; c < n; ++c)
        {
            if (from->yards[c] > wish.walk || out[c] || closed[c])
                continue;
            Point const at = Flat(floor.cells[c]);
            float const cost = Cost(from->yards[c], exits[c], HealerReaches(at, wish) && !dark[c], wish) + offOf(c);
            if (cost >= least || !InReach(at, wish) || (wish.hasLeft && Apart(at, wish.left) < LEFT_YARDS))
                continue;
            best = static_cast<std::uint16_t>(c);
            least = cost;
        }
        bool const waits = dim != NO_CELL && !kept.place.found;
        bool const room = tries < TRIES_MAX && rays + 3 + (waits ? WAY_RAYS : 0) <= RAYS_STEP;
        if (best != NO_CELL && best != asked && best != dim && !room)
            best = waits && from->yards[dim] <= wish.walk ? dim : NO_CELL;
        if (best == NO_CELL || (best != dim && tries == TRIES_MAX))
            break;

        auto const leave = [&](float yards)
        {
            for (std::size_t c = 0; c < n; ++c)
                if (c == best || (c != dim && Apart(floor.cells[c], floor.cells[best]) < yards))
                    out[c] = 1;
        };
        if (best != asked)
        {
            // A candidate takes up to three; the one that waited has its anchor's and its healer's answer
            bool const again = best == dim;
            if (again && rays == RAYS_STEP)
                break;
            tries += !again;
            rays += !again;
            bool sees = true;
#ifndef FIGHT_COVER_RIGHT
            if (!Wrong(Mutant::TrustsSweep))
#endif
                sees = again || asks.SeesAnchor(best);
            if (!sees)
            {
                leave(LEFT_YARDS);
                continue;
            }
            std::uint16_t exit = best;
            while (exits[best] < NO_WAY && toward[exit] != NO_CELL)
                exit = toward[exit];
            if (exits[best] < NO_WAY && exit != cover)
            {
                bool hidden = true;
#ifndef FIGHT_COVER_RIGHT
                if (!Wrong(Mutant::TrustsSweep))
#endif
                    hidden = asks.Hidden(exit, 0);
                ++rays;
                sweep->asked[exit] = 1;
                if (!hidden)
                {
                    sweep->sight[exit] = Sight::Seen;
                    flood();
                    continue;
                }
                cover = exit;
            }
            Point const at = Flat(floor.cells[best]);
            healerSees = !again && HealerReaches(at, wish);
            if (healerSees && wish.hasHealer && wish.healerCost > 0.0f)
            {
                ++rays;
                healerSees = asks.SeesHealer(best);
                bool shadow = !healerSees;
#ifndef FIGHT_COVER_RIGHT
                shadow = shadow && !Wrong(Mutant::AsksBeside);
#endif
                if (shadow)
                {
                    for (std::size_t c = 0; c < n; ++c)
                        dark[c] = dark[c] || Apart(floor.cells[c], floor.cells[best]) < LEFT_YARDS;
                    if (dim == NO_CELL)
                        dim = best;
                    else
                        leave(LEFT_YARDS);
                    continue;
                }
            }
            asked = best;
        }

        Stand stand;
        Drawn const drawn = Draw(floor, *from, best, shut, asks, ground, stand.place);
        if (best == dim && drawn != Drawn::Closed)
            dim = NO_CELL;
        if (drawn == Drawn::Closed)
        {
            WalkFrom(floor, walks.bot, shut, redrawn, walks.most);
            from = &redrawn;
            flood();
            continue;
        }
        if (drawn == Drawn::No)
        {
            if (ground >= GROUND_MAX)
                break;
            leave(LEFT_YARDS);
            continue;
        }
        if (Far(wish.walk) && !WayInReach(stand.place, wish))
        {
            leave(LEFT_YARDS);
            continue;
        }
        if (!SeesOnWay(floor, stand.place, walks.bot.z, asks, rays))
        {
            leave(0.0f);
            continue;
        }
        stand.exitYards = std::min(exits[best], EXIT_FAR_YARDS);
        stand.exitKnown = exits[best] < NO_WAY;
        std::uint16_t end = best;
        while (stand.exitKnown && toward[end] != NO_CELL)
            end = toward[end];
        stand.exit = floor.cells[end];
        stand.healerSees = healerSees;
        stand.off = offOf(best);
        stand.cost = Cost(stand.place.walk, stand.exitYards, healerSees, wish) + stand.off;
        if (sweep)
            stand.place.edge = EdgeOf(floor, stand.place, walks.bot.z, std::span<Sweep* const>(&sweep, 1));
        if (stand.cost < kept.cost)
            kept = stand;
        leave(0.0f);
    }
    if (!kept.place.found)
        kept.cost = Cost(0.0f, EXIT_FAR_YARDS, false, wish);
    kept.farther = FartherCost(floor, *from, exits, closed, wish);
    return kept;
}

// What a solve over several steps (BestOver) knows; good for one floor, sweep and anchor
struct Solve
{
    struct Tried  // a cell that was asked
    {
        std::uint16_t cell = NO_CELL;
        bool out = false;  // it does not serve, and what lies beside it is not asked either
        bool healerSees = true;
        std::uint8_t unseen = 0;
        std::uint16_t exit = NO_CELL;  // the covered cell a ray of this solve answered for
    };
    std::array<Tried, TRIES_MAX * SOLVE_STEPS> tried{};
    std::size_t count = 0;
    std::size_t steps = 0;
};

// Best for a wish with a sideCost, or with a second sight worth a longer search (a named place's approach, asked as its
// healer's): `asks` as its, and std::size_t Unseen(std::uint16_t cell), the places beside the
// anchor (SidesOf) not seen from there, SIDES rays. A cell's cost is whole only when it was asked; until then it has
// that of the nearest asked one within SIDE_YARDS, or none for what is not known. So the cheapest is asked, the order
// made anew, and the one that is still the cheapest gets its way drawn. At most RAYS_STEP rays and GROUND_MAX ground
// questions a call, and SOLVE_STEPS calls. False: call again in the next step. The exit is asked in the solve itself:
// the sweep waited for it, and its enemy may have moved
template <class Asks>
bool BestOver(Floor& floor, Walks const& walks, Sweep* sweep, std::span<Circle const> shut, Wish const& wish,
              Asks const& asks, Solve& solve, Stand& answer)
{
    if (!AsksCover(wish))
        sweep = nullptr;
    std::size_t const n = floor.cells.size();
    std::size_t most = RAYS_STEP;
#ifndef FIGHT_COVER_RIGHT
    if (Wrong(Mutant::SolvesAtOnce))
        most = 4 * RAYS_STEP;
    if (Wrong(Mutant::ForgetsAnswers))
        solve.count = 0;
#endif
    Walks redrawn;
    Walks const* from = &walks;
    std::vector<float> exits(n, NO_WAY);
    std::vector<std::uint16_t> toward(n, NO_CELL);
    std::vector<std::uint8_t> closed(n, 0);
    for (std::size_t c = 0; c < n; ++c)
        closed[c] = Shut(Flat(floor.cells[c]), shut);
    std::vector<float> const offs = KeepOffCosts(floor, walks, wish.walk, wish.threats);
    auto const offOf = [&offs](std::size_t cell) { return offs.empty() ? 0.0f : offs[cell]; };
    auto const flood = [&]
    {
        toward.assign(n, NO_CELL);
        for (std::size_t c = 0; c < n; ++c)
            exits[c] = sweep && !closed[c] && Covered(floor, *sweep, static_cast<std::uint16_t>(c)) ? 0.0f : NO_WAY;
        Spread(floor, exits, toward, EXIT_FAR_YARDS,
               [&closed](std::uint16_t, std::uint16_t next) { return !closed[next]; });
    };
    flood();

    constexpr std::uint8_t NONE = 0xFF;
    std::vector<std::uint8_t> out(n, 0);
    std::vector<std::uint8_t> as(n, NONE);  // the entry of `tried` a cell has its healer's and its sides' cost from
    auto const spread = [&](std::uint8_t entry)
    {
        Solve::Tried const& tried = solve.tried[entry];
        for (std::size_t c = 0; c < n; ++c)
        {
            float const yards = Apart(floor.cells[c], floor.cells[tried.cell]);
            if (tried.out && yards < LEFT_YARDS)
                out[c] = 1;
            else if (!tried.out && yards < SIDE_YARDS &&
                     (as[c] == NONE || yards < Apart(floor.cells[c], floor.cells[solve.tried[as[c]].cell])))
                as[c] = entry;
        }
    };
    for (std::size_t i = 0; i < solve.count; ++i)
        spread(static_cast<std::uint8_t>(i));

    bool const last = solve.steps + 1 >= SOLVE_STEPS;
    ++solve.steps;
    answer = {};
    std::size_t ground = 0;
    std::size_t rays = 0;
    bool whole = true;
    while (true)
    {
        std::uint16_t best = NO_CELL;
        bool known = false;
        float least = NO_WAY;
        for (std::size_t c = 0; c < n; ++c)
        {
            if (from->yards[c] > wish.walk || out[c] || closed[c])
                continue;
            Solve::Tried const* const tried = as[c] == NONE ? nullptr : &solve.tried[as[c]];
            bool const asked = tried && tried->cell == c;
            Point const at = Flat(floor.cells[c]);
            float const cost = Cost(from->yards[c], exits[c], HealerReaches(at, wish) && (!tried || tried->healerSees),
                                    wish, tried ? tried->unseen : 0) +
                               offOf(c);
            if (cost >= least || (last && !asked) || !InReach(at, wish) ||
                (wish.hasLeft && Apart(at, wish.left) < LEFT_YARDS))
                continue;
            best = static_cast<std::uint16_t>(c);
            known = asked;
            least = cost;
        }
        if (best == NO_CELL)
            break;

        std::uint16_t exit = exits[best] < NO_WAY ? best : NO_CELL;
        while (exit != NO_CELL && toward[exit] != NO_CELL)
            exit = toward[exit];
        bool hidden = exit == NO_CELL;
        for (std::size_t i = 0; i < solve.count; ++i)
            hidden = hidden || solve.tried[i].exit == exit;
#ifndef FIGHT_COVER_RIGHT
        if (Wrong(Mutant::TrustsOldRays))
            hidden = hidden || sweep->asked[exit];
#endif
        auto const hides = [&]
        {
            ++rays;
            sweep->asked[exit] = 1;
            if (asks.Hidden(exit, 0))
                return true;
            sweep->sight[exit] = Sight::Seen;
            flood();
            return false;
        };
        if (!known)
        {
            if (rays + 3 + SIDES > most || solve.count == solve.tried.size())
            {
                whole = false;
                break;
            }
            Solve::Tried tried;
            tried.cell = best;
            ++rays;
            tried.out = !asks.SeesAnchor(best);
            if (!tried.out && !hidden && !hides())
                continue;
            if (!tried.out)
                tried.exit = exit;
            if (!tried.out && wish.hasHealer && wish.healerCost > 0.0f && HealerReaches(Flat(floor.cells[best]), wish))
            {
                ++rays;
                tried.healerSees = asks.SeesHealer(best);
            }
            if (!tried.out)
            {
                rays += SIDES;
                tried.unseen = static_cast<std::uint8_t>(asks.Unseen(best));
            }
            solve.tried[solve.count] = tried;
            spread(static_cast<std::uint8_t>(solve.count++));
            continue;
        }

        std::uint8_t const entry = as[best];
        Solve::Tried& tried = solve.tried[entry];
        if (!hidden)
        {
            // Another covered place than the one it was asked with: that one is seen, or the way to it closed
            if (rays >= most)
            {
                whole = false;
                break;
            }
            if (!hides())
                continue;
            tried.exit = exit;
        }
        Stand stand;
        Drawn const drawn = Draw(floor, *from, best, shut, asks, ground, stand.place);
        if (drawn == Drawn::Closed)
        {
            WalkFrom(floor, walks.bot, shut, redrawn, walks.most);
            from = &redrawn;
            flood();
            continue;
        }
        if (drawn == Drawn::No && ground >= GROUND_MAX)
        {
            whole = false;
            break;
        }
        bool serves = drawn == Drawn::Yes && (!Far(wish.walk) || WayInReach(stand.place, wish));
        if (serves)
        {
            std::size_t const before = rays;
            serves = SeesOnWay(floor, stand.place, walks.bot.z, asks, rays);
            if (!serves && before && rays >= RAYS_STEP)
            {
                // The rays ran out, not the sight: the next step asks the whole way
                whole = false;
                break;
            }
        }
        if (!serves)
        {
            tried.out = true;
            spread(entry);
            continue;
        }
        stand.exitYards = std::min(exits[best], EXIT_FAR_YARDS);
        stand.exitKnown = exits[best] < NO_WAY;
        std::uint16_t end = best;
        while (stand.exitKnown && toward[end] != NO_CELL)
            end = toward[end];
        stand.exit = floor.cells[end];
        stand.healerSees = tried.healerSees && HealerReaches(Flat(floor.cells[best]), wish);
        stand.unseen = tried.unseen;
        stand.off = offOf(best);
        stand.cost = Cost(stand.place.walk, stand.exitYards, stand.healerSees, wish, stand.unseen) + stand.off;
        if (sweep)
            stand.place.edge = EdgeOf(floor, stand.place, walks.bot.z, std::span<Sweep* const>(&sweep, 1));
        answer = stand;
        break;
    }
    if (!whole && !last)
        return false;
    if (!answer.place.found)
        answer.cost = Cost(0.0f, EXIT_FAR_YARDS, false, wish);
    answer.farther = FartherCost(floor, *from, exits, closed, wish);
    solve = {};
    return true;
}

// Where the layer is sent on a way: to the farthest of its points that is straight from where the bot stands now, and
// at a corner as far past it as the ground allows, so that the bot runs through and sees the next point. `radius`: the
// row's, for the last point; `range` is the entry's. `asks.Straight` as Exit's; at most WAY_CORNERS questions and those
// of AIM_PAST. `straight` false: none of them is, and the caller draws the way anew
struct Aimed
{
    Point at;
    float range = 0.0f;
    bool straight = false;
    bool last = false;  // the place itself
};

template <class Asks>
Aimed Aim(Place const& place, Cell bot, float radius, Asks const& asks)
{
    // Judge's place has no way: the bot stood on it
    if (!place.cornerCount)
        return {place.at, radius, asks.Straight(bot, {place.at.x, place.at.y, place.z}), true};
    for (std::size_t to = place.cornerCount; to-- > 0;)
    {
        Point const corner = place.corners[to];
        float const z = place.heights[to];
        if (!asks.Straight(bot, {corner.x, corner.y, z}))
            continue;
        bool const last = to + 1 == place.cornerCount;
        Aimed aimed{corner, last ? radius : CORNER_RADIUS, true, last};
#ifndef FIGHT_COVER_RIGHT
        if (Wrong(Mutant::CornerRadiusWide))
        {
            aimed.range = radius;
            return aimed;
        }
#endif
        Point const leg = SteeringRules::Sub(corner, Flat(bot));
        float const length = SteeringRules::Length(leg);
        for (std::size_t i = 0; !last && length > 0.0f && i < AIM_PAST.size(); ++i)
        {
            Point const beyond = SteeringRules::Add(corner, SteeringRules::Scale(leg, AIM_PAST[i] / length));
            if (!asks.Straight(bot, {beyond.x, beyond.y, z}))
                continue;
            aimed.at = beyond;
            break;
        }
        return aimed;
    }
    return {place.corners[0], CORNER_RADIUS, false, false};
}
}  // namespace FightCoverRules

#endif
