/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRINKING_H
#define PLAYERBOTS_DRINKING_H

#include "DrinkRules.h"
#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "Position.h"
#include "Strategy.h"
#include "Trigger.h"

// PvP survival (VR10): a bot low on mana drinks in a fight with players that goes on, out of the enemies' sight
// (DrinkRules.h). No engine holds the strategy by itself yet (VR.11): a comparison decides
namespace Survival
{
// The plan under way; stepped with each look of the trigger
struct Drinking
{
    DrinkRules::State state;
    DrinkRules::Facts facts;
    Position place;           // of the last question; a plan's end forgets it
    bool found = false;       // `place` is one
    uint32 readMs = 0;        // the last read of the enemies
    uint32 noDrinkUntil = 0;  // the bags were asked and had none
};

class DrinkTrigger : public Trigger
{
public:
    DrinkTrigger(PlayerbotAI* botAI) : Trigger(botAI, "fight drink") {}

    bool IsActive() override;
};

class FightDrinkAction : public MovementAction
{
public:
    FightDrinkAction(PlayerbotAI* botAI) : MovementAction(botAI, "fight drink") {}

    bool isUseful() override;
    bool Execute(Event event) override;
};

// While the plan runs the bot does nothing that keeps it in combat or stands it up
class DrinkMultiplier : public Multiplier
{
public:
    DrinkMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "fight drink") {}

    float GetValue(Action* action) override;
};

class DrinkStrategy : public Strategy
{
public:
    DrinkStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    std::string const getName() override { return "fight drink"; }
    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
};

class DrinkTriggerContext : public NamedObjectContext<Trigger>
{
public:
    DrinkTriggerContext()
    {
        creators["fight drink"] = [](PlayerbotAI* botAI) -> Trigger* { return new DrinkTrigger(botAI); };
    }
};

class DrinkActionContext : public NamedObjectContext<Action>
{
public:
    DrinkActionContext()
    {
        creators["fight drink"] = [](PlayerbotAI* botAI) -> Action* { return new FightDrinkAction(botAI); };
    }
};

class DrinkStrategyContext : public NamedObjectContext<Strategy>
{
public:
    DrinkStrategyContext()
    {
        creators["fight drink"] = [](PlayerbotAI* botAI) -> Strategy* { return new DrinkStrategy(botAI); };
    }
};
}  // namespace Survival

#endif
