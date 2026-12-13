/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMBATSTRATEGY_H
#define PLAYERBOTS_COMBATSTRATEGY_H

#include "Multiplier.h"
#include "Strategy.h"

class PlayerbotAI;

class CombatStrategy : public Strategy
{
public:
    CombatStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    // The cast veto (CF.82), once per engine however many combat strategies it holds
    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    uint32 GetType() const override { return STRATEGY_TYPE_COMBAT; }
};

// The veto on a long cast at a dying target (CF.82, CastVetoRules.h): 0 for a hard cast at the hostile current target
// that would land after the target's expected death, else 1
class CastVetoMultiplier : public Multiplier
{
public:
    explicit CastVetoMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "cast veto") {}

    float GetValue(Action* action) override;
};

class AvoidAoeStrategy : public Strategy
{
public:
    explicit AvoidAoeStrategy(PlayerbotAI* botAI);
    const std::string getName() override { return "avoid aoe"; }
    std::vector<NextAction> getDefaultActions() override;
    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
};

class TankFaceStrategy : public Strategy
{
public:
    explicit TankFaceStrategy(PlayerbotAI* botAI);
    const std::string getName() override { return "tank face"; }
    std::vector<NextAction> getDefaultActions() override;
    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
};

class CombatFormationStrategy : public Strategy
{
public:
    CombatFormationStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}
    const std::string getName() override { return "formation"; }
    std::vector<NextAction> getDefaultActions() override;
};

#endif
