/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEGROUPTOPIC_H
#define PLAYERBOTS_BRIDGEGROUPTOPIC_H

// Groups-2 GR20 (GR.13): the `group` topic and the group's open state keys (BridgeBotState.h), Player-free.
// BridgeBotState.cpp reads the bot's group, the purpose it serves (GroupPurposeMgr), a company's aim and the bot's
// wish (CompanyWishes::Board) on the world thread into a GroupInput; this header words it. The topic is not the wire's
// state key `group` ({size, leads, follows}): a topic is a read by name, a state key a field of every request.
// tests/bridge-bot-topics-selftest.cpp checks it.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "BridgeBotState.h"
#include "BridgeTexts.h"

namespace PlayerbotBridge::Topics
{
// The row kinds (BotStateItem::code) of the group topic
enum class GroupRow : std::uint8_t
{
    None,       // no group: before any other row
    Member,     // name, value = level, extra = class id; the text its class, role, a player, the leader
    Purpose,    // name = the purpose's kind word (GroupPurposeRules::KindWord)
    Aim,        // a company's aim: name = questing or the elite quest's title, value = its quest id (0: questing)
    Wish,       // the bot's own wish: name = its kind word; the text its reason and state
    Suggestion  // the same for a wish that is the group's choice (CompanyRules::WishClass::GroupChoice)
};

inline char const* RowWord(GroupRow row)
{
    namespace L = BridgeTexts::Lookups;
    switch (row)
    {
        case GroupRow::None:
            return L::ROW_GROUP_NONE;
        case GroupRow::Member:
            return L::ROW_GROUP_MEMBER;
        case GroupRow::Purpose:
            return L::ROW_GROUP_PURPOSE;
        case GroupRow::Aim:
            return L::ROW_GROUP_AIM;
        case GroupRow::Wish:
            return L::ROW_GROUP_WISH;
        case GroupRow::Suggestion:
            return L::ROW_GROUP_SUGGESTION;
    }
    return "";
}

// The most entries: five members (a party; a raid's first five in group order), the purpose, the aim and the wish
constexpr std::size_t GROUP_SHOWN = 8;
constexpr std::size_t GROUP_MEMBERS_SHOWN = GROUP_SHOWN - 3;

struct GroupMember
{
    std::string name;
    std::uint8_t cls{0};
    std::uint32_t level{0};
    char const* role{""};  // BridgeTexts::Lookups::GROUP_ROLE_*
    bool leader{false};
    bool person{false};  // a player, not a bot
    bool self{false};    // the bot itself
};

struct GroupInput
{
    bool grouped{false};
    std::vector<GroupMember> members;  // in group order
    std::string purpose;               // the purpose the bot serves, its kind word; empty: none
    std::string aim;                   // a company's aim: questing or the elite quest's title; empty: none
    std::uint32_t aimQuest{0};
    std::string wishKind;    // the bot's wish (CompanyRules::WishKindWord); empty: none
    std::string wishReason;  // the reason of the option behind it; may be empty
    std::string wishState;   // CompanyRules::WishStateWord
    bool suggestion{false};  // the wish is the group's choice
    std::string invitedTo;   // the leader of the group the bot holds an open invitation to; empty: none
};

// A word list as plain words: underscores as spaces, no digits, single spaces ("repair 3" -> "repair")
inline std::string Spoken(std::string_view text)
{
    std::string out;
    for (char const c : text)
    {
        char const shown = c == '_' ? ' ' : c;
        if (shown >= '0' && shown <= '9')
            continue;
        if (shown == ' ' && (out.empty() || out.back() == ' '))
            continue;
        out += shown;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
        out.pop_back();
    return out;
}

inline char const* GroupClassName(std::uint8_t cls)
{
    return cls < std::size(BridgeTexts::Facts::CLASS_WORDS) ? BridgeTexts::Facts::CLASS_WORDS[cls] : "";
}

inline void GroupItems(GroupInput const& in, std::vector<BotStateItem>& items)
{
    namespace L = BridgeTexts::Lookups;
    items.clear();
    auto const add =
        [&items](GroupRow row, std::string name, std::uint32_t value, std::uint32_t extra, std::string text)
    {
        BotStateItem item;
        item.name = std::move(name);
        item.value = value;
        item.extra = extra;
        item.code = static_cast<std::uint8_t>(row);
        item.text = std::move(text);
        item.word = RowWord(row);
        items.push_back(std::move(item));
    };
    if (!in.grouped)
        add(GroupRow::None, L::ROW_GROUP_NONE, 0, 0, L::GROUP_NONE);
    std::size_t shown = 0;
    for (GroupMember const& member : in.members)
    {
        if (!in.grouped || shown++ == GROUP_MEMBERS_SHOWN)
            break;
        std::string text = member.name;
        if (member.self)
            text += L::GROUP_ME;
        text += L::GROUP_OPEN;
        text += GroupClassName(member.cls);
        if (*member.role)
        {
            text += L::GROUP_AND;
            text += member.role;
        }
        if (member.person)
            text += L::GROUP_PERSON;
        if (member.leader)
            text += L::GROUP_LEADS;
        text += '.';
        add(GroupRow::Member, member.name, member.level, member.cls, std::move(text));
    }
    if (!in.purpose.empty())
        add(GroupRow::Purpose, in.purpose, 0, 0, std::string(L::GROUP_PURPOSE) + Spoken(in.purpose) + '.');
    if (!in.aim.empty())
        add(GroupRow::Aim, in.aim, in.aimQuest, 0, std::string(L::GROUP_AIM) + in.aim + '.');
    if (!in.wishKind.empty())
    {
        std::string text = in.suggestion ? L::GROUP_SUGGEST : L::GROUP_WISH;
        text += Spoken(in.wishKind);
        if (std::string const reason = Spoken(in.wishReason); !reason.empty())
            text += std::string(L::GROUP_REASON_OPEN) + reason + L::GROUP_REASON_CLOSE;
        text += std::string(L::GROUP_AND) + Spoken(in.wishState) + '.';
        add(in.suggestion ? GroupRow::Suggestion : GroupRow::Wish, in.wishKind, 0, 0, std::move(text));
    }
}

// The open state keys of every request (BotStateFacts::open): purpose, aim, wish, wish_state and invited_to, each
// while it has a value
inline std::vector<StateKey> GroupKeys(GroupInput const& in)
{
    std::vector<StateKey> keys;
    if (!in.purpose.empty())
        keys.push_back({"purpose", in.purpose});
    if (!in.aim.empty())
        keys.push_back({"aim", in.aim});
    if (!in.wishKind.empty())
    {
        keys.push_back({"wish", in.wishKind});
        keys.push_back({"wish_state", in.wishState});
    }
    if (!in.invitedTo.empty())
        keys.push_back({"invited_to", in.invitedTo});
    return keys;
}
}  // namespace PlayerbotBridge::Topics

#endif
