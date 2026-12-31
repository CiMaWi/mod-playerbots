/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemUsageValue.h"

#include <algorithm>
#include <array>
#include <optional>
#include <unordered_set>
#include <utility>

#include "AiFactory.h"
#include "AuctionPricing.h"
#include "AuctionReference.h"
#include "AuctionRules.h"
#include "AuctionVisit.h"
#include "BankMailState.h"
#include "BankRulesInput.h"
#include "ChatHelper.h"
#include "ClassReagentReader.h"
#include "GemReader.h"
#include "GlyphReader.h"
#include "GuildBankStore.h"
#include "GuildOrderBoard.h"
#include "Item.h"
#include "ItemAnswerLive.h"
#include "ItemDemand.h"
#include "ItemUseIndex.h"
#include "ItemUseKinds.h"
#include "ItemWorthRules.h"
#include "LootObjectStack.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "Playerbots.h"
#include "ProfessionRules.h"
#include "QuestAction.h"
#include "QuestItemUse.h"
#include "RandomItemMgr.h"
#include "ReachRule.h"
#include "ServerFacade.h"
#include "SkillPathLive.h"
#include "SpellIdRules.h"
#include "StatsWeightCalculator.h"
#include "StrengthRules.h"
#include "TestConstraints.h"
#include "Upkeep.h"
#include "UpkeepIndex.h"
#include "UseBuffsStrategy.h"

static bool IsRoguePoison(ItemTemplate const* proto);

// What a bot without demand keeps two stacks of (item-use WI19: the index's kind of the item): food and drink, heal,
// mana; a drink and a mana item only for a bot with mana. Its kind and sub; Kind::Unclassified: none of these
static std::pair<ItemUse::Kind, std::uint8_t> StockKindOf(uint32 itemId, bool hasMana)
{
    for (ItemUse::Record const& record : ItemUseIndex::Get().OfItem(itemId))
    {
        ItemUse::Classified const classified = ItemUse::Classify(record);
        ItemUse::Sub const sub = static_cast<ItemUse::Sub>(classified.sub);
        bool const stocked = classified.kind == ItemUse::Kind::Heal ||
                             (classified.kind == ItemUse::Kind::FoodDrink && (sub != ItemUse::Sub::Drink || hasMana)) ||
                             (classified.kind == ItemUse::Kind::Mana && sub == ItemUse::Sub::Mana && hasMana);
        if (stocked)
            return {classified.kind, classified.sub};
    }
    return {ItemUse::Kind::Unclassified, 0};
}

namespace
{
constexpr uint32 ITEM_HEARTHSTONE = 6948;

// Economy EC20: the spell a recipe item teaches (AuctionRules::TaughtSpell: its second spell), 0 none
uint32 TaughtSpellOf(ItemTemplate const* proto)
{
    return AuctionRules::TaughtSpell(proto->Spells[1].SpellId, proto->Spells[1].SpellTrigger);
}
}  // namespace

