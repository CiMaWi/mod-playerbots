/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Occasion.h"

#include <algorithm>
#include <vector>

#include "AiObjectContext.h"
#include "ArenaCover.h"
#include "ArenaInterruptSpells.h"
#include "ArenaKite.h"
#include "Battleground.h"
#include "FreeRules.h"
#include "Group.h"
#include "ItemUsable.h"
#include "LosTactic.h"
#include "MatchTrace.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "SpellHistory.h"
#include "Timer.h"
#include "World.h"

namespace
{
constexpr uint32 CAST_LOOK_MS = 200;     // under the shortest cast that can be answered
constexpr uint32 DANGER_LOOK_MS = 1000;  // GetFightDanger's own sample is as old
constexpr float DANGER_REARM = FreeRules::DANGER_LINE - 0.1f;
constexpr std::size_t SIGHT_RAYS = 4;  // the partners looked at per sample (a battleground's group is large)

bool Due(uint32& lastMs, uint32 everyMs, uint32 nowMs)
{
    if (lastMs && nowMs - lastMs < everyMs)
        return false;

    lastMs = std::max(nowMs, 1u);
    return true;
}

// Before the gates open and in Ring of Valor's first moments nothing is sampled, as in the kiting and sight tactics
bool IdleHere(Player* bot)
{
    Battleground* bg = bot->GetBattleground();
    if (!bg)
        return false;

    bool const ringOfValor = bg->isArena() && bg->GetMapId() == COVER_MAP_RING_OF_VALOR;
    uint32 const prepMs = sWorld->getIntConfig(CONFIG_ARENA_PREP_TIME) * IN_MILLISECONDS;
    return LosArenaIdle(bg->GetStatus() == STATUS_IN_PROGRESS, ringOfValor, LosSinceGatesMs(bg->GetStartTime(), prepMs),
                        sPlayerbotAIConfig.TacticPillar.RvIdleMs);
}

// ---- stoppable cast -----------------------------------------------------------------------------------------------

// A stun of one targeted enemy (a stun around the caster is left out)
bool StunAimed(SpellInfo const* info)
{
    for (SpellEffectInfo const& effect : info->GetEffects())
        if (effect.IsAura() && effect.ApplyAuraName == SPELL_AURA_MOD_STUN &&
            effect.TargetA.GetTarget() == TARGET_UNIT_TARGET_ENEMY)
            return true;

    return false;
}

void ReadTools(Player* bot, Occasion::State& state)
{
    uint8 const spec = bot->GetActiveSpec();
    for (auto const& [spellId, spell] : bot->GetSpellMap())
    {
        if (!spell || spell->State == PLAYERSPELL_REMOVED || !spell->Active || !spell->IsInSpec(spec))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->IsPassive())
            continue;

        InterruptUse const use = InterruptUseOf(info);
        if ((use == InterruptUse::Kick && InterruptKickAimed(info)) || (use == InterruptUse::Stun && StunAimed(info)))
            state.Tools.push_back(spellId);
    }

    state.ToolsRead = true;
}

// Would this spell stop that cast, and could the bot cast it on the caster now? The global cooldown is not asked, nor a
// warrior's stance (it can be changed)
bool ToolStops(Player* bot, SpellInfo const* info, Unit* caster, InterruptBar const& bar)
{
    if (bot->GetSpellHistory()->GetRemainingCooldown(info->Id) || !bot->HasItemFitToSpellRequirements(info))
        return false;

    // A kick or silence stops only what the core lets it interrupt (Spell::EffectInterruptCast); a stun stops any cast
    if (InterruptUseOf(info) == InterruptUse::Kick)
    {
        bool const channel = bar.Cast->getState() == SPELL_STATE_CASTING;
        bool const breaks = channel ? (bar.Info->ChannelInterruptFlags & CHANNEL_INTERRUPT_FLAG_INTERRUPT) != 0
                                    : (bar.Info->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT) != 0;
        if (!breaks || bar.Info->PreventionType != SPELL_PREVENTION_TYPE_SILENCE)
            return false;
    }

    if ((info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE && bot->HasUnitFlag(UNIT_FLAG_SILENCED)) ||
        (info->PreventionType == SPELL_PREVENTION_TYPE_PACIFY && bot->HasUnitFlag(UNIT_FLAG_PACIFIED)))
        return false;

    if (bot->getClass() != CLASS_WARRIOR && info->CheckShapeshift(bot->GetShapeshiftForm()) != SPELL_CAST_OK)
        return false;

    if (info->PowerType < MAX_POWERS &&
        info->CalcPowerCost(bot, info->GetSchoolMask()) > static_cast<int32>(bot->GetPower(Powers(info->PowerType))))
        return false;

    if ((info->NeedsComboPoints() && !bot->GetComboPoints(caster)) ||
        (info->TargetAuraState && !caster->HasAuraState(AuraStateType(info->TargetAuraState), info, bot)) ||
        caster->IsImmunedToSpell(info))
        return false;

    if (info->RangeEntry && (info->RangeEntry->Flags & SPELL_RANGE_MELEE))
    {
        if (!bot->IsWithinMeleeRange(caster))
            return false;
    }
    else
    {
        float const minYards = bot->GetSpellMinRangeForTarget(caster, info);
        if (!bot->IsWithinCombatRange(caster, bot->GetSpellMaxRangeForTarget(caster, info)) ||
            (minYards > 0.0f && bot->IsWithinCombatRange(caster, minYards)))
            return false;
    }

    return bot->IsWithinLOSInMap(caster);
}

