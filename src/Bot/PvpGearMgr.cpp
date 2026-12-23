/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpGearMgr.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

#include "AmmoFit.h"
#include "Battleground.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "ContentLocks.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "LabCopies.h"
#include "LadderConfig.h"
#include "LadderMgr.h"
#include "LoadoutBuy.h"
#include "LoadoutGrantRules.h"
#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "PlayerbotsDatabase.h"
#include "PvpGearConfig.h"
#include "RandomPlayerbotMgr.h"
#include "StatsWeightCalculator.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "World.h"

static_assert(PvpGearMgr::SlotCount == EQUIPMENT_SLOT_END, "one loadout slot per equipment slot");

namespace
{
constexpr uint32 CcBreakSpell = 42292;  // removes movement impairing and loss of control effects: the PvP trinket
constexpr uint8 MaxEquipAttempts = 4;
constexpr uint32 FillableSlots = PvpGearMgr::SlotCount - 2;  // no shirt, no tabard
constexpr uint32 DefaultCheckCount = 20;
constexpr uint32 MaxCheckCount = 500;

// The equipment slot groups of the inventory types
enum Group : uint8
{
    GROUP_NONE = 0,
    GROUP_HEAD,
    GROUP_NECK,
    GROUP_SHOULDERS,
    GROUP_CHEST,
    GROUP_WAIST,
    GROUP_LEGS,
    GROUP_FEET,
    GROUP_WRISTS,
    GROUP_HANDS,
    GROUP_FINGER,
    GROUP_TRINKET,
    GROUP_BACK,
    GROUP_ONE_HAND,
    GROUP_MAIN_HAND,
    GROUP_TWO_HAND,
    GROUP_OFF_HAND_WEAPON,
    GROUP_OFF_HAND_OTHER,  // shields and held in off hand
    GROUP_RANGED           // bows, guns, crossbows, wands, thrown, relics
};

uint8 GroupOf(uint32 inventoryType)
{
    switch (inventoryType)
    {
        case INVTYPE_HEAD:
            return GROUP_HEAD;
        case INVTYPE_NECK:
            return GROUP_NECK;
        case INVTYPE_SHOULDERS:
            return GROUP_SHOULDERS;
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:
            return GROUP_CHEST;
        case INVTYPE_WAIST:
            return GROUP_WAIST;
        case INVTYPE_LEGS:
            return GROUP_LEGS;
        case INVTYPE_FEET:
            return GROUP_FEET;
        case INVTYPE_WRISTS:
            return GROUP_WRISTS;
        case INVTYPE_HANDS:
            return GROUP_HANDS;
        case INVTYPE_FINGER:
            return GROUP_FINGER;
        case INVTYPE_TRINKET:
            return GROUP_TRINKET;
        case INVTYPE_CLOAK:
            return GROUP_BACK;
        case INVTYPE_WEAPON:
            return GROUP_ONE_HAND;
        case INVTYPE_WEAPONMAINHAND:
            return GROUP_MAIN_HAND;
        case INVTYPE_2HWEAPON:
            return GROUP_TWO_HAND;
        case INVTYPE_WEAPONOFFHAND:
            return GROUP_OFF_HAND_WEAPON;
        case INVTYPE_SHIELD:
        case INVTYPE_HOLDABLE:
            return GROUP_OFF_HAND_OTHER;
        case INVTYPE_RANGED:
        case INVTYPE_THROWN:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_RELIC:
            return GROUP_RANGED;
        default:
            return GROUP_NONE;
    }
}

constexpr uint32 Mask(uint8 group) { return 1u << group; }

struct SlotGroup
{
    uint8 Slot;
    uint8 Group;
};

// The slots with one group and no pairing rule
constexpr std::array<SlotGroup, 11> SimpleSlots = {{{EQUIPMENT_SLOT_HEAD, GROUP_HEAD},
                                                    {EQUIPMENT_SLOT_NECK, GROUP_NECK},
                                                    {EQUIPMENT_SLOT_SHOULDERS, GROUP_SHOULDERS},
                                                    {EQUIPMENT_SLOT_CHEST, GROUP_CHEST},
                                                    {EQUIPMENT_SLOT_WAIST, GROUP_WAIST},
                                                    {EQUIPMENT_SLOT_LEGS, GROUP_LEGS},
                                                    {EQUIPMENT_SLOT_FEET, GROUP_FEET},
                                                    {EQUIPMENT_SLOT_WRISTS, GROUP_WRISTS},
                                                    {EQUIPMENT_SLOT_HANDS, GROUP_HANDS},
                                                    {EQUIPMENT_SLOT_BACK, GROUP_BACK},
                                                    {EQUIPMENT_SLOT_RANGED, GROUP_RANGED}}};

constexpr std::array<char const*, PvpGearMgr::SlotCount> SlotNames = {
    "head",   "neck",   "shoulders", "shirt",     "chest", "waist",     "legs",     "feet",   "wrists", "hands",
    "ring 1", "ring 2", "trinket 1", "trinket 2", "back",  "main hand", "off hand", "ranged", "tabard"};

bool IsBodyArmour(uint32 inventoryType)
{
    switch (inventoryType)
    {
        case INVTYPE_HEAD:
        case INVTYPE_SHOULDERS:
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:
        case INVTYPE_WAIST:
        case INVTYPE_LEGS:
        case INVTYPE_FEET:
        case INVTYPE_WRISTS:
        case INVTYPE_HANDS:
            return true;
        default:
            return false;
    }
}

// The armour type a class wears at the maximum level
uint32 BestArmourSubclass(uint8 cls)
{
    switch (cls)
    {
        case CLASS_WARRIOR:
        case CLASS_PALADIN:
        case CLASS_DEATH_KNIGHT:
            return ITEM_SUBCLASS_ARMOR_PLATE;
        case CLASS_HUNTER:
        case CLASS_SHAMAN:
            return ITEM_SUBCLASS_ARMOR_MAIL;
        case CLASS_ROGUE:
        case CLASS_DRUID:
            return ITEM_SUBCLASS_ARMOR_LEATHER;
        default:
            return ITEM_SUBCLASS_ARMOR_CLOTH;
    }
}

// A body armour piece of the cloth, leather, mail or plate kind (cloaks and misc armour are for every class)
bool IsTypedArmour(ItemTemplate const* proto)
{
    return proto->Class == ITEM_CLASS_ARMOR && IsBodyArmour(proto->InventoryType) &&
           proto->SubClass >= ITEM_SUBCLASS_ARMOR_CLOTH && proto->SubClass <= ITEM_SUBCLASS_ARMOR_PLATE;
}

char const* ClassName(uint8 cls)
{
    switch (cls)
    {
        case CLASS_WARRIOR:
            return "Warrior";
        case CLASS_PALADIN:
            return "Paladin";
        case CLASS_HUNTER:
            return "Hunter";
        case CLASS_ROGUE:
            return "Rogue";
        case CLASS_PRIEST:
            return "Priest";
        case CLASS_DEATH_KNIGHT:
            return "Death Knight";
        case CLASS_SHAMAN:
            return "Shaman";
        case CLASS_MAGE:
            return "Mage";
        case CLASS_WARLOCK:
            return "Warlock";
        case CLASS_DRUID:
            return "Druid";
        default:
            return "?";
    }
}

char const* ArmourName(uint32 subclass)
{
    switch (subclass)
    {
        case ITEM_SUBCLASS_ARMOR_CLOTH:
            return "cloth";
        case ITEM_SUBCLASS_ARMOR_LEATHER:
            return "leather";
        case ITEM_SUBCLASS_ARMOR_MAIL:
            return "mail";
        case ITEM_SUBCLASS_ARMOR_PLATE:
            return "plate";
        default:
            return "?";
    }
}

// CanEquipNewItem results that depend on the bot's state or current (PvE) gear, not on the item: the loadout is
// data, so these do not reject a candidate
bool IsStateDependent(InventoryResult result)
{
    switch (result)
    {
        case EQUIP_ERR_NOT_IN_COMBAT:
        case EQUIP_ERR_CANT_DO_RIGHT_NOW:
        case EQUIP_ERR_YOU_ARE_STUNNED:
        case EQUIP_ERR_YOU_ARE_DEAD:
        case EQUIP_ERR_NOT_DURING_ARENA_MATCH:
        case EQUIP_ERR_NOT_WHILE_DISARMED:
        case EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED:
        case EQUIP_ERR_INVENTORY_FULL:
        case EQUIP_ERR_ITEMS_CANT_BE_SWAPPED:
        case EQUIP_ERR_ITEM_UNIQUE_EQUIPABLE:
        case EQUIP_ERR_ITEM_UNIQUE_EQUIPPABLE_SOCKETED:
        case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_EQUIPPED_EXCEEDED:
        case EQUIP_ERR_ITEM_MAX_LIMIT_CATEGORY_SOCKETED_EXCEEDED:
            return true;
        default:
            return false;
    }
}

// Whether the loadout takes a pick the equip probe answered. The probe refuses a second copy of a unique item the bot
// already wears in the slot (its PvE gear), but the slot can keep that copy, so the pick stays and a base loadout is
// not pushed to a higher step for it (GP47)
bool TakesPick(uint32 pick, uint32 equipped, InventoryResult result)
{
    return pick == equipped || result == EQUIP_ERR_OK || IsStateDependent(result);
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Trim(std::string const& text)
{
    size_t const first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
        return "";

    size_t const last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

std::vector<std::string> Split(std::string const& text, char separator)
{
    std::vector<std::string> parts;
    std::string part;
    std::istringstream in(text);
    while (std::getline(in, part, separator))
    {
        part = Trim(part);
        if (!part.empty())
            parts.push_back(part);
    }

    return parts;
}

// The tier of an item named "<prefix> Gladiator's ...", or NoTier
uint8 TierOfName(std::string const& name, std::vector<std::vector<std::string>> const& tiers)
{
    std::string const lower = Lower(name);
    size_t const pos = lower.find(" gladiator's");
    if (pos == std::string::npos)
        return PvpGearMgr::NoTier;

    std::string const prefix = lower.substr(0, pos);
    for (size_t tier = 0; tier < tiers.size(); ++tier)
        if (std::find(tiers[tier].begin(), tiers[tier].end(), prefix) != tiers[tier].end())
            return static_cast<uint8>(tier);

    return PvpGearMgr::NoTier;
}

// The lower requirement: an offer a bot can buy first, then rating, arena points and honor
bool Cheaper(PvpGearMgr::Offer const& a, PvpGearMgr::Offer const& b)
{
    return std::tie(a.TokenCost, a.Rating, a.ArenaPoints, a.Honor) <
           std::tie(b.TokenCost, b.Rating, b.ArenaPoints, b.Honor);
}

// The usable offers, the lowest requirement per item. stepOf (the open steps' items) set: only its items, which may
// cost items only; null: every PvP offer bought with honor or arena points
std::unordered_map<uint32, PvpGearMgr::Offer const*> BestOffers(std::vector<PvpGearMgr::Offer> const& offers,
                                                                uint32 cap,
                                                                std::unordered_map<uint32, uint8> const* stepOf,
                                                                PvpGearMgr::SkipCounts& skipped)
{
    uint8 const floor = PvpGearMgr::LevelFloor(cap);
    std::unordered_map<uint32, PvpGearMgr::Offer const*> best;
    for (PvpGearMgr::Offer const& offer : offers)
    {
        bool const stepItem = stepOf && stepOf->contains(offer.Entry);
        if (GroupOf(offer.InventoryType) == GROUP_NONE)
            ++skipped.NotEquippable;
        else if (stepOf && !stepItem)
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

PvpGearMgr::CatalogueItem ToCatalogueItem(PvpGearMgr::Offer const& offer, uint8 tier)
{
    PvpGearMgr::CatalogueItem item;
    item.Entry = offer.Entry;
    item.Tier = tier;
    item.InventoryType = offer.InventoryType;
    item.ItemLevel = offer.ItemLevel;
    item.Honor = offer.Honor;
    item.ArenaPoints = offer.ArenaPoints;
    item.Rating = offer.Rating;
    item.CcBreak = offer.CcBreak;
    item.TokenCost = offer.TokenCost;
    return item;
}

void SortCatalogue(std::vector<PvpGearMgr::CatalogueItem>& catalogue)
{
    std::sort(catalogue.begin(), catalogue.end(),
              [](PvpGearMgr::CatalogueItem const& a, PvpGearMgr::CatalogueItem const& b)
              { return std::tie(a.Tier, a.Entry) < std::tie(b.Tier, b.Entry); });
}

bool IsPolearmOrStaff(uint32 entry)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    return proto && proto->Class == ITEM_CLASS_WEAPON &&
           (proto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || proto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF);
}

bool NoCatalogue(ChatHandler* handler)
{
    handler->PSendSysMessage("PvP gear has no catalogue (Playerbots.PvpGear.TierOrder lists no tier, see the log).");
    return true;
}
}  // namespace

std::vector<std::vector<std::string>> PvpGearMgr::ParseTierOrder(std::string const& order)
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

uint8 PvpGearMgr::LevelFloor(uint32 cap)
{
    for (uint32 const previous : {70u, 60u})
        if (cap > previous)
            return static_cast<uint8>(previous + 1);

    return 0;
}

std::vector<PvpGearMgr::CatalogueItem> PvpGearMgr::BuildStepCatalogue(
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
        stepOfTier.push_back(stepOf.at(entry));

    std::sort(stepOfTier.begin(), stepOfTier.end());
    stepOfTier.erase(std::unique(stepOfTier.begin(), stepOfTier.end()), stepOfTier.end());
    std::vector<CatalogueItem> catalogue;
    for (auto const& [entry, offer] : best)
    {
        auto const tier = std::lower_bound(stepOfTier.begin(), stepOfTier.end(), stepOf.at(entry));
        catalogue.push_back(ToCatalogueItem(*offer, static_cast<uint8>(tier - stepOfTier.begin())));
    }

    SortCatalogue(catalogue);
    return catalogue;
}

std::vector<PvpGearMgr::CatalogueItem> PvpGearMgr::BuildCatalogue(std::vector<Offer> const& offers,
                                                                  std::vector<std::vector<std::string>> const& tiers,
                                                                  uint32 cap, SkipCounts& skipped)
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

void PvpGearMgr::Load()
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

    std::string unknownSlots;
    _buyOrder = ParseSlotPriority(sPlayerbotAIConfig.PvpGear.BuySlotPriority, unknownSlots);
    if (!unknownSlots.empty())
        LOG_ERROR("playerbots", "Playerbots.PvpGear.Buy.SlotPriority: unknown slot names left out: {}", unknownSlots);

    _buyStart = static_cast<uint32>(GetEpochTime().count());

    // The vendors' offers in memory, after the progression module took its tier's locked items off them (GP.44), whose
    // extended cost asks for honor, arena points, a rating or items (DBC, no SQL table)
    std::map<std::pair<uint32, uint32>, std::vector<uint32>> costs;  // item, extended cost -> the vendor entries
    for (auto const& [creature, data] : *sObjectMgr->GetCreatureTemplates())
        if (VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(creature))
            for (VendorItem const* vendorItem : items->m_items)
                if (vendorItem && vendorItem->item && vendorItem->ExtendedCost)
                    costs[{vendorItem->item, vendorItem->ExtendedCost}].push_back(creature);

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

        for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
            if (proto->Spells[i].SpellId == static_cast<int32>(CcBreakSpell))
                offer.CcBreak = true;

        offers.push_back(offer);
    }

    // Below tier 12 the progression module's open PvP gear steps, in their order; else the tiers by name prefix
    uint32 const cap = sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL);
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

