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

    // Before a cast. Tactic natural (the turn), owner pvp/positioning (VP): the cast waits for the bot's turn. Only
    // after Face held the cast, so there is no test.
    static void NoteTurnWait(BotTactics& tactics, Unit const* target);

    // Before a cast. Tactic natural, owner pvp/positioning (VP): the cast that waited for the turn goes ahead. Test:
    // the state.
    static void EndTurnWait(PlayerbotAI* botAI, Unit const* target, SpellInfo const* spellInfo)
    {
        if (botAI->GetTactics().turnState)
            CountTurnWait(botAI, target, spellInfo);
    }

    // After a cast. Tactic fake, owner pvp/control (VC): a long cast may be a fake. Test: AnyOn, or a state that may
    // hold a pending fake.
    static void DecideFake(PlayerbotAI* botAI, Player* bot, uint32 spellId)
    {
        BotTactics const& tactics = botAI->GetTactics();
        if (tactics.AnyOn() || tactics.fakeState)
            DecideFakeOn(botAI, bot, spellId);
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
    static bool ChainsThroughCyclone(BotTactics const& tactics, Unit const* target, SpellInfo const* spellInfo,
                                     uint32 spellId);
    static void CountTurnWait(PlayerbotAI* botAI, Unit const* target, SpellInfo const* spellInfo);
    static void DecideFakeOn(PlayerbotAI* botAI, Player* bot, uint32 spellId);
};

#endif
