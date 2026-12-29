/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FightAreas.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "Action.h"
#include "AiObjectContext.h"
#include "CellImpl.h"
#include "DynamicObject.h"
#include "Engine.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Multiplier.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace FightAreas
{
namespace
{
using FightAreaRules::Hit;

bool Listed(std::uint32_t spellId) { return sPlayerbotAIConfig.AoeAvoidSpellWhitelist.count(spellId) > 0; }

float Sum(float dps, float more) { return std::min(dps + more, FightAreaRules::UNKNOWN_DPS); }

// A periodic trigger's strike: the triggered spell's school damage once every period; unknown without one
float TriggerDps(std::uint32_t triggerId, Unit const* caster, std::uint32_t periodMs)
{
    SpellInfo const* strike = sSpellMgr->GetSpellInfo(triggerId);
    float damage = 0.0f;
    for (std::uint8_t i = 0; strike && i < MAX_SPELL_EFFECTS; ++i)
        if (strike->Effects[i].Effect == SPELL_EFFECT_SCHOOL_DAMAGE)
            damage += static_cast<float>(strike->Effects[i].CalcValue(caster));
    return FightAreaRules::StrikeDps(damage, periodMs);
}

// A ground area's damage per second to the bot, summed over the spell's effects that harm periodically; harms: the
// spell has one (a persistent area aura of periodic damage, percent damage, a periodic trigger or a dummy)
float GroundDps(SpellInfo const* spell, Unit const* caster, Player* bot, bool& harms)
{
    float dps = 0.0f;
    for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = spell->Effects[i];
        if (effect.Effect != SPELL_EFFECT_PERSISTENT_AREA_AURA)
            continue;
        float const amount = static_cast<float>(effect.CalcValue(caster));
        switch (effect.ApplyAuraName)
        {
            case SPELL_AURA_PERIODIC_DAMAGE:
                dps = Sum(dps, FightAreaRules::PeriodicDps(amount, effect.Amplitude));
                break;
            case SPELL_AURA_PERIODIC_DAMAGE_PERCENT:
                dps = Sum(
                    dps, FightAreaRules::PercentDps(amount, static_cast<float>(bot->GetMaxHealth()), effect.Amplitude));
                break;
            case SPELL_AURA_PERIODIC_TRIGGER_SPELL:
            case SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE:
                dps = Sum(dps, TriggerDps(effect.TriggerSpell, caster, effect.Amplitude));
                break;
            case SPELL_AURA_DUMMY:
                dps = Sum(dps, FightAreaRules::UnknownDps());
                break;
            default:
                continue;
        }
        harms = true;
    }
    return dps;
}

std::size_t Grounds(Player* bot, Hit* out, std::size_t outMax)
{
    std::vector<WorldObject*> objects;
    Acore::AllWorldObjectsInRange check(bot, FightAreaRules::SEARCH_YARDS);
    Acore::WorldObjectListSearcher<Acore::AllWorldObjectsInRange> searcher(bot, objects, check,
                                                                           GRID_MAP_TYPE_MASK_DYNAMICOBJECT);
    Cell::VisitObjects(bot, searcher, FightAreaRules::SEARCH_YARDS);
    std::size_t n = 0;
    for (WorldObject* object : objects)
    {
        DynamicObject* dyn = object ? object->ToDynObject() : nullptr;
        if (!dyn || n == outMax || Listed(dyn->GetSpellId()))
            continue;
        Unit* caster = dyn->GetCaster();
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(dyn->GetSpellId());
        if (!caster || caster->IsFriendlyTo(bot) || !spell || spell->IsPositive())
            continue;
        bool harms = false;
        float const dps = GroundDps(spell, caster, bot, harms);
        if (harms)
            out[n++] = Hit{dyn->GetPositionX(), dyn->GetPositionY(), dyn->GetRadius(), dps, dyn->GetPositionZ()};
    }
    return n;
}

// Traps that stay after they fire, of no friendly owner (the value's), at the radius where the core fires them at the
// bot; a periodic damage aura's damage, else the strike once every cooldown
std::size_t Traps(PlayerbotAI* botAI, Player* bot, Hit* out, std::size_t outMax)
{
    std::size_t n = 0;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest trap with damage")->Get())
    {
        GameObject* go = n < outMax ? botAI->GetGameObject(guid) : nullptr;
        if (!go || !go->IsInWorld() || go->GetGoType() != GAMEOBJECT_TYPE_TRAP)
            continue;
        GameObjectTemplate const* info = go->GetGOInfo();
        if (!info || info->trap.type != 0 || !info->trap.spellId || Listed(info->trap.spellId))
            continue;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(info->trap.spellId);
        if (!spell || spell->IsPositive())
            continue;
        float periodic = 0.0f;
        float strike = 0.0f;
        bool hasPeriodic = false;
        for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& effect = spell->Effects[i];
            if (effect.Effect == SPELL_EFFECT_APPLY_AURA && effect.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE)
            {
                periodic = Sum(periodic,
                               FightAreaRules::PeriodicDps(static_cast<float>(effect.CalcValue()), effect.Amplitude));
                hasPeriodic = true;
            }
            else if (effect.Effect == SPELL_EFFECT_SCHOOL_DAMAGE)
                strike += static_cast<float>(effect.CalcValue());
        }
        float const dps = hasPeriodic ? periodic : FightAreaRules::StrikeDps(strike, info->trap.cooldown * 1000);
        float const radius = static_cast<float>(info->trap.diameter) / 2.0f + bot->GetCombatReach();
        out[n++] = Hit{go->GetPositionX(), go->GetPositionY(), radius, dps, go->GetPositionZ()};
    }
    return n;
}

