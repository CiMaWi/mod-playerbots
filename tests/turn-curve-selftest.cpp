/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// A running bot's turn into an order (awareness INTERFACE.md §7, AV9b): PlanTurn (src/Bot/Tactics/NaturalPath.h) and
// the keep-outs of the curve, CurveKeeps (src/Ai/Steering/SteeringRules.h), over drawn orders and pictures; each wrong
// rule must be caught by its invariant:
//  C1 the curve starts at the bot and ends at the order's end, and never bends by more than half of the turn at once
//  C2 a piece whose check fails, the last one included, gives the straight order, and so does another floor at the end
//  C3 a turn below 20 degrees and an order too short for the pieces stay straight; every other turn is a curve
//  C4 a curve passes exactly when it goes into no keep-out deeper than the straight order does, by a walk in small
//  steps
//  C5 the corners of a walked way are rounded, within the corner's yards; a straight, short or refused one is not
//  C6 no corner that a stretch of the way touches is rounded (jump-movement JM8c): on random ways with 0 to 3 stretches
//  each still names the same two places with the same points between them, every point of the way is left, and a way
//  without a stretch is rounded point for point by the rule without them

#define NATURAL_PATH_MUTANTS
#define STEERING_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <vector>

#include "NaturalPath.h"
#include "PathStretches.h"
#include "SteeringRules.h"

