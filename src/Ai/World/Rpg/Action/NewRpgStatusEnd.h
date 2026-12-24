/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGSTATUSEND_H
#define PLAYERBOTS_NEWRPGSTATUSEND_H

#include <optional>
#include <string>
#include <vector>

#include "NewRpgInfo.h"
#include "StatusEndRules.h"
#include "WorldLogFormat.h"

class PlayerbotAI;

// The status core (consolidation CS14, R6): an RPG status ends and starts through these calls only, on the bot's map
// thread. An end runs the status's own clean-up where StatusEnd::CleansUp says so (errands and trips have one), tells
// the planner, replaces the status and writes the one Status row with the end's word. O(1), no lock, no database
// access, no allocation of its own.
namespace RpgStatus
{
// Ends the bot's status as `outcome`: its clean-up, idle, one Status row (note.word, else the outcome's word)
void End(PlayerbotAI* botAI, StatusEnd::Outcome outcome, StatusEnd::Note note = {});
// Starts `next`; a running status ends as `why` first (its clean-up, the planner's note); one Status row with `word`
void Start(PlayerbotAI* botAI, NewRpgInfo::RpgData next, char const* word,
           StatusEnd::Outcome why = StatusEnd::Outcome::Interrupted, StatusEnd::Note note = {});
// PlayerbotAI::Reset: the RPG state starts over (a far teleport keeps a trip, StatusEnd::ResetOf); its route request
// ids and a test's constraints stay. One Status row, teleport or reset
void Reset(PlayerbotAI* botAI, bool farTeleport);

// A status's trip to dest (GoTo, WT64b): begun in the travel block with the bot's status as its holder and a world log
// id; the route follower steps it. False: a trip is held already
bool BeginTrip(PlayerbotAI* botAI, WorldPosition const& dest);
// The follow code's holder (pathing PA170): no status. It begins its trip to the master's spot itself
// (NewRpgInternal::FollowFarStep), steps it and ends it; a status's trip replaces it (BeginTrip)
inline constexpr uint32 FOLLOW_HOLDER = StatusEnd::STATUS_COUNT;
bool BeginFollowTrip(PlayerbotAI* botAI, WorldPosition const& dest);
// A ghost's trip (pathing-instances PI8): walks, lifts and area triggers only (TravelRoute::Snapshot::AsGhost). For a
// released bot's own caller: it begins the trip, the dead engine steps it (DeadStrategy, "ghost trip held"), and the
// caller reads the end once (TakeGhostTripEnd): arrived, a typed failure, or Interrupted with `revived` or `status`. No
// trip and no end left: a reset dropped it. A trip the bot held as it died ends (`abort:ghost`). False: no ghost, a
// ghost trip is held already, or a live entry refuses a start here
inline constexpr uint32 GHOST_HOLDER = StatusEnd::GHOST_HOLDER;
static_assert(GHOST_HOLDER != FOLLOW_HOLDER, "two holders past the last status");
bool BeginGhostTrip(PlayerbotAI* botAI, WorldPosition const& dest);
// The bot lives again: its ghost's trip, if one is held, ends (`abort:revived`)
void GhostRevived(PlayerbotAI* botAI);
// The held trip ended by itself (the follower's arrival or failure). Travel's status ends with it (End); any other
// holder's status goes on: the trip's end rows are written and its end waits for the holder (TakeTripEnd)
void TripEnded(PlayerbotAI* botAI, StatusEnd::Outcome outcome, StatusEnd::Note note = {});
// What the trip's start row says of its first stop (PW10): its area, and for an errand trip the stop's creature (the
// one that takes a quest, else its vendor, else its trainer) and the quest handed in there. The watch words them
// ("Going to {who} in {place} to hand in {quest}"); old readers ignore the alternatives
WorldLogFormat::Alternatives StartStop(PlayerbotAI* botAI, WorldPosition const& dest, uint32 legs);
// A trip's goal word (its start row's reason): inn, order for travel's own status, else the status that holds it
char const* TripGoal(PlayerbotAI* botAI, bool inn);
// The unread end of the trip the bot's status held, once: its outcome and bare cause word (arrived, no_route, ...)
std::optional<StatusEnd::TripEnd> TakeTripEnd(PlayerbotAI* botAI);
// True once where that end is `way_blocked` (a quest order's walk by trip found no way round); any other end stays
bool TakeTripBlocked(PlayerbotAI* botAI);
// The unread end of the follow code's trip, once (pathing PA170b: a trip whose route was not found begins the wait)
std::optional<StatusEnd::TripEnd> TakeFollowTripEnd(PlayerbotAI* botAI);
// The unread end of the ghost's trip, once
std::optional<StatusEnd::TripEnd> TakeGhostTripEnd(PlayerbotAI* botAI);

// The data of the two statuses with a rule of their own; the core begins a travel status's held trip to dest
// (BotTravel::Trip) with its start and world log id
NewRpgInfo::Travel TripTo(WorldPosition dest, std::string place = {});
NewRpgInfo::Errands ErrandTrip(std::vector<NewRpgInfo::ErrandStop> stops, uint32 money);
}  // namespace RpgStatus

#endif