void LookForStoppableCast(PlayerbotAI* botAI, Player* bot, Occasion::State& state, uint32 nowMs)
{
    if (!state.ToolsRead)
        ReadTools(bot, state);

    if (state.Tools.empty() || bot->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING))
        return;

    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Unit* const unit = botAI->GetUnit(guid);
        InterruptBar bar;
        if (!unit || !unit->IsAlive() || !unit->IsInWorld() || unit->GetMap() != bot->GetMap() ||
            !ReadInterruptBar(unit, bar))
            continue;

        bool const ready = std::any_of(state.Tools.begin(), state.Tools.end(), [&](uint32 spellId)
                                       { return ToolStops(bot, sSpellMgr->GetSpellInfo(spellId), unit, bar); });
        if (ready && PvpTestRecordRules::NewCast(state.Casts, guid.GetRawValue(), bar.Info->Id, nowMs - bar.ElapsedMs,
                                                 bar.CastMs / 2))
            Occasion::Note(botAI, Occasion::Kind::StoppableCast);
    }
}

// ---- the samples every side counts --------------------------------------------------------------------------------

// A ranged bot's nearest free melee player on it (tactics.meleeDistX10, meleeDistN, meleeNearMs)
void SampleMelee(PlayerbotAI* botAI, Player* bot, uint32 lastMs, uint32 nowMs)
{
    float nearest = KITE_NO_MELEE;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Player* const player = ObjectAccessor::GetPlayer(*bot, guid);
        if (!player || !player->IsAlive() || !player->IsInWorld() || player->GetMap() != bot->GetMap())
            continue;

        KiteMeleeView view;
        view.Yards = bot->GetDistance(player);
        view.Melee = !PlayerbotAI::IsRanged(player);
        view.TargetsBot = player->GetVictim() == bot || player->GetTarget() == bot->GetGUID();
        view.Controlled = player->HasUnitState(UNIT_STATE_LOST_CONTROL) || player->HasUnitState(UNIT_STATE_ROOT) ||
                          player->IsRooted() || player->isFrozen();
        if (KiteMeleeSampled(view))
            nearest = std::min(nearest, view.Yards);
    }

    KiteSample const sample = KiteTakeSample(sPlayerbotAIConfig.TacticKite, lastMs, nearest, nowMs);
    if (!sample.Counted)
        return;

    botAI->CountTactic(TacticCounter::MeleeDistX10, sample.DistX10);
    botAI->CountTactic(TacticCounter::MeleeDistN);
    if (sample.NearMs)
        botAI->CountTactic(TacticCounter::MeleeNearMs, sample.NearMs);
}

// A healer's time without sight of a partner (tactics.partnerLosLostMs): the time since the last look counts when a
// partner was out of sight then
void SamplePartnerSight(PlayerbotAI* botAI, Player* bot, Occasion::State& state, uint32 lastMs, uint32 nowMs)
{
    if (uint32 const lostMs = LosLostGapMs(state.LostPartner != 0, lastMs, nowMs))
        botAI->CountTactic(TacticCounter::PartnerLosLostMs, lostMs);

    uint64 const keep = state.LostPartner;
    state.LostPartner = 0;
    Group* const group = bot->GetGroup();
    if (!group)
        return;

    std::vector<LosPartner> partners;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || member == bot || !member->IsInWorld() || member->GetMap() != bot->GetMap())
            continue;

        partners.push_back(
            {member->GetGUID().GetRawValue(), member->IsAlive(), bot->GetDistance(member), member->GetHealthPct()});
    }

    LosPartnerOrder(partners, keep);
    for (std::size_t index = 0; index < partners.size() && index < SIGHT_RAYS; ++index)
    {
        Player* const member = ObjectAccessor::GetPlayer(*bot, ObjectGuid(partners[index].Guid));
        if (member && !bot->IsWithinLOSInMap(member, VMAP::ModelIgnoreFlags::M2))
        {
            state.LostPartner = partners[index].Guid;
            return;
        }
    }
}
}  // namespace

void Occasion::Note(PlayerbotAI* botAI, Kind kind)
{
    PvpTestCounterBlock* const block = botAI->GetPvpTestCountingBlock();
    if (!block)
        return;

    PvpTestRecordRules::NoteOccasion(block->Occasions.Stats[static_cast<uint32>(kind)], getMSTime());
    MatchTrace::OnOccasion(botAI->GetBot(), static_cast<uint8>(kind));
}

void Occasion::Update(PlayerbotAI* botAI)
{
    PvpTestCounterBlock* const block = botAI->GetPvpTestCountingBlock();
    Player* const bot = botAI->GetBot();
    if (!block || !bot->IsAlive())
        return;

    State& state = block->Occasions;
    uint32 const nowMs = getMSTime();
    if (Due(state.CastMs, CAST_LOOK_MS, nowMs))
        LookForStoppableCast(botAI, bot, state, nowMs);

    if (Due(state.DangerMs, DANGER_LOOK_MS, nowMs) &&
        PvpTestRecordRules::CrossedUp(state.InDanger, ItemUse::GetFightDanger(botAI).danger, FreeRules::DANGER_LINE,
                                      DANGER_REARM))
        Note(botAI, Kind::DangerCrossed);

    if (!bot->IsInCombat() || IdleHere(bot))
        return;

    uint32 lastMs = state.MeleeMs;
    if (Due(state.MeleeMs, KITE_SENSE_MS, nowMs) && PlayerbotAI::IsRanged(bot))
        SampleMelee(botAI, bot, lastMs, nowMs);

    lastMs = state.SightMs;
    if (Due(state.SightMs, LOS_REFRESH_MS, nowMs) && PlayerbotAI::IsHeal(bot))
        SamplePartnerSight(botAI, bot, state, lastMs, nowMs);
}
