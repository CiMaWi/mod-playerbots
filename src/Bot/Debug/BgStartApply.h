/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BGSTARTAPPLY_H
#define _PLAYERBOT_BGSTARTAPPLY_H

#include <array>
#include <string>
#include <vector>

#include "BgStartState.h"
#include "ObjectGuid.h"

class Battleground;

// Puts a running battleground of the pvptest harness into a set state (BgStartState.h). World thread, between the map
// updates: first the bots are sent to their places, and once they stand there the match itself is set.
namespace BgStart
{
using Rosters = std::array<std::vector<ObjectGuid>, SIDE_COUNT>;

// <LogsDir>/pvptest/states/<name>.txt; false with the reason in error
bool Load(std::string const& name, State& state, std::string& error);

void SendBots(State const& state, Rosters const& rosters);
bool HaveLanded(State const& state, Rosters const& rosters);
// Isle of Conquest closes its gates a while after the start, and breaks none before that
bool CanBeSet(State const& state, Battleground* bg);
// Clock, score, nodes and flags
void SetMatch(State const& state, Rosters const& rosters, Battleground* bg);
// Whether nothing of the state is still on its way: a taken place turns with the match's own next update
bool HasSettled(State const& state, Battleground* bg);
// Once it has settled, when the graveyards have their holders: the ghosts, then the reinforcements (a tower that burns
// takes its share of them)
void Finish(State const& state, Rosters const& rosters, Battleground* bg);
// What the match shows, as a JSON object: left (ms, null without a clock), score, nodes, carriers
std::string Describe(Battleground* bg);
}  // namespace BgStart

#endif
