/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveStateRules.h (outdoor-pvp-objectives)

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ObjectiveStateRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}
}  // namespace

using namespace Objectives;
using Pairs = std::vector<WorldStatePair>;

int main()
{
    AreaRow const& plaguelands = RowOf(Area::EasternPlaguelands);
    // Order as the scripts send it (OutdoorPvPEP.cpp FillInitialWorldStates)
    Pairs const eastwall = {{2327, 1}, {2328, 0}, {2426, 0}, {2427, 50}, {2428, 100},
                            {2354, 1}, {2356, 0}, {2359, 0}, {2360, 0},  {2361, 0}};
    AreaState state = Decode(plaguelands, eastwall);
    Check(state.points[0].owner == SIDE_ALLIANCE && !state.points[0].takenBy, "eastwall is the alliance's");
    Check(!state.points[1].owner, "a point the packet lacks is not known");

    state = Decode(plaguelands, Pairs{{2354, 0}, {2356, 0}, {2359, 0}, {2360, 1}, {2361, 0}});
    Check(state.points[0] == PointState{SIDE_NEUTRAL, SIDE_HORDE}, "eastwall: the horde takes neutral ground");

    // Plaguewood's icon for the horde is the neutral one, sent twice: the last value stands
    state = Decode(plaguelands, Pairs{{2370, 0}, {2371, 0}, {2366, 0}, {2353, 1}, {2353, 0}});
    Check(!state.points[2].owner, "plaguewood under the horde's attack shows nothing");
    state = Decode(plaguelands, Pairs{{2370, 0}, {2371, 0}, {2366, 0}, {2353, 0}, {2353, 1}});
    Check(state.points[2] == PointState{SIDE_NEUTRAL, std::nullopt}, "plaguewood is neutral");

    AreaRow const& hellfire = RowOf(Area::HellfirePeninsula);
    state = Decode(hellfire, Pairs{{2485, 0}, {2483, 0}, {2484, 1}, {2482, 1}, {2480, 0}, {2481, 0}, {2471, 1}});
    Check(state.points[0].owner == SIDE_HORDE && state.points[1].owner == SIDE_NEUTRAL &&
              state.points[2].owner == SIDE_ALLIANCE,
          "hellfire: an owner each");

    AreaRow const& terokkar = RowOf(Area::TerokkarForest);
    state =
        Decode(terokkar, Pairs{{2620, 0}, {2512, 4}, {2510, 7}, {2509, 5}, {2508, 0}, {2768, 1}, {2767, 0}, {2682, 1}});
    Check(state.locked && state.lockMinutes == 347, "terokkar: locked for 5 hours 47");
    Check(state.points[0].owner == SIDE_HORDE, "terokkar: the northwest is the horde's");
    state = Decode(terokkar, Pairs{{2620, 1}, {2512, 4}, {2510, 7}, {2509, 5}, {2508, 0}, {2768, 0}, {2767, 0}});
    Check(!state.locked && !state.lockMinutes, "terokkar: open, the stale digits mean nothing");

    AreaRow const& marsh = RowOf(Area::Zangarmarsh);
    state = Decode(marsh, Pairs{{2653, 1},
                                {2650, 1},
                                {2644, 1},
                                {2647, 1},
                                {2649, 0},
                                {2648, 0},
                                {2655, 1},
                                {2656, 0},
                                {2658, 0},
                                {2657, 1}});
    Check(state.points[0].owner == SIDE_ALLIANCE && state.points[1].owner == SIDE_ALLIANCE, "zangarmarsh: both points");
    Check(state.holdsBoth == SIDE_ALLIANCE && state.graveyard == SIDE_NEUTRAL,
          "zangarmarsh: the graveyard is still neutral");
    Check(!Decode(marsh, Pairs{{2656, 1}, {2657, 1}, {2647, 1}}).holdsBoth, "zangarmarsh: no side holds both");

    AreaRow const& halaa = RowOf(Area::Halaa);
    state = Decode(
        halaa,
        Pairs{{2503, 1}, {2502, 0}, {2493, 15}, {2491, 4}, {2671, 0}, {2676, 0}, {2677, 0}, {2672, 1}, {2673, 0}});
    Check(state.guardsLeft == 4u && state.points[0].owner == SIDE_HORDE, "halaa: the horde's, four guards left");
    state = Decode(halaa, Pairs{{2503, 0}, {2502, 0}, {2493, 15}, {2491, 0}, {2671, 1}});
    Check(!state.guardsLeft && state.points[0].owner == SIDE_NEUTRAL, "halaa: neutral, no guards counted");

    state = Decode(halaa, Pairs{{2762, 1}, {2662, 0}, {2670, 1}, {2665, 1}, {2661, 1}});
    Check(state.roosts[0] == Roost::NeutralHorde && state.roosts[1] == Roost::NeutralAlliance &&
              state.roosts[2] == Roost::Horde && state.roosts[3] == Roost::Alliance,
          "halaa: the four roosts' signs");

    AreaRow const& silithus = RowOf(Area::Silithus);
    state = Decode(silithus, Pairs{{2313, 12}, {2314, 199}, {2317, 200}});
    Check(state.scores[SIDE_ALLIANCE] == 12 && state.scores[SIDE_HORDE] == 199 && state.scoreTarget == 200,
          "silithus: scores");

    AreaRow const& venture = RowOf(Area::VentureBay);
    state = Decode(venture, Pairs{{3466, 0}, {3467, 50}, {3468, 20}});
    Check(state == AreaState{}, "venture bay: the packet shows nothing");
    for (AreaRow const& row : AREAS)
    {
        Check(Decode(row, {}) == AreaState{}, std::string(row.word) + ": an empty packet shows nothing");
        Check(Decode(row, Pairs{{1, 1}, {-5, 7}, {0, 1}}) == AreaState{}, std::string(row.word) + ": unknown ids");
    }

    Check(BarOf(-1200.0f, 1200.0f) == 0 && BarOf(1200.0f, 1200.0f) == 100 && BarOf(0.0f, 1200.0f) == 50, "the bar");
    Check(BarOf(5.0f, 0.0f) == 50, "a point without a template has a middle bar");
    Check(OwnerOf(241.0f, 240.0f) == SIDE_ALLIANCE && OwnerOf(-241.0f, 240.0f) == SIDE_HORDE &&
              OwnerOf(240.0f, 240.0f) == SIDE_NEUTRAL,
          "the owner by the value, past the neutral band");
    Check(TownOwnerOf(1199.0f, 1200.0f) == SIDE_NEUTRAL && TownOwnerOf(1200.0f, 1200.0f) == SIDE_ALLIANCE &&
              TownOwnerOf(-1200.0f, 1200.0f) == SIDE_HORDE && TownOwnerOf(0.0f, 0.0f) == SIDE_NEUTRAL,
          "a town is taken at the bar's end only");
    Check(HasWork({SIDE_ALLIANCE, {}}, SIDE_HORDE) && !HasWork({SIDE_ALLIANCE, {}}, SIDE_ALLIANCE) &&
              HasWork({}, SIDE_ALLIANCE) && HasWork({SIDE_NEUTRAL, SIDE_HORDE}, SIDE_ALLIANCE),
          "work at another's, an unknown and a contested point");

    std::cout << "objective-state: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
