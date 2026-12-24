/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBANKFACTS_H
#define _PLAYERBOT_GUILDBANKFACTS_H

#include <functional>
#include <map>
#include <vector>

#include "Define.h"
#include "GuildBankRules.h"

class Guild;
class Player;
class PlayerbotAI;
struct ItemTemplate;

// What the guild bank's rules (GuildBankRules.h) are asked about a bot, read from the game: for its visit
// (GuildBankVisit.cpp) and the report (GuildBankReport.cpp). On the thread that updates the bot: its map's inside its
// AI update, or the world thread between the map updates
namespace GuildBankFacts
{
struct Member
{
    Player* bot = nullptr;
    PlayerbotAI* botAI = nullptr;
    std::map<uint32, uint32> wanted{};  // units the need rules ask for now, by entry
    std::function<uint32(ItemTemplate const*)> bagWorth{};
};

// A guildmate, online or not: whether it could use an item
struct Mate
{
    uint32 guid = 0;
    uint32 level = 1;
    uint8 cls = 0;
    uint32 raceMask = 0;
};

Member MemberOf(PlayerbotAI* botAI);
Mate MateOf(Player* player);
// By the guild's own list and the character cache; no player object is read
std::vector<Mate> MatesOf(Guild const& guild);
// A rank the core does not make by itself counts as the last
GuildBankRules::Rank RankOf(Player const* bot);

// The items in the bags with a stack marked for sale, each with every stack of it (BagStack::id: its low guid)
std::vector<GuildBankRules::OwnedItem> ItemsOf(Member const& member, std::vector<Mate> const& guild);
// What the bot would take of an item that lies in the bank
GuildBankRules::Want WantOf(Member const& member, ItemTemplate const* proto);
}  // namespace GuildBankFacts

#endif
