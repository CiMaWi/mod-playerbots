/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the one answer per item (src/Ai/Item/ItemAnswerRules.h, consolidation 4 CN20a): the known
// contradictions of the old rules on units, every kind of claim with its negative control, the split over stacks, and
// over random bags: kept + spare = held, leaving a claim out never raises kept, the order of the claims changes nothing
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "ItemAnswerRules.h"
#include "PortableRandom.h"

using namespace ItemAnswer;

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

using Claims = std::vector<Claimed>;
using Units = std::vector<std::uint32_t>;

Answer Ask(std::uint32_t bags, Claims const& claims, std::uint32_t leaveOut = 0)
{
    Input in;
    in.held.bags = bags;
    in.claims = claims;
    return Decide(in, leaveOut);
}

void CheckKept(std::string const& what, Answer const& answer, std::uint32_t kept, std::uint32_t spare)
{
    Check(answer.kept == kept && answer.spare == spare, what + ": kept " + std::to_string(answer.kept) + ", spare " +
                                                            std::to_string(answer.spare) + ", expected " +
                                                            std::to_string(kept) + " and " + std::to_string(spare));
}

// The contradictions of the old rules that are a matter of units
void CheckContradictions()
{
    // Short was destroyable, enough was priceless
    CheckKept("short of the path's cloth", Ask(12, {{Claim::Path, 20}}), 12, 0);
    CheckKept("enough of the path's cloth", Ask(20, {{Claim::Path, 20}}), 20, 0);
    CheckKept("more than the path's cloth", Ask(200, {{Claim::Path, 20}}), 20, 180);

    // Marked for sale, refused at the vendor: only the plan claims material, any known recipe does not (CN.22)
    CheckKept("material no plan names", Ask(40, {}), 0, 40);
    CheckKept("the same material before the first plan", Ask(50, {{Claim::NoPlanStacks, 40}}), 40, 10);

    // Six soul shards, the rest spare (CN.41)
    CheckKept("soul shards", Ask(26, {{Claim::Reagent, 6}}), 6, 20);

    // Marked for sale, but a quest wants them: one answer holds them for the sale, the listing and the word
    CheckKept("a quest's units", Ask(15, {{Claim::Quest, 10}}), 10, 5);

    // Surplus stock made no room at the hand-in: the stacks beyond the keep are spare
    Answer const water = Ask(60, {{Claim::Provision, 40}});
    CheckKept("water beyond the stock", water, 40, 20);
    Check(KeptOfStacks(water, Units{20, 20, 20}) == Units{20, 20, 0}, "the third stack of water may go");

    // Town run and sale order inputs were ordinary goods outside the listing
    CheckKept("the town run's and a sale order's units", Ask(50, {{Claim::TownRun, 15}, {Claim::SaleInput, 10}}), 25,
              25);
}

void CheckCombined()
{
    // Used up for different ends: add up (CN.21). The old vendor sale kept the larger, 60
    CheckKept("60 for a quest and 40 for the path", Ask(120, {{Claim::Quest, 60}, {Claim::Path, 40}}), 100, 20);
    // A stock with two uses counts once
    CheckKept("meat for the pet and the bot", Ask(100, {{Claim::PetFood, 40}, {Claim::Provision, 30}}), 40, 60);
    CheckKept("a piece to wear now and later", Ask(2, {{Claim::Gear, 1}, {Claim::GearLater, 1}}), 1, 1);
    // What is used up is gone from the stock
    CheckKept("meat for a quest and the pet", Ask(100, {{Claim::Quest, 10}, {Claim::PetFood, 40}}), 50, 50);
    CheckKept("a quest before the first plan", Ask(100, {{Claim::Quest, 10}, {Claim::NoPlanStacks, 40}}), 50, 50);
    // Two claims of one kind
    CheckKept("two quests as two claims", Ask(30, {{Claim::Quest, 10}, {Claim::Quest, 5}}), 15, 15);

    Input all;
    all.held = {.bags = 10, .bank = 20, .mail = 5};
    all.extra = 7;
    Claims const claims{{Claim::Path, 40}};
    all.claims = claims;
    CheckKept("bags, bank, mail and loot count as held", Decide(all), 40, 2);

    // Claims far above the holding
    std::uint32_t const every = UINT32_MAX;
    CheckKept("every token and a quest's",
              Ask(30, {{Claim::Quest, every}, {Claim::Path, every}, {Claim::Token, every}}), 30, 0);
    CheckKept("nothing held", Ask(0, {{Claim::Quest, 5}, {Claim::Ammo, 200}}), 0, 0);
}

