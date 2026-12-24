/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_EARNFEED_H
#define _PLAYERBOT_EARNFEED_H

#include "Define.h"

class Player;
class PlayerbotAI;
struct Mail;

// A bot's income record (economy EC4, EC.7; the rules in EarnRecord.h and ItemWorthRules.h AddIncome): fed by the
// money hook with the copper the bot earns, kept per bot in playerbots_bot_earning (one row, BotRowStore), read at
// login and written when a window closes and at logout. Every money change and every read of the rate by the planner
// moves the record's clock, so an hour without income closes at the next change or read.
namespace EarnFeed
{
// Startup, world thread: one query for every bot's row, before any bot logs in; registers the forget
void Load();

// The money hook (Playerbots.cpp OnPlayerMoneyChanged, before the change): the bot's map thread or the world thread
void OnMoney(Player* player, int32 amount);

// The planner reads the bot's rates (PlannerService, the bot's AI update): an hour that no money change closed closes
// here once it is an hour old, so a bot without money changes still gets its record
void OnRateRead(Player* bot);

// A queued take of a mail's money (MailPackets.cpp QueueTakeMoney): an auction sale's copper is noted, so the hook
// counts it when the take pays; the bot's AI update
void NoteTake(Player* bot, Mail const* mail);

// World thread: the stored record into the new login's measure (or the clock starts), and its decision row
void OnLogin(Player* bot, PlayerbotAI* botAI);

// World thread, before the logout's save: the record with its open window into the store
void OnLogout(Player* bot, PlayerbotAI* botAI);
}  // namespace EarnFeed

#endif
