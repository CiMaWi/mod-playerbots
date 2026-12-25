/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERPERSON_H
#define _PLAYERBOT_GUILDORDERPERSON_H

#include <vector>

#include "Define.h"
#include "GuildOrderRules.h"

class ChatHandler;
class Player;

// A person's order from a bot of its guild (guilds WGU6g): the bot makes the item from materials the person mails it,
// or gathers it on its own way. World thread
namespace Guilds
{
struct PersonOrder
{
    // Ask::Ask, or why not. NotMailable: the item is bound to who makes it. Nobody: the bot neither makes nor gathers
    // it. NoMaterials: they cannot be mailed, or not in one mail
    GuildOrderRules::Ask answer = GuildOrderRules::Ask::Nobody;
    GuildOrderRules::Order order;
};

// The order as the bot would take it. A craft makes whole casts, so `order.units` may be more than `units`, or fewer
// where one mail does not hold the materials. The guild and the open orders are not judged
PersonOrder PersonOrderOf(Player* bot, uint32 person, uint32 item, uint32 units);
// Asks the bot for it: with Ask::Ask the order stands. Else also the guild book's own refusals (GuildBook::AskOrder)
PersonOrder AskForPerson(Player* bot, uint32 person, uint32 item, uint32 units);

// What the bot tells a person of its order: a starter for a reader, else a whisper; a person that is not online hears
// nothing. `detail` is a DETAIL_SENTENCES row's (guild_order_short, _sent or _back), `missing` the short mail's
void TellNotice(uint32 bot, uint32 person, char const* detail, std::vector<GuildOrderRules::Material> const& missing);

// Fixture: playerbots guild order person <bot> <person> <item> [units=N]|cancel: the person's order, or the end of its
// open ones with the bot; answers `FIXTURE order <bot>: ok, ..|gap, <why>`
bool HandleOrderPersonCommand(ChatHandler* handler, char const* args);
}  // namespace Guilds

#endif
