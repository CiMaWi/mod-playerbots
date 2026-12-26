/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The route a walk's question is asked about (src/Ai/Steering/WayRouteRules.h; awareness-supervised INTERFACE.md §1,
// *Input*). Each wrong rule has to fail a check

#define WAY_ROUTE_RULES_MUTANTS

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "WayRouteRules.h"

using namespace WayRouteRules;

namespace
{
int passed = 0;
int failed = 0;
bool quiet = false;

void Check(bool ok, char const* text)
{
    ok ? ++passed : ++failed;
    if (!ok && !quiet)
        std::printf("FAILED: %s\n", text);
}

bool At(Spot const& spot, float x, float y, float z)
{
    return std::abs(spot.x - x) < 0.01f && std::abs(spot.y - y) < 0.01f && std::abs(spot.z - z) < 0.01f;
}

void All()
{
    Spot const bot{0.0f, 0.0f, 5.0f};
    std::vector<Spot> const path{{20.0f, 0.0f, 6.0f}, {20.0f, 30.0f, 8.0f}};

    Route const plain = RouteOf(bot, path.data(), path.size(), true, nullptr);
    Check(
        plain.count == 3 && plain.final && At(plain.points[0], 0.0f, 0.0f, 5.0f) && At(plain.goal, 20.0f, 30.0f, 8.0f),
        "a whole path is the route and its last point the goal");

    Spot const near{21.0f, 32.0f, 8.0f};
    Route const same = RouteOf(bot, path.data(), path.size(), true, &near);
    Check(same.count == 3 && At(same.goal, 20.0f, 30.0f, 8.0f), "a path that ends beside its order's point ends there");

    Spot const far{60.0f, 30.0f, 11.0f};
    Route const piece = RouteOf(bot, path.data(), path.size(), true, &far);
    Check(piece.count == 4 && piece.final && At(piece.goal, 60.0f, 30.0f, 11.0f) &&
              At(piece.points[3], 60.0f, 30.0f, 11.0f),
          "a piece of the way goes on to the walk's own end");

    std::vector<Spot> longPath;
    for (int i = 1; i <= 80; ++i)
        longPath.push_back({static_cast<float>(i), 0.0f, 0.0f});
    Route const cut = RouteOf(bot, longPath.data(), longPath.size(), true, nullptr);
    Check(!cut.final && cut.count == KEPT_MAX, "a path with too many points is cut and its end no goal");
    Route const cutOn = RouteOf(bot, longPath.data(), 10, false, &far);
    Check(!cutOn.final && cutOn.count == 11 && At(cutOn.goal, 60.0f, 30.0f, 11.0f),
          "a cut path keeps the walk's own end as its goal");

    Route const rest = Rest(piece, {18.0f, 10.0f, 7.0f});
    Check(rest.count == 4 && At(rest.points[0], 18.0f, 10.0f, 7.0f) && At(rest.points[1], 20.0f, 10.0f, 6.67f) &&
              At(rest.points[2], 20.0f, 30.0f, 8.0f) && rest.final,
          "the rest goes from the bot to the nearest place on the route and on");
    Check(Rest(piece, {20.0f, 10.0f, 7.0f}).count == 3, "a bot on the route has no way back to it");
    Check(Rest(cut, {0.0f, 9.0f, 5.0f}).count == WayRoundRules::ROUTE_MAX, "the longest rest fits");
    Route const standing = RouteOf(bot, nullptr, 0, true, nullptr);
    Check(standing.count == 1 && Rest(standing, bot).count == 1 && At(standing.goal, 0.0f, 0.0f, 5.0f),
          "a bot that stands has a route of its own place");

    Route moved = piece;
    MoveEnd(moved, {62.0f, 31.0f, 11.0f});
    Check(At(moved.goal, 62.0f, 31.0f, 11.0f) && At(moved.points[3], 62.0f, 31.0f, 11.0f) &&
              At(moved.points[2], 20.0f, 30.0f, 8.0f),
          "a moved end takes the route's last point along");
    Route movedCut = cutOn;
    MoveEnd(movedCut, {62.0f, 31.0f, 11.0f});
    Check(At(movedCut.points[10], 10.0f, 0.0f, 0.0f), "a cut route keeps its points when the end moves");

    // A ramp that turns back above itself, the bot below: the nearest place is on the lower piece
    std::vector<Spot> const ramp{{40.0f, 0.0f, 9.0f}, {40.0f, 2.0f, 9.5f}, {0.0f, 2.0f, 18.0f}};
    Route const up = RouteOf(bot, ramp.data(), ramp.size(), true, nullptr);
    Route const below = Rest(up, {20.0f, 1.2f, 7.0f});
    Check(below.count == 5 && At(below.points[1], 20.0f, 0.0f, 7.0f), "a bot below a ramp stays on the lower piece");
    Route const above = Rest(up, {20.0f, 0.8f, 13.7f});
    Check(above.count == 3 && At(above.points[2], 0.0f, 2.0f, 18.0f), "a bot on the upper piece goes on from there");

    // The caller's place against the one it noted, never against the route's end
    Spot const place{60.0f, 30.0f, 11.0f};
    Check(SameEnd(place, {62.0f, 31.0f, 11.0f}, nullptr), "a place 2 yd off is the same end");
    Check(!SameEnd(place, {60.0f, 34.0f, 11.0f}, nullptr), "a place 4 yd off is another end");
    Spot const creature{80.0f, 30.0f, 11.0f};
    Check(SameEnd(place, {72.0f, 30.0f, 11.0f}, &creature), "a place 8 yd from the creature is the same end");
    Check(!SameEnd(place, {92.0f, 30.0f, 11.0f}, &creature), "a place 12 yd from the creature is another end");
    // AX40: a path that ends 4 yd short of the ordered point: the route's goal is the path's end, and the walk's own
    std::vector<Spot> const nearly{{40.0f, 0.0f, 9.0f}, {56.0f, 30.0f, 11.0f}};
    Route const ends = RouteOf(bot, nearly.data(), nearly.size(), true, &place);
    Check(At(ends.goal, 56.0f, 30.0f, 11.0f) && GoalOf(ends.goal, place) && !SameEnd(ends.goal, place, nullptr),
          "the give-up of a walk whose path ends 4 yd short of its point is that walk's");
    Check(!GoalOf(ends.goal, {62.0f, 30.0f, 11.0f}), "a point 6 yd from the route's goal is another walk's");
    // GoTo's order is cut 6 yd short of its place on the bot's side: it wanders 12 yd, the place does not
    Route held = RouteOf(bot, path.data(), path.size(), true, &far);
    held.noted = true;
    held.place = place;
    for (float const side : {-6.0f, 6.0f})
    {
        Spot const cutAt{place.x + side, place.y, place.z};
        MoveEnd(held, cutAt);
        Check(Rest(held, bot).noted && SameEnd(Rest(held, bot).place, place, nullptr),
              "an order cut on another side of its place is the same end");
    }
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
};

constexpr std::array<MutantRow, 7> MUTANTS{{{Mutant::PieceIsTheEnd, "takes a piece's end for the walk's"},
                                            {Mutant::CutIsFinal, "takes a cut path's end for the goal"},
                                            {Mutant::RestFromTheStart, "goes back to the route's first piece"},
                                            {Mutant::EndStays, "leaves the walk's end where it was"},
                                            {Mutant::AnotherEndIsTheSame, "walks on to a place nobody goes to"},
                                            {Mutant::EndByItsPlaceOnly, "ends the walk to a creature that moved"},
                                            {Mutant::RestInThePlane, "takes the piece above for the nearest"}}};
}  // namespace

int main()
{
    All();
    int const realPassed = passed;
    int realFailed = failed;
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        mutant = row.mutant;
        failed = 0;
        All();
        if (!failed)
        {
            std::printf("FAILED: no check finds the rule that %s\n", row.rule);
            ++realFailed;
        }
    }
    std::printf("way-route: %d passed, %d failed\n", realPassed, realFailed);
    return realFailed ? 1 : 0;
}
