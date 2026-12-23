/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TacticHooks.h"

#include <algorithm>
#include <limits>

#include "AiObjectContext.h"
#include "ArenaCcSpells.h"
#include "ArenaInterrupt.h"
#include "BotTacticsInternal.h"
#include "CcState.h"
#include "FocusState.h"
#include "GroupClaimsBot.h"
#include "NaturalCast.h"
#include "NaturalTurn.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PvpTestCounters.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Value.h"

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

bool TacticHooks::TakesControl(PlayerbotAI* botAI, Unit const* target, std::string const& spell)
{
    // G4d: a CC that takes control (freezing trap, wyvern sting) on a player's unit controls it whatever its health;
    // the life time is for damage over time, roots, silences and PvE crowd control. G4d-c: only where the Cc tactic
    // acts (every arena, CF.338; elsewhere by the mask and Tactics.Cc.Scope); elsewhere the life time applies to every
    // debuff as before G4d
    if (!botAI->TacticEnabledHere(TacticId::Cc) || !target->GetCharmerOrOwnerPlayerOrPlayerItself())
        return false;

    SpellInfo const* const info =
        sSpellMgr->GetSpellInfo(botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get());
    return info &&
           CcGroupLosesControl(static_cast<uint8>(GetDiminishingReturnsGroupForSpell(GetCcAuraSpell(info), false)));
}

bool TacticHooks::IsFocus(BotTactics const& tactics, Unit const* target)
{
    return tactics.focusState->Target.Is(target->GetGUID());
}

bool TacticHooks::IsFocusAct(BotTactics const& tactics, Unit const* target, ObjectGuid ownBefore)
{
    return ClassifyFocusAct(target->GetGUID().GetRawValue(), ownBefore.GetRawValue(),
                            tactics.focusState->Target.Pick.Guid) == FocusAct::Focus;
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

bool TacticHooks::InterruptFollowed(PlayerbotAI const* botAI, Player const* bot, Unit const* target)
{
    return target != bot && InterruptFollows(sPlayerbotAIConfig.TacticInterrupt) &&
           botAI->TacticEnabledHere(TacticId::Interrupt);
}

void TacticHooks::NoteKick(PlayerbotAI* botAI, Player* bot, Unit* target, SpellInfo const* spellInfo,
                           CastNote const& note)
{
    if (note.followsKick && note.interruptHit.Use == InterruptUse::Kick)
        NoteInterruptKick(botAI, bot, spellInfo, note.interruptHit, getMSTime());
}

void TacticHooks::DecideFakeOn(PlayerbotAI* botAI, Player* bot, uint32 spellId)
{
    // G5e: a long cast may be a fake (one tactic test; a pending fake ends with a new long cast)
    BotTactics const& tactics = botAI->GetTactics();
    if (botAI->TacticEnabledHere(TacticId::Fake) || (tactics.fakeState && tactics.fakeState->Pending()))
        DecideFakeCast(botAI, bot, spellId, getMSTime());
}

bool TacticHooks::InterruptDue(PlayerbotAI* botAI, Unit* target, std::string const& spell)
{
    // CF.129: with the Interrupt tactic on here, its own path (G5b): due at the target's cast the tool stops and no
    // other bot of the group has claimed (CF.125 (1), I-FP9), once the bot's decision on the cast says so
    // (ArenaInterrupt.h)
    uint32 const toolId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
    return target && GroupClaims::StopsUnclaimed(botAI, toolId, target) && DecidesToKick(botAI, target);
}

bool TacticHooks::DecidesToKick(PlayerbotAI* botAI, Unit* enemy) { return botAI->GetTactics().DecideInterrupt(enemy); }

FocusTargetState const& TacticHooks::FocusPick(PlayerbotAI* botAI)
{
    return botAI->GetTactics().GetFocusState().Target;
}

uint64 TacticHooks::PickedGuid(BotTactics const& tactics) { return tactics.focusState->Target.Pick.Guid; }

InterruptCastSlot const* TacticHooks::LatestCast(PlayerbotAI* botAI, Unit const* target)
{
    return botAI->GetTactics().GetInterruptState().Latest(target->GetGUID().GetCounter());
}
