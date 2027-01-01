/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the PvP catalogue's rules (src/Bot/PvpCatalogueRules.h) on made-up offers: the tier order, the
// tiers by name and by the open steps, and what a bot below the level cap buys. Exit code 1 on a failed check.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "PvpCatalogueRules.h"

namespace
{
// Derived only for the short names of the catalogue's types and pure functions; never constructed
struct Suite : PvpCatalogue
{
    static void Selftest(std::function<void(bool, std::string const&)> const& check);
    static void SelftestSteps(std::function<void(bool, std::string const&)> const& check);
};

void Suite::SelftestSteps(std::function<void(bool, std::string const&)> const& check)
{
    check(LevelFloor(80) == 71 && LevelFloor(70) == 61 && LevelFloor(60) == 0,
          "level floor: 71 at 80, 61 at 70, none at 60");

    struct StepOffer
    {
        Offer Data;
        uint8 Step = 0;  // 0: no step's item
    };

    auto const offer = [](uint32 entry, std::string const& name, uint8 step, uint8 requiredLevel, uint8 inventoryType,
                          uint32 honor, uint32 arenaPoints, bool token = false, uint32 arenaSlot = 0,
                          uint16 itemLevel = 0)
    {
        StepOffer result;
        result.Data.Entry = entry;
        result.Data.Name = name;
        result.Data.ItemLevel = itemLevel ? itemLevel : static_cast<uint16>(requiredLevel * 3);
        result.Data.RequiredLevel = requiredLevel;
        result.Data.InventoryType = inventoryType;
        result.Data.Honor = honor;
        result.Data.ArenaPoints = arenaPoints;
        result.Data.TokenCost = token;
        result.Data.ArenaSlot = arenaSlot;
        result.Step = step;
        return result;
    };

    // One or two items per step of the module's list (steps 1-3 at cap 60, 4-7 at 70, 8-11 at 80), plus offers of no
    // step; the names of the steps from 8 on fit the name path of tier 12
    std::vector<StepOffer> all = {
        offer(101, "Rare helm", 1, 60, INVTYPE_HEAD, 10000, 0),
        offer(102, "Epic helm", 2, 60, INVTYPE_HEAD, 20000, 0),
        offer(103, "Rank weapon", 3, 60, INVTYPE_2HWEAPON, 30000, 0),
        offer(122, "Rare boots needing 81", 1, 81, INVTYPE_FEET, 10000, 0),
        offer(104, "Season 1 helm", 4, 70, INVTYPE_HEAD, 0, 0, true),
        offer(105, "Season 2 helm", 5, 70, INVTYPE_HEAD, 0, 0, true),
        offer(106, "Season 3 helm", 6, 70, INVTYPE_HEAD, 0, 1000),
        offer(107, "Season 4 helm", 7, 70, INVTYPE_HEAD, 0, 1500),
        offer(117, "Season 4 shoulders", 7, 70, INVTYPE_SHOULDERS, 0, 0, true),
        offer(117, "Season 4 shoulders", 7, 70, INVTYPE_SHOULDERS, 20000, 0),
        offer(108, "Hateful Gladiator's Plate Helm", 8, 80, INVTYPE_HEAD, 45200, 0, false, 0, 200),
        offer(118, "Deadly Gladiator's Plate Helm", 8, 80, INVTYPE_HEAD, 0, 1100, false, 0, 213),
        offer(109, "Furious Gladiator's Plate Helm", 9, 80, INVTYPE_HEAD, 0, 1300, false, 0, 226),
        offer(119, "Furious Gladiator's Plate Shoulders", 9, 80, INVTYPE_SHOULDERS, 0, 1300, false, 1, 226),
        offer(110, "Relentless Gladiator's Plate Helm", 10, 80, INVTYPE_HEAD, 0, 1400, false, 0, 251),
        offer(111, "Wrathful Gladiator's Plate Helm", 11, 80, INVTYPE_HEAD, 0, 1650, false, 0, 270),
        offer(120, "Medallion of the Horde", 0, 80, INVTYPE_TRINKET, 30000, 0, false, 0, 200),
        offer(121, "Titan-Forged Rune", 0, 80, INVTYPE_TRINKET, 0, 0, true),
        offer(123, "Neck of no step", 0, 70, INVTYPE_NECK, 10000, 0),
        offer(124, "Insignia sold for items only", 0, 60, INVTYPE_TRINKET, 0, 0, true),
        offer(125, "Insignia of the Horde", 0, 60, INVTYPE_TRINKET, 5000, 0),
    };
    for (StepOffer& entry : all)
        entry.Data.CcBreak = entry.Data.Entry == 120 || entry.Data.Entry == 124 || entry.Data.Entry == 125;

    std::vector<Offer> offers;
    std::unordered_map<uint32, uint8> stepOf;
    for (StepOffer const& entry : all)
    {
        offers.push_back(entry.Data);
        stepOf[entry.Data.Entry] = entry.Step;
    }

    struct Case
    {
        uint32 Tier;
        uint32 Cap;
        std::vector<uint32> Items;  // the catalogue, by entry
        size_t Tiers;
    };

    std::vector<Case> const cases = {
        {1, 60, {101, 125}, 1},
        {3, 60, {101, 102, 103, 125}, 3},
        {4, 70, {104}, 1},
        {7, 70, {104, 105, 106, 107, 117}, 4},
        {9, 80, {108, 109, 118, 120}, 2},
        {12, 80, {108, 109, 110, 111, 118, 120}, 5},
    };

    std::vector<std::vector<std::string>> const names =
        ParseTierOrder("Hateful/Savage,Deadly,Furious,Relentless,Wrathful");
    for (Case const& test : cases)
    {
        // The module's list: every step the tier opens; none at tier 12
        std::vector<ContentLocks::PvpStepItem> steps;
        if (test.Tier < 12)
            for (StepOffer const& entry : all)
                if (entry.Step && entry.Step <= test.Tier)
                    steps.push_back({entry.Data.Entry, entry.Step, 1});

        SkipCounts skipped;
        std::vector<uint8> stepOfTier;
        std::vector<CatalogueItem> const catalogue =
            steps.empty() ? BuildCatalogue(offers, names, test.Cap, skipped)
                          : BuildStepCatalogue(offers, steps, test.Cap, skipped, stepOfTier);
        std::string const at = std::format("tier {}: ", test.Tier);
        std::vector<uint32> items;
        size_t tiers = 0;
        bool open = true;
        bool levels = true;
        bool ordered = true;
        for (CatalogueItem const& item : catalogue)
        {
            items.push_back(item.Entry);
            tiers = std::max<size_t>(tiers, item.Tier + 1u);
            uint8 const step = stepOf.at(item.Entry);
            open = open && (steps.empty() || !step || step <= test.Tier);
            auto const found = std::find_if(all.begin(), all.end(),
                                            [&](StepOffer const& entry) { return entry.Data.Entry == item.Entry; });
            levels =
                levels && found->Data.RequiredLevel >= LevelFloor(test.Cap) && found->Data.RequiredLevel <= test.Cap;
            open = open && (steps.empty() || step || item.CcBreak);
            if (!steps.empty())
                ordered =
                    ordered && item.Tier < stepOfTier.size() && (step ? stepOfTier[item.Tier] == step : item.Tier == 0);
        }

        std::sort(items.begin(), items.end());
        check(items == test.Items, at + std::format("the catalogue holds the expected items ({} items)", items.size()));
        check(tiers == test.Tiers, at + std::format("{} tiers (got {})", test.Tiers, tiers));
        check(open, at + "nothing outside the open steps but the trinket that frees from control");
        check(levels, at + "nothing below the floor or above the cap");
        check(ordered && std::is_sorted(stepOfTier.begin(), stepOfTier.end()),
              at + "the tiers follow the steps' order");
        auto const tierOf = [&](uint32 entry)
        {
            for (CatalogueItem const& item : catalogue)
                if (item.Entry == entry)
                    return &item;

            return static_cast<CatalogueItem const*>(nullptr);
        };

        if (items != test.Items)
            continue;

        if (test.Tier == 1 || test.Tier == 3)
            check(skipped.AboveCap == 2 && !tierOf(122) && !tierOf(120) && !tierOf(124) && skipped.TokenCost == 1,
                  at + "an item above the cap left out, a trinket of no step sold for items only too");
        if (test.Tier == 4)
            check(tierOf(104) && tierOf(104)->TokenCost,
                  at + "the season 1 set, sold for items only, is in (never bought)");
        if (test.Tier == 7)
            check(tierOf(117) && !tierOf(117)->TokenCost && tierOf(117)->Honor == 20000 && tierOf(105) &&
                      tierOf(105)->TokenCost,
                  at + "an item with an honor offer keeps it; the season 2 set sold for items only");
        if (test.Tier == 9)
            check(tierOf(108)->Tier == tierOf(118)->Tier && tierOf(109)->Tier == tierOf(108)->Tier + 1 &&
                      skipped.ArenaSlot == 1 && skipped.OutsideSteps == 4,
                  at + "one tier per step; a 3v3 rating item and the offers of no step left out");
        if (test.Tier == 12)
            check(tierOf(108)->Tier == 0 && tierOf(118)->Tier == 1 && tierOf(111)->Tier == 4 &&
                      tierOf(120)->Tier == 0 && skipped.TokenCost == 1 &&
                      std::none_of(catalogue.begin(), catalogue.end(),
                                   [](CatalogueItem const& item) { return item.TokenCost; }),
                  at + "no step list: the tiers by name, the medallion by item level, nothing sold for items only");
    }
}

void Suite::Selftest(std::function<void(bool, std::string const&)> const& check)
{
    std::vector<std::vector<std::string>> const tiers =
        ParseTierOrder(" Hateful/Savage , Deadly,Furious,,Relentless,Wrathful ");
    check(tiers.size() == 5, "five tiers parsed");
    check(!tiers.empty() && tiers[0] == std::vector<std::string>{"hateful", "savage"}, "tier 1 = hateful/savage");
    check(ParseTierOrder(" , ").empty(), "an empty order has no tier");

    auto const offer = [](uint32 entry, std::string const& name, uint16 itemLevel, uint8 requiredLevel,
                          uint8 inventoryType, uint32 honor, uint32 arenaPoints, uint32 arenaSlot = 0,
                          uint32 rating = 0, bool token = false, bool ccBreak = false)
    {
        Offer result;
        result.Entry = entry;
        result.Name = name;
        result.ItemLevel = itemLevel;
        result.RequiredLevel = requiredLevel;
        result.InventoryType = inventoryType;
        result.Honor = honor;
        result.ArenaPoints = arenaPoints;
        result.ArenaSlot = arenaSlot;
        result.Rating = rating;
        result.TokenCost = token;
        result.CcBreak = ccBreak;
        return result;
    };

    std::vector<Offer> const offers = {
        offer(1, "Hateful Gladiator's Plate Helm", 200, 80, INVTYPE_HEAD, 45200, 0),
        offer(2, "Savage Gladiator's Girdle", 200, 80, INVTYPE_WAIST, 30000, 0),
        offer(3, "Deadly Gladiator's Greatsword", 213, 80, INVTYPE_2HWEAPON, 0, 1100, 0, 1500),
        offer(3, "Deadly Gladiator's Greatsword", 213, 80, INVTYPE_2HWEAPON, 0, 1100),
        offer(4, "Medallion of the Horde", 200, 80, INVTYPE_TRINKET, 30000, 0, 0, 0, false, true),
        offer(5, "Medallion of the Horde", 226, 80, INVTYPE_TRINKET, 0, 1500, 0, 0, false, true),
        offer(6, "Furious Gladiator's Girdle", 226, 80, INVTYPE_WAIST, 40000, 0),
        offer(7, "Wrathful Gladiator's Plate Helm", 277, 80, INVTYPE_HEAD, 0, 2000, 1, 2400),
        offer(8, "Titan-Forged Rune of Cruelty", 213, 80, INVTYPE_TRINKET, 0, 0, 0, 0, true),
        offer(9, "Merciless Gladiator's Plate Helm", 136, 70, INVTYPE_HEAD, 18000, 0),
        offer(10, "Bloodstone", 200, 80, INVTYPE_NON_EQUIP, 10000, 0),
        offer(11, "Old Necklace", 190, 80, INVTYPE_NECK, 10000, 0),
        offer(13, "Relentless Gladiator's Plate Shoulders", 251, 80, INVTYPE_SHOULDERS, 0, 0, 0, 1800),
        offer(14, "Wrathful Gladiator's Plate Helm", 270, 80, INVTYPE_HEAD, 0, 1650, 0, 1800),
        offer(15, "Battlemaster's Rage", 245, 80, INVTYPE_TRINKET, 63000, 0),
        offer(16, "Relentless Gladiator's Plate Helm", 251, 80, INVTYPE_HEAD, 0, 1400, 0, 1600),
    };

    SkipCounts skipped;
    std::vector<CatalogueItem> const catalogue = BuildCatalogue(offers, tiers, 80, skipped);
    auto const tierOf = [&](uint32 entry)
    {
        for (CatalogueItem const& item : catalogue)
            if (item.Entry == entry)
                return item.Tier;

        return NoTier;
    };
    auto const ratingOf = [&](uint32 entry)
    {
        for (CatalogueItem const& item : catalogue)
            if (item.Entry == entry)
                return item.Rating;

        return UINT32_MAX;
    };

    check(catalogue.size() == 9, std::format("9 catalogue items (got {})", catalogue.size()));
    check(tierOf(1) == 0, "Hateful helm in tier 1");
    check(tierOf(2) == 0, "Savage girdle in tier 1 (alias)");
    check(tierOf(3) == 1, "Deadly greatsword in tier 2");
    check(ratingOf(3) == 0, "duplicate offer: the one without a rating kept");
    check(tierOf(4) == 0, "medallion 200 placed by item level in tier 1");
    check(tierOf(5) == 2, "medallion 226 placed by item level in tier 3");
    check(tierOf(6) == 2, "Furious girdle in tier 3");
    check(tierOf(14) == 4, "Wrathful 270 helm in tier 5");
    check(tierOf(15) == 2, "Battlemaster's 245 below the first Relentless item (251) in tier 3");
    check(tierOf(16) == 3, "Relentless helm in tier 4");
    check(tierOf(7) == NoTier && skipped.ArenaSlot == 1, "3v3/5v5-only Wrathful 277 left out");
    check(tierOf(8) == NoTier && skipped.TokenCost == 1, "token cost left out");
    check(tierOf(9) == NoTier && skipped.LowLevel == 1, "level 70 gear left out");
    check(tierOf(10) == NoTier && skipped.NotEquippable == 1, "not equippable left out");
    check(tierOf(11) == NoTier && skipped.NoTier == 1, "below every tier left out");
    check(tierOf(13) == NoTier && skipped.NoPvpCurrency == 1, "rating only, no honor or arena points, left out");
    check(skipped.Duplicate == 1, "one duplicate offer");
    check(std::is_sorted(catalogue.begin(), catalogue.end(), [](CatalogueItem const& a, CatalogueItem const& b)
                         { return std::tie(a.Tier, a.Entry) < std::tie(b.Tier, b.Entry); }),
          "sorted by tier and entry");

    std::vector<Offer> vendors = {offer(20, "Medallion of the Horde", 200, 80, INVTYPE_TRINKET, 10000, 0),
                                  offer(20, "Medallion of the Horde", 200, 80, INVTYPE_TRINKET, 30000, 0),
                                  offer(1, "Hateful Gladiator's Plate Helm", 200, 80, INVTYPE_HEAD, 45200, 0),
                                  offer(2, "Savage Gladiator's Girdle", 200, 80, INVTYPE_WAIST, 30000, 0)};
    vendors[0].Sold = false;
    vendors[3].Sold = false;
    SkipCounts unsold;
    std::vector<CatalogueItem> const sold = BuildCatalogue(vendors, tiers, 80, unsold);
    check(sold.size() == 2 && sold[1].Entry == 20 && sold[1].Honor == 30000 && unsold.NoVendor == 2,
          "a cheap vendor that stands nowhere: the item at the price of the one that stands, or not at all");

    // VL23: what a bot below the cap buys
    std::vector<Offer> low = {offer(30, "Insignia of the Horde", 60, 0, INVTYPE_TRINKET, 2805, 0, 0, 0, false, true),
                              offer(31, "Advisor's Ring", 23, 18, INVTYPE_FINGER, 100, 0),
                              offer(31, "Advisor's Ring", 23, 18, INVTYPE_FINGER, 300, 0),
                              offer(32, "Talisman", 53, 48, INVTYPE_TRINKET, 0, 0, 0, 0, true),
                              offer(33, "Old Band", 63, 60, INVTYPE_FINGER, 300, 0),
                              offer(34, "Mount", 40, 40, INVTYPE_NON_EQUIP, 300, 0),
                              offer(35, "Cape", 43, 38, INVTYPE_CLOAK, 300, 0)};
    low[6].Sold = false;
    std::vector<CatalogueItem> const below = BuildBelowCap(low, 60);
    check(below.size() == 2 && below[0].Entry == 30 && below[0].CcBreak && below[1].Entry == 31 &&
              below[1].Honor == 100 && below[1].RequiredLevel == 18,
          "below the cap: the trinket without a level and the ring at its lowest price; nothing at the cap, for items, "
          "not equippable or sold nowhere");
    SelftestSteps(check);
}
}  // namespace

int main()
{
    uint32 checks = 0;
    uint32 failures = 0;
    Suite::Selftest(
        [&](bool ok, std::string const& what)
        {
            ++checks;
            if (ok)
                return;

            ++failures;
            std::printf("FAIL: %s\n", what.c_str());
        });
    std::printf("pvp-catalogue: %u passed, %u failed\n", checks - failures, failures);
    return failures ? 1 : 0;
}
