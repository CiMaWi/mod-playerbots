/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AoeValues.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <list>
#include <utility>

#include "CellImpl.h"
#include "CombatTarget.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupClaimsBot.h"
#include "HiddenMemory.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "Spell.h"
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

// An effect that damages an enemy: a damage or leech effect, or an aura of periodic damage, leech or triggered spell,
// on a negative effect (CF.301: Blizzard's, Volley's and Rain of Fire's trigger aura sits on the caster; their own
// area carries a dummy or a slow)
bool Damages(SpellInfo const* spellInfo, uint8 i)
{
    SpellEffectInfo const& effect = spellInfo->Effects[i];
    if (!effect.Effect || spellInfo->IsPositiveEffect(i))
        return false;
    switch (effect.Effect)
    {
        case SPELL_EFFECT_SCHOOL_DAMAGE:
        case SPELL_EFFECT_WEAPON_DAMAGE:
        case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL:
        case SPELL_EFFECT_NORMALIZED_WEAPON_DMG:
        case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE:
        case SPELL_EFFECT_HEALTH_LEECH:
        case SPELL_EFFECT_POWER_BURN:
            return true;
        default:
            break;
    }
    if (!effect.IsAura())
        return false;
    switch (effect.ApplyAuraName)
    {
        case SPELL_AURA_PERIODIC_DAMAGE:
        case SPELL_AURA_PERIODIC_DAMAGE_PERCENT:
        case SPELL_AURA_PERIODIC_LEECH:
        case SPELL_AURA_PERIODIC_TRIGGER_SPELL:
            return true;
        default:
            return false;
    }
}

bool AnyDamage(SpellInfo const* spellInfo)
{
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (Damages(spellInfo, i))
            return true;
    return false;
}

// Which effects a spell's view keeps: all, those that damage an enemy, or for a triggered spell (CF.172 (2)) those that
// damage or pick enemies (the search for Starfall's stars is a dummy effect)
enum class Keep : uint8
{
    All,
    Damage,
    DamageOrEnemies
};

bool Kept(SpellInfo const* spellInfo, uint8 i, Keep keep)
{
    if (keep == Keep::All)
        return true;
    if (Damages(spellInfo, i))
        return true;
    SpellEffectInfo const& effect = spellInfo->Effects[i];
    return keep == Keep::DamageOrEnemies &&
           (effect.TargetA.GetCheckType() == TARGET_CHECK_ENEMY || effect.TargetB.GetCheckType() == TARGET_CHECK_ENEMY);
}

// CF.172 (1): the core widens a cone and an area around its source or the caster by the caster's leeway
// (Spell::SelectImplicitConeTargets, SelectImplicitAreaTargets), which a player's run speed always grants
bool LeewayWidens(SpellEffectInfo const& effect)
{
    for (SpellImplicitTargetInfo const* target : {&effect.TargetA, &effect.TargetB})
    {
        if (target->GetSelectionCategory() == TARGET_SELECT_CATEGORY_CONE)
            return true;
        switch (target->GetTarget())
        {
            case TARGET_UNIT_SRC_AREA_ENEMY:
            case TARGET_UNIT_CASTER_AREA_PARTY:
            case TARGET_UNIT_CASTER_AREA_RAID:
                return true;
            default:
                break;
        }
    }
    return false;
}

// The spell's effects as AreaRules::ShapeOf reads them
AreaRules::SpellView ViewOf(Unit* caster, SpellInfo const* spellInfo, Keep keep)
{
    AreaRules::SpellView view;
    if (!spellInfo)
        return view;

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
        if (!effect.Effect || !Kept(spellInfo, i, keep))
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
        if (caster && e.radius > 0.0f && LeewayWidens(effect))
            e.radius += caster->GetLeewayBonusRadius();
        // a glyph's added targets (Glyph of Maul): the core adds the caster's modifier before its search
        // (Spell::SelectImplicitChainTargets); no Spell given, so no charge is taken
        uint32 chain = effect.ChainTarget;
        if (Player* const modOwner = caster ? caster->GetSpellModOwner() : nullptr)
            modOwner->ApplySpellMod(spellInfo->Id, SPELLMOD_JUMP_TARGETS, chain);
        e.chainTargets = chain;
        e.chainHeal = effect.TargetA.GetTarget() == TARGET_UNIT_TARGET_CHAINHEAL_ALLY;
    }
    return view;
}