    _configBaseTier = _baseTier;
    _tiers.assign(_tierNames.size(), {});
    for (CatalogueItem const& item : catalogue)
        _tiers[item.Tier].push_back(item);

    _byEntry.clear();
    for (std::vector<CatalogueItem> const& tier : _tiers)
        for (CatalogueItem const& item : tier)
            _byEntry[item.Entry] = &item;

    _tokenItems.clear();
    for (CatalogueItem const& item : catalogue)
        if (item.TokenCost)
            _tokenItems.push_back(item.Entry);

    // Loadouts WLO6b: the vendors that sell a catalogue item at the price it carries (the cheapest offer), so a bot's
    // pick names a vendor whose row the purchase can use
    _vendorsOf.clear();
    _pvpVendors.clear();
    for (auto const& [key, vendors] : costs)
    {
        auto const found = _byEntry.find(key.first);
        ItemExtendedCostEntry const* cost = sItemExtendedCostStore.LookupEntry(key.second);
        if (found == _byEntry.end() || !cost)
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
    LOG_INFO("server.loading", "PvP gear catalogue: {} items sold by {} vendor entries at their catalogue price",
             _vendorsOf.size(), _pvpVendors.size());

    // The prices no other undercuts in both currencies (sorted by honor: each has fewer arena points than those before)
    std::vector<std::pair<uint32, uint32>> prices;
    for (CatalogueItem const& item : catalogue)
        prices.emplace_back(item.Honor, item.ArenaPoints);

    std::sort(prices.begin(), prices.end());
    _prices.clear();
    for (std::pair<uint32, uint32> const& price : prices)
        if (_prices.empty() || price.second < _prices.back().second)
            _prices.push_back(price);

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
             "rating, {} below level {}, {} not equippable, {} below every tier, {} duplicate offers, {} unknown",
             skipped.TokenCost, skipped.NoPvpCurrency, skipped.ArenaSlot, skipped.LowLevel, LevelFloor(cap),
             skipped.NotEquippable, skipped.NoTier, skipped.Duplicate, unknown);
    if (!steps.empty())
    {
        // GP17's arena team rule reads the same step list: the classes with a set of their own in the catalogue
        std::vector<ContentLocks::PvpStepItem> sets;
        for (CatalogueItem const& item : catalogue)
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry))
                sets.push_back({item.Entry, item.Tier, static_cast<uint16>(proto->AllowableClass)});

        LOG_INFO("server.loading",
                 "PvP gear catalogue: the open PvP gear steps, levels {} to {}: left out {} offers of no open step, {} "
                 "above the level cap; {} items sold for items only (worn, never bought); classes with a set: {} in "
                 "the catalogue, {} by the arena team rule",
                 LevelFloor(cap), cap, skipped.OutsideSteps, skipped.AboveCap, _tokenItems.size(),
                 ContentLocks::PvpSetClasses(sets), ContentLocks::Current().pvpSetClasses);
    }

    // Loadouts WLO8: no loadout rows; a ladder bot gets its loadout in memory at its login on a test server
    _loaded = true;
    LOG_INFO("server.loading", ">> PvP gear: season {}, loadouts in memory only, in {} ms", _season,
             GetMSTimeDiffToNow(oldMSTime));
    if (sPlayerbotAIConfig.PvpGear.BuyEnable)
    {
        std::string order;
        for (uint8 slot : _buyOrder)
            order += (order.empty() ? "" : ", ") + std::string(SlotNames[slot]);

        LOG_INFO("server.loading",
                 "PvP gear buying: every {} min and after rated arena matches, {} bots per tick, saving toward better "
                 "{}; slot order {}",
                 sPlayerbotAIConfig.PvpGear.BuyCheckIntervalMinutes, sPlayerbotAIConfig.PvpGear.BuyBatchPerTick,
                 sPlayerbotAIConfig.PvpGear.BuySaveTowardBetter ? "on" : "off", order);
    }
}

bool PvpGearMgr::IsMaxLevelRandomBot(Player* bot)
{
    if (!bot || !bot->GetSession() || bot->GetLevel() < sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL))
        return false;

    // The account list, not the random bot manager's set: it also holds while a bot logs in
    return sPlayerbotAIConfig.IsInRandomAccountList(bot->GetSession()->GetAccountId());
}

bool PvpGearMgr::IsLadderBot(Player* bot)
{
    if (!IsMaxLevelRandomBot(bot))
        return false;

    // Only the three real slots (LoadoutGrantRules::ARENA_TEAM_SLOTS): the core's fourth reads the honor points
    std::array<uint32, LoadoutGrantRules::ARENA_TEAM_SLOTS> teamIds{};
    for (uint8 slot = 0; slot < LoadoutGrantRules::ARENA_TEAM_SLOTS; ++slot)
        teamIds[slot] = bot->GetArenaTeamId(slot);

    return LoadoutGrantRules::LadderBot(true, teamIds);
}

PvpGearMgr::Loadout const* PvpGearMgr::Find(uint32 guid) const
{
    if (!_pinnedLoadouts.empty())
    {
        auto const pinned = _pinnedLoadouts.find(guid);
        if (pinned != _pinnedLoadouts.end())
            return &pinned->second;
    }

    auto const it = _loadouts.find(guid);
    return it == _loadouts.end() ? nullptr : &it->second;
}

std::vector<uint32> const& PvpGearMgr::VendorsOf(uint32 entry) const
{
    static std::vector<uint32> const none;
    auto const it = _vendorsOf.find(entry);
    return it == _vendorsOf.end() ? none : it->second;
}

void PvpGearMgr::ForgetBot(uint32 guid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::ForgetBot");
    _loadouts.erase(guid);
    _pinnedLoadouts.erase(guid);
    _wallets.erase(guid);
    _unbuyable.erase(guid);
    std::erase(_buyPending, guid);
    std::erase(_buySweep, guid);
}

bool PvpGearMgr::PinLoadout(uint32 copyGuid, uint32 templateGuid)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::PinLoadout");
    auto const it = _loadouts.find(templateGuid);
    if (it == _loadouts.end())
    {
        _pinnedLoadouts.erase(copyGuid);
        return false;
    }

    _pinnedLoadouts[copyGuid] = it->second;
    return true;
}

PvpGearMgr::CatalogueItem const* PvpGearMgr::FindItem(uint32 entry) const
{
    auto const it = _byEntry.find(entry);
    return it == _byEntry.end() ? nullptr : it->second;
}

uint32 PvpGearMgr::MissingSlots(Loadout const& loadout)
{
    uint32 missing = 0;
    for (uint8 slot = 0; slot < SlotCount; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD || loadout[slot].Item)
            continue;

        // A two-hander without Titan's Grip leaves the off hand empty by design
        if (slot == EQUIPMENT_SLOT_OFFHAND)
            if (ItemTemplate const* main = sObjectMgr->GetItemTemplate(loadout[EQUIPMENT_SLOT_MAINHAND].Item))
                if (main->InventoryType == INVTYPE_2HWEAPON)
                    continue;

        ++missing;
    }

    return missing;
}

void PvpGearMgr::OnBotLogin(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::OnBotLogin");
    // Loadouts WLO7/WLO8: the hosting on a test server is the grant of the loadout into the store's set 1
    // (LoadoutStore::LoadFor ran before this, in OnBotLoginInternal); main keeps no loadout (a bot buys its PvP set)
    if (!GrantsPvpSet() || !IsLadderBot(bot))
        return;

    GrantLadderSet(bot, "login");
}

void PvpGearMgr::EnsureLoadout(Player* bot)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    if (_loadouts.contains(guid) || !LoadoutGrantRules::BuildsLoadout(LoadoutStore::WearsPvpSet(guid)))
        return;

    // Memory only (loadouts WLO8): the base tier with the stored PvP set (an earlier grant or purchase, also from
    // before a restart) laid over it, so stored items keep their guids and upgrades (WLO8c: a set with only some
    // catalogue items, e.g. a DB from main, gets the base tier for the other slots; LoadoutGrantRules::StoredSlotsOf)
    std::array<CatalogueItem const*, SlotCount> storedItems{};
    std::array<bool, LoadoutStoreRules::SLOTS> isStored{};
    uint32 stored = 0;
    for (uint8 slot = 0; slot < SlotCount; ++slot)
    {
        Item const* const item = LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot);
        storedItems[slot] = item ? FindItem(item->GetEntry()) : nullptr;
        isStored[slot] = storedItems[slot] != nullptr;
        stored += isStored[slot] ? 1 : 0;
    }

    uint32 filled = 0;
    Loadout loadout = BuildLoadout(bot, _baseTier, _season, filled);
    std::array<bool, LoadoutStoreRules::SLOTS> const take = LoadoutGrantRules::StoredSlotsOf(isStored);
    for (uint8 slot = 0; slot < SlotCount; ++slot)
    {
        if (!take[slot])
            continue;

        CatalogueItem const* const entry = storedItems[slot];
        loadout[slot].Item = entry ? entry->Entry : 0;
        loadout[slot].Tier = entry ? entry->Tier : 0;
        loadout[slot].Season = _season;
    }

    filled = 0;
    for (LoadoutSlot const& slot : loadout)
        filled += slot.Item ? 1 : 0;

    _loadouts[guid] = loadout;
    LOG_DEBUG("playerbots", "PvP gear: {} got a loadout ({} items, {}, {} slots empty)", bot->GetName(), filled,
              stored ? "its stored set" : _tierNames[_baseTier], MissingSlots(loadout));
}

bool PvpGearMgr::GrantsPvpSet() const
{
    auto const role = sPlayerbotAIConfig.Ladder.Role;
    return _loaded && LoadoutGrantRules::TestServer(role == LADDER_ROLE_MAIN, role == LADDER_ROLE_ARENA,
                                                    LabCopyMgr::IsLabServer());
}

