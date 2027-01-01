/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ITEMUSAGEVALUE_H
#define PLAYERBOTS_ITEMUSAGEVALUE_H

#include "NamedObjectContext.h"
#include "Value.h"

class Bag;
class Item;
class Player;
class PlayerbotAI;

struct ItemTemplate;
namespace SkillPath
{
struct Path;
}

struct ParsedItemUsage
{
    uint32 itemId = 0;
    int32 randomPropertyId = 0;
};
enum ItemUsage : uint32
{
    ITEM_USAGE_NONE = 0,
    ITEM_USAGE_EQUIP = 1,
    ITEM_USAGE_REPLACE = 2,
    ITEM_USAGE_BAD_EQUIP = 3,
    ITEM_USAGE_BROKEN_EQUIP = 4,
    ITEM_USAGE_QUEST = 5,
    ITEM_USAGE_SKILL = 6,
    ITEM_USAGE_USE = 7,
    ITEM_USAGE_DISENCHANT = 9,
    ITEM_USAGE_AH = 10,
    ITEM_USAGE_KEEP = 11,
    ITEM_USAGE_VENDOR = 12,
    ITEM_USAGE_AMMO = 13,
    ITEM_USAGE_BANK = 14  // gear the bank rule keeps for a later level (BankRules.h); never sold
};

class ItemUsageValue : public CalculatedValue<ItemUsage>, public Qualified
{
public:
    ItemUsageValue(PlayerbotAI* botAI, std::string const name = "item usage") : CalculatedValue<ItemUsage>(botAI, name)
    {
    }

    ItemUsage Calculate() override;

    // The word by the usage's own rules, without the item answer, which speaks of the carried units only: for one more
    // unit than the bot carries, for the answer's own reader, and for the compare command
    static ItemUsage WithoutAnswer(PlayerbotAI* botAI, std::string const& qualifier);

    // The upgrade rule's comparison: a score replaces a worn item's when it is above that score times
    // EquipUpgradeThreshold; a worn score at or below 0 counts as an empty slot
    static bool BeatsWornScore(float score, float wornScore);

    // The paladin spec the lighter armour case reads (Strength::LighterArmorFits); false for every other class
    static bool IsHolyPaladin(Player const* bot);

    // That case for this bot and piece at `level`, by what the piece's slot wears now
    static bool LighterArmorFits(Player const* bot, ItemTemplate const* proto, uint32 level);

    // The bank rule's question about a lot of its sale stock (needs and errands NR12a): what kind of thing it is, over
    // the bags and the bank. It leaves out the item answer, the units kept by count (the reader takes those from the
    // answer itself, BankRulesInput.cpp) and the units of sale crafts and the town run, which the listing leaves
    static ItemUsage StockWord(PlayerbotAI* botAI, std::string const& qualifier);
    // The stacks the needed-by-count branch keeps carried (KeepsByCount)
    static constexpr uint32 KEPT_STACKS = 2;
    // The needed-by-count branch applies to the item (a bot without a real master; path: its kept skill path, null
    // without one): the usage keeps up to 2 stacks of it carried
    bool KeepsByCount(ItemTemplate const* proto, SkillPath::Path const* path);

protected:
    // asKnown: a spell the bot is taken to know (CanUseKnowing). copies: set, when the piece is to be worn, to how many
    // equal ones the bot would wear at once
    ItemUsage QueryItemUsageForEquip(ItemTemplate const* proto, int32 randomPropertyId = 0, uint32 asKnown = 0,
                                     uint32* copies = nullptr);
    ItemUsage QueryItemUsageForAmmo(ItemTemplate const* proto);
    ItemUsage QueryItemUsageForQuiver(ItemTemplate const* proto);
    ParsedItemUsage GetItemIdFromQualifier();

private:
    bool asksAnswer = true;  // false: WithoutAnswer, StockWord
    bool forStock = false;   // StockWord