ItemUsage ItemUsageValue::Calculate()
{
    ParsedItemUsage const parsed = GetItemIdFromQualifier();
    uint32 itemId = parsed.itemId;
    uint32 randomPropertyId = parsed.randomPropertyId;
    if (!itemId)
        return ITEM_USAGE_NONE;

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto)
        return ITEM_USAGE_NONE;

    // What the bot holds for a guild order is neither used, worn, sold nor broken down (guilds WGU4c); the units beyond
    // are as any other. A worn copy is none of them: a sponsor may wear what it gives
    if (uint32 const ordered = Guilds::HeldForOrders(bot->GetGUID().GetCounter(), itemId))
    {
        uint32 const worn = bot->GetItemCount(itemId, false) - GuildBankStore::InBags(bot, itemId);
        if (bot->GetItemCount(itemId, forStock) - worn <= ordered)
            return ITEM_USAGE_KEEP;
    }

    bool const realMaster = IsRealPlayer(botAI->GetMaster());
    if (realMaster)
    {
        if (IsItemUsefulForSkill(proto) || IsItemNeededForSkill(proto))
            return ITEM_USAGE_SKILL;

        if ((proto->Class == ITEM_CLASS_TRADE_GOODS || proto->Class == ITEM_CLASS_MISC ||
             proto->Class == ITEM_CLASS_REAGENT) &&
            IsItemNeededForClassSpell(proto))
            return ITEM_USAGE_KEEP;
    }
    else
    {
        // A persistent bot with a skill path takes the usage of a material from the path (professions WR12): a
        // material the path uses is looked for until the bot holds its units and kept after, banked while the bot's
        // skill is short of the step that uses it (the bank rule's carried keeps, below)
        SkillPath::Path const* const path = botAI->KeepsPossessions() ? Planner::KeptPath(botAI) : nullptr;
        SkillPath::Material const* const material = path ? SkillPath::MaterialOf(*path, itemId) : nullptr;
        if (material && bot->GetSkillValue(material->skill) >= material->dueSkill)
            return bot->GetItemCount(itemId, false) < material->used ? ITEM_USAGE_SKILL : ITEM_USAGE_KEEP;

        // The inputs of its queued crafts for sale and research casts are kept until those are made (economy EC63): an
        // errand's vendor before its craft bought the ink. The bank's sale stock (StockWord) does not ask: the post
        // pass lists the units beyond them (AuctionVisit.cpp ListUnits). So are a town run's units and the parts it
        // made for the path's next craft (ED5a)
        if (!forStock &&
            (Planner::SaleCraftUnits(path, itemId) || BankMail::TownRunUnits(botAI->bankMail.townRun, itemId)))
            return ITEM_USAGE_KEEP;

        // A recipe item the path learns from is kept (economy EC20): bought at the house or a vendor before the
        // skill its item asks for, it is not sold again meanwhile
        if (path && proto->Class == ITEM_CLASS_RECIPE &&
            std::any_of(path->needs.begin(), path->needs.end(),
                        [itemId](SkillPath::Purchase const& need) { return need.item == itemId; }))
            return ITEM_USAGE_KEEP;

        if (!forStock && KeepsByCount(proto, path))
        {
            float stacks = CurrentStacks(proto);
            if (stacks < 1)
                return ITEM_USAGE_SKILL;  // Buy more.
            // EF.1: of a recipe to learn a persistent bot keeps one copy (the answer's claim), a second is sold
            bool const oneCopy = proto->Class == ITEM_CLASS_RECIPE && botAI->KeepsPossessions();
            if (stacks <= (oneCopy ? 1u : KEPT_STACKS))
                return ITEM_USAGE_KEEP;
        }
    }

    if (proto->Class == ITEM_CLASS_KEY)
        return ITEM_USAGE_USE;

    const uint32_t maxCount = proto->MaxCount;

    // A persistent bot's consumables have one keeper per kind (upkeep WU37b, WU.27): upkeep's stock rule (WU28) for
    // ammo, reagents and pet food, up to the stock target its shopping list buys by, and item use's demand (WI9a,
    // ItemDemand.h) for the others, food, water and poison included, up to the wanted stock its shopping list buys
    // by. Meat that is food and pet food has both: the stock rule's pet food verdict, then demand's food verdict. What
    // neither keeps falls through to be sold: a consumable either rule covers skips the generic consumable checks
    Planner::StockDecision const stock = !realMaster && proto->Class == ITEM_CLASS_CONSUMABLE
                                             ? Planner::StockFor(bot, botAI, proto)
                                             : Planner::StockDecision{};
    if (stock.decided && stock.kept)
        return stock.buy ? ITEM_USAGE_USE : ITEM_USAGE_KEEP;

    bool const demandBot = ItemUse::DemandAnswers(botAI);
    if (demandBot && proto->Class == ITEM_CLASS_CONSUMABLE)
    {
        ItemUse::DemandVerdict const verdict = ItemUse::DemandVerdictOf(botAI, itemId);
        if (verdict == ItemUse::DemandVerdict::Use)
            return maxCount == 0 || bot->GetItemCount(itemId, false) < maxCount ? ITEM_USAGE_USE : ITEM_USAGE_KEEP;
        if (verdict == ItemUse::DemandVerdict::Keep)
            return ITEM_USAGE_KEEP;
    }

    if (!stock.decided && !demandBot && proto->Class == ITEM_CLASS_CONSUMABLE &&
        (maxCount == 0 || bot->GetItemCount(itemId, false) < maxCount))
    {
        bool const hasMana = bot->GetPower(POWER_MANA) > 0;
        if (StockKindOf(itemId, hasMana).first != ItemUse::Kind::Unclassified && bot->CanUseItem(proto) == EQUIP_ERR_OK)
        {
            float stacks = BetterStockStacks(proto, hasMana);
            if (stacks < 2)
            {
                stacks += CurrentStacks(proto);

                if (stacks < 2)
                    return ITEM_USAGE_USE;  // Buy some to get to 2 stacks
                else if (stacks < 3)        // Keep the item if less than 3 stacks
                    return ITEM_USAGE_KEEP;
            }
        }
    }

    // Starters the bot can take stay in the bags and are used from there; the core deletes the
    // starting item on accept unless the quest also requires it, so they are never equipped.
    if (IsStartQuestItemUsefulFor(bot, proto))
        return ITEM_USAGE_QUEST;

    // What came from the guild bank is not broken down (guilds WGU2b): it goes back when the bot has no use for it
    auto const breaksDown = [this, itemId]()
    { return !GuildBankStore::Marked(bot->GetGUID().GetCounter(), itemId) || GuildBankStore::FreeInBags(bot, itemId); };

    // Profession coverage WPC18: a green bought at auction to disenchant for the skill path goes to the outlet whatever
    // a vendor pays for it and whether it would fit a slot: it was bought for its materials
    if (botAI->KeepsPossessions() && BankMail::BoughtToDisenchant(botAI->bankMail, itemId) &&
        bot->GetSkillValue(SKILL_ENCHANTING) >= proto->RequiredDisenchantSkill && breaksDown())
        return ITEM_USAGE_DISENCHANT;

    ItemUsage equip = QueryItemUsageForEquip(proto, randomPropertyId);
    if (equip != ITEM_USAGE_NONE)
        return equip;

    // A gem the buff tick would put into a worn piece stays in the bags until it does (item-use WI22d); a bot under
    // the test constraint `nouse` sockets nothing, so it keeps no gem for it
    if (proto->Class == ITEM_CLASS_GEM && TestConstraints::UsesItemsOnItsOwn(botAI->testConstraints) &&
        GemReader::WouldSocket(bot, proto))
        return ITEM_USAGE_KEEP;

    // A glyph one of the bot's talent groups lacks stays in the bags until the buff tick puts it in, the PvP group's
    // until a battleground or an arena (economy EC62b); any other is stock
    if (proto->Class == ITEM_CLASS_GLYPH && TestConstraints::UsesItemsOnItsOwn(botAI->testConstraints) &&
        GlyphReader::Keeps(bot, itemId))
        return ITEM_USAGE_KEEP;

    // A weapon the bot will learn to use at a weapon master stays in the bags (WU15a): its visit needs it carried
    if (!realMaster && Planner::WeaponToLearn(bot, proto))
        return ITEM_USAGE_KEEP;

    // Gear the bank rule keeps for a later level, read from what the bot remembers (BankMail::ReadCarriedKeeps):
    // the only source of ITEM_USAGE_BANK, and no keep decision here. Never for a bot with a real master
    bool const keptForLater = !realMaster && BankMail::CarriedWorthEach(botAI, itemId);

    // Get item instance to check if it's soulbound
    Item* item = bot->GetItemByEntry(proto->ItemId);
    bool isSoulbound = item && item->IsSoulBound();

    // What the item answer keeps is neither sold nor broken down (consolidation 4 CN20c): asked before each such word,
    // about the carried units. A bot without possessions or with a real master keeps by the rules above. Of an entry it
    // does not carry nothing is kept
    bool const asks = item && asksAnswer && !realMaster && botAI->KeepsPossessions();
    std::optional<ItemUsage> answered;
    auto const keptByAnswer = [&]()
    {
        if (!asks)
            return ITEM_USAGE_NONE;
        if (!answered)
            switch (ItemAnswer::LiveWordOf(botAI, itemId, static_cast<int32>(randomPropertyId)))
            {
                case ItemAnswer::Word::Keep:
                    answered = ITEM_USAGE_KEEP;
                    break;
                case ItemAnswer::Word::KeepForLater:
                    answered = ITEM_USAGE_BANK;
                    break;
                default:
                    answered = ITEM_USAGE_NONE;
            }
        return *answered;
    };

    if (!keptForLater && (proto->Class == ITEM_CLASS_ARMOR || proto->Class == ITEM_CLASS_WEAPON) &&
        botAI->HasSkill(SKILL_ENCHANTING) && proto->Quality >= ITEM_QUALITY_UNCOMMON && breaksDown())
    {
        // Retrieve the bot's Enchanting skill level
        uint32 enchantingSkill = bot->GetSkillValue(SKILL_ENCHANTING);

        // Only disenchant if skilled enough and binding allows it. A persistent bot breaks down any unwanted green or
        // blue, bound or not, but only when its materials are worth more than the vendor pays for it (professions
        // WR12, WR14d: the outlet in plain copper, as the material rules price the sale given up)
        bool const persistent = botAI->KeepsPossessions();
        if (enchantingSkill >= proto->RequiredDisenchantSkill &&
            (persistent || proto->Bonding == BIND_WHEN_PICKED_UP ||
             (proto->Bonding == BIND_WHEN_EQUIPPED && isSoulbound)) &&
            (!persistent || WorldTravel::DisenchantPays(DisenchantOutletOf(botAI, proto).worthEach,
                                                        ItemWorth(proto, ITEM_USAGE_VENDOR, 1))) &&
            keptByAnswer() == ITEM_USAGE_NONE)
            return ITEM_USAGE_DISENCHANT;
    }

    // A master beyond the reach is unread (map chunks MC24): its quest log and bags belong to another task
    Player* master = ReachRule::InReach(bot, botAI->GetMaster()) ? botAI->GetMaster() : nullptr;
    bool botNeedsItemForQuest = IsItemUsefulForQuest(bot, proto);
    bool masterNeedsItemForQuest = master && sPlayerbotAIConfig.SyncQuestWithPlayer && IsItemUsefulForQuest(master, proto);

    // Identify the source of loot
    LootObject lootObject = AI_VALUE(LootObject, "loot target");

    // Get GUID of loot source
    ObjectGuid lootGuid = lootObject.guid;

    // Check if loot source is an item
    bool isLootFromItem = lootGuid.IsItem();

    // If the loot is from an item in the bot’s bags, ignore syncQuestWithPlayer
    if (isLootFromItem && botNeedsItemForQuest)
        return ITEM_USAGE_QUEST;

    // If this is not a SelfBot acting alone and the master needs this quest item, defer to the master
    if (!IsSelfBot(bot) && masterNeedsItemForQuest)
        return ITEM_USAGE_NONE;

    // If the bot itself needs the item for a quest, allow looting
    if (botNeedsItemForQuest)
        return ITEM_USAGE_QUEST;

    // An item the bot owns as a quest item (questing QU14, QuestItemUse.h) and does not look for: an objective it has
    // enough of, a ready quest's item, a source item, a tool, a starter it could take some other day. Kept, not quest:
    // nothing buys more of it. An unowned quest item goes on as an ordinary item, sold or first destroyed for space
    if (OwnsQuestItem(bot, *proto))
        return ITEM_USAGE_KEEP;

    if (keptForLater)
        return ITEM_USAGE_BANK;

    if (proto->Class == ITEM_CLASS_PROJECTILE && bot->CanUseItem(proto) == EQUIP_ERR_OK)
    {
        ItemUsage ammoUsage = QueryItemUsageForAmmo(proto);
        if (ammoUsage != ITEM_USAGE_NONE)
            return ammoUsage;
    }

    // Keep only the best stone/oil per weapon and the best poison per family; obsolete or
    // mismatched enhancements fall through to VENDOR/AH.
    if (!stock.decided && !demandBot && proto->Class == ITEM_CLASS_CONSUMABLE && IsTemporaryWeaponEnchantment(proto) &&
        bot->CanUseItem(proto) == EQUIP_ERR_OK)
    {
        // Rogue poisons only: stones/oils share consumable subclass 8 but use family-less spells,
        // so they take the weapon branch below instead of being sold as obsolete poisons.
        if (IsRoguePoison(proto))
        {
            if (IsBestPoison(proto))
                return ITEM_USAGE_KEEP;
        }
        else
        {
            // the best for a hand is what the buff strategy picks for it (item-use WI19: one owner of the pick)
            std::array<std::uint32_t, 2> const picks = ItemUse::CoatingPicksOf(botAI);
            bool const isBest = picks[0] == proto->ItemId || picks[1] == proto->ItemId;
            if (isBest)
                return CurrentStacks(proto) < 1 ? ITEM_USAGE_USE : ITEM_USAGE_KEEP;
        }
    }

    if (ItemUsage const kept = keptByAnswer(); kept != ITEM_USAGE_NONE)
        return kept;

    // What is left is sold: at the auction house when it may be stock, else to a vendor that pays for it. An item no
    // vendor pays for may still be stock when the reference table values it (a made good such as a vellum, profession
    // coverage WPC32); the table is read only for those
    bool valued = false;
    if (!proto->SellPrice && !isSoulbound)
    {
        std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
        valued = reference && reference->Values(proto->ItemId);
    }
    // A recipe item is stock only when a craft learns it (EC20): one nobody can learn goes to a vendor
    bool const recipeSold = AuctionRules::RecipeMayBeStock(
        proto->Class, proto->Class != ITEM_CLASS_RECIPE || Planner::CraftLearns(proto->ItemId, TaughtSpellOf(proto)));
    if (!isSoulbound && recipeSold &&
        AuctionRules::MayBeStock(proto->Class, proto->Quality, proto->InventoryType, proto->SellPrice, proto->Bonding,
                                 valued))
        return ITEM_USAGE_AH;
    if (proto->SellPrice > 0)
        return ITEM_USAGE_VENDOR;

    return ITEM_USAGE_NONE;
}

