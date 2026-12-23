/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DispelFacts.h"

#include <algorithm>
#include <limits>

#include "AiObjectContext.h"
#include "ObjectAccessor.h"
#include "PartyMemberToHeal.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "Tune.h"

static_assert(CombatKinds::EFFECTS == MAX_SPELL_EFFECTS);

namespace DispelFacts
{
DispelRules::UnitFacts UnitOf(Player* bot, Unit* unit)
{
    DispelRules::UnitFacts facts;
    facts.maxHealth = unit->GetMaxHealth();
    facts.friendly = unit->GetReactionTo(bot, unit->IsCharmed()) >= REP_FRIENDLY;
    facts.self = unit == bot;
    facts.diseaseBlocked = unit->HasAura(DispelRules::SPELL_DISEASE_BLOCK);
    return facts;
}

bool RestAllowed(Player* bot)
{
    return DispelRules::RestAllowed(bot->GetMaxPower(POWER_MANA) > 0, bot->GetPowerPct(POWER_MANA),
                                    static_cast<float>(sPlayerbotAIConfig.MediumMana));
}

bool Due(PlayerbotAI* botAI, DispelRules::Tier tier)
{
    return DispelRules::Due(tier, tier == DispelRules::Tier::Rest && PartyMemberToHeal::PatientCritical(botAI));
}

namespace
{
DispelRules::Removed& RemovedBy(PlayerbotAI* botAI)
{
    return botAI->GetAiObjectContext()->GetValue<DispelRules::Removed&>("dispelled of late")->Get();
}

// Since the aura was put there or renewed; one without an end counts as old
uint32 AgeMs(Aura const* aura)
{
    int32 const most = aura->GetMaxDuration();
    return most > 0 ? static_cast<uint32>(std::max(most - aura->GetDuration(), 0)) : std::numeric_limits<uint32>::max();
}

// An effect that a dispel takes and that only marks
bool IsMark(SpellInfo const* spell)
{
    if (spell->Dispel == DISPEL_NONE || spell->IsPositive())
        return false;
    std::array<uint32, CombatKinds::EFFECTS> auras{};
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (spell->Effects[i].IsEffect())
            auras[i] = spell->Effects[i].ApplyAuraName;
    return DispelRules::IsMark(auras);
}

// Whether the unit is, or belongs to, a player the bot fights: not itself, nor a mate, whom a creature may control, but
// for a duel
bool OfEnemyPlayer(Player* bot, Unit* unit)
{
    Player* const player = unit ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    if (!player || player == bot)
        return false;
    if (bot->duel && bot->duel->State == DUEL_STATE_IN_PROGRESS && bot->duel->Opponent == player)
        return true;
    return !player->IsInSameRaidWith(bot) && !player->IsFriendlyTo(bot);
}

// The types a cast takes off a unit, those of the spells its aura keeps casting (Abolish Disease) included
uint32 DispelTypes(SpellInfo const* spell)
{
    uint32 types = 0;
    for (SpellEffectInfo const& effect : spell->Effects)
    {
        if (effect.IsEffect(SPELL_EFFECT_DISPEL) || effect.IsEffect(SPELL_EFFECT_STEAL_BENEFICIAL_BUFF))
            types |= SpellInfo::GetDispelMask(static_cast<DispelType>(effect.MiscValue));
        if (!effect.IsAura(SPELL_AURA_PERIODIC_TRIGGER_SPELL))
            continue;
        if (SpellInfo const* const cast = sSpellMgr->GetSpellInfo(effect.TriggerSpell))
            for (SpellEffectInfo const& kept : cast->Effects)
                if (kept.IsEffect(SPELL_EFFECT_DISPEL))
                    types |= SpellInfo::GetDispelMask(static_cast<DispelType>(kept.MiscValue));
    }
    return types;
}

// The types that an aura on the unit takes off it already
uint32 CleanedTypes(Unit* unit)
{
    uint32 types = 0;
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL))
        types |= DispelTypes(effect->GetSpellInfo());
    return types;
}