bool PvpGearMgr::GrantLadderSet(Player* bot, char const* reason)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::GrantLadderSet");
    uint32 const guid = bot->GetGUID().GetCounter();
    LoadoutGrantRules::GateInput in;
    in.loaded = _loaded;
    in.ladderBot = IsLadderBot(bot);
    auto const role = sPlayerbotAIConfig.Ladder.Role;
    in.mainRole = role == LADDER_ROLE_MAIN;
    in.arenaRole = role == LADDER_ROLE_ARENA;
    in.labServer = LabCopyMgr::IsLabServer();
    in.away = LadderMgr::Instance().IsAway(guid);
    in.wearsPvp = LoadoutStore::WearsPvpSet(guid);
    // A bot that became a ladder bot since its login (a new team) gets its loadout now, as a login would give it
    if (in.loaded && in.ladderBot && GrantsPvpSet())
        EnsureLoadout(bot);

    Loadout const* loadout = Find(guid);
    in.loadout = loadout != nullptr;
    LoadoutGrantRules::Gate const gate = LoadoutGrantRules::GateOf(in);
    if (gate != LoadoutGrantRules::Gate::Grant)
    {
        LOG_DEBUG("playerbots", "Loadout grant (test-only): {} {}: {}", bot->GetName(), reason,
                  LoadoutGrantRules::GateName(gate));
        return false;
    }

    std::array<uint32, LoadoutStoreRules::SLOTS> wanted{};
    static_assert(SlotCount == LoadoutStoreRules::SLOTS);
    for (uint8 slot = 0; slot < SlotCount; ++slot)
        wanted[slot] = (*loadout)[slot].Item;

    ::Loadout::PvpGrant const grant = ::Loadout::GrantPvpSet(bot, wanted);
    // A grant that changes nothing (each match entry of a bot whose set is current) writes nothing
    if (grant.Changed())
        LOG_INFO("playerbots",
                 "Loadout grant (test-only): {} ladder {}: set 1 kept {} added {} replaced {} discarded {} held {}{}",
                 bot->GetName(), reason, grant.kept, grant.added, grant.replaced, grant.discarded, grant.held,
                 grant.refused.empty() ? "" : " refused=" + grant.refused);

    return true;
}

bool PvpGearMgr::OnLoadoutChanged(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::OnLoadoutChanged");
    // Loadouts WLO7: a purchase or a season reset changed the loadout: set 1 follows it (while the PvP set is worn, at
    // the next login or match entry)
    return bot && GrantsPvpSet() && GrantLadderSet(bot, "loadout changed");
}

bool PvpGearMgr::Usable(Player* bot, CatalogueItem const& item) const
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
    if (!proto || bot->CanUseItem(proto) != EQUIP_ERR_OK)
        return false;

    if (IsTypedArmour(proto))
        return proto->SubClass == BestArmourSubclass(bot->getClass());

    // Weapon and shield proficiency (CanUseItem checks it only for a real item)
    uint32 const skill = proto->GetSkill();
    return !skill || bot->GetSkillValue(skill) > 0;
}

PvpGearMgr::Pick PvpGearMgr::Best(Player* bot, StatsWeightCalculator& calc, uint32 groupMask, uint8 slot, uint8 minTier,
                                  std::vector<uint32> const& exclude, int8 ccBreak, uint32 maxRating) const
{
    for (size_t tier = minTier; tier < _tiers.size(); ++tier)
    {
        Pick best;
        bool bestFires = false;
        for (CatalogueItem const& item : _tiers[tier])
        {
            if (!(groupMask & Mask(GroupOf(item.InventoryType))))
                continue;

            if ((ccBreak > 0 && !item.CcBreak) || (ccBreak < 0 && item.CcBreak))
                continue;

            if (item.Rating > maxRating || std::find(exclude.begin(), exclude.end(), item.Entry) != exclude.end() ||
                !Usable(bot, item))
                continue;

            float const score = calc.CalculateItem(item.Entry, 0, slot);
            // Each season sells its bow, crossbow and gun with the same numbers: the one the bot has ammunition for
            bool const fires =
                slot != EQUIPMENT_SLOT_RANGED || !AmmoFit::Disarms(bot, sObjectMgr->GetItemTemplate(item.Entry));
            if (!best.Item || (fires && !bestFires) || (fires == bestFires && score > best.Score))
            {
                best = {&item, score};
                bestFires = fires;
            }
        }

        if (best.Item)
            return best;
    }

    return {};
}

PvpGearMgr::Pick PvpGearMgr::BestEquippable(Player* bot, StatsWeightCalculator& calc, uint32 groupMask, uint8 slot,
                                            uint8 minTier, std::vector<uint32> exclude, int8 ccBreak,
                                            uint32 maxRating) const
{
    for (uint8 attempt = 0; attempt < MaxEquipAttempts; ++attempt)
    {
        // An item the rating allows: from minTier up, else from the tiers below; only then any rating (the Furious
        // weapons are all item level 239 at rating 2350)
        Pick pick = Best(bot, calc, groupMask, slot, minTier, exclude, ccBreak, maxRating);
        for (uint8 tier = minTier; !pick.Item && tier > 0; --tier)
            pick = Best(bot, calc, groupMask, slot, tier - 1, exclude, ccBreak, maxRating);

        if (!pick.Item)
        {
            pick = Best(bot, calc, groupMask, slot, minTier, exclude, ccBreak);
            if (pick.Item)
                LOG_DEBUG("playerbots", "PvP gear: {} has no {} item for its rating {}: took {} (rating {})",
                          bot->GetName(), SlotNames[slot], maxRating, pick.Item->Entry, pick.Item->Rating);
        }

        if (!pick.Item)
            return pick;

        // A check only: the probe item is deleted at once
        uint16 dest = 0;
        InventoryResult const result = bot->CanEquipNewItem(slot, dest, pick.Item->Entry, true);
        Item const* const equipped = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (TakesPick(pick.Item->Entry, equipped ? equipped->GetEntry() : 0, result))
            return pick;

        LOG_DEBUG("playerbots", "PvP gear: {} cannot equip {} in the {} slot (error {}), trying the next",
                  bot->GetName(), pick.Item->Entry, SlotNames[slot], static_cast<uint32>(result));
        exclude.push_back(pick.Item->Entry);
    }

    return {};
}

PvpGearMgr::Loadout PvpGearMgr::BuildLoadout(Player* bot, uint8 tier, uint32 season, uint32& filled) const
{
    Loadout loadout{};
    filled = 0;
    StatsWeightCalculator calc(bot);
    calc.SetPvpSpec(true);
    // Within a tier only what the bot's rating allows (BestEquippable)
    uint32 const rating = bot->GetMaxPersonalArenaRatingRequirement(0);
    auto const put = [&](uint8 slot, Pick const& pick)
    {
        if (!pick.Item)
            return;

        loadout[slot].Item = pick.Item->Entry;
        loadout[slot].Tier = pick.Item->Tier;
        loadout[slot].Season = season;
        ++filled;
    };

    std::vector<uint32> const none;
    for (SlotGroup const& entry : SimpleSlots)
        put(entry.Slot, BestEquippable(bot, calc, Mask(entry.Group), entry.Slot, tier, none, 0, rating));

    Pick const ring = BestEquippable(bot, calc, Mask(GROUP_FINGER), EQUIPMENT_SLOT_FINGER1, tier, none, 0, rating);
    put(EQUIPMENT_SLOT_FINGER1, ring);
    put(EQUIPMENT_SLOT_FINGER2, BestEquippable(bot, calc, Mask(GROUP_FINGER), EQUIPMENT_SLOT_FINGER2, tier,
                                               ring.Item ? std::vector<uint32>{ring.Item->Entry} : none, 0, rating));
    // Trinket 1: the PvP trinket (DT.5: every ladder bot has one, also with a racial that breaks crowd control);
    // trinket 2: another trinket
    put(EQUIPMENT_SLOT_TRINKET1,
        BestEquippable(bot, calc, Mask(GROUP_TRINKET), EQUIPMENT_SLOT_TRINKET1, tier, none, 1, rating));
    put(EQUIPMENT_SLOT_TRINKET2,
        BestEquippable(bot, calc, Mask(GROUP_TRINKET), EQUIPMENT_SLOT_TRINKET2, tier, none, -1, rating));

    // Weapons: a two-hander (with Titan's Grip plus an off-hand weapon) against a main hand plus an off hand
    std::vector<uint32> twoHandExclude;
    bool const titanGrip = bot->CanTitanGrip();
    if (titanGrip)
        for (std::vector<CatalogueItem> const& items : _tiers)
            for (CatalogueItem const& item : items)
                if (GroupOf(item.InventoryType) == GROUP_TWO_HAND && IsPolearmOrStaff(item.Entry))
                    twoHandExclude.push_back(item.Entry);

    Pick const twoHand =
        BestEquippable(bot, calc, Mask(GROUP_TWO_HAND), EQUIPMENT_SLOT_MAINHAND, tier, twoHandExclude, 0, rating);
    Pick twoHandOff;
    if (twoHand.Item && titanGrip)
    {
        twoHandExclude.push_back(twoHand.Item->Entry);
        twoHandOff =
            BestEquippable(bot, calc, Mask(GROUP_TWO_HAND) | Mask(GROUP_ONE_HAND) | Mask(GROUP_OFF_HAND_WEAPON),
                           EQUIPMENT_SLOT_OFFHAND, tier, twoHandExclude, 0, rating);
    }

    Pick const mainHand = BestEquippable(bot, calc, Mask(GROUP_ONE_HAND) | Mask(GROUP_MAIN_HAND),
                                         EQUIPMENT_SLOT_MAINHAND, tier, none, 0, rating);
    uint32 offMask = Mask(GROUP_OFF_HAND_OTHER);
    if (bot->CanDualWield())
        offMask |= Mask(GROUP_ONE_HAND) | Mask(GROUP_OFF_HAND_WEAPON);

    Pick offHand;
    if (mainHand.Item)
        offHand = BestEquippable(bot, calc, offMask, EQUIPMENT_SLOT_OFFHAND, tier,
                                 std::vector<uint32>{mainHand.Item->Entry}, 0, rating);

    float const twoHandScore = twoHand.Score + twoHandOff.Score;
    float const oneHandScore = mainHand.Score + offHand.Score;
    if (twoHand.Item && (!mainHand.Item || twoHandScore >= oneHandScore))
    {
        put(EQUIPMENT_SLOT_MAINHAND, twoHand);
        put(EQUIPMENT_SLOT_OFFHAND, twoHandOff);
    }
    else
    {
        put(EQUIPMENT_SLOT_MAINHAND, mainHand);
        put(EQUIPMENT_SLOT_OFFHAND, offHand);
    }

    return loadout;
}

std::string PvpGearMgr::TierLabel(uint8 tier) const { return tier < _tierNames.size() ? _tierNames[tier] : "?"; }

bool PvpGearMgr::PreviewLoadout(Player* bot, std::string const& tier, Loadout& loadout, std::string& label) const
{
    if (!_loaded)
        return false;

    uint8 index = _configBaseTier;
    if (!tier.empty())
    {
        std::string const prefix = Lower(tier);
        auto const found = std::find_if(_tierNames.begin(), _tierNames.end(),
                                        [&prefix](std::string const& name) { return Lower(name).starts_with(prefix); });
        if (found == _tierNames.end())
            return false;

        index = static_cast<uint8>(found - _tierNames.begin());
    }

    uint32 filled = 0;
    loadout = BuildLoadout(bot, index, _season, filled);
    label = TierLabel(index);
    return true;
}

