/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpCatalogue.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <tuple>

#include "ContentLocks.h"
#include "DBCStores.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "LoadoutBuyPick.h"
#include "LoadoutGrantRules.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PvpCatalogueRules.h"
#include "PvpGearConfig.h"
#include "PvpItemGroups.h"
#include "SpawnChances.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldSession.h"

using namespace PvpItemGroups;
using PvpCatalogueRules::Cheaper;

namespace
{
constexpr uint32 CcBreakSpell = 42292;  // removes movement impairing and loss of control effects: the PvP trinket
}  // namespace

void PvpCatalogue::Load()
{
    if (_loaded)
        return;

    uint32 const oldMSTime = getMSTime();
    std::vector<std::vector<std::string>> const tiers = ParseTierOrder(sPlayerbotAIConfig.PvpGear.TierOrder);
    if (tiers.empty())
    {
        LOG_ERROR("playerbots", "Playerbots.PvpGear.TierOrder lists no tier: PvP gear stays off");
        return;
    }

    // The vendors' offers in memory, after the progression module took its tier's locked items off them (GP.44), whose
    // extended cost asks for honor, arena points, a rating or items (DBC, no SQL table)
    std::map<std::pair<uint32, uint32>, std::vector<uint32>> costs;  // item, extended cost -> the vendor entries
    for (auto const& [creature, data] : *sObjectMgr->GetCreatureTemplates())
        if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(creature))
            for (VendorItem const* vendorItem : items->m_items)
                if (vendorItem && vendorItem->item && vendorItem->ExtendedCost)
                    costs[{vendorItem->item, vendorItem->ExtendedCost}].push_back(creature);

    // The vendors that stand somewhere, those of an event too: an offer of none of them reaches no bot. On a test
    // server whose continents are empty (cloud-lab.js --empty-world) no vendor for honor or arena points stands on a
    // continent and the shop alone sells: there every offer counts
    std::unordered_set<uint32> standing;
    std::unordered_set<uint32> onContinent;
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
    {
        MapEntry const* map = sMapStore.LookupEntry(data.mapid);
        for (SpawnEntry const& one : EntriesOfSpawn(data))
        {
            standing.insert(one.entry);
            if (map && map->IsContinent())
                onContinent.insert(one.entry);
        }
    }

    bool const peopled =
        std::any_of(costs.begin(), costs.end(),
                    [&onContinent](auto const& sold)
                    {
                        ItemExtendedCostEntry const* cost = sItemExtendedCostStore.LookupEntry(sold.first.second);
                        return cost && (cost->reqhonorpoints || cost->reqarenapoints) &&
                               std::any_of(sold.second.begin(), sold.second.end(),
                                           [&onContinent](uint32 creature) { return onContinent.contains(creature); });
                    });
    if (peopled)
        for (auto& [key, vendors] : costs)
            std::erase_if(vendors, [&standing](uint32 creature) { return !standing.contains(creature); });
    else
        LOG_INFO("server.loading", "PvP gear catalogue: no PvP vendor stands on a continent: every offer counts");

    std::vector<Offer> offers;
    uint32 unknown = 0;
    for (auto const& [key, vendors] : costs)
    {
        auto const& [entry, costId] = key;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        ItemExtendedCostEntry const* cost = sItemExtendedCostStore.LookupEntry(costId);
        if (!proto || !cost)
        {
            ++unknown;
            continue;
        }

        Offer offer;
        offer.Entry = entry;
        offer.Name = proto->Name1;
        offer.ItemLevel = static_cast<uint16>(proto->ItemLevel);
        offer.RequiredLevel = static_cast<uint8>(std::min<uint32>(proto->RequiredLevel, UINT8_MAX));
        offer.InventoryType = static_cast<uint8>(proto->InventoryType);
        offer.Honor = cost->reqhonorpoints;
        offer.ArenaPoints = cost->reqarenapoints;
        offer.ArenaSlot = cost->reqarenaslot;
        offer.Rating = cost->reqpersonalarenarating;
        for (uint8 i = 0; i < MAX_ITEM_EXTENDED_COST_REQUIREMENTS; ++i)
            if (cost->reqitem[i])
                offer.TokenCost = true;

        offer.CcBreak = BreaksControl(proto);
        offer.Sold = !vendors.empty();

        offers.push_back(offer);
    }

    // Below tier 12 the progression module's open PvP gear steps, in their order; else the tiers by name prefix
    uint32 const cap = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
    _cap = cap;
    _belowCap = BuildBelowCap(offers, cap);
    std::vector<ContentLocks::PvpStepItem> const& steps = ContentLocks::Current().pvpItems;
    SkipCounts skipped;
    std::vector<CatalogueItem> catalogue;
    _tierNames.clear();
    _baseTier = 0;
    if (steps.empty())
    {
        catalogue = BuildCatalogue(offers, tiers, cap, skipped);
        for (std::vector<std::string> const& prefixes : tiers)
        {
            std::string name;
            for (std::string prefix : prefixes)
            {
                prefix[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(prefix[0])));
                name += (name.empty() ? "" : "/") + prefix;
            }
            _tierNames.push_back(name);
        }

        std::string const base = Lower(Trim(sPlayerbotAIConfig.PvpGear.BaseTier));
        if (!base.empty())
        {
            auto const found =
                std::find_if(tiers.begin(), tiers.end(), [&](std::vector<std::string> const& prefixes)
                             { return std::find(prefixes.begin(), prefixes.end(), base) != prefixes.end(); });
            if (found == tiers.end() && base != Lower(_tierNames.front()))
                LOG_ERROR("playerbots",
                          "Playerbots.PvpGear.BaseTier '{}' is not in Playerbots.PvpGear.TierOrder: using {}",
                          sPlayerbotAIConfig.PvpGear.BaseTier, _tierNames.front());
            else if (found != tiers.end())
                _baseTier = static_cast<uint8>(found - tiers.begin());
        }
    }
    else
    {
        std::vector<uint8> stepOfTier;
        catalogue = BuildStepCatalogue(offers, steps, cap, skipped, stepOfTier);
        for (uint8 step : stepOfTier)
            _tierNames.push_back(Acore::StringFormat("Step{}", step));

        if (_tierNames.empty())
        {
            LOG_ERROR("playerbots", "No open PvP gear step sells an item for level {}: PvP gear stays off", cap);
            return;
        }

        // The base is the lowest step the cap keeps
        if (!Trim(sPlayerbotAIConfig.PvpGear.BaseTier).empty())
            LOG_INFO("server.loading",
                     "Playerbots.PvpGear.BaseTier is not used with the open PvP gear steps: the "
                     "base tier is the lowest step");
    }

    _tiers.assign(_tierNames.size(), {});
    for (CatalogueItem const& item : catalogue)
        _tiers[item.Tier].push_back(item);

    _byEntry.clear();
    for (std::vector<CatalogueItem> const& tier : _tiers)
        for (CatalogueItem const& item : tier)
            _byEntry[item.Entry] = &item;

    // The items below the cap have their sellers too; an item of both lists has one price (Cheaper)
    std::unordered_map<uint32, CatalogueItem const*> priced = _byEntry;
    for (CatalogueItem const& item : _belowCap)
        priced.try_emplace(item.Entry, &item);

    // Loadouts WLO6b: the vendors that sell a catalogue item at the price it carries (the cheapest offer), so a bot's
    // pick names a vendor whose row the purchase can use
    _vendorsOf.clear();
    _pvpVendors.clear();
    for (auto const& [key, vendors] : costs)
    {
        auto const found = priced.find(key.first);
        ItemExtendedCostEntry const* cost = sItemExtendedCostStore.LookupEntry(key.second);
        if (found == priced.end() || !cost)
            continue;

        CatalogueItem const& item = *found->second;
        bool asksItems = false;
        for (uint8 i = 0; i < MAX_ITEM_EXTENDED_COST_REQUIREMENTS; ++i)
            asksItems = asksItems || cost->reqitem[i];
        if (cost->reqhonorpoints != item.Honor || cost->reqarenapoints != item.ArenaPoints ||
            cost->reqpersonalarenarating != item.Rating || cost->reqarenaslot || asksItems != item.TokenCost)
            continue;

        std::vector<uint32>& sellers = _vendorsOf[item.Entry];
        for (uint32 vendor : vendors)
            if (std::find(sellers.begin(), sellers.end(), vendor) == sellers.end())
            {
                sellers.push_back(vendor);
                _pvpVendors.insert(vendor);
            }
    }
    LOG_INFO("server.loading",
             "PvP gear catalogue: {} items sold by {} vendor entries at their catalogue price, {} items below the cap",
             _vendorsOf.size(), _pvpVendors.size(), _belowCap.size());

    std::string summary;
    for (size_t tier = 0; tier < _tiers.size(); ++tier)
    {
        uint16 low = UINT16_MAX;
        uint16 high = 0;
        for (CatalogueItem const& item : _tiers[tier])
        {
            low = std::min(low, item.ItemLevel);
            high = std::max(high, item.ItemLevel);
        }

        std::string const levels = _tiers[tier].empty() ? "-"
                                   : low == high        ? std::to_string(low)
                                                        : Acore::StringFormat("{}-{}", low, high);
        summary += Acore::StringFormat("{}{} {} ({} items)", summary.empty() ? "" : ", ", _tierNames[tier], levels,
                                       _tiers[tier].size());
    }

    LOG_INFO("server.loading", "PvP gear catalogue: {} tiers: {}; base tier {}", _tiers.size(), summary,
             _tierNames[_baseTier]);
    LOG_INFO("server.loading",
             "PvP gear catalogue: left out {} token costs, {} without honor or arena points, {} needing a 3v3 or 5v5 "
             "rating, {} below level {}, {} not equippable, {} below every tier, {} duplicate offers, {} whose vendor "
             "stands nowhere, {} unknown",
             skipped.TokenCost, skipped.NoPvpCurrency, skipped.ArenaSlot, skipped.LowLevel, LevelFloor(cap),
             skipped.NotEquippable, skipped.NoTier, skipped.Duplicate, skipped.NoVendor, unknown);
    if (!steps.empty())
    {
        // GP17's arena team rule reads the same step list: the classes with a set of their own in the catalogue
        std::vector<ContentLocks::PvpStepItem> sets;
        for (CatalogueItem const& item : catalogue)
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry))
                sets.push_back({item.Entry, item.Tier, static_cast<uint16>(proto->AllowableClass)});

        LOG_INFO(
            "server.loading",
            "PvP gear catalogue: the open PvP gear steps, levels {} to {}: left out {} offers of no open step, {} "
            "above the level cap; {} items sold for items only (worn, never bought); classes with a set: {} in "
            "the catalogue, {} by the arena team rule",
            LevelFloor(cap), cap, skipped.OutsideSteps, skipped.AboveCap,
            std::count_if(catalogue.begin(), catalogue.end(), [](CatalogueItem const& item) { return item.TokenCost; }),
            ContentLocks::PvpSetClasses(sets), ContentLocks::Current().pvpSetClasses);
    }

    _loaded = true;
    LOG_INFO("server.loading", ">> PvP gear catalogue in {} ms", GetMSTimeDiffToNow(oldMSTime));
}

