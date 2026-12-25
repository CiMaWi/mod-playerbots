/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The test player at a mailbox (guilds WGU6g): the mail a person writes, and what lies in its box
#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Chat.h"
#include "GameObject.h"
#include "GuildOrderLegs.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TestPlayer.h"
#include "TestPlayerConfig.h"
#include "Tokenize.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
using GuildOrderRules::Material;

constexpr float MAILBOX_SEARCH_YARDS = 20.0f;

bool Fail(ChatHandler* handler, std::string const& text)
{
    handler->SendSysMessage(text);
    handler->SetSentErrorMessage(true);
    return false;
}

// The backpack's stacks that hold exactly these units, one split off where none does; empty: it has too few, or no room
std::vector<uint32> StacksOf(Player* player, std::vector<Material> const& load)
{
    for (std::size_t tries = 0; tries <= load.size(); ++tries)
    {
        std::vector<GuildOrderRules::BagStack> stacks;
        std::optional<uint16> free;
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            if (Item const* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
                stacks.push_back(
                    {static_cast<uint32>(item->GetGUID().GetCounter()), item->GetEntry(), item->GetCount()});
            else if (!free)
                free = uint16((INVENTORY_SLOT_BAG_0 << 8) | slot);
        GuildOrderRules::Parcel const parcel = GuildOrderRules::ParcelOf(std::move(stacks), load, false);
        if (!parcel.split)
            return parcel.items;
        Item const* const stack = player->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(parcel.split));
        if (!stack || !free)
            return {};
        player->SplitItem(stack->GetPos(), *free, parcel.splitUnits);
    }
    return {};
}

// "<key><number>" of a word that starts with the key
std::optional<uint32> NumberAfter(std::string_view word, std::string_view key)
{
    return word.starts_with(key) ? Acore::StringTo<uint32>(word.substr(key.size())) : std::nullopt;
}
}  // namespace

bool TestPlayerMgr::HandleMailCommand(ChatHandler* handler, char const* args)
{
    if (!sPlayerbotAIConfig.TestPlayer.Enable)
        return Fail(handler, "The test player is disabled (Playerbots.TestPlayer.Enable = 0)");

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->SendMail(handler, rest);
}

bool TestPlayerMgr::HandleMailboxCommand(ChatHandler* handler, char const* args)
{
    if (!sPlayerbotAIConfig.TestPlayer.Enable)
        return Fail(handler, "The test player is disabled (Playerbots.TestPlayer.Enable = 0)");

    std::string rest(args ? args : "");
    Character* character = Instance().Pick(handler, rest);
    return character && character->CheckMailbox(handler, rest);
}

