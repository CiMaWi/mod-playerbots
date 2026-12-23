/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_NEWRPGOUTDOORPVP_H
#define PLAYERBOTS_NEWRPGOUTDOORPVP_H

#include "NewRpgBaseAction.h"
#include "NewRpgInfo.h"
#include "ObjectiveRunRules.h"
#include "ObjectiveStateRules.h"
#include "ObjectiveTownRules.h"
#include "StatusEndTypes.h"

// A visit to an outdoor PvP area (outdoor-pvp-objectives WOP13b, plan section 3.4; the rules are ObjectiveRunRules.h):
// the bot walks to a point of the area with work for its side, stays inside its radius on foot and in sight until the
// point is its side's, goes on to another or ends. The bar is read only inside the radius (ObjectiveBoard). In a Carry
// area it fetches a load it sees and walks it to its side's depot
class NewRpgOutdoorPvpAction : public NewRpgBaseAction
{
public:
    NewRpgOutdoorPvpAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg outdoor pvp") {}
    bool Execute(Event event) override;

    // The status update: ends a visit whose walk or time is over, also while a trip or a fight holds the bot's ticks.
    // True: it ended
    static bool EndOverdue(PlayerbotAI* botAI);
    // The status core at every end of the visit, before it is replaced, and a reset that drops it: the bot's memory
    // of the area, its wish for the PvP flag
    static void EndVisit(PlayerbotAI* botAI, NewRpgInfo::OutdoorPvP const& data, StatusEnd::Outcome outcome,
                         char const* word);
    // The death's edge (WorldLogHooks.cpp), on the player's map thread: a death at the objective counts
    static void OnDeath(Player* player);
    // Inside a point's radius the bot stays on foot (the mount policy, CheckMountStateAction::AskMountPolicy)
    static bool KeepsOnFoot(PlayerbotAI* botAI);
    // The bot carries an objective's load (its aura), whatever status it is in: no mount, flight or teleport. O(1)
    static bool Carries(Player const* bot);
    // In the group of a person without the PvP flag, who would be drawn into a fight they did not choose. O(group)
    static bool WithUnflaggedPerson(Player* bot);

private:
    // The party the bot is there with has ended or fallen apart (WOP22b): the visit has ended with it
    bool PartyOver(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // To a place of the visit's, as Away; a way that failed is tried again from some steps aside, a few times, before
    // it ends the status, and `data` with it
    std::optional<bool> Way(NewRpgInfo::OutdoorPvP& data, WorldPosition const& place, float reach);
    // A visit for the area's quests goes to their giver first (WOP15). Empty: nothing to fetch, or it is done
    std::optional<bool> FetchQuests(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // The area's state and, inside the radius, the bar: once a second
    void Look(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // The next point with work; false: none is left
    bool Choose(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // On foot and in sight at the point, a new spot now and then
    bool Hold(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // One tick of a Carry area's visit (WOP17): seek, take, bring home, hand in
    bool Carry(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // What changed since the last tick: a load taken or lost, one come in sight (LookForLoad). Also run by the status
    // update, because a held trip takes the visit's own ticks: a trip that lost its sense ends here
    static void WatchCarry(PlayerbotAI* botAI, NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row,
                           uint32 now);
    // The nearest load the bot sees, once a second; it keeps the one it has. True: another one
    static bool LookForLoad(Player* bot, NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // To the next source; there, with no load in sight, it is marked as looked at
    bool Seek(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // To the load, off the mount, then its opening spell as a client casts it; a few tries
    bool Take(NewRpgInfo::OutdoorPvP& data, uint32 now);
    // Down, off the mount and out of a form, and still. True: it is not yet
    bool GetsReady();
    // The second half of a Plant area's work (WOP21): the standard from the side's scout to the graveyard. Empty: the
    // visit works the points
    std::optional<bool> PlantStandard(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // What changed about the standard since the last tick, and the step now. Also run by the status update, as
    // WatchCarry
    static Objectives::StandardVerdict WatchStandard(PlayerbotAI* botAI, NewRpgInfo::OutdoorPvP& data,
                                                     Objectives::AreaRow const& row, uint32 now);
    bool AskForStandard(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // A Town area while the town has guards, or roosts that threaten the bot's side (WOP23, WOP24): empty as
    // PlantStandard's
    std::optional<bool> WorkTown(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // As WatchStandard
    static Objectives::TownVerdict WatchTown(PlayerbotAI* botAI, NewRpgInfo::OutdoorPvP& data,
                                             Objectives::AreaRow const& row, uint32 now);
    // One bomb at the guards below the flight
    bool ThrowBomb(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    bool HandIn(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
};

#endif