ItemUsage ItemUsageValue::WithoutAnswer(PlayerbotAI* botAI, std::string const& qualifier)
{
    ItemUsageValue value(botAI);
    value.Qualify(qualifier);
    value.asksAnswer = false;
    return value.Calculate();
}

ItemUsage ItemUsageValue::StockWord(PlayerbotAI* botAI, std::string const& qualifier)
{
    ItemUsageValue value(botAI);
    value.Qualify(qualifier);
    value.asksAnswer = false;
    value.forStock = true;
    return value.Calculate();
}

bool ItemUsageValue::BeatsWornScore(float score, float wornScore)
{
    return score > std::max(wornScore, 0.0f) * sPlayerbotAIConfig.EquipUpgradeThreshold;
}

bool ItemUsageValue::IsHolyPaladin(Player const* bot)
{
    return bot->getClass() == CLASS_PALADIN &&
           AiFactory::GetPlayerSpecTab(const_cast<Player*>(bot)) == PALADIN_TAB_HOLY;
}

bool ItemUsageValue::LighterArmorFits(Player const* bot, ItemTemplate const* proto, uint32 level)
{
    // The spec and the worn piece's score are read only for a class, level and piece the case can take
    if (proto->Class != ITEM_CLASS_ARMOR ||
        !Strength::LighterArmorFits(bot->getClass(), true, level, proto->SubClass, false) || !IsHolyPaladin(bot))
        return false;

    std::vector<EquipmentSlots> const* slots =
        sRandomItemMgr.GetViableSlots(static_cast<InventoryType>(proto->InventoryType));
    if (!slots)
        return false;

    Item* worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slots->front());
    if (!worn || worn->GetTemplate()->Class != ITEM_CLASS_ARMOR ||
        worn->GetTemplate()->SubClass != ITEM_SUBCLASS_ARMOR_MAIL)
        return true;

    StatsWeightCalculator calculator(const_cast<Player*>(bot));
    calculator.SetUpForEquipCompare();
    return calculator.CalculatePiece(worn) <= 0.0f;
}

InventoryResult ItemUsageValue::CanUseKnowing(Player const* bot, ItemTemplate const* proto, uint32 asKnown)
{
    if (!asKnown || !proto || proto->RequiredSpell != asKnown)
        return bot->CanUseItem(proto);
    ItemTemplate known = *proto;
    known.RequiredSpell = 0;
    return bot->CanUseItem(&known);
}

InventoryResult ItemUsageValue::CanUseKnowing(Player const* bot, Item* item, uint32 asKnown)
{
    InventoryResult const result = bot->CanUseItem(item);
    ItemTemplate const* const proto = item ? item->GetTemplate() : nullptr;
    if (result != EQUIP_ERR_NO_REQUIRED_PROFICIENCY || !asKnown || !proto || proto->RequiredSpell != asKnown)
        return result;
    if (InventoryResult const known = CanUseKnowing(bot, proto, asKnown); known != EQUIP_ERR_OK)
        return known;
    // what the core asks of the item after its template
    if (item->GetSkill() && !bot->GetSkillValue(item->GetSkill()))
        return result;
    if (proto->RequiredReputationFaction &&
        uint32(bot->GetReputationRank(proto->RequiredReputationFaction)) < proto->RequiredReputationRank)
        return EQUIP_ERR_CANT_EQUIP_REPUTATION;
    return EQUIP_ERR_OK;
}

namespace
{
// The other place on the body that takes an equal piece: a second ring, trinket or weapon. A two-hander in the main
// hand does not count against a pair of one-handers, since the first of them replaces it
std::optional<uint8> TwinSlot(Player const* bot, ItemTemplate const* proto, uint8 slot)
{
    switch (slot)
    {
        case EQUIPMENT_SLOT_FINGER1:
            return EQUIPMENT_SLOT_FINGER2;
        case EQUIPMENT_SLOT_FINGER2:
            return EQUIPMENT_SLOT_FINGER1;
        case EQUIPMENT_SLOT_TRINKET1:
            return EQUIPMENT_SLOT_TRINKET2;
        case EQUIPMENT_SLOT_TRINKET2:
            return EQUIPMENT_SLOT_TRINKET1;
        case EQUIPMENT_SLOT_MAINHAND:
        case EQUIPMENT_SLOT_OFFHAND:
            // Of the two-handers only those a Titan Grip wields get here
            if (!bot->CanDualWield() || !(proto->InventoryType == INVTYPE_WEAPON ||
                                          (proto->InventoryType == INVTYPE_2HWEAPON && bot->CanTitanGrip())))
                return std::nullopt;
            return slot == EQUIPMENT_SLOT_MAINHAND ? EQUIPMENT_SLOT_OFFHAND : EQUIPMENT_SLOT_MAINHAND;
        default:
            return std::nullopt;
    }
}
}  // namespace

