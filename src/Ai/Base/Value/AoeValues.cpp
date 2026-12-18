/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AoeValues.h"

#include <cstdlib>

#include "Playerbots.h"
#include "ServerFacade.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace
{
float ConeDegrees(Targets target)
{
    switch (target)
    {
        case TARGET_UNIT_CONE_ENEMY_24:
            return 24.0f;
        case TARGET_UNIT_CONE_ENEMY_54:
            return 54.0f;
        case TARGET_UNIT_CONE_ENEMY_104:
            return 104.0f;
        default:
            return AreaRules::CONE_DEFAULT_DEG;
    }
}
}  // namespace

AreaRules::Shape AreaShapeOf(Unit* caster, SpellInfo const* spellInfo)
{
    AreaRules::SpellView view;
    if (!spellInfo)
        return AreaRules::ShapeOf(view);

    view.damageClass = spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED  ? AreaRules::DamageClass::Ranged
                       : spellInfo->DmgClass == SPELL_DAMAGE_CLASS_MELEE ? AreaRules::DamageClass::Melee
                                                                         : AreaRules::DamageClass::Magic;
    view.jumpDistance = spellInfo->JumpDistance;
    view.chainFromCaster = spellInfo->HasAttribute(SPELL_ATTR2_CHAIN_FROM_CASTER);
    view.bouncyChain = spellInfo->HasAttribute(SPELL_ATTR4_BOUNCY_CHAIN_MISSILES);
    if (SpellCone const* cone = sSpellMgr->GetSpellCone(spellInfo->Id))
        view.coneOverrideDeg = static_cast<float>(cone->cone_degrees);
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS && i < view.effects.size(); ++i)
    {
        SpellEffectInfo const& effect = spellInfo->Effects[i];
        if (!effect.Effect)
            continue;
        AreaRules::EffectView& e = view.effects[i];
        e.present = true;
        for (SpellImplicitTargetInfo const* target : {&effect.TargetA, &effect.TargetB})
        {
            SpellTargetSelectionCategories const category = target->GetSelectionCategory();
            if (category == TARGET_SELECT_CATEGORY_CONE)
            {
                e.category = AreaRules::Category::Cone;
                e.coneDeg = ConeDegrees(target->GetTarget());
            }
            else if (category == TARGET_SELECT_CATEGORY_AREA && e.category == AreaRules::Category::Other)
                e.category = AreaRules::Category::Area;
        }
        e.persistentArea = effect.Effect == SPELL_EFFECT_PERSISTENT_AREA_AURA;
        e.radius = effect.HasRadius() ? effect.CalcRadius(caster) : 0.0f;
        e.chainTargets = effect.ChainTarget;
        e.chainHeal = effect.TargetA.GetTarget() == TARGET_UNIT_TARGET_CHAINHEAL_ALLY;
    }
    return AreaRules::ShapeOf(view);
}

bool AreaIsCone(SpellInfo const* spellInfo)
{
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        SpellEffectInfo const& effect = spellInfo->Effects[i];
        if (effect.Effect && (effect.TargetA.GetSelectionCategory() == TARGET_SELECT_CATEGORY_CONE ||
                              effect.TargetB.GetSelectionCategory() == TARGET_SELECT_CATEGORY_CONE))
            return true;
    }
    return false;
}

GuidVector AreaBystandersValue::Calculate()
{
    GuidVector creatures;
    for (ObjectGuid const guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("possible targets")->Get())
        if (guid.IsCreatureOrVehicle())
            creatures.push_back(guid);
    return creatures;
}

ObjectGuid AreaGroundValue::Calculate()
{
    uint32 const spellId = static_cast<uint32>(std::strtoul(qualifier.c_str(), nullptr, 10));
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return ObjectGuid::Empty;

    AreaRules::Shape const shape = AreaShapeOf(bot, spellInfo);
    float const range = spellInfo->GetMaxRange(false, bot);
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    GuidVector const& attackers = context->GetValue<GuidVector>("attackers")->RefGet();
    std::vector<AreaRules::Candidate> candidates;
    std::vector<ObjectGuid> guids;
    candidates.reserve(attackers.size());
    guids.reserve(attackers.size());
    for (ObjectGuid const guid : attackers)
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive())
            continue;
        AreaRules::Candidate c;
        c.pos = {unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()};
        c.size = unit->GetObjectSize();
        c.botDistance = bot->GetDistance(unit);
        c.inRange = c.botDistance <= range;
        c.botTarget = unit == target;
        candidates.push_back(c);
        guids.push_back(guid);
    }
    std::size_t const best = AreaRules::BestGround(candidates, shape.radius);
    return best == AreaRules::NO_PLACE ? ObjectGuid::Empty : guids[best];
}

