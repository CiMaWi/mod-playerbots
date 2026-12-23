/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TACTICHOOKS_H
#define _PLAYERBOT_TACTICHOOKS_H

#include <limits>
#include <string>

#include "BotTactics.h"
#include "PlayerbotAI.h"

struct CastNote;
struct FocusTargetState;
struct InterruptCastSlot;

// Two relaxed loads and a table entry; no stored copy, so no writer of the mask or the context has to update one
inline bool BotTactics::AnyOn() const { return AnyTacticOnHere(botAI->GetTacticMask(), botAI->GetTacticContext()); }

// The places where the parked PvP tactics act inside the base AI: one function per place. Each names its tactic and
// the plan that owns it (.claude/plans/living-azeroth in the hub); the owner deletes the hook when it rebuilds the
// tactic. The hooks of cc are live in every arena with an empty mask: they go only with their replacement. A hook
// starts with one test, and a bot without the tactic pays only that. The test is AnyOn(), or the state's pointer
// where the state can outlast the tactic (a cleared mask, a left arena) and the hook must still act on it.
// What runs with no tactic on (the harness counts, the opponent memory, the traces) is no hook.
struct TacticHooks
{
    // May cast. Tactic cc (every arena's base), owner pvp/control (VC): the team's control goes onto a
    // target that is still immune, timed to land after the immunity. Test: the state.
    static bool CastsThroughImmunity(BotTactics const& tactics, Unit const* target, SpellInfo const* spellInfo,
                                     uint32 spellId)
    {
        return tactics.ccState && ChainsThroughCyclone(tactics, target, spellInfo, spellId);
    }

    // May cast. Tactic cc (every arena's base), owner pvp/control (VC): a control on a player's unit is useful
    // whatever the unit's health.
    static bool ControlIgnoresLifeTime(PlayerbotAI* botAI, Unit const* target, std::string const& spell)
    {
        return botAI->GetTactics().AnyOn() && TakesControl(botAI, target, spell);
    }

    // Before a cast. Tactic focustarget, owner pvp/targets (VG): the focus act is noted.
    static bool NotesFocus(PlayerbotAI const* botAI)
    {
        return botAI->GetTactics().AnyOn() && botAI->TacticEnabledHere(TacticId::FocusTarget);
    }

    // Before a cast and the reaction's ease. Tactic focustarget, owner pvp/targets (VG): the target is the bot's focus.
    // Before a cast the selection then goes back after it when the focus is not the own target (IsFocusAct). Test: the
    // state.
    static bool OnFocus(BotTactics const& tactics, Unit const* target)
    {
        return tactics.focusState && IsFocus(tactics, target);
    }

    // After OnFocus said yes; ownBefore: the own target before the cast
    static bool IsFocusAct(BotTactics const& tactics, Unit const* target, ObjectGuid ownBefore);

    // Before a cast. Tactic natural (the turn), owner pvp/positioning (VP): the cast waits for the bot's turn. Only
    // after FaceTarget held the cast, so there is no test.
    static void NoteTurnWait(BotTactics& tactics, Unit const* target);

    // Before a cast. Tactic natural, owner pvp/positioning (VP): the cast that waited for the turn goes ahead. Test:
    // the state.
    static void EndTurnWait(PlayerbotAI* botAI, Unit const* target, SpellInfo const* spellInfo)
    {
        if (botAI->GetTactics().turnState)
            CountTurnWait(botAI, target, spellInfo);
    }

    // Before a cast. Tactic interrupt, owner pvp/control (VC): the tactic follows the bot's kick.
    static bool FollowsKick(PlayerbotAI const* botAI, Player const* bot, Unit const* target)
    {
        return botAI->GetTactics().AnyOn() && InterruptFollowed(botAI, bot, target);
    }

    // After a cast. Tactic interrupt, owner pvp/control (VC): the kick's note and the stamp of the pressed interrupt.
    // Tests: what FollowsKick said before the cast, and the state. The stamp serves the ended bar: it goes with
    // pvp/skill-reaction (VS9).
    static void NoteKick(PlayerbotAI* botAI, Player* bot, Unit* target, SpellInfo const* spellInfo,
                         CastNote const& note);

    // After a cast. Tactic fake, owner pvp/control (VC): a long cast may be a fake. Test: AnyOn, or a state that may
    // hold a pending fake.
    static void DecideFake(PlayerbotAI* botAI, Player* bot, uint32 spellId)
    {
        BotTactics const& tactics = botAI->GetTactics();
        if (tactics.AnyOn() || tactics.fakeState)
            DecideFakeOn(botAI, bot, spellId);
    }