    bool IsItemUsefulForQuest(Player* player, ItemTemplate const* proto);
    bool IsStartQuestItemUsefulFor(Player* player, ItemTemplate const* proto);
    bool IsItemNeededForSkill(ItemTemplate const* proto);
    bool IsItemUsefulForSkill(ItemTemplate const* proto);
    bool IsItemNeededForClassSpell(ItemTemplate const* proto);
    /** True for temporary weapon enhancements (stones, oils, poisons). */
    bool IsTemporaryWeaponEnchantment(ItemTemplate const* proto);
    bool HasItemsNeededForSpell(uint32 spellId, ItemTemplate const* proto);
    Item* CurrentItem(ItemTemplate const* proto);
    float CurrentStacks(ItemTemplate const* proto);
    float BetterStacks(ItemTemplate const* proto, std::string const usageType = "");
    // Stacks of other items of the same stock kind (StockKindOf), class and subclass and an item level as high
    float BetterStockStacks(ItemTemplate const* proto, bool hasMana);

public:
    bool IsItemNeededForUsefullSpell(ItemTemplate const* proto, bool checkAllReagents = false);
    /** True if this poison is the highest item level of its family (use-spell SpellFamilyFlags). */
    bool IsBestPoison(ItemTemplate const* proto);

    // The core's CanUseItem for a bot taken to know a spell the item asks for (a specialisation its crafter would have,
    // profession coverage WPC7c): every other demand stands. asKnown 0: the core's answer
    static InventoryResult CanUseKnowing(Player const* bot, ItemTemplate const* proto, uint32 asKnown);
    static InventoryResult CanUseKnowing(Player const* bot, Item* item, uint32 asKnown);

    static Bag* GetEquippedQuiver(Player* bot);
    static std::vector<uint32> SpellsUsingItem(uint32 itemId, Player* bot);
    // The reagent items of the class (non-generic family) spells the bot knows and pays reagents for, sorted
    static std::vector<uint32> ClassSpellReagents(Player* bot);
    static bool SpellGivesSkillUp(uint32 spellId, Player* bot);

    // Slots of the smallest equipped bag; 0 while a bag slot is empty
    static uint32 SmallestBagSize(Player* bot);
    // Worth in copper of count items with this usage (ItemWorthRules.h). Quest and kept items, upgrades and the
    // hearthstone are priceless. A bank item (ITEM_USAGE_BANK) is worth keptWorthEach per item
    // (BankMail::CarriedWorthEach), priceless while that is 0. A used item is worth useWorthEach per item
    // (ItemUse::DemandWorthEach, WI9a), the old buy-or-sell worth while 0. A disenchant item (ITEM_USAGE_DISENCHANT) is
    // worth outletWorthEach per item when that beats the vendor (DisenchantOutletOf).
    static uint32 ItemWorth(ItemTemplate const* proto, ItemUsage usage, uint32 count, uint32 keptWorthEach = 0,
                            uint32 useWorthEach = 0, uint32 outletWorthEach = 0);

    // What an enchanter's disenchant of the item brings the bot (professions WR12): its expected yields at their
    // worth to the bot (what the skill path would pay for them, or a vendor's price); usedByPath: a yield is a
    // material of the bot's skill path. worthEach 0: no disenchant process of the item is known
    struct DisenchantOutlet
    {
        uint32 worthEach = 0;
        bool usedByPath = false;
    };
    static DisenchantOutlet DisenchantOutletOf(PlayerbotAI* botAI, ItemTemplate const* proto);
    // What disenchanting the item brings any bot (auction house AH14c, a lot's floor): its yields at a vendor's pay or
    // a listing's proceeds; 0 while no yield has a typical price at auction or no disenchant process is known
    static uint32 DisenchantSaleWorthEach(ItemTemplate const* proto);
};

class ItemUpgradeValue : public ItemUsageValue
{
public:
    ItemUpgradeValue(PlayerbotAI* botAI, std::string const name = "item upgrade") : ItemUsageValue(botAI, name)
    {
    }

    ItemUsage Calculate() override;
    // Of a piece this value answers to wear: how many equal ones the bot would wear at once, 1 or 2
    uint32 WearableCopies(ItemTemplate const* proto, int32 randomPropertyId);

    uint32 asKnown = 0;  // the piece is judged as if the bot knew this spell (CanUseKnowing)
};

#endif