ItemUsage ItemUsageValue::QueryItemUsageForEquip(ItemTemplate const* itemProto, int32 randomPropertyId, uint32 asKnown,
                                                 uint32* copies)
{
    if (CanUseKnowing(bot, itemProto, asKnown) != EQUIP_ERR_OK)
        return ITEM_USAGE_NONE;

    if (itemProto->InventoryType == INVTYPE_NON_EQUIP)
        return ITEM_USAGE_NONE;

    if (itemProto->Class == ITEM_CLASS_QUIVER)
        return QueryItemUsageForQuiver(itemProto);

    Item* pItem = Item::CreateItem(itemProto->ItemId, 1, bot);
    if (!pItem)
        return ITEM_USAGE_NONE;

    uint16 dest;
    InventoryResult result = botAI->CanEquipItem(NULL_SLOT, dest, pItem, true, true);
    // its refusal for the spell the bot is taken to know: what it asks after that (two hands, a second weapon) goes by
    // the slot found below
    if (asKnown && result == EQUIP_ERR_NO_REQUIRED_PROFICIENCY)
        result = CanUseKnowing(bot, pItem, asKnown);
    pItem->RemoveFromUpdateQueueOf(bot);
    delete pItem;

    if (result != EQUIP_ERR_OK && result != EQUIP_ERR_CANT_CARRY_MORE_OF_THIS)
        return ITEM_USAGE_NONE;

    // Check if unique items are equipped or not
    bool needToCheckUnique = result == EQUIP_ERR_CANT_CARRY_MORE_OF_THIS ||
         itemProto->HasFlag(ITEM_FLAG_UNIQUE_EQUIPPABLE);

    // A worn copy makes a second one unwearable (the core refuses it); a copy in the bags or the bank does not
    if (needToCheckUnique && bot->HasItemOrGemWithIdEquipped(itemProto->ItemId, 1))
        return ITEM_USAGE_NONE;

    if (itemProto->Class == ITEM_CLASS_CONTAINER)
    {
        if (itemProto->SubClass != ITEM_SUBCLASS_CONTAINER)
            return ITEM_USAGE_NONE;  // Todo add logic for non-bag containers. We want to look at professions/class and
                                     // only replace if non-bag is larger than bag.
        if (SmallestBagSize(bot) >= itemProto->ContainerSlots)
            return ITEM_USAGE_NONE;

        return ITEM_USAGE_EQUIP;
    }

    if (itemProto->Class == ITEM_CLASS_WEAPON && itemProto->SubClass == ITEM_SUBCLASS_WEAPON_MISC)
        return ITEM_USAGE_NONE;

    bool shouldEquip = false;
    StatsWeightCalculator calculator(bot);
    calculator.SetUpForEquipCompare();

    // The bag copy is valued as it is (item-use WI.17): its enchant and gems count. An item the bot does not hold
    // (loot, a vendor's, a reward) is its template
    Item* item = CurrentItem(itemProto);
    float itemScore = item && item->GetItemRandomPropertyId() == randomPropertyId
                          ? calculator.CalculatePiece(item)
                          : calculator.CalculateItem(itemProto->ItemId, randomPropertyId);
    bool const usefulStat = calculator.HasUsefulStat();

    if (itemScore > 0)
        shouldEquip = true;

    if (itemProto->Class == ITEM_CLASS_WEAPON && !sRandomItemMgr.CanEquipWeapon(itemProto, bot->getClass()))
        shouldEquip = false;
    if (itemProto->Class == ITEM_CLASS_ARMOR &&
        !sRandomItemMgr.CanEquipArmorKind(itemProto, bot->getClass(), bot->GetLevel()))
        shouldEquip = false;
    // EF.3: whether a lighter piece fits, and whether mail replaces one, depends on what the slot wears
    bool const holy = itemProto->Class == ITEM_CLASS_ARMOR && IsHolyPaladin(bot);

    uint8 possibleSlots = 1;
    uint8 dstSlot = botAI->FindEquipSlot(itemProto, NULL_SLOT, true);
    // Check if dest wasn't set correctly by CanEquipItem and use FindEquipSlot instead
    // This occurs with unique items that are already in the bots bags when CanEquipItem is called
    if (dest == 0 && dstSlot != NULL_SLOT)
    {
        // Construct dest from dstSlot
        dest = (INVENTORY_SLOT_BAG_0 << 8) | dstSlot;
    }

    if (dstSlot == EQUIPMENT_SLOT_FINGER1 || dstSlot == EQUIPMENT_SLOT_TRINKET1)
        possibleSlots = 2;

    // Check weapon case separately to keep things a bit cleaner
    bool have2HWeapon = false;
    bool isValidTGWeapon = false;

    if (dstSlot == EQUIPMENT_SLOT_MAINHAND)
    {
        Item* currentWeapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        have2HWeapon = currentWeapon && currentWeapon->GetTemplate()->InventoryType == INVTYPE_2HWEAPON;

        // Determine if the new weapon is a valid Titan Grip weapon
        isValidTGWeapon = (itemProto->SubClass == ITEM_SUBCLASS_WEAPON_AXE2 ||
                           itemProto->SubClass == ITEM_SUBCLASS_WEAPON_MACE2 ||
                           itemProto->SubClass == ITEM_SUBCLASS_WEAPON_SWORD2);

        // If the bot can Titan Grip, ignore any 2H weapon that isn't a 2H sword, mace, or axe.
        // If this weapon is 2H but not one of the valid TG weapon types, do not equip it at all.
        if (bot->CanTitanGrip() && itemProto->InventoryType == INVTYPE_2HWEAPON && !isValidTGWeapon)
            return ITEM_USAGE_NONE;

        // Now handle the logic for equipping and possible offhand slots
        // If the bot can Dual Wield and:
        // - The weapon is a one-hander (not 2H, not main-hand only) and we currently don't have a 2H weapon equipped
        // OR
        // - The bot can Titan Grip and it is a valid TG weapon
        // Then we can consider the offhand slot as well.
        if (bot->CanDualWield() && ((itemProto->InventoryType != INVTYPE_2HWEAPON &&
                                     itemProto->InventoryType != INVTYPE_WEAPONMAINHAND && !have2HWeapon) ||
                                    (bot->CanTitanGrip() && isValidTGWeapon)))
        {
            possibleSlots = 2;
        }
    }

    // What the piece is for one place on the body
    auto const usageAt = [&](uint16 place) -> ItemUsage
    {
        Item* oldItem = bot->GetItemByPos(place);
        float const oldScore = oldItem ? calculator.CalculatePiece(oldItem) : 0.0f;
        bool const servingMail = oldItem && oldScore > 0 && oldItem->GetTemplate()->Class == ITEM_CLASS_ARMOR &&
                                 oldItem->GetTemplate()->SubClass == ITEM_SUBCLASS_ARMOR_MAIL;
        bool const lighter =
            Strength::LighterArmorFits(bot->getClass(), holy, bot->GetLevel(), itemProto->SubClass, servingMail);
        bool const fits = shouldEquip || (lighter && itemScore > 0);

        // No item equipped: an unfit item fills the slot only for a stat that serves the spec, or when no stat
        // carries a weight (a white chest piece on a naked bot); one of only foreign stats stays in the bag
        if (!oldItem)
        {
            if (fits)
                return ITEM_USAGE_EQUIP;
            if (usefulStat)
                return ITEM_USAGE_BAD_EQUIP;
            return ITEM_USAGE_NONE;
        }

        ItemTemplate const* oldItemProto = oldItem->GetTemplate();
        int32 const oldRandomPropertyId = oldItem->GetInt32Value(ITEM_FIELD_RANDOM_PROPERTIES_ID);

        // A fitting item must beat the worn one's score times the threshold, whatever the worn item is; a worn
        // score at or below 0 counts as an empty slot. The same item with the same suffix never replaces itself.
        bool const sameItem = itemProto->ItemId == oldItemProto->ItemId && randomPropertyId == oldRandomPropertyId;
        bool const mailReplaces = Strength::MailReplacesLighter(bot->getClass(), holy, bot->GetLevel(),
                                                                itemProto->SubClass, itemScore, oldItemProto->SubClass);
        bool const shouldEquipInSlot = fits && !sameItem && (mailReplaces || BeatsWornScore(itemScore, oldScore));

        bool itemIsBroken =
            item && item->GetUInt32Value(ITEM_FIELD_DURABILITY) == 0 && item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY) > 0;
        bool oldItemIsBroken =
            oldItem->GetUInt32Value(ITEM_FIELD_DURABILITY) == 0 && oldItem->GetUInt32Value(ITEM_FIELD_MAXDURABILITY) > 0;

        if (shouldEquipInSlot)
        {
            switch (itemProto->Class)
            {
                case ITEM_CLASS_ARMOR:
                    if (oldItemProto->SubClass <= itemProto->SubClass)
                    {
                        // Need to add some logic to check second slot before returning, but as it happens, both of
                        // these return vals will result in an attempted equip action so it wouldn't have much effect
                        // currently
                        if (itemIsBroken && !oldItemIsBroken)
                            return ITEM_USAGE_BROKEN_EQUIP;
                        else
                            return ITEM_USAGE_REPLACE;
                    }
                    // A lower-subclass armor piece is handled by the default case below.
                    [[fallthrough]];
                default:
                {
                    if (itemIsBroken && !oldItemIsBroken)
                        return ITEM_USAGE_BROKEN_EQUIP;
                    else
                        return ITEM_USAGE_EQUIP;
                }
            }
        }

        // Item is not better but current item is broken and new one is not: a broken worn item counts as none.
        if (fits && oldItemIsBroken && !itemIsBroken)
            return ITEM_USAGE_EQUIP;
        return ITEM_USAGE_NONE;
    };

    for (uint8 i = 0; i < possibleSlots; i++)
    {
        uint16 const place = dest + i;
        ItemUsage const usage = usageAt(place);
        if (usage == ITEM_USAGE_NONE)
            continue;
        if (copies)
        {
            bool const oneOnly = needToCheckUnique || itemProto->ItemLimitCategory || itemProto->MaxCount == 1;
            std::optional<uint8> const twin =
                oneOnly ? std::nullopt : TwinSlot(bot, itemProto, static_cast<uint8>(place & 0xFF));
            *copies = twin && usageAt((INVENTORY_SLOT_BAG_0 << 8) | *twin) != ITEM_USAGE_NONE ? 2 : 1;
        }
        return usage;
    }
    return ITEM_USAGE_NONE;
}

