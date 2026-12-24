/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TacticHooks.h"

#include <algorithm>
#include <limits>

#include "ArenaCcSpells.h"
#include "BotTacticsInternal.h"
#include "CcState.h"
#include "NaturalCast.h"
#include "NaturalTurn.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PvpTestCounters.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

bool TacticHooks::ChainsThroughCyclone(BotTactics const& tactics, Unit const* target, SpellInfo const* spellInfo,
                                       uint32 spellId)
{
    // G4c-d: the team cc chain onto the team's own cyclone, timed to land after its end (CcLandsInImmunity), unless an
    // immunity besides the cyclone's blocks it (the state is read only here, never made)
    CcBotState const& cc = *tactics.ccState;
    return cc.ChainImmuneEndMs && cc.PickRow != CC_NO_ROW && cc.PickTarget == target->GetGUID() &&
           cc.KnownSpell[cc.PickRow] == spellId && !CcImmuneBesidesCyclone(target, spellInfo);
}

uint32 TacticHooks::ControlMoment(BotTactics const& tactics, uint32 nowMs)
{
    CcBotState const& cc = *tactics.ccState;
    uint32 next = std::numeric_limits<uint32>::max();
    auto const at = [&](uint32 momentMs)
    {
        if (static_cast<int32>(momentMs - nowMs) > 0)
            next = std::min(next, momentMs - nowMs);
    };
    if (cc.ChainGuardUntilMs)
        at(cc.ChainDueAtMs);
    // The pick goes out when its cast lands after the end
    if (cc.ChainImmuneEndMs && cc.PickRow != CC_NO_ROW)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(cc.KnownSpell[cc.PickRow]);
        at(cc.ChainImmuneEndMs - (info ? static_cast<uint32>(info->CalcCastTime(tactics.bot)) : 0));
    }
    if (cc.ReadySinceMs && cc.Params.HoldMs)
        at(cc.ReadySinceMs + cc.Params.HoldMs);
    if (cc.FailedMask)
        at(cc.FailedUntilMs);
    return next;
}

void TacticHooks::ForgetControlAnswers(BotTactics& tactics)
{
    tactics.ccState->PickUntilMs = 0;
    tactics.ccState->ExcludedUntilMs = 0;
}

void TacticHooks::NoteTurnWait(BotTactics& tactics, Unit const* target)
{
    tactics.GetTurnState().NoteCastWait(target->GetGUID().GetRawValue(), getMSTime());
}

void TacticHooks::CountTurnWait(PlayerbotAI* botAI, Unit const* target, SpellInfo const* spellInfo)
{
    // G2a: a cast that waited for the bot's turn goes ahead (tactics.turnWaitMs; casts that need the facing only)
    TurnBotState& turn = *botAI->GetTactics().turnState;
    if (turn.CastWaitSinceMs != 0 && (spellInfo->FacingCasterFlags & SPELL_FACING_FLAG_INFRONT))
    {
        // the span ends here whatever it was (a wait at another target, or one the bot gave up, counts nothing)
        uint32 const waitMs = turn.TakeCastWait(target->GetGUID().GetRawValue(), getMSTime());
        if (waitMs != 0)
        {
            ++turn.CastWaits;
            turn.CastWaitMs += waitMs;
            botAI->CountTactic(TacticCounter::TurnWaitMs, waitMs);
        }
    }
}

void TacticHooks::DecideFakeOn(PlayerbotAI* botAI, Player* bot, uint32 spellId)
{
    // G5e: a long cast may be a fake (one tactic test; a pending fake ends with a new long cast)
    BotTactics const& tactics = botAI->GetTactics();
    if (botAI->TacticEnabledHere(TacticId::Fake) || (tactics.fakeState && tactics.fakeState->Pending()))
        DecideFakeCast(botAI, bot, spellId, getMSTime());
}
