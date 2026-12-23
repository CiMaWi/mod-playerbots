/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTTACTICS_H
#define _PLAYERBOT_BOTTACTICS_H

#include <array>
#include <atomic>
#include <memory>

#include "BotSkill.h"
#include "Define.h"
#include "FocusSample.h"
#include "NaturalReaction.h"
#include "ObjectGuid.h"
#include "TacticGate.h"
#include "Tactics.h"

class Player;
class PlayerbotAI;
class Spell;
class SpellInfo;
class Unit;
struct CastNote;
struct CcBotState;
struct CoverBotState;
struct DefensiveBotState;
struct DrinkBotState;
struct FakeBotState;
struct FocusTargetState;
struct InterruptBotState;
struct JumpBotState;
struct KiteBotState;
struct PathBotState;
struct TrackBotState;
struct TurnBotState;

// The bot's tactics (CS5 design 4.1): natural timing, opponent memory and the tactic states (the skill: BotSkill).
// PlayerbotAI makes it in its constructor and keeps it until logout, so the pointer is never null and the world
// thread's writers (SetPvpSkill, the GM commands) need no lock. The tactic gate itself (mask, context, counting flag)
// stays on PlayerbotAI. Reached through PlayerbotAI::GetTactics().
class BotTactics
{
public:
    BotTactics(PlayerbotAI* botAI, Player* bot, BotSkill& botSkill);
    ~BotTactics();
    BotTactics(BotTactics const&) = delete;
    BotTactics& operator=(BotTactics const&) = delete;