PvpGearMgr::CatalogueItem const* PvpGearMgr::NextItem(Player* bot, uint32 guid, Loadout const& loadout,
                                                      uint8 slot) const
{
    CatalogueItem const* current = FindItem(loadout[slot].Item);
    if (!current)
        return nullptr;

    uint32 const groupMask = Mask(GroupOf(current->InventoryType));
    int8 const ccBreak = GroupOf(current->InventoryType) == GROUP_TRINKET ? (current->CcBreak ? 1 : -1) : 0;
    // An upgrade is a higher tier or, within the tier, a higher item level (as the buying counts it)
    std::vector<uint32> exclude;
    for (CatalogueItem const& item : _tiers[current->Tier])
        if (item.ItemLevel <= current->ItemLevel)
            exclude.push_back(item.Entry);

    // Rings: never the other ring's item, and ring 2 not the one ring 1 takes next
    if (slot == EQUIPMENT_SLOT_FINGER1 || slot == EQUIPMENT_SLOT_FINGER2)
        exclude.push_back(
            loadout[slot == EQUIPMENT_SLOT_FINGER1 ? EQUIPMENT_SLOT_FINGER2 : EQUIPMENT_SLOT_FINGER1].Item);

    if (slot == EQUIPMENT_SLOT_FINGER2)
        if (CatalogueItem const* first = NextItem(bot, guid, loadout, EQUIPMENT_SLOT_FINGER1))
            exclude.push_back(first->Entry);

    // A step's item sold for items only is worn, never bought
    exclude.insert(exclude.end(), _tokenItems.begin(), _tokenItems.end());

    uint8 const minTier = current->Tier;
    if (bot)
    {
        StatsWeightCalculator calc(bot);
        calc.SetPvpSpec(true);
        // The next upgrade the bot's rating allows; with none, the next one at all
        Pick next =
            Best(bot, calc, groupMask, slot, minTier, exclude, ccBreak, bot->GetMaxPersonalArenaRatingRequirement(0));
        if (!next.Item)
            next = Best(bot, calc, groupMask, slot, minTier, exclude, ccBreak);

        return next.Item;
    }

    // Offline: the cheapest item of the same kind for the bot's class and race
    CharacterCacheEntry const* cache =
        sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(guid));
    ItemTemplate const* currentProto = sObjectMgr->GetItemTemplate(current->Entry);
    if (!cache || !currentProto)
        return nullptr;

    int32 const classMask = 1 << (cache->Class - 1);
    int32 const raceMask = 1 << (cache->Race - 1);
    CatalogueItem const* next = nullptr;
    for (size_t tier = minTier; tier < _tiers.size() && !next; ++tier)
    {
        for (CatalogueItem const& item : _tiers[tier])
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item.Entry);
            if (!proto || !(groupMask & Mask(GroupOf(item.InventoryType))) || (ccBreak > 0 && !item.CcBreak) ||
                (ccBreak < 0 && item.CcBreak) || std::find(exclude.begin(), exclude.end(), item.Entry) != exclude.end())
                continue;

            if (!(proto->AllowableClass & classMask) || !(proto->AllowableRace & raceMask) ||
                proto->Class != currentProto->Class || proto->SubClass != currentProto->SubClass)
                continue;

            if (!next || item.Honor + item.ArenaPoints < next->Honor + next->ArenaPoints)
                next = &item;
        }
    }

    return next;
}

std::string PvpGearMgr::NextUpgrade(Player* bot, uint32 guid, Loadout const& loadout, uint8 slot) const
{
    CatalogueItem const* current = FindItem(loadout[slot].Item);
    if (!current)
        return "not in the catalogue";

    CatalogueItem const* next = NextItem(bot, guid, loadout, slot);
    if (!next)
        return current->Tier + 1u >= _tiers.size() ? "none (top tier)" : "none";

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(next->Entry);
    std::string text = Acore::StringFormat("{} {} ({} {}): {} honor, {} arena points, rating {}", next->Entry,
                                           proto ? proto->Name1 : "?", TierLabel(next->Tier), next->ItemLevel,
                                           next->Honor, next->ArenaPoints, next->Rating);
    if (!bot)
        return text;

    uint32 const rating = bot->GetMaxPersonalArenaRatingRequirement(0);
    if (bot->GetHonorPoints() >= next->Honor && bot->GetArenaPoints() >= next->ArenaPoints && rating >= next->Rating)
        return text + "; affordable now";

    return text + Acore::StringFormat("; not yet (has {} honor, {} arena points, rating {})", bot->GetHonorPoints(),
                                      bot->GetArenaPoints(), rating);
}

bool PvpGearMgr::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::HandleStatusCommand");
    PvpGearMgr& mgr = Instance();
    if (!mgr._loaded)
        return NoCatalogue(handler);

    std::string tiers;
    for (size_t tier = 0; tier < mgr._tiers.size(); ++tier)
        tiers +=
            Acore::StringFormat("{}{} {}", tiers.empty() ? "" : ", ", mgr._tierNames[tier], mgr._tiers[tier].size());

    uint32 online = 0;
    uint32 withLoadout = 0;
    for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        if (!it->second || !IsLadderBot(it->second))
            continue;

        ++online;
        if (mgr.Find(it->second->GetGUID().GetCounter()))
            ++withLoadout;
    }

    handler->PSendSysMessage("PvP gear: season {}, base tier {}; catalogue items per tier: {}", mgr._season,
                             mgr._tierNames[mgr._baseTier], tiers);
    handler->PSendSysMessage(
        "{} loadouts in memory; {} ladder bots online, {} of them with a loadout (a ladder bot is a "
        "random bot at the maximum level in an arena team)",
        mgr._loadouts.size(), online, withLoadout);
    return true;
}

namespace
{
bool ResetUsage(ChatHandler* handler)
{
    handler->SendSysMessage(
        "Usage: .playerbots pvpgear reset [season, default the current + 1] [tier name or its start, default the base "
        "tier]");
    return false;
}
}  // namespace

bool PvpGearMgr::HandleResetCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::HandleResetCommand");
    PvpGearMgr& mgr = Instance();
    if (!mgr._loaded)
        return NoCatalogue(handler);

    // [season] [tier]: the season number (default the current + 1) and the tier the loadouts start at (a tier name or
    // its start, default Playerbots.PvpGear.BaseTier)
    uint32 season = mgr._season + 1;
    uint8 tier = mgr._configBaseTier;
    std::istringstream words(Trim(args ? args : ""));
    for (std::string word; words >> word;)
    {
        if (std::optional<uint32> const number = Acore::StringTo<uint32>(word))
        {
            if (!*number)
                return ResetUsage(handler);

            season = *number;
            continue;
        }

        std::string const prefix = Lower(word);
        auto const found = std::find_if(mgr._tierNames.begin(), mgr._tierNames.end(),
                                        [&prefix](std::string const& name) { return Lower(name).starts_with(prefix); });
        if (found == mgr._tierNames.end())
            return ResetUsage(handler);

        tier = static_cast<uint8>(found - mgr._tierNames.begin());
    }

    std::unordered_map<uint32, Loadout> rebuilt;
    uint32 items = 0;
    uint32 missing = 0;
    for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        Player* bot = it->second;
        if (!bot || !bot->IsInWorld() || !IsLadderBot(bot))
            continue;

        uint32 filled = 0;
        Loadout const loadout = mgr.BuildLoadout(bot, tier, season, filled);
        items += filled;
        missing += MissingSlots(loadout);
        rebuilt.emplace(bot->GetGUID().GetCounter(), loadout);
    }

    uint32 cleared = 0;
    for (auto const& [guid, loadout] : mgr._loadouts)
        if (!rebuilt.contains(guid))
            ++cleared;

    mgr._loadouts = std::move(rebuilt);
    mgr._season = season;
    mgr._baseTier = tier;  // until the restart: the cleared loadouts are rebuilt at this tier (the next reset
                           // without a tier word starts from Playerbots.PvpGear.BaseTier again)

    // On a test server the store's set 1 follows (a bot that wears its PvP set: at its next login or match entry)
    uint32 granted = 0;
    for (auto const& [guid, loadout] : mgr._loadouts)
        if (mgr.OnLoadoutChanged(ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(guid))))
            ++granted;

    std::string const message = Acore::StringFormat(
        "PvP gear season {}: {} online ladder bots set to the tier {} ({} items, {} slots empty, {} bots' stored "
        "set granted); {} other loadouts cleared, rebuilt at the bot's next login. A ladder bot is a random bot at the "
        "maximum level in an arena team.",
        season, mgr._loadouts.size(), mgr._tierNames[tier], items, missing, granted, cleared);
    handler->SendSysMessage(message);
    LOG_INFO("playerbots", "{}", message);
    return true;
}

bool PvpGearMgr::HandleShowCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::HandleShowCommand");
    PvpGearMgr& mgr = Instance();
    if (!mgr._loaded)
        return NoCatalogue(handler);

    std::string const target = Trim(args ? args : "");
    ObjectGuid guid = ObjectGuid::Empty;
    std::string name = target;
    if (std::optional<uint32> const number = Acore::StringTo<uint32>(target))
        guid = ObjectGuid::Create<HighGuid::Player>(*number);
    else if (normalizePlayerName(name))
        guid = sCharacterCache->GetCharacterGuidByName(name);

    if (target.empty() || guid.IsEmpty() || !sCharacterCache->GetCharacterNameByGuid(guid, name))
    {
        handler->PSendSysMessage("Usage: .playerbots pvpgear show <bot name or guid>");
        return false;
    }

    // Looked up per command; the pointer is not kept
    Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
    bool const ladder = bot && IsLadderBot(bot);
    uint32 const low = guid.GetCounter();
    if (ladder)
        mgr.OnBotLogin(bot);  // a ladder bot that joined its team after its login gets its loadout now

    Loadout const* loadout = mgr.Find(low);
    Loadout preview{};
    bool const isPreview = !loadout && bot && !ladder && IsMaxLevelRandomBot(bot);
    if (isPreview)
    {
        uint32 filled = 0;
        preview = mgr.BuildLoadout(bot, mgr._baseTier, mgr._season, filled);
        loadout = &preview;
    }

    CharacterCacheEntry const* cache = sCharacterCache->GetCharacterCacheByGuid(guid);
    uint8 const cls = bot ? bot->getClass() : (cache ? cache->Class : 0);
    if (!loadout)
    {
        handler->PSendSysMessage("{} ({}, {}) has no PvP loadout: {}", name, ClassName(cls), bot ? "online" : "offline",
                                 bot ? "not a ladder bot (a random bot at the maximum level in an arena team)"
                                     : "it is rebuilt at the base tier at the bot's next login");
        return true;
    }

    uint32 items = 0;
    uint32 season = 0;
    for (LoadoutSlot const& data : *loadout)
    {
        if (data.Item)
            ++items;
        season = std::max(season, data.Season);
    }

    handler->PSendSysMessage("{} ({}, {} armour, {}): {} items, {} slots empty, season {}{}", name, ClassName(cls),
                             ArmourName(BestArmourSubclass(cls)), bot ? "online" : "offline", items,
                             MissingSlots(*loadout), season,
                             isPreview ? "; a preview at the base tier, not stored (not a ladder bot)" : "");
    for (uint8 slot = 0; slot < SlotCount; ++slot)
    {
        LoadoutSlot const& data = (*loadout)[slot];
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
            continue;

        if (!data.Item)
        {
            handler->PSendSysMessage("  {}: empty", SlotNames[slot]);
            continue;
        }

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(data.Item);
        std::string kind = "?";
        if (proto && IsTypedArmour(proto))
            kind = ArmourName(proto->SubClass);
        else if (proto && proto->Class == ITEM_CLASS_WEAPON)
            kind = Acore::StringFormat("weapon {}", proto->SubClass);
        else if (proto)
            kind = Acore::StringFormat("class {}.{}", proto->Class, proto->SubClass);

        handler->PSendSysMessage("  {}: {} {} ({} {}, {}); next: {}", SlotNames[slot], data.Item,
                                 proto ? proto->Name1 : "?", mgr.TierLabel(data.Tier), proto ? proto->ItemLevel : 0,
                                 kind, mgr.NextUpgrade(bot, low, *loadout, slot));
    }

    return true;
}

