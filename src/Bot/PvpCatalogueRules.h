/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PVPCATALOGUERULES_H
#define PLAYERBOTS_PVPCATALOGUERULES_H

#include <algorithm>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ContentLocks.h"
#include "LoadoutBuyPick.h"
#include "PvpCatalogue.h"
#include "PvpItemGroups.h"

// The pure rules of PvpCatalogue's static functions: which vendor offers are kept and on which tier. PvpCatalogue.cpp
// reads the stores; the offline tests run these on made-up offers
namespace PvpCatalogueRules
{
using namespace PvpItemGroups;

// The tier of an item named "<prefix> Gladiator's ...", or NoTier
uint8 TierOfName(std::string const& name, std::vector<std::vector<std::string>> const& tiers)
{
    std::string const lower = Lower(name);
    size_t const pos = lower.find(" gladiator's");
    if (pos == std::string::npos)
        return PvpCatalogue::NoTier;

    std::string const prefix = lower.substr(0, pos);
    for (size_t tier = 0; tier < tiers.size(); ++tier)
        if (std::find(tiers[tier].begin(), tiers[tier].end(), prefix) != tiers[tier].end())
            return static_cast<uint8>(tier);

    return PvpCatalogue::NoTier;
}

// The lower requirement: an offer a bot can buy first, then rating, arena points and honor
bool Cheaper(PvpCatalogue::Offer const& a, PvpCatalogue::Offer const& b)
{
    return std::tie(a.TokenCost, a.Rating, a.ArenaPoints, a.Honor) <
           std::tie(b.TokenCost, b.Rating, b.ArenaPoints, b.Honor);
}

// The usable offers, the lowest requirement per item. stepOf (the open steps' items) set: only its items, which may
// cost items only, and the trinkets that free from control; null: every PvP offer bought with honor or arena points
std::unordered_map<uint32, PvpCatalogue::Offer const*> BestOffers(std::vector<PvpCatalogue::Offer> const& offers,
                                                                  uint32 cap,
                                                                  std::unordered_map<uint32, uint8> const* stepOf,
                                                                  PvpCatalogue::SkipCounts& skipped)
{
    uint8 const floor = PvpCatalogue::LevelFloor(cap);
    std::unordered_map<uint32, PvpCatalogue::Offer const*> best;
    for (PvpCatalogue::Offer const& offer : offers)
    {
        bool const stepItem = stepOf && stepOf->contains(offer.Entry);
        if (GroupOf(offer.InventoryType) == GROUP_NONE)
            ++skipped.NotEquippable;
        else if (!offer.Sold)
            ++skipped.NoVendor;
        else if (stepOf && !stepItem && !offer.CcBreak)
            ++skipped.OutsideSteps;
        else if (offer.RequiredLevel < floor)
            ++skipped.LowLevel;
        else if (offer.RequiredLevel > cap)
            ++skipped.AboveCap;
        else if (offer.TokenCost && !stepItem)
            ++skipped.TokenCost;
        else if (!offer.TokenCost && !offer.Honor && !offer.ArenaPoints)
            ++skipped.NoPvpCurrency;
        else if (offer.ArenaSlot)
            ++skipped.ArenaSlot;
        else
        {
            auto const [it, inserted] = best.try_emplace(offer.Entry, &offer);
            if (inserted)
                continue;

            ++skipped.Duplicate;
            if (Cheaper(offer, *it->second))
                it->second = &offer;
        }
    }

    return best;
}

PvpCatalogue::CatalogueItem ToCatalogueItem(PvpCatalogue::Offer const& offer, uint8 tier)
{
    PvpCatalogue::CatalogueItem item;
    item.Entry = offer.Entry;
    item.Tier = tier;
    item.InventoryType = offer.InventoryType;
    item.ItemLevel = offer.ItemLevel;
    item.RequiredLevel = offer.RequiredLevel;
    item.Honor = offer.Honor;
    item.ArenaPoints = offer.ArenaPoints;
    item.Rating = offer.Rating;
    item.CcBreak = offer.CcBreak;
    item.TokenCost = offer.TokenCost;
    return item;
}

void SortCatalogue(std::vector<PvpCatalogue::CatalogueItem>& catalogue)
{
    std::sort(catalogue.begin(), catalogue.end(),
              [](PvpCatalogue::CatalogueItem const& a, PvpCatalogue::CatalogueItem const& b)
              { return std::tie(a.Tier, a.Entry) < std::tie(b.Tier, b.Entry); });
}
}  // namespace PvpCatalogueRules

inline std::vector<std::vector<std::string>> PvpCatalogue::ParseTierOrder(std::string const& order)
{
    std::vector<std::vector<std::string>> tiers;
    for (std::string const& tier : PvpItemGroups::Split(order, ','))
    {
        std::vector<std::string> prefixes;
        for (std::string const& prefix : PvpItemGroups::Split(tier, '/'))
            prefixes.push_back(PvpItemGroups::Lower(prefix));

        if (!prefixes.empty() && tiers.size() < NoTier)
            tiers.push_back(prefixes);
    }

    return tiers;
}

