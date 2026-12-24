/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PULLASK_H
#define _PLAYERBOT_PULLASK_H

#include <cstdint>
#include <memory>

#include "PullBudgetRules.h"
#include "TakeRules.h"

class Player;
class PlayerbotAI;

// The game side of a pull's plan (awareness-supervised INTERFACE.md §5, AV.53): the calls of PullRules::Find for one
// bot, under the budget of PullBudgetRules.h. All on the bot's map thread
namespace Steering
{
struct Store;

// The pull's side of a store (Store::pull): made at the first call, freed with its floor 10 s after the last one
struct PullStore
{
    PullBudgetRules::Budget budget;
    std::shared_ptr<WayRoundRules::Floor> floor;  // the walk's while that has one
    WayRoundRules::Spot begunAt;                  // where the bot stood at the open plan's first call
};

// Adds the pull to a judgement that left the creature as `many`: found, still asked for (Unknown, `asks`), or none.
// mayCall: a call may be made for it now
void AnswerPull(PlayerbotAI* botAI, std::uint64_t target, AwarenessRules::TargetAnswer& answer, bool mayCall);
// The walk asked its way in this update: no call is made in it
void NoteWayAsked(Store& store);
// The creature whose plan is begun and not answered, for which the bot stands; 0: none
std::uint64_t StandsForPull(PlayerbotAI const* botAI);
// At each update of the layer: the open plan's next call. False: nothing is kept any more
bool StepPull(PlayerbotAI* botAI, Player* bot, Store& store);

// The bot's store with its near picture at most half a second old; nullptr: it has just changed its map (Steering.cpp)
Store* StoreForPull(PlayerbotAI* botAI, Player* bot);
}  // namespace Steering

#endif
