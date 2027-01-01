/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The file a forced battleground's set state is read from (src/Bot/Debug/BgStartState.h).
// g++ -std=c++20 -I src/Bot/Debug tests/bg-start-selftest.cpp -o /tmp/bg-start && /tmp/bg-start

#include <cstdio>

#include "BgStartState.h"

using namespace BgStart;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

State Read(char const* text)
{
    std::istringstream in(text);
    return Parse(in);
}

void TestWarsong()
{
    State const state = Read(
        "# a late game\nmap ws\nleft 60\nscore A 2\nscore B 1  # behind\ncarrier B 3\ncarrier A 1\n\n"
        "bot A 1 1000.5 1400 350.25 0\nbot B 3 1500 1480 352 3.1\n");
    Check(state.Faults.empty() && state.Map == "ws", "a full Warsong state is read");
    Check(state.LeftSeconds == 60u && state.Score[0] == 2u && state.Score[1] == 1u, "clock and score");
    Check(state.Carrier[1] == std::size_t(2) && state.Carrier[0] == std::size_t(0), "carriers count from one");
    Check(state.Places.size() == 2 && state.Places[0].X == 1000.5f && state.Places[1].Side == 1, "places");
    Check(Fits(state, 3) && !Fits(state, 2), "a named bot has to be in the roster");
}

void TestArathi()
{
    State const state = Read("map ab\nscore B 1300\nnode farm A\nnode goldmine B\n");
    Check(state.Faults.empty() && !state.Score[0] && state.Score[1] == 1300u, "a score left out stays as it is");
    Check(state.NodeSide[2] == std::size_t(0) && state.NodeSide[4] == std::size_t(1) && !state.NodeSide[0],
          "nodes in the core's order");
}

void TestEye()
{
    State const state = Read("map ey\nscore A 900\ncarrier B 5\nnode felreaver B\nnode magetower A\n");
    Check(state.Faults.empty() && state.Carrier[1] == std::size_t(4), "one carrier of the one flag");
    Check(state.NodeSide[0] == std::size_t(1) && state.NodeSide[3] == std::size_t(0) && !state.NodeSide[4],
          "towers in the core's order");
    Check(!Read("map ey\ncarrier A 1\ncarrier B 1\n").Faults.empty(), "there is only one flag");
    Check(!Read("map ey\nnode farm A\n").Faults.empty() && !Read("map ey\nleft 60\n").Faults.empty(),
          "another map's facts are faults");
}

void TestGhost()
{
    State const state = Read("map av\nbot A 1 73 -496 49 0 ghost\nbot A 2 73 -496 49 0\n");
    Check(state.Faults.empty() && state.Places.size() == 2 && state.Places[0].Ghost && !state.Places[1].Ghost,
          "a ghost is read");
    Check(!Read("map av\nbot A 1 73 -496 49 0 dead\n").Faults.empty() &&
              !Read("map av\nbot A 1 73 -496 49 0 ghost 1\n").Faults.empty(),
          "another word there is a fault");
}

void TestBigMaps()
{
    State state = Read("map av\nscore A 250\nnode icebloodtower A\nnode icewing B 90\n");
    Check(state.Faults.empty() && state.Score[0] == 250u, "reinforcements are the score");
    Check(state.NodeSide[11] == std::size_t(0) && !state.NodeSeconds[11] && state.NodeSeconds[9] == 90,
          "a burnt tower, and one whose time runs");
    state = Read("map ic\nnode docks A\ngate hordewest\n");
    Check(state.Faults.empty() && state.Gates == std::vector<std::size_t>{5}, "a broken gate");
    Check(!Read("map av\ngate hordewest\n").Faults.empty() && !Read("map ab\nnode farm A 30\n").Faults.empty() &&
              !Read("map av\nnode iceblood A soon\n").Faults.empty() && !Read("map av\nscore B 0\n").Faults.empty() &&
              !Read("map av\nnode iceblood A 30 2\n").Faults.empty(),
          "faults of the big maps");
}

void TestFaults()
{
    Check(Read("").Faults.size() == 1, "no map is a fault");
    Check(!Read("map sa\n").Faults.empty(), "a map without a row is a fault");
    Check(!Read("map ws\nnode farm A\n").Faults.empty(), "no nodes in Warsong");
    Check(!Read("map ab\ncarrier A 1\n").Faults.empty(), "no flags in Arathi");
    Check(!Read("map ab\nnode docks A\n").Faults.empty(), "an unknown node is a fault");
    Check(!Read("map ws\nbot A 0 1 1 1 1\n").Faults.empty(), "bots count from one");
    Check(!Read("map ws\nbot A 1 1 1 1\n").Faults.empty(), "a place needs all four numbers");
    Check(!Read("map ws\nscore A 1 2\n").Faults.empty(), "more than a line takes is a fault");
    Check(!Read("map ws\nleft 0\n").Faults.empty(), "no match without time");
    Check(!Read("map ws\nleft -5\n").Faults.empty() && !Read("map ws\nleft 2000\n").Faults.empty(),
          "a time outside the match is a fault");
    Check(!Read("map ws\nscore A -1\n").Faults.empty() && !Read("map ws\nscore A 3\n").Faults.empty() &&
              !Read("map ab\nscore A 1600\n").Faults.empty(),
          "a score that ends the match is a fault");
    Check(!Read("map ws\nscore A 1\nscore B 1\n").Faults.empty(), "nobody captured last in a tie");
    Check(IsName("ws-late-1") && !IsName("../x") && !IsName(""), "a state's name stays in its folder");
}
}  // namespace

int main()
{
    TestWarsong();
    TestArathi();
    TestEye();
    TestBigMaps();
    TestGhost();
    TestFaults();
    std::printf("bg-start selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
