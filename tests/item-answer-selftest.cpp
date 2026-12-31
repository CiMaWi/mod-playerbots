/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the one answer per item (src/Ai/Item/ItemAnswerRules.h, consolidation 4 CN20a): the known
// contradictions of the old rules on units, every kind of claim with its negative control, the split over stacks, what
// units and slots are worth and which slots go from full bags, and over random bags: kept + spare = held, leaving a
// claim out never raises kept, the order of the claims changes nothing, the slots' worth is the sum of their units'
#include <algorithm>
#include <array>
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
using Offers = std::array<Offer, 3>;
using Slots = std::vector<SlotWorth>;
using Given = std::vector<std::size_t>;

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

// One item's stacks and all it holds is in them
Slots WorthBy(Units const& stacks, Claims const& claims, Offers const& offers, RoomRules const& room)
{
    Input in;
    in.held.bags = std::accumulate(stacks.begin(), stacks.end(), 0u);
    in.claims = claims;
    in.offers = offers;
    in.room = room;
    return WorthOfSlots(Decide(in), stacks);
}
Slots Worth(Units const& stacks, Claims const& claims, Offers const& offers, bool untouchable = false)
{
    return WorthBy(stacks, claims, offers, {.untouchable = untouchable});
}

Offers Vendor(std::uint32_t each) { return {{{Outlet::Vendor, each}}}; }
Offers Sale(std::uint32_t vendor, std::uint32_t listing, std::uint32_t disenchant = 0)
{
    return {{{Outlet::Vendor, vendor}, {Outlet::Listing, listing}, {Outlet::Disenchant, disenchant}}};
}

// The bags with several items in them: the slots one item after the other
Slots Bags(std::vector<Slots> const& items)
{
    Slots all;
    for (Slots const& item : items)
        all.insert(all.end(), item.begin(), item.end());
    return all;
}

void CheckGiven(std::string const& what, Slots const& slots, std::uint32_t wanted, Given const& expected)
{
    Given const given = SlotsToGive(slots, wanted);
    std::string got;
    for (std::size_t const slot : given)
        got += " " + std::to_string(slot);
    Check(given == expected, what + ": slots" + (got.empty() ? " none" : got));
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
    // Too few for all: served in the order of the kinds, the held ones share units, the path gets the rest
    Answer const answer = Ask(50, {{Claim::Provision, 20},
                                   {Claim::PetFood, 5},
                                   {Claim::Path, 30, 7, 0, 75},
                                   {Claim::Quest, 12},
                                   {Claim::Ammo, 0}});
    Check(answer.parts ==
              Claims{{Claim::Quest, 12}, {Claim::Provision, 20}, {Claim::PetFood, 5}, {Claim::Path, 18, 7, 0, 75}},
          "the parts: the quest first, then the stocks, the path with its worth and due skill gets the last 18");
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
        bool floor = false;
    };
    Kind const kinds[] = {
        {Claim::Order, "guild order", true},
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
        {Claim::Tool, "tool", false},
        {Claim::NoPlanStacks, "no plan stacks", false},
        {Claim::GuildBank, "guild bank", false, true},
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
        std::uint32_t const kept = kind.usedUp ? 16 : kind.floor ? 9 : 12;
        CheckKept(name + " beside a quest and a stock", Ask(30, mixed), kept, 30 - kept);
    }
}

void CheckOutlets()
{
    Check(BestOf(Sale(100, 250, 180)) == Offer{Outlet::Listing, 250}, "the listing where it brings most (CN.23)");
    Check(BestOf(Sale(250, 200)) == Offer{Outlet::Vendor, 250}, "the vendor where it pays more than the listing");
    Check(BestOf(Sale(100, 0, 180)) == Offer{Outlet::Disenchant, 180}, "the disenchant of a bound piece");
    Check(BestOf(Sale(100, 100, 100)) == Offer{Outlet::Vendor, 100}, "equal offers: the sure one");
    Check(BestOf(Vendor(0)) == Offer{}, "an offer of nothing is none");
    Check(BestOf(Offers{{{Outlet::None, 500}}}) == Offer{}, "a price without an outlet is none");
}

