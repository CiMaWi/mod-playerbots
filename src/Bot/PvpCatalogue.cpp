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
#include "PvpGearConfig.h"
#include "PvpItemGroups.h"
#include "StringFormat.h"
#include "Timer.h"
#include "World.h"

using namespace PvpItemGroups;

namespace
{
constexpr uint32 CcBreakSpell = 42292;  // removes movement impairing and loss of control effects: the PvP trinket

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
}  // namespace

std::vector<std::vector<std::string>> PvpCatalogue::ParseTierOrder(std::string const& order)
{
    std::vector<std::vector<std::string>> tiers;
    for (std::string const& tier : Split(order, ','))
    {
        std::vector<std::string> prefixes;
        for (std::string const& prefix : Split(tier, '/'))
            prefixes.push_back(Lower(prefix));

        if (!prefixes.empty() && tiers.size() < NoTier)
            tiers.push_back(prefixes);
    }

    return tiers;
}

uint8 PvpCatalogue::LevelFloor(uint32 cap) { return LoadoutRules::LevelFloor(cap); }

std::vector<PvpCatalogue::CatalogueItem> PvpCatalogue::BuildBelowCap(std::vector<Offer> const& offers, uint32 cap)
{
    std::unordered_map<uint32, Offer const*> best;
    for (Offer const& offer : offers)
    {
        if (offer.RequiredLevel >= cap || !offer.Sold || offer.TokenCost || offer.ArenaSlot ||
            (!offer.Honor && !offer.ArenaPoints) || GroupOf(offer.InventoryType) == GROUP_NONE)
            continue;

        auto const [it, inserted] = best.try_emplace(offer.Entry, &offer);
        if (!inserted && Cheaper(offer, *it->second))
            it->second = &offer;
    }

    std::vector<CatalogueItem> items;
    for (auto const& [entry, offer] : best)
        items.push_back(ToCatalogueItem(*offer, 0));
    SortCatalogue(items);
    return items;
}

std::vector<PvpCatalogue::CatalogueItem> PvpCatalogue::BuildStepCatalogue(
    std::vector<Offer> const& offers, std::vector<ContentLocks::PvpStepItem> const& steps, uint32 cap,
    SkipCounts& skipped, std::vector<uint8>& stepOfTier)
{
    std::unordered_map<uint32, uint8> stepOf;
    for (ContentLocks::PvpStepItem const& item : steps)
        stepOf.emplace(item.item, item.step);

    std::unordered_map<uint32, Offer const*> const best = BestOffers(offers, cap, &stepOf, skipped);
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
        catalogue.push_back(ToCatalogueItem(*offer, static_cast<uint8>(tier - stepOfTier.begin())));
    }

    SortCatalogue(catalogue);
    return catalogue;
}

std::vector<PvpCatalogue::CatalogueItem> PvpCatalogue::BuildCatalogue(
    std::vector<Offer> const& offers, std::vector<std::vector<std::string>> const& tiers, uint32 cap,
    SkipCounts& skipped)
{
    std::unordered_map<uint32, Offer const*> const best = BestOffers(offers, cap, nullptr, skipped);

    // Tiers by name; the lowest item level of each tier's named items places the unnamed ones
    std::vector<std::pair<Offer const*, uint8>> placed;
    std::vector<uint16> minLevel(tiers.size(), UINT16_MAX);
    for (auto const& [entry, offer] : best)
    {
        uint8 const tier = TierOfName(offer->Name, tiers);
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

        catalogue.push_back(ToCatalogueItem(*offer, tier));
    }

    SortCatalogue(catalogue);
    return catalogue;
}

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
        std::initializer_list<uint32> const entries = {data.id, data.id2, data.id3};  // a spawn can have variants
        standing.insert(entries);
        MapEntry const* map = sMapStore.LookupEntry(data.mapid);
        if (map && map->IsContinent())
            onContinent.insert(entries);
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

void PvpCatalogue::SelftestSteps(std::function<void(bool, std::string const&)> const& check)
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
        std::string const at = Acore::StringFormat("tier {}: ", test.Tier);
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
        check(items == test.Items,
              at + Acore::StringFormat("the catalogue holds the expected items ({} items)", items.size()));
        check(tiers == test.Tiers, at + Acore::StringFormat("{} tiers (got {})", test.Tiers, tiers));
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

void PvpCatalogue::Selftest(std::function<void(bool, std::string const&)> const& check)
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

    check(catalogue.size() == 9, Acore::StringFormat("9 catalogue items (got {})", catalogue.size()));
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
