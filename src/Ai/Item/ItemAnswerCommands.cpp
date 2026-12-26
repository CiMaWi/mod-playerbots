/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemAnswerCommands.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "BankRulesInput.h"
#include "Chat.h"
#include "GameTime.h"
#include "ItemAnswerLive.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "LootAction.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RoomCandidates.h"
#include "SellAction.h"
#include "SkillPathLive.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "WarlockShards.h"

namespace ItemAnswer
{
namespace
{
std::string answerFile;  // one per server start, the first call's

constexpr char const* HEADER =
    "bot\tclass\tlevel\tpath\tentry\tprop\tname\tbags\tbank\tmail\tusage\tsaleKeep\tbankKeep\tkeptStock\tclaims\t"
    "dim\told\tnew\tcause\n";

constexpr std::array<std::string_view, 15> USAGE_WORDS = {"none",  "equip", "replace", "bad_equip", "broken_equip",
                                                          "quest", "skill", "use",     "unknown",   "disenchant",
                                                          "ah",    "keep",  "vendor",  "ammo",      "bank"};

constexpr std::array<std::string_view, CLAIM_KINDS> CLAIM_WORDS = {
    "order", "quest",      "provision", "ammo",       "reagent",    "pet_food", "potion",
    "gear",  "gear_later", "recipe",    "weapon",     "socket",     "glyph",    "token",
    "tool",  "no_plan",    "path",      "sale_craft", "sale_input", "town_run", "guild_bank"};

constexpr std::array<std::string_view, 4> OUTLET_WORDS = {"none", "vendor", "listing", "disenchant"};

std::string_view UsageWord(ItemUsage usage)
{
    return usage < USAGE_WORDS.size() ? USAGE_WORDS[usage] : std::string_view("unknown");
}

// The spell categories of eating and drinking
constexpr std::uint32_t FOOD_CATEGORY = 11;
constexpr std::uint32_t DRINK_CATEGORY = 59;

// What one item's two sides say, for naming a difference. A difference no decision names is "unknown"
struct Sides
{
    ItemTemplate const* proto;
    ItemUsage usage;
    Answer const& answer;
    bool hasPath;
    WorldTravel::RoomFacts facts;
    bool drinks;  // it has mana

