/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DispelStrategy.h"

#include <vector>

#include "ArenaCc.h"
#include "BotTactics.h"
#include "CcState.h"
#include "ControlAuras.h"
#include "FocusBasics.h"
#include "Group.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpTestCounters.h"
#include "ReachRule.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "Timer.h"

namespace
{
// Above the class cleanses (priest 40/41, the paladin cleanse rows, shaman 23/24) and the heals, below the breaks
constexpr float DispelCcRelevance = ACTION_EMERGENCY;
constexpr float CcDispelRangeYards = 30.0f;  // dispel magic, cleanse, cleanse spirit, cure toxins

// dispel cc on party's pick (CcDispelPick's refresh): self first (only a root: a loss of control keeps the bot from
// casting), then the partners in group order (CcDispelBetter: a loss of control before a root), a CC the class's
// spells remove with CC_DISPEL_MIN_LEFT_MS or more left, a partner in range and sight
void CcRefreshDispelPick(PlayerbotAI* botAI, CcBotState& state, uint32 nowMs)
{
    state.DispelUntilMs = nowMs + CC_DISPEL_REFRESH_MS;
    state.DispelTarget.Clear();
    state.DispelAuraSpell = 0;
    state.DispelSpell = nullptr;
    Player* const bot = botAI->GetBot();
    if (!bot->IsAlive() || bot->IsNonMeleeSpellCast(false, false, true) || bot->HasUnitState(UNIT_STATE_CONTROLLED) ||
        !botAI->GetTactics().TacticActive(TacticId::Dispel))
        return;

    uint8 const classId = bot->getClass();
    CcCleanserSpells known;
    switch (classId)
    {
        case CLASS_PRIEST:
            known.DispelMagic = botAI->HasSpell("dispel magic");
            break;
        case CLASS_PALADIN:
            known.Cleanse = botAI->HasSpell("cleanse");
            known.Purify = botAI->HasSpell("purify");
            break;
        case CLASS_SHAMAN:
            known.CleanseSpirit = botAI->HasSpell("cleanse spirit");
            known.CureToxins = botAI->HasSpell("cure toxins");
            break;
        default:
            return;
    }

    CcDispelCandidate best;
    auto const offer = [&](Unit* unit, bool rootsOnly)
    {
        CcDispelCandidate candidate;
        uint32 auraSpell = 0;
        char const* cast = nullptr;
        CcForEachCcAura(unit,
                        [&](CcAuraSeen const& seen)
                        {
                            if (seen.LeftMs < CC_DISPEL_MIN_LEFT_MS || (rootsOnly && CcKindLosesControl(seen.Kind)))
                                return;

                            char const* const spell =
                                CcDispelSpellFor(classId, seen.Base->GetSpellInfo()->Dispel, known);
                            CcDispelCandidate const mine{spell != nullptr, seen.Kind};
                            if (CcDispelBetter(mine, candidate))
                            {
                                candidate = mine;
                                auraSpell = seen.Base->GetId();
                                cast = spell;
                            }
                        });
        if (!CcDispelBetter(candidate, best) ||
            (unit != bot && (!bot->IsWithinDistInMap(unit, CcDispelRangeYards) || !Steering::SeesToAct(bot, unit))))
            return;

        best = candidate;
        state.DispelTarget = unit->GetGUID();
        state.DispelAuraSpell = auraSpell;
        state.DispelSpell = cast;
    };

    offer(bot, true);
    Group* const group = bot->GetGroup();
    if (!group)
        return;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (member && member != bot && ReachRule::InReach(bot, member) && member->IsAlive() && member->IsInMap(bot))
            offer(member, false);
    }
}

}  // namespace

Unit* CcDispelPick(PlayerbotAI* botAI)
{
    if (!botAI->TacticEnabledHere(TacticId::Dispel))
        return nullptr;

    CcBotState& state = botAI->GetTactics().GetCcState();
    uint32 const nowMs = getMSTime();
    // 0: none picked yet; to FocusBefore it lies ahead once the server has run for 24.9 days
    if (!state.DispelUntilMs || !FocusBefore(nowMs, state.DispelUntilMs))
        CcRefreshDispelPick(botAI, state, nowMs);

    if (state.DispelTarget.IsEmpty())
        return nullptr;

    Unit* const unit = botAI->GetUnit(state.DispelTarget);
    return unit && unit->IsInWorld() && unit->IsAlive() ? unit : nullptr;
}

void TacticDispelStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("dispel cc on party", {NextAction("dispel cc on party", DispelCcRelevance)}));
}

bool DispelCcOnPartyTrigger::IsActive() { return CcDispelPick(botAI) != nullptr; }

Unit* DispelCcOnPartyAction::GetTarget() { return CcDispelPick(botAI); }

bool DispelCcOnPartyAction::isUseful() { return CcDispelPick(botAI) != nullptr; }

bool DispelCcOnPartyAction::Execute(Event /*event*/)
{
    CcBotState& state = botAI->GetTactics().GetCcState();
    Unit* const target = CcDispelPick(botAI);
    char const* const spell = state.DispelSpell;
    uint32 const auraSpell = state.DispelAuraSpell;
    if (!target || !spell)
        return false;

    // Counted and logged when the CC goes by the dispel (CcNoteDispelRemoval), not here: dispel magic removes a random
    // magic debuff, so the CC may stay. Filled before the cast: an instant dispel removes the aura inside CastSpell
    // (Spell::prepare casts at once, handle_immediate) (G5a review 2)
    state.PendingDispel.Target = target->GetGUID().GetRawValue();
    state.PendingDispel.AuraSpell = auraSpell;
    state.PendingDispel.CastMs = getMSTime();
    state.PendingDispel.Spell = spell;

    // A failed cast keeps the cached pick (G5a review: no refresh every tick while it fails, GCD or silence)
    if (!botAI->CastSpell(spell, target))
    {
        state.PendingDispel = CcPendingDispel();
        return false;
    }

    state.DispelUntilMs = 0;  // asked again after the cast
    botAI->GetTactics().NoteTacticUse(TacticId::Dispel);
    botAI->CountTactic(TacticCounter::DispelCcCasts);
    return true;
}

Unit* PartyMemberCcToDispelValue::Calculate() { return CcDispelPick(botAI); }