    // The tactic states' numbers from the bot's (new) skill: PlayerbotAI::SetPvpSkill, after BotSkill::SetSkill
    void SetSkill(uint8 skill);
    // The busy bot and the queue-like follow-up (G0h3-b) apply: UpdateAI's cast wait and the reaction engine (CF11).
    // A bot with a skill where the cadence runs, in combat in a match whose gates are open
    bool BusyModel(uint8 pvpSkill) const { return cadenceCombat && pvpSkill != 0; }
    // The skill's numbers live in BotSkill; these forwards keep the old names
    float GetEffectiveSkillReactFactor() const { return botSkill.GetEffectiveSkillReactFactor(stretchOff); }  // VS15
    // Natural timing (Playerbots.Natural.Cadence.*), refreshed at each AI check: the bot is in the cadence's contexts
    // (also tracked while the cadence is off and PerfMon on, for its rows), in combat in a started match there, and
    // the cadence's faster check applies
    bool IsInNaturalTimingScope() const { return timingScope; }
    bool IsInNaturalTimingCombat() const { return timingCombat; }
    bool IsNaturalCadenceActive() const { return cadenceCombat; }
    bool IsSkillStretchOff() const { return stretchOff; }
    uint32 GetCheckStaggerMs() const { return botSkill.GetCheckStaggerMs(); }  // VS15
    // At each AI check, by the bot's own update, with the check's one context probe (kept for UpdateAIInternal's
    // store of the tactic context, GetCheckProbe); O(1): the match status
    void RefreshNaturalTiming(TacticContext context);
    TacticContext GetCheckProbe() const { return checkProbe; }
    uint32 GetSkillNoticeMissPercent() const { return botSkill.GetSkillNoticeMissPercent(); }  // VS15
    ReactionState const& GetReactionState() const { return botSkill.GetReactionState(); }      // VS15
    ReactionTypeState const& GetReactionTypes() const { return botSkill.GetReactionTypes(); }  // VS15
    // What the bot saw its enemies cast and cancel in the current match (DT.12; bounded), and its own cast and GCD
    // ends for the queue-like follow-up and the busy-bot rules (G0h3-b). The bot's own update only.
    OpponentMemory& GetOpponentMemory() { return opponentMemory; }
    ReactionBusyState& GetReactionBusy() { return reactionBusy; }
    bool HasFullSkillAbility() { return botSkill.Full(); }  // VS15
    // At least one tactic is enabled here (PlayerbotAI::TacticEnabledHere): the first test of the hooks of the parked
    // tactics in the base AI (TacticHooks.h). True in every arena while the control tactic is the base there.
    // Read from the mask and the context when asked, so it never lags behind them. Defined in TacticHooks.h.
    bool AnyOn() const;
    // The tactic gate (TacticGate.h, BotSkill): enabled here (mask and scope), known at the bot's skill and used in the
    // current window. Later tactics call this, then NoteTacticUse when they act.
    bool TacticActive(TacticId id);
    TacticGateState const& GetTacticGate() const { return botSkill.GetTacticGate(); }                // VS15
    uint8 GetSkillEffort() { return botSkill.GetSkillEffort(); }                                     // VS15
    uint8 GetSkillStyle(SkillStyleTrait trait) const { return botSkill.GetSkillStyle(trait); }       // VS15
    BotAttributeValues const& GetAttributes() const { return botSkill.GetAttributes(); }             // VS15
    uint8 GetAttribute(BotAttribute attribute) const { return botSkill.GetAttribute(attribute); }    // VS15
    uint32 GetAttributeTemplate() const { return botSkill.GetAttributeTemplate(); }                  // VS15
    void SetAttributeTemplate(uint32 templateGuid) { botSkill.SetAttributeTemplate(templateGuid); }  // VS15
    // A tactic fired: counted per tactic and context for .playerbots tactics stats
    void NoteTacticUse(TacticId id) const;
    // The tactic states below are made at first use, their numbers from the bot's skill (SetSkill recomputes the
    // numbers of the states that exist).
    // The focus target (FocusTargetState.h, G4e). The bot's own update; the GM commands on the world thread while the
    // maps wait.
    FocusTargetState& GetFocusTarget();
    // Crowd control (CcState.h, G4b): the cached CcParams, the DR memory, the rank-resolved table and the trigger's
    // answer. The bot's own update and the aura hooks on its map thread; the GM commands on the world thread.
    CcBotState& GetCcState();
    // Interrupts (ArenaInterrupt.h, G5b): the bot's decisions on the enemy casts in view. The bot's own update.
    InterruptBotState& GetInterruptState();
    // Defensives on burst (ArenaDefensive.h, G5d), fake casts (NaturalCast.h, G5e), natural turning (NaturalTurn.h,
    // G2a) and tracking (NaturalMove.h, G2b): each bot's state, made at first use. The bot's own update (and the
    // aura or spell hooks on its map thread); the GM commands on the world thread while the maps wait.
    DefensiveBotState& GetDefensiveState();
    FakeBotState& GetFakeState();
    TurnBotState& GetTurnState();
    TrackBotState& GetTrackState();
    // Natural paths (NaturalPath.h, G2c) and the Los and Pillar tactics' cover state (ArenaCover.h, G2e, G2f): the same
    PathBotState& GetPathState();
    CoverBotState& GetCoverState();
    // The Kite, Drink and Jump tactics' state (ArenaKite.h, ArenaDrink.h, ArenaJump.h; G3a, G3b, G2g): the same
    KiteBotState& GetKiteState();
    DrinkBotState& GetDrinkState();
    JumpBotState& GetJumpState();
    // The hooks (CS5 design 4.1), on the bot's own update. PreGate: on a Player::Update before the AI check delay
    // while work has BotWork::PreGateStep or JumpTest (the natural pre-gate stepper, the jump test); true when the
    // jump test took the update. OnCheck: at each AI
    // check after RefreshNaturalTiming (the opponent memory, the tracking ring, the followers), only for a bot the
    // live test admits (TacticFollowers.h; true when it ran). probed: the check's context probe
    bool PreGate(uint32 work);
    bool OnCheck(uint32 nowMs, bool busyModel, TacticContext probed);
    // After prepare() in PlayerbotAI::CastSpell: the harness counts, the focus act and the trace, with the tactics'
    // hooks (TacticHooks.h) in their order. note: what CastSpell read before prepare() changed the target
    // (BotTacticsInternal.h)
    void AfterCast(uint32 spellId, SpellInfo const* spellInfo, Spell* spell, Unit* target, CastNote const& note);
    // The own cast's window as the bot sees it: at the end of the check that began it (outside the cadence the bot
    // sleeps to the cast's end, so no check may see it run) and at each check while it runs
    void NoteOwnCast(Spell* spell, uint32 nowMs);
    // The own cast, in UpdateAI while a spell prepares: OnOwnCast stamps its window and decides the busy stop for a
    // kick (true: the bot stops it); NoteUnfollowedStop, after the engines ran for a bot OnOwnCast stopped, notes a
    // stop the kick did not follow
    bool OnOwnCast(Spell* currentSpell, uint32 ownLeft, bool busyModel, uint32 nowMs);
    void NoteUnfollowedStop(uint32 nowMs);
    // The jump test (G2g, `tactics jump test`): while set, UpdateAI runs StepJumpTest instead of the engines (a frozen
    // test bot); its work bit (BotWork::JumpTest) else
    void StepJumpTest(uint32 nowMs);
    void SetJumpTest(bool on);
    // The natural pre-gate stepper (G5e's cancel instant, G2a's turn steps): called from UpdateAI before the AI
    // gates on every Player::Update while its work bit is set (SetNaturalPreGate(true)). nowMs = getMSTime().
    void StepNaturalPreGate(uint32 nowMs);
    void SetNaturalPreGate(bool on);
    // The Interrupt tactic's hook (enabled here): true when the bot's kick may go at the enemy's cast now. One
    // decision per cast (the shortcut or the judging path), its commit point from the bar's start.
    bool DecideInterrupt(Unit* enemy);
    // Debug snapshot for .playerbots tactics show (world thread): the last "fight enemies" result
    void SetFightEnemiesSnapshot(GuidVector const& enemies);
    uint32 GetFightEnemiesSnapshot(std::array<ObjectGuid, TACTIC_FIGHT_ENEMIES_MAX>& enemies) const;

private:
    // PlayerbotAI reads and writes the state in place where its own control flow decides (CS16e kept these):
    // UpdateAI's timing flags, queued check (reactionBusy) and an own cast's end, and GetReactDelay (cadenceCombat)
    friend class PlayerbotAI;
    friend struct TacticHooks;  // the tactic states where the base AI reads them

