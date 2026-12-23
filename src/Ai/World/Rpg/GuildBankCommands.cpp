/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildBankCommands.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "BankMailService.h"
#include "BankMailState.h"
#include "BotKind.h"
#include "Chat.h"
#include "Event.h"
#include "GroupPurposeRules.h"
#include "Guild.h"
#include "GuildBankStore.h"
#include "GuildBankVisit.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "VisitLifecycle.h"
#include "WorldSession.h"

namespace BankMail
{
namespace
{
struct BankMember
{
    Player* bot = nullptr;
    PlayerbotAI* botAI = nullptr;
    Guild* guild = nullptr;
    std::vector<std::string_view> words;  // after the name

    explicit operator bool() const { return guild != nullptr; }
};

BankMember MemberIn(ChatHandler* handler, char const* verb, char const* args)
{
    BankMember member;
    member.words = GroupPurposeRules::Words(args ? std::string_view(args) : std::string_view());
    std::string const name(member.words.empty() ? std::string_view() : member.words.front());
    if (!member.words.empty())
        member.words.erase(member.words.begin());
    member.bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name);
    member.botAI = member.bot ? GET_PLAYERBOT_AI(member.bot) : nullptr;
    member.guild = member.botAI ? sGuildMgr->GetGuildById(member.bot->GetGuildId()) : nullptr;
    if (!member)
        handler->SendErrorMessage("GUILDS bank {} {}: refused, not an online bot of a guild", verb, name);
    return member;
}

// The value of `key=<number>`, or nothing
std::optional<uint32> NumberOf(std::string_view word, std::string_view key)
{
    if (!word.starts_with(key) || word.size() <= key.size() || word[key.size()] != '=')
        return std::nullopt;
    return Acore::StringTo<uint32>(word.substr(key.size() + 1));
}

// The core answers its member at once: the tabs and what lies in them
GuildBankState& ReadBank(BankMember const& member)
{
    GuildBankState& state = GuildBankOf(member.botAI);
    state.peeking = true;
    member.guild->SendPermissions(member.bot->GetSession());
    for (uint8 tab = 0; tab < state.tabs; ++tab)
        member.guild->SendBankTabData(member.bot->GetSession(), tab, true);
    state.peeking = false;
    return state;
}

uint32 UnitsOf(GuildBankRules::Units const& units, uint32 entry)
{
    auto const found = units.find(entry);
    return found == units.end() ? 0 : found->second;
}

uint32 UnitsInBank(GuildBankState const& state, uint32 entry)
{
    uint32 units = 0;
    for (uint8 tab = 0; tab < state.tabs; ++tab)
        units += UnitsOf(GuildBankRules::UnitsIn(state.tab[tab].stacks), entry);
    return units;
}

uint32 UnitsOfGuild(Guild const* guild, GuildBankState const& state, uint32 entry)
{
    uint32 units = UnitsInBank(state, entry);
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        if (player && player->IsInWorld() && player->GetGuildId() == guild->GetId())
            units += UnitsOf(UnitsHeld(player), entry);
    return units;
}
// What the online members gave for the tabs since they logged in, copper
uint64 GiftsOf(Guild const* guild)
{
    uint64 copper = 0;
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        if (PlayerbotAI* botAI = player && player->GetGuildId() == guild->GetId() ? GET_PLAYERBOT_AI(player) : nullptr)
            if (botAI->bankMail.guildBank && botAI->bankMail.guildBank->guild == guild->GetId())
                copper += botAI->bankMail.guildBank->given;
    return copper;
}
}  // namespace