void CheckParts()
{
    // Too few for all: served in the order of the kinds, the held ones share what is left
    Answer const answer = Ask(50, {{Claim::Provision, 20},
                                   {Claim::PetFood, 5},
                                   {Claim::Path, 30, 7, 0, 75},
                                   {Claim::Quest, 12},
                                   {Claim::Ammo, 0}});
    Check(answer.parts ==
              Claims{{Claim::Quest, 12}, {Claim::Path, 30, 7, 0, 75}, {Claim::Provision, 8}, {Claim::PetFood, 5}},
          "the parts: the quest first, then the path with its worth and due skill, the stocks share the last 8");
    CheckKept("the parts' units", answer, 50, 0);

    Check(Ask(5, {{Claim::Path, 9}, {Claim::Quest, 5}}).parts == Claims{{Claim::Quest, 5}, {Claim::Path, 0}},
          "a claim that got nothing stays named");
    Check(Ask(5, {{Claim::Quest, 4, 10}, {Claim::Quest, 4, 90}}).parts ==
              Claims{{Claim::Quest, 4, 90}, {Claim::Quest, 1, 10}},
          "of two claims of a kind the dearer is served first");
}

void CheckStacks()
{
    Answer const answer = Ask(50, {{Claim::Path, 25}});
    Check(KeptOfStacks(answer, Units{20, 20, 10}) == Units{20, 5, 0}, "25 kept units: a whole stack, 5 of the next");
    Check(KeptOfStacks(answer, Units{20}) == Units{20}, "only the stacks asked about");
    Check(KeptOfStacks(answer, Units{}).empty(), "no stacks");
}

// Every kind keeps its units; without it (not claimed, or left out by the mask) they are spare; another kind's mask
// changes nothing. Beside a quest's and a stock's claim it counts as its sort says
void CheckEveryKind()
{
    struct Kind
    {
        Claim claim;
        char const* name;
        bool usedUp;
    };
    Kind const kinds[] = {
        {Claim::Quest, "quest", true},
        {Claim::Path, "path", true},
        {Claim::SaleCraft, "sale craft", true},
        {Claim::SaleInput, "sale input", true},
        {Claim::TownRun, "town run", true},
        {Claim::Provision, "provision", false},
        {Claim::Ammo, "ammunition", false},
        {Claim::Reagent, "reagent", false},
        {Claim::PetFood, "pet food", false},
        {Claim::Potion, "potion", false},
        {Claim::Gear, "gear", false},
        {Claim::GearLater, "gear for later", false},
        {Claim::RecipeLater, "recipe for later", false},
        {Claim::WeaponToLearn, "weapon to learn", false},
        {Claim::Socket, "socket", false},
        {Claim::Glyph, "glyph", false},
        {Claim::Token, "token", false},
        {Claim::NoPlanStacks, "no plan stacks", false},
    };
    Check(std::size(kinds) == CLAIM_KINDS, "every kind of claim has its case");

    for (Kind const& kind : kinds)
    {
        std::string const name = kind.name;
        Claims const own{{kind.claim, 7}};
        CheckKept(name, Ask(10, own), 7, 3);
        CheckKept(name + " left out", Ask(10, own, MaskOf(kind.claim)), 0, 10);
        CheckKept(name + ", all others left out", Ask(10, own, ~MaskOf(kind.claim)), 7, 3);

        // 5 units for a quest and a stock of 4 beside it
        Claims const mixed{{Claim::Quest, 5}, {Claim::Ammo, 4}, {kind.claim, 7}};
        CheckKept(name + " beside a quest and a stock", Ask(30, mixed), kind.usedUp ? 16 : 12, kind.usedUp ? 14 : 18);
    }
}

