/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPFLAG_H
#define _PLAYERBOT_PVPFLAG_H

#include <cstdint>
#include <string_view>

#include "PvpFlagRules.h"

class ChatHandler;
class Player;
class PlayerbotAI;

// The one owner of a persistent bot's PvP flag (WP58, rules in PvpFlagRules.h). A part that wants the flag up gives a
// reason; no other code sets a persistent bot's flag. The owner uses the client's own request, so the core's five
// minutes run on the way down. Call Raise, Drop and Reasons on the bot's map thread, or on the world thread between map
// updates (a command)
namespace WorldPvp
{
// Gives the reason; the wish goes up at the bot's next update. False when nothing is raised: Playerbots.WorldPvp.Enable
// is off, or the bot is not persistent. Cheap to call again while the reason holds
bool Raise(PlayerbotAI* botAI, FlagReason reason);
// Takes the reason back. After the last one the wish goes once no enemy player is near
void Drop(PlayerbotAI* botAI, FlagReason reason);
// The reasons that hold now, a set of FlagReason bits (HasReason)
uint8_t Reasons(PlayerbotAI const* botAI);

// Playerbots.WorldPvp.Enable. Off: no reason raises a flag, and a fight needs no choice of the bot
bool Enabled();
// The bot's map thread: an alive enemy player the bot sees within the picture's yards, flagged or not. From a fresh
// picture that holds everyone, else by a search
bool EnemyPlayerNear(PlayerbotAI* botAI, Player* bot);

// PlayerbotAI::UpdateAI, every bot tick: a few compares for a bot with nothing to do. The bot's choice first
// (WorldPvp.h, NoteChoice)
void UpdateFlag(PlayerbotAI* botAI, Player* bot, uint32_t nowMs);
// RandomPlayerbotMgr's login and refresh: the flag from the realm type, for the bots this owner does not keep.
// With the switch off a persistent bot loses the wish it saved while it was on (RealmTakesWish)
void SetRealmFlag(Player* bot);
// `playerbots fight flag <bot> [test|willing on|off] | clear | expire` (world thread, between map updates): `willing`
// is the bot's own choice as a test sets it; the rules take it back as any other (DropsWilling). clear: a test begins
// without a flag, its reasons, the wish and the core's timer gone at once, whoever stands near. expire: the core's
// timer, which runs once the wish is down, is at its end; refused while it does not run
bool HandleFlagCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
}  // namespace WorldPvp

#endif