bool PvpGearMgr::HandleCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::HandleCheckCommand");
    PvpGearMgr& mgr = Instance();
    if (!mgr._loaded)
        return NoCatalogue(handler);

    uint32 count = DefaultCheckCount;
    std::istringstream in(args ? args : "");
    std::string countText;
    std::string scope;
    in >> countText >> scope;
    bool const all = scope == "all";
    if (!countText.empty())
    {
        std::optional<uint32> const number = Acore::StringTo<uint32>(countText);
        if (!number || !*number || *number > MaxCheckCount || (!scope.empty() && !all))
        {
            handler->PSendSysMessage("Usage: .playerbots pvpgear check [count 1-{}, default {}] [all]", MaxCheckCount,
                                     DefaultCheckCount);
            return false;
        }
        count = *number;
    }

    uint32 bots = 0;
    uint32 noLoadout = 0;
    uint32 items = 0;
    uint32 ok = 0;
    uint32 stateDependent = 0;
    uint32 failed = 0;
    uint32 wrongArmour = 0;
    uint32 missing = 0;
    uint32 classMask = 0;
    uint32 previews = 0;
    std::map<uint32, uint32> stateCodes;
    for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        Player* bot = it->second;
        if (bots >= count)
            break;

        if (!bot || !bot->IsInWorld())
            continue;

        bool const ladder = IsLadderBot(bot);
        if (!ladder && !(all && IsMaxLevelRandomBot(bot)))
            continue;

        ++bots;
        Loadout const* loadout = mgr.Find(bot->GetGUID().GetCounter());
        Loadout preview{};
        if (!ladder)
        {
            uint32 filled = 0;
            preview = mgr.BuildLoadout(bot, mgr._baseTier, mgr._season, filled);
            loadout = &preview;
            ++previews;
        }

        if (!loadout)
        {
            ++noLoadout;
            handler->PSendSysMessage("  {} ({}): no loadout", bot->GetName(), ClassName(bot->getClass()));
            continue;
        }

        classMask |= 1u << bot->getClass();
        uint32 botItems = 0;
        uint32 botOk = 0;
        uint32 botState = 0;
        uint32 botWrong = 0;
        std::string failures;
        for (uint8 slot = 0; slot < SlotCount; ++slot)
        {
            uint32 const entry = (*loadout)[slot].Item;
            if (!entry)
                continue;

            ++botItems;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
            if (proto && IsTypedArmour(proto) && proto->SubClass != BestArmourSubclass(bot->getClass()))
                ++botWrong;

            // A check only: the probe item is deleted at once
            uint16 dest = 0;
            InventoryResult const result = bot->CanEquipNewItem(slot, dest, entry, true);
            if (result == EQUIP_ERR_OK)
                ++botOk;
            else if (IsStateDependent(result))
            {
                ++botState;
                ++stateCodes[static_cast<uint32>(result)];
            }
            else
                failures +=
                    Acore::StringFormat(" {} {} (error {})", SlotNames[slot], entry, static_cast<uint32>(result));
        }

        uint32 const botMissing = MissingSlots(*loadout);
        uint32 const botFailed = botItems - botOk - botState;
        items += botItems;
        ok += botOk;
        stateDependent += botState;
        failed += botFailed;
        wrongArmour += botWrong;
        missing += botMissing;
        handler->PSendSysMessage(
            "  {} ({}{}): {} items, {} slots empty, CanEquipNewItem ok {}, state-dependent {}, "
            "failed {}{}, wrong armour type {}",
            bot->GetName(), ClassName(bot->getClass()), ladder ? "" : ", preview", botItems, botMissing, botOk,
            botState, botFailed, failures, botWrong);
    }

    uint32 classes = 0;
    for (uint32 mask = classMask; mask; mask &= mask - 1)
        ++classes;

    std::string codes;
    for (auto const& [code, number] : stateCodes)
        codes += Acore::StringFormat("{}error {} x{}", codes.empty() ? "" : ", ", code, number);

    std::string const summary = Acore::StringFormat(
        "PvP gear check: {} online bots ({} previews of non-ladder bots, {} classes), {} without a loadout; {} items, "
        "{} slots empty; CanEquipNewItem ok {}, state-dependent {} ({}), failed {}; wrong armour type {}",
        bots, previews, classes, noLoadout, items, missing, ok, stateDependent, codes.empty() ? "none" : codes, failed,
        wrongArmour);
    handler->SendSysMessage(summary);
    LOG_INFO("playerbots", "{}", summary);
    return true;
}

namespace
{
// The default slot priority: the weapon first, then the slots with the most stats
constexpr std::array<uint8, FillableSlots> DefaultBuyOrder = {
    EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND,   EQUIPMENT_SLOT_CHEST,    EQUIPMENT_SLOT_LEGS,
    EQUIPMENT_SLOT_HEAD,     EQUIPMENT_SLOT_SHOULDERS, EQUIPMENT_SLOT_HANDS,    EQUIPMENT_SLOT_FEET,
    EQUIPMENT_SLOT_WAIST,    EQUIPMENT_SLOT_WRISTS,    EQUIPMENT_SLOT_BACK,     EQUIPMENT_SLOT_NECK,
    EQUIPMENT_SLOT_FINGER1,  EQUIPMENT_SLOT_FINGER2,   EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2,
    EQUIPMENT_SLOT_RANGED};

struct SlotWord
{
    char const* Name;
    std::array<uint8, 2> Slots;  // NoSlot: unused
};

constexpr std::array<SlotWord, 14> SlotWords = {{
    {"weapon", {EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND}},
    {"ranged", {EQUIPMENT_SLOT_RANGED, PvpGearMgr::NoSlot}},
    {"head", {EQUIPMENT_SLOT_HEAD, PvpGearMgr::NoSlot}},
    {"neck", {EQUIPMENT_SLOT_NECK, PvpGearMgr::NoSlot}},
    {"shoulders", {EQUIPMENT_SLOT_SHOULDERS, PvpGearMgr::NoSlot}},
    {"chest", {EQUIPMENT_SLOT_CHEST, PvpGearMgr::NoSlot}},
    {"waist", {EQUIPMENT_SLOT_WAIST, PvpGearMgr::NoSlot}},
    {"legs", {EQUIPMENT_SLOT_LEGS, PvpGearMgr::NoSlot}},
    {"feet", {EQUIPMENT_SLOT_FEET, PvpGearMgr::NoSlot}},
    {"wrists", {EQUIPMENT_SLOT_WRISTS, PvpGearMgr::NoSlot}},
    {"hands", {EQUIPMENT_SLOT_HANDS, PvpGearMgr::NoSlot}},
    {"back", {EQUIPMENT_SLOT_BACK, PvpGearMgr::NoSlot}},
    {"rings", {EQUIPMENT_SLOT_FINGER1, EQUIPMENT_SLOT_FINGER2}},
    {"trinkets", {EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2}},
}};

constexpr uint32 MaxRecentPurchases = 200;
constexpr uint32 DefaultStatsCount = 20;
constexpr uint32 RatingBandWidth = 200;
constexpr uint32 RatingBands = 11;  // 0-199 ... 1800-1999, 2000+
constexpr uint32 MaxGrant = 1000000;

// World thread: the players of a rated arena match that ended get a buy check (GUIDs only; re-resolved there)
class PvpGearBuyCheckOperation : public PlayerbotOperation
{
public:
    explicit PvpGearBuyCheckOperation(std::vector<uint32> guids) : _guids(std::move(guids)) {}

    bool Execute() override
    {
        PvpGearMgr::Instance().AddBuyChecks(_guids, true);
        return true;
    }

    std::string GetName() const override { return "PvpGearBuyCheck"; }

private:
    std::vector<uint32> _guids;
};

// World thread: a match entry's grant (PvpGearMgr::QueueGrant), queued before the swap's converge; the bot is found
// also while it is between maps
class PvpGearGrantOperation : public PlayerbotOperation
{
public:
    explicit PvpGearGrantOperation(ObjectGuid botGuid) : _botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(_botGuid);
        if (!bot)
            return false;

        PvpGearMgr::Instance().GrantLadderSet(bot, "match");
        return true;
    }

    ObjectGuid GetBotGuid() const override { return _botGuid; }

    std::string GetName() const override { return "PvpGearGrant"; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(_botGuid) != nullptr; }

private:
    ObjectGuid _botGuid;
};

// The bot's honor and arena points as they are in memory (capped by the core's setters)
void AppendCurrency(CharacterDatabaseTransaction& transaction, Player* bot)
{
    CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(CHAR_UDP_CHAR_HONOR_POINTS);
    stmt->SetData(0, bot->GetHonorPoints());
    stmt->SetData(1, bot->GetGUID().GetCounter());
    transaction->Append(stmt);
    stmt = CharacterDatabase.GetPreparedStatement(CHAR_UDP_CHAR_ARENA_POINTS);
    stmt->SetData(0, bot->GetArenaPoints());
    stmt->SetData(1, bot->GetGUID().GetCounter());
    transaction->Append(stmt);
}

// WLO.15: what this server's PvP purchases have spent of the bot's points (lasting events in its playerbots DB, from
// the cache the login preloads on the world thread)
LoadoutGrantRules::Spent SpentOf(uint32 guid)
{
    LoadoutGrantRules::Spent spent;
    spent.Honor = sRandomPlayerbotMgr.GetValue(guid, LoadoutGrantRules::SpentEvent[0]);
    spent.ArenaPoints = sRandomPlayerbotMgr.GetValue(guid, LoadoutGrantRules::SpentEvent[1]);
    return spent;
}

// Only a raised total is written (a value of 0 would delete the row); the events are exempt from SetValue's day of
// validity, as the talent stamps are (RandomPlayerbotMgr::CopyEventLocked)
void SaveSpent(uint32 guid, LoadoutGrantRules::Spent const& before, LoadoutGrantRules::Spent const& after)
{
    if (after.Honor != before.Honor)
        sRandomPlayerbotMgr.SetValue(guid, LoadoutGrantRules::SpentEvent[0], after.Honor);

    if (after.ArenaPoints != before.ArenaPoints)
        sRandomPlayerbotMgr.SetValue(guid, LoadoutGrantRules::SpentEvent[1], after.ArenaPoints);
}

// The virtual wallet of a test server: the points less the spent total, never below 0
PvpGearMgr::Wallet VirtualWallet(Player* bot, LoadoutGrantRules::Spent const& spent)
{
    PvpGearMgr::Wallet wallet;
    wallet.Honor = LoadoutGrantRules::WalletOf(bot->GetHonorPoints(), spent.Honor);
    wallet.ArenaPoints = LoadoutGrantRules::WalletOf(bot->GetArenaPoints(), spent.ArenaPoints);
    return wallet;
}
}  // namespace

std::vector<uint8> PvpGearMgr::ParseSlotPriority(std::string const& text, std::string& unknown)
{
    std::vector<uint8> order;
    auto const add = [&order](uint8 slot)
    {
        if (slot != NoSlot && std::find(order.begin(), order.end(), slot) == order.end())
            order.push_back(slot);
    };

    unknown.clear();
    for (std::string const& part : Split(text, ','))
    {
        std::string const word = Lower(Trim(part));
        if (word.empty())
            continue;

        bool found = false;
        for (SlotWord const& entry : SlotWords)
        {
            if (word != entry.Name)
                continue;

            for (uint8 slot : entry.Slots)
                add(slot);
            found = true;
        }

        for (uint8 slot = 0; slot < SlotCount && !found; ++slot)
        {
            if (slot != EQUIPMENT_SLOT_BODY && slot != EQUIPMENT_SLOT_TABARD && word == SlotNames[slot])
            {
                add(slot);
                found = true;
            }
        }

        if (!found)
            unknown += (unknown.empty() ? "" : ", ") + word;
    }

    for (uint8 slot : DefaultBuyOrder)
        add(slot);

    return order;
}

std::vector<PvpGearMgr::Purchase> PvpGearMgr::DecideBuys(std::vector<BuySlot> const& slots, Wallet& wallet,
                                                         uint32 rating, bool saveTowardBetter)
{
    std::array<uint32, SlotCount> entries{};
    for (BuySlot const& slot : slots)
        if (slot.Slot < SlotCount)
            entries[slot.Slot] = slot.Current;

    auto const key = [](BuyCandidate const& candidate)
    { return std::make_tuple(candidate.Tier, candidate.Score, candidate.ItemLevel); };
    uint32 heldHonor = 0;  // kept for the targets of earlier slots (never more than the wallet)
    uint32 heldArenaPoints = 0;
    std::vector<Purchase> purchases;
    for (BuySlot const& slot : slots)
    {
        if (slot.Slot >= SlotCount)
            continue;

        uint32 const freeHonor = wallet.Honor - heldHonor;
        uint32 const freeArenaPoints = wallet.ArenaPoints - heldArenaPoints;
        uint32 const pairEntry = slot.Pair < SlotCount ? entries[slot.Pair] : 0;
        BuyCandidate const* target = nullptr;      // the best upgrade the rating allows
        BuyCandidate const* affordable = nullptr;  // the best one the wallet pays without a saved currency
        for (BuyCandidate const& candidate : slot.Candidates)
        {
            if (!candidate.Entry || candidate.Rating > rating || (pairEntry && candidate.Entry == pairEntry))
                continue;

            // Never down, never sideways: a higher tier, or a higher item level within the tier
            if (slot.Current &&
                std::tie(candidate.Tier, candidate.ItemLevel) <= std::tie(slot.CurrentTier, slot.CurrentLevel))
                continue;

            if (!target || key(candidate) > key(*target))
                target = &candidate;

            bool const payable = candidate.Honor <= freeHonor && candidate.ArenaPoints <= freeArenaPoints;
            if (payable && (!affordable || key(candidate) > key(*affordable)))
                affordable = &candidate;
        }

        if (!target)
            continue;

        // Saving toward the target: nothing lesser here, and the later slots spend only what is left after its price.
        // A target that needs a currency of which nothing is left is not saved toward, so honor still buys the honor
        // items while a bot has no arena points (none come in with Arena.AutoDistributePoints = 0)
        bool const reachable = (!target->Honor || freeHonor) && (!target->ArenaPoints || freeArenaPoints);
        if (saveTowardBetter && reachable && (!affordable || key(*affordable) < key(*target)))
        {
            heldHonor += std::min(target->Honor, freeHonor);
            heldArenaPoints += std::min(target->ArenaPoints, freeArenaPoints);
            continue;
        }

        if (!affordable)
            continue;

        wallet.Honor -= affordable->Honor;
        wallet.ArenaPoints -= affordable->ArenaPoints;
        entries[slot.Slot] = affordable->Entry;
        Purchase purchase;
        purchase.Slot = slot.Slot;
        purchase.Old = slot.Current;
        purchase.Entry = affordable->Entry;
        purchase.Tier = affordable->Tier;
        purchase.Honor = affordable->Honor;
        purchase.ArenaPoints = affordable->ArenaPoints;
        purchases.push_back(purchase);
    }

    return purchases;
}

