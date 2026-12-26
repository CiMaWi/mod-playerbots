/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEGUILDTOPIC_H
#define PLAYERBOTS_BRIDGEGUILDTOPIC_H

// Guilds WGU6c: the `guild` topic (BridgeBotState.h), Player-free. BridgeBotState.cpp reads the bot's guild and, for a
// guild of the book, its aim, the time the bot is in it and the standing meeting on the world thread into a GuildInput;
// this header words it. A person's guild has no aim, rank word, time or meeting here: those are the person's.
// tests/bridge-bot-topics-selftest.cpp checks it.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "BridgeBotState.h"
#include "BridgeGroupTopic.h"
#include "BridgeTexts.h"

namespace PlayerbotBridge::Topics
{
// The row kinds (BotStateItem::code) of the guild topic
enum class GuildRow : std::uint8_t
{
    None,     // no guild: the only row
    Guild,    // name = the guild's name, value = its members
    Aim,      // name = the aim word (GuildRules::AimWord)
    Rank,     // name = the rank word, value = seconds in the guild (0: not known)
    Friends,  // value = the bot's friends there; the text names the first ones
    Leader,   // name = the leader's name
    Meeting,  // name = the meeting's kind word, value = seconds until it starts (0: it runs)
    Order     // name = the item of a person's order the bot works on, value = its units
};

inline char const* RowWord(GuildRow row)
{
    namespace L = BridgeTexts::Lookups;
    switch (row)
    {
        case GuildRow::None:
            return L::ROW_GUILD_NONE;
        case GuildRow::Guild:
            return L::ROW_GUILD_GUILD;
        case GuildRow::Aim:
            return L::ROW_GUILD_AIM;
        case GuildRow::Rank:
            return L::ROW_GUILD_RANK;
        case GuildRow::Friends:
            return L::ROW_GUILD_FRIENDS;
        case GuildRow::Leader:
            return L::ROW_GUILD_LEADER;
        case GuildRow::Meeting:
            return L::ROW_GUILD_MEETING;
        case GuildRow::Order:
            return L::ROW_GUILD_ORDER;
    }
    return "";
}

// The most entries: one of each kind but None and Order, the friends named in their row, and the orders
constexpr std::size_t GUILD_ORDERS_SHOWN = 3;
constexpr std::size_t GUILD_SHOWN = 6 + GUILD_ORDERS_SHOWN;
constexpr std::size_t GUILD_FRIENDS_NAMED = 3;

// An open order of a person that the bot works on (guilds WGU6g)
struct GuildOrderLine
{
    enum class Stage : std::uint8_t
    {
        Materials,  // the person has yet to mail them
        Making,
        Gathering,
        Owing  // the bot owes a mail
    };

