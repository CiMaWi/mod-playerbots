/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the room before a hand-in (src/Ai/World/Rpg/HandInRoomRules.h, questing WQ43): the slots a
// reward takes, and over generated bags the invariant: afterwards the free slots cover the need, or nothing is
// destroyed when the stacks that may go cannot cover it; no kept stack is chosen; the cheapest go first; nothing is
// destroyed when room suffices. Since planner PN49 the kept stock (ItemWorthRules.h, KeptUnits and TakeKeptStack, the
// marking the loot's space destroy reads too) is a kept stack: water within the stock target stays, cheap as it is.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "HandInRoomRules.h"
#include "ItemWorthRules.h"

namespace Room = Planner::HandInRoom;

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

void CheckSlots()
{
    Check(Room::SlotsFor(1, 1, 0) == 1, "an unstackable reward takes a slot");
    Check(Room::SlotsFor(1, 1, 3) == 1, "an unstackable reward takes a slot though the bot carries the item");
    Check(Room::SlotsFor(5, 20, 0) == 1, "five units of a 20-stack take one slot");
    Check(Room::SlotsFor(5, 20, 7) == 0, "five units go onto a carried stack of 7 of 20");
    Check(Room::SlotsFor(5, 20, 17) == 1, "five units overflow a carried stack of 17 of 20 into one slot");
    Check(Room::SlotsFor(5, 20, 20) == 1, "a full carried stack holds none");
    Check(Room::SlotsFor(45, 20, 0) == 3, "45 units of a 20-stack take three slots");
    Check(Room::SlotsFor(0, 20, 0) == 0, "no units take no slot");
    Check(Room::SlotsFor(2, 0, 0) == 2, "a stack size of 0 counts as 1");
    Check(Room::SlotsShort(2, 0) == 2 && Room::SlotsShort(2, 1) == 1 && Room::SlotsShort(2, 2) == 0 &&
              Room::SlotsShort(1, 5) == 0,
          "the slots short are those the free slots do not cover");
}

void CheckExamples()
{
    std::vector<Room::Stack> const bags = {{28, false}, {500, false}, {0, true}, {10, false}, {10, false}};
    Check(Room::Victims(bags, 0).empty(), "nothing short: nothing destroyed");
    std::vector<std::size_t> const one = Room::Victims(bags, 1);
    Check(one == std::vector<std::size_t>{3}, "one short: the cheapest stack, of equal ones the earlier");
    std::vector<std::size_t> const three = Room::Victims(bags, 3);
    Check(three == std::vector<std::size_t>{3, 4, 0}, "three short: the three cheapest, cheapest first");
    Check(Room::Victims(bags, 5).empty(), "more short than stacks that may go: nothing destroyed");
    std::vector<Room::Stack> const kept = {{0, true}, {0, true}};
    Check(Room::Victims(kept, 1).empty(), "kept stacks only: nothing destroyed (mutant: kept ignored)");
}

// The kept stock at a hand-in (planner PN49): the bags in their order, each stack kept when the room's own rule keeps
// it or the kept units not yet met reach into it (ItemUse::KeptStacks on the game side)
void CheckKeptStock()
{
    WorldTravel::KeptStockFacts water;
    water.Provision = true;
    struct Slot
    {
        bool water;
        std::uint32_t count;
        std::uint64_t value;  // sell price times count: water sells 1 c each
    };
    auto const mark = [&water](std::vector<Slot> const& slots, std::uint32_t stockKeep)
    {
        std::uint32_t held = 0;
        for (Slot const& slot : slots)
            held += slot.water ? slot.count : 0;
        std::uint32_t left = WorldTravel::KeptUnits(water, stockKeep, held);
        std::vector<Room::Stack> stacks;
        for (Slot const& slot : slots)
            stacks.push_back({slot.value, slot.water && WorldTravel::TakeKeptStack(left, slot.count)});
        return stacks;
    };

    // The live case hand-in-keeps-water: 2 water (2 c) within a stock of 40, one Okra (6 c), the rest kept
    std::vector<Room::Stack> const live = mark({{true, 2, 2}, {false, 1, 6}}, 40);
    Check(Room::Victims(live, 1) == std::vector<std::size_t>{1},
          "kept stock: the junk goes, not the cheaper water within the stock (mutant: kept stock ignored)");
    Check(Room::Victims(mark({{true, 2, 2}}, 40), 1).empty(),
          "kept stock: water within the stock alone frees nothing, the hand-in ends as for other kept stacks");
    // 55 water against a stock of 40: the stacks the 40 reach into stay, the third (15 c) goes before the junk
    std::vector<Room::Stack> const surplus = mark({{true, 20, 20}, {true, 20, 20}, {true, 15, 15}, {false, 1, 30}}, 40);
    Check(Room::Victims(surplus, 1) == std::vector<std::size_t>{2}, "kept stock: the water beyond the stock may go");
    Check(Room::Victims(surplus, 2) == std::vector<std::size_t>{2, 3}, "kept stock: then the junk, never the stock");
    Check(Room::Victims(mark({{true, 20, 20}, {true, 20, 20}, {false, 1, 30}}, 30), 1) == std::vector<std::size_t>{2},
          "kept stock: a stack the kept units reach into stays whole");
}