bool PvpCatalogue::BreaksControl(ItemTemplate const* proto)
{
    return std::any_of(std::begin(proto->Spells), std::end(proto->Spells),
                       [](_Spell const& spell) { return spell.SpellId == static_cast<int32>(CcBreakSpell); });
}

bool PvpCatalogue::IsMaxLevelRandomBot(Player* bot)
{
    if (!bot || !bot->GetSession() || bot->GetLevel() < sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
        return false;

    // The account list, not the random bot manager's set: it also holds while a bot logs in
    return sPlayerbotAIConfig.IsInRandomAccountList(bot->GetSession()->GetAccountId());
}

bool PvpCatalogue::IsLadderBot(Player* bot)
{
    if (!IsMaxLevelRandomBot(bot))
        return false;

    // Only the three real slots (LoadoutGrantRules::ARENA_TEAM_SLOTS): the core's fourth reads the honor points
    std::array<uint32, LoadoutGrantRules::ARENA_TEAM_SLOTS> teamIds{};
    for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS; ++slot)
        teamIds[slot] = bot->GetArenaTeamId(slot);

    return LoadoutGrantRules::LadderBot(true, teamIds);
}

std::vector<uint32> const& PvpCatalogue::VendorsOf(uint32 entry) const
{
    static std::vector<uint32> const none;
    auto const it = _vendorsOf.find(entry);
    return it == _vendorsOf.end() ? none : it->second;
}