    void LogLiveMiss() const;
    // OnCheck, while the harness counts: tactics.focusSame / focusDiff in an arena fight (CF.340)
    void SampleFocus(uint32 nowMs);
    // The miss switch's tactics bits (TimingRow, PreGateStep; PlayerbotAI::LogPreGateMisses)
    void LogPreGateMisses(uint32 work) const;

    PlayerbotAI* const botAI;
    Player* const bot;
    BotSkill& botSkill;
    TacticContext checkProbe = TacticContext::Pve;  // the context probe of the bot's last AI check
    OpponentMemory opponentMemory;
    ReactionBusyState reactionBusy;
    bool timingScope = false;
    bool timingCombat = false;
    bool cadenceCombat = false;
    bool stretchOff = false;
    FocusSampleState focusSample;
    std::unique_ptr<FocusTargetState> focusTarget;  // made at first use (GetFocusTarget); complete in BotTactics.cpp
    std::unique_ptr<CcBotState> ccState;                // made at first use (GetCcState); complete in BotTactics.cpp
    std::unique_ptr<InterruptBotState> interruptState;  // made at first use (GetInterruptState); the same
    std::unique_ptr<DefensiveBotState> defensiveState;  // the same (GetDefensiveState)
    std::unique_ptr<FakeBotState> fakeState;            // the same (GetFakeState)
    std::unique_ptr<TurnBotState> turnState;            // the same (GetTurnState)
    std::unique_ptr<TrackBotState> trackState;          // the same (GetTrackState)
    std::unique_ptr<PathBotState> pathState;            // the same (GetPathState)
    std::unique_ptr<CoverBotState> coverState;          // the same (GetCoverState)
    std::unique_ptr<KiteBotState> kiteState;            // the same (GetKiteState)
    std::unique_ptr<DrinkBotState> drinkState;          // the same (GetDrinkState)
    std::unique_ptr<JumpBotState> jumpState;            // the same (GetJumpState)
    std::atomic<uint32> fightEnemyCount{0};
    std::array<std::atomic<uint64>, TACTIC_FIGHT_ENEMIES_MAX> fightEnemies{};
};

#endif