void PvpGearMgr::QueueMatchEnd(Battleground* bg)
{
    // Loadouts WLO8: the ladder's buying feeds the test-only grant; on main a bot buys at a PvP vendor (LoadoutBuy)
    if (!sPlayerbotAIConfig.PvpGear.BuyEnable || !Instance().GrantsPvpSet() || !bg || !bg->isArena() || !bg->isRated())
        return;

    // Map thread: GUIDs only; the world thread re-resolves them and keeps the ladder bots
    std::vector<uint32> guids;
    for (auto const& [guid, player] : bg->GetPlayers())
        guids.push_back(guid.GetCounter());

    if (!guids.empty())
        PlayerbotWorldThreadProcessor::instance().QueueOperation(
            std::make_unique<PvpGearBuyCheckOperation>(std::move(guids)));
}

void PvpGearMgr::QueueGrant(Player* bot)
{
    if (!Instance().GrantsPvpSet() || !IsLadderBot(bot))
        return;

    PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<PvpGearGrantOperation>(bot->GetGUID()));
}

void PvpGearMgr::AddBuyChecks(std::vector<uint32> const& guids, bool matchEnd)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::AddBuyChecks");
    if (matchEnd)
    {
        ++_ratedMatchEnds;
        _matchEndPlayers += guids.size();
    }

    for (uint32 guid : guids)
        if (std::find(_buyPending.begin(), _buyPending.end(), guid) == _buyPending.end())
            _buyPending.push_back(guid);
}

void PvpGearMgr::Update(uint32 diff) { UpdateBuys(diff); }

void PvpGearMgr::UpdateBuys(uint32 diff)
{
    if (!sPlayerbotAIConfig.PvpGear.BuyEnable || !GrantsPvpSet())
        return;

    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::UpdateBuys");
    uint32 budget = std::max<uint32>(sPlayerbotAIConfig.PvpGear.BuyBatchPerTick, 1);
    // The bots of the rated matches that ended first, then the timer's pass over the online ladder bots
    while (budget && !_buyPending.empty())
    {
        uint32 const guid = _buyPending.back();
        _buyPending.pop_back();
        CheckBuys(guid);
        ++_queuedChecks;
        --budget;
    }

    _buyTimer += diff;
    if (_buySweep.empty())
    {
        if (_buyTimer < sPlayerbotAIConfig.PvpGear.BuyCheckIntervalMinutes * MINUTE * IN_MILLISECONDS)
            return;

        _buyTimer = 0;
        for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
            if (it->second && IsLadderBot(it->second))
                _buySweep.push_back(it->second->GetGUID().GetCounter());
    }

    while (budget && !_buySweep.empty())
    {
        uint32 const guid = _buySweep.back();
        _buySweep.pop_back();
        CheckBuys(guid);
        ++_timerChecks;
        --budget;
    }
}

void PvpGearMgr::NoteWallet(uint32 guid, Wallet const& now, bool countIncome)
{
    auto const [it, added] = _wallets.try_emplace(guid, now);
    if (added)
        return;

    if (countIncome)
    {
        if (now.Honor > it->second.Honor)
            _incomeHonor += now.Honor - it->second.Honor;

        if (now.ArenaPoints > it->second.ArenaPoints)
            _incomeArenaPoints += now.ArenaPoints - it->second.ArenaPoints;
    }

    it->second = now;
}

std::vector<PvpGearMgr::Purchase> PvpGearMgr::DecideCheckedBuys(std::vector<BuySlot>& slots, Wallet& wallet,
                                                                uint32 rating, bool saveTowardBetter,
                                                                std::function<bool(Purchase const&)> const& equippable,
                                                                std::vector<uint32>& rejected)
{
    auto const isRejected = [&rejected](uint32 entry)
    { return std::find(rejected.begin(), rejected.end(), entry) != rejected.end(); };
    Wallet const start = wallet;
    std::vector<Purchase> purchases;
    for (uint8 attempt = 0; attempt < MaxEquipAttempts; ++attempt)
    {
        wallet = start;
        purchases = DecideBuys(slots, wallet, rating, saveTowardBetter);
        size_t const before = rejected.size();
        for (Purchase const& purchase : purchases)
            if (!equippable(purchase))
                rejected.push_back(purchase.Entry);

        if (rejected.size() == before)
            return purchases;

        for (BuySlot& slot : slots)
            slot.Candidates.erase(
                std::remove_if(slot.Candidates.begin(), slot.Candidates.end(),
                               [&isRejected](BuyCandidate const& candidate) { return isRejected(candidate.Entry); }),
                slot.Candidates.end());
    }

    // Still a rejection in the last attempt: only the purchases that passed (a part of a set the wallet pays)
    wallet = start;
    std::vector<Purchase> checked;
    for (Purchase const& purchase : purchases)
    {
        if (isRejected(purchase.Entry))
            continue;

        wallet.Honor -= purchase.Honor;
        wallet.ArenaPoints -= purchase.ArenaPoints;
        checked.push_back(purchase);
    }

    return checked;
}

std::vector<PvpGearMgr::BuySlot> PvpGearMgr::BuildBuySlots(Player* bot, Loadout const& loadout, uint32 rating) const
{
    std::vector<uint8> order = _buyOrder;
    if (bot->getClass() == CLASS_HUNTER)
    {
        // A hunter's weapon is the ranged one: it takes the place before the main hand
        order.erase(std::remove(order.begin(), order.end(), static_cast<uint8>(EQUIPMENT_SLOT_RANGED)), order.end());
        order.insert(std::find(order.begin(), order.end(), static_cast<uint8>(EQUIPMENT_SLOT_MAINHAND)),
                     static_cast<uint8>(EQUIPMENT_SLOT_RANGED));
    }

    StatsWeightCalculator calc(bot);
    calc.SetPvpSpec(true);
    bool const titanGrip = bot->CanTitanGrip();
    auto const unbuyable = _unbuyable.find(bot->GetGUID().GetCounter());
    auto const leftOut = [&unbuyable, this](uint32 entry)
    {
        return unbuyable != _unbuyable.end() &&
               std::find(unbuyable->second.begin(), unbuyable->second.end(), entry) != unbuyable->second.end();
    };
    std::vector<BuySlot> slots;
    for (uint8 slot : order)
    {
        // Empty, or not in the catalogue (a changed tier order): nothing to upgrade; a reset rebuilds it
        CatalogueItem const* current = FindItem(loadout[slot].Item);
        if (!current)
            continue;

        BuySlot entry;
        entry.Slot = slot;
        entry.Current = current->Entry;
        entry.CurrentTier = current->Tier;
        entry.CurrentLevel = current->ItemLevel;
        if (slot == EQUIPMENT_SLOT_FINGER1)
            entry.Pair = EQUIPMENT_SLOT_FINGER2;
        else if (slot == EQUIPMENT_SLOT_FINGER2)
            entry.Pair = EQUIPMENT_SLOT_FINGER1;
        else if (slot == EQUIPMENT_SLOT_OFFHAND)
            entry.Pair = EQUIPMENT_SLOT_MAINHAND;

        // The same kind of item: no switch between a two-hander and one-handers; trinket 1 stays the PvP trinket
        uint8 const group = GroupOf(current->InventoryType);
        uint32 groupMask = Mask(group);
        if (slot == EQUIPMENT_SLOT_MAINHAND && (group == GROUP_ONE_HAND || group == GROUP_MAIN_HAND))
            groupMask = Mask(GROUP_ONE_HAND) | Mask(GROUP_MAIN_HAND);
        else if (slot == EQUIPMENT_SLOT_OFFHAND && (group == GROUP_ONE_HAND || group == GROUP_OFF_HAND_WEAPON))
            groupMask = Mask(GROUP_ONE_HAND) | Mask(GROUP_OFF_HAND_WEAPON);

        int8 const ccBreak = group == GROUP_TRINKET ? (current->CcBreak ? 1 : -1) : 0;
        for (size_t tier = current->Tier; tier < _tiers.size(); ++tier)
        {
            for (CatalogueItem const& item : _tiers[tier])
            {
                if (!(groupMask & Mask(GroupOf(item.InventoryType))) || item.Rating > rating || item.TokenCost ||
                    std::tie(item.Tier, item.ItemLevel) <= std::tie(current->Tier, current->ItemLevel))
                    continue;

                if ((ccBreak > 0 && !item.CcBreak) || (ccBreak < 0 && item.CcBreak) ||
                    (titanGrip && group == GROUP_TWO_HAND && IsPolearmOrStaff(item.Entry)) || !Usable(bot, item) ||
                    leftOut(item.Entry))
                    continue;

                BuyCandidate candidate;
                candidate.Entry = item.Entry;
                candidate.Tier = item.Tier;
                candidate.ItemLevel = item.ItemLevel;
                candidate.Honor = item.Honor;
                candidate.ArenaPoints = item.ArenaPoints;
                candidate.Rating = item.Rating;
                candidate.Score = calc.CalculateItem(item.Entry, 0, slot);
                entry.Candidates.push_back(candidate);
            }
        }

        // Also without candidates: the pair rule needs every slot's entry
        slots.push_back(std::move(entry));
    }

    return slots;
}

uint32 PvpGearMgr::CheckBuys(uint32 guid)
{
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid));
    if (!bot || !bot->IsInWorld() || !GrantsPvpSet() || !IsLadderBot(bot))
        return 0;

    LoadoutGrantRules::Spent const spentBefore = SpentOf(guid);
    Wallet wallet = VirtualWallet(bot, spentBefore);
    NoteWallet(guid, wallet, true);
    // Not even the cheapest catalogue price: no candidates to build (every item costs honor or arena points)
    if (std::none_of(_prices.begin(), _prices.end(), [&wallet](std::pair<uint32, uint32> const& price)
                     { return price.first <= wallet.Honor && price.second <= wallet.ArenaPoints; }))
        return 0;

    EnsureLoadout(bot);
    auto const found = _loadouts.find(guid);
    if (found == _loadouts.end())
        return 0;

    // The vendor's rule: the best of min(personal rating, team rating) over the bot's arena teams
    uint32 const rating = bot->GetMaxPersonalArenaRatingRequirement(0);
    std::vector<BuySlot> slots = BuildBuySlots(bot, found->second, rating);
    auto const equippable = [bot](Purchase const& purchase)
    {
        // A check only: the probe item is deleted at once
        uint16 dest = 0;
        InventoryResult const result = bot->CanEquipNewItem(purchase.Slot, dest, purchase.Entry, true);
        if (result == EQUIP_ERR_OK || IsStateDependent(result))
            return true;

        LOG_DEBUG("playerbots", "PvP gear buy: {} cannot equip {} in the {} slot (error {}), left out for good",
                  bot->GetName(), purchase.Entry, SlotNames[purchase.Slot], static_cast<uint32>(result));
        return false;
    };
    std::vector<uint32> rejected;
    std::vector<Purchase> const purchases =
        DecideCheckedBuys(slots, wallet, rating, sPlayerbotAIConfig.PvpGear.BuySaveTowardBetter, equippable, rejected);
    if (!rejected.empty())
    {
        std::vector<uint32>& unbuyable = _unbuyable[guid];
        unbuyable.insert(unbuyable.end(), rejected.begin(), rejected.end());
    }

    if (purchases.empty())
        return 0;

    // The prices go into the spent total (async event writes), the points stay; the loadout is memory only (WLO8)
    Loadout& loadout = found->second;
    LoadoutGrantRules::Spent spent = spentBefore;
    uint32 const now = static_cast<uint32>(GetEpochTime().count());
    uint32 bought = 0;
    for (Purchase const& purchase : purchases)
    {
        CatalogueItem const* item = FindItem(purchase.Entry);
        spent = LoadoutGrantRules::Paid(spent, purchase.Honor, purchase.ArenaPoints);
        LoadoutSlot& data = loadout[purchase.Slot];
        data.Item = purchase.Entry;
        data.Tier = purchase.Tier;
        data.Season = _season;
        data.BoughtAt = now;

        ++bought;
        ++_purchases;
        _spentHonor += purchase.Honor;
        _spentArenaPoints += purchase.ArenaPoints;
        LOG_INFO("playerbots",
                 "PvP gear buy: {} {} {} -> {} ({}) cost {} honor {} arena points, rating {} (needs {}), left {}/{}",
                 bot->GetName(), SlotNames[purchase.Slot], purchase.Old, purchase.Entry, TierLabel(purchase.Tier),
                 purchase.Honor, purchase.ArenaPoints, rating, item ? item->Rating : 0,
                 LoadoutGrantRules::WalletOf(bot->GetHonorPoints(), spent.Honor),
                 LoadoutGrantRules::WalletOf(bot->GetArenaPoints(), spent.ArenaPoints));

        PurchaseRecord record;
        record.Bot = bot->GetName();
        record.Slot = purchase.Slot;
        record.Old = purchase.Old;
        record.Entry = purchase.Entry;
        record.Tier = purchase.Tier;
        record.Honor = purchase.Honor;
        record.ArenaPoints = purchase.ArenaPoints;
        record.Rating = rating;
        record.At = now;
        _recent.push_back(record);
        if (_recent.size() > MaxRecentPurchases)
            _recent.pop_front();
    }

    if (!bought)
        return 0;

    SaveSpent(guid, spentBefore, spent);
    NoteWallet(guid, VirtualWallet(bot, spent), false);
    // The store's set 1 takes the bought items (a bot that wears its PvP set: at its next login or match entry)
    OnLoadoutChanged(bot);
    return bought;
}

