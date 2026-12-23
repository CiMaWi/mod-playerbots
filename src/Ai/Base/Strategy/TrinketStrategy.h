/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRINKETSTRATEGY_H
#define PLAYERBOTS_TRINKETSTRATEGY_H

#include <string>
#include <vector>

#include "Action.h"
#include "ArenaCc.h"
#include "Multiplier.h"
#include "Strategy.h"
#include "Trigger.h"

class Player;
class PlayerbotAI;
struct CcBotState;
struct ItemTemplate;

// The Trinket tactic (G5a, PLAN 3.15): "tactic trinket" ("cc matters" -> "pvp trinket" and the racials) and "pvp
// trinket" (the multiplier below) go into every combat engine while the Trinket tactic is enabled or the harness is
// on (AiFactory). Each part tests its tactic at run time: with it off nothing changes.

// Mutes the racial breaks' table rows (RaceRows.h, the Free rule of CF.191) where the Trinket tactic acts (enabled
// here, known at the bot's skill): a racial then fires only as cc matters' answer. Named "pvp
// trinket" so that the engine asks it before the "skill" multiplier (a muted action starts no notice or reaction).
class TacticTrinketMultiplier : public Multiplier
{
public:
    TacticTrinketMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "tactic trinket") {}

    float GetValue(Action* action) override;

private:
    void Resolve();

    // Per bot (G4d-c): the race's racial break and its action instance, resolved once
    bool resolved = false;
    CcBreaker racial = CcBreaker::None;
    Action* racialAction = nullptr;
};

class PvpTrinketStrategy : public Strategy
{
public:
    PvpTrinketStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "pvp trinket"; }
};

// "cc matters" -> "pvp trinket" (ACTION_EMERGENCY + 2) and the racials the bot knows (+ 1)
class TacticTrinketStrategy : public Strategy
{
public:
    TacticTrinketStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "tactic trinket"; }
};

// The Trinket tactic is active (gate), a CC is on the bot, ShouldBreakCc says break (it matters: MinLeftMs or more
// left while the bot or its partner is at or below its low-health line; else the wasted-break roll of low skill) and
// a breaker that frees its mechanics is ready (CcBreakAnswer, cached CC_BREAK_REFRESH_MS)
class CcMattersTrigger : public Trigger
{
public:
    CcMattersTrigger(PlayerbotAI* botAI) : Trigger(botAI, "cc matters") {}

    bool IsActive() override;
};

// Uses the worn PvP trinket (an item with spell 42292; a CrowdControlBreak of the skill strategy's table: the notice
// and reaction model applies, DT.11); the harness counts cc.trinket
class PvpTrinketAction : public Action
{
public:
    PvpTrinketAction(PlayerbotAI* botAI) : Action(botAI, "pvp trinket") {}

    bool Execute(Event event) override;
    bool isUseful() override;
};

// The bot's answer to the CC on it (None outside the Trinket tactic; cached CC_BREAK_REFRESH_MS)
CcBreaker CcBreakAnswer(PlayerbotAI* botAI);

// The item is a PvP trinket (one of its spells is 42292)
bool CcIsPvpTrinket(ItemTemplate const* proto);

// The worn PvP trinket can be used now
bool CcTrinketReady(Player* bot, CcBotState const& state);

// A break cast of the bot (the trinket's or a racial's spell; PlayerbotAI::CountPvpTestCast while counting): the
// harness's tactics.breakWasted and breakMs, the state's counts and the "CC break:" trace line
void CcNoteBreakCast(PlayerbotAI* botAI, uint32 spellId);

#endif
