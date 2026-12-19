/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_THREATSTRATEGY_H
#define PLAYERBOTS_THREATSTRATEGY_H

#include <memory>

#include "Strategy.h"
#include "ThreatRules.h"

class PlayerbotAI;
struct ThreatHolds;

// CF.257: what the hold's pass found for a Shed or a Redirect row in its tick (ThreatRules::ShedOf, RedirectOf): the
// first enemy that gives a shed (the current target first), the current target's redirect
struct ThreatShift
{
    ThreatRules::Shift shift = ThreatRules::Shift::None;
    uint8 percent = 0;  // the bot's share on the enemy (ThreatRules::Percent)
    uint32 entry = 0;   // the enemy's creature entry
};

// The threat hold (combat foundation CF16a, CF.229 to CF.234; ThreatRules::Hold): a grouped non-tank's rows that strike
// an enemy wait while its threat there stands above its line under the threat of a tank that can take the enemy. On
// every combat engine; solo bots and tanks leave at once
class ThreatMultiplier : public Multiplier
{
public:
    ThreatMultiplier(PlayerbotAI* botAI, std::shared_ptr<ThreatHolds> holds);
    ~ThreatMultiplier() override;

    float GetValue(Action* action) override;

private:
    std::shared_ptr<ThreatHolds> _holds;  // per enemy states and the actions' classes, ended with the engine
};

class ThreatStrategy : public Strategy
{
public:
    ThreatStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "threat"; }

    // CF.257: the state of the engine built last, made anew in InitMultipliers and shared with its multiplier and the
    // Shed and Redirect rows' triggers (a trigger keeps a live state when the strategy goes without a rebuild)
    std::shared_ptr<ThreatHolds> const& Holds() const { return holds; }
    // CF.257: the tick latch, the group and self-tank exits and the pass once per tick, from either caller; a row's
    // caller (fromRow) has the pass measured on the pmon `threat` row, which the multiplier's own row covers for it.
    // The verdict for a Redirect row (redirect) or a Shed row; none after an exit
    static ThreatShift Look(PlayerbotAI* botAI, ThreatHolds& state, uint32 now, bool redirect, bool fromRow);
    // CF.262: the Redirect row's spell cools (its cast): the opening a Pull opened is over
    static void CloseOpening(ThreatHolds& state);

private:
    std::shared_ptr<ThreatHolds> holds;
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
