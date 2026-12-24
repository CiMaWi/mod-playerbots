/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTHREAT_H
#define _PLAYERBOT_PVPTHREAT_H

#include <array>
#include <cstddef>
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

// WP67a: the threats near the bot now, the nearest first
struct NearThreat
{
    Player* player = nullptr;
    float yards = 0.0f;
};
struct NearThreats
{
    std::array<NearThreat, THREATS_NEAR_MAX> each{};
    std::size_t count = 0;
    // What each of them is: whether it may attack the bot now
    Threat threat = Threat::None;
};
// The one question "is somebody near whom the bot keeps away from", for a walk and for a bot that stands (it rests,
// works, waits): nothing else makes a picture because of a player. The threats within THREAT_LOOK_YARDS (NearBy), from
// the picture while it is fresh. Else one search per THREAT_SEARCH_MS for a flagged enemy, and a new picture only when
// it finds one, so at most one per AwarenessRules::FRESH_OUTSIDE_MS. No look for ThreatOf's hold leaves no threat. None
// with the switch off, for a dead bot, in a flight, and in a fight with players from its pick on (InOwnFight). The
// pointers are for this tick
NearThreats LookForThreats(PlayerbotAI* botAI);

// Whether a player can be a threat to this bot at all (ThreatsApply): the switch, the open world, no person's company,
// no neutral town
bool KeepsAway(PlayerbotAI* botAI);
// Whether the bot picks its places itself: the switch, no person's company. Asked of ground it gave up (WP68), which
// stays given up wherever the bot is now, also in a neutral town or an instance, where KeepsAway is false
bool PicksItsPlaces(PlayerbotAI* botAI);

// The picture's fill, per player: one of the other faction whose PvP flag is up, neither of the two on a flight path or
// in a sanctuary, and the player in no zone where bots start no fight (a neutral town)
bool ShowsEnemyFlag(Player const* bot, Player* player);
// The picture's fill, after the last unit: the threats' reach and height band, and the PvpThreat rows. A walk over the
// units without a flagged enemy player and without a threat of the picture before. A ghost's picture has them too: it
// rises outside every reach (WP61), and their height is measured from its corpse
void MarkThreats(PlayerbotAI* botAI, Player* bot, AwarenessRules::Picture& picture, uint32_t nowMs);

// `playerbots fight threats <bot> [expect=<player>:<none|near|attackable>[:<why>],..]` (world thread, between map
// updates): every enemy player of the bot's picture with the answer and its reasons
bool HandleThreatsCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
}  // namespace WorldPvp

#endif