bool HandleGuildBankVisitCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankVisitCommand");
    BankMember const member = MemberIn(handler, "visit", args);
    if (!member)
        return false;

    Player* bot = member.bot;
    std::optional<VisitSpot> const spot = GuildBankSpotNear(
        bot, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), VISIT_COMMAND_REACH_YARDS);
    char const* refusal = nullptr;
    if (!BotKind::KeepsPossessions(bot))
        refusal = "the bot does not keep its possessions (not a persistent bot)";
    else if (!bot->IsAlive())
        refusal = "the bot is dead";
    else if (!member.botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
        refusal = "the bot has no new rpg strategy";
    else if (!spot)
        refusal = "no guild vault in reach";
    else
        refusal = VisitStartRefusal(member.botAI->bankMail, VisitKind::GuildBank);
    if (refusal || !BeginGuildBankVisit(member.botAI, *spot))
    {
        handler->SendErrorMessage("GUILDS bank visit {}: refused, {}", bot->GetName(), refusal ? refusal : "no visit");
        return false;
    }
    handler->PSendSysMessage("GUILDS bank visit {}: started at ({:.0f}, {:.0f}) on map {}, {:.0f} yd away",
                             bot->GetName(), spot->x, spot->y, spot->mapId, spot->distance);
    return true;
}

bool HandleGuildBankAskCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankAskCommand");
    BankMember const member = MemberIn(handler, "ask", args);
    if (!member)
        return false;

    std::string items;
    for (std::string_view const word : member.words)
        items += (items.empty() ? "" : " ") + std::string(word);
    if (!member.botAI->DoSpecificAction("gb", Event("gb", items), true))
    {
        handler->SendErrorMessage("GUILDS bank ask {}: refused, the bot puts nothing in", member.bot->GetName());
        return false;
    }
    handler->PSendSysMessage("GUILDS bank ask {}: {}", member.bot->GetName(), items);
    return true;
}

bool HandleGuildBankTabCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankTabCommand");
    BankMember const member = MemberIn(handler, "tab", args);
    if (!member)
        return false;

    uint32 slots = 10;
    uint8 rights = GUILD_BANK_RIGHT_DEPOSIT_ITEM;
    for (std::string_view const word : member.words)
    {
        if (std::optional<uint32> const number = NumberOf(word, "slots"))
            slots = *number;
        else if (word == "rights=view")
            rights = GUILD_BANK_RIGHT_VIEW_TAB;
        else if (word == "rights=none")
            rights = 0;
        else if (word != "rights=put")
        {
            handler->SendErrorMessage("GUILDS bank tab {}: refused, no such word: {}", member.bot->GetName(), word);
            return false;
        }
    }

    Player* leader = ObjectAccessor::FindPlayer(member.guild->GetLeaderGUID());
    if (!leader)
    {
        handler->SendErrorMessage("GUILDS bank tab {}: refused, the guild's leader is not online",
                                  member.bot->GetName());
        return false;
    }
    uint8 const before = ReadBank(member).tabs;
    uint32 const money = leader->GetMoney();
    leader->SetMoney(MAX_MONEY_AMOUNT);
    // The core tells the buyer its rights unasked
    PlayerbotAI* leaderAI = GET_PLAYERBOT_AI(leader);
    if (leaderAI)
        GuildBankOf(leaderAI).peeking = true;
    member.guild->HandleBuyBankTab(leader->GetSession(), before);
    if (leaderAI)
        GuildBankOf(leaderAI).peeking = false;
    leader->SetMoney(money);

    SetRankTabRights(*member.guild, leader, [rights, slots](GuildBankRules::Rank, uint8 tab)
                     { return GuildBankRightsAndSlots(tab, rights, slots); });
    handler->PSendSysMessage("GUILDS bank tab {}: {} tabs, {} stacks a day", member.bot->GetName(),
                             ReadBank(member).tabs, slots);
    return true;
}

