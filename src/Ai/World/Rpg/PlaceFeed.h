/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLACEFEED_H
#define _PLAYERBOT_PLACEFEED_H

#include <string>
#include <vector>

#include "Define.h"
#include "PlaceMemoryState.h"

class ChatHandler;
class Player;
class PlayerbotAI;
struct Mail;

// A greedy bot's memory of the places that paid, live (economy EC36b, DECISIONS EC.24, AH.28; the rules in
// PlaceMemoryRules.h). The store holds it (playerbots_bot_places, BotRowStore): any thread reads it, the world thread
// changes it, so a session's end and a sale are queued there. Each call for a bot costs O(1), or a look through its
// few waiting lots. The calls belong to the bot's own update unless they say otherwise
namespace PlaceFeed
{
// Startup, world thread: one query for every row, before any bot logs in; registers the forget
void Load();

// What the planner's job reads; empty for a bot without greed. stalledZones: the book's (Planner::DangerZones)
GatherPlaces::View ViewOf(Player* bot, PlayerbotAI* botAI, std::vector<uint32> stalledZones);

// A gather status begins at the place: its visit, not kept for a bot without greed, and its row
GatherPlaces::Visit Begin(Player* bot, GatherPlaces::Key const& key);

// The bot came to the first stop of its lap: the place's minutes count from here
void NoteArrival(PlayerbotAI* botAI);

// Whether an item the bot loots now is part of a haul
bool Tallies(Player* bot);
// The looted units wait for their sale; a grey item sold as it was looted (mod-junk-to-gold) counts as money at once
void NoteLoot(Player* bot, uint32 item, uint32 units);
void NoteCoins(PlayerbotAI* botAI, uint32 copper);

// The gather status ended: its minutes and its haul go to the place
void End(Player* bot, GatherPlaces::Visit const& visit);

// Goods left the bot: sold to a vendor, sold at auction as the mail's money is taken, or used and banked (copper 0)
void NoteSale(Player* bot, uint32 item, uint32 units, uint32 copper);
void NoteAuctionSale(Player* bot, Mail const* mail);

// World thread: the row of the stored memory a login finds; a gathering cut by the logout ends
void OnLogin(Player* bot);
void OnLogout(Player* bot, PlayerbotAI* botAI);

// World thread: `playerbots professions places <bot>`, its memory; `.. set <zone> <way> <creature> <minutes> <copper>`,
// `.. haul <zone> <way> <creature> <minutes> <item> <units>` and `.. clear` (a game master's test fixtures)
bool HandlePlacesCommand(ChatHandler* handler, std::vector<std::string> const& args);
}  // namespace PlaceFeed

#endif
