/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERWISH_H
#define _PLAYERBOT_GUILDORDERWISH_H

#include <functional>
#include <string>
#include <vector>

#include "AuctionLineTypes.h"
#include "Define.h"
#include "GuildOrderAsk.h"

class ChatHandler;
class PlayerbotAI;
struct ItemTemplate;

// The asker's part of a guild order (rules GuildOrderAsk.h): its buy list becomes orders, and an open order's materials
// become buy lines. On the bot's own thread, or the world thread between the map updates
namespace Guilds
{
// What a new item of the kind lets the core mail (WorldSession::HandleSendMail)
bool Mailable(ItemTemplate const* proto);
// One line, for the commands
std::string DescribeOrder(GuildOrderRules::Order const& order);

// What of the lines a guildmate may make, weighed. `purse`: copper the bot may spend on the market
GuildOrderRules::Wish WishOf(PlayerbotAI* botAI, std::vector<AuctionRules::BuyLine> const& lines, uint64 purse);
// At the errand check: the wish goes to the guild book, which asks for at most one order. Nothing for a bot that is in
// no bot guild or has all the orders it may
void LookForOrder(PlayerbotAI* botAI, std::vector<AuctionRules::BuyLine> const& lines, uint64 purse);
// The buy list of a bot with open orders: an ordered item is not bought as well, and the materials it lacks are, as
// long as it still wants the item. `held(entry)`: its units in bags, bank and mail; `vendor(entry)`: a unit's price at
// a vendor that stocks it, 0: none
void AddOrderLines(PlayerbotAI* botAI, std::vector<AuctionRules::BuyLine>& lines,
                   std::function<uint32(uint32)> const& held, std::function<uint32(uint32)> const& vendor);

// Fixture: playerbots guild order ask <bot> <item> [units=N]: the order as if the bot wanted the item at any price. The
// rest is judged as always; answers `FIXTURE order <bot>: ok, ..|gap, <why>`
bool HandleOrderAskCommand(ChatHandler* handler, char const* args);
// playerbots guild order list <bot>: its open orders, asked and to make
bool HandleOrderListCommand(ChatHandler* handler, char const* args);
// .playerbots guild order age <bot> <hours>: a fixture; its open orders have lasted so much longer
bool HandleOrderAgeCommand(ChatHandler* handler, char const* args);
}  // namespace Guilds

#endif
