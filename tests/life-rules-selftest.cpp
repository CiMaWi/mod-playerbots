/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat 2 KD9: how long a target still lives (src/Ai/Base/Value/LifeRules.h): a bot alone, a party against one
// creature and against several (the group's damage counts half), and against a player (a quarter, never halved on
// top). Every case is also run against wrong rules (mutants) and must fail on each. Exit code 1 on a failed check.
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "LifeRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

struct Facts
{
    float health;
    float dps;
    bool againstPlayer;
    bool grouped;
    std::uint32_t creatures;
};

using Rule = std::function<float(Facts const&)>;

float Real(Facts const& f) { return LifeRules::Seconds(f.health, f.dps, f.againstPlayer, f.grouped, f.creatures); }

// Mutants
float MutNeverHalves(Facts const& f)
{
    Facts g = f;
    g.grouped = false;
    return Real(g);
}
float MutHalvesAlone(Facts const& f)
{
    Facts g = f;
    g.grouped = true;
    return Real(g);
}
float MutHalvesAtOne(Facts const& f)
{
    Facts g = f;
    g.creatures = f.creatures + 1;
    return Real(g);
}
float MutHalvesPlayer(Facts const& f)
{
    float const s = Real(f);
    return f.againstPlayer && f.grouped && f.creatures >= 2 ? s * 2.0f : s;
}

struct Case
{
    char const* name;
    Facts facts;
    float seconds;
};

float const INF = std::numeric_limits<float>::infinity();

// 1000 health, 500 damage a second
std::vector<Case> const CASES = {
    {"alone, one creature", {1000.0f, 500.0f, false, false, 1}, 2.0f},
    {"alone, three creatures: no discount", {1000.0f, 500.0f, false, false, 3}, 2.0f},
    {"party, one creature", {1000.0f, 500.0f, false, true, 1}, 2.0f},
    {"party, two creatures: half the damage", {1000.0f, 500.0f, false, true, 2}, 4.0f},
    {"party, five creatures: half, no more", {1000.0f, 500.0f, false, true, 5}, 4.0f},
    {"against a player, alone: a quarter", {1000.0f, 500.0f, true, false, 1}, 8.0f},
    {"against a player, party, several: the quarter only", {1000.0f, 500.0f, true, true, 3}, 8.0f},
    {"no damage estimate: no end", {1000.0f, 0.0f, false, true, 3}, INF},
    {"an estimate below nothing: no end", {1000.0f, -50.0f, false, false, 1}, INF},
    {"no health left", {0.0f, 500.0f, false, false, 1}, 0.0f},
};

int Violations(Rule const& rule, bool print)
{
    int bad = 0;
    for (Case const& c : CASES)
        if (rule(c.facts) != c.seconds)
        {
            ++bad;
            if (print)
                std::cout << "  case: " << c.name << "\n";
        }
    return bad;
}

using LavaRule = std::function<bool(bool, bool, bool, bool)>;

struct LavaCase
{
    char const* name;
    bool onTarget;
    bool player;
    bool cooling;
    bool worth;
    bool useful;
};

std::vector<LavaCase> const LAVA_CASES = {
    {"the shock is on: cast", true, false, false, true, true},
    {"the shock is on a player: cast", true, true, false, true, true},
    {"the shock can come first: wait for it", false, false, false, true, false},
    {"the shock cools: cast", false, false, true, true, true},
    {"too short a life for the shock: cast", false, false, false, false, true},
    {"a player, the shock cools: wait", false, true, true, true, false},
    {"a player, no shock: wait", false, true, false, false, false},
};

int LavaViolations(LavaRule const& rule, bool print)
{
    int bad = 0;
    for (LavaCase const& c : LAVA_CASES)
        if (rule(c.onTarget, c.player, c.cooling, c.worth) != c.useful)
        {
            ++bad;
            if (print)
                std::cout << "  lava case: " << c.name << "\n";
        }
    return bad;
}

// class-combat-3 KE1b: a channelled area spell against the pack's life, by the whole group damage
using ChannelRule = std::function<bool(float, float, float, bool)>;

struct ChannelCase
{
    char const* name;
    float health;
    float dps;
    float channelS;
    bool player;
    bool cast;
};

ChannelCase const CHANNEL_CASES[] = {
    {"the pack outlives half the channel: cast", 500.0f, 100.0f, 8.0f, false, true},
    {"exactly half: cast", 400.0f, 100.0f, 8.0f, false, true},
    {"the pack dies before half: hold", 390.0f, 100.0f, 8.0f, false, false},
    {"no damage estimate: cast", 10.0f, 0.0f, 8.0f, false, true},
    {"no channel: cast", 10.0f, 100.0f, 0.0f, false, true},
    {"a player in the pack: cast", 10.0f, 100.0f, 8.0f, true, true},
};

int ChannelViolations(ChannelRule const& rule)
{
    int bad = 0;
    for (ChannelCase const& c : CHANNEL_CASES)
        bad += rule(c.health, c.dps, c.channelS, c.player) != c.cast;
    return bad;
}
}  // namespace

int main()
{
    Check(Violations(Real, true) == 0, "the rule meets every case");
    Check(Violations(MutNeverHalves, false) > 0, "mutant caught: never halves");
    Check(Violations(MutHalvesAlone, false) > 0, "mutant caught: halves when alone");
    Check(Violations(MutHalvesAtOne, false) > 0, "mutant caught: halves at one creature");
    Check(Violations(MutHalvesPlayer, false) > 0, "mutant caught: halves against a player too");

    Check(LavaViolations(LifeRules::LavaBurstUseful, true) == 0, "lava burst meets every case");
    Check(LavaViolations([](bool on, bool, bool, bool) { return on; }, false) > 0, "mutant caught: only on the shock");
    Check(
        LavaViolations([](bool on, bool player, bool cooling, bool) { return on || (!player && cooling); }, false) > 0,
        "mutant caught: a short life ignored");
    Check(LavaViolations([](bool on, bool, bool cooling, bool worth) { return on || cooling || !worth; }, false) > 0,
          "mutant caught: players as creatures");
    Check(LifeRules::LASTING_SPELL_SECONDS == 6.0f && LifeRules::CURSE_OF_AGONY_SECONDS == 10.0f, "the two needs");

    Check(ChannelViolations(LifeRules::ChannelWorth) == 0, "channel meets every case");
    Check(ChannelViolations([](float, float, float, bool) { return true; }) > 0, "mutant caught: every channel");
    Check(ChannelViolations([](float health, float dps, float channelS, bool player)
                            { return LifeRules::ChannelWorth(health, dps * 0.5f, channelS, player); }) > 0,
          "mutant caught: the pack's damage share");
    Check(ChannelViolations([](float health, float dps, float channelS, bool)
                            { return LifeRules::ChannelWorth(health, dps, channelS, false); }) > 0,
          "mutant caught: players gated");
    Check(ChannelViolations([](float health, float dps, float channelS, bool player)
                            { return LifeRules::ChannelWorth(health, dps, channelS * 2.0f, player); }) > 0,
          "mutant caught: the whole channel asked");

    std::cout << "life-rules selftest: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
