/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PULLASK_H
#define _PLAYERBOT_PULLASK_H

#include <cstdint>
#include <memory>

#include "CombatTallyState.h"
#include "PullActRules.h"
#include "PullBudgetRules.h"
#include "TakeRules.h"

class Player;
class PlayerbotAI;

// The game side of a pull's plan (awareness-supervised INTERFACE.md §5, AV.53): the calls of PullRules::Find for one
// bot, under the budget of PullBudgetRules.h. All on the bot's map thread
namespace Steering
{
struct Store;

// What kept a melee bot at its place from its shot
enum class ShotHeld : std::uint8_t
{
    None,
    Weapon,  // nothing to shoot with, or the creature is gone
    Moves,
    Casts,
    Refused,  // the check before the cast
    Failed,   // the cast itself
    Attacks   // it has the creature as its victim already
};

// The pull's side of a store (Store::pull): made at the first call, freed with its floor 10 s after the last one
struct PullStore
{
    PullBudgetRules::Budget budget;
    std::shared_ptr<WayRoundRules::Floor> floor;  // the walk's while that has one
    WayRoundRules::Spot begunAt;                  // where the bot stood at the open plan's first call
    PullRules::Plan plan;                         // the last one found, with its way, and of whom and when
    std::uint64_t planId = 0;
    std::uint32_t planMs = 0;
    PullActRules::State act;             // the pull that is carried out
    std::uint32_t shotMs = 0;            // when a melee bot shot at its creature last, 0: never
    std::uint8_t shots = 0;              // its shots in this pull
    ShotHeld shotHeld = ShotHeld::None;  // what held the last try to shoot back, and since when (`target pull_end`)
    std::uint32_t shotHeldMs = 0;
    CombatTally::CastRefusal shotRefusal = CombatTally::CastRefusal::None;  // of the last refused shot
};

// Adds the pull to a judgement that left the creature as `many`: found, still asked for (Unknown, `asks`), or none.
// mayCall: a call may be made for it now
void AnswerPull(PlayerbotAI* botAI, std::uint64_t target, AwarenessRules::TargetAnswer& answer, bool mayCall);
// The walk asked its way in this update: no call is made in it
void NoteWayAsked(Store& store);
// The creature whose plan is begun and not answered, for which the bot stands; 0: none
std::uint64_t StandsForPull(PlayerbotAI const* botAI);
// The pull that is carried out (PullActRules.h), under the walk source: Steering.cpp gives the entries. BeginAct:
// false when the creature has no plan that holds now
bool PullRuns(Store const& store);
bool BeginAct(PlayerbotAI* botAI, Player* bot, Store& store, std::uint64_t target);
PullActRules::Result StepAct(PlayerbotAI* botAI, Player* bot, Store& store);
// The creature is shot by a bot that fights hand to hand (AW.35): one shot, and it waits for the creature. True: the
// pull that is carried out is such a one
bool ShootsToDraw(PlayerbotAI* botAI, Player* bot, Store& store);
// The combat engine took the fight over: Fight when the creature comes for the bot alone, whose way back is the fight's
// from now on, to the plan's stand point; else Joined. The pull is over. None: the bot attacks and has not struck yet
PullActRules::End HandOverAct(Player* bot, Store& store, PullRules::Plan& plan, std::uint64_t& creature);
// At each update of the layer: the open plan's next call. False: nothing is kept any more
bool StepPull(PlayerbotAI* botAI, Player* bot, Store& store);

// The bot's store with its near picture at most half a second old; nullptr: it has just changed its map (Steering.cpp)
Store* StoreForPull(PlayerbotAI* botAI, Player* bot);
}  // namespace Steering

#endif
