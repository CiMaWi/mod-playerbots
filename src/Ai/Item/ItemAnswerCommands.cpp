/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemAnswerCommands.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "BankRulesInput.h"
#include "Chat.h"
#include "GameTime.h"
#include "ItemAnswerLive.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SellAction.h"
#include "SkillPathLive.h"
#include "ThreadCheck.h"
#include "Timer.h"

namespace ItemAnswer
{
namespace
{
std::string answerFile;  // one per server start, the first call's

constexpr char const* HEADER =
    "bot\tclass\tlevel\tpath\tentry\tprop\tname\tbags\tbank\tmail\tusage\tbankKeep\tclaims\t"
    "dim\told\tnew\tcause\n";

constexpr std::array<std::string_view, 15> USAGE_WORDS = {"none",  "equip", "replace", "bad_equip", "broken_equip",
                                                          "quest", "skill", "use",     "unknown",   "disenchant",
                                                          "ah",    "keep",  "vendor",  "ammo",      "bank"};

constexpr std::array<std::string_view, CLAIM_KINDS> CLAIM_WORDS = {
    "order", "quest",      "provision", "ammo",       "reagent",    "pet_food", "potion",
    "gear",  "gear_later", "recipe",    "weapon",     "socket",     "glyph",    "token",
    "tool",  "no_plan",    "path",      "sale_craft", "sale_input", "town_run", "guild_bank"};

constexpr std::array<std::string_view, 4> OUTLET_WORDS = {"none", "vendor", "listing", "disenchant"};

// The usage's word without the item answer, for the compare
ItemUsage OldUsageOf(PlayerbotAI* botAI, std::string const& qualifier)
{
    ItemUsageValue value(botAI);
    value.Qualify(qualifier);
    value.asksAnswer = false;
    return value.Calculate();
}

std::string_view UsageWord(ItemUsage usage)
{
    return usage < USAGE_WORDS.size() ? USAGE_WORDS[usage] : std::string_view("unknown");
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

    // The answers first: the sale refreshes memos
    LiveReader reader(botAI);
    std::vector<std::pair<ItemKey, Reading>> readings;
    std::vector<Answer> answers;
    for (ItemKey const& key : reader.Keys())
    {
        readings.emplace_back(key, reader.Read(key));
        answers.push_back(Decide(readings.back().second.AsInput()));
    }

    // What the vendor sale takes: it asks the answer how many units stay, and the usage which entries go
    SellAction action(botAI);
    std::map<Item const*, std::uint32_t> sold;
    for (auto const& [item, units] : action.ReadVendorUnits([](Item const*) { return false; }))
        sold[item] = units;
    BankMail::BankIn const bankIn = BankMail::BuildBankIn(botAI);

    std::uint32_t differences = 0;
    std::uint32_t unknown = 0;  // word rows no claim explains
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

        std::uint32_t oldSold = 0;
        for (Item const* item : reading.stacks)
            if (auto const found = sold.find(item); found != sold.end())
                oldSold += found->second;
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

        auto const row = [&](char const* dim, std::string const& oldSide, std::string const& newSide, char const* cause)
        {
            ++differences;
            file << bot->GetName() << '\t' << uint32(bot->getClass()) << '\t' << uint32(bot->GetLevel()) << '\t'
                 << (hasPath ? "yes" : "no") << '\t' << key.first << '\t' << key.second << '\t' << proto->Name1 << '\t'
                 << reading.held.bags << '\t' << reading.held.bank << '\t' << reading.held.mail << '\t'
                 << UsageWord(usage) << '\t' << bankKeep << '\t' << (claims.empty() ? "-" : claims) << '\t' << dim
                 << '\t' << oldSide << '\t' << newSide << '\t' << cause << '\n';
        };

        // The usage's word (CN20c): by the old rules alone against the word with the answer; the cause is the claim
        // that keeps the carried units
        if (ItemUsage const old = OldUsageOf(botAI, qualifier); old != usage)
        {
            std::optional<Claim> why;
            LiveWordOf(botAI, key.first, key.second, &why);
            unknown += why ? 0 : 1;
            row("word", std::string(UsageWord(old)), std::string(UsageWord(usage)),
                why ? CLAIM_WORDS[static_cast<std::size_t>(*why)].data() : "unknown");
        }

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