// What tests/item-worth-selftest.cpp says of the old rule, where no decision changed it: the same items and copper
void CheckOldFigures()
{
    auto const slot = [](Units const& stack, Claims const& claims, Offers const& offers)
    { return Worth(stack, claims, offers).front().copper; };
    Check(slot({3}, {}, Vendor(125)) == 375, "sell worth: the vendor price x count");
    Check(slot({1}, {}, Vendor(0)) == 0, "an item without a price is worth 0");
    Check(slot({5}, {{Claim::Potion, 5, 100}}, Vendor(25)) == 500, "use worth: the buy price x count");
    Check(slot({5}, {{Claim::Potion, 5, 300}}, Vendor(25)) == 1500, "use worth: demand's worth x count");
    Check(slot({2}, {{Claim::GearLater, 2, 400}}, Vendor(100)) == 800, "kept worth: the later worth x count");
    Check(slot({1}, {}, Sale(250, 200)) == 250, "the vendor where it pays more than the listing");

    // Five cloth at 200 on the market against a soulbound green at 300, and the same cloth without a market
    Slots const green = Worth({1}, {}, Vendor(300));
    CheckGiven("listed cloth outlasts the green", Bags({Worth({5}, {}, Sale(10, 200)), green}), 1, {1});
    CheckGiven("no market: the vendor price decides", Bags({Worth({5}, {}, Vendor(10)), green}), 1, {0});

    // Junk before a kept piece, and the piece when all else is worth more
    Slots const later = Worth({1}, {{Claim::GearLater, 1, 400}}, Vendor(100));
    Slots const dear = Worth({1}, {}, Vendor(900));
    CheckGiven("junk goes before a kept piece", Bags({later, dear, Worth({1}, {}, Vendor(50))}), 1, {2});
    CheckGiven("the kept piece goes when all else is worth more", Bags({later, dear}), 1, {0});
}

void CheckUnitWorth()
{
    // 5 for the quest, 10 for the path at 30, 5 spare at 20
    Slots const mixed = Worth({12, 8}, {{Claim::Path, 10, 30}, {Claim::Quest, 5, 50}}, Vendor(20));
    Check(mixed == Slots{{5 * 50 + 7 * 30, 12, true}, {3 * 30 + 5 * 20, 3, false}},
          "a slot is the sum of its units, each at the worth of its claim");

    // A unit of two held claims counts once, at the larger worth
    Slots const shared = Worth({10, 10}, {{Claim::PetFood, 15, 8}, {Claim::Reagent, 5, 20}}, Vendor(3));
    Check(shared == Slots{{5 * 20 + 5 * 8, 10, false}, {5 * 8 + 5 * 3, 5, false}}, "a stock with two uses");
    Check(Worth({10}, {{Claim::PetFood, 10, 8}, {Claim::Reagent, 10, 20}}, Vendor(3)).front().copper == 200,
          "two uses of the same units: the larger worth");

    // A kept unit is never worth less than a spare one: the bot could sell it too
    Check(Worth({10, 10}, {{Claim::Path, 10, 5}}, Sale(4, 90)) == Slots{{900, 10, false}, {900, 0, false}},
          "a used up claim below the market");
    Check(Worth({10}, {{Claim::Reagent, 10, 5}}, Sale(4, 90)).front().copper == 900, "a held claim below the market");

    // Sums beyond 32 bits, claims beyond the holding, loot as the last stack
    Check(Worth({1000, 1000}, {{Claim::Potion, 1000, UINT32_MAX}}, Vendor(UINT32_MAX)) ==
              Slots{{1000ull * UINT32_MAX, 1000, false}, {1000ull * UINT32_MAX, 0, false}},
          "no worth is capped");
    Check(Worth({5}, {{Claim::Path, 50, 7}}, Vendor(1)) == Slots{{35, 5, false}}, "fewer than claimed");
    Check(Worth({}, {{Claim::Path, 50, 7}}, Vendor(1)).empty(), "no stacks, no slots");
    Input loot;
    loot.held.bags = 20;
    loot.extra = 4;
    loot.offers = Vendor(10);
    CheckGiven("loot worth less than anything carried stays on the corpse", WorthOfSlots(Decide(loot), Units{20, 4}), 1,
               {1});
}

// What a looted stack is worth beside what the bot has (CN20e1)
void CheckLoot()
{
    auto const lootOf = [](Units const& stacks, std::uint32_t inMail, std::uint32_t loot, Claims const& claims)
    {
        Input in;
        in.held.bags = std::accumulate(stacks.begin(), stacks.end(), 0u);
        in.held.mail = inMail;
        in.extra = loot;
        in.claims = claims;
        in.offers = Vendor(10);
        return WorthOfLoot(Decide(in), stacks, inMail, loot);
    };
    Check(lootOf({}, 0, 4, {}) == SlotWorth{40, 0, false}, "loot nothing claims is worth its outlet");
    Check(lootOf({}, 0, 4, {{Claim::Path, 3, 50}}) == SlotWorth{160, 3, false},
          "loot a claim reaches costs that again");
    Check(lootOf({20}, 0, 4, {{Claim::Path, 20, 50}}) == SlotWorth{40, 0, false},
          "the bags' units meet the claim first");
    Check(lootOf({10}, 10, 4, {{Claim::Path, 20, 50}}) == SlotWorth{40, 0, false}, "so do the units in the mail");
    Check(lootOf({10}, 5, 10, {{Claim::Path, 20, 50}}) == SlotWorth{300, 5, false}, "the loot fills what is left open");
    Check(lootOf({}, 0, 1, {{Claim::Tool, 1, 80}}).untouchable, "a looted tool stays");
    Check(!lootOf({1}, 0, 1, {{Claim::Tool, 1, 80}}).untouchable, "a second one is an ordinary thing");
    Check(lootOf({8}, 0, 5, {{Claim::Quest, 10, 80}}).untouchable, "loot a quest still wants stays");
    Check(!lootOf({10}, 0, 5, {{Claim::Quest, 10, 80}}).untouchable, "loot beyond the quest's units does not");
}