// Unselectable units (the value's: unfriendly, within its range) whose periodic trigger strikes with school damage, at
// the strike's radius around the unit (the old detector's test, CF.116: a unit without the flag is skipped)
std::size_t Triggers(PlayerbotAI* botAI, Hit* out, std::size_t outMax)
{
    std::size_t n = 0;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("possible triggers")->Get())
    {
        Unit* unit = n < outMax ? botAI->GetUnit(guid) : nullptr;
        if (!unit || !unit->IsInWorld() || !unit->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
            continue;
        for (AuraType const type : {SPELL_AURA_PERIODIC_TRIGGER_SPELL, SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE})
            for (AuraEffect const* aura : unit->GetAuraEffectsByType(type))
            {
                SpellInfo const* auraSpell = aura ? aura->GetSpellInfo() : nullptr;
                SpellInfo const* strike =
                    auraSpell ? sSpellMgr->GetSpellInfo(auraSpell->Effects[aura->GetEffIndex()].TriggerSpell) : nullptr;
                if (!strike || Listed(strike->Id))
                    continue;
                for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS && n < outMax; ++i)
                {
                    if (strike->Effects[i].Effect != SPELL_EFFECT_SCHOOL_DAMAGE)
                        continue;
                    float const damage = static_cast<float>(strike->Effects[i].CalcValue(unit));
                    std::uint32_t const period = aura->GetAmplitude() > 0 ? aura->GetAmplitude() : 0;
                    out[n++] = Hit{unit->GetPositionX(), unit->GetPositionY(), strike->Effects[i].CalcRadius(),
                                   FightAreaRules::StrikeDps(damage, period), unit->GetPositionZ()};
                }
            }
    }
    return n;
}
}  // namespace

std::size_t FindAreas(PlayerbotAI* botAI, Player* bot, Hit* out, std::size_t outMax)
{
    if (!botAI || !bot || !out)
        return 0;
    std::size_t n = Grounds(bot, out, outMax);
    n += Traps(botAI, bot, out + n, outMax - n);
    n += Triggers(botAI, out + n, outMax - n);
    return n;
}

bool DangerAllowed(PlayerbotAI* botAI, Multiplier** vetoedBy)
{
    Engine* engine = botAI ? botAI->GetCurrentEngine() : nullptr;
    Action* action = engine ? botAI->GetAiObjectContext()->GetAction("avoid aoe") : nullptr;
    if (!action)
        return true;
    for (Multiplier* multiplier : engine->GetMultipliers())
        if (multiplier && multiplier->GetValue(action) <= 0.0f)
        {
            if (vetoedBy)
                *vetoedBy = multiplier;
            return false;
        }
    return true;
}
}  // namespace FightAreas
