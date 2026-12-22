/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTHREAT_H
#define _PLAYERBOT_PVPTHREAT_H

#include <cstdint>
#include <string_view>

#include "PvpThreatRules.h"

class ChatHandler;
class Player;
class PlayerbotAI;

namespace AwarenessRules
{
struct Picture;
}

// Who is a threat to a persistent bot in the open world (WP66, rules in PvpThreatRules.h). The fill of a bot's picture
// asks it for every flagged enemy player and gives a threat its reach (AwarenessRules::Seen::reachYards). With
// Playerbots.WorldPvp.Enable = 0 nobody is a threat. Call these on the bot's map thread, or on the world thread between
// map updates (a command)
namespace WorldPvp
{
// What `player` is to the bot: no threat, one near, or one that may attack it. As the bot's last picture had it, but
// none at once when its flag went, it died, or the bot entered on it or fights it. O(threats held); it takes no new
// look
Threat ThreatOf(PlayerbotAI* botAI, Player* player);

// The picture's fill, per player: one of the other faction whose PvP flag is up, neither of the two on a flight path or
// in a sanctuary
bool ShowsEnemyFlag(Player const* bot, Player* player);
// The picture's fill, after the last unit: the threats' reach and height band, and the PvpThreat rows. A walk over the
// units without a flagged enemy player and without a threat of the picture before
void MarkThreats(PlayerbotAI* botAI, Player* bot, AwarenessRules::Picture& picture, uint32_t nowMs);

// `playerbots fight threats <bot> [expect=<player>:<none|near|attackable>[:<why>],..]` (world thread, between map
// updates): every enemy player of the bot's picture with the answer and its reasons
bool HandleThreatsCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
}  // namespace WorldPvp

#endif