bool TestPlayerMgr::Character::SendMail(ChatHandler* handler, std::string const& args)
{
    constexpr uint32 STATIONERY = 41;
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    std::vector<std::string_view> const words = Acore::Tokenize(args, ' ', false);
    std::vector<Material> load;
    uint32 money = 0;
    uint32 cod = 0;
    bool read = !words.empty();
    for (std::size_t i = 1; i < words.size(); ++i)
    {
        std::string_view const word = words[i];
        std::size_t const colon = word.find(':');
        if (std::optional<uint32> const copper = NumberAfter(word, "money="))
            money = *copper;
        else if (std::optional<uint32> const charge = NumberAfter(word, "cod="))
            cod = *charge;
        else if (word.starts_with("item=") && colon != std::string_view::npos)
        {
            uint32 const entry = NumberAfter(word.substr(0, colon), "item=").value_or(0);
            uint32 const units = Acore::StringTo<uint32>(word.substr(colon + 1)).value_or(0);
            read = read && entry && units;
            load.push_back({entry, units});
        }
        else
            read = false;
    }
    if (!read)
        return Fail(handler,
                    "Usage: .playerbots testplayer mail [as=<test player>] <character> [item=<entry>:<units> ..] "
                    "[money=<copper>] [cod=<copper>]");

    GameObject const* box = player->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_MAILBOX, MAILBOX_SEARCH_YARDS);
    if (!box || !player->GetGameObjectIfCanInteractWith(box->GetGUID(), GAMEOBJECT_TYPE_MAILBOX))
        return Fail(handler, Acore::StringFormat("Test player {} stands at no mailbox", _name));
    std::vector<uint32> const items = StacksOf(player, load);
    if (items.empty() && !load.empty())
        return Fail(handler, Acore::StringFormat("Test player {} has not these units in its backpack", _name));

    // The client's packet; the core checks it and sends the mail before it returns
    std::string const receiver(words[0]);
    WorldPacket packet(CMSG_SEND_MAIL, 256);
    packet << box->GetGUID() << receiver << std::string("For you") << std::string();
    packet << STATIONERY << uint32(0) << static_cast<uint8>(items.size());
    uint8 slot = 0;
    for (uint32 const item : items)
        packet << slot++ << ObjectGuid::Create<HighGuid::Item>(item);
    packet << money << cod << uint64(0) << uint8(0);
    uint32 const purse = player->GetMoney();
    _session->HandleSendMail(packet);
    if (player->GetMoney() >= purse)
        return Fail(handler, Acore::StringFormat("The core did not send the mail of test player {}", _name));

    std::string const reply =
        Acore::StringFormat("Test player {} mailed {}: {} stacks, {} copper, {} on delivery, postage {}", _name,
                            receiver, items.size(), money, cod, purse - player->GetMoney() - money);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool TestPlayerMgr::Character::CheckMailbox(ChatHandler* handler, std::string const& args)
{
    Player* player = OnlinePlayer();
    if (!player)
        return Fail(handler, "No test player is online");

    std::vector<std::string_view> const words = Acore::Tokenize(args, ' ', false);
    Player const* bot = words.empty() ? nullptr : ObjectAccessor::FindPlayerByName(std::string(words[0]));
    if (!bot)
        return Fail(handler,
                    "Usage: .playerbots testplayer mailbox [as=<test player>] <bot> [mails=N] [returned=N] "
                    "[money=N] [cod=N] [<entry>=N ..]");

    // By word. A returned mail's sender is the one that sent it back
    std::map<std::string, uint32> found = {{"mails", 0}, {"returned", 0}, {"money", 0}, {"cod", 0}};
    for (Mail const* mail : player->GetMails())
    {
        if (mail->state == MAIL_STATE_DELETED || mail->messageType != MAIL_NORMAL ||
            mail->sender != bot->GetGUID().GetCounter())
            continue;
        ++found["mails"];
        found["returned"] += (mail->checked & MAIL_CHECK_MASK_RETURNED) != 0;
        found["money"] += mail->money;
        found["cod"] += mail->COD;
        for (MailItemInfo const& info : mail->items)
            if (Item const* item = player->GetMItem(info.item_guid))
                found[std::to_string(item->GetEntry())] += item->GetCount();
    }

    std::string missing;
    for (std::size_t i = 1; i < words.size(); ++i)
    {
        std::size_t const sign = words[i].find('=');
        std::optional<uint32> const wanted =
            sign == std::string_view::npos ? std::nullopt : Acore::StringTo<uint32>(words[i].substr(sign + 1));
        if (!wanted)
            return Fail(handler, Acore::StringFormat("testplayer mailbox: cannot read {}", words[i]));
        std::string const key(words[i].substr(0, sign));
        if (found[key] != *wanted)
            missing += Acore::StringFormat(" wants {}", words[i]);
    }
    std::string holds;
    for (auto const& [key, value] : found)
        holds += Acore::StringFormat(" {}={}", key, value);
    std::string const reply = Acore::StringFormat("FIXTURE check {}: {}, mailbox of {}:{}{}", bot->GetName(),
                                                  missing.empty() ? "ok" : "gap", _name, holds, missing);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}