ItemUsage ItemUsageValue::QueryItemUsageForAmmo(ItemTemplate const* proto)
{
    if (bot->getClass() != CLASS_HUNTER && bot->getClass() != CLASS_ROGUE && bot->getClass() != CLASS_WARRIOR)
        return ITEM_USAGE_NONE;

    Item* rangedWeapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
    uint32 requiredSubClass = 0;

    if (rangedWeapon)
    {
        switch (rangedWeapon->GetTemplate()->SubClass)
        {
            case ITEM_SUBCLASS_WEAPON_GUN:
                requiredSubClass = ITEM_SUBCLASS_BULLET;
                break;
            case ITEM_SUBCLASS_WEAPON_BOW:
            case ITEM_SUBCLASS_WEAPON_CROSSBOW:
                requiredSubClass = ITEM_SUBCLASS_ARROW;
                break;
        }
    }

    // Ensure the item is the correct ammo type for the equipped ranged weapon
    if (proto->SubClass == requiredSubClass)
    {
        uint32 currentAmmoId = Upkeep::EquippedAmmoId(bot);

        // Check if the bot has an ammo type assigned (and some of it left)
        if (currentAmmoId == 0)
            return ITEM_USAGE_EQUIP;  // Equip the ammo if no ammo
        // Compare new ammo vs current equipped ammo
        ItemTemplate const* currentAmmoProto = sObjectMgr->GetItemTemplate(currentAmmoId);
        if (currentAmmoProto)
        {
            uint32 const currentAmmoDPS =
                Planner::AmmoDamageOf(currentAmmoProto->Damage[0].DamageMin, currentAmmoProto->Damage[0].DamageMax);
            uint32 const newAmmoDPS = Planner::AmmoDamageOf(proto->Damage[0].DamageMin, proto->Damage[0].DamageMax);

            if (newAmmoDPS > currentAmmoDPS) // New ammo meets upgrade condition
                return ITEM_USAGE_EQUIP;

            if (newAmmoDPS < currentAmmoDPS) // New ammo is worse
                return ITEM_USAGE_NONE;
        }
        // A persistent bot's ammo (WU28): the stock rule its shopping list buys by
        Planner::StockDecision const stock = Planner::StockFor(bot, botAI, proto);
        if (stock.decided)
            return stock.buy ? ITEM_USAGE_AMMO : stock.kept ? ITEM_USAGE_KEEP : ITEM_USAGE_NONE;
        float ammoCount = BetterStacks(proto, "ammo");
        float const requiredAmmo = (bot->getClass() == CLASS_HUNTER) ? 8 : 2;  // Hunters get 8 stacks, others 2
        // Ensure we have enough ammo in the inventory
        if (ammoCount < requiredAmmo)
        {
            ammoCount += CurrentStacks(proto);

            if (ammoCount < requiredAmmo)  // Buy ammo to reach the proper supply
                return ITEM_USAGE_AMMO;
            else if (ammoCount < requiredAmmo + 1)
                return ITEM_USAGE_KEEP;  // Keep the ammo if we don't have too much.
        }
    }
    return ITEM_USAGE_NONE;
}

bool ItemUsageValue::KeepsByCount(ItemTemplate const* proto, SkillPath::Path const* path)
{
    if (IsItemNeededForSkill(proto))
        return true;
    if (proto->Class == ITEM_CLASS_TRADE_GOODS || proto->Class == ITEM_CLASS_MISC || proto->Class == ITEM_CLASS_REAGENT)
    {
        bool const lowBagSpace = AI_VALUE(uint8, "bag space") > 50;
        return path ? IsItemNeededForClassSpell(proto) : IsItemNeededForUsefullSpell(proto, lowBagSpace);
    }
    // A recipe the bot may learn and does not know (EC20: the taught spell is the second, not the third, which no
    // recipe has, so every recipe of a held craft was kept, known ones too); a book while its pool can teach (WPC46)
    if (proto->Class == ITEM_CLASS_RECIPE)
        return !Planner::RecipeItemKnown(bot, proto->ItemId, TaughtSpellOf(proto)) &&
               bot->CanUseItem(proto) == EQUIP_ERR_OK;
    return false;
}

ParsedItemUsage ItemUsageValue::GetItemIdFromQualifier()
{
    ParsedItemUsage parsed;

    size_t const pos = qualifier.find(",");
    if (pos != std::string::npos)
    {
        parsed.itemId = atoi(qualifier.substr(0, pos).c_str());
        parsed.randomPropertyId = atoi(qualifier.substr(pos + 1).c_str());
        return parsed;
    }
    else
        parsed.itemId = atoi(qualifier.c_str());
    return parsed;
}

ItemUsage ItemUsageValue::QueryItemUsageForQuiver(ItemTemplate const* proto)
{
    if (bot->getClass() != CLASS_HUNTER)
        return ITEM_USAGE_NONE;

    Item* ranged = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
    if (!ranged)
        return ITEM_USAGE_NONE;

    uint32 neededSubClass;
    switch (ranged->GetTemplate()->SubClass)
    {
        case ITEM_SUBCLASS_WEAPON_BOW:
        case ITEM_SUBCLASS_WEAPON_CROSSBOW:
            neededSubClass = ITEM_SUBCLASS_QUIVER;
            break;
        case ITEM_SUBCLASS_WEAPON_GUN:
            neededSubClass = ITEM_SUBCLASS_AMMO_POUCH;
            break;
        default:
            return ITEM_USAGE_NONE;
    }

    if (proto->SubClass != neededSubClass)
        return ITEM_USAGE_NONE;

    Bag* quiver = GetEquippedQuiver(bot);
    if (!quiver)
    {
        for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
            if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                return ITEM_USAGE_EQUIP;

        return ITEM_USAGE_NONE;
    }

    // The core only swaps if the old contents fit into the new bag
    if (quiver->GetTemplate()->SubClass != neededSubClass)
        return quiver->IsEmpty() ? ITEM_USAGE_EQUIP : ITEM_USAGE_NONE;

    return quiver->GetBagSize() < proto->ContainerSlots ? ITEM_USAGE_EQUIP : ITEM_USAGE_NONE;
}

Bag* ItemUsageValue::GetEquippedQuiver(Player* bot)
{
    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        if (Bag* bag = bot->GetBagByPos(slot))
            if (bag->GetTemplate()->Class == ITEM_CLASS_QUIVER)
                return bag;

    return nullptr;
}

uint32 ItemUsageValue::SmallestBagSize(Player* bot)
{
    uint32 smallest = 0;
    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
    {
        Bag const* const bag = bot->GetBagByPos(slot);
        if (!bag)
            return 0;

        if (slot == INVENTORY_SLOT_BAG_START || bag->GetBagSize() < smallest)
            smallest = bag->GetBagSize();
    }

    return smallest;
}

namespace
{
// A disenchant's yields at their worth: to the bot (what its skill path would pay, a vendor or a listing), or with no
// bot to any bot (a vendor or a listing); `listed` whether a yield has a listing's proceeds
struct DisenchantYields
{
    ItemUsageValue::DisenchantOutlet outlet;
    bool listed = false;
};

DisenchantYields DisenchantYieldsOf(PlayerbotAI* botAI, ItemTemplate const* proto)
{
    DisenchantYields out;
    if (!proto || !proto->DisenchantID || !Planner::RecipeIndexReady())
        return out;
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    Recipes::Process const* process = index ? index->DisenchantOf(proto->DisenchantID) : nullptr;
    if (!process)
        return out;
    SkillPath::Path const* path = botAI ? Planner::KeptPath(botAI) : nullptr;
    Market::View const market = Planner::MarketView();
    std::vector<WorldTravel::OutletYield> yields;
    yields.reserve(process->yields.size());
    for (Recipes::Yield const& yield : process->yields)
    {
        ItemTemplate const* yieldProto = sObjectMgr->GetItemTemplate(yield.item);
        uint32 const vendor = yieldProto ? yieldProto->SellPrice : 0;  // plain copper, as the item's sale (WR14d)
        SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, yield.item) : nullptr;
        out.outlet.usedByPath = out.outlet.usedByPath || material;
        // the other buyer is the auction: a listing's proceeds (WA7a), 0 without a typical price
        uint32 const proceeds = Planner::MarketProceeds(market, yield.item);
        out.listed = out.listed || proceeds;
        yields.push_back(
            {yield.expected, WorldTravel::YieldWorthEach(material ? material->copperEach : 0, vendor, proceeds)});
    }
    out.outlet.worthEach = WorldTravel::DisenchantWorth(yields);
    return out;
}
}  // namespace

ItemUsageValue::DisenchantOutlet ItemUsageValue::DisenchantOutletOf(PlayerbotAI* botAI, ItemTemplate const* proto)
{
    if (!botAI)
        return {};
    return DisenchantYieldsOf(botAI, proto).outlet;
}

