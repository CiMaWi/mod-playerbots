/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_NEWRPGOUTDOORPVP_H
#define PLAYERBOTS_NEWRPGOUTDOORPVP_H

#include "NewRpgBaseAction.h"
#include "NewRpgInfo.h"
#include "ObjectiveStateRules.h"
#include "StatusEndTypes.h"

// A visit to an outdoor PvP area (outdoor-pvp-objectives WOP13b, plan section 3.4; the rules are ObjectiveRunRules.h):
// the bot walks to a point of the area with work for its side, stays inside its radius on foot and in sight until the
// point is its side's, goes on to another or ends. The bar is read only inside the radius (ObjectiveBoard)
class NewRpgOutdoorPvpAction : public NewRpgBaseAction
{
public:
    NewRpgOutdoorPvpAction(PlayerbotAI* botAI) : NewRpgBaseAction(botAI, "new rpg outdoor pvp") {}
    bool Execute(Event event) override;

    // The status update: ends a visit whose walk or time is over, also while a trip or a fight holds the bot's ticks.
    // True: it ended
    static bool EndOverdue(PlayerbotAI* botAI);
    // The status core at every end of the visit, before it is replaced: the bot's memory of the area
    static void EndVisit(PlayerbotAI* botAI, NewRpgInfo::OutdoorPvP const& data, StatusEnd::Outcome outcome,
                         char const* word);
    // The death's edge (WorldLogHooks.cpp), on the player's map thread: a death at the objective counts
    static void OnDeath(Player* player);
    // Inside a point's radius the bot stays on foot (the mount policy, CheckMountStateAction::AskMountPolicy)
    static bool KeepsOnFoot(PlayerbotAI* botAI);

private:
    // The area's state and, inside the radius, the bar: once a second
    void Look(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // The next point with work; false: none is left
    bool Choose(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
    // On foot and in sight at the point, a new spot now and then
    bool Hold(NewRpgInfo::OutdoorPvP& data, Objectives::AreaRow const& row, uint32 now);
};

#endif
