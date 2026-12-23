/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPCATALOGUE_H
#define _PLAYERBOT_PVPCATALOGUE_H

#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Define.h"

class Player;

namespace ContentLocks
{
struct PvpStepItem;
}

// The PvP vendors' items (Playerbots.PvpGear.TierOrder), grouped into tiers at startup and not changed after: what a
// bot's PvP purchases (LoadoutBuy), its errands and the test servers' shop (Debug/PvpTestShop) choose from
class PvpCatalogue
{
public:
    static constexpr uint8 SlotCount = 19;  // EQUIPMENT_SLOT_END
    static constexpr uint8 NoTier = 0xFF;

    // A catalogue entry: the lowest-requirement vendor offer of the item
    struct CatalogueItem
    {
        uint32 Entry = 0;
        uint8 Tier = 0;
        uint8 InventoryType = 0;
        uint16 ItemLevel = 0;
        uint32 Honor = 0;
        uint32 ArenaPoints = 0;
        uint32 Rating = 0;  // personal and team rating in any arena team (the 2v2 counts)
        bool CcBreak = false;
        bool TokenCost = false;  // a step's item sold for items only (the first seasons' sets): worn, never bought
    };

    // One vendor offer (an npc_vendor row with its ExtendedCost), the catalogue's input
    struct Offer
    {
        uint32 Entry = 0;
        std::string Name;
        uint16 ItemLevel = 0;
        uint8 RequiredLevel = 0;
        uint8 InventoryType = 0;
        uint32 Honor = 0;
        uint32 ArenaPoints = 0;
        uint32 ArenaSlot = 0;  // > 0: needs a 3v3 or 5v5 rating
        uint32 Rating = 0;
        bool TokenCost = false;  // asks for items (emblems, marks, tokens)
        bool CcBreak = false;
    };

    struct SkipCounts
    {
        uint32 TokenCost = 0;
        uint32 NoPvpCurrency = 0;
        uint32 ArenaSlot = 0;
        uint32 LowLevel = 0;  // below LevelFloor of the cap
        uint32 NotEquippable = 0;
        uint32 NoTier = 0;
        uint32 Duplicate = 0;
        uint32 AboveCap = 0;      // needs a level above the cap
        uint32 OutsideSteps = 0;  // with a step list: an item of no open step
    };

    static PvpCatalogue& Instance()
    {
        static PvpCatalogue instance;
        return instance;
    }

    // Startup (world DB and DBC stores loaded, before any map runs)
    void Load();
    bool IsLoaded() const { return _loaded; }
    size_t TierCount() const { return _tiers.size(); }
    std::vector<CatalogueItem> const& TierItems(size_t tier) const { return _tiers[tier]; }
    std::vector<std::vector<CatalogueItem>> const& Tiers() const { return _tiers; }
    std::vector<std::string> const& TierNames() const { return _tierNames; }
    std::string TierLabel(uint8 tier) const;
    // Playerbots.PvpGear.BaseTier, or the lowest open step
    uint8 BaseTier() const { return _baseTier; }
    CatalogueItem const* FindItem(uint32 entry) const;
    // The items sold for items only: never bought with honor or arena points
    std::vector<uint32> const& TokenItems() const { return _tokenItems; }
    // The catalogue's (honor, arena points), none cheaper in both
    std::vector<std::pair<uint32, uint32>> const& Prices() const { return _prices; }
    // Whether the bot can wear it: level, class, armour type, weapon skill
    bool CanWear(Player* bot, CatalogueItem const& item) const;
    // Loadouts WLO6b: the creature entries whose vendor rows sell a catalogue item at its catalogue price (empty: none
    // or not in the catalogue), and whether an entry sells any
    std::vector<uint32> const& VendorsOf(uint32 entry) const;
    bool IsPvpVendor(uint32 creatureEntry) const { return _pvpVendors.contains(creatureEntry); }
    // A random bot at the maximum level in an arena team
    static bool IsLadderBot(Player* bot);
    static bool IsMaxLevelRandomBot(Player* bot);

    // Pure: the tier order option, one entry per tier, each a list of lower-case name prefixes ("hateful/savage")
    static std::vector<std::vector<std::string>> ParseTierOrder(std::string const& order);
    // Pure: the lowest required level of the catalogue at a level cap, the cap before it + 1 (80: 71, 70: 61, 60: 0):
    // the gear of an earlier cap is left behind
    static uint8 LevelFloor(uint32 cap);
    // Pure, without a step list (tier 12, no progression module): the offers grouped into tiers by name prefix (sorted
    // by tier, then entry), required levels from LevelFloor(cap) to cap; left-out offers are counted in skipped
    static std::vector<CatalogueItem> BuildCatalogue(std::vector<Offer> const& offers,
                                                     std::vector<std::vector<std::string>> const& tiers, uint32 cap,
                                                     SkipCounts& skipped);
    // Pure, with the open PvP gear steps (GP46): only their items, required levels from LevelFloor(cap) to cap, one
    // tier per step that keeps an item, in the steps' order (stepOfTier gets each tier's step); a step's item sold for
    // items only joins (TokenCost: worn, never bought)
    static std::vector<CatalogueItem> BuildStepCatalogue(std::vector<Offer> const& offers,
                                                         std::vector<ContentLocks::PvpStepItem> const& steps,
                                                         uint32 cap, SkipCounts& skipped,
                                                         std::vector<uint8>& stepOfTier);
    // Made-up offers, no game state (".playerbots pvpgear selftest")
    static void Selftest(std::function<void(bool, std::string const&)> const& check);

private:
    PvpCatalogue() = default;
    static void SelftestSteps(std::function<void(bool, std::string const&)> const& check);

    bool _loaded = false;
    std::vector<std::string> _tierNames;
    uint8 _baseTier = 0;
    std::vector<std::vector<CatalogueItem>> _tiers;
    std::unordered_map<uint32, CatalogueItem const*> _byEntry;  // into _tiers
    std::vector<uint32> _tokenItems;
    std::unordered_map<uint32, std::vector<uint32>> _vendorsOf;  // catalogue item -> vendor entries at its price
    std::unordered_set<uint32> _pvpVendors;
    std::vector<std::pair<uint32, uint32>> _prices;
};

#endif