// How many effects of the type a cast of the spell takes, with those that its aura takes later (Abolish Poison)
uint32 Takes(SpellInfo const* spell, uint32 dispelType)
{
    uint32 const mask = 1u << dispelType;
    uint32 takes = 0;
    for (SpellEffectInfo const& effect : spell->Effects)
    {
        if ((effect.IsEffect(SPELL_EFFECT_DISPEL) || effect.IsEffect(SPELL_EFFECT_STEAL_BENEFICIAL_BUFF)) &&
            (SpellInfo::GetDispelMask(static_cast<DispelType>(effect.MiscValue)) & mask))
            takes += static_cast<uint32>(std::max(effect.CalcValue(), 1));
        if (!effect.IsAura(SPELL_AURA_PERIODIC_TRIGGER_SPELL) || !effect.Amplitude)
            continue;
        SpellInfo const* const cast = sSpellMgr->GetSpellInfo(effect.TriggerSpell);
        if (cast && (DispelTypes(cast) & mask))
            takes += static_cast<uint32>(std::max(spell->GetDuration(), 0)) / effect.Amplitude;
    }
    return takes;
}

// WorstTier's and WorstAura's one walk. With oldest it goes on after a control and names the aura; with a spell a cast
// that would hardly take what the bot wants gone counts as none (DispelRules::Odds)
DispelRules::Tier Walk(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask, uint64 readyFrees, Aura const** oldest,
                       SpellInfo const* spell)
{
    Player* const bot = botAI->GetBot();
    if (!bot || !unit || !unit->IsAlive())
        return DispelRules::Tier::None;
    Unit::VisibleAuraMap const* const visible = unit->GetVisibleAuras();
    if (!visible || visible->empty())
        return DispelRules::Tier::None;

    DispelRules::UnitFacts unitFacts = UnitOf(bot, unit);
    DispelRules::Removed const& removed = RemovedBy(botAI);
    uint32 const nowMs = getMSTime();
    unitFacts.pause = removed.Pauses(nowMs);
    uint32 const cleaned = unitFacts.friendly ? CleanedTypes(unit) : 0;
    bool const restAllowed = RestAllowed(bot);
    DispelRules::Tier worst = DispelRules::Tier::None;
    // With a spell also the types it takes besides (Cleanse), for its odds alone
    uint32 const spellMask = spell ? dispelMask | DispelTypes(spell) : dispelMask;
    bool const steals = spell && spell->HasEffect(SPELL_EFFECT_STEAL_BENEFICIAL_BUFF);
    std::array<DispelRules::Odds, 32> odds{};
    for (auto const& [slot, application] : *visible)
    {
        Aura* const aura = application ? application->GetBase() : nullptr;
        if (!aura || aura->IsPassive() || aura->IsRemoved())
            continue;
        SpellInfo const* const info = aura->GetSpellInfo();
        if (!info || info->Dispel >= 32 || !(spellMask & (1u << info->Dispel)) ||
            (steals && info->HasAttribute(SPELL_ATTR4_CANNOT_BE_STOLEN)))
            continue;
        // Also what no bot dispels for stands in the draw (the core's Unit::GetDispellableAuraList)
        if (application->IsPositive() != unitFacts.friendly && aura->GetOwner() == unit)
            ++odds[info->Dispel].all;
        if (DispelRules::BelowFloor(aura->GetDuration(), sPlayerbotAIConfig.DispelAuraDuration) ||
            !botAI->canDispel(info, info->Dispel))
            continue;

        unitFacts.cleaned = cleaned & info->GetDispelMask();
        DispelRules::AuraFacts facts;
        facts.leftMs = aura->GetDuration();
        facts.spellMechanic = info->Mechanic;
        facts.positive = application->IsPositive();
        facts.owned = aura->GetOwner() == unit;
        facts.byPlayer = OfEnemyPlayer(bot, unitFacts.friendly ? aura->GetCaster() : unit);
        facts.cameBack =
            facts.byPlayer && removed.CameBack(unit->GetGUID().GetRawValue(), info->Id, AgeMs(aura), nowMs);
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            AuraEffect const* const effect = aura->GetEffect(i);
            if (!effect)
                continue;
            int32 const ticksLeft = effect->IsPeriodic() ? effect->GetTotalTicks() - int32(effect->GetTickNumber()) : 0;
            facts.effects[i] = DispelRules::EffectFacts{static_cast<uint32>(effect->GetAuraType()), effect->GetAmount(),
                                                        ticksLeft > 0 ? static_cast<uint32>(ticksLeft) : 0};
            facts.mechanics |= info->GetEffectMechanicMask(i);
        }
        DispelRules::Tier const tier = DispelRules::AuraTier(facts, unitFacts, info->Dispel, readyFrees, restAllowed);
        odds[info->Dispel].Want(tier, facts.byPlayer);
        if (!(dispelMask & (1u << info->Dispel)))
            continue;
        if (oldest && tier != DispelRules::Tier::None &&
            (!*oldest || (tier != worst ? DispelRules::Worse(worst, tier) == tier
                                        : aura->GetApplyTime() < (*oldest)->GetApplyTime())))
            *oldest = aura;
        worst = DispelRules::Worse(worst, tier);
        if (worst == DispelRules::Tier::Control && !oldest)
            break;
    }
    if (!spell || worst == DispelRules::Tier::None)
        return worst;

    bool ofPlayers = false;
    float value = 0.0f;
    for (uint32 type = 0; type < odds.size(); ++type)
        if (odds[type].all)
        {
            ofPlayers = ofPlayers || odds[type].ofPlayers;
            value += odds[type].Value(std::max<uint32>(Takes(spell, type), 1));
        }
    return DispelRules::Pays(worst, ofPlayers, value,
                             Tune::Value(botAI, unitFacts.friendly ? Tune::Key::Try12 : Tune::Key::Try11, DispelRules::LEAST_VALUE)) ? worst : DispelRules::Tier::None;
}
}  // namespace

