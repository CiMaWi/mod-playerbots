/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPCOVER_H
#define _PLAYERBOT_PVPCOVER_H

#include <cstdint>
#include <optional>

#include "PvpCoverRules.h"

class Player;
class PlayerbotAI;
class WorldObject;

// Work in a threat's reach (world PvP WP67b, rules in PvpCoverRules.h): the one question of every pick of a creature, a
// node, an object or a fishing place, "does a player the bot keeps away from cover it?". A pick that found others
// leaves the covered ones out; one that found nothing else waits, and after the walk's patience
// (Steering::HeldByThreat) it takes them. What fights the bot already is never asked about. Call these on the bot's map
// thread
namespace WorldPvp
{
struct NearThreats;  // PvpThreat.h

// The threats near the bot now (LookForThreats, its cost); no count without one. For one pick, not for the next tick
Cover LookForCover(PlayerbotAI* botAI);
// `kept`: the bot goes there already. False for a creature in a fight with the bot
bool Covers(Cover const& cover, Player const* bot, WorldObject const* target, bool kept = false);

// A pick found open ones, covered ones, or both. `cameFor`: the bot is where it does this work, so a wait counts
// against its patience and its clock runs (CoveredForMs). Writes `decision target left covered`, or `wait covered` when
// a wait begins
CoverAct PickUnderCover(PlayerbotAI* botAI, CoverWork work, bool open, bool covered, bool cameFor);

// Whether the bot lets go the target it goes to: a threat covers it and the bot does not go past the threats. At most
// once per COVER_LET_GO_MS, and never one it stands at
bool LetsGoCovered(PlayerbotAI* botAI, WorldObject const* target);

// A walk of the bot has its own end in a threat's reach
void NoteEndCovered(PlayerbotAI* botAI);

// A service (a visit's or an errand's stop, an inn, a flight master, a quest's giver, ender or talk) is not a pick: a
// bot whose flag is down goes to the one it came for beside a threat, for nobody may attack it. So the walk's threats
// lose those that cover it. For a bot whose flag is up it is closed until the threat leaves or the walk's patience ends
void OpenService(PlayerbotAI* botAI, NearThreats& threats);
// Whether a giver seen on the way is closed to the bot: its flag is up, a threat covers the giver and it is not the
// service the bot came for
bool ClosedByThreat(PlayerbotAI* botAI, Cover const& cover, WorldObject const* giver);

// For how long threats have covered all the bot came for (WP68); 0: they do not. `place`: it is the place the bot goes
// to, not what a pick looks for around it
struct CoveredWork
{
    std::uint32_t ms = 0;
    std::optional<CoverPoint> place;
};
CoveredWork WorkUnderCover(PlayerbotAI* botAI);

// Whether the bot is near the contested point its outdoor PvP visit goes to and wants to hold (NoteObjective): it came
// for the enemies there too, so a threat holds its walk up only for a moment (THREAT_PATIENCE_CONTEST_MS)
bool ContestsPlace(PlayerbotAI* botAI);
}  // namespace WorldPvp

#endif
