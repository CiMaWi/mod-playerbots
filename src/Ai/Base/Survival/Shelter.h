/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SHELTER_H
#define PLAYERBOTS_SHELTER_H

#include "MovementActions.h"
#include "Multiplier.h"
#include "NamedObjectContext.h"
#include "Position.h"
#include "ShelterRules.h"
#include "Strategy.h"
#include "Trigger.h"

// PvP survival (VR14): a bot in trouble leaves the sight of the enemies who shoot at it and heals up there
// (ShelterRules.h). No engine holds the strategy by itself yet: a comparison decides
namespace Survival
{
// Stepped with each look of the trigger
struct Shelter
{
    ShelterRules::State state;
    ShelterRules::Facts facts;
    Position place;      // of the last question
    bool found = false;  // `place` is one
};

class ShelterTrigger : public Trigger
{
public:
    ShelterTrigger(PlayerbotAI* botAI) : Trigger(botAI, "shelter") {}

    bool IsActive() override;
};

class ShelterAction : public MovementAction
{
public:
    ShelterAction(PlayerbotAI* botAI) : MovementAction(botAI, "shelter") {}

    bool isUseful() override;
    bool Execute(Event event) override;
};

// On the way nothing stops the bot, and behind the corner nothing leads it back into sight
class ShelterMultiplier : public Multiplier
{
public:
    ShelterMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "shelter") {}

    float GetValue(Action* action) override;
};

class ShelterStrategy : public Strategy
{
public:
    ShelterStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    std::string const getName() override { return "shelter"; }
    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
};

class ShelterTriggerContext : public NamedObjectContext<Trigger>
{
public:
    ShelterTriggerContext()
    {
        creators["shelter"] = [](PlayerbotAI* botAI) -> Trigger* { return new ShelterTrigger(botAI); };
    }
};

class ShelterActionContext : public NamedObjectContext<Action>
{
public:
    ShelterActionContext()
    {
        creators["shelter"] = [](PlayerbotAI* botAI) -> Action* { return new ShelterAction(botAI); };
    }
};

class ShelterStrategyContext : public NamedObjectContext<Strategy>
{
public:
    ShelterStrategyContext()
    {
        creators["shelter"] = [](PlayerbotAI* botAI) -> Strategy* { return new ShelterStrategy(botAI); };
    }
};
}  // namespace Survival

#endif