bool HandleGuildBankFillCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankFillCommand");
    BankMember const member = MemberIn(handler, "fill", args);
    if (!member)
        return false;

    uint32 const entry = member.words.empty() ? 0 : Acore::StringTo<uint32>(member.words.front()).value_or(0);
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
    uint32 stacks = 1;
    uint32 units = proto ? proto->GetMaxStackSize() : 0;
    uint32 tab = 0;
    for (size_t i = 1; i < member.words.size(); ++i)
    {
        stacks = NumberOf(member.words[i], "stacks").value_or(stacks);
        units = std::min(NumberOf(member.words[i], "units").value_or(units), units);
        tab = NumberOf(member.words[i], "tab").value_or(tab);
    }

    // Through the bags of the member, as it would put them in itself
    uint32 planted = 0;
    for (; proto && units && planted < std::min(stacks, GuildBankRules::TAB_SLOTS); ++planted)
    {
        ItemPosCountVec dest;
        // An empty bag slot: added to a stack of the bot's own, the item could not be told from it
        uint8 bagSlot = INVENTORY_SLOT_ITEM_START;
        while (bagSlot < INVENTORY_SLOT_ITEM_END && member.bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot))
            ++bagSlot;
        if (bagSlot == INVENTORY_SLOT_ITEM_END ||
            member.bot->CanStoreNewItem(INVENTORY_SLOT_BAG_0, bagSlot, dest, entry, units) != EQUIP_ERR_OK)
            break;
        member.bot->StoreNewItem(dest, entry, true);
        member.guild->SwapItemsWithInventory(member.bot, false, static_cast<uint8>(tab), NULL_SLOT,
                                             INVENTORY_SLOT_BAG_0, bagSlot, 0);
        if (member.bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot))
        {
            member.bot->DestroyItem(INVENTORY_SLOT_BAG_0, bagSlot, true);
            break;
        }
    }
    if (!planted)
    {
        handler->SendErrorMessage("GUILDS bank fill {}: refused, nothing of {} went in", member.bot->GetName(), entry);
        return false;
    }
    handler->PSendSysMessage("GUILDS bank fill {}: {} stacks of {} x{}", member.bot->GetName(), planted, entry, units);
    return true;
}

bool HandleGuildBankCheckCommand(ChatHandler* handler, char const* args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("HandleGuildBankCheckCommand");
    BankMember const member = MemberIn(handler, "check", args);
    if (!member)
        return false;

    GuildBankState const& state = ReadBank(member);
    uint32 const guid = member.bot->GetGUID().GetCounter();
    std::string facts;
    std::string gaps;
    for (std::string_view const word : member.words)
    {
        size_t const sign = word.find('=');
        std::string_view const key = word.substr(0, sign);
        size_t const colon = key.find(':');
        std::string_view const where = colon == std::string_view::npos ? std::string_view() : key.substr(0, colon);
        uint32 const entry =
            Acore::StringTo<uint32>(colon == std::string_view::npos ? key : key.substr(colon + 1)).value_or(0);
        std::optional<uint32> const wanted = NumberOf(word, key);

        std::optional<uint32> is;
        if (key == "tabs")
            is = state.tabs;
        else if (key == "money")
            is = static_cast<uint32>(std::min<uint64>(state.money, UINT32_MAX));
        else if (key == "gifts")
            is = static_cast<uint32>(std::min<uint64>(GiftsOf(member.guild), UINT32_MAX));
        else if (key == "slots" && state.tabs && state.tab[state.tabs - 1].takes >= 0)
            is = state.tab[state.tabs - 1].takes;
        else if (key == "taken")
            is = GuildBankStore::TakenToday(guid);
        else if (entry && where.empty())
            is = UnitsInBank(state, entry);
        else if (entry && where == "bags")
            is = UnitsOf(UnitsHeld(member.bot), entry);
        else if (entry && where == "marked")
            is = GuildBankStore::Marked(guid, entry);
        else if (entry && where == "all")
            is = UnitsOfGuild(member.guild, state, entry);

        std::string const fact = is ? Acore::StringFormat("{}={}", key, *is) : Acore::StringFormat("{}=?", key);
        facts += (facts.empty() ? "" : " ") + fact;
        if (!is || !wanted || *is != *wanted)
            gaps += Acore::StringFormat("{}{} not {}", gaps.empty() ? "" : " ", fact, word.substr(key.size()));
    }
    std::string const name = member.bot->GetName();
    std::string const reply = gaps.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", name, facts)
                                           : Acore::StringFormat("FIXTURE check {}: gap, {}; {}", name, gaps, facts);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}
}  // namespace BankMail
