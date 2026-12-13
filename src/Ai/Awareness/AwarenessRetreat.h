/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AWARENESSRETREAT_H
#define _PLAYERBOT_AWARENESSRETREAT_H

#include <memory>
#include <string>
#include <vector>

#include "Action.h"
#include "Multiplier.h"
#include "Strategy.h"
#include "Trigger.h"

class PlayerbotAI;

// Awareness AW17 (INTERFACE.md §3.10 part 4), the retreat from creatures: "retreat" holds "fight lost" -> "retreat"
// above the rotation (ACTION_EMERGENCY + 2) and the flight's gate by purpose (AS12a) while a flight is under way. In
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

// AS12a (AS.28): while a flight is under way the gate by purpose decides (AwarenessRules::FlightNamePasses): an
// instant tool that survives, gets away, hinders or frees the bot passes; every attack, taunt, pet row, cast-time spell
// and action without a row is vetoed (a direct blow restarts a creature's leash timer). `use item fight` passes for a
// heal, a protection or speed. The lookup from an action's name to its rows is built once per table and standing state,
// checked at a flight's first ask (SpecTableStrategy::Of walks the engine's names: never per tick)
class AwarenessRetreatMultiplier : public Multiplier
{
public:
    AwarenessRetreatMultiplier(PlayerbotAI* botAI);
    ~AwarenessRetreatMultiplier() override;

    float GetValue(Action* action) override;

    struct Lookup;

private:
    std::unique_ptr<Lookup> lookup;
};

// AS12a: the flight's three moments (AS.28, AW.49), each O(1) from the moments of the flight's last step
// (Awareness::Moments): a flight is under way
class FleeingTrigger : public Trigger
{
public:
    FleeingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "fleeing") {}

    bool IsActive() override;
};

// A chaser's strike-reach entry is broken: the bot stands within the reach a chaser strikes from
class FleeingInReachTrigger : public Trigger
{
public:
    FleeingInReachTrigger(PlayerbotAI* botAI) : Trigger(botAI, "fleeing in reach") {}

    bool IsActive() override;
};

// The fleeing bot is slowed, rooted or stunned (the get-free rows' rule)
class FleeingHeldTrigger : public Trigger
{
public:
    FleeingHeldTrigger(PlayerbotAI* botAI) : Trigger(botAI, "fleeing held") {}

    bool IsActive() override;
};

#endif
