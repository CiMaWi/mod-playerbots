/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Who is in the bot's fight and why (FightListRules.h, open-world fights VW5). Build and run from the module root:
//   clang++ -std=c++20 -Wall -Wextra -Werror -I src/Ai/Base/Value tests/fight-list-rules-selftest.cpp
#include <cstdio>

#include "FightListRules.h"

using namespace FightListRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAILED: %s\n", what);
}

constexpr std::uint64_t BOT = 1;
constexpr std::uint64_t PET = 2;
constexpr std::uint64_t MATE = 3;
constexpr std::uint64_t OTHER_MATE = 4;
constexpr std::uint64_t STRANGER = 9;

OurSide const SIDE{BOT, PET, {MATE, OTHER_MATE}};
OurSide const ALONE{BOT, 0, {}};

Facts Present()
{
    Facts facts;
    facts.present = true;
    return facts;
}

std::uint8_t Fighting(std::uint64_t whom, OurSide const& side)
{
    Facts facts = Present();
    facts.fightsWhom = whom;
    return WhyOf(facts, side);
}

void TestEachBit()
{
    Facts reference = Present();
    reference.reference = true;
    Check(WhyOf(reference, SIDE) == WHY_REF, "a PvP reference alone");
    Check(Fighting(BOT, SIDE) == WHY_ON_BOT, "it fights the bot");
    Check(Fighting(PET, SIDE) == WHY_ON_BOT, "it fights the bot's pet");
    Check(Fighting(MATE, SIDE) == WHY_ON_MATE && Fighting(OTHER_MATE, SIDE) == WHY_ON_MATE, "it fights a member");
    Check(Fighting(STRANGER, SIDE) == 0 && Fighting(MATE, ALONE) == 0, "it fights somebody else");
    Check(Fighting(0, ALONE) == 0, "it fights nobody, and the bot has no pet (0 is no match)");
    Facts own = Present();
    own.ownTarget = true;
    Check(WhyOf(own, SIDE) == WHY_MINE, "the bot's target");
    Facts duel = Present();
    duel.duelOpponent = true;
    Check(WhyOf(duel, ALONE) == WHY_MINE && Admits(duel, WHY_MINE, true), "a duel opponent before the first blow");
    Facts attacker = Present();
    attacker.attacker = true;
    Check(WhyOf(attacker, SIDE) == WHY_THREAT, "on attackers");
    own.reference = true;
    own.fightsWhom = BOT;
    Check(WhyOf(own, SIDE) == (WHY_REF | WHY_ON_BOT | WHY_MINE), "three at once");
}

void TestAdmission()
{
    // Both bystanders (VW2): in no fight, or fighting a creature with the bot selected (FightsWhom says the creature)
    Check(!Admits(Present(), Fighting(0, SIDE), true), "a bystander is not in the fight");
    Check(!Admits(Present(), Fighting(STRANGER, SIDE), true), "a bystander busy with a creature is not either");
    Facts hidden;
    hidden.reference = true;
    hidden.fightsWhom = BOT;
    Check(!Admits(hidden, WhyOf(hidden, SIDE), true), "an enemy that hides leaves the open world's list");
    hidden.attacker = true;
    Check(Admits(hidden, WhyOf(hidden, SIDE), false), "elsewhere the list is attackers as it stands");
    Facts reference = Present();
    reference.reference = true;
    Check(!Admits(reference, WHY_REF, false), "elsewhere a reference alone adds nobody");
    for (std::uint8_t why = 0; why < 32; ++why)
    {
        Check(Admits(Present(), why, true) == (why != 0), "open world: any reason admits");
        Check(Admits(Present(), why, false) == ((why & WHY_THREAT) != 0), "elsewhere: attackers alone admit");
    }
}

void TestViews()
{
    // Twelve creatures, a player and its pet among them
    List list;
    for (std::uint64_t i = 0; i < 12; ++i)
        list.push_back({100 + i, 30.0f - static_cast<float>(i), UnitKind::Creature, WHY_THREAT});
    list.push_back({201, 25.5f, UnitKind::Pet, WHY_ON_BOT});
    list.push_back({200, 12.0f, UnitKind::Player, WHY_REF});
    Order(list);
    bool ordered = true;
    for (std::size_t i = 1; i < list.size(); ++i)
        ordered = ordered && list[i - 1].yards <= list[i].yards;
    Check(ordered && list.size() == 14 && list[0].guid == 200, "nearest first, all of a raid's attackers listed");
    Check(TacticView(list, 8) == std::vector<std::uint64_t>{200, 201}, "the tactics see the players and pets alone");

    List crowd;
    for (std::uint64_t i = 0; i < 12; ++i)
        crowd.push_back({20 - i, 5.0f, i % 2 ? UnitKind::Player : UnitKind::Pet, WHY_REF});
    Order(crowd);
    std::vector<std::uint64_t> const view = TacticView(crowd, 8);
    Check(view.size() == 8 && view.front() == 9 && view.back() == 16, "the cap keeps the nearest; a tie goes by guid");
    Check(TacticView(List{}, 8).empty(), "an empty list gives an empty view");

    Check(Fights({1, 5.0f, UnitKind::Player, WHY_ON_BOT}) && Fights({1, 5.0f, UnitKind::Pet, WHY_ON_MATE}) &&
              Fights({1, 5.0f, UnitKind::Player, WHY_REF | WHY_MINE}),
          "a second enemy is one who fights the bot or its group");
    Check(!Fights({1, 5.0f, UnitKind::Player, WHY_MINE}), "the bot's own pick alone does not fight");
    Check(!Fights({1, 5.0f, UnitKind::Player, WHY_REF | WHY_THREAT}), "one on the attackers is there already");
    Check(!Fights({1, 5.0f, UnitKind::Creature, WHY_ON_BOT}), "creatures come from the attackers");

    Check(CountsWithoutSwing(UnitKind::Player, true, false) && CountsWithoutSwing(UnitKind::Pet, true, false),
          "a caster on the bot counts as an attacker");
    Check(!CountsWithoutSwing(UnitKind::Player, true, true), "one that swings at the bot is counted by the core");
    Check(!CountsWithoutSwing(UnitKind::Player, false, false), "one on the bot's pet or a member does not count");
    Check(!CountsWithoutSwing(UnitKind::Creature, true, false), "creatures count by their swings");
}

void TestWords()
{
    bool same = true;
    for (std::uint8_t why = 1; why < 32; ++why)
        same = same && WhyFrom(WhyText(why)) == why;
    Check(same, "every mask reads back from its text");
    Check(WhyText(WHY_REF | WHY_ON_BOT) == "ref+onbot" && WhyText(0) == "-", "the words");
    Check(!WhyFrom("onbots") && !WhyFrom("ref+x") && !WhyFrom(""), "an unknown word is 0");
}
}  // namespace

int main()
{
    TestEachBit();
    TestAdmission();
    TestViews();
    TestWords();
    std::printf("fight-list-rules-selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
