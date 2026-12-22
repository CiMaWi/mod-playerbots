/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PRIESTNONCOMBATSTRATEGY_H
#define PLAYERBOTS_PRIESTNONCOMBATSTRATEGY_H

#include "NonCombatStrategy.h"

class PlayerbotAI;

class PriestNonCombatStrategy : public NonCombatStrategy
{
public:
    PriestNonCombatStrategy(PlayerbotAI* botAI);

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "nc"; }
};

class PriestBuffStrategy : public NonCombatStrategy
{
public:
    PriestBuffStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "buff"; }
};

class PriestShadowResistanceStrategy : public NonCombatStrategy
{
public:
    PriestShadowResistanceStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "rshadow"; }
};

// "cure" for the non-combat engine. In combat the spec tables' rows with the option "cure" dispel: there the strategy
// is only the name.
class PriestCureStrategy : public Strategy
{
public:
    PriestCureStrategy(PlayerbotAI* botAI);

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "cure"; }
};

#endif