// The cases of the plan
void CheckFullBags()
{
    // A stack of material against a green piece, by the total alone (CN.20)
    Slots const green = Worth({1}, {}, Sale(1200, 2500, 2000));
    CheckGiven("a big stack of cloth outlasts a green piece", Bags({Worth({20}, {}, Sale(30, 150)), green}), 1, {1});
    CheckGiven("a few of the cloth do not", Bags({Worth({5}, {}, Sale(30, 150)), green}), 1, {0});

    // 200 linen, 20 of them needed: the spare stacks go, the 20 stay; also where a kept unit costs what a spare brings
    Units const linen(10, 20);
    Given const spare{1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (std::uint32_t const cost : {0u, 40u, 90u})
        CheckGiven("200 linen, 20 for the path at " + std::to_string(cost),
                   Worth(linen, {{Claim::Path, 20, cost}}, Sale(13, 40)), 9, spare);
    Slots const quest = Worth(linen, {{Claim::Quest, 20}}, Sale(13, 40));
    CheckGiven("200 linen, 20 for a quest", quest, 9, spare);
    CheckGiven("the quest's 20 never go", quest, 10, {});

    // The path's cloth has a price: it goes when everything else is worth more
    CheckGiven("the path's cloth against a dear piece",
               Bags({Worth({1}, {}, Vendor(5000)), Worth({20}, {{Claim::Path, 20, 40}}, Sale(13, 40))}), 1, {1});

    // A piece for a later level is priced as an upgrade to come (CN.39)
    Slots const later = Worth({1}, {{Claim::GearLater, 1, 6000}}, Vendor(800));
    CheckGiven("a later piece against a stack worth more", Bags({later, Worth({20}, {}, Sale(100, 400))}), 1, {0});
    CheckGiven("a later piece against a stack worth less", Bags({later, Worth({20}, {}, Sale(100, 250))}), 1, {1});

    // Eight shards, no vendor price and no outlet: the two beyond the six go first, then junk, then the six (CN.41)
    Slots const bags = Bags({Worth({1}, {}, Vendor(3)), Worth(Units(8, 1), {{Claim::Reagent, 6, MADE_AGAIN_WORTH}}, {}),
                             Worth({5}, {}, Vendor(1500))});
    CheckGiven("spare shards go before junk", bags, 3, {7, 8, 0});
    CheckGiven("then the junk, then a kept shard", bags, 5, {7, 8, 0, 9, 1});

    // Conjured things have a price as well (CN.37)
    CheckGiven("a healthstone before a dear stack",
               Bags({Worth({20}, {}, Vendor(1000)), Worth({1}, {{Claim::Potion, 1, MADE_AGAIN_WORTH}}, {})}), 1, {1});

    // The number asked for
    Slots const three = Worth({1, 2, 3}, {}, Vendor(10));
    CheckGiven("no room asked for", three, 0, {});
    CheckGiven("the cheapest first", Worth({3, 1, 2}, {}, Vendor(10)), 2, {1, 2});
    CheckGiven("equal worth: the earlier", Worth({2, 2, 2}, {}, Vendor(10)), 2, {0, 1});
    CheckGiven("all of them", three, 3, {0, 1, 2});
    CheckGiven("more than may go: none", three, 4, {});
    CheckGiven("empty bags", {}, 1, {});
}

// No untouchable ever goes: the whole item, or the stacks the protected units reach into; the stock beyond may
void CheckUntouchable()
{
    CheckGiven("a tool, worthless", Worth({1}, {}, {}, true), 1, {});
    CheckGiven("each stack of it", Worth({5, 5}, {{Claim::Path, 2}}, Vendor(1), true), 1, {});
    CheckGiven("a tool among dearer things", Bags({Worth({1}, {}, {}, true), Worth({1}, {}, Vendor(90000))}), 1, {1});

    // Water is a cooking material too: too few for both, the drink comes first; enough, it fills the first stack
    Claims const water{{Claim::Path, 30, 1}, {Claim::Provision, 20, 1}};
    CheckGiven("the last water, wanted by the path too", Worth({20}, water, Vendor(1)), 1, {});
    CheckGiven("water for the path beyond the drink", Worth({20, 20, 20}, water, Vendor(1)), 2, {2, 1});
    CheckGiven("water for the path beyond the drink, no third", Worth({20, 20, 20}, water, Vendor(1)), 3, {});

    std::vector<Claim> const guarded{Claim::Order, Claim::Quest, Claim::Provision, Claim::Ammo,
                                     Claim::Gear,  Claim::Token, Claim::Tool};
    for (std::uint32_t kind = 0; kind < CLAIM_KINDS; ++kind)
    {
        Claim const claim = static_cast<Claim>(kind);
        std::string const name = "kind " + std::to_string(kind);
        bool const stays = std::find(guarded.begin(), guarded.end(), claim) != guarded.end();

        // 21 units kept of three stacks of 20: the second stack is reached by one unit
        Slots const slots = Worth({20, 20, 20}, {{claim, 21, 1}}, {});
        CheckGiven(name + ": the stack beyond goes", slots, 1, {2});
        CheckGiven(name + ": a stack it reaches into", slots, 2, stays ? Given{} : Given{2, 1});

        // Beside a larger stock without protection the units both serve stay protected
        Slots const beside = Worth({10, 10, 10}, {{claim, 10, 1}, {Claim::PetFood, 20, 1}}, {});
        Check(beside.front().untouchable == stays && !beside.back().untouchable, name + " beside a larger stock");
    }
}

// What full bags never take by its kind, what a seller may take of it, and what a spare unit without an outlet counts
// as
void CheckRoomRules()
{
    constexpr RoomRules ORDINARY{};
    constexpr RoomRules STAYS{.untouchable = true};
    constexpr RoomRules SOLD_ONLY{.untouchable = true, .sellable = true};
    auto const rules = [](std::string const& what, Thing const& thing, RoomRules const& expected)
    {
        RoomRules const got = RoomRulesOf(thing);
        Check(got == expected, what + ": untouchable " + std::to_string(got.untouchable) + ", sellable " +
                                   std::to_string(got.sellable) + ", worth " + std::to_string(got.spareWorth));
    };

    rules("the hearthstone", {.hearthstone = true}, STAYS);
    rules("a key a vendor pays for", {.key = true, .priced = true}, STAYS);
    rules("a guild charter", {.charter = true, .priced = true}, STAYS);
    rules("a spare bag: sold, never destroyed", {.bag = true, .priced = true}, SOLD_ONLY);
    rules("a grey thing", {.priced = true}, ORDINARY);
    rules("a priced thing that binds", {.priced = true, .bound = true}, ORDINARY);
    rules("a bound thing without a price", {.bound = true}, STAYS);
    rules("a soul shard", {.bound = true, .shard = true}, ORDINARY);
    rules("an unbound shard", {.shard = true}, ORDINARY);

    // Quest items (QU.3, CN.57)
    rules("an owned quest item", {.ownedQuestItem = true, .questItem = true, .bookOrQuest = true, .bound = true},
          STAYS);
    rules("an owned one its quest counts: the claim keeps the units",
          {.ownedQuestItem = true, .questWants = true, .questItem = true, .bookOrQuest = true, .bound = true},
          ORDINARY);
    rules("a material a quest counts", {.ownedQuestItem = true, .questWants = true, .priced = true}, ORDINARY);
    rules("a material a quest needs without a count", {.ownedQuestItem = true, .priced = true}, STAYS);
    rules("a quest starter", {.startsQuest = true, .questItem = true, .priced = true}, STAYS);
    rules("a quest-bound item of no quest (Gnoll Paw)", {.questItem = true, .bookOrQuest = true, .bound = true},
          ORDINARY);
    rules("a quest item without a price that does not bind (Shellfish)", {.questItem = true, .bookOrQuest = true},
          STAYS);
    rules("the same while a quest counts it", {.questWants = true, .questItem = true, .bookOrQuest = true}, STAYS);
    rules("a class book of a dungeon", {.bookOrQuest = true, .usable = true}, STAYS);
    rules("a recipe a vendor pays for", {.bookOrQuest = true, .priced = true, .usable = true}, ORDINARY);
    rules("a starter the bot cannot take, no price", {.questItem = true}, ORDINARY);

    // Things without a price (CN.57)
    rules("a potion of a strength vendors know", {.usable = true, .potionEach = 5000}, {.spareWorth = 5000});
    rules("a bound one", {.bound = true, .usable = true, .potionEach = 5000}, STAYS);
    rules("a potion no ordinary one matches", {.usable = true}, SOLD_ONLY);
    rules("what a vendor sells and never buys back (arrows, spices)", {.vendorSells = true}, ORDINARY);
    rules("a mount a vendor sells", {.vendorSells = true, .bound = true}, ORDINARY);
    rules("a looted mount no vendor has", {.bound = true}, STAYS);
    rules("what a vendor sells and buys back", {.priced = true, .vendorSells = true}, ORDINARY);
    rules("a quest item of no quest a vendor sells", {.questItem = true, .bookOrQuest = true, .vendorSells = true},
          ORDINARY);
    rules("a priced potion", {.priced = true, .usable = true, .potionEach = 5000}, ORDINARY);

    // Conjured things (CN.37, CN.56)
    rules("conjured water", {.conjured = true, .usable = true, .food = true}, {.spareWorth = CONJURED_FOOD_WORTH});
    rules("conjured water of a higher level", {.conjured = true, .food = true}, ORDINARY);
    rules("a second healthstone", {.conjured = true, .usable = true}, ORDINARY);
    rules("a bound mana gem", {.bound = true, .conjured = true, .usable = true}, ORDINARY);
}

// EF.1: what a quest wants stays by its count, and what a vendor sells and never buys back goes first without a claim
void CheckLetGo()
{
    Slots const grey = Worth({1}, {}, Vendor(1));
    Slots const dear = Worth({1}, {}, Vendor(90000));

    // Full bags: 60 cloth, 10 of them for a quest, and a piece worth more
    RoomRules const cloth = RoomRulesOf({.ownedQuestItem = true, .questWants = true, .priced = true});
    Slots const bags = Bags({dear, WorthBy({20, 20, 20}, {{Claim::Quest, 10}}, Sale(13, 40), cloth)});
    CheckGiven("60 cloth, 10 for a quest: a stack beyond goes", bags, 1, {2});
    CheckGiven("both stacks beyond go", bags, 2, {2, 3});
    CheckGiven("the 10 stay, the dear piece goes", bags, 3, {2, 3, 0});
    CheckGiven("the 10 never go", bags, 4, {});

    // A quest's only item, by its count or as a source item without one
    Thing const relic{
        .ownedQuestItem = true, .questWants = true, .questItem = true, .bookOrQuest = true, .bound = true};
    CheckGiven("a quest's only item", WorthBy({1}, {{Claim::Quest, 1}}, {}, RoomRulesOf(relic)), 1, {});
    Thing source = relic;
    source.questWants = false;
    CheckGiven("a quest's source item", WorthBy({1}, {}, {}, RoomRulesOf(source)), 1, {});

    RoomRules const arrows = RoomRulesOf({.vendorSells = true});
    CheckGiven("arrows the bot cannot shoot go before a grey piece", Bags({grey, WorthBy({200}, {}, {}, arrows)}), 1,
               {1});
    Slots const shot = Bags({grey, WorthBy({200}, {{Claim::Ammo, 200}}, {}, arrows)});
    CheckGiven("arrows it shoots stay, the grey piece goes", shot, 1, {0});
    CheckGiven("arrows it shoots never go", shot, 2, {});

    CheckGiven("a mount no vendor sells", WorthBy({1}, {}, {}, RoomRulesOf({.bound = true})), 1, {});
}

void CheckOrdinaryPotion()
{
    // Healing (kind 1) and mana (kind 2), one of it with another sub. At 2000: a vendor's trifle, two brews, an
    // injector
    std::vector<PotionPrice> const potions{{10, 1, 0, 100, 5, 20},           {11, 1, 0, 700, 100, 400},
                                           {15, 1, 0, 2000, 100000, 400000}, {12, 1, 0, 2000, 50, 200},
                                           {14, 1, 0, 2000, 5000, 20000},    {13, 1, 0, 2000, 5000, 20000},
                                           {20, 2, 0, 1900, 700, 2800},      {21, 2, 1, 1900, 50, 200}};
    auto const is = [&potions](std::string const& what, std::uint16_t kind, std::uint8_t sub, std::int64_t strength,
                               std::uint32_t item)
    {
        PotionPrice const* found = OrdinaryPotion(potions, kind, sub, strength);
        std::uint32_t const got = found ? found->item : 0;
        Check(got == item, what + ": potion " + std::to_string(got) + ", expected " + std::to_string(item));
    };
    is("the nearest from above", 1, 0, 1800, 14);
    is("the nearest from below", 1, 0, 850, 11);
    is("stronger than all", 1, 0, 9000, 14);
    is("the same thing done", 2, 0, 1900, 20);
    is("the same part of it", 2, 1, 1900, 21);
    is("nothing does it", 3, 0, 1900, 0);
    std::vector<PotionPrice> const reversed(potions.rbegin(), potions.rend());
    Check(OrdinaryPotion(reversed, 1, 0, 2000)->item == 14, "the list's order changes nothing");
    Check(!OrdinaryPotion({}, 1, 0, 100), "no potions");
}

// The user's four answers and the guild's two claims, item by item
void CheckDecidedItems()
{
    auto const bags = [](std::uint32_t inBags, std::uint32_t inBank, Claims const& claims, RoomRules const& room)
    {
        Input in;
        in.held = {.bags = inBags, .bank = inBank};
        in.claims = claims;
        in.offers = Vendor(3);
        in.room = room;
        return KeptInBags(Decide(in), inBags);
    };

    // One of each tool; a second is sold and may go (CN.54)
    Claims const tool{{Claim::Tool, 1}};
    CheckKept("two skinning knives", Ask(2, tool), 1, 1);
    Slots const knives = Worth({1, 1}, tool, Vendor(16));
    CheckGiven("full bags take the second knife", knives, 1, {1});
    CheckGiven("never the first", knives, 2, {});
    CheckKept("a knife beside a worn one", Ask(1, {}), 0, 1);

    // The tabard for the empty slot (CN.55), a ring for each hand (CN.80)
    CheckGiven("a guild tabard to put on", Worth({1}, {{Claim::Gear, 1}}, Vendor(2500)), 1, {});
    CheckGiven("two equal rings to wear", Worth({1, 1}, {{Claim::Gear, 2}}, Vendor(9)), 1, {});

    // Junk goes before conjured water, water before goods; nobody buys it (CN.56)
    RoomRules const water{.spareWorth = CONJURED_FOOD_WORTH};
    Slots const mixed = Bags({WorthBy({20}, {}, {}, water), Worth({5}, {}, Vendor(4)), Worth({20}, {}, Vendor(13))});
    CheckGiven("junk, then conjured water, then cloth", mixed, 3, {1, 0, 2});
    Input conjured;
    conjured.held.bags = 20;
    conjured.room = water;
    Check(Decide(conjured).best == Offer{}, "the worth in full bags is no offer");
    Check(WorthBy({20, 20}, {{Claim::Provision, 20}}, {}, water) == Slots{{100, 20, true}, {100, 0, false}},
          "the kept water stays, the rest counts little");

    // A priceless potion: the spare at the ordinary one's sale, the kept at what one costs (CN.57)
    RoomRules const potion{.spareWorth = 5000};
    Check(WorthBy({8, 12}, {{Claim::Potion, 6, 20000}}, {}, potion) ==
              Slots{{6 * 20000 + 2 * 5000, 6, false}, {12 * 5000, 0, false}},
          "a priceless potion counts as an ordinary one");
    Check(WorthBy({5}, {{Claim::Potion, 5, 1}}, {}, potion).front().copper == 25000,
          "a kept one is never worth less than a spare one");

    // Units for a guild order: on top of all, first served, never destroyed (CN.80)
    CheckKept("20 for an order beside 10 for a quest and 15 for the path",
              Ask(60, {{Claim::Path, 15}, {Claim::Quest, 10}, {Claim::Order, 20}}), 45, 15);
    Check(Ask(25, {{Claim::Path, 15}, {Claim::Quest, 10}, {Claim::Order, 20}}).parts ==
              Claims{{Claim::Order, 20}, {Claim::Quest, 5}, {Claim::Path, 0}},
          "the order's units are not the quest's");
    CheckGiven("cloth for an order, the path's beside it",
               Worth({20, 20}, {{Claim::Path, 20, 1}, {Claim::Order, 20, 1}}, Vendor(1)), 1, {1});

    // Units from the guild bank: the larger of them and all the rest; they have a price
    CheckKept("30 from the guild bank, 20 kept", Ask(50, {{Claim::Path, 20}, {Claim::GuildBank, 30}}), 30, 20);
    CheckKept("15 from the guild bank, 20 kept", Ask(50, {{Claim::Path, 20}, {Claim::GuildBank, 15}}), 20, 30);
    CheckKept("the guild bank asks", Ask(50, {{Claim::Path, 20}, {Claim::GuildBank, 30}}, MaskOf(Claim::GuildBank)), 20,
              30);
    CheckKept("more marked than held", Ask(10, {{Claim::Ammo, 4}, {Claim::GuildBank, 30}}), 10, 0);
    Check(Ask(10, {{Claim::GuildBank, 30}}).parts == Claims{{Claim::GuildBank, 10}}, "its part is what the bot holds");
    CheckKept("an order's and the guild bank's", Ask(50, {{Claim::Order, 20}, {Claim::GuildBank, 15}}), 20, 30);
    Check(Worth({20, 20}, {{Claim::Path, 10, 5}, {Claim::GuildBank, 30, 8}}, Vendor(2)) ==
              Slots{{10 * 5 + 10 * 8, 20, false}, {10 * 8 + 10 * 2, 10, false}},
          "the guild bank's units have a price");

    // What a seller leaves in the bags
    RoomRules const stays{.untouchable = true};
    RoomRules const soldOnly{.untouchable = true, .sellable = true};
    Check(bags(20, 0, {{Claim::Path, 8}}, {}) == 8, "a seller leaves the kept units");
    Check(bags(20, 30, {{Claim::Path, 45}}, {}) == 20, "at most what the bags hold");
    Check(bags(2, 0, {}, stays) == 2, "a seller leaves an untouchable thing");
    Check(bags(2, 0, {}, soldOnly) == 0, "a spare bag is sold");
    Check(bags(2, 0, {{Claim::Gear, 1}}, soldOnly) == 1, "but not the one to wear");
}

// Over random items: a slot's worth, kept units and protection counted unit by unit, and the slots that go
void CheckRandomSlots()
{
    constexpr int ROUNDS = 5000;
    std::mt19937 random(37);
    auto const upTo = [&random](std::uint32_t most)
    { return std::uniform_int_distribution<std::uint32_t>(0, most)(random); };

    int worth = 0, runs = 0, touched = 0, cheaper = 0, number = 0, gave = 0;
    for (int round = 0; round < ROUNDS; ++round)
    {
        Slots bags;
        for (std::uint32_t item = 0; item < 3; ++item)
        {
            Claims claims(upTo(4));
            for (Claimed& claim : claims)
                claim = {static_cast<Claim>(upTo(CLAIM_KINDS - 1)), upTo(30), upTo(9)};
            Units stacks(1 + upTo(3));
            for (std::uint32_t& stack : stacks)
                stack = 1 + upTo(19);
            Input in;
            in.held.bags = std::accumulate(stacks.begin(), stacks.end(), 0u);
            in.held.bank = upTo(1) * upTo(20);
            in.claims = claims;
            in.offers = Sale(upTo(5), upTo(5), upTo(5));
            in.room = {.untouchable = !upTo(9), .spareWorth = upTo(1) * upTo(7)};
            Answer const answer = Decide(in);
            Slots const slots = WorthOfSlots(answer, stacks);

            std::uint32_t kept = 0;
            for (KeptRun const& run : answer.runs)
                kept += run.units;
            runs += kept == answer.kept ? 0 : 1;

            std::uint32_t const spareEach = std::max(
                {in.offers[0].copperEach, in.offers[1].copperEach, in.offers[2].copperEach, in.room.spareWorth});
            // The first ones: a guild order's and a quest's; the floor's begin behind all others
            auto const isFirst = [](Claimed const& part)
            { return part.why == Claim::Order || part.why == Claim::Quest; };
            auto const isFloor = [](Claimed const& part) { return part.why == Claim::GuildBank; };
            std::uint32_t firsts = 0, stock = 0, others = 0;
            for (Claimed const& part : answer.parts)
            {
                firsts += isFirst(part) ? part.units : 0;
                stock = std::max(stock, IsUsedUp(part.why) || isFloor(part) ? 0 : part.units);
                others += IsUsedUp(part.why) ? part.units : 0;
            }
            others += stock;
            Slots expected;
            std::uint32_t unit = 0;
            for (std::uint32_t const stack : stacks)
            {
                SlotWorth slot{.untouchable = in.room.untouchable};
                for (std::uint32_t const end = unit + stack; unit < end; ++unit)
                {
                    std::uint32_t each = spareEach;
                    std::uint32_t before = 0;
                    std::uint32_t floor = others;
                    bool isKept = false;
                    for (Claimed const& part : answer.parts)
                    {
                        std::uint32_t start = firsts;
                        std::uint32_t end = firsts + part.units;
                        if (isFloor(part))
                        {
                            start = floor;
                            end = floor = std::max(floor, part.units);
                        }
                        else if (IsUsedUp(part.why))
                        {
                            start = before + (isFirst(part) ? 0 : stock);
                            end = start + part.units;
                            before += part.units;
                        }
                        if (unit < start || unit >= end)
                            continue;
                        isKept = true;
                        each = std::max(each, part.worthEach);
                        slot.untouchable |= IsProtected(part.why);
                    }
                    slot.kept += isKept ? 1 : 0;
                    slot.copper += each;
                }
                expected.push_back(slot);
            }
            Units held;
            for (SlotWorth const& slot : slots)
                held.push_back(slot.kept);
            worth += slots == expected && held == KeptOfStacks(answer, stacks) ? 0 : 1;
            bags.insert(bags.end(), slots.begin(), slots.end());
        }

        std::uint32_t const wanted = upTo(6);
        Given const given = SlotsToGive(bags, wanted);
        std::vector<bool> goes(bags.size());
        std::uint64_t dearest = 0;
        for (std::size_t const slot : given)
        {
            touched += bags[slot].untouchable || goes[slot] ? 1 : 0;
            goes[slot] = true;
            dearest = std::max(dearest, bags[slot].copper);
        }
        std::size_t mayGo = 0;
        for (std::size_t slot = 0; slot < bags.size(); ++slot)
        {
            mayGo += bags[slot].untouchable ? 0 : 1;
            cheaper += !given.empty() && !goes[slot] && !bags[slot].untouchable && bags[slot].copper < dearest ? 1 : 0;
        }
        number += given.size() == (mayGo < wanted ? 0 : wanted) ? 0 : 1;
        gave += given.empty() ? 0 : 1;
    }
    auto const none = [](int count, std::string const& what)
    { Check(count == 0, "random slots: " + what + " (" + std::to_string(count) + " broke it)"); };
    none(runs, "the runs hold every kept unit once");
    none(worth, "a slot is worth its units, one by one");
    none(touched, "no untouchable goes, no slot twice");
    none(cheaper, "no slot that stays is cheaper than one that goes");
    none(number, "as many as asked for, or none");
    Check(gave > ROUNDS / 4 && gave < ROUNDS, "random slots: some made room, some could not, " + std::to_string(gave));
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

// What a seller reads (CN20d): the kept units of those in the bags and the claim that names them
void CheckSeller()
{
    Answer const both = Ask(130, {{Claim::Quest, 60}, {Claim::Path, 40}});
    Check(KeptInBags(both, 130) == 100, "a quest for 60 and a path for 40 keep 100");
    Check(KeptInBags(both, 70) == 70, "no more stays than the bags hold");
    Check(KeptFor(both, 100) == Claim::Quest, "the claim with the most units names them");
    Check(KeptFor(Ask(130, {{Claim::Quest, 60}, {Claim::Order, 5}}), 65) == Claim::Order, "an order names them");
    Check(KeptFor(Ask(20, {{Claim::Path, 10}, {Claim::Provision, 10}}), 20) == Claim::Provision,
          "of equals the first served");
    Check(!KeptFor(Ask(3, {}), 3), "units no claim holds stay by what the item is");
}

// What the stock listing holds back (EF.1): of a recipe to learn one copy, the second is offered
void CheckHeld()
{
    Check(Ask(2, {{Claim::RecipeLater, 1}}).kept == 1, "two copies of a recipe to learn: one stays, one is offered");
    Check(Ask(2, {}).kept == 0, "a recipe the bot knows: both are offered");
    Check(Ask(50, {{Claim::NoPlanStacks, 40}}).kept == 40, "two stacks of a material stay");
}

// The usage word (CN20c): one row for each claim that keeps every carried unit
void CheckWords()
{
    struct Row
    {
        Claim why;
        Word word;
    };
    constexpr std::array<Row, CLAIM_KINDS> TABLE{{
        {Claim::Order, Word::Keep},        {Claim::Quest, Word::Keep},         {Claim::Provision, Word::Keep},
        {Claim::Ammo, Word::Keep},         {Claim::Reagent, Word::Keep},       {Claim::PetFood, Word::Keep},
        {Claim::Potion, Word::Keep},       {Claim::Gear, Word::Keep},          {Claim::GearLater, Word::KeepForLater},
        {Claim::RecipeLater, Word::Keep},  {Claim::WeaponToLearn, Word::Keep}, {Claim::Socket, Word::Keep},
        {Claim::Glyph, Word::Keep},        {Claim::Token, Word::Keep},         {Claim::Tool, Word::Keep},
        {Claim::NoPlanStacks, Word::Keep}, {Claim::Path, Word::Keep},          {Claim::SaleCraft, Word::Keep},
        {Claim::SaleInput, Word::Keep},    {Claim::TownRun, Word::Keep},       {Claim::GuildBank, Word::Open},
    }};
    auto const word = [](Held const& held, Claims const& claims, RoomRules const& room = {})
    {
        Input in;
        in.held = held;
        in.claims = claims;
        in.room = room;
        return WordOf(in);
    };
    for (std::size_t i = 0; i < TABLE.size(); ++i)
    {
        std::string const name = "the word of claim " + std::to_string(i);
        Check(static_cast<std::size_t>(TABLE[i].why) == i, name + ": the table has a row for each claim");
        Check(word({.bags = 5}, {{TABLE[i].why, 5}}) == TABLE[i].word, name);
        Check(word({.bags = 5}, {{TABLE[i].why, 4}}) == Word::Open, name + ", one unit is spare");
        Check(word({.bank = 5}, {{TABLE[i].why, 5}}) == Word::Open, name + ", none is carried");
    }

    Check(word({.bags = 20, .bank = 20}, {{Claim::Path, 20}}) == Word::Keep, "the spare units lie in the bank");
    Check(word({.bags = 100}, {{Claim::Quest, 60}, {Claim::Path, 40}}) == Word::Keep, "two claims keep all together");
    Check(word({.bags = 101}, {{Claim::Quest, 60}, {Claim::Path, 40}}) == Word::Open, "two claims, one unit more");
    Check(word({.bags = 10}, {{Claim::Path, 4}, {Claim::GuildBank, 10}}) == Word::Open,
          "what only the guild bank's mark keeps may go back");
    Check(word({.bags = 10}, {{Claim::Path, 10}, {Claim::GuildBank, 10}}) == Word::Keep,
          "a marked unit the bot uses is kept");
    Check(word({.bags = 5}, {}) == Word::Open, "nothing claims it");
    Check(word({.bags = 5}, {}, {.untouchable = true}) == Word::Open, "untouchable is about destroying only");
}

int main()
{
    CheckSeller();
    CheckHeld();
    CheckWords();
    CheckContradictions();
    CheckCombined();
    CheckParts();
    CheckStacks();
    CheckEveryKind();
    CheckOutlets();
    CheckOldFigures();
    CheckUnitWorth();
    CheckLoot();
    CheckFullBags();
    CheckUntouchable();
    CheckRoomRules();
    CheckLetGo();
    CheckOrdinaryPotion();
    CheckDecidedItems();
    CheckRandom();
    CheckRandomSlots();
    std::cout << "item-answer: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