AreaRules::Reference ReferenceOf(SpellImplicitTargetInfo const& target)
{
    // CF.301 (2): a channel's target is the channel cast's own (the core's table names the caster for 76)
    if (target.GetTarget() == TARGET_DEST_CHANNEL_TARGET)
        return AreaRules::Reference::Dest;
    if (target.GetTarget() == TARGET_UNIT_CHANNEL_TARGET)
        return AreaRules::Reference::Target;
    switch (target.GetReferenceType())
    {
        case TARGET_REFERENCE_TYPE_CASTER:
            return AreaRules::Reference::Caster;
        case TARGET_REFERENCE_TYPE_TARGET:
            return AreaRules::Reference::Target;
        case TARGET_REFERENCE_TYPE_LAST:
            return AreaRules::Reference::Last;
        case TARGET_REFERENCE_TYPE_SRC:
            return AreaRules::Reference::Src;
        case TARGET_REFERENCE_TYPE_DEST:
            return AreaRules::Reference::Dest;
        default:
            return AreaRules::Reference::None;
    }
}

// The effect's target that makes its area: its area or cone target, else its first (a persistent area's place, a
// chain's first unit)
SpellImplicitTargetInfo const& AreaTargetOf(SpellEffectInfo const& effect)
{
    SpellTargetSelectionCategories const b = effect.TargetB.GetSelectionCategory();
    return b == TARGET_SELECT_CATEGORY_AREA || b == TARGET_SELECT_CATEGORY_CONE ? effect.TargetB : effect.TargetA;
}

// The effect's own centre: the reference of its area target (AreaTargetOf), and that of its other target where that one
// sets the source or the destination
spec::Centre EffectCentre(SpellEffectInfo const& effect)
{
    SpellImplicitTargetInfo const* const area = &AreaTargetOf(effect);
    SpellImplicitTargetInfo const* const other = area == &effect.TargetA ? &effect.TargetB : &effect.TargetA;
    SpellTargetObjectTypes const placeType = other->GetObjectType();
    bool const sets = placeType == TARGET_OBJECT_TYPE_SRC || placeType == TARGET_OBJECT_TYPE_DEST;
    return AreaRules::SpellCentre(ReferenceOf(*area), sets ? ReferenceOf(*other) : AreaRules::Reference::None);
}

// The spell an effect triggers: a trigger-spell effect, or a periodic trigger aura on the caster
SpellInfo const* TriggeredBy(SpellInfo const* spellInfo, uint8 i)
{
    SpellEffectInfo const& effect = spellInfo->Effects[i];
    bool const triggers =
        effect.Effect == SPELL_EFFECT_TRIGGER_SPELL ||
        (effect.ApplyAuraName == SPELL_AURA_PERIODIC_TRIGGER_SPELL && effect.TargetA.GetTarget() == TARGET_UNIT_CASTER);
    return triggers && effect.TriggerSpell ? sSpellMgr->GetSpellInfo(effect.TriggerSpell) : nullptr;
}

// The first spell of the totem an effect summons, which the core casts when the totem stands (Totem::InitSummon)
SpellInfo const* TotemSpellOf(SpellInfo const* spellInfo)
{
    for (SpellEffectInfo const& effect : spellInfo->Effects)
    {
        if (effect.Effect != SPELL_EFFECT_SUMMON)
            continue;
        SummonPropertiesEntry const* const properties = sSummonPropertiesStore.LookupEntry(effect.MiscValueB);
        if (!properties || properties->Type != SUMMON_TYPE_TOTEM)
            continue;
        if (CreatureTemplate const* const totem = sObjectMgr->GetCreatureTemplate(effect.MiscValue))
            return totem->spells[0] ? sSpellMgr->GetSpellInfo(totem->spells[0]) : nullptr;
    }
    return nullptr;
}

// The levels of triggered spells a spell without an area of its own is followed (CF.172 (2): Starfall's stars)
constexpr uint8 TRIGGER_LEVELS = 2;