bool PvpGearMgr::HandleStatsCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::HandleStatsCommand");
    PvpGearMgr& mgr = Instance();
    if (!mgr._loaded)
        return NoCatalogue(handler);

    uint32 count = DefaultStatsCount;
    std::string const text = Trim(args ? args : "");
    if (!text.empty())
    {
        std::optional<uint32> const number = Acore::StringTo<uint32>(text);
        if (!number || *number > MaxRecentPurchases)
        {
            handler->PSendSysMessage("Usage: .playerbots pvpgear stats [purchases to list 0-{}, default {}]",
                                     MaxRecentPurchases, DefaultStatsCount);
            return false;
        }
        count = *number;
    }

    struct Band
    {
        uint32 Bots = 0;
        uint64 ItemLevels = 0;
        uint32 Items = 0;
        std::vector<uint32> Tiers;
    };
    std::vector<Band> bands(RatingBands);
    for (Band& band : bands)
        band.Tiers.assign(mgr._tiers.size(), 0);

    uint32 online = 0;
    uint64 honor = 0;
    uint64 arenaPoints = 0;
    for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
    {
        Player* bot = it->second;
        if (!bot || !bot->IsInWorld() || !IsLadderBot(bot))
            continue;

        ++online;
        honor += bot->GetHonorPoints();
        arenaPoints += bot->GetArenaPoints();
        Loadout const* loadout = mgr.Find(bot->GetGUID().GetCounter());
        if (!loadout)
            continue;

        uint32 const rating = bot->GetMaxPersonalArenaRatingRequirement(0);
        Band& band = bands[std::min<uint32>(rating / RatingBandWidth, RatingBands - 1)];
        ++band.Bots;
        uint8 lowest = NoTier;
        for (LoadoutSlot const& data : *loadout)
        {
            CatalogueItem const* item = mgr.FindItem(data.Item);
            if (!item)
                continue;

            lowest = std::min(lowest, item->Tier);
            band.ItemLevels += item->ItemLevel;
            ++band.Items;
        }

        if (lowest != NoTier)
            ++band.Tiers[lowest];
    }

    handler->PSendSysMessage(
        "PvP gear stats: buying {} (every {} min, {} bots per tick, saving toward better {}); {} online ladder bots, "
        "mean {:.0f} honor and {:.0f} arena points",
        sPlayerbotAIConfig.PvpGear.BuyEnable ? "on" : "off", sPlayerbotAIConfig.PvpGear.BuyCheckIntervalMinutes,
        sPlayerbotAIConfig.PvpGear.BuyBatchPerTick, sPlayerbotAIConfig.PvpGear.BuySaveTowardBetter ? "on" : "off",
        online, online ? static_cast<double>(honor) / online : 0.0,
        online ? static_cast<double>(arenaPoints) / online : 0.0);
    handler->SendSysMessage(
        "By rating band (the best min(personal, team) rating over the bot's arena teams; tier = the lowest tier among "
        "the filled slots; ilvl = the mean item level of the loadout):");
    for (uint32 index = 0; index < RatingBands; ++index)
    {
        Band const& band = bands[index];
        if (!band.Bots)
            continue;

        std::string tiers;
        for (size_t tier = 0; tier < band.Tiers.size(); ++tier)
            if (band.Tiers[tier])
                tiers += Acore::StringFormat("{}{} {}", tiers.empty() ? "" : ", ",
                                             mgr.TierLabel(static_cast<uint8>(tier)), band.Tiers[tier]);

        std::string const range = index + 1 < RatingBands ? Acore::StringFormat("{}-{}", index * RatingBandWidth,
                                                                                (index + 1) * RatingBandWidth - 1)
                                                          : Acore::StringFormat("{}+", index * RatingBandWidth);
        handler->PSendSysMessage("  {}: {} bots, ilvl {:.1f}; {}", range, band.Bots,
                                 band.Items ? static_cast<double>(band.ItemLevels) / band.Items : 0.0,
                                 tiers.empty() ? "-" : tiers);
    }

    uint32 const now = static_cast<uint32>(GetEpochTime().count());
    double const hours = std::max<uint32>(now - mgr._buyStart, 1) / 3600.0;
    double const days = hours / 24.0;
    double const seen = static_cast<double>(std::max<size_t>(mgr._wallets.size(), 1));
    handler->PSendSysMessage(
        "Purchases since the start {:.1f} h ago: {} ({:.1f} per hour), {} honor and {} arena points spent; bot "
        "checks: {} by the timer, {} queued by grants and rated match ends; {} rated arena matches ended ({} players "
        "queued)",
        hours, mgr._purchases, static_cast<double>(mgr._purchases) / hours, mgr._spentHonor, mgr._spentArenaPoints,
        mgr._timerChecks, mgr._queuedChecks, mgr._ratedMatchEnds, mgr._matchEndPlayers);
    handler->PSendSysMessage(
        "Income per bot per day (rises between two checks, grants and purchases left out; {} bots seen): {:.0f} honor, "
        "{:.0f} arena points",
        mgr._wallets.size(), static_cast<double>(mgr._incomeHonor) / seen / days,
        static_cast<double>(mgr._incomeArenaPoints) / seen / days);

    uint32 const shown = std::min<uint32>(count, static_cast<uint32>(mgr._recent.size()));
    if (shown)
        handler->PSendSysMessage("The last {} purchases:", shown);

    for (auto it = mgr._recent.end() - shown; it != mgr._recent.end(); ++it)
        handler->PSendSysMessage("  {} s ago: {} {} {} -> {} ({}) cost {} honor {} arena points, rating {}",
                                 now - it->At, it->Bot, SlotNames[it->Slot], it->Old, it->Entry,
                                 mgr.TierLabel(it->Tier), it->Honor, it->ArenaPoints, it->Rating);

    return true;
}

bool PvpGearMgr::HandleGrantCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("PvpGearMgr::HandleGrantCommand");
    PvpGearMgr& mgr = Instance();
    if (!mgr._loaded)
        return NoCatalogue(handler);

    std::istringstream in(args ? args : "");
    std::string target;
    std::string honorText;
    std::string arenaText;
    std::string extra;
    in >> target >> honorText >> arenaText >> extra;
    std::optional<uint32> const honor = Acore::StringTo<uint32>(honorText);
    std::optional<uint32> const arenaPoints = Acore::StringTo<uint32>(arenaText);
    if (target.empty() || !honor || !arenaPoints || !extra.empty() || *honor > MaxGrant || *arenaPoints > MaxGrant)
    {
        handler->PSendSysMessage("Usage: .playerbots pvpgear grant <bot name|all> <honor 0-{}> <arena points 0-{}>",
                                 MaxGrant, MaxGrant);
        return false;
    }

    std::vector<Player*> bots;
    if (Lower(target) == "all")
    {
        for (auto it = sRandomPlayerbotMgr.GetPlayerBotsBegin(); it != sRandomPlayerbotMgr.GetPlayerBotsEnd(); ++it)
            if (it->second && it->second->IsInWorld() && IsLadderBot(it->second))
                bots.push_back(it->second);
    }
    else
    {
        std::string name = target;
        Player* bot = normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
        if (!bot || !IsLadderBot(bot))
        {
            handler->PSendSysMessage(
                "{} is not an online ladder bot (a random bot at the maximum level in an arena team)", target);
            return false;
        }
        bots.push_back(bot);
    }

    // Through the player's own setters (capped by MaxHonorPoints and MaxArenaPoints), saved in one transaction
    CharacterDatabaseTransaction transaction = CharacterDatabase.BeginTransaction();
    std::vector<uint32> guids;
    for (Player* bot : bots)
    {
        bot->ModifyHonorPoints(static_cast<int32>(*honor));
        bot->ModifyArenaPoints(static_cast<int32>(*arenaPoints));
        AppendCurrency(transaction, bot);
        mgr.NoteWallet(bot->GetGUID().GetCounter(), VirtualWallet(bot, SpentOf(bot->GetGUID().GetCounter())),
                       false);  // not income
        guids.push_back(bot->GetGUID().GetCounter());
    }

    CharacterDatabase.CommitTransaction(transaction);
    if (sPlayerbotAIConfig.PvpGear.BuyEnable)
        mgr.AddBuyChecks(guids, false);

    std::string const one =
        bots.size() == 1 ? Acore::StringFormat(" ({} has {} honor, {} arena points now)", bots.front()->GetName(),
                                               bots.front()->GetHonorPoints(), bots.front()->GetArenaPoints())
                         : "";
    std::string const message =
        Acore::StringFormat("PvP gear grant: {} honor and {} arena points to {} ladder bots{}{}", *honor, *arenaPoints,
                            bots.size(), one, sPlayerbotAIConfig.PvpGear.BuyEnable ? "; buy checks queued" : "");
    handler->SendSysMessage(message);
    LOG_INFO("playerbots", "{}", message);
    return true;
}

