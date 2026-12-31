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

bool Is3(Spot const& spot, float x, float y, float z)
{
    return std::abs(spot.x - x) < 0.01f && std::abs(spot.y - y) < 0.01f && std::abs(spot.z - z) < 0.01f;
}

void All()
{
    Spot const bot{0.0f, 0.0f, 5.0f};
    std::vector<Spot> const path{{20.0f, 0.0f, 6.0f}, {20.0f, 30.0f, 8.0f}};

    Route const plain = RouteOf(bot, path.data(), path.size(), true, nullptr);
    Check(plain.count == 3 && plain.final && Is3(plain.points[0], 0.0f, 0.0f, 5.0f) &&
              Is3(plain.goal, 20.0f, 30.0f, 8.0f),
          "a whole path is the route and its last point the goal");

    Spot const near{21.0f, 32.0f, 8.0f};
    Route const same = RouteOf(bot, path.data(), path.size(), true, &near);
    Check(same.count == 3 && Is3(same.goal, 20.0f, 30.0f, 8.0f),
          "a path that ends beside its order's point ends there");

    Spot const far{60.0f, 30.0f, 11.0f};
    Route const piece = RouteOf(bot, path.data(), path.size(), true, &far);
    Check(piece.count == 4 && piece.final && Is3(piece.goal, 60.0f, 30.0f, 11.0f) &&
              Is3(piece.points[3], 60.0f, 30.0f, 11.0f),
          "a piece of the way goes on to the walk's own end");

    std::vector<Spot> longPath;
    for (int i = 1; i <= 80; ++i)
        longPath.push_back({static_cast<float>(i), 0.0f, 0.0f});
    Route const cut = RouteOf(bot, longPath.data(), longPath.size(), true, nullptr);
    Check(!cut.final && cut.count == KEPT_MAX, "a path with too many points is cut and its end no goal");
    Route const cutOn = RouteOf(bot, longPath.data(), 10, false, &far);
    Check(!cutOn.final && cutOn.count == 11 && Is3(cutOn.goal, 60.0f, 30.0f, 11.0f),
          "a cut path keeps the walk's own end as its goal");

    Route const rest = Rest(piece, {18.0f, 10.0f, 7.0f});
    Check(rest.count == 4 && Is3(rest.points[0], 18.0f, 10.0f, 7.0f) && Is3(rest.points[1], 20.0f, 10.0f, 6.67f) &&
              Is3(rest.points[2], 20.0f, 30.0f, 8.0f) && rest.final,
          "the rest goes from the bot to the nearest place on the route and on");
    Check(Rest(piece, {20.0f, 10.0f, 7.0f}).count == 3, "a bot on the route has no way back to it");
    Check(Rest(cut, {0.0f, 9.0f, 5.0f}).count == WayRoundRules::ROUTE_MAX, "the longest rest fits");
    Route const standing = RouteOf(bot, nullptr, 0, true, nullptr);
    Check(standing.count == 1 && Rest(standing, bot).count == 1 && Is3(standing.goal, 0.0f, 0.0f, 5.0f),
          "a bot that stands has a route of its own place");

    Route moved = piece;
    MoveEnd(moved, {62.0f, 31.0f, 11.0f});
    Check(Is3(moved.goal, 62.0f, 31.0f, 11.0f) && Is3(moved.points[3], 62.0f, 31.0f, 11.0f) &&
              Is3(moved.points[2], 20.0f, 30.0f, 8.0f),
          "a moved end takes the route's last point along");
    Route movedCut = cutOn;
    MoveEnd(movedCut, {62.0f, 31.0f, 11.0f});
    Check(Is3(movedCut.points[10], 10.0f, 0.0f, 0.0f), "a cut route keeps its points when the end moves");

    // A ramp that turns back above itself, the bot below: the nearest place is on the lower piece
    std::vector<Spot> const ramp{{40.0f, 0.0f, 9.0f}, {40.0f, 2.0f, 9.5f}, {0.0f, 2.0f, 18.0f}};
    Route const up = RouteOf(bot, ramp.data(), ramp.size(), true, nullptr);
    Route const below = Rest(up, {20.0f, 1.2f, 7.0f});
    Check(below.count == 5 && Is3(below.points[1], 20.0f, 0.0f, 7.0f), "a bot below a ramp stays on the lower piece");
    Route const above = Rest(up, {20.0f, 0.8f, 13.7f});
    Check(above.count == 3 && Is3(above.points[2], 0.0f, 2.0f, 18.0f), "a bot on the upper piece goes on from there");

    // AY5: the goal is one floor up, above the foot of its ramp (quest 475's ender: 9.4 yd up)
    std::vector<Spot> const stairs{{4.0f, 0.0f, 0.0f}, {24.0f, 0.0f, 9.4f}, {24.0f, 3.0f, 9.4f}, {2.0f, 3.0f, 9.4f}};
    Spot const upstairs{2.0f, 3.0f, 9.4f};
    Route const toEnder = RouteOf({0.0f, 1.0f, 0.0f}, stairs.data(), stairs.size(), true, &upstairs);
    Check(toEnder.final && !Arrived(toEnder), "a bot under its goal has not arrived");
    Check(!Arrived(Rest(toEnder, {14.0f, 0.0f, 4.7f})), "a bot on the ramp has not arrived");
    Check(Arrived(Rest(toEnder, {4.0f, 3.0f, 9.4f})), "a bot at its goal upstairs has arrived");
    Check(Arrived(Rest(plain, {20.0f, 28.0f, 9.5f})), "a goal 1.5 yd lower on a slope is reached");
    // A piece of that way ends on the lower floor, 8 yd beside the goal in the plane
    std::vector<Spot> const lower{{10.0f, 3.0f, 0.0f}};
    Route const under = RouteOf({30.0f, 3.0f, 0.0f}, lower.data(), lower.size(), true, &upstairs);
    Check(!under.final && under.count == 2 && Is3(under.goal, 2.0f, 3.0f, 9.4f),
          "a piece that ends under its goal is a cut way, not one straight up");
    Check(!Arrived(under), "it is walked first");
    Check(Arrived(Rest(under, {10.5f, 3.0f, 0.0f})), "at its end the walk orders on");
    Check(!Arrived(Rest(piece, {20.0f, 30.0f, 8.0f})), "a piece that ends on its goal's level goes on");
    Check(!Arrived(Rest(cutOn, {10.0f, 0.0f, 0.0f})), "a cut way goes on over level ground");

    // AZ21c: a bot 2 yd short of its end. A circle beside the end keeps it no longer, only an end inside a shut one
    Route const near2 = RouteOf({48.0f, 0.0f, 0.0f}, nullptr, 0, true, nullptr);
    Route short2 = near2;
    short2.points[short2.count++] = {50.0f, 0.0f, 0.0f};
    short2.goal = short2.points[1];
    WayRoundRules::Circle circle;
    circle.at = {46.0f, 12.5f, 0.0f};
    circle.radius = 12.0f;
    auto const over = [&](Route const& at, bool held) { return Over(at, &circle, 1, held); };
    Check(over(short2, true) && over(short2, false), "a circle beside the end does not keep a bot that arrived");
    circle.at = {55.0f, 0.0f, 0.0f};
    circle.radius = 6.0f;
    Check(!over(short2, true) && !over(short2, false), "an end inside a shut circle is not reached from outside");
    circle.entry = WayRoundRules::Entry::Fight;
    Check(over(short2, true), "an end inside a circle to fight is reached");
    circle.entry = WayRoundRules::Entry::Shut;
    circle.radius = 8.0f;
    Check(over(short2, true), "a bot inside the shut circle with its end has arrived");
    Check(!Over(under, &circle, 0, true), "a bot that has not arrived is not over");

    // The caller's place against the one it noted, never against the route's end
    Spot const place{60.0f, 30.0f, 11.0f};
    Check(SameEnd(place, {62.0f, 31.0f, 11.0f}, nullptr), "a place 2 yd off is the same end");
    Check(!SameEnd(place, {60.0f, 34.0f, 11.0f}, nullptr), "a place 4 yd off is another end");
    Spot const creature{80.0f, 30.0f, 11.0f};
    Check(SameEnd(place, {72.0f, 30.0f, 11.0f}, &creature), "a place 8 yd from the creature is the same end");
    Check(!SameEnd(place, {92.0f, 30.0f, 11.0f}, &creature), "a place 12 yd from the creature is another end");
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

    // A trip that ends gives its walk up by the place it said: an order through a node ends beyond that place
    Route through = RouteOf(bot, path.data(), path.size(), true, &far);
    Spot const node{far.x - 20.0f, far.y, far.z};
    through.noted = true;
    through.place = node;
    Check(EndsAt(through, node), "a walk through a node is left by the place its trip said");
    Check(EndsAt(through, through.goal), "a walk is left by its own end");
    Check(!EndsAt(through, {node.x - 40.0f, node.y, node.z}), "a walk to another end stays");
    through.noted = false;
    Check(!EndsAt(through, node), "a walk no order noted has no place but its end");
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
};

constexpr std::array<MutantRow, 13> MUTANTS{{{Mutant::PieceIsTheEnd, "takes a piece's end for the walk's"},
                                             {Mutant::CutIsFinal, "takes a cut path's end for the goal"},
                                             {Mutant::RestFromTheStart, "goes back to the route's first piece"},
                                             {Mutant::EndStays, "leaves the walk's end where it was"},
                                             {Mutant::AnotherEndIsTheSame, "walks on to a place nobody goes to"},
                                             {Mutant::EndByItsPlaceOnly, "ends the walk to a creature that moved"},
                                             {Mutant::RestInThePlane, "takes the piece above for the nearest"},
                                             {Mutant::ArrivesInThePlane, "arrives under its goal (the old rule)"},
                                             {Mutant::GoesStraightUp, "goes on straight up through the floor"},
                                             {Mutant::CutNeverArrives, "stands at the end of a cut way"},
                                             {Mutant::AnyEndIsOver, "takes any end for over"},
                                             {Mutant::OnlyAHeldWalkIsAsked, "asks only a held walk"},
                                             {Mutant::LeftByItsGoalOnly, "leaves a walk by its goal only"}}};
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