// The spell whose area a cast makes (CF.172 (2), CF.301) and its view: the spell itself when its effects make an area
// (damageOnly: those that damage), else the first spell its effects trigger whose view makes one, followed at most
// TRIGGER_LEVELS levels (damageOnly: the effects that damage or pick enemies). A totem's spell is the first such level
// (Magma Totem: its passive, then its pulse; damageOnly: the effects that damage alone, for a totem that only taunts or
// slows breaks no control). nullptr for no area
SpellInfo const* AreaSpellOf(Unit* caster, SpellInfo const* spellInfo, bool damageOnly, AreaRules::SpellView& view)
{
    if (!spellInfo)
        return nullptr;
    AreaRules::SpellView const own = ViewOf(caster, spellInfo, damageOnly ? Keep::Damage : Keep::All);
    if (AreaRules::ShapeOf(own).kind != AreaRules::ShapeKind::Default)
    {
        view = own;
        return spellInfo;
    }
    std::array<SpellInfo const*, MAX_SPELL_EFFECTS * MAX_SPELL_EFFECTS> level{};
    std::size_t count = 0;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        if (SpellInfo const* const triggered = TriggeredBy(spellInfo, i))
            level[count++] = triggered;
    SpellInfo const* const totemSpell = count ? nullptr : TotemSpellOf(spellInfo);
    if (totemSpell)
        level[count++] = totemSpell;
    Keep const keep = !damageOnly ? Keep::All : totemSpell ? Keep::Damage : Keep::DamageOrEnemies;
    for (uint8 depth = 0; depth < TRIGGER_LEVELS; ++depth)
    {
        std::array<SpellInfo const*, MAX_SPELL_EFFECTS * MAX_SPELL_EFFECTS> next{};
        std::size_t nextCount = 0;
        for (std::size_t k = 0; k < count; ++k)
        {
            AreaRules::SpellView const found = ViewOf(caster, level[k], keep);
            if (AreaRules::ShapeOf(found).kind != AreaRules::ShapeKind::Default)
            {
                view = found;
                return level[k];
            }
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS && nextCount < next.size(); ++i)
                if (SpellInfo const* const triggered = TriggeredBy(level[k], i))
                    next[nextCount++] = triggered;
        }
        level = next;
        count = nextCount;
    }
    return nullptr;
}

// The spell whose area a cast makes and its first effect that makes one (MAX_SPELL_EFFECTS: a trap's circle)
struct AreaSource
{
    SpellInfo const* spell = nullptr;
    uint8 effect = MAX_SPELL_EFFECTS;
};

// The shape of the spell's area (AreaSpellOf) and the centre of the first effect that makes one; false for the
// default shape (no area)
bool ShapeAndCentre(Unit* caster, SpellInfo const* spellInfo, bool damageOnly, AreaRules::Shape& shape,
                    spec::Centre& centre, AreaSource& source)
{
    AreaRules::SpellView view;
    SpellInfo const* const areaSpell = AreaSpellOf(caster, spellInfo, damageOnly, view);
    shape = AreaRules::ShapeOf(view);
    if (!areaSpell || shape.kind == AreaRules::ShapeKind::Default)
        return false;
    source.spell = areaSpell;
    centre = spec::Centre::Self;
    for (uint8 i = 0; i < view.effects.size(); ++i)
    {
        AreaRules::EffectView const& e = view.effects[i];
        if (e.present && (e.category != AreaRules::Category::Other || e.persistentArea || e.chainTargets > 1))
        {
            centre = EffectCentre(areaSpell->Effects[i]);
            source.effect = i;
            break;
        }
    }
    return true;
}

// CastAreaOf, with the spell and effect whose area it is
bool PlaceArea(Player* bot, SpellInfo const* spellInfo, Unit* target, AreaRules::Point const* point, bool damageOnly,
               AreaRules::Area& area, AreaSource& source)
{
    if (!spellInfo)
        return false;
    AreaRules::Point const self = AreaPointOf(bot);
    if (GroupClaims::Trap const trap = GroupClaims::TrapSpellOf(spellInfo); trap.spell)
    {
        if (damageOnly && !AnyDamage(trap.spell))
            return false;
        AreaRules::Shape const own = AreaShapeOf(bot, trap.spell);
        area.shape = AreaRules::Shape{};
        area.shape.kind = AreaRules::ShapeKind::Circle;
        area.shape.radius = std::max(trap.reach, own.kind == AreaRules::ShapeKind::Circle ? own.radius : 0.0f);
        area.centre = self;
        area.facing = 0.0f;
        source.spell = trap.spell;
        return true;
    }

    AreaRules::Shape shape;
    spec::Centre centre = spec::Centre::Self;
    if (!ShapeAndCentre(bot, spellInfo, damageOnly, shape, centre, source))
        return false;
    AreaRules::Point const aim = target ? AreaPointOf(target) : point ? *point : self;
    AreaRules::Centres at;
    at.self = &self;
    at.target = target || point ? &aim : nullptr;
    at.ground = point ? point : (target ? &aim : nullptr);
    float const facing = target && target != bot ? bot->GetAngle(target)
                         : point                 ? bot->GetAngle(point->x, point->y)
                                                 : bot->GetOrientation();
    return AreaRules::Place(shape, centre, at, facing, area);
}
}  // namespace

