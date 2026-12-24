/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LIVE_H
#define PLAYERBOTS_LIVE_H

#include <cstdint>

#include "LiveRules.h"

class Player;
class PlayerbotAI;
class Unit;

// PvP survival (VR2): how long a unit lives in a fight with players, one figure for the bot, a member and an enemy
// (LiveRules.h holds the rule). Fights with creatures alone keep their own figures (VR.3). Each call runs on the map
// thread of the asking bot and reads only units of its map
namespace Live
{
struct Reading
{
    bool known = false;                         // false: another map, or an enemy the bot does not see
    float burstS = LiveRules::NO_LOSS_SECONDS;  // without any heal
    LiveRules::Loss loss;                       // what was measured
};

struct HealedReading : Reading
{
    float liveS = LiveRules::NO_LOSS_SECONDS;  // with the direct heals that land in time
};

// The reading of a unit, kept KEPT_MS per bot and unit. The heals under way cost a look at every healer: only who asks
// for liveS takes Of
Reading Unhealed(PlayerbotAI* botAI, Unit* unit);
HealedReading Of(PlayerbotAI* botAI, Unit* unit);

// A fight with a player's side in it: a PvP combat reference
bool FightsPlayers(Unit const* unit);

// The unit an enemy aims at as a player sees it: the target of its cast bar (a healer at his partner aims at none of
// ours), else its victim
Unit* AimedAt(Unit const* enemy);

// The unit casts a heal now
bool CastsHeal(Unit const* unit);

// A hit on a player as it was dealt (BotEvents' OnDamageTaken, the victim's map thread)
void NoteDamage(Player* victim, std::uint32_t damage, std::uint32_t absorbed, bool physical);
}  // namespace Live

#endif