uint32 ItemUsageValue::DisenchantSaleWorthEach(ItemTemplate const* proto)
{
    DisenchantYields const yields = DisenchantYieldsOf(nullptr, proto);
    return yields.listed ? yields.outlet.worthEach : 0;
}

uint32 ItemUsageValue::ItemWorth(ItemTemplate const* proto, ItemUsage usage, uint32 count, uint32 keptWorthEach,
                                 uint32 useWorthEach, uint32 outletWorthEach)
{
    if (!proto)
        return 0;

    WorldTravel::ItemFacts facts;
    switch (usage)
    {
        case ITEM_USAGE_QUEST:
            facts.Quest = true;
            break;
        case ITEM_USAGE_KEEP:
            facts.Kept = true;
            break;
        case ITEM_USAGE_BANK:
            facts.LaterWorthEach = keptWorthEach;
            facts.Kept = !keptWorthEach;
            break;
        case ITEM_USAGE_EQUIP:
        case ITEM_USAGE_REPLACE:
        case ITEM_USAGE_BAD_EQUIP:
        case ITEM_USAGE_BROKEN_EQUIP:
            facts.Upgrade = true;
            break;
        case ITEM_USAGE_USE:
        case ITEM_USAGE_SKILL:
        case ITEM_USAGE_AMMO:
            facts.Used = true;
            break;
        default:  // none, vendor, auction and disenchant items sell
            break;
    }

    // A starter is priceless only by its usage: one the bot does not own is an ordinary item (questing QU14)
    facts.Hearthstone = proto->ItemId == ITEM_HEARTHSTONE;
    return WorldTravel::ItemWorth(WorldTravel::ClassifyForSpace(facts), proto->SellPrice,
                                  static_cast<uint32>(std::max<int32>(proto->BuyPrice, 0)), count, facts.LaterWorthEach,
                                  useWorthEach, outletWorthEach);
}

bool ItemUsageValue::IsItemUsefulForQuest(Player* player, ItemTemplate const* proto)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return false;

    // Core loot gating predicate: also covers quest source items (ItemDrop,
    // e.g. quest keys). The local objective check below is kept because this
    // predicate skips non-raid quests for raid groups.
    if (player->HasQuestForItem(proto->ItemId))
        return true;

    for (uint16 slot = 0; slot < player->GetQuestLogSize(); ++slot)
    {
        uint32 entry = player->GetQuestSlotQuestId(slot);
        Quest const* quest = sObjectMgr->GetQuestTemplate(entry);
        if (!quest)
            continue;

        // Check if the item itself is needed for the quest
        for (uint8 i = 0; i < 4; i++)
        {
            if (quest->RequiredItemId[i] == proto->ItemId)
            {
                if (player->GetItemCount(proto->ItemId, false) >= quest->RequiredItemCount[i])
                    continue;

                return true; // Item is directly required for a quest
            }
        }

        // Check if the item has spells that create a required quest item
        for (uint8 i = 0; i < MAX_ITEM_SPELLS; i++)
        {
            uint32 spellId = proto->Spells[i].SpellId;
            if (!spellId)
                continue;

            SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
            if (!spellInfo)
                continue;

            for (uint8 effectIndex = 0; effectIndex < MAX_SPELL_EFFECTS; effectIndex++)
            {
                if (spellInfo->Effects[effectIndex].Effect == SPELL_EFFECT_CREATE_ITEM)
                {
                    uint32 createdItemId = spellInfo->Effects[effectIndex].ItemType;

                    // Check if the created item is required for a quest
                    for (uint8 j = 0; j < 4; j++)
                    {
                        if (quest->RequiredItemId[j] == createdItemId)
                        {
                            if (player->GetItemCount(createdItemId, false) >= quest->RequiredItemCount[j])
                                continue;

                            return true; // Item is useful because it creates a required quest item
                        }
                    }
                }
            }
        }
    }

    return false; // Item is not useful for any active quests
}

bool ItemUsageValue::IsStartQuestItemUsefulFor(Player* player, ItemTemplate const* proto)
{
    if (!proto->StartQuest)
        return false;

    Quest const* quest = sObjectMgr->GetQuestTemplate(proto->StartQuest);
    return quest && player->GetQuestStatus(proto->StartQuest) == QUEST_STATUS_NONE &&
        QuestAction::CanAcceptQuest(player, quest);
}

bool ItemUsageValue::IsItemNeededForSkill(ItemTemplate const* proto)
{
    // The professions' tool table (WR.12) first: every tool a recipe of the bot's professions asks for (WR14e: a
    // sale trip sold a scribe's Virtuoso Inking Set, so its inks had none)
    for (ProfessionRules::ToolRow const& row : ProfessionRules::TOOLS)
        if (row.Item == proto->ItemId && botAI->HasSkill(static_cast<SkillType>(row.Which)))
            return true;
    switch (proto->ItemId)
    {
        case 756:  // Tunnel Pick
            return botAI->HasSkill(SKILL_MINING);
        case 778:  // Kobold Excavation Pick
            return botAI->HasSkill(SKILL_MINING);
        case 1819:  // Gouging Pick
            return botAI->HasSkill(SKILL_MINING);
        case 1893:  // Miner's Revenge
            return botAI->HasSkill(SKILL_MINING);
        case 1959:  // Cold Iron Pick
            return botAI->HasSkill(SKILL_MINING);
        case 2901:  // Mining Pick
            return botAI->HasSkill(SKILL_MINING);
        case 9465:  // Digmaster 5000
            return botAI->HasSkill(SKILL_MINING);
        case 20723:  // Brann's Trusty Pick
            return botAI->HasSkill(SKILL_MINING);
        case 40772:  // Gnomish Army Knife
            return botAI->HasSkill(SKILL_MINING) || botAI->HasSkill(SKILL_ENGINEERING) || botAI->HasSkill(SKILL_BLACKSMITHING) || botAI->HasSkill(SKILL_COOKING) || botAI->HasSkill(SKILL_SKINNING);
        case 40892:  // Hammer Pick
            return botAI->HasSkill(SKILL_MINING) || botAI->HasSkill(SKILL_BLACKSMITHING);
        case 40893:  // Bladed Pickaxe
            return botAI->HasSkill(SKILL_MINING) || botAI->HasSkill(SKILL_SKINNING);
        case 5956:  // Blacksmith Hammer
            return botAI->HasSkill(SKILL_BLACKSMITHING) || botAI->HasSkill(SKILL_ENGINEERING);
        case 6219:  // Arclight Spanner
            return botAI->HasSkill(SKILL_ENGINEERING);
        case 6218:  // Runed copper rod
            return botAI->HasSkill(SKILL_ENCHANTING);
        case 6339:  // Runed silver rod
            return botAI->HasSkill(SKILL_ENCHANTING);
        case 11130:  // Runed golden rod
            return botAI->HasSkill(SKILL_ENCHANTING);
        case 11145:  // Runed truesilver rod
            return botAI->HasSkill(SKILL_ENCHANTING);
        case 16207:  // Runed Arcanite Rod
            return botAI->HasSkill(SKILL_ENCHANTING);
        case 7005:  // Skinning Knife
            return botAI->HasSkill(SKILL_SKINNING);
        case 12709:
            return botAI->HasSkill(SKILL_SKINNING);
        case 19901:
            return botAI->HasSkill(SKILL_SKINNING);
        case 4471:  // Flint and Tinder
            return botAI->HasSkill(SKILL_COOKING);
        case 4470:  // Simple Wood
            return botAI->HasSkill(SKILL_COOKING);
        case 6256:  // Fishing Rod
            return botAI->HasSkill(SKILL_FISHING);
    }

    return false;
}

