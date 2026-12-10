/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AWARENESSRETREAT_H
#define _PLAYERBOT_AWARENESSRETREAT_H

#include <string>
#include <vector>

#include "Action.h"
#include "Multiplier.h"
#include "Strategy.h"
#include "Trigger.h"

class PlayerbotAI;

// Awareness AW17 (INTERFACE.md §3.10 part 4), the retreat from creatures: "retreat" holds "fight lost" -> "retreat"
// above the rotation (ACTION_EMERGENCY + 2) and a multiplier that gives every action 0 while a flight is under way. In
// the combat and non-combat engines of every bot outside battlegrounds (a bot in combat with no target runs the
// non-combat engine). The flight's step runs outside the engine (Awareness::OnFlightTick)
class AwarenessRetreatStrategy : public Strategy
{
public:
    AwarenessRetreatStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "retreat"; }
};

// The open fight's stored answer is `leave` and no flight is under way (O(1): Awareness::FightJudgement, Fleeing); not
// for a bot whose master is a game client, nor with the test constraint `noretreat`. The answer reads `stay` (scope
// Fled) once the fight had its flight, so the trigger fires once per fight at most
class FightLostTrigger : public Trigger
{
public:
    FightLostTrigger(PlayerbotAI* botAI) : Trigger(botAI, "fight lost") {}

    bool IsActive() override;
};

// The take (Awareness::TakeFlight): the point, the walk, then the stop and the held pets; nothing else
class AwarenessRetreatAction : public Action
{
public:
    AwarenessRetreatAction(PlayerbotAI* botAI) : Action(botAI, "retreat") {}

    bool Execute(Event event) override;
};

// While a flight is under way the bot and its pets strike nothing: every action is vetoed (a direct blow restarts a
// creature's leash timer); AW58's tools pass by the rows that name a moment
class AwarenessRetreatMultiplier : public Multiplier
{
public:
    AwarenessRetreatMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "retreat") {}

    float GetValue(Action* action) override;
};

#endif