namespace
{
constexpr std::uint32_t SEED = 20261225;
constexpr int ORDERS = 20000;
constexpr int PICTURES = 6000;
constexpr int WALKS = 20000;
constexpr int INVARIANTS_OF_CURVES = 6;
constexpr float DEGREE = PATH_PI / 180.0f;

std::array<long, INVARIANTS_OF_CURVES + 1> passed{};
std::array<long, INVARIANTS_OF_CURVES + 1> failed{};
bool quiet = false;

void Check(int invariant, bool good, char const* what)
{
    ++(good ? passed : failed)[invariant];
    if (!good && !quiet && failed[invariant] <= 5)
        std::printf("FAILED C%d: %s\n", invariant, what);
}

float Draw(std::mt19937& random, float from, float to)
{
    return std::uniform_real_distribution<float>(from, to)(random);
}

float Wrapped(float angle) { return std::remainder(angle, 2.0f * PATH_PI); }

float Heading(PathVec const& a, PathVec const& b) { return std::atan2(b.Y - a.Y, b.X - a.X); }

void Orders(int count)
{
    std::mt19937 random(SEED);
    for (int i = 0; i < count; ++i)
    {
        PathVec const from{Draw(random, -9000.0f, 9000.0f), Draw(random, -9000.0f, 9000.0f), Draw(random, 0.0f, 90.0f)};
        float const heading = Draw(random, -PATH_PI, PATH_PI);
        float const turn = Draw(random, -PATH_PI, PATH_PI);
        float const yards = Draw(random, 1.0f, 8.0f);
        PathVec const end{from.X + yards * std::cos(heading + turn), from.Y + yards * std::sin(heading + turn),
                          from.Z + Draw(random, -1.0f, 1.0f)};
        int asked = 0;
        float const grade = (end.Z - from.Z) / 3.0f;
        auto const open = [&](PathVec const& a, PathVec& b)
        {
            ++asked;
            b.Z = a.Z + grade;
            return true;
        };
        TurnPath const path = PlanTurn(from, heading, end, open);

        // the places are far from the origin, where a float holds a millimetre: no draw so near a limit is judged
        bool const atLimit = std::fabs(yards * TURN_PIECE_SHARE - TURN_PIECE_MIN_YARDS) < 0.002f ||
                             std::fabs(std::fabs(turn) - TURN_MIN) < 0.005f;
        bool const curves = yards * TURN_PIECE_SHARE >= TURN_PIECE_MIN_YARDS && std::fabs(turn) >= TURN_MIN;
        if (!atLimit)
            Check(3, path.Curved() == curves && (curves || asked == 0), "curved or straight against the limits");

        PathVec const& last = path.Points[path.Count - 1];
        bool ends = path.Count >= 2 && path.Count <= TURN_POINTS && path.Points[0].X == from.X &&
                    path.Points[0].Y == from.Y && last.X == end.X && last.Y == end.Y && last.Z == end.Z;
        if (path.Curved())
        {
            float before = heading;
            float bent = 0.0f;
            float walk = 0.0f;
            for (std::size_t p = 1; p < path.Count; ++p)
            {
                float const next = Heading(path.Points[p - 1], path.Points[p]);
                bent = std::max(bent, std::fabs(Wrapped(next - before)));
                before = next;
                walk += PathDistance2d(path.Points[p - 1], path.Points[p]);
            }
            ends = ends && bent <= std::fabs(turn) * 0.52f + 1.0f * DEGREE && walk < yards * 1.5f;
        }
        Check(1, ends, "the curve's ends, its largest bend and its length");
        if (!path.Curved())
            continue;

        for (int refused = 1; refused <= 3; ++refused)
        {
            int piece = 0;
            TurnPath const without = PlanTurn(from, heading, end,
                                              [&](PathVec const& a, PathVec& b)
                                              {
                                                  b.Z = a.Z + grade;
                                                  return ++piece != refused;
                                              });
            Check(2, !without.Curved() && without.Points[1].X == end.X, "a refused piece leaves the straight order");
        }
        TurnPath const below = PlanTurn(from, heading, end,
                                        [&](PathVec const& a, PathVec& b)
                                        {
                                            b.Z = a.Z - 2.0f;
                                            return true;
                                        });
        Check(2, !below.Curved(), "a curve that ends on another floor leaves the straight order");
    }
}

// Where the walk along the points is after `seconds`
SteeringRules::Point After(SteeringRules::Point const* points, std::size_t count, float speed, float seconds)
{
    float yards = speed * seconds;
    for (std::size_t i = 1; i < count; ++i)
    {
        SteeringRules::Point const leg = SteeringRules::Sub(points[i], points[i - 1]);
        float const length = SteeringRules::Length(leg);
        if (yards <= length)
            return SteeringRules::Add(points[i - 1], SteeringRules::Scale(leg, yards / length));
        yards -= length;
    }
    return points[count - 1];
}

float NearestInSteps(SteeringRules::Point const* points, std::size_t count, float speed, float seconds,
                     SteeringRules::Unit const& unit)
{
    constexpr int STEPS = 400;
    float nearest = 1.0e9f;
    for (int step = 0; step <= STEPS; ++step)
    {
        float const time = seconds * static_cast<float>(step) / STEPS;
        SteeringRules::Point const at = SteeringRules::Add(SteeringRules::Point{unit.x, unit.y},
                                                           SteeringRules::Scale(SteeringRules::Velocity(unit), time));
        nearest = std::min(nearest, SteeringRules::Length(SteeringRules::Sub(at, After(points, count, speed, time))));
    }
    return nearest;
}

void Pictures(int count)
{
    using namespace SteeringRules;
    std::mt19937 random(SEED + 1);
    long refusals = 0;
    long deepPasses = 0;
    auto const prepared = std::make_unique<Prepared>();
    for (int i = 0; i < count; ++i)
    {
        Input in;
        in.bot.speed = i % 3 ? 7.0f : 14.0f;
        in.bot.facing = Draw(random, -PATH_PI, PATH_PI);
        std::array<Unit, 1> units{};
        Unit& unit = units[0];
        unit.id = 7;
        unit.x = Draw(random, -9.0f, 9.0f);
        unit.y = Draw(random, -9.0f, 9.0f);
        unit.moving = i % 2 == 0;
        unit.moveAngle = Draw(random, -PATH_PI, PATH_PI);
        unit.allowedSpeed = 7.0f;
        in.units = units.data();
        in.unitCount = units.size();
        Entry entry;
        entry.anchor = Anchor::Unit;
        entry.unitId = unit.id;
        entry.kind = Kind::FartherThan;
        entry.range = Draw(random, 2.0f, 8.0f);
        entry.whole = i % 5 == 0;
        in.entries = &entry;
        in.entryCount = 1;
        *prepared = Prepared{};
        Prepare(in, *prepared);

        float const turn = Draw(random, -PATH_PI, PATH_PI);
        float const yards = in.bot.speed * ORDER_SECONDS;
        PathVec const end{yards * std::cos(in.bot.facing + turn), yards * std::sin(in.bot.facing + turn), 0.0f};
        TurnPath const path = PlanTurn(PathVec{}, in.bot.facing, end, [](PathVec const&, PathVec&) { return true; });
        if (!path.Curved())
            continue;
        std::array<Point, TURN_POINTS> points{};
        float walk = 0.0f;
        for (std::size_t p = 0; p < path.Count; ++p)
        {
            points[p] = {path.Points[p].X, path.Points[p].Y};
            walk += p ? Length(Sub(points[p], points[p - 1])) : 0.0f;
        }
        std::array<Point, 2> const straight{points[0], points[path.Count - 1]};
        float const seconds = walk / in.bot.speed;
        float const curved = NearestInSteps(points.data(), path.Count, in.bot.speed, seconds, unit);
        float const direct = NearestInSteps(straight.data(), 2, in.bot.speed, seconds, unit);
        // what the steps cannot tell apart is not judged
        if (std::fabs(curved - entry.range) < 0.05f || std::fabs(direct - entry.range) < 0.05f ||
            (std::fabs(direct - curved) < 0.05f && direct != curved))
            continue;
        bool const inside = curved < entry.range;
        bool const passes = !inside || (entry.whole ? direct < entry.range : direct - curved <= 0.0f);
        bool const answer = CurveKeeps(*prepared, points.data(), path.Count);
        refusals += passes ? 0 : 1;
        deepPasses += passes && inside ? 1 : 0;
        Check(4, answer == passes,
              passes ? "a curve no deeper than the straight order was refused"
                     : "a curve deeper in a keep-out than the straight order passed");
    }
    if (!quiet)
        std::printf("pictures: %ld curves refused, %ld passed inside a circle\n", refusals, deepPasses);
    Check(4, refusals > 0 && deepPasses > 0, "the pictures hold a refused curve and one that passes inside a circle");
}

// A walked way's corners (AV9c): a right angle, a straight way, a short segment, a refused piece, a running start
void Corners()
{
    auto const open = [](PathVec const&, PathVec&) { return true; };
    auto const shut = [](PathVec const&, PathVec&) { return false; };
    std::vector<PathVec> const corner{{0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}, {20.0f, 30.0f, 0.0f}};
    std::size_t rounded = 0;
    Acore::PathStretches::Stretches none;

    std::vector<PathVec> const curved = RoundCorners(corner, std::nullopt, open, rounded, none);
    bool beyond = false;
    bool near = true;
    for (PathVec const& point : curved)
    {
        beyond = beyond || point.X > 20.1f;
        near = near && point.X < 20.0f + CORNER_YARDS;
    }
    Check(5, rounded == 1 && curved.size() == 6 && beyond && near && curved[1].X == 20.0f && curved.back().Y == 30.0f,
          "a right angle is turned beyond the corner, within the corner's yards");
    float bend = 0.0f;
    for (std::size_t i = 2; i < curved.size(); ++i)
        bend = std::max(bend,
                        std::fabs(Wrapped(Heading(curved[i - 1], curved[i]) - Heading(curved[i - 2], curved[i - 1]))));
    Check(5, bend < 0.6f * PATH_PI / 2.0f, "no bend of a right angle is sharp");

    std::vector<PathVec> const sharp = RoundCorners(corner, std::nullopt, shut, rounded, none);
    Check(5, rounded == 0 && sharp.size() == 3, "a refused corner stays sharp");

    std::vector<PathVec> const straight{{0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f}, {20.0f, 0.5f, 0.0f}};
    Check(5, RoundCorners(straight, std::nullopt, open, rounded, none).size() == 3 && rounded == 0, "a straight way");

    std::vector<PathVec> const stub{{0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 0.0f}, {10.0f, 1.0f, 0.0f}};
    Check(5, RoundCorners(stub, std::nullopt, open, rounded, none).size() == 3 && rounded == 0, "a segment too short");

    std::vector<PathVec> const order{{0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f}};
    std::vector<PathVec> const running = RoundCorners(order, PATH_PI / 2.0f, open, rounded, none);
    Check(5, rounded == 1 && running.size() == 5 && running[1].Y > 0.1f, "a running bot's first turn is rounded");
    Check(5, RoundCorners(order, std::nullopt, open, rounded, none).size() == 2 && rounded == 0,
          "a standing bot's is not");
}

bool Same(PathVec const& a, PathVec const& b) { return a.X == b.X && a.Y == b.Y && a.Z == b.Z; }

// The rule for a way without stretches, for C6
template <typename Piece>
std::vector<PathVec> PlainCorners(std::vector<PathVec> const& way, std::optional<float> heading, Piece&& piece)
{
    std::vector<PathVec> out{way.front()};
    for (std::size_t next = 1; next < way.size(); ++next)
    {
        PathVec const from = out.back();
        PathVec const& to = way[next];
        float const yards = PathDistance2d(from, to);
        std::optional<float> const incoming = out.size() > 1 ? Heading(out[out.size() - 2], from) : heading;
        bool const part = yards - CORNER_YARDS >= CORNER_REST_YARDS;
        PathVec end = to;
        if (part)
        {
            float const share = CORNER_YARDS / yards;
            end = PathVec{from.X + (to.X - from.X) * share, from.Y + (to.Y - from.Y) * share,
                          from.Z + (to.Z - from.Z) * share};
        }
        TurnPath const turn = incoming ? PlanTurn(from, *incoming, end, piece) : TurnPath{};
        if (turn.Curved())
            out.insert(out.end(), turn.Points.begin() + 1, turn.Points.begin() + turn.Count);
        if (!turn.Curved() || part)
            out.push_back(to);
    }
    return out;
}

// Random walks with 0 to 3 stretches (C6)
void Walks(int count)
{
    using namespace Acore::PathStretches;
    std::mt19937 random(SEED + 2);
    long corners = 0;
    long kept = 0;
    for (int walk = 0; walk < count; ++walk)
    {
        std::vector<PathVec> way(2 + random() % 20);
        for (std::size_t i = 1; i < way.size(); ++i)
        {
            float const angle = Draw(random, -PATH_PI, PATH_PI);
            float const yards = random() % 8 ? Draw(random, 0.2f, 15.0f) : 0.0f;
            way[i] = {way[i - 1].X + yards * std::cos(angle), way[i - 1].Y + yards * std::sin(angle),
                      way[i - 1].Z + Draw(random, -0.5f, 0.5f)};
        }
        std::optional<float> heading;
        if (random() % 2)
            heading = Draw(random, -PATH_PI, PATH_PI);
        // the ground refuses some pieces, by their place alone
        auto const piece = [](PathVec const&, PathVec& to) { return std::fmod(std::fabs(to.X), 4.0f) > 0.4f; };

        std::vector<std::uint32_t> ends(2 * std::size_t(walk % 4));
        for (std::uint32_t& end : ends)
            end = std::uint32_t(random() % way.size());
        std::sort(ends.begin(), ends.end());
        Stretches before;
        for (std::size_t i = 0; i < ends.size(); i += 2)
            if (ends[i] < ends[i + 1])
                before.push_back({ends[i], ends[i + 1], StretchKind(random() % 3)});

        Stretches after = before;
        std::size_t rounded = 0;
        std::vector<PathVec> const out = RoundCorners(way, heading, piece, rounded, after);
        corners += long(rounded);
        kept += long(after.size());

        bool named = after.size() == before.size();
        bool whole = true;
        for (std::size_t i = 0; named && i < after.size(); ++i)
        {
            Stretch const& was = before[i];
            Stretch const& is = after[i];
            named = is.kind == was.kind && is.to < out.size() && is.to - is.from == was.to - was.from;
            // from the take-off to the landing, and on to the way's next point: the corner at the landing is sharp
            for (std::uint32_t k = 0; named && k <= was.to - was.from + 1 && was.from + k < way.size(); ++k)
                whole = whole && is.from + k < out.size() && Same(out[is.from + k], way[was.from + k]);
        }
        Check(6, named, "a stretch of the rounded way has other ends");
        Check(6, whole, "a corner at a stretch was rounded, or the stretch names other places");

        std::size_t found = 0;
        for (PathVec const& point : out)
            found += found < way.size() && Same(point, way[found]);
        Check(6, found == way.size(), "a point of the way is lost");

        if (before.empty())
        {
            std::vector<PathVec> const plain = PlainCorners(way, heading, piece);
            Check(6, std::equal(out.begin(), out.end(), plain.begin(), plain.end(), Same),
                  "a way without a stretch is rounded otherwise");
        }
    }
    if (!quiet)
        std::printf("walks: %ld corners rounded, %ld stretches\n", corners, kept);
    Check(6, corners > count && kept > count / 2, "the walks hold rounded corners and stretches");
}

void All(int orders, int pictures, int walks)
{
    passed.fill(0);
    failed.fill(0);
    Orders(orders);
    Pictures(pictures);
    Corners();
    Walks(walks);
}

struct MutantRow
{
    TurnMutant turn;
    SteeringRules::Mutant keep;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 12> MUTANTS{{
    {TurnMutant::AtOnce, SteeringRules::Mutant::None, "the whole turn at once", 1},
    {TurnMutant::LongWayRound, SteeringRules::Mutant::None, "a turn that is not wrapped", 1},
    {TurnMutant::KeepsRefused, SteeringRules::Mutant::None, "a refused piece kept", 2},
    {TurnMutant::LastUnasked, SteeringRules::Mutant::None, "the last piece not asked", 2},
    {TurnMutant::AnyFloor, SteeringRules::Mutant::None, "another floor at the end", 2},
    {TurnMutant::None, SteeringRules::Mutant::CurveUnasked, "no keep-out asked", 4},
    {TurnMutant::None, SteeringRules::Mutant::CurveAnchorsStand, "creatures that walk taken as standing", 4},
    {TurnMutant::None, SteeringRules::Mutant::CurveNeverInside, "no curve inside a circle", 4},
    {TurnMutant::NoCorners, SteeringRules::Mutant::None, "a walk's corners left sharp", 5},
    {TurnMutant::CornersFar, SteeringRules::Mutant::None, "a corner turned over its whole segment", 5},
    {TurnMutant::TakeoffRound, SteeringRules::Mutant::None, "a rounded take-off", 6},
    {TurnMutant::IndexStays, SteeringRules::Mutant::None, "a stretch's index not shifted", 6},
}};
}  // namespace

int main()
{
    long good = 0;
    long bad = 0;
    All(ORDERS, PICTURES, WALKS);
    for (int i = 1; i <= INVARIANTS_OF_CURVES; ++i)
    {
        std::printf("C%d: %ld passed, %ld failed\n", i, passed[i], failed[i]);
        good += passed[i];
        bad += failed[i] + (passed[i] == 0);
    }
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        turnMutant = row.turn;
        SteeringRules::mutant = row.keep;
        All(ORDERS / 10, PICTURES / 2, WALKS / 10);
        turnMutant = TurnMutant::None;
        SteeringRules::mutant = SteeringRules::Mutant::None;
        bool const caught = failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by C%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught", row.invariant,
                    failed[row.invariant]);
        ++(caught ? good : bad);
    }
    std::printf("turn-curve: %ld passed, %ld failed\n", good, bad);
    return bad ? 1 : 0;
}
