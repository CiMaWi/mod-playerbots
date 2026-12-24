/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the moves the navmesh did not carry (src/Ai/World/Rpg/MeshMoveRules.h, WT71): every PathType
// bit combination to its class, the per-kind counters, the flush (only kinds with a miss, then a fresh start, once per
// interval).
// Usage: mesh-move-selftest
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "MeshMoveRules.h"

using namespace MeshMove;
using namespace TravelWalk;

namespace
{
int checks = 0;
int failures = 0;

void check(bool ok, char const* what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        std::cout << "FAIL: " << what << "\n";
    }
}

struct P
{
    float x;
    float y;
    float z;
};

struct Row
{
    Kind kind;
    std::uint32_t missed;
    std::uint32_t ordered;
    Spot spot;
};

std::size_t Idx(Kind kind) { return static_cast<std::size_t>(kind); }
}  // namespace

int main()
{
    // The classes
    check(Classify(PATH_NORMAL) == Class::Carried, "NORMAL is carried");
    check(Classify(PATH_INCOMPLETE) == Class::Carried, "INCOMPLETE is carried");
    check(Classify(PATH_NORMAL | PATH_INCOMPLETE) == Class::Carried, "NORMAL with INCOMPLETE is carried");
    check(Classify(PATH_NOPATH) == Class::NoPath, "NOPATH");
    check(Classify(PATH_NOPATH | PATH_NORMAL) == Class::NoPath, "NOPATH wins over NORMAL");
    check(Classify(PATH_NOT_USING_PATH) == Class::NotUsingPath, "NOT_USING_PATH");
    check(Classify(PATH_SHORT | PATH_NORMAL) == Class::Short, "SHORT");
    check(Classify(PATH_SHORTCUT) == Class::Shortcut, "SHORTCUT");
    check(Classify(PATH_NORMAL | PATH_FARFROMPOLY_END) == Class::FarFromPoly, "NORMAL with an end far from poly");
    check(Classify(PATH_INCOMPLETE | PATH_FARFROMPOLY_START | PATH_FARFROMPOLY_END) == Class::FarFromPoly,
          "FARFROMPOLY start and end");
    check(Classify(0) == Class::NoPath, "no bits is no answer");
    check(Classify(PATH_FARFROMPOLY_END) == Class::FarFromPoly, "FARFROMPOLY_END alone");

    std::vector<P> const flat{{0, 0, 0}, {10, 0, 0}, {12, 0, 0}};
    std::vector<P> const hop{{0, 0, 0}, {10, 0, 0}, {40, 0, 0}};
    check(LastStep(flat) == 2.0f && LastStep(hop) == 30.0f && LastStep(std::vector<P>{{1, 1, 1}}) == 0.0f &&
              LastStep(std::vector<P>{}) == 0.0f,
          "the last step of a path");
    check(std::string(KindWord(Kind::TravelWalk)) == "travel_walk" &&
              std::string(KindWord(Kind::Boarding)) == "boarding" && std::string(KindWord(Kind::Deck)) == "deck" &&
              std::string(KindWord(Kind::Follow)) == "follow" && std::string(KindWord(Kind::Combat)) == "combat" &&
              std::string(KindWord(Kind::Other)) == "other",
          "kind words");

    // The counters
    Counters counters;
    check(!FlushDue(counters, 1000), "the first call only starts the interval");
    check(!Note(counters, Kind::Follow, Class::Carried), "a carried move is no miss");
    check(Note(counters, Kind::Follow, Class::Shortcut), "a shortcut is a miss");
    check(Note(counters, Kind::Follow, Class::NoPath), "no path is a miss");
    check(Note(counters, Kind::Other, Class::Short), "a short path is a miss");
    check(counters.ordered[Idx(Kind::Follow)] == 3 && counters.offmesh[Idx(Kind::Follow)] == 2 &&
              counters.ordered[Idx(Kind::Other)] == 1 && counters.offmesh[Idx(Kind::Other)] == 1 &&
              counters.ordered[Idx(Kind::Combat)] == 0,
          "the fold per kind");

    check(Note(counters, Kind::TravelWalk, Class::NoPath) && counters.offmesh[Idx(Kind::TravelWalk)] == 1,
          "a straight line on a walk link is a miss");

    // WT64g: the roam's and the approach's judge is the class Carried; the old accept mask's FARFROMPOLY is
    // not, so a sample with either is dropped
    check(Classify(TravelWalk::PATH_NORMAL | TravelWalk::PATH_FARFROMPOLY_END) == Class::FarFromPoly &&
              Classify(TravelWalk::PATH_INCOMPLETE | PATH_FARFROMPOLY_START) == Class::FarFromPoly,
          "roam mask: an end or a start far from a polygon is not carried");
    check(Classify(TravelWalk::PATH_INCOMPLETE) == Class::Carried,
          "roam mask: an incomplete path is carried by its class (its end is judged by the reach)");

    // The flush
    counters.last[Idx(Kind::Follow)] = {1, 12, 34, 5.0f, 6.0f};
    check(!FlushDue(counters, 1000 + MISS_INTERVAL_MS - 1), "not due within the interval");
    check(FlushDue(counters, 1000 + MISS_INTERVAL_MS), "due after the interval");
    std::vector<Row> rows;
    auto const collect = [&](Kind kind, std::uint32_t missed, std::uint32_t ordered, Spot const& spot)
    { rows.push_back({kind, missed, ordered, spot}); };
    std::size_t const written = Flush(counters, 1000 + MISS_INTERVAL_MS, collect);
    check(written == 3 && rows.size() == 3, "one row per kind with a miss (TravelWalk, Follow, Other)");
    check(rows[0].kind == Kind::TravelWalk && rows[0].missed == 1 && rows[0].ordered == 1 &&
              rows[1].kind == Kind::Follow && rows[1].missed == 2 && rows[1].ordered == 3 && rows[1].spot.map == 1 &&
              rows[1].spot.zone == 12 && rows[1].spot.area == 34 && rows[1].spot.x == 5.0f && rows[1].spot.y == 6.0f &&
              rows[2].kind == Kind::Other && rows[2].missed == 1 && rows[2].ordered == 1,
          "the rows' missed, ordered and place");
    bool fresh = true;
    for (std::size_t k = 0; k < KINDS; ++k)
        fresh = fresh && counters.ordered[k] == 0 && counters.offmesh[k] == 0;
    check(fresh && !FlushDue(counters, 1000 + MISS_INTERVAL_MS + 1), "the flush resets every counter and the interval");

    // A kind with moves and no miss writes no row
    Note(counters, Kind::Combat, Class::Carried);
    Note(counters, Kind::Combat, Class::Carried);
    rows.clear();
    std::size_t const none = Flush(counters, 2 * MISS_INTERVAL_MS + 1000, collect);
    check(none == 0 && rows.empty() && counters.ordered[Idx(Kind::Combat)] == 0,
          "a kind with no miss writes no row and starts again");

    std::cout << "mesh-move-selftest: " << (checks - failures) << "/" << checks << " passed\n";
    return failures ? 1 : 0;
}