    // Interrupt. Tactic interrupt, owner pvp/control (VC): the tactic decides the bot's kicks here.
    static bool OwnsInterrupt(PlayerbotAI const* botAI)
    {
        return botAI->GetTactics().AnyOn() && botAI->TacticEnabledHere(TacticId::Interrupt);
    }

    // Interrupt trigger, only after OwnsInterrupt said yes: the kick on the target is due.
    static bool InterruptDue(PlayerbotAI* botAI, Unit* target, std::string const& spell);

    // Interrupt target. Tactic interrupt, owner pvp/control (VC): the tactic picks the enemy to kick.
    static bool OwnsInterruptTarget(PlayerbotAI* botAI)
    {
        return OwnsInterrupt(botAI) && botAI->GetTactics().TacticActive(TacticId::Interrupt);
    }

    // Interrupt target. The same tactic: the plain pick passes the bot's decision on the cast
    static bool AllowsInterrupt(PlayerbotAI* botAI, Unit* enemy)
    {
        return !OwnsInterrupt(botAI) || DecidesToKick(botAI, enemy);
    }

    // The same tactic. Only behind OwnsInterrupt or OwnsInterruptTarget, so there is no test.
    static bool DecidesToKick(PlayerbotAI* botAI, Unit* enemy);

    // Interrupt target. Tactic focustarget, owner pvp/targets (VG): a kick on the focus scores more. Only behind
    // OwnsInterruptTarget, so there is no test; makes the state.
    static FocusTargetState const& FocusPick(PlayerbotAI* botAI);

    // "focus target" value. Tactic focustarget, owner pvp/targets (VG): the raw guid of the bot's focus, or 0. Test:
    // the state (a focus stays after a cleared mask).
    static uint64 FocusPickGuid(BotTactics const& tactics) { return tactics.focusState ? PickedGuid(tactics) : 0; }

    // Reaction's think depth. Tactic interrupt, owner pvp/control (VC): the bot's decision on the target's last cast
    static InterruptCastSlot const* DecidedCast(PlayerbotAI* botAI, Unit const* target)
    {
        return OwnsInterrupt(botAI) ? LatestCast(botAI, target) : nullptr;
    }

    // Heal target. Tactic protect, owner pvp/defense (VR): the tactic picks the partner to protect.
    static bool ProtectOwnsPick(PlayerbotAI* botAI)
    {
        BotTactics& tactics = botAI->GetTactics();
        return tactics.AnyOn() && tactics.TacticActive(TacticId::Protect);
    }

    // The scheduler. Tactic cc (every arena's base), owner pvp/control (VC): how long until the next moment the tactic
    // has set itself (a chain's, the end of the immunity its pick waits for, of its patience, of a failed row's
    // rest), UINT32_MAX for none. Test: the state.
    static uint32 NextControlMs(BotTactics const& tactics, uint32 nowMs)
    {
        return tactics.ccState ? ControlMoment(tactics, nowMs) : std::numeric_limits<uint32>::max();
    }

    // The scheduler. The same tactic: its answers are read anew at a check, which only comes for a reason (they were
    // kept for the looks every 0.1 s). Test: the state.
    static void AsksControlAnew(BotTactics& tactics)
    {
        if (tactics.ccState)
            ForgetControlAnswers(tactics);
    }

private:
    static uint32 ControlMoment(BotTactics const& tactics, uint32 nowMs);
    static void ForgetControlAnswers(BotTactics& tactics);
    static uint64 PickedGuid(BotTactics const& tactics);
    static InterruptCastSlot const* LatestCast(PlayerbotAI* botAI, Unit const* target);
    static bool ChainsThroughCyclone(BotTactics const& tactics, Unit const* target, SpellInfo const* spellInfo,
                                     uint32 spellId);
    static bool TakesControl(PlayerbotAI* botAI, Unit const* target, std::string const& spell);
    static bool IsFocus(BotTactics const& tactics, Unit const* target);
    static void CountTurnWait(PlayerbotAI* botAI, Unit const* target, SpellInfo const* spellInfo);
    static bool InterruptFollowed(PlayerbotAI const* botAI, Player const* bot, Unit const* target);
    static void DecideFakeOn(PlayerbotAI* botAI, Player* bot, uint32 spellId);
};

#endif
