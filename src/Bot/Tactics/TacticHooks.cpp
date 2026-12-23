/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TacticHooks.h"

#include <algorithm>

#include "AiObjectContext.h"
#include "ArenaCcSpells.h"
#include "ArenaInterrupt.h"
#include "BotTacticsInternal.h"
#include "CcState.h"
#include "FocusTargetState.h"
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

namespace
{
// 13e-decide (Playerbots.Tactics.Interrupt.SeeCancelLag): the kicker still sees the bar of a cast that just ended (its
// reaction to the end has not passed, ArenaInterrupt::SeesEndedBar), so a kick it committed goes on the ended bar (a
// fake's cancel baits it, the kick is spent)

// The bar ended by an interrupt the bot saw land: its own press at the cast, or the enemy's mark of one (the cast's
// school locked out, silenced, stunned, feared or polymorphed; anyone's kick, stun or silence)
bool InterruptEndedBarInterrupted(Unit* target, InterruptCastSlot const& slot)
{
    if (slot.PressedMs != 0 || target->HasUnitFlag(UNIT_FLAG_SILENCED) || target->HasUnitState(UNIT_STATE_CONTROLLED))
        return true;

    Player const* const player = target->ToPlayer();
    return player && player->GetSpellHistory()->HasCooldown(slot.SpellId);
}

// IsInterruptableSpellCasting's check of the bot's own spell (known, the target not immune to its interrupt) without
// the live bar
bool InterruptSpellUsable(PlayerbotAI* botAI, Unit* target, std::string const& spell)
{
    uint32 const spellId = botAI->GetAiObjectContext()->GetValue<uint32>("spell id", spell)->Get();
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return false;

    if ((info->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT) &&
        info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE)
        return true;

    if (GroupClaims::SilencesByTalent(info, botAI->GetBot()))
        return true;

    for (uint8 i = EFFECT_0; i <= EFFECT_2; ++i)
    {
        if (info->Effects[i].Effect == SPELL_EFFECT_INTERRUPT_CAST && !target->IsImmunedToSpellEffect(info, i))
            return true;

        if (info->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
            info->Effects[i].ApplyAuraName == SPELL_AURA_MOD_SILENCE)
            return true;
    }

    return false;
}

bool InterruptSeesEndedBar(PlayerbotAI* botAI, Unit* target, std::string const& spell)
{
    if (!sPlayerbotAIConfig.TacticInterrupt.SeeCancelLag || !target || !target->IsInWorld() || !target->IsAlive() ||
        target->IsNonMeleeSpellCast(true, false, true))
        return false;

    InterruptBotState& state = botAI->GetTactics().GetInterruptState();
    InterruptCastSlot* const slot = state.Latest(target->GetGUID().GetCounter());
    uint32 const nowMs = getMSTime();
    if (!slot ||
        !ArenaInterrupt::SeesEndedBar(nowMs, slot->SeenMs, slot->StartMs, slot->CastMs, slot->Decision.CommitMs,
                                      slot->SeeLagMs, slot->Decision.Kick, InterruptEndedBarInterrupted(target, *slot),
                                      slot->ActiveAtMs) ||
        !InterruptSpellUsable(botAI, target, spell))
        return false;

    if (slot->ActiveAtMs == 0)
    {
        slot->ActiveAtMs = nowMs;
        ++state.Kicks;
    }

    LOG_TRACE("playerbots.reaction",
              "interrupt ended bar skill {} enemy {} spell {} elapsed {} cast {} commit {} lag {} gone {} at {}",
              botAI->GetPvpSkill(), slot->Guid, slot->SpellId, nowMs - slot->StartMs, slot->CastMs,
              slot->Decision.CommitMs, slot->SeeLagMs, nowMs - slot->SeenMs, nowMs);
    return true;
}
}  // namespace

bool TacticHooks::ChainsThroughCyclone(BotTactics const& tactics, Unit const* target, SpellInfo const* spellInfo,
                                       uint32 spellId)
{
    // G4c-d: the team cc chain onto the team's own cyclone, timed to land after its end (CcLandsInImmunity), unless an
    // immunity besides the cyclone's blocks it (the state is read only here, never made)
    CcBotState const& cc = *tactics.ccState;
    return cc.ChainImmuneEndMs && cc.PickRow != CC_NO_ROW && cc.PickTarget == target->GetGUID() &&
           cc.KnownSpell[cc.PickRow] == spellId && !CcImmuneBesidesCyclone(target, spellInfo);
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
    return tactics.focusTarget->Is(target->GetGUID());
}

bool TacticHooks::IsFocusAct(BotTactics const& tactics, Unit const* target, ObjectGuid ownBefore)
{
    return ClassifyFocusAct(target->GetGUID().GetRawValue(), ownBefore.GetRawValue(), tactics.focusTarget->Pick.Guid) ==
           FocusAct::Focus;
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

    // 13e-decide fix (Interrupt.SeeCancelLag): the bot pressed an interrupt at the enemy's cast; the ended bar it still
    // sees is then no bait (no second interrupt on it, InterruptSpellTrigger)
    BotTactics& tactics = botAI->GetTactics();
    if (tactics.interruptState && target && target != bot && sPlayerbotAIConfig.TacticInterrupt.SeeCancelLag &&
        InterruptUseOf(spellInfo) != InterruptUse::None)
    {
        if (InterruptCastSlot* const slot = tactics.interruptState->Latest(target->GetGUID().GetCounter()))
            slot->PressedMs = std::max(getMSTime(), 1u);
    }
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
    if (!target || !GroupClaims::StopsUnclaimed(botAI, toolId, target))
        return InterruptSeesEndedBar(botAI, target, spell);

    return DecidesToKick(botAI, target);
}

bool TacticHooks::DecidesToKick(PlayerbotAI* botAI, Unit* enemy) { return botAI->GetTactics().DecideInterrupt(enemy); }

FocusTargetState const& TacticHooks::FocusPick(PlayerbotAI* botAI) { return botAI->GetTactics().GetFocusTarget(); }

uint64 TacticHooks::PickedGuid(BotTactics const& tactics) { return tactics.focusTarget->Pick.Guid; }

InterruptCastSlot const* TacticHooks::LatestCast(PlayerbotAI* botAI, Unit const* target)
{
    return botAI->GetTactics().GetInterruptState().Latest(target->GetGUID().GetCounter());
}
