/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the room before a hand-in (src/Ai/World/Rpg/HandInRoomRules.h, questing WQ43): the slots a
// reward takes, and over bags of what the item answer says of each stack (ItemAnswerRules.h) what the hand-in gives up:
// as many stacks as slots are short or none, the cheapest first, never one loot could not push out too (CN.39).
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "HandInRoomRules.h"
#include "ItemAnswerRules.h"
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

// One item in the bags: its stacks and what the answer knows of it
struct Thing
{
    std::vector<std::uint32_t> stacks{};
    std::vector<ItemAnswer::Claimed> claims{};
    std::uint32_t vendor = 0;
    bool untouchable = false;
};

using Candidates = std::vector<WorldTravel::SpaceCandidate>;
using Victims = std::vector<std::size_t>;

// The bags as RoomCandidates.cpp weighs a persistent bot's
Candidates BagsOf(std::vector<Thing> const& things)
{
    Candidates bags;
    for (Thing const& thing : things)
    {
        ItemAnswer::Input in;
        for (std::uint32_t const stack : thing.stacks)
            in.held.bags += stack;
        in.claims = thing.claims;
        in.offers[0] = {ItemAnswer::Outlet::Vendor, thing.vendor};
        in.room.untouchable = thing.untouchable;
        for (ItemAnswer::SlotWorth const& slot : ItemAnswer::WorthOfSlots(ItemAnswer::Decide(in), thing.stacks))
            bags.push_back({slot.untouchable ? 0 : static_cast<std::uint32_t>(slot.copper), slot.untouchable});
    }
    return bags;
}

// As MakeRoomForHandIn picks
Victims Given(Candidates const& bags, std::uint32_t slotsShort)
{
    std::vector<ItemAnswer::SlotWorth> stacks;
    for (WorldTravel::SpaceCandidate const& candidate : bags)
        stacks.push_back({.copper = candidate.Worth, .untouchable = WorldTravel::Stays(candidate)});
    return ItemAnswer::SlotsToGive(stacks, slotsShort);
}

void CheckWhatGoes()
{
    using ItemAnswer::Claim;
    Thing const junk{.stacks = {1}, .vendor = 6};

    // The live cases hand-in-keeps-water and hand-in-surplus-water
    Thing const drink{.stacks = {2}, .claims = {{Claim::Provision, 40, 1}}, .vendor = 1};
    Check(Given(BagsOf({drink, junk}), 1) == Victims{1}, "the junk goes, not the cheaper water within the stock");
    Check(Given(BagsOf({drink}), 1).empty(), "water within the stock alone frees nothing");
    Thing const surplus{.stacks = {20, 20, 15}, .claims = {{Claim::Provision, 40, 1}}, .vendor = 1};
    Thing const dearer{.stacks = {1}, .vendor = 30};
    Check(Given(BagsOf({surplus, dearer}), 1) == Victims{2}, "the water beyond the stock goes");
    Check(Given(BagsOf({surplus, dearer}), 2) == Victims{2, 3}, "then the junk, never the stock");
    Check(Given(BagsOf({surplus}), 2).empty(), "one spare stack makes no room for two slots: nothing goes");

    // CN.39: gear for a later level has its price; a piece about to be worn has none
    Thing const later{.stacks = {1}, .claims = {{Claim::GearLater, 1, 6000}}, .vendor = 200};
    Thing const upgrade{.stacks = {1}, .claims = {{Claim::Gear, 1, 100}}, .vendor = 10};
    Thing const ore{.stacks = {20}, .vendor = 400};
    Thing const cloth{.stacks = {20}, .vendor = 250};
    Check(Given(BagsOf({upgrade, later, ore}), 1) == Victims{1}, "the later piece goes before a stack worth more");
    Check(Given(BagsOf({upgrade, later, cloth}), 1) == Victims{2}, "and outlasts a stack worth less");
    Check(Given(BagsOf({later, junk}), 1) == Victims{1}, "junk goes before the later piece");
    Check(Given(BagsOf({upgrade}), 1).empty(), "a piece to wear never goes");

    Thing const quest{.stacks = {10}, .claims = {{Claim::Quest, 10}}};
    Thing const stone{.stacks = {1}, .untouchable = true};
    Check(Given(BagsOf({quest, stone, ore}), 1) == Victims{2} && Given(BagsOf({quest, stone, ore}), 2).empty(),
          "a quest's units and an untouchable thing never go");

    // A bot without possessions: its rule by usage prices an upgrade as priceless
    Check(Given({{WorldTravel::WORTH_PRICELESS, false}, {500, false}, {0, true}}, 1) == Victims{1},
          "nothing priceless and nothing protected goes");
}

// Over generated bags: what goes covers the need or is nothing, and the first to go is what loot would push out
void CheckGenerated()
{
    std::mt19937 rng(43);
    int bad = 0;
    int loot = 0;
    int gave = 0;
    for (int round = 0; round < 20000; ++round)
    {
        Candidates bags(rng() % 40);
        std::size_t mayGo = 0;
        for (WorldTravel::SpaceCandidate& stack : bags)
        {
            stack.Worth = rng() % 6 == 0 ? 0 : rng() % 7 == 0 ? WorldTravel::WORTH_PRICELESS : rng() % 1000;
            stack.Protected = rng() % 4 == 0;
            mayGo += stack.Protected || stack.Worth == WorldTravel::WORTH_PRICELESS ? 0 : 1;
        }
        std::uint32_t const needed = rng() % 6;
        std::uint32_t const free = rng() % 4;
        std::uint32_t const slotsShort = Room::SlotsShort(needed, free);
        Victims const victims = Given(bags, slotsShort);
        bool ok = victims.size() == (mayGo < slotsShort ? 0 : slotsShort);
        ok = ok && (victims.empty() || free + victims.size() >= needed);
        for (std::size_t const at : victims)
            ok = ok && !bags[at].Protected && bags[at].Worth != WorldTravel::WORTH_PRICELESS;
        bad += ok ? 0 : 1;
        gave += victims.empty() ? 0 : 1;
        loot += !victims.empty() && static_cast<std::int32_t>(victims[0]) != WorldTravel::LowestWorthVictim(bags);
    }
    Check(bad == 0 && gave > 1000, "generated bags: the need is covered or nothing goes, and no kept stack (" +
                                       std::to_string(bad) + " of 20000 broke it)");
    Check(loot == 0,
          "generated bags: the first to go is the one loot would push out (" + std::to_string(loot) + " differ)");
}
}  // namespace

int main()
{
    CheckSlots();
    CheckWhatGoes();
    CheckGenerated();
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
