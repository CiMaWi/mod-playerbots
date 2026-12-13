/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the party's fight strength against an elite quest's target (groups-guilds WS3a,
// EliteQuestRules.h). The invariants, on planted cases and random parties (the seed is printed; argv[1] replays it):
//  - a lone bot's strength is awareness's own take: its worth at its health less the reserve;
//  - the reserve is kept once: the party's strength is the least of the members' views, each with that member kept
//    and the others whole;
//  - strength sums are monotonic: a member more or a member's health more never lowers it;
//  - a lone bot above the target holds, one below it lacks slots; missing slots are > 0 exactly when the party does
//    not hold and newcomers within the cap make it hold;
//  - no party holds without members, and a target beyond a full party gets no slots.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Ai/Awareness tests/elite-quest-selftest.cpp

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "EliteQuestRules.h"

using namespace Planner::EliteQuest;
using AwarenessRules::Rank;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261213;
constexpr int RANDOM_PARTIES = 2000;
constexpr std::size_t CAP = 4;  // WS.3
constexpr std::uint8_t LEVEL = 20;
constexpr std::uint32_t START = 200;  // the login prior in hundredths

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

std::uint8_t RankOf(Rank rank) { return static_cast<std::uint8_t>(rank); }

Party Of(std::vector<Fighter> const& members) { return FightStrength(members); }

// The least view straight from the definition: each member at its health less the reserve, the others whole
std::uint32_t LeastView(std::vector<Fighter> const& members)
{
    std::uint8_t level = members.front().level;
    for (Fighter const& member : members)
        level = std::min(level, member.level);
    std::uint32_t least = UINT32_MAX;
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        std::uint32_t view = 0;
        for (std::size_t j = 0; j < members.size(); ++j)
        {
            Fighter const& m = members[j];
            double const share = static_cast<double>(m.healthPct) / 100.0 - (i == j ? AwarenessRules::RESERVE : 0.0);
            view += AwarenessRules::StrengthByShare(WorthOf(m), m.level - level, share);
        }
        least = std::min(least, view);
    }
    return least;
}

void Planted()
{
    // A lone bot at the login prior and full health: 2.0 kept to two thirds of its health
    Party const lone = Of({{START, 100, LEVEL}});
    Check(lone.size == 1 && lone.Ours() == AwarenessRules::StrengthKept(2.0, 0, 100.0f, AwarenessRules::RESERVE),
          "planted: a lone bot's strength is awareness's take, its reserve kept");
    Check(Of({{0, 100, LEVEL}}).Ours() == lone.Ours(), "planted: an unknown worth reads the login prior");

    Foe const normal{LEVEL, RankOf(Rank::Normal)};
    Foe const elite{static_cast<std::uint8_t>(LEVEL + 2), RankOf(Rank::Elite)};
    Check(Holds(lone, normal) && MissingSlots(lone, normal, CAP) == 0,
          "planted: a lone bot above its target holds, no slots");
    std::uint32_t const loneSlots = MissingSlots(lone, elite, CAP);
    Check(!Holds(lone, elite) && loneSlots == 1,
          "planted: a lone bot below an elite two levels up lacks 1 slot, got " + std::to_string(loneSlots));
    Check(Holds(WithNewcomers(lone, loneSlots), elite), "planted: with its newcomer it holds");

    Party const pair = Of({{START, 100, LEVEL}, {START, 100, LEVEL}});
    Check(Holds(pair, elite) && MissingSlots(pair, elite, CAP) == 0, "planted: a pair holds against that elite");
    Foe const higher{static_cast<std::uint8_t>(LEVEL + 6), RankOf(Rank::Elite)};
    Check(!Holds(pair, higher) && MissingSlots(pair, higher, CAP) == 1,
          "planted: a pair below an elite six levels up lacks 1 slot");

    Foe const boss{LEVEL, RankOf(Rank::Boss)};
    Party const full = Of({{START, 100, LEVEL}, {START, 100, LEVEL}, {START, 100, LEVEL}, {START, 100, LEVEL}});
    Check(!Holds(full, boss) && MissingSlots(pair, boss, CAP) == 0 && MissingSlots(full, boss, CAP) == 0,
          "planted: a boss beyond a full party gets no slots");

    Check(!Holds(Party{}, normal) && MissingSlots(Party{}, normal, CAP) == 0,
          "planted: no party, nothing holds and no slots");

    Check(Stronger(elite, normal) && Stronger(Foe{LEVEL, RankOf(Rank::Elite)}, Foe{LEVEL, RankOf(Rank::Normal)}) &&
              Stronger(Foe{static_cast<std::uint8_t>(LEVEL + 1), 0}, Foe{LEVEL, 0}) &&
              !Stronger(Foe{LEVEL, 0}, Foe{LEVEL, 0}),
          "planted: an elite above a normal of its level, a higher level above a lower");

    // A bot below the reserve's share of its health keeps nothing for a fight
    Party const hurt = Of({{START, 30, LEVEL}});
    Check(hurt.Ours() < lone.Ours() && !Holds(hurt, normal), "planted: a bot at 30 % health does not hold a normal");
}