bool ItemUsageValue::IsItemUsefulForSkill(ItemTemplate const* proto)
{
    switch (proto->Class)
    {
        case ITEM_CLASS_TRADE_GOODS:
        case ITEM_CLASS_MISC:
        case ITEM_CLASS_REAGENT:
        case ITEM_CLASS_GEM:
        {
            if (botAI->HasSkill(SKILL_TAILORING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_TAILORING))
                return true;
            if (botAI->HasSkill(SKILL_LEATHERWORKING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_LEATHERWORKING))
                return true;
            if (botAI->HasSkill(SKILL_ENGINEERING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_ENGINEERING))
                return true;
            if (botAI->HasSkill(SKILL_BLACKSMITHING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_BLACKSMITHING))
                return true;
            if (botAI->HasSkill(SKILL_ALCHEMY) && RandomItemMgr::IsUsedBySkill(proto, SKILL_ALCHEMY))
                return true;
            if (botAI->HasSkill(SKILL_ENCHANTING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_ENCHANTING))
                return true;
            if (botAI->HasSkill(SKILL_FISHING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_FISHING))
                return true;
            if (botAI->HasSkill(SKILL_FIRST_AID) && RandomItemMgr::IsUsedBySkill(proto, SKILL_FIRST_AID))
                return true;
            if (botAI->HasSkill(SKILL_COOKING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_COOKING))
                return true;
            if (botAI->HasSkill(SKILL_JEWELCRAFTING) && RandomItemMgr::IsUsedBySkill(proto, SKILL_JEWELCRAFTING))
                return true;
            if (botAI->HasSkill(SKILL_MINING) && (RandomItemMgr::IsUsedBySkill(proto, SKILL_MINING) ||
                                                  RandomItemMgr::IsUsedBySkill(proto, SKILL_BLACKSMITHING) ||
                                                  RandomItemMgr::IsUsedBySkill(proto, SKILL_JEWELCRAFTING) ||
                                                  RandomItemMgr::IsUsedBySkill(proto, SKILL_ENGINEERING)))
                return true;
            if (botAI->HasSkill(SKILL_SKINNING) && (RandomItemMgr::IsUsedBySkill(proto, SKILL_SKINNING) ||
                                                    RandomItemMgr::IsUsedBySkill(proto, SKILL_LEATHERWORKING)))
                return true;
            if (botAI->HasSkill(SKILL_HERBALISM) && (RandomItemMgr::IsUsedBySkill(proto, SKILL_HERBALISM) ||
                                                     RandomItemMgr::IsUsedBySkill(proto, SKILL_ALCHEMY)))
                return true;

            return false;
        }
        case ITEM_CLASS_RECIPE:
        {
            if (bot->HasSpell(TaughtSpellOf(proto)))
                break;

            switch (proto->SubClass)
            {
                case ITEM_SUBCLASS_LEATHERWORKING_PATTERN:
                    return botAI->HasSkill(SKILL_LEATHERWORKING);
                case ITEM_SUBCLASS_TAILORING_PATTERN:
                    return botAI->HasSkill(SKILL_TAILORING);
                case ITEM_SUBCLASS_ENGINEERING_SCHEMATIC:
                    return botAI->HasSkill(SKILL_ENGINEERING);
                case ITEM_SUBCLASS_BLACKSMITHING:
                    return botAI->HasSkill(SKILL_BLACKSMITHING);
                case ITEM_SUBCLASS_COOKING_RECIPE:
                    return botAI->HasSkill(SKILL_COOKING);
                case ITEM_SUBCLASS_ALCHEMY_RECIPE:
                    return botAI->HasSkill(SKILL_ALCHEMY);
                case ITEM_SUBCLASS_FIRST_AID_MANUAL:
                    return botAI->HasSkill(SKILL_FIRST_AID);
                case ITEM_SUBCLASS_ENCHANTING_FORMULA:
                    return botAI->HasSkill(SKILL_ENCHANTING);
                case ITEM_SUBCLASS_FISHING_MANUAL:
                    return botAI->HasSkill(SKILL_FISHING);
            }
        }
    }

    return false;
}

namespace
{
    // Crafting chains can be cyclic: Remember which items are already being evaluated
    // further up the stack and stop as soon as a cycle closes.
    thread_local std::unordered_set<uint32> itemsBeingEvaluated;

    class UsefullSpellRecursionGuard
    {
    public:
        explicit UsefullSpellRecursionGuard(uint32 itemId)
            : _itemId(itemId), _entered(itemsBeingEvaluated.insert(itemId).second)
        {
        }

        ~UsefullSpellRecursionGuard()
        {
            if (_entered)
                itemsBeingEvaluated.erase(_itemId);
        }

        UsefullSpellRecursionGuard(UsefullSpellRecursionGuard const&) = delete;
        UsefullSpellRecursionGuard& operator=(UsefullSpellRecursionGuard const&) = delete;

        bool Entered() const { return _entered; }

    private:
        uint32 _itemId;
        bool _entered;
    };
}

bool ItemUsageValue::IsItemNeededForUsefullSpell(ItemTemplate const* proto, bool checkAllReagents)
{
    UsefullSpellRecursionGuard guard(proto->ItemId);
    if (!guard.Entered())
        return false;

    // The class spells' reagents are one list (ClassReagents.h); the loop reads the profession spells
    if (IsItemNeededForClassSpell(proto))
        return true;

    for (auto spellId : SpellsUsingItem(proto->ItemId, bot))
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        if (checkAllReagents && !HasItemsNeededForSpell(spellId, proto))
            continue;

        // Generic profession spells must not make every trainer recipe's reagent worth hoarding
        if (SpellGivesSkillUp(spellId, bot))
            return true;

        uint32 newItemId = spellInfo->Effects[EFFECT_0].ItemType;
        if (newItemId && newItemId != proto->ItemId)
        {
            ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", newItemId);

            if (usage != ITEM_USAGE_REPLACE && usage != ITEM_USAGE_EQUIP && usage != ITEM_USAGE_AMMO &&
                usage != ITEM_USAGE_QUEST && usage != ITEM_USAGE_SKILL && usage != ITEM_USAGE_USE)
                continue;

            return true;
        }
    }

    return false;
}

bool ItemUsageValue::IsItemNeededForClassSpell(ItemTemplate const* proto)
{
    std::vector<uint32> const reagents = ClassSpellReagents(bot);
    return std::binary_search(reagents.begin(), reagents.end(), proto->ItemId);
}

ClassReagents::Lists ClassReagentReader::Read(Player* bot)
{
    std::vector<ClassReagents::Spell> spells;
    uint8 const activeSpec = bot->GetActiveSpec();
    for (auto const& [spellId, spell] : bot->GetSpellMap())
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->SpellFamilyName == SPELLFAMILY_GENERIC)
            continue;
        SpellInfo const* paid = sSpellMgr->GetSpellInfo(ClassReagents::PaidBy(spellId));
        if (!paid)
            continue;

        ClassReagents::Spell entry;
        entry.spellId = spellId;
        entry.first = sSpellMgr->GetFirstSpellInChain(spellId);
        entry.rank = sSpellMgr->GetSpellRank(spellId);
        bool const removed = spell->State == PLAYERSPELL_REMOVED;
        entry.usable = SpellIdRules::Usable(removed, spell->Active, spell->specMask, activeSpec);
        // A spell the server charges no reagents for (Glyph of Renewed Life) uses none
        entry.free = bot->CanNoReagentCast(paid);
        for (uint8 i = 0; i < MAX_SPELL_REAGENTS; ++i)
            if (paid->ReagentCount[i] > 0 && paid->Reagent[i] > 0)
                entry.costs[i] = {static_cast<uint32>(paid->Reagent[i]), paid->ReagentCount[i]};
        spells.push_back(entry);
    }
    return ClassReagents::Read(std::move(spells));
}

std::vector<uint32> ItemUsageValue::ClassSpellReagents(Player* bot) { return ClassReagentReader::Read(bot).kept; }

static SpellInfo const* GetTemporaryEnchantSpell(ItemTemplate const* proto)
{
    for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
    {
        uint32 spellId = proto->Spells[i].SpellId;
        if (!spellId)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        for (uint8 j = 0; j < MAX_SPELL_EFFECTS; ++j)
            if (spellInfo->Effects[j].Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY)
                return spellInfo;
    }

    return nullptr;
}

// True for rogue poisons: their temporary enchant spell is the rogue family and carries a
// per-poison family flag (stones/oils share the subclass but use family-less spells).
static bool IsRoguePoison(ItemTemplate const* proto)
{
    if (proto->SubClass != ITEM_SUBCLASS_CONSUMABLE_OTHER)
        return false;

    SpellInfo const* useSpell = GetTemporaryEnchantSpell(proto);
    return useSpell && useSpell->SpellFamilyName == SPELLFAMILY_ROGUE && !useSpell->SpellFamilyFlags.IsEqual(0, 0, 0);
}

bool ItemUsageValue::IsTemporaryWeaponEnchantment(ItemTemplate const* proto)
{
    return GetTemporaryEnchantSpell(proto) != nullptr;
}

