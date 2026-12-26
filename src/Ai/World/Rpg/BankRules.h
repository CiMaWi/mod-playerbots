/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BANKRULES_H
#define _PLAYERBOT_BANKRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "BankMailTypes.h"
#include "ItemWorthRules.h"
#include "MailRules.h"

// The Player-free rules of a persistent bot's bank (bank-mail plan, WB.2): an item goes to the bank when it is worth
// more to this bot later than it fetches now. Header-only so tests/bank-rules-selftest.cpp checks the same code the
// server runs. All worth is in copper.
//
// A keep provider names, for one item, its later worth and the level it is due at (KeepAnswer). The providers are
// asked in KEEP_PROVIDERS' order; the highest later worth among the answers that keep wins. A new provider (materials
// for professions, auction stock, gear sets) is one function plus one line in KEEP_PROVIDERS, and the facts it reads
// as fields of KeepItemIn / KeepBotIn, filled by BankRulesInput.cpp.
//
// The bank visit and the knowledge use (signatures kept stable):
//   KeepAnswer DecideKeep(KeepItemIn const& item, KeepBotIn const& bot);   // the providers and the rule
//   BankPlan PlanBankVisit(BankIn const& in, std::vector<uint32_t> const& refused = {});
//                                                    // withdraw steps, then deposit steps; refused items stay put
//   std::vector<KeptEntry> KeptInBank(BankIn const& in, providers);       // the bank items kept now
//   uint32_t BankedStockGain(BankIn const& in);                           // the banked sale stock's gain (NR12b)
//   KnownBank ReadKnownBank(in, entries, laterBySlot, market);            // the stored knowledge, judged as a visit
//   void AssignStock(entries, laterBySlot, bags, bank);                   // demand's use stock per stack (WI9b)
//   void ClaimPathUnits(bags, bank, tried = {});                          // the path's units once per entry (NR19)
//   void JudgeStock(bags, bank, market);                                  // sale stock per entry (NR12a)
//   CarriedKeeps KeptInBags(BankIn const& in);                            // the bag items kept for a later level
//   bool ListsStack(CarriedKeeps const&, uint32_t itemGuid);              // the auction visit lists this bag stack
//   uint32_t KeptWorthEach(CarriedKeeps const&, uint32_t entry, uint8_t level);  // the item usage's O(k) lookup
//   DueTotal DueAt(std::vector<Kept> const& kept, uint8_t level);         // the kept items due at the level
//   char const* ChoiceWord(BankChoice), ReasonWord(BankReason);           // the `bank` decision row's words
//   SpaceAnswer DecideBankSpace(BankIn const& in, BankPlan const& plan);   // a bank bag slot and its bag (WR17)
// BankRulesInput.h builds BankIn from the live bags and bank (BuildBankIn) and refreshes the bot's BankKnowledge.
namespace BankMail
{
// The bank's item slots (BANK_SLOT_ITEM_START..END)
constexpr uint32_t BANK_ITEM_SLOTS = 28;
// Professions WR17: the engine's bank bag slots (BANK_SLOT_BAG_START..END); BankBagSlotPrices.dbc has rows beyond
// them (8-12 at 999999999 copper), so the rule stops here, not the price table
constexpr uint32_t BANK_BAG_SLOTS = 7;
// The levels ahead a kept item may be due at, until the config supplies one (BankMail.KeepLevelHorizon)
constexpr uint8_t DEFAULT_KEEP_LEVEL_HORIZON = 5;
// A later item counts as an upgrade when its score beats the worn one's times this (Playerbots.EquipUpgradeThreshold)
constexpr float DEFAULT_UPGRADE_THRESHOLD = 1.1f;
// Item use WI9b: the bank keeps up to this many more wanted stocks of a demand slot as stock for later [E]
constexpr float BANK_STOCK_SHARE = 1.0f;
// The due level of stock for later: no level makes it due, so it makes no bank trip (ErrandWaits, DueAt)
constexpr uint8_t STOCK_LATER_LEVEL = 255;
// Professions WR12: a recipe item is kept while the skill it needs lies at most this far above the bot's reference
// skill (its skill now, at least its level times SKILL_PER_LEVEL); the skill path's nearness falls to zero there
constexpr uint16_t RECIPE_KEEP_REACH = 75;
constexpr uint16_t SKILL_PER_LEVEL = 5;

// One profession skill of the bot and its value now
struct SkillRank
{
    uint16_t skill = 0;
    uint16_t value = 0;
};

// Who answers whether the bot wears a gear item (CS29b): the item usage (ItemUpgradeValue, the equip action's answer)
// for an item of the bot's level or below, the bank's prediction for a later level
enum class WearAnswer : uint8_t
{
    Predicted,
    ItemUsage
};

// The item usage's answers the bank reads (ItemUsage in ItemUsageValue.h; BankRulesInput.cpp asserts the numbers)
constexpr uint8_t USAGE_EQUIP = 1;
constexpr uint8_t USAGE_REPLACE = 2;
constexpr uint8_t USAGE_BAD_EQUIP = 3;

// The equip action wears an item the usage answers EQUIP, REPLACE or BAD_EQUIP for (EquipAction.cpp)
inline bool WornByUsage(uint8_t usage)
{
    return usage == USAGE_EQUIP || usage == USAGE_REPLACE || usage == USAGE_BAD_EQUIP;
}

struct KeepItemIn
{
    uint32_t itemGuid = 0;  // the item's low guid
    uint32_t entry = 0;
    uint32_t count = 1;
    uint32_t stackMax = 1;
    uint8_t requiredLevel = 0;
    uint32_t sellNow = 0;   // what selling it fetches now (WT's worth for a vendor), finite
    uint32_t useWorth = 0;  // what it is worth to a bot that uses it (WT's Use worth), finite
    // The prediction (WearAnswer::Predicted): the bot's class wears its kind at the item's level (weapon, armor type,
    // class, race), its stat score for this bot, the score of the worse item worn in the slots it takes, and whether
    // one of those slots is empty
    bool wearable = false;
    float score = 0.0f;
    float wornScore = 0.0f;
    bool slotEmpty = false;
    // A relic (idol, libram, totem, sigil) fits by its kind alone, as the random gear's relics skip the stat table
    // (RandomItemMgr::CanEquipArmor): no score, kept only for an empty relic slot
    bool relic = false;
    // The item usage (WearAnswer::ItemUsage): its answer for the item now (ItemUsage's number), read instead of the
    // prediction's fields
    WearAnswer wearAnswer = WearAnswer::Predicted;
    uint8_t usage = 0;
    // Item use WI9b, demand's use stock (AssignStock): one unit's worth to the bot (0: not demand's or unusable),
    // whether this stack is part of what the bags carry, or stock for later, and whether demand keeps its entry (a kept
    // entry is never sold, whatever its worth)
    uint32_t stockWorthEach = 0;
    bool stockCarried = false;
    bool stockLater = false;
    bool stockKept = false;
    // Professions WR12: a material the bot's skill path uses (SkillPath::Material): the units of this stack the path
    // keeps (ShareEntry; the listing's reader fills in the whole use and ClaimPathUnits shares it out), one unit's
    // worth, the profession and the skill of the first step that uses it (0: now); a quest's units among them
    uint32_t materialUsed = 0;
    uint32_t materialCopperEach = 0;
    uint16_t materialSkill = 0;
    uint16_t materialDueSkill = 0;
    // Guilds WGU2b: the units of this stack that came from the guild bank (GuildBankRules.h Mark; shared out as
    // materialUsed, ClaimMarkedUnits): never auction stock
    uint32_t marked = 0;
    // Guilds WGU4c: the units of this stack held for a guild order, the bot's own use of the entry on top (OrderKeep;
    // shared out as materialUsed). The stack is no stock and stays in the bags; one in the bank is due when the bags
    // lack units for the bot's own order
    uint32_t ordered = 0;
    // Consolidation 4 CN20f1: the units of this stack a quest in the log takes (ShareEntry). They are no sale stock,
    // and the stack is due now, whatever keeps it. Only a carried stack has any: no quest fetches a banked one
    uint32_t questUsed = 0;
    // A recipe item: the profession it teaches (0: none), the skill it needs, and whether the bot knows its recipe
    uint16_t recipeSkill = 0;
    uint16_t recipeRank = 0;
    bool recipeKnown = false;
    // Auction house WA3a: the item usage sells it at the auction house (ITEM_USAGE_AH, or the bank usage it has as
    // stock), what a vendor pays for its stock units now (StockUnits; worn gear pays less) and what listing them is
    // worth (AuctionRules::StockWorth, 0: not worth listing)
    bool auctionable = false;
    uint32_t vendorPayout = 0;
    uint32_t auctionWorth = 0;
    // A bag item the core's own deposit test refuses by its state (R6: Player::CanBankItem, room apart): the word it
    // stays in the bags with; empty when the core takes it
    std::optional<BankReason> depositBlock;
    // Needs and errands NR12a: its random property (an entry's lot is of one), whether the reader may count it as
    // auction stock (MaybeAuctionStock, a reference table; JudgeStock then fills auctionable and auctionWorth), its
    // units within those the item answer holds for the bot's own use (a stack holding any is no stock: it stays with
    // that use), and the item usage's number (0: not read)
    int32_t randomPropertyId = 0;
    bool stockCandidate = false;
    uint32_t heldUnits = 0;
    uint8_t stockUsage = 0;
    // NR.8's margin: its lot pays now but would not after one more failed auction (one relist step), so a bag stack of
    // it is not deposited; a banked one stays kept while its lot pays now
    bool thinMargin = false;
    // Auction house AH11f: a holder keeps this sale stock in its bank (AuctionVisit.cpp, HolderKeeps): a banked stack
    // is not fetched for an auction stop and no trip counts its gain; a carried one is deposited even before one
    bool holderKeeps = false;
};

struct KeepBotIn
{
    uint8_t level = 1;
    uint8_t horizon = DEFAULT_KEEP_LEVEL_HORIZON;
    float upgradeThreshold = DEFAULT_UPGRADE_THRESHOLD;
    std::vector<SkillRank> skills;  // the bot's profession skills now (professions WR12)
    // Needs and errands NR12b: an auction errand of the same trip follows this bank visit (at its stop or a later one;
    // the errand stop's visit sets it, the GM command never): the sale stock is due for it (DueForAuction)
    bool auctionNext = false;
};

// The bot's value of a skill now; 0 when it does not have it
inline uint16_t SkillOf(KeepBotIn const& bot, uint16_t skill)
{
    for (SkillRank const& rank : bot.skills)
        if (rank.skill == skill)
            return rank.value;
    return 0;
}

// A provider's answer; a provider that does not keep the item returns the default
struct KeepAnswer
{
    bool keeps = false;
    uint32_t laterWorth = 0;  // copper the item is worth to the bot at dueLevel
    uint8_t dueLevel = 0;     // the level it is taken out at; at or below the bot's level it is due now
    char const* provider = "";
    // Not for sale: demand keeps the item's entry (item use WI9b), so the bank weighs it against the bags, not a sale
    bool unsold = false;
    // Professions WR12: due only once the bot's value of skill reaches dueSkill (0: no skill condition)
    uint16_t skill = 0;
    uint16_t dueSkill = 0;
    bool forQuest = false;  // due now only for the units a quest takes; the rest waits
};

using KeepProvider = KeepAnswer (*)(KeepItemIn const& item, KeepBotIn const& bot);

// Gear for a later level (WB): an item the bot's class wears, at most horizon levels above the bot, that beats what
// it wears now. Its later worth is WT's worth of an upgrade (the Use worth); it is due at its required level. An item
// of the bot's level or below takes the item usage's answer (CS29b): kept and due exactly when the equip action would
// wear it, with no score test, so a due item the usage would not wear is released like any kept item whose reason
// ended. A piece the skill path uses is its material, not gear to wear (profession coverage WPC7e): a quest's hand-in
// above the bot's level stays carried
inline KeepAnswer GearForLaterLevel(KeepItemIn const& item, KeepBotIn const& bot)
{
    if (item.materialUsed)
        return {};
    if (item.wearAnswer == WearAnswer::ItemUsage)
    {
        if (!WornByUsage(item.usage))
            return {};
        return {true, item.useWorth, std::max(item.requiredLevel, uint8_t{1}), "gear_for_level"};
    }
    if (!item.wearable || (item.relic ? !item.slotEmpty : item.score <= 0.0f))
        return {};
    if (item.requiredLevel > bot.level && item.requiredLevel - bot.level > bot.horizon)
        return {};
    if (!item.slotEmpty && item.score <= item.wornScore * bot.upgradeThreshold)
        return {};

    return {true, item.useWorth, std::max(item.requiredLevel, uint8_t{1}), "gear_for_level"};
}

// Use stock (item use WI9b): a stack the bags carry is due now (it stays in the bags, a bank stack is withdrawn); a
// stack for later is due at no level, so it is banked and never fetched by a trip of its own. A stack of an entry
// demand keeps is unsold (demand never sells it); a surplus entry's stock for later must beat its sale (WB.2)
inline KeepAnswer StockForLater(KeepItemIn const& item, KeepBotIn const& bot)
{
    if (!item.stockWorthEach || (!item.stockCarried && !item.stockLater))
        return {};

    uint64_t const worth = static_cast<uint64_t>(item.stockWorthEach) * std::max<uint32_t>(item.count, 1);
    uint32_t const laterWorth = static_cast<uint32_t>(std::min<uint64_t>(worth, std::numeric_limits<uint32_t>::max()));
    return {true, laterWorth, item.stockCarried ? std::max(bot.level, uint8_t{1}) : STOCK_LATER_LEVEL, "stock",
            item.stockKept};
}

// A recipe item the bot cannot learn yet (professions WR12): kept at its use worth while the skill it needs lies within
// RECIPE_KEEP_REACH of the bot's reference skill; due once the skill (and the item's level) is reached. A recipe the
// bot knows, or of a profession it does not have, is not kept
inline KeepAnswer RecipeForLater(KeepItemIn const& item, KeepBotIn const& bot)
{
    uint16_t const now = SkillOf(bot, item.recipeSkill);
    if (item.recipeKnown || !now)
        return {};
    uint32_t const reference = std::max<uint32_t>(now, static_cast<uint32_t>(bot.level) * SKILL_PER_LEVEL);
    if (item.recipeRank > reference + RECIPE_KEEP_REACH)
        return {};

    uint8_t const dueLevel = now >= item.recipeRank ? std::max(item.requiredLevel, uint8_t{1}) : STOCK_LATER_LEVEL;
    return {true, item.useWorth, dueLevel, "materials", false, item.recipeSkill, item.recipeRank};
}

// A material the bot's skill path uses (professions WR12, WR.6): never sold, worth its cost by its cheapest source for
// the units the path uses; due now, or once the skill reaches the step that uses it (banked until then, no trip of its
// own: not due, it has no level)
inline KeepAnswer PathMaterial(KeepItemIn const& item, KeepBotIn const& bot)
{
    if (!item.materialUsed)
        return {};

    uint64_t const worth = static_cast<uint64_t>(item.materialCopperEach) * item.materialUsed;
    uint32_t const laterWorth = static_cast<uint32_t>(std::min<uint64_t>(worth, std::numeric_limits<uint32_t>::max()));
    uint8_t const dueLevel =
        SkillOf(bot, item.materialSkill) >= item.materialDueSkill ? std::max(bot.level, uint8_t{1}) : STOCK_LATER_LEVEL;
    return {true, laterWorth, dueLevel, "materials", true, item.materialSkill, item.materialDueSkill};
}

// Professions WR12: the materials and recipes of the bot's professions
inline KeepAnswer ProfessionMaterials(KeepItemIn const& item, KeepBotIn const& bot)
{
    return item.recipeSkill ? RecipeForLater(item, bot) : PathMaterial(item, bot);
}

// The units of a stack auction stock may take: those beyond the units the bot's skill path uses of its entry, none
// when the stack holds no more (auction house WA7b, PLAN 3.7; the visit lists those units, not the stack). The stacks
// of an entry claim the path's units once between them (ClaimPathUnits), so after a listing the bags hold at least what
// the path uses (WA3-4 review B1). A stack demand claims as use stock, carried or for later (AssignStock), holds none
// either: demand keeps its units first (profession coverage WPC32). Units from the guild bank are none either; they are
// first those the path uses, so the larger of the two claims stays. A quest's units are none (CN.21)
inline uint32_t StockUnits(KeepItemIn const& item)
{
    if (item.heldUnits || item.stockCarried || item.stockLater)
        return 0;
    uint32_t const count = std::max<uint32_t>(item.count, 1);
    uint32_t const kept = std::max({item.materialUsed, item.marked, item.ordered, item.questUsed});
    return count > kept ? count - kept : 0;
}

// Auction stock (auction house WA3a, PLAN 3.5, WA.17): an item the item usage sells at the auction house whose listing
// is worth more than a vendor pays for it now. Never gear the gear rule keeps to wear, a recipe the bot will learn or
// the units its skill path uses. Unsold (its worth already beats the vendor's payout) and due at no level: banked, and
// never fetched by a trip of its own. A stack of a path's material beyond its use (WA7b) keeps the path's due and
// worth for the path's units and adds the listing's worth of the units beyond: it stays where the path wants it
inline constexpr char const* AUCTION_STOCK_PROVIDER = "auction_stock";

// Profession coverage WPC33 (WPC.23, WPC.28): a material some recipe uses (the reference table's recipe inputs, any
// bot's craft) rides to the auctioneer although its lot's away worth does not beat a vendor's payout: it is stock until
// the bot's first unsold step of the entry (a hold or an expiry) or bag pressure (the bags need their slots), and a
// vendor takes it after. At the shelf the visit's price rule decides whether it lists
inline bool RidesToAuction(bool recipeInput, uint32_t unsoldSteps, bool bagsPressed)
{
    return recipeInput && !unsoldSteps && !bagsPressed;
}

// A riding lot's worth: its payout and a copper, so it is stock (AuctionStock) and keeps the auction offer alive
inline uint32_t RidingWorth(uint32_t payout)
{
    return payout == std::numeric_limits<uint32_t>::max() ? payout : payout + 1;
}

inline KeepAnswer AuctionStock(KeepItemIn const& item, KeepBotIn const& bot)
{
    if (!item.auctionable || !StockUnits(item) || item.auctionWorth <= item.vendorPayout)
        return {};
    if (GearForLaterLevel(item, bot).keeps || (item.recipeSkill && RecipeForLater(item, bot).keeps))
        return {};

    if (!item.materialUsed)
        return {true, item.auctionWorth, STOCK_LATER_LEVEL, AUCTION_STOCK_PROVIDER, true};
    KeepAnswer answer = PathMaterial(item, bot);
    answer.laterWorth = static_cast<uint32_t>(std::min<uint64_t>(
        static_cast<uint64_t>(answer.laterWorth) + item.auctionWorth, std::numeric_limits<uint32_t>::max()));
    answer.provider = AUCTION_STOCK_PROVIDER;
    return answer;
}

// Every provider, asked in this order
inline constexpr KeepProvider KEEP_PROVIDERS[] = {GearForLaterLevel, StockForLater, ProfessionMaterials, AuctionStock};

// The providers of the stored bank knowledge (BankKnowledge::kept, ReadKnownBank): demand's use stock stays out, as it
// never starts a bank trip of its own (item use WI9b-3); a visit and `bank status` ask every provider
inline constexpr KeepProvider KNOWN_PROVIDERS[] = {GearForLaterLevel, ProfessionMaterials, AuctionStock};

// The rule (WB.2): kept when its later worth exceeds what it fetches now; an equal worth is not kept
inline bool Keeps(KeepAnswer const& answer, uint32_t sellNow)
{
    return answer.keeps && (answer.unsold || answer.laterWorth > sellNow);
}

inline bool IsDue(KeepAnswer const& answer, KeepBotIn const& bot)
{
    return answer.keeps && answer.dueLevel <= bot.level && SkillOf(bot, answer.skill) >= answer.dueSkill;
}

// The best answer that passes the rule: the highest later worth, the first provider on a tie; else the default. A stack
// held for a guild order is due now, whatever the providers would do with it; so is a kept one a quest takes units of
inline KeepAnswer DecideKeep(KeepItemIn const& item, KeepBotIn const& bot, std::span<KeepProvider const> providers)
{
    if (item.ordered)
        return {true, item.useWorth, std::max(bot.level, uint8_t{1}), "guild_order", true};
    KeepAnswer best;
    for (KeepProvider provider : providers)
    {
        KeepAnswer const answer = provider(item, bot);
        if (Keeps(answer, item.sellNow) && (!best.keeps || answer.laterWorth > best.laterWorth))
            best = answer;
    }
    if (best.keeps && item.questUsed && !IsDue(best, bot))
    {
        best.forQuest = true;
        best.dueLevel = std::max(bot.level, uint8_t{1});
        best.skill = 0;
        best.dueSkill = 0;
    }
    return best;
}

inline KeepAnswer DecideKeep(KeepItemIn const& item, KeepBotIn const& bot)
{
    return DecideKeep(item, bot, KEEP_PROVIDERS);
}

// An item where it lies now: bag is the core's bag id (INVENTORY_SLOT_BAG_0 for the backpack and the bank's item
// slots, else the bag's equipment slot), slot its slot in that bag
struct BankItemIn
{
    KeepItemIn item;
    uint8_t bag = 0;
    uint8_t slot = 0;
};

// Professions WR17: a plain bag the bot carries (not worn), the bag a bank bag slot gets
struct CarriedBag
{
    uint8_t bag = 0;
    uint8_t slot = 0;
    uint32_t itemGuid = 0;
    uint32_t entry = 0;
    uint32_t slots = 0;    // 0: no bag carried
    uint32_t sellNow = 0;  // what it fetches now: what the bot gives up for it
};

// Professions WR17: the bank bag slots and the money the bank-space rule reads
struct BankSpaceIn
{
    uint32_t bought = 0;     // bank bag slots bought (Player::GetBankBagSlotCount)
    uint32_t filled = 0;     // bought slots that hold a bag
    uint32_t nextPrice = 0;  // the next slot's price (BankBagSlotPrices.dbc); 0: none left
    CarriedBag bag;          // the carried plain bag with the most slots
    uint64_t gold = 0;
    uint64_t reserve = 0;  // ShouldBuyBag's reserve: what the bot soon needs
    uint32_t thriftPercent = 100;
    uint32_t budgetPercent = 100;
};

struct BankIn
{
    KeepBotIn bot;
    std::vector<BankItemIn> bags;  // the backpack and the plain bags
    std::vector<BankItemIn> bank;  // the bank's 28 item slots and its bags' items (bag: the bank bag slot)
    BagSpace bagSpace;             // free bag slots and room on partial stacks there
    BagSpace bankSpace;            // free bank slots (item slots, plain bank bags) and room on partial stacks there
    uint32_t bankSlots = BANK_ITEM_SLOTS;  // the item slots and the plain bank bags' slots
    BankSpaceIn space;
};

inline char const* ChoiceWord(BankChoice choice)
{
    switch (choice)
    {
        case BankChoice::Withdraw:
            return "withdraw";
        case BankChoice::Deposit:
            return "deposit";
        case BankChoice::Keep:
            return "keep";
        default:
            return "leave";
    }
}

inline char const* ReasonWord(BankReason reason)
{
    switch (reason)
    {
        case BankReason::Due:
            return "due";
        case BankReason::Released:
            return "released";
        case BankReason::KeptForLevel:
            return "kept_for_level";
        case BankReason::KeptStock:
            return "kept_stock";
        case BankReason::BankFull:
            return "bank_full";
        case BankReason::Settled:
            return "settled";
        case BankReason::KeptForSkill:
            return "kept_for_skill";
        case BankReason::RefusedLooted:
            return "refused_looted";
        case BankReason::RefusedNotOwned:
            return "refused_not_owned";
        case BankReason::RefusedLimit:
            return "refused_limit";
        case BankReason::RefusedFull:
            return "refused_full";
        case BankReason::RefusedBag:
            return "refused_bag";
        case BankReason::RefusedInPlace:
            return "refused_in_place";
        case BankReason::RefusedOther:
            return "refused_other";
        case BankReason::BlockedLooted:
            return "blocked_looted";
        case BankReason::BlockedNotOwned:
            return "blocked_not_owned";
        case BankReason::BlockedLimit:
            return "blocked_limit";
        case BankReason::BlockedOther:
            return "blocked_other";
        case BankReason::ThinMargin:
            return "thin_margin";
        case BankReason::ForAuction:
            return "for_auction";
        default:
            return "no_space";
    }
}

// One item move of a visit: where the item lies now (bag and slot) and what it is, so the visit can check the slot
// still holds it before it moves
struct BankStep
{
    BankChoice kind = BankChoice::Withdraw;  // Withdraw or Deposit
    uint8_t bag = 0;
    uint8_t slot = 0;
    uint32_t itemGuid = 0;
    uint32_t entry = 0;
    uint32_t count = 0;
};

struct BankPlan
{
    std::vector<BankStep> steps;        // every withdrawal, then every deposit
    std::vector<BankVerdict> verdicts;  // bank items, then the bags' kept items, in the order they were decided
    uint32_t withdrawDue = 0;           // due items withdrawn, sale stock due for an auction (NR12b) among them
    uint32_t withdrawReleased = 0;      // released items withdrawn
    uint32_t deposits = 0;
    uint32_t keptInBags = 0;     // kept items that stay in the bags (due, or the bank is full)
    uint32_t leftInBank = 0;     // bank items that stay (kept for a level, or no bag room)
    uint32_t bankFreeAfter = 0;  // free bank item slots after the visit
};

struct DueTotal
{
    uint32_t count = 0;
    uint32_t worth = 0;
};

// The kept items due at the level (KeptEntry, BankKnowledge's KeptItem). Read at the reader's level, never stored: a
// level change makes an item due without any bank move
template <typename Kept>
inline DueTotal DueAt(std::vector<Kept> const& kept, uint8_t level)
{
    DueTotal due;
    for (Kept const& item : kept)
    {
        if (item.dueLevel > level)
            continue;
        due.count += item.count;
        due.worth += item.laterWorth;
    }
    return due;
}

namespace BankRulesDetail
{
struct Decided
{
    BankItemIn const* item = nullptr;
    KeepAnswer answer;
};

// The highest worth first; ties by entry, then by place, so the order never depends on the input's order
inline bool ByWorth(uint32_t worthA, uint32_t worthB, BankItemIn const& a, BankItemIn const& b)
{
    if (worthA != worthB)
        return worthA > worthB;
    if (a.item.entry != b.item.entry)
        return a.item.entry < b.item.entry;
    if (a.bag != b.bag)
        return a.bag < b.bag;
    return a.slot < b.slot;
}

inline void SortByLaterWorth(std::vector<Decided>& items)
{
    std::sort(items.begin(), items.end(), [](Decided const& a, Decided const& b)
              { return ByWorth(a.answer.laterWorth, b.answer.laterWorth, *a.item, *b.item); });
}

inline void SortBySellWorth(std::vector<Decided>& items)
{
    std::sort(items.begin(), items.end(), [](Decided const& a, Decided const& b)
              { return ByWorth(a.item->item.sellNow, b.item->item.sellNow, *a.item, *b.item); });
}

inline StackRoom* FindRoom(BagSpace& space, uint32_t entry)
{
    auto room = std::find_if(space.stackRoom.begin(), space.stackRoom.end(),
                             [entry](StackRoom const& stack) { return stack.entry == entry; });
    return room == space.stackRoom.end() ? nullptr : &*room;
}

// Takes room for the item: on partial stacks of its entry when they hold all of it, else one free slot (the
// conservative fit of the mail rules: a stack is never split over two places)
inline bool TakeRoom(BagSpace& space, KeepItemIn const& item)
{
    StackRoom* room = item.stackMax > 1 ? FindRoom(space, item.entry) : nullptr;
    if (room && room->room >= item.count)
    {
        room->room -= item.count;
        return true;
    }
    if (!space.freeSlots)
        return false;

    --space.freeSlots;
    if (item.stackMax > item.count)
    {
        if (StackRoom* stack = FindRoom(space, item.entry))
            stack->room += item.stackMax - item.count;
        else
            space.stackRoom.push_back({item.entry, item.stackMax - item.count});
    }
    return true;
}

// The item's whole stack leaves: its slot is free and the room on its partial stack is gone
inline void GiveRoom(BagSpace& space, KeepItemIn const& item)
{
    ++space.freeSlots;
    if (item.stackMax <= item.count)
        return;
    if (StackRoom* stack = FindRoom(space, item.entry))
        stack->room -= std::min(stack->room, item.stackMax - item.count);
}

inline BankVerdict MakeVerdict(BankItemIn const& in, KeepAnswer const& answer, bool inBank, BankChoice choice,
                               BankReason reason)
{
    BankVerdict verdict;
    verdict.choice = choice;
    verdict.reason = reason;
    verdict.inBank = inBank;
    verdict.bag = in.bag;
    verdict.slot = in.slot;
    verdict.itemGuid = in.item.itemGuid;
    verdict.entry = in.item.entry;
    verdict.count = in.item.count;
    verdict.laterWorth = answer.laterWorth;
    verdict.sellNow = in.item.sellNow;
    verdict.dueLevel = answer.dueLevel;
    verdict.provider = answer.provider;
    verdict.saleStock = in.item.stockCandidate;
    verdict.worth = in.item.auctionWorth;
    verdict.payout = in.item.vendorPayout;
    verdict.usage = in.item.stockUsage;
    return verdict;
}

// Why a kept item that is not due stays in the bank or goes there: stock for later, else a later level
inline BankReason WaitReason(KeepAnswer const& answer)
{
    if (answer.dueSkill && answer.dueLevel >= STOCK_LATER_LEVEL)
        return BankReason::KeptForSkill;
    return answer.dueLevel >= STOCK_LATER_LEVEL ? BankReason::KeptStock : BankReason::KeptForLevel;
}

inline BankStep MakeStep(BankItemIn const& in, BankChoice kind)
{
    return {kind, in.bag, in.slot, in.item.itemGuid, in.item.entry, in.item.count};
}

inline bool IsSettled(std::vector<uint32_t> const& settled, BankItemIn const& in)
{
    return std::find(settled.begin(), settled.end(), in.item.itemGuid) != settled.end();
}
}  // namespace BankRulesDetail

// What a bot does at a banker now. Withdrawals come first: due items by later worth, then released items by what
// they fetch, each while the bags have room. Deposits follow: the bags' kept items that are not due, by later worth,
// while the bank has room, counting the slots the withdrawals freed. When the bank is full the lowest-worth kept items
// stay in the bags; nothing already banked is taken out to make room. An item in settled (low guids moved or refused
// by the core on this visit) stays where it is and takes no room; so does a bag item the core would refuse to bank.
// NR.8's margin: a bag stack of sale stock (not a path's material, which the path places) whose lot would no longer
// pay after one more failed auction is not deposited, and no errand counts it as a deposit (KeptEntry::blocked)
inline bool KeptByMargin(KeepItemIn const& item, KeepAnswer const& answer)
{
    return item.thinMargin && !item.materialUsed && std::string_view(answer.provider) == AUCTION_STOCK_PROVIDER;
}

// Needs and errands NR12b (NR.8): sale stock whose listing pays is due at a bank visit an auction stop of the same trip
// follows: the bank's is withdrawn, the bags' stays there, and the auction visit lists both (ListsStack). Without one
// it waits in the bank as before. A stack the auction holds is deposited again at a later visit and fetched again for
// a later auction; each hold is a relist step off its worth, so its round trips end once its lot no longer pays
inline bool DueForAuction(KeepAnswer const& answer, KeepBotIn const& bot)
{
    return bot.auctionNext && answer.keeps && std::string_view(answer.provider) == AUCTION_STOCK_PROVIDER;
}

inline BankPlan PlanBankVisit(BankIn const& in, std::vector<uint32_t> const& settled = {})
{
    using namespace BankRulesDetail;
    BankPlan plan;
    BagSpace bagSpace = in.bagSpace;
    BagSpace bankSpace = in.bankSpace;

    // An entry goes one way on a visit. A stack that moved takes over claims of the entry's others (ShareEntry) or
    // makes room for them, and none of them may go the other way for that: the entries whose stack was put in to wait,
    // and those whose stack was taken out because the bot needs it now
    std::vector<uint32_t> putIn;
    std::vector<uint32_t> takenOut;
    auto const holds = [](std::vector<uint32_t> const& entries, BankItemIn const& item)
    { return std::find(entries.begin(), entries.end(), item.item.entry) != entries.end(); };

    std::vector<Decided> due;
    std::vector<Decided> forAuction;
    std::vector<Decided> released;
    std::vector<Decided> waiting;
    for (BankItemIn const& item : in.bank)
    {
        KeepAnswer const answer = DecideKeep(item.item, in.bot);
        if (!answer.keeps)
            released.push_back({&item, answer});
        else if (IsDue(answer, in.bot))
            due.push_back({&item, answer});
        else if (DueForAuction(answer, in.bot) && !item.item.holderKeeps)
            forAuction.push_back({&item, answer});
        else
        {
            waiting.push_back({&item, answer});
            if (IsSettled(settled, item))
                putIn.push_back(item.item.entry);
        }
    }
    SortByLaterWorth(due);
    SortByLaterWorth(forAuction);
    SortBySellWorth(released);
    SortByLaterWorth(waiting);

    auto withdraw = [&](Decided const& decided, BankReason reason, uint32_t& counter)
    {
        if (IsSettled(settled, *decided.item) || (decided.answer.keeps && holds(putIn, *decided.item)))
        {
            plan.verdicts.push_back(
                MakeVerdict(*decided.item, decided.answer, true, BankChoice::Leave, BankReason::Settled));
            ++plan.leftInBank;
            return;
        }
        if (!TakeRoom(bagSpace, decided.item->item))
        {
            plan.verdicts.push_back(
                MakeVerdict(*decided.item, decided.answer, true, BankChoice::Leave, BankReason::NoSpace));
            ++plan.leftInBank;
            return;
        }
        GiveRoom(bankSpace, decided.item->item);
        plan.steps.push_back(MakeStep(*decided.item, BankChoice::Withdraw));
        plan.verdicts.push_back(MakeVerdict(*decided.item, decided.answer, true, BankChoice::Withdraw, reason));
        ++counter;
    };
    for (Decided const& decided : due)
        withdraw(decided, BankReason::Due, plan.withdrawDue);
    for (Decided const& decided : forAuction)
        withdraw(decided, BankReason::ForAuction, plan.withdrawDue);
    for (Decided const& decided : released)
        withdraw(decided, BankReason::Released, plan.withdrawReleased);
    for (Decided const& decided : waiting)
    {
        plan.verdicts.push_back(
            MakeVerdict(*decided.item, decided.answer, true, BankChoice::Leave, WaitReason(decided.answer)));
        ++plan.leftInBank;
    }

    std::vector<Decided> deposit;
    std::vector<Decided> dueInBags;
    std::vector<Decided> forAuctionInBags;
    for (BankItemIn const& item : in.bags)
    {
        KeepAnswer const answer = DecideKeep(item.item, in.bot);
        if (!answer.keeps)
            continue;
        bool const due = IsDue(answer, in.bot);
        bool const forAuction = !due && DueForAuction(answer, in.bot) && !item.item.holderKeeps;
        if ((due || forAuction) && IsSettled(settled, item))
            takenOut.push_back(item.item.entry);
        if (due)
            dueInBags.push_back({&item, answer});
        else if (forAuction)
            forAuctionInBags.push_back({&item, answer});
        else
            deposit.push_back({&item, answer});
    }
    SortByLaterWorth(deposit);
    SortByLaterWorth(dueInBags);
    SortByLaterWorth(forAuctionInBags);
    for (Decided const& decided : deposit)
    {
        std::optional<BankReason> stays = IsSettled(settled, *decided.item) || holds(takenOut, *decided.item)
                                              ? BankReason::Settled
                                              : decided.item->item.depositBlock;
        if (!stays && KeptByMargin(decided.item->item, decided.answer))
            stays = BankReason::ThinMargin;
        if (stays)
        {
            plan.verdicts.push_back(MakeVerdict(*decided.item, decided.answer, false, BankChoice::Keep, *stays));
            ++plan.keptInBags;
            continue;
        }
        if (TakeRoom(bankSpace, decided.item->item))
        {
            plan.steps.push_back(MakeStep(*decided.item, BankChoice::Deposit));
            plan.verdicts.push_back(
                MakeVerdict(*decided.item, decided.answer, false, BankChoice::Deposit, WaitReason(decided.answer)));
            ++plan.deposits;
            continue;
        }
        plan.verdicts.push_back(
            MakeVerdict(*decided.item, decided.answer, false, BankChoice::Keep, BankReason::BankFull));
        ++plan.keptInBags;
    }
    for (Decided const& decided : dueInBags)
    {
        plan.verdicts.push_back(MakeVerdict(*decided.item, decided.answer, false, BankChoice::Keep, BankReason::Due));
        ++plan.keptInBags;
    }
    for (Decided const& decided : forAuctionInBags)
    {
        plan.verdicts.push_back(
            MakeVerdict(*decided.item, decided.answer, false, BankChoice::Keep, BankReason::ForAuction));
        ++plan.keptInBags;
    }

    plan.bankFreeAfter = bankSpace.freeSlots;
    return plan;
}

// The plan before the visit's next move (BankVisit.cpp, MoveNext), made from the bags and the bank as they lie now; its
// first step is the next move. Every item moved or refused earlier on the visit is settled: a deposited item the plan
// would take out again frees no slot that the next deposit then lacks (the night's full banks, NR7)
inline BankPlan PlanNextMove(BankIn const& in, std::vector<uint32_t> const& moved, std::vector<uint32_t> const& refused)
{
    std::vector<uint32_t> settled = moved;
    settled.insert(settled.end(), refused.begin(), refused.end());
    return PlanBankVisit(in, settled);
}

// An entry's stack in the bags or the bank (AssignStock, JudgeStock)
struct EntryStack
{
    BankItemIn* item = nullptr;
    bool inBank = false;
};

// The order an entry's stacks are carried in: the bags' first, the larger first, then the bank's; the stacks' order in
// the input never changes it
inline bool CarriedBefore(EntryStack const& a, EntryStack const& b)
{
    if (a.inBank != b.inBank)
        return !a.inBank;
    if (a.item->item.count != b.item->item.count)
        return a.item->item.count > b.item->item.count;
    if (a.item->bag != b.item->bag)
        return a.item->bag < b.item->bag;
    if (a.item->slot != b.item->slot)
        return a.item->slot < b.item->slot;
    return a.item->item.itemGuid < b.item->item.itemGuid;
}

// The larger first, wherever they lie: a stack that moves keeps its place in this order
inline bool LargerFirst(EntryStack const& a, EntryStack const& b)
{
    if (a.item->item.count != b.item->item.count)
        return a.item->item.count > b.item->item.count;
    return a.item->item.itemGuid < b.item->item.itemGuid;
}

template <typename Same>
inline std::vector<EntryStack> StacksOf(std::vector<BankItemIn>& bags, std::vector<BankItemIn>& bank, Same same)
{
    std::vector<EntryStack> stacks;
    for (BankItemIn& item : bags)
        if (same(item.item))
            stacks.push_back({&item, false});
    for (BankItemIn& item : bank)
        if (same(item.item))
            stacks.push_back({&item, true});
    std::sort(stacks.begin(), stacks.end(), CarriedBefore);
    return stacks;
}

// Consolidation 4 CN20f1: what takes units of an entry, over the bags and the bank, from the item answer's claims
// (ItemAnswerLive.h, OwedOf) and the skill path
struct EntryUse
{
    uint32_t order = 0;  // held for guild orders
    uint32_t quest = 0;
    uint32_t path = 0;       // the path's whole use, the quest's units among them
    bool pathWaits = false;  // the bot's skill is short of the first step that uses it
    uint32_t marked = 0;     // from the guild bank: a floor under the others
    bool bankLends = false;  // the bags lack units of the bot's own guild order
};

// Gives each stack its part of `whole` units, in the stacks' order; the first `before` units are another claim's
inline void ShareOut(std::span<EntryStack const> stacks, uint32_t KeepItemIn::* units, uint64_t whole,
                     uint64_t before = 0)
{
    uint64_t from = 0;
    for (EntryStack const& stack : stacks)
    {
        uint64_t const until = from + std::max<uint32_t>(stack.item->item.count, 1);
        uint64_t const first = std::max(from, before);
        uint64_t const last = std::min(until, before + whole);
        stack.item->item.*units = last > first ? static_cast<uint32_t>(last - first) : 0;
        from = until;
    }
}

// Shares an entry's claims out over its stacks, each unit once. What is due now lies in the bags first (CarriedBefore).
// The units of a material that waits for its skill go to the larger stacks wherever they lie (LargerFirst): served from
// the bags first, a visit put one stack in the bank and took another of the same item out, and the next visit did so
// again. A stack of the order keeps the path's units with it; a quest's come after the order's
inline void ShareEntry(EntryUse const& use, uint32_t entry, std::vector<BankItemIn>& bags,
                       std::vector<BankItemIn>& bank)
{
    std::vector<EntryStack> stacks =
        StacksOf(bags, bank, [entry](KeepItemIn const& item) { return item.entry == entry; });
    ShareOut(stacks, &KeepItemIn::marked, use.marked);
    ShareOut(stacks, &KeepItemIn::ordered, use.order ? uint64_t{use.order} + use.path : 0);
    ShareOut(stacks, &KeepItemIn::questUsed, use.quest, use.order);
    for (EntryStack const& stack : stacks)
        if (stack.inBank)
        {
            stack.item->item.questUsed = 0;
            if (!use.bankLends)
                stack.item->item.ordered = 0;
        }
    if (!use.pathWaits || use.order)
        return ShareOut(stacks, &KeepItemIn::materialUsed, use.path);

    // The quest's part first, where the quest has it
    uint32_t left = use.path;
    for (EntryStack const& stack : stacks)
    {
        KeepItemIn& item = stack.item->item;
        item.materialUsed = std::min(item.questUsed, left);
        left -= item.materialUsed;
    }
    std::sort(stacks.begin(), stacks.end(), LargerFirst);
    for (EntryStack const& stack : stacks)
    {
        KeepItemIn& item = stack.item->item;
        uint32_t const more = std::min(item.count - std::min(item.questUsed, item.count), left);
        item.materialUsed += more;
        left -= more;
    }
}

// Of the path's units, those the bags must hold beside the bank's, for whoever takes units out of the bags alone (the
// listing). What waits for its skill may lie in the bank (ShareEntry claims it there), but for a quest's part
inline uint32_t PathUnitsInBags(EntryUse const& use, uint32_t inBank)
{
    if (!use.pathWaits || use.order)
        return use.path;
    return std::max(use.path - std::min(use.path, inBank), std::min(use.quest, use.path));
}

// The auction visit's own sharing (ListUnits). A skill path's units are kept once per entry (NR19). Every stack of a
// material comes in with the path's whole use in `units` and leaves with its claim: in the order the stacks are carried
// in, min(count, use - claimed so far). tried: the stacks an auction visit already looked at claim first, in that
// order, so a partly listed stack keeps the units it was left with although it now sorts behind a larger one
inline void ClaimUnits(uint32_t KeepItemIn::* units, std::vector<BankItemIn>& bags, std::vector<BankItemIn>& bank,
                       std::span<uint32_t const> tried)
{
    std::vector<uint32_t> entries;
    for (std::vector<BankItemIn>* side : {&bags, &bank})
        for (BankItemIn const& stack : *side)
            if (stack.item.*units && std::find(entries.begin(), entries.end(), stack.item.entry) == entries.end())
                entries.push_back(stack.item.entry);
    auto const rank = [tried](EntryStack const& stack)
    { return std::find(tried.begin(), tried.end(), stack.item->item.itemGuid) - tried.begin(); };
    for (uint32_t const entry : entries)
    {
        std::vector<EntryStack> stacks =
            StacksOf(bags, bank, [entry, units](KeepItemIn const& item) { return item.entry == entry && item.*units; });
        std::stable_sort(stacks.begin(), stacks.end(),
                         [&rank](EntryStack const& a, EntryStack const& b) { return rank(a) < rank(b); });
        ShareOut(stacks, units, stacks.front().item->item.*units);
    }
}

inline void ClaimPathUnits(std::vector<BankItemIn>& bags, std::vector<BankItemIn>& bank,
                           std::span<uint32_t const> tried = {})
{
    ClaimUnits(&KeepItemIn::materialUsed, bags, bank, tried);
}

// The guild bank's units, once per entry as the path's
inline void ClaimMarkedUnits(std::vector<BankItemIn>& bags, std::vector<BankItemIn>& bank,
                             std::span<uint32_t const> tried = {})
{
    ClaimUnits(&KeepItemIn::marked, bags, bank, tried);
}

// Needs and errands NR12a: what the item usage says of an entry's sale stock (ItemUsageValue::StockWord). auctionable:
// it is a thing the auction house sells; usage: its number, for the rows
struct StockLabel
{
    bool auctionable = false;
    uint8_t usage = 0;
};

// A stack's share of its lot's worth: its own payout and a share of the lot's gain by its units, at least 1 copper
// while the lot pays, so a stack pays exactly when its lot does
inline uint32_t ShareOfWorth(uint32_t worth, uint32_t payout, uint32_t units, uint32_t stackPayout, uint32_t stackUnits)
{
    uint64_t const base = worth > payout ? worth - payout : worth;
    uint64_t const share = base * stackUnits / std::max<uint32_t>(units, 1);
    if (worth <= payout)
        return static_cast<uint32_t>(std::min<uint64_t>(share, stackPayout));
    return static_cast<uint32_t>(
        std::min<uint64_t>(stackPayout + std::max<uint64_t>(share, 1), std::numeric_limits<uint32_t>::max()));
}

// Sale stock is judged per lot, an entry's stacks of one random property in the bags and the bank together (NR11 A
// and F1), so no move of a visit changes an entry's split and a merge's remainder stays with its entry: the units the
// item answer holds for the bot's use (market.HeldUnits(first), consolidation 4 CN20f2) are taken by its stacks in
// carried order (the units, so the split is the same wherever the stacks lie), each beyond what an order or a quest
// takes of it (CN.21), and a stack holding any is no stock; the stacks beyond are read as one lot whose worth
// they share (ShareOfWorth). market.Worth(first, units, payout, steps): the lot's listing worth after `steps` more
// failed auctions (0: not worth listing; 1 step is NR.8's margin, thinMargin); market.Label(first): the item usage's
// StockLabel; it and HeldUnits are the dearest reads, asked only for a lot that pays (a smaller lot is taken to pay no
// better); a skill path's material asks neither (WA7b), nor does a consumable demand keeps (WPC32): the usage keeps
// such whatever its units, while demand claims its units by stack (AssignStock, before this), so the stacks beyond are
// stock. market.StockRuleKeeps(first): the stock rule (upkeep WU28: ammo, reagents, pet food) keeps the entry, which
// the item usage asks before demand; then the item usage answers for demand's entry too. market.Rides(first): the lot
// rides to the auctioneer at RidingWorth where its worth does not pay (RidesToAuction, WPC33)
template <typename Market>
inline void JudgeStock(std::vector<BankItemIn>& bags, std::vector<BankItemIn>& bank, Market& market)
{
    auto const capped = [](uint64_t sum)
    { return static_cast<uint32_t>(std::min<uint64_t>(sum, std::numeric_limits<uint32_t>::max())); };
    std::vector<std::pair<uint32_t, int32_t>> lots;
    for (std::vector<BankItemIn>* side : {&bags, &bank})
        for (BankItemIn const& stack : *side)
        {
            std::pair<uint32_t, int32_t> const lot{stack.item.entry, stack.item.randomPropertyId};
            if (stack.item.stockCandidate && std::find(lots.begin(), lots.end(), lot) == lots.end())
                lots.push_back(lot);
        }
    for (auto const& [entry, randomPropertyId] : lots)
    {
        uint32_t const lotEntry = entry;
        int32_t const lotProperty = randomPropertyId;
        std::vector<EntryStack> const stacks =
            StacksOf(bags, bank, [lotEntry, lotProperty](KeepItemIn const& item)
                     { return item.entry == lotEntry && item.randomPropertyId == lotProperty; });
        auto const lot = [&stacks, &capped]()
        {
            uint64_t units = 0;
            uint64_t payout = 0;
            for (EntryStack const& stack : stacks)
                if (stack.item->item.stockCandidate && StockUnits(stack.item->item))
                {
                    units += StockUnits(stack.item->item);
                    payout += stack.item->item.vendorPayout;
                }
            return std::pair<uint32_t, uint32_t>{capped(units), capped(payout)};
        };
        auto [units, payout] = lot();
        if (!units)
            continue;
        KeepItemIn const& first = std::find_if(stacks.begin(), stacks.end(),
                                               [](EntryStack const& stack) { return stack.item->item.stockCandidate; })
                                      ->item->item;
        bool const material = std::any_of(stacks.begin(), stacks.end(),
                                          [](EntryStack const& stack) { return stack.item->item.materialUsed > 0; });
        bool const demandKeeps = std::any_of(stacks.begin(), stacks.end(),
                                             [](EntryStack const& stack) { return stack.item->item.stockKept; });
        uint32_t worth = market.Worth(first, units, payout, 0);
        bool const rides = worth <= payout && market.Rides(first);
        if (rides)
            worth = RidingWorth(payout);
        StockLabel answer;
        uint64_t held = 0;
        if (worth > payout)
        {
            if (material || (demandKeeps && !market.StockRuleKeeps(first)))
                answer.auctionable = true;
            else if (answer = market.Label(first); answer.auctionable)
                held = market.HeldUnits(first);
        }
        if (held)
        {
            for (EntryStack const& stack : stacks)
            {
                KeepItemIn& item = stack.item->item;
                uint32_t const owed = std::min(item.count, std::max(item.ordered, item.questUsed));
                item.heldUnits = capped(std::min<uint64_t>(item.count - owed, held));
                held -= item.heldUnits;
            }
            std::tie(units, payout) = lot();
            worth = units ? market.Worth(first, units, payout, 0) : 0;
            if (rides && units && worth <= payout)
                worth = RidingWorth(payout);
        }
        bool const thin = answer.auctionable && worth > payout && market.Worth(first, units, payout, 1) <= payout;
        for (EntryStack const& stack : stacks)
        {
            KeepItemIn& item = stack.item->item;
            if (!item.stockCandidate)
                continue;
            uint32_t const own = StockUnits(item);
            item.auctionable = answer.auctionable && own > 0;
            item.stockUsage = answer.usage;
            item.thinMargin = thin && own > 0;
            item.auctionWorth = own ? ShareOfWorth(worth, payout, units, item.vendorPayout, own) : 0;
        }
    }
}

// Item use WI9b: one entry of demand's use stock. worthEach: one unit's worth to the bot; carryUnits: the units the
// bags carry (demand's kept units over bags and bank); slot: the demand slot whose share bounds its stock for later
struct StockEntry
{
    uint32_t entry = 0;
    uint32_t worthEach = 0;
    uint32_t carryUnits = 0;
    uint8_t slot = 0;
};

// Marks demand's use stock on the stacks of the bags and the bank. Per entry (entries with carried units first, then
// the higher worth, then the entry): its stacks in the bags first, the larger first, then the bank's, are carried
// while the carried units are below carryUnits; of the rest, the bank's stacks first, then the bags' (the larger
// first), are stock for later while its slot's later units are below laterBySlot (BANK_STOCK_SHARE wanted stocks),
// so a banked stack stays and the next visit moves nothing; else neither (sold as surplus, or kept in the bags by
// demand). Only an entry demand carries units of (carryUnits above 0, what the bot still uses) has stock for later
// (NE8b): an entry demand keeps none of is surplus, so each slot's later budget (at most wanted x share, and wanted is
// capped by NE8a) has no ranked competition and nothing is banked just to be released. The stacks' order in the input
// never changes the marks
inline void AssignStock(std::span<StockEntry const> entries, std::span<uint32_t const> laterBySlot,
                        std::vector<BankItemIn>& bags, std::vector<BankItemIn>& bank)
{
    std::vector<StockEntry> order(entries.begin(), entries.end());
    std::sort(order.begin(), order.end(),
              [](StockEntry const& a, StockEntry const& b)
              {
                  if ((a.carryUnits > 0) != (b.carryUnits > 0))
                      return a.carryUnits > 0;
                  if (a.worthEach != b.worthEach)
                      return a.worthEach > b.worthEach;
                  return a.entry < b.entry;
              });
    std::vector<uint32_t> laterLeft(laterBySlot.begin(), laterBySlot.end());

    using Stack = EntryStack;
    for (StockEntry const& entry : order)
    {
        std::vector<Stack> const stacks =
            StacksOf(bags, bank, [&entry](KeepItemIn const& item) { return item.entry == entry.entry; });

        uint32_t carried = 0;
        for (Stack const& stack : stacks)
        {
            KeepItemIn& item = stack.item->item;
            item.stockWorthEach = entry.worthEach;
            item.stockKept = entry.carryUnits > 0;
            item.stockCarried = carried < entry.carryUnits;
            item.stockLater = false;
            if (item.stockCarried)
                carried += item.count;
        }
        uint32_t* later = entry.carryUnits > 0 && entry.slot < laterLeft.size() ? &laterLeft[entry.slot] : nullptr;
        for (int pass = 0; pass < 2 && later; ++pass)
            for (Stack const& stack : stacks)
            {
                KeepItemIn& item = stack.item->item;
                if (stack.inBank != (pass == 0) || item.stockCarried || !*later)
                    continue;
                item.stockLater = true;
                *later -= std::min(*later, item.count);
            }
    }
}

// The bank items the rule keeps now, by later worth (a released item is not kept)
inline std::vector<KeptEntry> KeptInBank(BankIn const& in, std::span<KeepProvider const> providers = KEEP_PROVIDERS)
{
    using namespace BankRulesDetail;
    std::vector<Decided> kept;
    for (BankItemIn const& item : in.bank)
    {
        KeepAnswer const answer = DecideKeep(item.item, in.bot, providers);
        if (answer.keeps)
            kept.push_back({&item, answer});
    }
    SortByLaterWorth(kept);

    std::vector<KeptEntry> entries;
    for (Decided const& decided : kept)
        entries.push_back({decided.item->item.entry, decided.item->item.count, decided.answer.laterWorth,
                           decided.answer.dueLevel, decided.answer.provider});
    return entries;
}

// Needs and errands NR12b: the banked sale stock's gain over a vendor (its listing's worth above the payout), read at
// the bank visit's end and at login (BankKnowledge::stockGain). The trip's auction offer counts it, and a banker before
// that auction stop rides along to withdraw the stock (PlanTrip); a bank stop alone never fetches it
inline uint32_t BankedStockGain(BankIn const& in)
{
    uint64_t gain = 0;
    for (BankItemIn const& item : in.bank)
    {
        KeepAnswer const answer = DecideKeep(item.item, in.bot);
        if (answer.keeps && !IsDue(answer, in.bot) && std::string_view(answer.provider) == AUCTION_STOCK_PROVIDER &&
            !item.item.holderKeeps && item.item.auctionWorth > item.item.vendorPayout)
            gain += item.item.auctionWorth - item.item.vendorPayout;
    }
    return static_cast<uint32_t>(std::min<uint64_t>(gain, std::numeric_limits<uint32_t>::max()));
}

// What the bot knows of its bank (BankKnowledge, rebuilt at login and at a bank visit's end): the kept items without
// demand's use stock (KNOWN_PROVIDERS), the banked sale stock's gain (BankedStockGain) and its auction stock stacks
struct KnownBank
{
    std::vector<KeptEntry> kept;
    uint32_t stockGain = 0;
    uint16_t stockLots = 0;
};

// The knowledge read, judged as the visit judges (BuildBankIn): demand's use stock is marked first (AssignStock, from
// demand's entries and its later units per slot, FillStock's input), then the sale lots (JudgeStock), so a stack the
// visit banked as auction stock beyond demand's stacks counts in the gain and an auction stop fetches it (WPC32)
template <typename Market>
inline KnownBank ReadKnownBank(BankIn& in, std::span<StockEntry const> entries, std::span<uint32_t const> laterBySlot,
                               Market& market)
{
    AssignStock(entries, laterBySlot, in.bags, in.bank);
    JudgeStock(in.bags, in.bank, market);
    KnownBank known;
    known.kept = KeptInBank(in, KNOWN_PROVIDERS);
    known.stockGain = BankedStockGain(in);
    known.stockLots = static_cast<uint16_t>(
        std::count_if(in.bank.begin(), in.bank.end(),
                      [&in](BankItemIn const& item)
                      {
                          KeepAnswer const answer = DecideKeep(item.item, in.bot);
                          return answer.keeps && std::string_view(answer.provider) == AUCTION_STOCK_PROVIDER;
                      }));
    return known;
}

// Kept and not due yet: a due item is gear the bot may wear now, which the item usage labels as an upgrade first.
// Auction stock due or not: a stack beyond its path's use whose path units are due stays in the bags, and the auction
// visit lists its units beyond use (WA7b; NewRpgErrandStart counts only the entries not due as deposits). A stack due
// only for a quest counts too: its other units are kept for later, and the item usage reads that here
inline CarriedKeeps KeptInBags(BankIn const& in, std::span<KeepProvider const> providers = KEEP_PROVIDERS)
{
    using namespace BankRulesDetail;
    std::vector<Decided> kept;
    for (BankItemIn const& item : in.bags)
    {
        KeepAnswer const answer = DecideKeep(item.item, in.bot, providers);
        if (answer.keeps &&
            (!IsDue(answer, in.bot) || answer.forQuest || std::string_view(answer.provider) == AUCTION_STOCK_PROVIDER))
            kept.push_back({&item, answer});
    }
    SortByLaterWorth(kept);

    CarriedKeeps carried;
    carried.level = in.bot.level;
    for (Decided const& decided : kept)
    {
        carried.items.push_back(
            {decided.item->item.entry, decided.item->item.count, decided.answer.laterWorth, decided.answer.dueLevel,
             decided.answer.provider, decided.item->item.itemGuid,
             decided.item->item.depositBlock.has_value() || KeptByMargin(decided.item->item, decided.answer)});
        // Auction stock's worth beats the payout (AuctionStock), so the gain is positive; the trip weighs it (WA3b). A
        // stack its holder keeps for a better price draws no auction stop (EC29a), as BankedStockGain
        KeepItemIn const& item = decided.item->item;
        bool const stock = std::string_view(decided.answer.provider) == AUCTION_STOCK_PROVIDER;
        if (stock && !item.holderKeeps && item.auctionWorth > item.vendorPayout)
            carried.auctionGain += item.auctionWorth - item.vendorPayout;
    }
    return carried;
}

// The later worth of one carried item of the entry (at least 1), read at the bot's level now; 0 when no item of the
// entry is kept or the level is not the one they were decided at. A loop over the few kept items, no keep decision
inline uint32_t KeptWorthEach(CarriedKeeps const& carried, uint32_t entry, uint8_t level)
{
    if (!carried.level || carried.level != level)
        return 0;
    for (KeptEntry const& item : carried.items)
        if (item.entry == entry)
            return std::max<uint32_t>(item.laterWorth / std::max<uint32_t>(item.count, 1), 1);
    return 0;
}

// The auction visit lists a bag stack only when its own keep is auction stock (its StockUnits, WA7b), so a stack
// another provider keeps (a path's materials within its use, use stock, gear) is never listed, whatever the keeps of
// its entry's other stacks
inline bool ListsStack(CarriedKeeps const& carried, uint32_t itemGuid)
{
    for (KeptEntry const& item : carried.items)
        if (item.itemGuid == itemGuid)
            return std::string_view(item.provider) == AUCTION_STOCK_PROVIDER;
    return false;
}

// One line of what a plan does, for the selftest and the command
inline std::string DescribePlan(BankPlan const& plan)
{
    return "withdraw " + std::to_string(plan.withdrawDue) + " due + " + std::to_string(plan.withdrawReleased) +
           " released, deposit " + std::to_string(plan.deposits) + ", kept in bags " + std::to_string(plan.keptInBags) +
           ", left in bank " + std::to_string(plan.leftInBank) + ", bank free after " +
           std::to_string(plan.bankFreeAfter) + ", " + std::to_string(plan.steps.size()) + " steps";
}

inline std::string DescribeVerdict(BankVerdict const& verdict)
{
    std::string line = std::string(verdict.inBank ? "bank" : "bags") + " " + std::to_string(verdict.bag) + "/" +
                       std::to_string(verdict.slot) + " item " + std::to_string(verdict.entry) + " x" +
                       std::to_string(verdict.count) + ": " + ChoiceWord(verdict.choice) + " " +
                       ReasonWord(verdict.reason) + ", sells now " + std::to_string(verdict.sellNow);
    if (verdict.laterWorth)
        line += ", later " + std::to_string(verdict.laterWorth) + " at level " + std::to_string(verdict.dueLevel) +
                " (" + verdict.provider + ")";
    if (verdict.saleStock)
        line += ", listing " + std::to_string(verdict.worth) + " against " + std::to_string(verdict.payout);
    return line;
}

inline char const* SpaceChoiceWord(SpaceChoice choice)
{
    switch (choice)
    {
        case SpaceChoice::BuySlot:
            return "buy_slot";
        case SpaceChoice::PlaceBag:
            return "place_bag";
        case SpaceChoice::NoSlot:
            return "no_slot";
        default:
            return "none";
    }
}

inline char const* SpaceReasonWord(SpaceReason reason)
{
    switch (reason)
    {
        case SpaceReason::Worth:
            return "worth";
        case SpaceReason::Dear:
            return "dear";
        case SpaceReason::Money:
            return "money";
        case SpaceReason::NoBag:
            return "no_bag";
        case SpaceReason::AllBought:
            return "all_bought";
        case SpaceReason::Refused:
            return "refused";
        default:
            return "fits";
    }
}

// Professions WR17 (PLAN 3.13): room in the bank for what the bot keeps. What does not fit is the plan's kept bag items
// left in the bags for a full bank (bank_full); the carried bag would hold the most valuable of them, and their later
// worth is what a slot with that bag is worth. A bought slot without a bag gets the bag when that worth reaches the
// bag's sale (the bag is the bot's own: no money is spent). Else the next slot is bought when the worth reaches the
// slot's price and the bag's sale together and the money above the reserve allows it (ShouldBuyBag, the bag-buy rule
// travel uses). Never beyond the engine's BANK_BAG_SLOTS; without a carried bag nothing is bought
inline SpaceAnswer DecideBankSpace(BankIn const& in, BankPlan const& plan)
{
    SpaceAnswer answer;
    std::vector<uint32_t> worths;
    for (BankVerdict const& verdict : plan.verdicts)
        if (!verdict.inBank && verdict.choice == BankChoice::Keep && verdict.reason == BankReason::BankFull)
            worths.push_back(verdict.laterWorth);
    answer.overflow = static_cast<uint32_t>(worths.size());
    if (worths.empty())
        return answer;

    BankSpaceIn const& space = in.space;
    answer.choice = SpaceChoice::NoSlot;
    answer.slots = space.bought;
    if (!space.bag.slots)
    {
        answer.reason = SpaceReason::NoBag;
        return answer;
    }
    answer.bagEntry = space.bag.entry;

    std::sort(worths.begin(), worths.end(), std::greater<uint32_t>());
    size_t const held = std::min<size_t>(worths.size(), space.bag.slots);
    uint64_t worth = 0;
    for (size_t i = 0; i < held; ++i)
        worth += worths[i];
    answer.worth = static_cast<uint32_t>(std::min<uint64_t>(worth, std::numeric_limits<uint32_t>::max()));

    bool const open = space.filled < space.bought;
    if (!open && (space.bought >= BANK_BAG_SLOTS || !space.nextPrice))
    {
        answer.reason = SpaceReason::AllBought;
        return answer;
    }
    uint64_t const price = static_cast<uint64_t>(space.bag.sellNow) + (open ? 0 : space.nextPrice);
    answer.price = static_cast<uint32_t>(std::min<uint64_t>(price, std::numeric_limits<uint32_t>::max()));
    if (!answer.worth || price > answer.worth)
    {
        answer.reason = SpaceReason::Dear;
        return answer;
    }
    if (open)
    {
        answer.choice = SpaceChoice::PlaceBag;
        answer.reason = SpaceReason::Worth;
        return answer;
    }

    WorldTravel::BagBuyInput buy;
    buy.Price = answer.price;
    buy.Worth = answer.worth;
    buy.Gold = space.gold;
    buy.Reserve = space.reserve;
    buy.ThriftPercent = space.thriftPercent;
    buy.BudgetPercent = space.budgetPercent;
    if (!WorldTravel::ShouldBuyBag(buy))
    {
        answer.reason = SpaceReason::Money;
        return answer;
    }
    answer.choice = SpaceChoice::BuySlot;
    answer.reason = SpaceReason::Worth;
    return answer;
}

inline std::string DescribeSpace(SpaceAnswer const& answer)
{
    return std::string(SpaceChoiceWord(answer.choice)) + " " + SpaceReasonWord(answer.reason) + ": " +
           std::to_string(answer.overflow) + " left out, worth " + std::to_string(answer.worth) + ", price " +
           std::to_string(answer.price) + ", bag " + std::to_string(answer.bagEntry) + ", slots bought " +
           std::to_string(answer.slots);
}
}  // namespace BankMail

#endif
