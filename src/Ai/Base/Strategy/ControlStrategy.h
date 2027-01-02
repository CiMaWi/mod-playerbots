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
#include "ReachTargetActions.h"
#include "SetupRules.h"
#include "Strategy.h"
#include "Trigger.h"

class PlayerbotAI;
class Unit;

// The Cc tactic in play (G4b, PLAN 3.15; the policy in ArenaCc.h, per-bot state in CcState.h). In every combat engine:
// it is the rule against players (its base scope, CF.338). Each part tests its tactic at run time, so in a fight
// against creatures the hold rows act alone.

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

// The controls `of`, the bot or its mate, has for the enemy healer a set-up holds (SetupRules.h), their rows of
// CC_OPTIONS named. mateOn: the other one of the pair fights him
void CcSetupControls(PlayerbotAI* botAI, Player* of, Unit* healer, bool mateOn, SetupRules::Own& own);

// The enemy healer of the bot's set-up, in an arena of two against two with setup.hold; empty: none
ObjectGuid CcSetupHealer(PlayerbotAI* botAI);

// "cc ready" -> "team cc": the bot's CC (PickCc over its known, ready rows) on the team's CC target: the moon in an
// arena; elsewhere the player marked for control first; else the enemy player that ControlChoice.h picks
class TacticCcStrategy : public Strategy
{
public:
    TacticCcStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "tactic cc"; }
    // OwnCc (G4b-b): the team's breakable-CC'd enemies (and a forced one) stay out of the dps, debuff and AoE targets
    // where the tactic is on; the list is cached per bot (CcBotState::Excluded), so a call is a time compare
    bool HasTargetExclusions() const override { return true; }
    void AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type) override;
};

// The action name (Action::getName()) is one of the hold rows' old actions that the Cc tactic mutes;
// crowdControlAction: the action is a CastCrowdControlSpellAction (named by its spell), else the hunter's two (named
// "scare beast" and "freezing trap"). Pure, for the selftest.
bool CcOldActionName(std::string_view name, bool crowdControlAction);

// The Cc tactic is active (gate), the bot is not casting, a row is ready, the CC target is alive, not immune and not
// controlled, the patient hold and the low-effort stop let it, PickCc has a row and the target is in sight. The answer
// is cached for CC_READY_REFRESH_MS (CcBotState), so a tick costs one flag test and a time compare.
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
// wish. Rows that need stealth, combo points or a form are left out. Not cached: the caller asks at most
// every CC_READY_REFRESH_MS
CcWished CcWish(PlayerbotAI* botAI, float farther, bool underway);

// The hold of the enemy healer that is the bot's part of its pair's set-up now (TeamRead::SetupOf). SpellId 0: none
struct CcHoldPart : CcWished
{
    float WalkYards = 0.0f;  // to go for it, 0: it goes out from here
    int8 Row = -1;           // of CC_OPTIONS
};
CcHoldPart CcHoldNow(PlayerbotAI* botAI);

// The hold of a set-up is a damage dealer's part and the enemy healer is out of its control's reach or sight. A healer
// has a stance for that way (FightStandRules::Stance::StepOut)
class TeamHoldFarTrigger : public Trigger
{
public:
    TeamHoldFarTrigger(PlayerbotAI* botAI) : Trigger(botAI, "team hold far") {}

    bool IsActive() override;
};

// The way to him, a plain move as that to a fallen mate: the fight's reach stays latched on the bot's own target and
// takes it back there. The bot does nothing else on the way
class ReachTeamHoldAction : public ReachTargetAction
{
public:
    ReachTeamHoldAction(PlayerbotAI* botAI) : ReachTargetAction(botAI, "reach team hold", 0.0f) { permission = false; }

    bool Execute(Event event) override;
    bool isUseful() override;
    Unit* GetTarget() override;
};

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
    uint32 SpellId() const;  // the picked row's, 0: none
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

// The OwnCc list of the bot (refreshed at most every CC_EXCLUDE_REFRESH_MS; empty with OwnCc not enabled here)
std::vector<ObjectGuid> const& CcOwnExclusions(PlayerbotAI* botAI);

// The target is in that list: the bot keeps out of it (the hold lets the bot leave it as it leaves an immune one)
bool CcTargetKeptOut(PlayerbotAI* botAI, Unit const* target);

#endif