bool ItemUsageValue::IsBestPoison(ItemTemplate const* proto)
{
    // Family comes from the use spell's SpellFamilyFlags (per poison type), not item ids.
    if (!IsRoguePoison(proto))
        return false;

    SpellInfo const* useSpell = GetTemporaryEnchantSpell(proto);

    // Keep only the highest-item-level poison per family (one family per weapon); lower ranks
    // fall through to VENDOR/AH.
    for (Item* item : botAI->GetInventoryItems())
    {
        ItemTemplate const* other = item->GetTemplate();
        if (!other || other->ItemId == proto->ItemId)
            continue;
        if (!IsRoguePoison(other))
            continue;

        // Unusable higher ranks (level or class restriction) must not block a usable lower rank.
        if (bot->CanUseItem(other) != EQUIP_ERR_OK)
            continue;

        SpellInfo const* otherUseSpell = GetTemporaryEnchantSpell(other);
        if (otherUseSpell && otherUseSpell->SpellFamilyFlags == useSpell->SpellFamilyFlags &&
            other->ItemLevel > proto->ItemLevel)
            return false;
    }

    return true;
}

bool ItemUsageValue::HasItemsNeededForSpell(uint32 spellId, ItemTemplate const* proto)
{
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return false;

    for (uint8 i = 0; i < MAX_SPELL_REAGENTS; i++)
    {
        // Same validity check Spell::CheckItems uses: invalid/sentinel reagent ids are skipped.
        if (spellInfo->Reagent[i] <= 0)
            continue;

        if (proto && proto->ItemId == uint32(spellInfo->Reagent[i]) &&
            spellInfo->ReagentCount[i] == 1)  // If we only need 1 item then current item does not need to be
                                              // checked since we are looting/buying or already have it.
            continue;

        ItemTemplate const* reqProto = sObjectMgr->GetItemTemplate(spellInfo->Reagent[i]);
        if (!reqProto)
            continue;

        uint32 count = AI_VALUE2(uint32, "item count", reqProto->Name1);

        if (count < spellInfo->ReagentCount[i])
            return false;
    }

    return true;
}

Item* ItemUsageValue::CurrentItem(ItemTemplate const* proto)
{
    Item* bestItem = nullptr;
    std::vector<Item*> found = AI_VALUE2(std::vector<Item*>, "inventory items", chat->FormatItem(proto));
    for (auto item : found)
    {
        if (bestItem && item->GetUInt32Value(ITEM_FIELD_DURABILITY) < bestItem->GetUInt32Value(ITEM_FIELD_DURABILITY))
            continue;

        if (bestItem && item->GetCount() < bestItem->GetCount())
            continue;

        bestItem = item;
    }

    return bestItem;
}

float ItemUsageValue::CurrentStacks(ItemTemplate const* proto)
{
    uint32 maxStack = proto->GetMaxStackSize();

    std::vector<Item*> found = AI_VALUE2(std::vector<Item*>, "inventory items", chat->FormatItem(proto));

    float itemCount = 0;

    for (auto stack : found)
    {
        itemCount += stack->GetCount();
    }

    return itemCount / maxStack;
}

float ItemUsageValue::BetterStacks(ItemTemplate const* proto, std::string const itemType)
{
    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", itemType);

    float stacks = 0;

    for (auto& otherItem : items)
    {
        ItemTemplate const* otherProto = otherItem->GetTemplate();

        if (otherProto->Class != proto->Class || otherProto->SubClass != proto->SubClass)
            continue;

        if (otherProto->ItemLevel < proto->ItemLevel)
            continue;

        if (otherProto->ItemId == proto->ItemId)
            continue;

        stacks += CurrentStacks(otherProto);
    }

    return stacks;
}

float ItemUsageValue::BetterStockStacks(ItemTemplate const* proto, bool hasMana)
{
    std::pair<ItemUse::Kind, std::uint8_t> const kind = StockKindOf(proto->ItemId, hasMana);
    float stacks = 0;
    for (Item* otherItem : botAI->GetInventoryItems())
    {
        ItemTemplate const* otherProto = otherItem->GetTemplate();
        if (otherProto->Class != proto->Class || otherProto->SubClass != proto->SubClass ||
            otherProto->ItemLevel < proto->ItemLevel || otherProto->ItemId == proto->ItemId)
            continue;
        if (StockKindOf(otherProto->ItemId, hasMana) != kind)
            continue;
        stacks += CurrentStacks(otherProto);
    }
    return stacks;
}

std::vector<uint32> ItemUsageValue::SpellsUsingItem(uint32 itemId, Player* bot)
{
    std::vector<uint32> retSpells;

    PlayerSpellMap const& spellMap = bot->GetSpellMap();

    for (auto& spell : spellMap)
    {
        uint32 spellId = spell.first;

        if (spell.second->State == PLAYERSPELL_REMOVED || !spell.second->Active)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        // Skip only spells the server itself will not charge reagents for (Glyph of Renewed Life);
        // SPELL_ATTR_PASSIVE alone does not mean the reagent is unused.
        if (bot->CanNoReagentCast(spellInfo))
            continue;

        // Profession spells are generic-family; only their crafting spells (CREATE_ITEM) count. Class spells are
        // not read here: their reagents are one list (ClassSpellReagents).
        if (spellInfo->Effects[EFFECT_0].Effect != SPELL_EFFECT_CREATE_ITEM ||
            spellInfo->SpellFamilyName != SPELLFAMILY_GENERIC)
            continue;

        for (uint8 i = 0; i < MAX_SPELL_REAGENTS; i++)
            if (spellInfo->ReagentCount[i] > 0 && uint32(spellInfo->Reagent[i]) == itemId)
                retSpells.push_back(spellId);
    }

    return retSpells;
}

inline int32 SkillGainChance(uint32 SkillValue, uint32 GrayLevel, uint32 GreenLevel, uint32 YellowLevel)
{
    if (SkillValue >= GrayLevel)
        return sWorld->getIntConfig(CONFIG_SKILL_CHANCE_GREY) * 10;

    if (SkillValue >= GreenLevel)
        return sWorld->getIntConfig(CONFIG_SKILL_CHANCE_GREEN) * 10;

    if (SkillValue >= YellowLevel)
        return sWorld->getIntConfig(CONFIG_SKILL_CHANCE_YELLOW) * 10;

    return sWorld->getIntConfig(CONFIG_SKILL_CHANCE_ORANGE) * 10;
}

bool ItemUsageValue::SpellGivesSkillUp(uint32 spellId, Player* bot)
{
    SkillLineAbilityMapBounds bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);

    for (SkillLineAbilityMap::const_iterator _spell_idx = bounds.first; _spell_idx != bounds.second; ++_spell_idx)
    {
        SkillLineAbilityEntry const* skill = _spell_idx->second;
        if (skill->SkillLine)
        {
            uint32 SkillValue = bot->GetPureSkillValue(skill->SkillLine);

            if (SkillGainChance(SkillValue, skill->TrivialSkillLineRankHigh,
                                (skill->TrivialSkillLineRankHigh + skill->TrivialSkillLineRankLow) / 2,
                                skill->TrivialSkillLineRankLow) > 0)
                return true;
        }
    }

    return false;
}

ItemUsage ItemUpgradeValue::Calculate()
{
    ParsedItemUsage parsed = GetItemIdFromQualifier();
    uint32 itemId = parsed.itemId;
    uint32 randomPropertyId = parsed.randomPropertyId;
    if (!itemId)
        return ITEM_USAGE_NONE;

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
    if (!proto)
        return ITEM_USAGE_NONE;

    // Made for a guildmate: not to wear (guilds WGU4c)
    if (Guilds::AllForOrders(bot, itemId))
        return ITEM_USAGE_NONE;

    // The units the skill path keeps for its quest's hand-ins are not put on (profession coverage WPC7e)
    if (SkillPath::Path const* const path = botAI->KeepsPossessions() ? Planner::KeptPath(botAI) : nullptr)
        if (uint32 const kept = SkillPath::HandInUnits(*path, itemId);
            kept && bot->GetItemCount(itemId, false) <= kept + (bot->HasItemOrGemWithIdEquipped(itemId, 1) ? 1 : 0))
            return ITEM_USAGE_NONE;

    ItemUsage equip = QueryItemUsageForEquip(proto, randomPropertyId, asKnown);
    if (equip != ITEM_USAGE_NONE)
        return equip;

    if (proto->Class == ITEM_CLASS_PROJECTILE && bot->CanUseItem(proto) == EQUIP_ERR_OK)
        return QueryItemUsageForAmmo(proto);

    return ITEM_USAGE_NONE;
}

uint32 ItemUpgradeValue::WearableCopies(ItemTemplate const* proto, int32 randomPropertyId)
{
    uint32 copies = 1;
    QueryItemUsageForEquip(proto, randomPropertyId, 0, &copies);
    return copies;
}
