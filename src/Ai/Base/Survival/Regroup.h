/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REGROUP_H
#define PLAYERBOTS_REGROUP_H

#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "RegroupRules.h"
#include "Strategy.h"
#include "Trigger.h"

// PvP survival (VR9): a bot in trouble closes up with its healer while the fight goes on (RegroupRules.h). No engine
// holds the strategy by itself yet (VR.11): a comparison decides
namespace Survival
{
// The bot and its healer close up; stepped with each look of the trigger
struct Regroup
{
    RegroupRules::State state;
    ObjectGuid healer;
    bool walks = false;  // the bot does it, not the healer
};

// A flight from the fight is under way: the fight's leave, or the flight from enemy players
bool Flees(PlayerbotAI* botAI);

class RegroupTrigger : public Trigger
{
public:
    RegroupTrigger(PlayerbotAI* botAI) : Trigger(botAI, "regroup") {}

    bool IsActive() override;
};

class RegroupAction : public MovementAction
{
public:
    RegroupAction(PlayerbotAI* botAI) : MovementAction(botAI, "regroup") {}

    Unit* GetTarget() override;
    bool isUseful() override;
    bool Execute(Event event) override;
};

// While the bot walks to its healer no move towards an enemy starts
class RegroupMultiplier : public Multiplier
{
public:
    RegroupMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "regroup") {}

    float GetValue(Action* action) override;
};

class RegroupStrategy : public Strategy
{
public:
    RegroupStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    std::string const getName() override { return "regroup"; }
    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
};

class TriggerContext : public NamedObjectContext<Trigger>
{
public:
    TriggerContext()
    {
        creators["regroup"] = [](PlayerbotAI* botAI) -> Trigger* { return new RegroupTrigger(botAI); };
    }
};

class ActionContext : public NamedObjectContext<Action>
{
public:
    ActionContext()
    {
        creators["regroup"] = [](PlayerbotAI* botAI) -> Action* { return new RegroupAction(botAI); };
    }
};

class StrategyContext : public NamedObjectContext<Strategy>
{
public:
    StrategyContext()
    {
        creators["regroup"] = [](PlayerbotAI* botAI) -> Strategy* { return new RegroupStrategy(botAI); };
    }
};
}  // namespace Survival

#endif