PvpCatalogue::CatalogueItem const* PvpCatalogue::FindItem(uint32 entry) const
{
    auto const it = _byEntry.find(entry);
    return it == _byEntry.end() ? nullptr : it->second;
}

void PvpCatalogue::ForLevel(uint32 level, std::function<void(CatalogueItem const&)> const& visit) const
{
    if (level < _cap)
    {
        std::for_each(_belowCap.begin(), _belowCap.end(), visit);
        return;
    }

    for (std::vector<CatalogueItem> const& tier : _tiers)
        std::for_each(tier.begin(), tier.end(), visit);
}

uint8 PvpCatalogue::NextLevel(Player* bot, CatalogueItem const& item) const
{
    uint8 next = 0;
    if (bot->GetLevel() >= _cap)
        return next;

    for (CatalogueItem const& other : _belowCap)
    {
        if (other.RequiredLevel <= bot->GetLevel() || (next && other.RequiredLevel >= next) ||
            other.ItemLevel <= item.ItemLevel || GroupOf(other.InventoryType) != GroupOf(item.InventoryType))
            continue;

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(other.Entry);
        if (!proto || !(proto->AllowableClass & bot->getClassMask()) || !(proto->AllowableRace & bot->getRaceMask()))
            continue;

        uint32 const skill = proto->GetSkill();
        if (IsTypedArmour(proto) ? proto->SubClass == ArmourSubclassAt(bot->getClass(), other.RequiredLevel)
                                 : !skill || bot->GetSkillValue(skill) > 0)
            next = other.RequiredLevel;
    }
    return next;
}

bool PvpCatalogue::CanWear(Player* bot, CatalogueItem const& item) const
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
    if (!proto || bot->CanUseItem(proto) != EQUIP_ERR_OK)
        return false;

    if (IsTypedArmour(proto))
        return proto->SubClass == ArmourSubclassAt(bot->getClass(), bot->GetLevel());

    // Weapon and shield proficiency (CanUseItem checks it only for a real item)
    uint32 const skill = proto->GetSkill();
    return !skill || bot->GetSkillValue(skill) > 0;
}

std::string PvpCatalogue::TierLabel(uint8 tier) const { return tier < _tierNames.size() ? _tierNames[tier] : "?"; }
