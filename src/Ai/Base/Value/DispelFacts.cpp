/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DispelFacts.h"

#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "TargetTrial.h"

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
    return DispelRules::RestAllowed(bot->GetMaxPower(POWER_MANA) > 0, bot->GetPowerPct(POWER_MANA));
}

namespace
{
// WorstTier's and WorstAura's one walk. With oldest it goes on after a control and names the aura
DispelRules::Tier Walk(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask, uint64 readyFrees, Aura const** oldest)
{
    Player* const bot = botAI->GetBot();
    if (!bot || !unit || !unit->IsAlive())
        return DispelRules::Tier::None;
    Unit::VisibleAuraMap const* const visible = unit->GetVisibleAuras();
    if (!visible || visible->empty())
        return DispelRules::Tier::None;

    DispelRules::UnitFacts const unitFacts = UnitOf(bot, unit);
    bool const restAllowed = RestAllowed(bot) && !TargetTrial::Quiet(botAI);
    DispelRules::Tier worst = DispelRules::Tier::None;
    for (auto const& [slot, application] : *visible)
    {
        Aura* const aura = application ? application->GetBase() : nullptr;
        if (!aura || aura->IsPassive() || aura->IsRemoved() ||
            DispelRules::BelowFloor(aura->GetDuration(), sPlayerbotAIConfig.DispelAuraDuration))
            continue;
        SpellInfo const* const info = aura->GetSpellInfo();
        if (!info || info->Dispel >= 32 || !(dispelMask & (1u << info->Dispel)) ||
            !botAI->canDispel(info, info->Dispel))
            continue;

        DispelRules::AuraFacts facts;
        facts.leftMs = aura->GetDuration();
        facts.spellMechanic = info->Mechanic;
        facts.positive = application->IsPositive();
        facts.owned = aura->GetOwner() == unit;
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
        if (oldest && tier != DispelRules::Tier::None &&
            (!*oldest || (tier != worst ? DispelRules::Worse(worst, tier) == tier
                                        : aura->GetApplyTime() < (*oldest)->GetApplyTime())))
            *oldest = aura;
        worst = DispelRules::Worse(worst, tier);
        if (worst == DispelRules::Tier::Control && !oldest)
            break;
    }
    return worst;
}
}  // namespace

DispelRules::Tier WorstTier(PlayerbotAI* botAI, Unit* unit, uint32 dispelType, uint64 readyFrees)
{
    return dispelType < 32 ? Walk(botAI, unit, 1u << dispelType, readyFrees, nullptr) : DispelRules::Tier::None;
}

Aura const* WorstAura(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask)
{
    Aura const* oldest = nullptr;
    Walk(botAI, unit, dispelMask, 0, &oldest);
    return oldest;
}
}  // namespace DispelFacts