AreaRules::Shape AreaShapeOf(Unit* caster, SpellInfo const* spellInfo)
{
    AreaRules::SpellView view;
    AreaSpellOf(caster, spellInfo, false, view);
    return AreaRules::ShapeOf(view);
}

AreaRules::Point AreaPointOf(WorldObject const* object)
{
    return {object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()};
}

bool CastAreaOf(Player* bot, SpellInfo const* spellInfo, Unit* target, AreaRules::Point const* point, bool damageOnly,
                AreaRules::Area& area)
{
    AreaSource source;
    return PlaceArea(bot, spellInfo, target, point, damageOnly, area, source);
}

Unit* GroundPlaceOf(PlayerbotAI* botAI, SpellInfo const* spellInfo, Unit* target)
{
    if (!botAI || !spellInfo || !target || target == botAI->GetBot() ||
        target != botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get())
        return target;
    ObjectGuid const best =
        botAI->GetAiObjectContext()->GetValue<ObjectGuid>("area ground", static_cast<int32>(spellInfo->Id))->Get();
    Unit* const unit = botAI->GetUnit(best);
    return unit && botAI->GetBot()->CanSeeOrDetect(unit) ? unit : target;
}

std::uint8_t HeldInCastArea(PlayerbotAI* botAI, SpellInfo const* spellInfo, Unit* target, AreaRules::Point const* point,
                            std::uint8_t cap, HeldInArea& found)
{
    found = HeldInArea{};
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !spellInfo)
        return 0;
    Unit* at = target;
    if (target && !point && (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION))
        at = GroundPlaceOf(botAI, spellInfo, target);
    AreaSource source;
    if (!PlaceArea(bot, spellInfo, at, point, true, found.area, source))
        return 0;
    found.placed = true;

    // The core's search (Spell::SelectImplicitAreaTargets, SearchChainTargets): a circle at its centre, a chain's
    // first jump round its first target; a cone as a circle round the bot, its angle read toward the target by
    // Contains (WorldObjectSpellConeTargetCheck reads the bot's facing now; the press turns to the target first)
    AreaRules::Shape const& shape = found.area.shape;
    bool const cone = shape.kind == AreaRules::ShapeKind::Cone;
    SpellTargetReferenceTypes reference = TARGET_REFERENCE_TYPE_CASTER;
    ConditionList* conditions = nullptr;
    if (source.effect < MAX_SPELL_EFFECTS)
    {
        SpellEffectInfo const& effect = source.spell->Effects[source.effect];
        if (!cone)
            reference = AreaTargetOf(effect).GetReferenceType();
        conditions = effect.ImplicitTargetConditions;
    }
    Position const centre(found.area.centre.x, found.area.centre.y, found.area.centre.z);
    std::list<WorldObject*> objects;
    Acore::WorldObjectSpellAreaTargetSearchReason const reason =
        shape.kind == AreaRules::ShapeKind::Chain ? Acore::WorldObjectSpellAreaTargetSearchReason::Chain
                                                  : Acore::WorldObjectSpellAreaTargetSearchReason::Area;
    Acore::WorldObjectSpellAreaTargetCheck check(shape.radius, &centre, bot, bot, source.spell, TARGET_CHECK_ENEMY,
                                                 conditions, reason, reference);
    Acore::WorldObjectListSearcher<Acore::WorldObjectSpellAreaTargetCheck> searcher(
        bot, objects, check, GRID_MAP_TYPE_MASK_CREATURE | GRID_MAP_TYPE_MASK_PLAYER);
    Cell::VisitObjects(centre.GetPositionX(), centre.GetPositionY(), bot->GetMap(), searcher, shape.radius);

    std::size_t const most = std::min<std::size_t>(cap, found.units.size());
    for (WorldObject* const object : objects)
    {
        if (found.count >= most)
            break;
        Unit* const unit = object->ToUnit();
        // A refusal for a unit the bot does not see would tell of it
        if (!unit || !HiddenMemory::Perceives(bot, unit))
            continue;
        if (!unit->IsAlive() || !CombatTarget::BreakableControl(botAI, unit))
            continue;
        if (cone &&
            !AreaRules::Contains(found.area, AreaPointOf(unit), unit->GetObjectSize(), unit->GetBoundaryRadius()))
            continue;
        found.units[found.count++] = unit;
    }
    return found.count;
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