DispelRules::Tier WorstTier(PlayerbotAI* botAI, Unit* unit, uint32 dispelType, SpellInfo const* spell,
                            uint64 readyFrees)
{
    return dispelType < 32 ? Walk(botAI, unit, 1u << dispelType, readyFrees, nullptr, spell) : DispelRules::Tier::None;
}

Aura const* WorstAura(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask)
{
    Aura const* oldest = nullptr;
    Walk(botAI, unit, dispelMask, 0, &oldest, nullptr);
    return oldest;
}

Seen See(PlayerbotAI* botAI, SpellInfo const* spell, Unit* unit)
{
    Seen seen;
    if (unit && unit->IsPlayer() && IsMark(spell))
        seen.mark = spell->Id;
    uint32 const types = DispelTypes(spell);
    Unit::VisibleAuraMap const* const visible = types && unit ? unit->GetVisibleAuras() : nullptr;
    if (!visible)
        return seen;

    seen.dispels = true;
    bool const friendly = UnitOf(botAI->GetBot(), unit).friendly;
    for (auto const& [slot, application] : *visible)
        if (application && application->IsPositive() != friendly && seen.count < seen.spells.size())
            if (SpellInfo const* const info = application->GetBase()->GetSpellInfo(); info->GetDispelMask() & types)
                seen.spells[seen.count++] = info->Id;
    return seen;
}

void Remember(PlayerbotAI* botAI, Seen const& seen, Unit* unit)
{
    if (!seen.dispels && !seen.mark)
        return;
    DispelRules::Removed& removed = RemovedBy(botAI);
    uint32 const nowMs = getMSTime();
    // Not when it missed
    if (seen.mark && unit->HasAura(seen.mark, botAI->GetBot()->GetGUID()))
        removed.NoteMark(unit->GetGUID().GetRawValue(), seen.mark, nowMs);
    if (!seen.dispels)
        return;
    removed.Cast(nowMs);
    for (uint8 i = 0; i < seen.count; ++i)
        removed.Note(unit->GetGUID().GetRawValue(), seen.spells[i], nowMs);
}

bool MarkWaits(PlayerbotAI* botAI, uint32 spellId, Unit* unit)
{
    SpellInfo const* const info = OfEnemyPlayer(botAI->GetBot(), unit) ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info || !IsMark(info))
        return false;
    ObjectGuid const marked(RemovedBy(botAI).MarkWaitsFor(spellId, getMSTime()));
    Unit* const last = marked ? ObjectAccessor::GetUnit(*botAI->GetBot(), marked) : nullptr;
    return last && last->IsAlive();
}
}  // namespace DispelFacts