// A quest's target and whether a party may list it: the gathered foe, else the quest's level and elite flag; no
// dungeon, raid, PvP or dungeon-ended quest whatever the strength
void Quests()
{
    using Planner::QuestFlag::DUNGEON;
    using Planner::QuestFlag::DUNGEON_ENDER;
    using Planner::QuestFlag::ELITE;
    Planner::QuestRecord quest;
    quest.level = LEVEL;
    quest.flags = ELITE;
    Foe const plain = FoeOf(quest);
    quest.level = -1;
    quest.minLevel = LEVEL + 2;
    Foe const scaling = FoeOf(quest);
    quest.foeLevel = LEVEL;
    quest.foeRank = RankOf(Rank::Normal);
    Foe const gathered = FoeOf(quest);
    Check(plain.level == LEVEL && plain.rank == RankOf(Rank::Elite) && scaling.level == LEVEL + 2 &&
              gathered.level == LEVEL && gathered.rank == RankOf(Rank::Normal),
          "quests: the gathered foe, else the quest's level (its minimum when it scales) at elite for an elite quest");
    Party const lone = Of({{START, 100, LEVEL}});
    Check(Allows(quest, lone) && !Allows(quest, Party{}), "quests: a lone bot may list an elite quest of a normal foe");
    quest.flags = ELITE | DUNGEON;
    bool const dungeon = Allows(quest, lone);
    quest.flags = ELITE | DUNGEON_ENDER;
    Check(!dungeon && !Allows(quest, lone), "quests: never a dungeon quest or one ended inside a dungeon");
}

void Random(std::uint32_t seed)
{
    std::mt19937 gen(seed);
    auto pick = [&gen](int low, int high) { return std::uniform_int_distribution<int>(low, high)(gen); };
    int monotonic = 0;
    int reserveOnce = 0;
    int slotsExact = 0;
    std::string firstFail;
    for (int round = 0; round < RANDOM_PARTIES; ++round)
    {
        std::vector<Fighter> members;
        int const size = pick(1, static_cast<int>(CAP) - 1);
        std::uint8_t const base = static_cast<std::uint8_t>(pick(5, 75));
        for (int i = 0; i < size; ++i)
            members.push_back({static_cast<std::uint32_t>(pick(125, 400)), static_cast<std::uint8_t>(pick(1, 100)),
                               static_cast<std::uint8_t>(base + pick(0, 4))});
        Party const party = Of(members);
        bool ok = party.Ours() == LeastView(members);
        reserveOnce += ok ? 0 : 1;

        std::vector<Fighter> more = members;
        more.push_back({static_cast<std::uint32_t>(pick(125, 400)), static_cast<std::uint8_t>(pick(1, 100)),
                        static_cast<std::uint8_t>(base + pick(0, 4))});
        std::vector<Fighter> healthier = members;
        Fighter& one = healthier[static_cast<std::size_t>(pick(0, size - 1))];
        one.healthPct = static_cast<std::uint8_t>(std::min(100, one.healthPct + pick(1, 50)));
        // Compared at the same level: a member below the lowest moves the frame, so read both at the larger party's
        bool const sameFrame = Of(more).level == party.level;
        bool const grows = (!sameFrame || Of(more).Ours() >= party.Ours()) && Of(healthier).Ours() >= party.Ours();
        monotonic += grows ? 0 : 1;
        ok = ok && grows;

        Foe const foe{static_cast<std::uint8_t>(base + pick(-3, 8)),
                      static_cast<std::uint8_t>(pick(0, static_cast<int>(Rank::Count) - 1))};
        std::uint32_t const slots = MissingSlots(party, foe, CAP);
        bool exact = false;
        if (slots)
            exact = !Holds(party, foe) && Holds(WithNewcomers(party, slots), foe) &&
                    (slots == 1 || !Holds(WithNewcomers(party, slots - 1), foe)) && party.size + slots <= CAP;
        else
            exact =
                Holds(party, foe) || !Holds(WithNewcomers(party, static_cast<std::uint32_t>(CAP - party.size)), foe);
        slotsExact += exact ? 0 : 1;
        ok = ok && exact;
        if (!ok && firstFail.empty())
            firstFail =
                "round " + std::to_string(round) + " size " + std::to_string(size) + " level " + std::to_string(base);
    }
    Check(reserveOnce == 0, "random: the reserve is kept once (the least view), " + std::to_string(reserveOnce) +
                                " parties off" + (firstFail.empty() ? "" : "; first: " + firstFail));
    Check(monotonic == 0,
          "random: a member or health more never lowers the strength, " + std::to_string(monotonic) + " parties off");
    Check(slotsExact == 0, "random: missing slots are > 0 exactly when newcomers make it hold, " +
                               std::to_string(slotsExact) + " parties off");
    std::printf("elite-quest: seed %u, %d random parties\n", seed, RANDOM_PARTIES);
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    Planted();
    Quests();
    Random(seed);
    std::printf("elite-quest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