    std::string item;
    std::string asker;
    std::uint32_t units{0};
    Stage stage{Stage::Materials};
};

struct GuildInput
{
    std::string name;  // empty: in no guild
    bool horde{false};
    std::uint32_t members{0};
    std::string aim;                     // empty: none known
    std::string rank;                    // empty: not told
    std::optional<std::uint32_t> inFor;  // seconds in the guild
    std::vector<std::string> friends;    // the bot's friends in the guild
    std::string leader;                  // empty: not known
    bool leads{false};                   // the bot leads
    std::string meeting;                 // the standing meeting's kind word; empty: none
    std::string place;                   // where it is; may be empty
    std::uint32_t meetingIn{0};          // seconds until it starts, 0 while it runs
    std::vector<GuildOrderLine> orders;  // persons' orders the bot works on
};

constexpr std::uint32_t GUILD_DAY = 24 * 60 * 60;

// How long ago the bot joined, without a number
inline char const* GuildJoinedWords(std::uint32_t seconds)
{
    namespace L = BridgeTexts::Lookups;
    if (seconds < GUILD_DAY)
        return L::GUILD_JOINED_TODAY;
    if (seconds < 7 * GUILD_DAY)
        return L::GUILD_JOINED_DAYS;
    if (seconds < 60 * GUILD_DAY)
        return L::GUILD_JOINED_WEEKS;
    return L::GUILD_JOINED_MONTHS;
}

// When the meeting is, without a number
inline char const* GuildMeetingWords(std::uint32_t seconds)
{
    namespace L = BridgeTexts::Lookups;
    if (!seconds)
        return L::GUILD_MEETING_NOW;
    if (seconds < 60 * 60)
        return L::GUILD_MEETING_SOON;
    if (seconds < GUILD_DAY)
        return L::GUILD_MEETING_TODAY;
    return L::GUILD_MEETING_LATER;
}

inline void GuildItems(GuildInput const& in, std::vector<BotStateItem>& items)
{
    namespace L = BridgeTexts::Lookups;
    items.clear();
    auto const add = [&items](GuildRow row, std::string name, std::uint32_t value, std::string text)
    {
        BotStateItem item;
        item.name = std::move(name);
        item.value = value;
        item.code = static_cast<std::uint8_t>(row);
        item.text = std::move(text);
        item.word = RowWord(row);
        items.push_back(std::move(item));
    };
    if (in.name.empty())
    {
        add(GuildRow::None, L::ROW_GUILD_NONE, 0, L::GUILD_NONE);
        return;
    }
    add(GuildRow::Guild, in.name, in.members,
        std::string(L::GUILD_NAME) + in.name + (in.horde ? L::GUILD_HORDE : L::GUILD_ALLIANCE));
    if (!in.aim.empty())
        add(GuildRow::Aim, in.aim, 0, std::string(L::GUILD_AIM) + in.aim + '.');
    if (!in.rank.empty())
    {
        std::string text = std::string(L::GUILD_RANK) + in.rank;
        if (in.inFor)
            text += GuildJoinedWords(*in.inFor);
        add(GuildRow::Rank, in.rank, in.inFor.value_or(0), std::move(text) + '.');
    }
    if (!in.friends.empty())
    {
        std::string text = L::GUILD_FRIENDS;
        for (std::size_t i = 0; i < in.friends.size() && i < GUILD_FRIENDS_NAMED; ++i)
            text += (i ? L::GROUP_AND : "") + in.friends[i];
        if (in.friends.size() > GUILD_FRIENDS_NAMED)
            text += L::GUILD_MORE_FRIENDS;
        add(GuildRow::Friends, L::ROW_GUILD_FRIENDS, static_cast<std::uint32_t>(in.friends.size()),
            std::move(text) + '.');
    }
    if (in.leads)
        add(GuildRow::Leader, in.leader, 0, L::GUILD_I_LEAD);
    else if (!in.leader.empty())
        add(GuildRow::Leader, in.leader, 0, in.leader + L::GUILD_LEADS);
    if (!in.meeting.empty())
    {
        std::string text = std::string(L::GUILD_MEETING) + Spoken(in.meeting);
        if (!in.place.empty())
            text += L::GUILD_MEETING_AT + in.place;
        add(GuildRow::Meeting, in.meeting, in.meetingIn, std::move(text) + GuildMeetingWords(in.meetingIn) + '.');
    }
    for (std::size_t i = 0; i < in.orders.size() && i < GUILD_ORDERS_SHOWN; ++i)
    {
        using Stage = GuildOrderLine::Stage;
        GuildOrderLine const& order = in.orders[i];
        char const* const lead = order.stage == Stage::Materials   ? L::GUILD_ORDER_WAIT
                                 : order.stage == Stage::Making    ? L::GUILD_ORDER_MAKE
                                 : order.stage == Stage::Gathering ? L::GUILD_ORDER_GATHER
                                                                   : L::GUILD_ORDER_OWE;
        add(GuildRow::Order, order.item, order.units,
            std::string(lead) + order.item + L::GUILD_ORDER_FOR + order.asker + '.');
    }
}
}  // namespace PlayerbotBridge::Topics

#endif
