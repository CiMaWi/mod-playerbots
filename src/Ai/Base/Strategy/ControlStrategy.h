/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CONTROLSTRATEGY_H
#define PLAYERBOTS_CONTROLSTRATEGY_H

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Action.h"
#include "ArenaCc.h"
#include "Multiplier.h"
#include "ObjectGuid.h"
#include "Strategy.h"
#include "Trigger.h"

class PlayerbotAI;
class Unit;

// The Cc tactic in play (G4b, PLAN 3.15; the policy in ArenaCc.h, per-bot state in CcState.h). Added to the engine of
// every arena and battleground (its base scope, CF.338) and to the combat engines of a bot whose mask (the test
// constraint row `tactics`, CF.335) holds the Cc or OwnCc tactic (AiFactory, TacticStrategies.h); each part tests its
// tactic at run time, so where the tactic is off nothing changes and the hold rows act as before.

// The Cc tactic acts for the bot: enabled here (mask and scope) and known at its skill. The muted hold
// rows (CcOldActionName) then leave players and their pets to it ("cc target") and hold only creatures
bool CcTacticActs(PlayerbotAI* botAI);

// Mutes the hold rows' old actions (polymorph and the "* on cc" ones) at players and their pets where the Cc tactic
// acts. Two systems on one bot double-cast and fight over DR (DT.3). Named
// "pvp cc" so that the engine (strategies by name) asks it before the "skill" multiplier: a muted action does not
// start a notice or reaction event.
class TacticCcMultiplier : public Multiplier
{
public:
    TacticCcMultiplier(PlayerbotAI* botAI) : Multiplier(botAI, "tactic cc") {}

    float GetValue(Action* action) override;

private:
    bool IsOldCcAction(Action* action);

    // Per bot: the actions of a bot's context live as long as the bot, so the pointer is a stable key
    std::unordered_map<Action*, bool> oldCcActions;
};

class PvpCcStrategy : public Strategy
{
public:
    PvpCcStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitMultipliers(std::vector<Multiplier*>& multipliers) override;
    std::string const getName() override { return "pvp cc"; }
};

// "cc ready" -> "team cc": the bot's CC (PickCc over its known, ready rows) on the team's CC target: the moon in an
// arena; elsewhere the player marked for control first; else the enemy player that ControlChoice.h picks
class TacticCcStrategy : public Strategy
{
public:
    TacticCcStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "tactic cc"; }
    // OwnCc (G4b-b): the team's breakable-CC'd enemies (and a forced one) stay out of the dps, debuff and AoE targets
    // in every context (scope All); the list is cached per bot (CcBotState::Excluded), so a call is a time compare
    bool HasTargetExclusions() const override { return true; }
    void AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type) override;
};

// The action name (Action::getName()) is one of the hold rows' old actions that the Cc tactic mutes;
// crowdControlAction: the action is a CastCrowdControlSpellAction (named by its spell), else the hunter's two (named
// "scare beast" and "freezing trap"). Pure, for the selftest.
bool CcOldActionName(std::string_view name, bool crowdControlAction);

// The Cc tactic is active (gate), the bot is not casting, a row is ready, the CC target is alive, not immune and not
// controlled (a chaining bot, G4c: or held by its team's CC, the chain due), the patient hold and the low-effort stop
// let it, PickCc has a row and the target is in sight. The answer is cached for CC_READY_REFRESH_MS (CcBotState;
// shorter when a chain is due sooner), so a tick costs one flag test and a time compare.
class CcReadyTrigger : public Trigger
{
public:
    CcReadyTrigger(PlayerbotAI* botAI) : Trigger(botAI, "cc ready") {}

    bool IsActive() override;
};

// The control "cc ready" would pick if only its target were in reach and in sight (positioning VP18b). SpellId 0: none
struct CcWished
{
    ObjectGuid Target;
    uint32 SpellId = 0;
    float ReachYards = 0.0f;  // between the centres
};

// Read-only: nothing the trigger keeps changes. A target up to `farther` yards beyond the reach counts where no moon
// names one. `underway`: the bot walks for it already, so neither the patient hold nor a refused cast's wait ends the
// wish. Rows that need stealth, combo points or a form are left out, and so is a chain. Not cached: the caller asks at
// most every CC_READY_REFRESH_MS
CcWished CcWish(PlayerbotAI* botAI, float farther, bool underway);

// Casts the picked row's highest known rank on the trigger's target (a CrowdControl action of the skill strategy's
// table: the notice and reaction model applies, DT.11)
class TeamCcAction : public Action
{
public:
    TeamCcAction(PlayerbotAI* botAI) : Action(botAI, "team cc") {}

    bool Execute(Event event) override;
    bool isUseful() override;
    bool isPossible() override;
    Unit* GetTarget() override;
};

// OwnCc: the bot's current target is held in a team breakable CC (or forced), the bot's own-break window aside
class OwnCcTargetTrigger : public Trigger
{
public:
    OwnCcTargetTrigger(PlayerbotAI* botAI) : Trigger(botAI, "own cc target") {}

    bool IsActive() override;
};

// Drops that target (a cast or channel at it, the swing, the pet's attack) so the next target pick, which leaves it
// out, takes another (a TargetSwitch of the skill strategy's table: the notice and reaction model applies, DT.11)
class CcRetargetAction : public Action
{
public:
    CcRetargetAction(PlayerbotAI* botAI) : Action(botAI, "cc retarget") {}

    bool Execute(Event event) override;
    bool isUseful() override;
};

// The class interrupts the specs' own strategies lack (G5c, DT.4): mage counterspell on the current target, priest
// silence and hunter silencing shot where the spec's strategy does not wire them.
// The triggers are TacticInterruptTrigger wrappers (act only where the Interrupt tactic is on) of the class's own
// interrupt triggers, so they take part in G5b's decision; the nodes are chosen once here, by class and known spell.
class TacticInterruptStrategy : public Strategy
{
public:
    TacticInterruptStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "tactic interrupt"; }
};

// The OwnCc list of the bot (refreshed at most every CC_EXCLUDE_REFRESH_MS; empty with OwnCc not enabled here)
std::vector<ObjectGuid> const& CcOwnExclusions(PlayerbotAI* botAI);

// The target is in that list: the bot keeps out of it (the hold lets the bot leave it as it leaves an immune one)
bool CcTargetKeptOut(PlayerbotAI* botAI, Unit const* target);

#endif