GuidVector FindMaxDensity(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    GuidVector units = *botAI->GetAiObjectContext()->GetValue<GuidVector>("possible targets");

    std::map<ObjectGuid, GuidVector> groups;
    uint32 maxCount = 0;
    ObjectGuid maxGroup;
    for (GuidVector::iterator i = units.begin(); i != units.end(); ++i)
    {
        Unit* unit = botAI->GetUnit(*i);
        if (!unit)
            continue;

        for (GuidVector::iterator j = units.begin(); j != units.end(); ++j)
        {
            Unit* other = botAI->GetUnit(*j);
            if (!other)
                continue;

            float d = ServerFacade::instance().GetDistance2d(unit, other);
            if (ServerFacade::instance().IsDistanceLessOrEqualThan(d, sPlayerbotAIConfig.AoeRadius * 2))
                groups[*i].push_back(*j);
        }

        if (maxCount < groups[*i].size())
        {
            maxCount = groups[*i].size();
            maxGroup = *i;
        }
    }

    if (!maxCount)
        return GuidVector();

    return groups[maxGroup];
}

WorldLocation AoePositionValue::Calculate()
{
    GuidVector group = FindMaxDensity(bot);
    if (group.empty())
        return WorldLocation();

    // Note: don't know where these values come from or even used.
    float x1 = 0.f;
    float y1 = 0.f;
    float x2 = 0.f;
    float y2 = 0.f;
    for (GuidVector::iterator i = group.begin(); i != group.end(); ++i)
    {
        Unit* unit = GET_PLAYERBOT_AI(bot)->GetUnit(*i);
        if (!unit)
            continue;

        if (i == group.begin() || x1 > unit->GetPositionX())
            x1 = unit->GetPositionX();

        if (i == group.begin() || x2 < unit->GetPositionX())
            x2 = unit->GetPositionX();

        if (i == group.begin() || y1 > unit->GetPositionY())
            y1 = unit->GetPositionY();

        if (i == group.begin() || y2 < unit->GetPositionY())
            y2 = unit->GetPositionY();
    }

    float x = (x1 + x2) / 2;
    float y = (y1 + y2) / 2;
    float z = bot->GetPositionZ() + CONTACT_DISTANCE;
    ;
    bot->UpdateAllowedPositionZ(x, y, z);
    return WorldLocation(bot->GetMapId(), x, y, z, 0);
}

uint8 AoeCountValue::Calculate() { return FindMaxDensity(bot).size(); }

bool HasAreaDebuffValue::Calculate()
{
    for (uint32 auraType = SPELL_AURA_BIND_SIGHT; auraType < TOTAL_AURAS; auraType++)
    {
        Unit::AuraEffectList const& auras = botAI->GetBot()->GetAuraEffectsByType((AuraType)auraType);

        if (auras.empty())
            continue;

        for (AuraEffect const* aurEff : auras)
        {
            SpellInfo const* proto = aurEff->GetSpellInfo();

            if (!proto)
                continue;

            uint32 trigger_spell_id = proto->Effects[aurEff->GetEffIndex()].TriggerSpell;
            if (trigger_spell_id == 29767)  // Overload
            {
                return true;
            }
            else
            {
                return (!proto->IsPositive() && aurEff->IsPeriodic() && proto->HasAreaAuraEffect());
            }
        }
    }

    return false;
}

Aura* AreaDebuffValue::Calculate()
{
    // Unit::AuraApplicationMap& map = bot->GetAppliedAuras();
    Unit::AuraEffectList const& aurasPeriodicDamage = bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE);
    Unit::AuraEffectList const& aurasPeriodicDamagePercent =
        bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_DAMAGE_PERCENT);
    Unit::AuraEffectList const& aurasPeriodicTriggerSpell =
        bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL);
    Unit::AuraEffectList const& aurasPeriodicTriggerWithValueSpell =
        bot->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE);
    Unit::AuraEffectList const& aurasDummy = bot->GetAuraEffectsByType(SPELL_AURA_DUMMY);
    for (Unit::AuraEffectList const& list : {aurasPeriodicDamage, aurasPeriodicDamagePercent, aurasPeriodicTriggerSpell,
                                             aurasPeriodicTriggerWithValueSpell, aurasDummy})
    {
        for (auto i = list.begin(); i != list.end(); ++i)
        {
            AuraEffect* aurEff = *i;
            if (!aurEff)
                continue;
            Aura* aura = aurEff->GetBase();
            if (!aura)
                continue;
            AuraObjectType type = aura->GetType();
            bool isPositive = aura->GetSpellInfo()->IsPositive();
            if (type == DYNOBJ_AURA_TYPE && !isPositive)
            {
                DynamicObject* dynOwner = aura->GetDynobjOwner();
                if (!dynOwner)
                {
                    continue;
                }
                // float radius = dynOwner->GetRadius();
                // if (radius > 12.0f)
                //     continue;
                return aura;
            }
        }
    }
    return nullptr;
}