void CheckRandom()
{
    constexpr int ROUNDS = 20000;
    std::mt19937 random(20);
    auto const upTo = [&random](std::uint32_t most)
    { return std::uniform_int_distribution<std::uint32_t>(0, most)(random); };

    int sums = 0, raised = 0, robbed = 0, order = 0, short_ = 0, split = 0, some = 0;
    for (int round = 0; round < ROUNDS; ++round)
    {
        Claims claims(upTo(8));
        for (Claimed& claim : claims)
            claim = {static_cast<Claim>(upTo(CLAIM_KINDS - 1)), upTo(60), upTo(3), static_cast<std::uint8_t>(upTo(2)),
                     static_cast<std::uint16_t>(upTo(2))};
        Units stacks(upTo(6));
        for (std::uint32_t& stack : stacks)
            stack = 1 + upTo(19);

        Input in;
        in.held.bags = std::accumulate(stacks.begin(), stacks.end(), 0u);
        in.held.bank = upTo(1) * upTo(60);
        in.held.mail = upTo(1) * upTo(20);
        in.extra = upTo(1) * upTo(20);
        in.claims = claims;
        std::uint32_t const total = in.held.bags + in.held.bank + in.held.mail + in.extra;
        Answer const answer = Decide(in);
        some += answer.kept && answer.spare ? 1 : 0;

        sums += answer.kept + answer.spare == total && answer.kept <= total ? 0 : 1;

        // No claim is short while units are spare, and none gets more than it asked for
        std::uint64_t got = 0, asked = 0;
        for (Claimed const& part : answer.parts)
            got += part.units;
        for (Claimed const& claim : claims)
            asked += claim.units;
        short_ += got > asked || (answer.spare && got < asked) ? 1 : 0;

        for (std::uint32_t kind = 0; kind < CLAIM_KINDS; ++kind)
        {
            Claim const left = static_cast<Claim>(kind);
            Answer const without = Decide(in, MaskOf(left));
            raised += without.kept > answer.kept ? 1 : 0;
            Claims others;
            std::copy_if(answer.parts.begin(), answer.parts.end(), std::back_inserter(others),
                         [left](Claimed const& part) { return part.why != left; });
            bool same = others.size() == without.parts.size();
            for (std::size_t i = 0; same && i < others.size(); ++i)
                same = others[i].why == without.parts[i].why && others[i].units <= without.parts[i].units;
            robbed += same ? 0 : 1;
        }
        // One claim alone taken away, where a kind has several
        for (std::size_t i = 0; i < claims.size(); ++i)
        {
            Claims fewer = claims;
            fewer.erase(fewer.begin() + static_cast<std::ptrdiff_t>(i));
            Input less = in;
            less.claims = fewer;
            raised += Decide(less).kept > answer.kept ? 1 : 0;
        }

        Claims shuffled = claims;
        PortableRandom::Shuffle(shuffled.begin(), shuffled.end(), random);
        Input other = in;
        other.claims = shuffled;
        Answer const again = Decide(other);
        order += again.kept == answer.kept && again.spare == answer.spare && again.parts == answer.parts ? 0 : 1;

        // The bags' stacks hold the kept units as far as they reach, no stack before the one ahead of it is full
        Units const kept = KeptOfStacks(answer, stacks);
        bool ok = kept.size() == stacks.size() &&
                  std::accumulate(kept.begin(), kept.end(), 0u) == std::min(answer.kept, in.held.bags);
        for (std::size_t i = 0; ok && i < stacks.size(); ++i)
            ok = kept[i] <= stacks[i] && (!i || !kept[i] || kept[i - 1] == stacks[i - 1]);
        split += ok ? 0 : 1;
    }
    auto const none = [](int count, std::string const& what)
    { Check(count == 0, "random bags: " + what + " (" + std::to_string(count) + " broke it)"); };
    none(sums, "kept + spare = held");
    none(short_, "no claim is short while units are spare");
    none(raised, "a claim less never raises kept");
    none(robbed, "a claim left out never takes units from another");
    none(order, "the order of the claims changes nothing");
    none(split, "the first stacks hold the kept units");
    Check(some > ROUNDS / 10, "random bags: enough of them split into kept and spare, " + std::to_string(some));
}
}  // namespace

int main()
{
    CheckContradictions();
    CheckCombined();
    CheckParts();
    CheckStacks();
    CheckEveryKind();
    CheckRandom();
    std::cout << "item-answer: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