void PvpGearMgr::SelftestBuy(std::function<void(bool, std::string const&)> const& check)
{
    std::string unknown;
    std::vector<uint8> order = ParseSlotPriority(
        "weapon,chest,legs,head,shoulders,hands,feet,waist,wrists,back,neck,rings,trinkets,ranged", unknown);
    check(order.size() == FillableSlots && order[0] == EQUIPMENT_SLOT_MAINHAND && order[1] == EQUIPMENT_SLOT_OFFHAND &&
              order.back() == EQUIPMENT_SLOT_RANGED && unknown.empty(),
          "buy: the default slot priority, weapon first");
    order = ParseSlotPriority(" Rings, weapon ,bogus", unknown);
    check(order.size() == FillableSlots && order[0] == EQUIPMENT_SLOT_FINGER1 && order[1] == EQUIPMENT_SLOT_FINGER2 &&
              order[2] == EQUIPMENT_SLOT_MAINHAND && order[4] == EQUIPMENT_SLOT_CHEST && unknown == "bogus",
          "buy: a partial priority, the rest in the default order, unknown names listed");

    auto const candidate =
        [](uint32 entry, uint8 tier, uint16 itemLevel, uint32 honor, uint32 arenaPoints, uint32 rating, float score)
    {
        BuyCandidate result;
        result.Entry = entry;
        result.Tier = tier;
        result.ItemLevel = itemLevel;
        result.Honor = honor;
        result.ArenaPoints = arenaPoints;
        result.Rating = rating;
        result.Score = score;
        return result;
    };
    auto const slotOf = [](uint8 slot, uint32 current, uint8 tier, uint16 itemLevel,
                           std::vector<BuyCandidate> candidates, uint8 pair = NoSlot)
    {
        BuySlot result;
        result.Slot = slot;
        result.Current = current;
        result.CurrentTier = tier;
        result.CurrentLevel = itemLevel;
        result.Pair = pair;
        result.Candidates = std::move(candidates);
        return result;
    };
    Wallet left;
    auto const decide =
        [&left](std::vector<BuySlot> const& slots, uint32 honor, uint32 arenaPoints, uint32 rating, bool save)
    {
        left.Honor = honor;
        left.ArenaPoints = arenaPoints;
        return DecideBuys(slots, left, rating, save);
    };
    auto const entries = [](std::vector<Purchase> const& purchases)
    {
        std::vector<uint32> result;
        for (Purchase const& purchase : purchases)
            result.push_back(purchase.Entry);
        return result;
    };
    using Entries = std::vector<uint32>;

    // A Deadly weapon (tier 1, 213) and a Hateful chest (tier 0, 200); arena-point and honor upgrades
    BuySlot const weapon = slotOf(EQUIPMENT_SLOT_MAINHAND, 100, 1, 213,
                                  {candidate(101, 2, 226, 0, 1300, 0, 10.0f), candidate(105, 1, 219, 0, 800, 0, 7.0f)});
    BuySlot const furiousOnly =
        slotOf(EQUIPMENT_SLOT_MAINHAND, 100, 1, 213, {candidate(101, 2, 226, 0, 1300, 0, 10.0f)});
    BuySlot const chest = slotOf(EQUIPMENT_SLOT_CHEST, 200, 0, 200, {candidate(201, 1, 213, 0, 1000, 0, 5.0f)});
    BuySlot const honorChest = slotOf(EQUIPMENT_SLOT_CHEST, 200, 0, 200, {candidate(203, 1, 213, 30000, 0, 0, 5.0f)});
    BuySlot const head = slotOf(EQUIPMENT_SLOT_HEAD, 300, 0, 200, {candidate(301, 3, 251, 40000, 0, 1600, 8.0f)});

    check(decide({weapon, chest, head}, 0, 0, 3000, true).empty(), "buy: nothing affordable, nothing bought");
    check(decide({head}, 50000, 0, 1599, false).empty(), "buy: honor enough but the rating short");
    check(entries(decide({head}, 50000, 0, 1600, false)) == Entries{301}, "buy: rating and honor enough");
    check(decide({furiousOnly}, 0, 1299, 3000, false).empty(), "buy: the rating enough but the arena points short");
    check(entries(decide({weapon, chest}, 0, 1300, 0, true)) == Entries{101},
          "buy: the weapon first (priority), the chest waits");
    check(entries(decide({weapon, chest}, 0, 1300, 0, false)) == Entries{101},
          "buy: saving off, the priority still decides who pays first");
    check(decide({weapon, chest}, 0, 1000, 0, true).empty(),
          "buy: saving toward the weapon holds the arena points back (no lesser weapon, no chest)");
    check(entries(decide({weapon, chest}, 0, 1000, 0, false)) == Entries{105},
          "buy: saving off buys the best weapon the wallet pays now");
    check(entries(decide({furiousOnly, chest}, 0, 1000, 0, false)) == Entries{201},
          "buy: saving off buys the lower-priority slot");
    check(entries(decide({weapon, honorChest}, 30000, 1000, 0, true)) == Entries{203},
          "buy: saving arena points still lets an honor piece be bought");
    check(decide({slotOf(EQUIPMENT_SLOT_HEAD, 400, 4, 270, {candidate(401, 4, 270, 0, 100, 0, 9.0f)})}, 99999, 9999,
                 3000, false)
              .empty(),
          "buy: the top tier at its highest item level, nothing bought");
    check(decide({slotOf(EQUIPMENT_SLOT_CHEST, 500, 2, 226,
                         {candidate(501, 1, 245, 100, 0, 0, 50.0f), candidate(502, 2, 226, 100, 0, 0, 60.0f)})},
                 99999, 9999, 3000, false)
              .empty(),
          "buy: never a lower tier or the same item level, whatever the score");

    std::vector<BuyCandidate> const rings = {candidate(601, 2, 226, 1000, 0, 0, 9.0f),
                                             candidate(602, 2, 226, 1000, 0, 0, 8.0f)};
    check(entries(decide({slotOf(EQUIPMENT_SLOT_FINGER1, 600, 0, 200, rings, EQUIPMENT_SLOT_FINGER2),
                          slotOf(EQUIPMENT_SLOT_FINGER2, 603, 0, 200, rings, EQUIPMENT_SLOT_FINGER1)},
                         5000, 0, 0, false)) == Entries{601, 602},
          "buy: ring 2 never takes the ring ring 1 just bought");
    check(decide({slotOf(EQUIPMENT_SLOT_FINGER1, 601, 2, 226, {}, EQUIPMENT_SLOT_FINGER2),
                  slotOf(EQUIPMENT_SLOT_FINGER2, 603, 0, 200, {candidate(601, 2, 226, 1000, 0, 0, 9.0f)},
                         EQUIPMENT_SLOT_FINGER1)},
                 5000, 0, 0, false)
              .empty(),
          "buy: ring 2 never takes ring 1's item");

    BuySlot const furious =
        slotOf(EQUIPMENT_SLOT_MAINHAND, 700, 2, 226, {candidate(701, 2, 239, 0, 1300, 2350, 12.0f)});
    check(decide({furious}, 0, 5000, 2349, false).empty(), "buy: the Furious 239 weapon not below rating 2350");
    check(entries(decide({furious}, 0, 5000, 2350, false)) == Entries{701},
          "buy: the Furious 239 weapon at rating 2350 (within the tier by item level)");

    decide({weapon}, 500, 2000, 0, true);
    check(left.Honor == 500 && left.ArenaPoints == 700, "buy: the wallet after a buy = before - the cost exactly");
    BuySlot const head2 = slotOf(EQUIPMENT_SLOT_HEAD, 800, 0, 200, {candidate(801, 1, 213, 0, 1000, 0, 4.0f)});
    check(decide({chest, head2}, 0, 1500, 0, false).size() == 1 && left.ArenaPoints == 500,
          "buy: two upgrades, the wallet pays one");
    check(decide({chest, head2}, 0, 2000, 0, false).size() == 2 && left.ArenaPoints == 0,
          "buy: two buys in one pass never exceed the wallet");

    // Organic income: honor, no arena points (Arena.AutoDistributePoints = 0); the Relentless chest needs both
    BuySlot const relentlessChest =
        slotOf(EQUIPMENT_SLOT_CHEST, 200, 0, 200, {candidate(205, 3, 245, 13200, 770, 0, 9.0f)});
    BuySlot const honorFeet = slotOf(EQUIPMENT_SLOT_FEET, 900, 0, 200, {candidate(901, 1, 213, 20000, 0, 0, 3.0f)});
    check(entries(decide({relentlessChest, honorFeet}, 30000, 0, 0, true)) == Entries{901} && left.Honor == 10000,
          "buy: no arena points, a target that needs them holds no honor back (a later honor item bought)");
    BuySlot const twoChests =
        slotOf(EQUIPMENT_SLOT_CHEST, 200, 0, 200,
               {candidate(205, 3, 245, 13200, 770, 0, 9.0f), candidate(206, 1, 213, 10000, 0, 0, 5.0f)});
    check(entries(decide({twoChests}, 30000, 0, 0, true)) == Entries{206},
          "buy: no arena points, the honor chest instead of saving toward the arena-point one");
    check(decide({relentlessChest, honorFeet}, 30000, 100, 0, true).empty(),
          "buy: saving toward the chest holds its 13200 honor back (16800 left, the feet cost 20000)");
    BuySlot const cheapFeet = slotOf(EQUIPMENT_SLOT_FEET, 900, 0, 200, {candidate(902, 1, 213, 15000, 0, 0, 3.0f)});
    check(entries(decide({relentlessChest, cheapFeet}, 30000, 100, 0, true)) == Entries{902} && left.Honor == 15000 &&
              left.ArenaPoints == 100,
          "buy: saving holds only the target's price, the rest buys a later slot");

    // A purchase the bot cannot equip for good is left out and decided again: it holds no currency back
    auto const notEntry = [](uint32 entry)
    { return [entry](Purchase const& purchase) { return purchase.Entry != entry; }; };
    std::vector<BuySlot> probed = {
        slotOf(EQUIPMENT_SLOT_MAINHAND, 100, 1, 213, {candidate(110, 2, 226, 20000, 0, 0, 10.0f)}),
        slotOf(EQUIPMENT_SLOT_FEET, 900, 0, 200, {candidate(911, 1, 213, 15000, 0, 0, 3.0f)})};
    std::vector<uint32> rejected;
    left.Honor = 30000;
    left.ArenaPoints = 0;
    check(entries(DecideCheckedBuys(probed, left, 0, true, notEntry(110), rejected)) == Entries{911} &&
              rejected == Entries{110} && left.Honor == 15000 && probed[0].Candidates.empty(),
          "buy: an unequippable weapon is left out, its honor buys the feet");
    std::vector<BuySlot> probed2 = {
        slotOf(EQUIPMENT_SLOT_MAINHAND, 100, 1, 213,
               {candidate(110, 2, 226, 20000, 0, 0, 10.0f), candidate(111, 1, 219, 10000, 0, 0, 7.0f)})};
    std::vector<BuySlot> probed3 = probed2;
    rejected.clear();
    left.Honor = 30000;
    check(entries(DecideCheckedBuys(probed2, left, 0, true, notEntry(110), rejected)) == Entries{111} &&
              left.Honor == 20000,
          "buy: an unequippable target is left out, the next weapon bought");
    rejected.clear();
    left.Honor = 30000;
    check(DecideCheckedBuys(
              probed3, left, 0, true, [](Purchase const&) { return false; }, rejected)
                  .empty() &&
              rejected.size() == 2 && left.Honor == 30000,
          "buy: nothing equippable, nothing bought and the wallet whole");
}

void PvpGearMgr::SelftestSteps(std::function<void(bool, std::string const&)> const& check)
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
    std::vector<StepOffer> const all = {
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
    };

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
        {1, 60, {101}, 1},           {3, 60, {101, 102, 103}, 3},
        {4, 70, {104}, 1},           {7, 70, {104, 105, 106, 107, 117}, 4},
        {9, 80, {108, 109, 118}, 2}, {12, 80, {108, 109, 110, 111, 118, 120}, 5},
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
            open = open && (steps.empty() || (step && step <= test.Tier));
            auto const found = std::find_if(all.begin(), all.end(),
                                            [&](StepOffer const& entry) { return entry.Data.Entry == item.Entry; });
            levels =
                levels && found->Data.RequiredLevel >= LevelFloor(test.Cap) && found->Data.RequiredLevel <= test.Cap;
            if (!steps.empty())
                ordered = ordered && item.Tier < stepOfTier.size() && stepOfTier[item.Tier] == step;
        }

        std::sort(items.begin(), items.end());
        check(items == test.Items,
              at + Acore::StringFormat("the catalogue holds the expected items ({} items)", items.size()));
        check(tiers == test.Tiers, at + Acore::StringFormat("{} tiers (got {})", test.Tiers, tiers));
        check(open, at + "nothing outside the open steps");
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
            check(skipped.AboveCap == 1 && !tierOf(122), at + "an item above the cap left out");
        if (test.Tier == 4)
            check(tierOf(104) && tierOf(104)->TokenCost,
                  at + "the season 1 set, sold for items only, is in (never bought)");
        if (test.Tier == 7)
            check(tierOf(117) && !tierOf(117)->TokenCost && tierOf(117)->Honor == 20000 && tierOf(105) &&
                      tierOf(105)->TokenCost,
                  at + "an item with an honor offer keeps it; the season 2 set sold for items only");
        if (test.Tier == 9)
            check(tierOf(108)->Tier == tierOf(118)->Tier && tierOf(109)->Tier == tierOf(108)->Tier + 1 &&
                      skipped.ArenaSlot == 1 && skipped.OutsideSteps == 5,
                  at + "one tier per step; a 3v3 rating item and the offers of no step left out");
        if (test.Tier == 12)
            check(tierOf(108)->Tier == 0 && tierOf(118)->Tier == 1 && tierOf(111)->Tier == 4 &&
                      tierOf(120)->Tier == 0 && skipped.TokenCost == 1 &&
                      std::none_of(catalogue.begin(), catalogue.end(),
                                   [](CatalogueItem const& item) { return item.TokenCost; }),
                  at + "no step list: the tiers by name, the medallion by item level, nothing sold for items only");
    }
}

bool PvpGearMgr::HandleSelftestCommand(ChatHandler* handler, char const* /*args*/)
{
    uint32 checks = 0;
    uint32 failures = 0;
    auto const check = [&](bool passed, std::string const& what)
    {
        ++checks;
        if (passed)
            return;

        ++failures;
        handler->PSendSysMessage("  FAIL: {}", what);
    };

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
    SelftestSteps(check);
    SelftestBuy(check);

    // GP47: the equip probe's refusal of a unique item the bot already wears in the slot keeps the pick
    check(TakesPick(23264, 23264, EQUIP_ERR_CANT_CARRY_MORE_OF_THIS),
          "probe: the base step's unique item the bot wears in the slot stays its pick");
    check(!TakesPick(23264, 0, EQUIP_ERR_CANT_CARRY_MORE_OF_THIS),
          "probe: a unique item the bot holds elsewhere is refused (the wear cannot make a second copy)");
    check(!TakesPick(23264, 22886, EQUIP_ERR_CANT_EQUIP_SKILL), "probe: an item the bot cannot use is refused");
    check(TakesPick(23264, 0, EQUIP_ERR_OK), "probe: an equippable item is taken");

    handler->PSendSysMessage("PvP gear selftest: {} checks, {} failed: {}", checks, failures,
                             failures ? "FAIL" : "PASS");
    return true;
}