// What a hand-in may destroy, by what each stack is (ItemWorthRules.h, StaysInBags and StaysAtHandIn; the game side is
// RoomCandidates.cpp): the reward takes the slot of junk, never of an upgrade, however little a vendor pays for it
void CheckWhatStays()
{
    using WorldTravel::RoomFacts;
    using WorldTravel::SpaceCandidate;
    using WorldTravel::StaysAtHandIn;
    using WorldTravel::StaysInBags;
    RoomFacts sold;
    sold.Usable = true;
    sold.VendorPrice = true;
    auto const with = [&sold](bool RoomFacts::*fact)
    {
        RoomFacts facts = sold;
        facts.*fact = true;
        return facts;
    };
    Check(!StaysInBags(sold), "a thing a vendor buys may go");
    Check(StaysInBags(with(&RoomFacts::OwnedQuestItem)), "an owned quest item stays");
    Check(!StaysInBags(with(&RoomFacts::QuestItem)), "a quest item the bot does not own may go");
    Check(StaysInBags(with(&RoomFacts::Tool)), "a profession's tool stays");
    Check(StaysInBags(with(&RoomFacts::Bag)), "a bag stays");
    Check(StaysInBags(with(&RoomFacts::Key)), "a key stays");
    Check(StaysInBags(with(&RoomFacts::Hearthstone)), "the hearthstone stays");
    Check(StaysInBags(with(&RoomFacts::Charter)), "a guild charter stays");
    Check(StaysInBags(with(&RoomFacts::Conjured)), "a conjured thing the bot uses stays");
    RoomFacts priceless = sold;
    priceless.VendorPrice = false;
    Check(StaysInBags(priceless), "a thing no vendor buys stays");
    priceless.QuestItem = true;
    Check(!StaysInBags(priceless), "an unowned quest item without a price may go");
    RoomFacts conjured;
    conjured.Conjured = true;
    Check(!StaysInBags(conjured), "a conjured thing the bot cannot use may go, though no vendor buys it");

    // An upgrade a vendor pays 10 c for, gear for a later level worth 300, grey junk worth 500, in this order
    SpaceCandidate const upgrade{WorldTravel::WORTH_PRICELESS, false, false};
    SpaceCandidate const later{300, false, true};
    SpaceCandidate const junk{500, false, false};
    std::vector<Room::Stack> stacks;
    for (SpaceCandidate const& candidate : {upgrade, later, junk})
        stacks.push_back({candidate.Worth, StaysAtHandIn(candidate)});
    Check(Room::Victims(stacks, 1) == std::vector<std::size_t>{2}, "the junk goes, not the upgrade or the later gear");
    Check(Room::Victims(stacks, 2).empty(), "an upgrade and later gear alone make no room");
    Check(StaysAtHandIn({0, true, false}), "a protected stack stays at a hand-in too");
}

// The invariant over generated bags
void CheckGenerated()
{
    std::mt19937 rng(43);
    int bad = 0;
    for (int round = 0; round < 20000; ++round)
    {
        std::size_t const n = rng() % 40;
        std::vector<Room::Stack> bags(n);
        std::size_t mayGo = 0;
        for (Room::Stack& stack : bags)
        {
            stack.value = rng() % 6 == 0 ? 0 : rng() % 1000;
            stack.kept = rng() % 4 == 0;
            mayGo += stack.kept ? 0 : 1;
        }
        std::uint32_t const needed = rng() % 6;
        std::uint32_t const free = rng() % 4;
        std::uint32_t const slotsShort = Room::SlotsShort(needed, free);
        std::vector<std::size_t> const victims = Room::Victims(bags, slotsShort);
        bool ok = true;
        if (!slotsShort)
            ok = victims.empty();
        else if (mayGo < slotsShort)
            ok = victims.empty();
        else
            ok = victims.size() == slotsShort && free + victims.size() >= needed;
        std::vector<bool> chosen(n, false);
        for (std::size_t i = 0; i < victims.size(); ++i)
        {
            ok = ok && victims[i] < n && !bags[victims[i]].kept && !chosen[victims[i]];
            if (victims[i] < n)
                chosen[victims[i]] = true;
            ok = ok && (i == 0 || bags[victims[i - 1]].value <= bags[victims[i]].value);
        }
        if (!victims.empty())
        {
            std::uint64_t const dearest = bags[victims.back()].value;
            for (std::size_t i = 0; i < n; ++i)
                ok = ok && (chosen[i] || bags[i].kept || bags[i].value >= dearest);
        }
        bad += ok ? 0 : 1;
    }
    Check(bad == 0,
          "generated bags: the victims cover the need or are none when they cannot, no kept stack, the "
          "cheapest first, none when room suffices (" +
              std::to_string(bad) + " of 20000 broke it)");
}
}  // namespace

int main()
{
    CheckSlots();
    CheckExamples();
    CheckKeptStock();
    CheckWhatStays();
    CheckGenerated();
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