    bool Claims(Claim why) const
    {
        return std::any_of(answer.parts.begin(), answer.parts.end(),
                           [why](Claimed const& part) { return part.why == why && part.units; });
    }
    bool ClaimsAny() const
    {
        return std::any_of(answer.parts.begin(), answer.parts.end(),
                           [](Claimed const& part) { return part.units != 0; });
    }
    bool Material() const
    {
        return proto->Class == ITEM_CLASS_TRADE_GOODS || proto->Class == ITEM_CLASS_MISC ||
               proto->Class == ITEM_CLASS_REAGENT;
    }
    // Conjured food or water the bot itself can eat or drink
    bool ConjuredProvision() const
    {
        return facts.Conjured && facts.Usable &&
               (proto->Spells[0].SpellCategory == FOOD_CATEGORY ||
                (drinks && proto->Spells[0].SpellCategory == DRINK_CATEGORY));
    }
    bool PricelessPotion() const
    {
        return proto->Class == ITEM_CLASS_CONSUMABLE && proto->SubClass == ITEM_SUBCLASS_POTION && !proto->SellPrice &&
               !proto->BuyPrice;
    }
};

// The new side keeps more units than the old
char const* MoreCause(Sides const& sides)
{
    // The old sale sells every tool the bot's professions do not name
    if (sides.Claims(Claim::Tool))
        return "one_tool_CN54";
    if (sides.Claims(Claim::Order))
        return "guild_order_CN80";
    if (sides.Claims(Claim::Quest))
        return std::count_if(sides.answer.parts.begin(), sides.answer.parts.end(),
                             [](Claimed const& part) { return part.units != 0; }) > 1
                   ? "add_up_CN21"
                   : "quest_sum_CN21";
    if (sides.Claims(Claim::SaleCraft) || sides.Claims(Claim::SaleInput) || sides.Claims(Claim::TownRun))
        return "town_run_claim_IT9";
    if (sides.Claims(Claim::Path))
        return "path_claim_CN22";
    if (sides.Claims(Claim::GearLater) || sides.Claims(Claim::RecipeLater))
        return "later_piece_CN39";
    if (sides.Claims(Claim::NoPlanStacks))
        return "no_plan_two_stacks_CN22";
    if (sides.Claims(Claim::Provision) || sides.Claims(Claim::Ammo))
        return "kept_provision_CN20";
    return "unknown";
}

// The new side keeps fewer units than the old; bankKeep: the bank rule's provider for the item, "-" none
char const* FewerCause(Sides const& sides, std::string_view bankKeep)
{
    ItemTemplate const* proto = sides.proto;
    if (proto->ItemId == WarlockShards::ITEM)
        return "shard_CN41";
    if (sides.facts.Tool)
        return "one_tool_CN54";
    bool const stocked = sides.Claims(Claim::Provision) || sides.Claims(Claim::Potion) || sides.Claims(Claim::Ammo) ||
                         sides.Claims(Claim::Reagent) || sides.Claims(Claim::PetFood);
    if (stocked)
        return "surplus_beyond_keep_IT8";
    // The bank rule keeps it for later and the new side has no claim for that: a gap, not a decision
    if ((bankKeep == "gear_for_level" && sides.usage != ITEM_USAGE_BAD_EQUIP && !sides.Claims(Claim::GearLater)) ||
        (bankKeep == "materials" && proto->Class == ITEM_CLASS_RECIPE && !sides.Claims(Claim::RecipeLater)))
        return "unknown";
    // A second copy of it: one is claimed
    if (sides.usage == ITEM_USAGE_BAD_EQUIP)
        return sides.Claims(Claim::Gear) ? "empty_slot_piece_CN55" : "unknown";
    // The old side holds it for the auctioneer or the enchanter: a spare unit with that outlet
    if (sides.usage == ITEM_USAGE_AH || sides.usage == ITEM_USAGE_BANK || sides.usage == ITEM_USAGE_DISENCHANT)
        return "spare_for_outlet_CN23";
    if (sides.Claims(Claim::Path) || sides.Claims(Claim::Quest) || sides.Claims(Claim::NoPlanStacks) ||
        (sides.Material() && sides.hasPath))
        return "not_in_plan_CN22";
    if (sides.ConjuredProvision())
        return "conjured_food_CN56";
    if (proto->IsConjuredConsumable())
        return "conjured_no_use_CN37";
    if (sides.usage == ITEM_USAGE_NONE && !sides.ClaimsAny())
        return "no_use_is_spare_CN20";
    return "unknown";
}

// Only one side lets no full bag take the item
char const* UntouchableCause(Sides const& sides, bool oldStays)
{
    if (sides.proto->ItemId == WarlockShards::ITEM)
        return "shard_CN41";
    if (oldStays)
    {
        if (sides.ConjuredProvision())
            return "conjured_food_CN56";
        if (sides.facts.Conjured)
            return "conjured_CN37";
        if (sides.facts.Tool)
            return "one_tool_CN54";
        if (sides.usage == ITEM_USAGE_BAD_EQUIP)
            return "unknown";
        if (sides.PricelessPotion())
            return "priceless_potion_CN57";
        // The old code keeps all no vendor pays for; CN.37 only what neither money nor work brings back
        if (!sides.proto->SellPrice)
            return sides.proto->BuyPrice ? "money_brings_back_CN37" : "unknown";
        return "price_not_priceless_CN20";
    }
    if (sides.answer.untouchable)
        return sides.proto->Class == ITEM_CLASS_QUEST || sides.proto->Class == ITEM_CLASS_RECIPE ? "priceless_CN57"
                                                                                                 : "short_list_CN37";
    for (Claim why : {Claim::Order, Claim::Quest, Claim::Provision, Claim::Ammo, Claim::Gear, Claim::Token})
        if (sides.Claims(why))
            return "protected_claim_CN20";
    return "unknown";
}

// Both sides price it, differently
char const* WorthCause(Sides const& sides, std::uint32_t kept)
{
    if (kept)
    {
        if (sides.Claims(Claim::GearLater))
            return "later_piece_CN39";
        return "kept_again_cost_CN23";
    }
    if (sides.answer.best.outlet == Outlet::None)
        return "no_outlet_CN23";
    if (sides.answer.best.outlet == Outlet::Vendor)
        return "no_random_factor_PLAN31";
    return "best_outlet_CN23";
}

std::string Cell(std::uint64_t value)
{
    return value == WorldTravel::WORTH_PRICELESS ? std::string("priceless") : std::to_string(value);
}
}  // namespace

bool HandleAnswerCommand(ChatHandler* handler, char const* args)
{
    std::string name = args ? args : "";
    name.erase(0, name.find_first_not_of(" \t"));
    size_t const last = name.find_last_not_of(" \t\r\n");
    name.erase(last == std::string::npos ? 0 : last + 1);

    // One bot per call: an all-bots loop holds the world thread for minutes
    if (name.empty())
    {
        handler->SendErrorMessage("ITEM answer: usage: playerbots item answer <bot>");
        return false;
    }
    Player* bot = ObjectAccessor::FindPlayerByName(name, true);
    PlayerbotAI* botAI = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
    if (!botAI)
    {
        handler->SendErrorMessage("ITEM answer: {} is not an online bot", name);
        return false;
    }
    // As `item demand`: a world-thread command runs while no map thread touches the bot
    PLAYERBOT_CHECK_WORLD_THREAD("item answer");

    bool const fresh = answerFile.empty();
    if (fresh)
    {
        std::string const stamp = Acore::Time::TimeToTimestampStr(GameTime::GetGameTime(), "%Y%m%d-%H%M%S");
        answerFile = (std::filesystem::path(sLog->GetLogsDir()) / ("item-answer-" + stamp + ".tsv")).string();
    }
    std::ofstream file(answerFile, std::ios::binary | (fresh ? std::ios::trunc : std::ios::app));
    if (!file)
    {
        handler->SendErrorMessage("ITEM answer: cannot write {}", answerFile);
        return false;
    }
    if (fresh)
        file << HEADER;

    AiObjectContext* context = botAI->GetAiObjectContext();
    bool const hasPath = botAI->KeepsPossessions() && Planner::KeptPath(botAI);

    // The new side first: the old one refreshes memos
    LiveReader reader(botAI);
    std::vector<std::pair<ItemKey, Reading>> readings;
    std::vector<Answer> answers;
    for (ItemKey const& key : reader.Keys())
    {
        readings.emplace_back(key, reader.Read(key));
        answers.push_back(Decide(readings.back().second.AsInput()));
    }

    // The old side: the vendor sale's units and words, the bank rule, the loot's worth
    SellAction action(botAI);
    VendorSale const sale = action.ReadSale();  // refreshes the carried keeps first
    std::map<Item const*, std::uint32_t> sold;
    for (auto const& [item, units] : action.ReadVendorUnits([](Item const*) { return false; }))
        sold[item] = units;
    // What a full bag never gives up (WorldTravel::CarriedCandidates): the kept stock's stacks and what stays by its
    // kind
    std::set<Item const*> stays;
    ItemUse::KeptStacks keptStock(botAI);
    for (Item const* item : WorldTravel::CarriedCandidates(botAI).items)
        if (bool const inKeptStock = keptStock.Take(item);
            inKeptStock || WorldTravel::StaysInBags(WorldTravel::RoomFactsOf(bot, *item->GetTemplate())))
            stays.insert(item);
    BankMail::BankIn const bankIn = BankMail::BuildBankIn(botAI);
    Market::View const market = Planner::MarketView();

    std::uint32_t differences = 0;
    std::uint32_t unknown = 0;
    for (std::size_t i = 0; i < readings.size(); ++i)
    {
        auto const& [key, reading] = readings[i];
        Answer const& answer = answers[i];
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(key.first);
        if (!proto || reading.stacks.empty())
            continue;

        std::string qualifier = std::to_string(key.first);
        if (key.second)
            qualifier += "," + std::to_string(key.second);
        ItemUsage const usage = context->GetValue<ItemUsage>("item usage", qualifier)->Get();

        std::vector<std::uint32_t> counts;
        for (Item const* item : reading.stacks)
            counts.push_back(item->GetCount());
        std::uint32_t const newKept = KeptInBags(answer, reading.held.bags);
        std::uint32_t oldSold = 0;
        for (Item const* item : reading.stacks)
            if (auto const found = sold.find(item); found != sold.end())
                oldSold += found->second;
        std::uint32_t const oldKept = reading.held.bags - std::min(oldSold, reading.held.bags);

        char const* saleKeep = "-";
        for (VendorSale::Kept const& kept : sale.kept)
            if (kept.entry == key.first)
                saleKeep = WorldTravel::SaleKeepWord(kept.why);
        char const* bankKeep = "-";
        for (std::vector<BankMail::BankItemIn> const* side : {&bankIn.bags, &bankIn.bank})
            for (BankMail::BankItemIn const& item : *side)
                if (item.item.entry == key.first && item.item.randomPropertyId == key.second)
                    if (BankMail::KeepAnswer const keep = BankMail::DecideKeep(item.item, bankIn.bot); keep.keeps)
                        bankKeep = keep.provider;

        std::string claims;
        for (Claimed const& part : answer.parts)
            claims += std::string(claims.empty() ? "" : ",") +
                      std::string(CLAIM_WORDS[static_cast<std::size_t>(part.why)]) + ":" + std::to_string(part.units);

        Sides const sides{
            proto, usage, answer, hasPath, WorldTravel::RoomFactsOf(bot, *proto), bot->GetMaxPower(POWER_MANA) > 0};
        auto const row = [&](char const* dim, std::string const& oldSide, std::string const& newSide, char const* cause)
        {
            ++differences;
            unknown += std::string_view(cause) == "unknown";
            file << bot->GetName() << '\t' << uint32(bot->getClass()) << '\t' << uint32(bot->GetLevel()) << '\t'
                 << (hasPath ? "yes" : "no") << '\t' << key.first << '\t' << key.second << '\t' << proto->Name1 << '\t'
                 << reading.held.bags << '\t' << reading.held.bank << '\t' << reading.held.mail << '\t'
                 << UsageWord(usage) << '\t' << saleKeep << '\t' << bankKeep << '\t'
                 << ItemUse::KeptUnitsOf(botAI, key.first) << '\t' << (claims.empty() ? "-" : claims) << '\t' << dim
                 << '\t' << oldSide << '\t' << newSide << '\t' << cause << '\n';
        };

        if (reading.held.bags && oldKept != newKept)
            row("units", std::to_string(oldKept), std::to_string(newKept),
                newKept < oldKept ? FewerCause(sides, bankKeep) : MoreCause(sides));

        // The first stack: what a full bag weighs
        std::uint32_t const count = counts.front();
        SlotWorth const slot = WorthOfSlots(answer, counts).front();
        std::uint32_t const oldWorth =
            LootRoom::WorthOf(botAI, market, proto, count, reading.stacks.front()->IsSoulBound());
        bool const staysByKind = stays.contains(reading.stacks.front());
        bool const oldStays = staysByKind || oldWorth == WorldTravel::WORTH_PRICELESS;
        std::string const newWorth = slot.untouchable ? std::string("priceless") : Cell(slot.copper);
        if (oldStays != slot.untouchable)
            row("untouchable", staysByKind ? "stays" : Cell(oldWorth), newWorth, UntouchableCause(sides, oldStays));
        else if (!oldStays && oldWorth != slot.copper)
            row("worth", Cell(oldWorth), newWorth, WorthCause(sides, slot.kept));

        // Where a spare unit goes: the old usage's word against the new best offer
        if (answer.spare && oldSold)
        {
            Outlet const oldOutlet = usage == ITEM_USAGE_AH           ? Outlet::Listing
                                     : usage == ITEM_USAGE_DISENCHANT ? Outlet::Disenchant
                                                                      : Outlet::Vendor;
            if (oldOutlet != answer.best.outlet)
                row("outlet", std::string(OUTLET_WORDS[static_cast<std::size_t>(oldOutlet)]),
                    std::string(OUTLET_WORDS[static_cast<std::size_t>(answer.best.outlet)]), "best_outlet_CN23");
        }
    }

    LOG_INFO("playerbots", "[Route] {} item answer done: {} entries, {} differences, {} unknown, path {}",
             bot->GetName(), readings.size(), differences, unknown, hasPath ? "yes" : "no");
    handler->PSendSysMessage("ITEM answer {}: {} entries, {} differences, {} unknown, path {}, file {}", bot->GetName(),
                             readings.size(), differences, unknown, hasPath ? "yes" : "no", answerFile);
    return true;
}
}  // namespace ItemAnswer
