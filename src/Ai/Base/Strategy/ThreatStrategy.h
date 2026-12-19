/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_THREATSTRATEGY_H
#define PLAYERBOTS_THREATSTRATEGY_H

#include <memory>

#include "Strategy.h"

class PlayerbotAI;
struct ThreatHolds;

// The threat hold (combat foundation CF16a, CF.229 to CF.234; ThreatRules::Hold): a grouped non-tank's rows that strike
// an enemy wait while its threat there stands above its line under the threat of a tank that can take the enemy. On
// every combat engine; solo bots and tanks leave at once
class ThreatMultiplier : public Multiplier
{
public:
    ThreatMultiplier(PlayerbotAI* botAI);
    ~ThreatMultiplier() override;

    float GetValue(Action* action) override;

private:
    std::unique_ptr<ThreatHolds> _holds;  // per enemy states and the actions' classes, dropped with the engine
};

class ThreatStrategy : public Strategy
{
public:
    ThreatStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "threat"; }
};

class FocusMultiplier : public Multiplier
{
public:
    FocusMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "focus") {}

    float GetValue(Action* action) override;
};

class FocusStrategy : public Strategy
{
public:
    FocusStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "focus"; }
};

#endif