inline uint8 PvpCatalogue::LevelFloor(uint32 cap) { return LoadoutRules::LevelFloor(cap); }

inline std::vector<PvpCatalogue::CatalogueItem> PvpCatalogue::BuildBelowCap(std::vector<Offer> const& offers,
                                                                            uint32 cap)
{
    std::unordered_map<uint32, Offer const*> best;
    for (Offer const& offer : offers)
    {
        if (offer.RequiredLevel >= cap || !offer.Sold || offer.TokenCost || offer.ArenaSlot ||
            (!offer.Honor && !offer.ArenaPoints) ||
            PvpItemGroups::GroupOf(offer.InventoryType) == PvpItemGroups::GROUP_NONE)
            continue;

        auto const [it, inserted] = best.try_emplace(offer.Entry, &offer);
        if (!inserted && PvpCatalogueRules::Cheaper(offer, *it->second))
            it->second = &offer;
    }

    std::vector<CatalogueItem> items;
    for (auto const& [entry, offer] : best)
        items.push_back(PvpCatalogueRules::ToCatalogueItem(*offer, 0));
    PvpCatalogueRules::SortCatalogue(items);
    return items;
}

inline std::vector<PvpCatalogue::CatalogueItem> PvpCatalogue::BuildStepCatalogue(
    std::vector<Offer> const& offers, std::vector<ContentLocks::PvpStepItem> const& steps, uint32 cap,
    SkipCounts& skipped, std::vector<uint8>& stepOfTier)
{
    std::unordered_map<uint32, uint8> stepOf;
    for (ContentLocks::PvpStepItem const& item : steps)
        stepOf.emplace(item.item, item.step);

    std::unordered_map<uint32, Offer const*> const best = PvpCatalogueRules::BestOffers(offers, cap, &stepOf, skipped);
    // One tier per step that keeps an item, in the steps' order (GP.15: one step per raid tier)
    stepOfTier.clear();
    for (auto const& [entry, offer] : best)
        if (auto const it = stepOf.find(entry); it != stepOf.end())
            stepOfTier.push_back(it->second);

    if (stepOfTier.empty())
        return {};

    std::sort(stepOfTier.begin(), stepOfTier.end());
    stepOfTier.erase(std::unique(stepOfTier.begin(), stepOfTier.end()), stepOfTier.end());
    std::vector<CatalogueItem> catalogue;
    for (auto const& [entry, offer] : best)
    {
        auto const it = stepOf.find(entry);  // none: a trinket that frees from control, on the lowest step
        auto const tier = it == stepOf.end() ? stepOfTier.begin()
                                             : std::lower_bound(stepOfTier.begin(), stepOfTier.end(), it->second);
        catalogue.push_back(PvpCatalogueRules::ToCatalogueItem(*offer, static_cast<uint8>(tier - stepOfTier.begin())));
    }

    PvpCatalogueRules::SortCatalogue(catalogue);
    return catalogue;
}

inline std::vector<PvpCatalogue::CatalogueItem> PvpCatalogue::BuildCatalogue(
    std::vector<Offer> const& offers, std::vector<std::vector<std::string>> const& tiers, uint32 cap,
    SkipCounts& skipped)
{
    std::unordered_map<uint32, Offer const*> const best = PvpCatalogueRules::BestOffers(offers, cap, nullptr, skipped);

    // Tiers by name; the lowest item level of each tier's named items places the unnamed ones
    std::vector<std::pair<Offer const*, uint8>> placed;
    std::vector<uint16> minLevel(tiers.size(), UINT16_MAX);
    for (auto const& [entry, offer] : best)
    {
        uint8 const tier = PvpCatalogueRules::TierOfName(offer->Name, tiers);
        if (tier != NoTier)
            minLevel[tier] = std::min(minLevel[tier], offer->ItemLevel);

        placed.emplace_back(offer, tier);
    }

    std::vector<CatalogueItem> catalogue;
    for (auto& [offer, tier] : placed)
    {
        if (tier == NoTier)
            for (size_t candidate = 0; candidate < tiers.size(); ++candidate)
                if (minLevel[candidate] != UINT16_MAX && minLevel[candidate] <= offer->ItemLevel)
                    tier = static_cast<uint8>(candidate);

        if (tier == NoTier)
        {
            ++skipped.NoTier;
            continue;
        }

        catalogue.push_back(PvpCatalogueRules::ToCatalogueItem(*offer, tier));
    }

    PvpCatalogueRules::SortCatalogue(catalogue);
    return catalogue;
}

#endif
