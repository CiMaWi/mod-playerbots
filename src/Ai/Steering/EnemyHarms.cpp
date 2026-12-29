/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyHarms.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "AiObjectContext.h"
#include "Creature.h"
#include "EnemyHarmLearning.h"
#include "EstimatedLifetimeValue.h"
#include "FightAreaRules.h"
#include "GameTime.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "SmartScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace EnemyHarms
{
namespace
{
using namespace EnemyHarmRules;

static_assert(EFFECT_INSTAKILL == SPELL_EFFECT_INSTAKILL && EFFECT_SCHOOL_DAMAGE == SPELL_EFFECT_SCHOOL_DAMAGE);
static_assert(EFFECT_APPLY_AURA == SPELL_EFFECT_APPLY_AURA && EFFECT_HEALTH_LEECH == SPELL_EFFECT_HEALTH_LEECH);
static_assert(EFFECT_ENVIRONMENTAL_DAMAGE == SPELL_EFFECT_ENVIRONMENTAL_DAMAGE);
static_assert(EFFECT_WEAPON_DAMAGE_NOSCHOOL == SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL);
static_assert(EFFECT_WEAPON_PERCENT_DAMAGE == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE);
static_assert(EFFECT_WEAPON_DAMAGE == SPELL_EFFECT_WEAPON_DAMAGE);
static_assert(EFFECT_TRIGGER_SPELL == SPELL_EFFECT_TRIGGER_SPELL);
static_assert(EFFECT_NORMALIZED_WEAPON_DAMAGE == SPELL_EFFECT_NORMALIZED_WEAPON_DMG);
static_assert(EFFECT_APPLY_AREA_AURA_ENEMY == SPELL_EFFECT_APPLY_AREA_AURA_ENEMY);
static_assert(AURA_PERIODIC_DAMAGE == SPELL_AURA_PERIODIC_DAMAGE && AURA_PERIODIC_LEECH == SPELL_AURA_PERIODIC_LEECH);
static_assert(AURA_PERIODIC_DAMAGE_PERCENT == SPELL_AURA_PERIODIC_DAMAGE_PERCENT);
static_assert(TARGET_CASTER == TARGET_UNIT_CASTER && TARGET_ENEMY == TARGET_UNIT_TARGET_ENEMY);
static_assert(TARGET_SRC_AREA_ENEMY == TARGET_UNIT_SRC_AREA_ENEMY);
static_assert(TARGET_DEST_AREA_ENEMY == TARGET_UNIT_DEST_AREA_ENEMY);
static_assert(TARGET_DEST_OF_CASTER == TARGET_DEST_CASTER && TARGET_SRC_OF_CASTER == TARGET_SRC_CASTER);
static_assert(TARGET_ANY == TARGET_UNIT_TARGET_ANY && TARGET_DEST_OF_ENEMY == TARGET_DEST_TARGET_ENEMY);
static_assert(TARGET_DEST_OF_ANY == TARGET_DEST_TARGET_ANY);

KnownStrikes known;
thread_local RecentStrikes recent;

// A cast at a place this near its caster is one around it
constexpr float CENTRE_YARDS = 2.0f;

bool Listed(std::uint32_t spellId) { return sPlayerbotAIConfig.AoeAvoidSpellWhitelist.count(spellId) > 0; }

// The mean of the dice, so that two reads give one number
float MeanAmount(SpellEffectInfo const& from)
{
    float const dice = from.DieSides > 0 ? static_cast<float>(from.DieSides + 1) / 2.0f : 0.0f;
    return static_cast<float>(from.BasePoints) + dice;
}

EnemyHarmRules::Effect EffectOf(SpellEffectInfo const& from)
{
    EnemyHarmRules::Effect to;
    to.effect = from.Effect;
    to.aura = from.ApplyAuraName;
    to.targetA = from.TargetA.GetTarget();
    to.targetB = from.TargetB.GetTarget();
    to.radius = from.CalcRadius();
    to.amount = MeanAmount(from);
    to.periodMs = from.Amplitude;
    return to;
}

void Copy(SpellInfo const& info, SpellFacts& facts)
{
    facts.durationMs = static_cast<std::uint32_t>(std::max(info.GetDuration(), 0));
    for (std::size_t i = 0; i < facts.effects.size(); ++i)
        facts.effects[i] = EffectOf(info.Effects[i]);
}

// A spell's facts with those of the spells its effects cast at once
struct Facts
{
    SpellFacts spell;
    std::array<SpellFacts, MAX_SPELL_EFFECTS> next;

    explicit Facts(SpellInfo const& info)
    {
        Copy(info, spell);
        for (std::size_t i = 0; i < next.size(); ++i)
        {
            SpellInfo const* const cast = info.Effects[i].Effect == SPELL_EFFECT_TRIGGER_SPELL
                                              ? sSpellMgr->GetSpellInfo(info.Effects[i].TriggerSpell)
                                              : nullptr;
            if (!cast)
                continue;
            Copy(*cast, next[i]);
            spell.effects[i].triggered = &next[i];
        }
    }
    Facts(Facts const&) = delete;
    Facts& operator=(Facts const&) = delete;
};

float WeaponOf(Creature const* creature)
{
    return (creature->GetWeaponDamageRange(BASE_ATTACK, MINDAMAGE) +
            creature->GetWeaponDamageRange(BASE_ATTACK, MAXDAMAGE)) /
           2.0f;
}

// The spell a creature casts itself by this action, 0 for none; self: on itself
std::uint32_t OwnCast(SmartScriptHolder const& event, bool& self)
{
    self = event.GetTargetType() == SMART_TARGET_SELF || event.GetActionType() == SMART_ACTION_SELF_CAST;
    switch (event.GetActionType())
    {
        case SMART_ACTION_CAST:
        case SMART_ACTION_SELF_CAST:
            return event.action.cast.spell;
        case SMART_ACTION_CUSTOM_CAST:
            return event.action.castCustom.spell;
        default:
            return 0;
    }
}

// What the script's death event strikes around the creature: the widest circle, the strongest damage of its casts (a
// script holds one for each difficulty)
struct DeathScript
{
    SmartAIEventList const& events;
    Strike strike;
    std::vector<std::uint32_t> read;  // the events already read

    void Read()
    {
        for (SmartScriptHolder const& event : events)
            if (event.GetEventType() == SMART_EVENT_DEATH)
                Follow(event);
    }

    void Follow(SmartScriptHolder const& event)
    {
        if (std::find(read.begin(), read.end(), event.event_id) != read.end())
            return;
        read.push_back(event.event_id);
        bool self = false;
        std::uint32_t const spellId = OwnCast(event, self);
        SpellInfo const* const info = spellId && !Listed(spellId) ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (info)
        {
            Facts const facts(*info);
            if (Strike const one = StrikeOf(facts.spell, self, 0.0f))
                strike = Stronger(strike, one);
        }
        for (SmartScriptHolder const& next : events)
        {
            bool const linked = event.link && next.event_id == event.link && next.GetEventType() == SMART_EVENT_LINK;
            bool const hit =
                info && self && next.GetEventType() == SMART_EVENT_SPELLHIT && next.event.spellHit.spell == spellId;
            if (linked || hit)
                Follow(next);
        }
    }
};

void AddDeath(Creature const* enemy, Player const* bot, float yards, Harms& harms)
{
    Strike const strike = known.Find(DeathKey(enemy->GetEntry()));
    if (!Matters(yards, bot->GetPositionZ() - enemy->GetPositionZ(), strike.radius))
        return;
    Harm harm;
    harm.enemyId = enemy->GetGUID().GetRawValue();
    harm.kind = Kind::Death;
    harm.radius = strike.radius;
    harm.damage = DamageOf(strike, static_cast<float>(bot->GetMaxHealth()));
    harms.Add(harm, yards);
}

// What the data says of a running effect: the spell it repeats, or the ticks of its own area aura
Strike StatedPulse(Creature const* enemy, Player const* bot, AuraEffect const* running)
{
    SpellEffectInfo const& info = running->GetSpellInfo()->Effects[running->GetEffIndex()];
    bool const withValue = running->GetAuraType() == SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE;
    bool const casts = withValue || running->GetAuraType() == SPELL_AURA_PERIODIC_TRIGGER_SPELL;
    if (!casts && info.Effect != SPELL_EFFECT_APPLY_AREA_AURA_ENEMY)
        return {};
    SpellInfo const* const cast = casts ? sSpellMgr->GetSpellInfo(info.TriggerSpell) : nullptr;
    if (casts && (!cast || Listed(cast->Id)))
        return {};

    EnemyHarmRules::Effect effect = EffectOf(info);
    std::optional<Facts> facts;
    if (cast)
    {
        facts.emplace(*cast);
        if (withValue)
            facts->spell.effects[0].amount = static_cast<float>(running->GetAmount());
        effect.triggered = &facts->spell;
    }
    Strike strike = PulseOf(effect, WeaponOf(enemy));
    // A creature's strike reaches a player's centre, but its area aura reaches the player's body
    if (strike && !cast)
        strike.radius += bot->GetObjectSize();
    return strike;
}

void AddPulse(Creature const* enemy, Player const* bot, float yards, AuraEffect const* running, Harms& harms)
{
    Strike strike = StatedPulse(enemy, bot, running);
    if (running->IsPeriodic())
        strike = Stronger(strike, known.Find(PulseKey(enemy->GetEntry(), running->GetId(), running->GetEffIndex())));
    if (!Matters(yards, bot->GetPositionZ() - enemy->GetPositionZ(), strike.radius))
        return;
    Harm harm;
    harm.enemyId = enemy->GetGUID().GetRawValue();
    harm.radius = strike.radius;
    harm.damage = DamageOf(strike, static_cast<float>(bot->GetMaxHealth()));
    std::uint32_t const periodMs = static_cast<std::uint32_t>(std::max(running->GetAmplitude(), 0));
    harm.damagePerSecond = FightAreaRules::StrikeDps(harm.damage, periodMs);
    harms.Add(harm, yards);
}

void AddPulses(Creature const* enemy, Player const* bot, float yards, Harms& harms)
{
    for (auto const& [spellId, aura] : enemy->GetOwnedAuras())
    {
        if (!aura || aura->IsRemoved() || Listed(spellId))
            continue;
        // An aura of the bot's own side on the enemy strikes the enemy's friends
        Unit const* const caster = aura->GetCaster();
        if (caster ? caster != enemy && caster->IsFriendlyTo(bot) : aura->GetCasterGUID().IsPlayer())
            continue;
        for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (AuraEffect const* const running = aura->GetEffect(i))
                AddPulse(enemy, bot, yards, running, harms);
    }
}

bool MayStrike(SpellInfo const& info)
{
    for (SpellEffectInfo const& effect : info.Effects)
        if (EnemyHarmRules::MayStrike(effect.Effect, effect.TargetA.GetTarget(), effect.TargetB.GetTarget()))
            return true;
    return false;
}

// What this cast strikes around its caster, by the amounts and the radius its script gave it
Strike StrikeOfCast(Spell* spell, Creature* caster)
{
    SpellCastTargets const& targets = spell->m_targets;
    if (targets.HasDst() && caster->GetExactDist2d(targets.GetDstPos()) > CENTRE_YARDS)
        return {};
    SpellInfo const* const info = spell->GetSpellInfo();
    SpellValue const* const value = spell->GetSpellValue();
    Facts facts(*info);
    for (std::size_t i = 0; i < facts.spell.effects.size(); ++i)
    {
        EnemyHarmRules::Effect& effect = facts.spell.effects[i];
        effect.radius = info->Effects[i].CalcRadius(caster) * value->RadiusMod;
        effect.amount += static_cast<float>(value->EffectBasePoints[i] - info->Effects[i].BasePoints);
    }
    ObjectGuid const target = targets.GetUnitTargetGUID();
    return StrikeOf(facts.spell, !target || target == caster->GetGUID(), WeaponOf(caster));
}

// The periodic effect on the caster that made this cast; its number of ticks tells it from a proc
AuraEffect const* TickOf(Spell const* spell, Creature const* caster)
{
    Aura const* const aura = caster->GetAura(spell->GetTriggeredByAuraSpellInfo()->Id);
    for (std::uint8_t i = 0; aura && i < MAX_SPELL_EFFECTS; ++i)
        if (AuraEffect const* const effect = aura->GetEffect(i))
            if (effect->IsPeriodic() && effect->GetTickNumber() == spell->GetTriggeredByAuraTickNumber())
                return effect;
    return nullptr;
}

// The world's update: one number for all that its maps do in it
std::uint32_t Update() { return static_cast<std::uint32_t>(GameTime::GetGameTimeMS().count()); }
// The enemy is after the bot and keeps up with it, so a step out of its circle takes the circle along
bool Follows(Creature const* enemy, Player const* bot)
{
    return enemy->GetVictim() == bot && !enemy->IsRooted() &&
           !enemy->HasUnitState(UNIT_STATE_ROOT | UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING |
                                UNIT_STATE_CASTING) &&
           enemy->GetSpeed(MOVE_RUN) >= bot->GetSpeed(MOVE_RUN) * FOLLOW_SPEED_SHARE;
}

}  // namespace

void LoadDeathStrikes()
{
    std::uint32_t const started = getMSTime();
    known.Clear();
    std::size_t kinds = 0;
    for (auto const& [entry, creature] : *sObjectMgr->GetCreatureTemplates())
    {
        if (creature.AIName != "SmartAI")
            continue;
        SmartAIEventList const events =
            sSmartScriptMgr->GetScript(static_cast<std::int32_t>(entry), SMART_SCRIPT_TYPE_CREATURE);
        DeathScript script{events, {}, {}};
        script.Read();
        if (!script.strike)
            continue;
        known.State(DeathKey(entry), script.strike);
        ++kinds;
        LOG_DEBUG("playerbots", "Creature {} strikes at its death: {:.0f} yd, {:.0f} damage, {:.2f} of the health",
                  entry, script.strike.radius, script.strike.damage, script.strike.share);
    }
    LOG_INFO("server.loading", ">> Enemy harms: {} creature kinds strike around them at their death, in {} ms", kinds,
             GetMSTimeDiffToNow(started));
}

void OnSpellCast(Spell* spell, Unit* unit)
{
    Creature* const caster = unit ? unit->ToCreature() : nullptr;
    if (!caster || !spell || !MayStrike(*spell->GetSpellInfo()) || caster->IsControlledByPlayer())
        return;
    std::uint32_t const spellId = spell->GetSpellInfo()->Id;
    if (Listed(spellId))
        return;
    Strike const strike = StrikeOfCast(spell, caster);
    if (!strike)
        return;
    if (!spell->GetTriggeredByAuraTickNumber())
    {
        recent.Note(caster->GetGUID().GetRawValue(), Update(), strike);
        return;
    }
    AuraEffect const* const tick = TickOf(spell, caster);
    if (tick && known.SeePulse(PulseKey(caster->GetEntry(), tick->GetId(), tick->GetEffIndex()), strike))
        LOG_INFO("playerbots", "Creature {} pulses by aura {} with spell {}: {:.0f} yd, {:.0f} damage",
                 caster->GetEntry(), tick->GetId(), spellId, strike.radius, strike.damage);
}

void OnUnitDeath(Unit* unit, Unit* killer)
{
    Creature const* const dead = unit ? unit->ToCreature() : nullptr;
    if (!dead || dead->IsControlledByPlayer())
        return;
    Strike const strike = recent.OfDeath(dead->GetGUID().GetRawValue(), Update());
    if (known.SeeDeath(DeathKey(dead->GetEntry()), strike, killer == unit))
        LOG_INFO("playerbots", "Creature {} struck at its death: {:.0f} yd, {:.0f} damage, {:.2f} of the health",
                 dead->GetEntry(), strike.radius, strike.damage, strike.share);
}

void Find(PlayerbotAI* botAI, Player* bot, Harms& harms)
{
    harms.count = 0;
    if (!botAI || !bot)
        return;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("possible targets")->Get())
    {
        Creature const* const enemy = guid.IsPlayer() ? nullptr : botAI->GetCreature(guid);
        if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive() || enemy->IsControlledByPlayer())
            continue;
        float const yards = bot->GetExactDist2d(enemy);
        if (yards > RADIUS_MAX_YARDS + NEAR_YARDS)
            continue;
        AddDeath(enemy, bot, yards, harms);
        AddPulses(enemy, bot, yards, harms);
    }
}

void Refresh(PlayerbotAI* botAI, Harms& harms)
{
    std::optional<LifeReading> reading;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < harms.count; ++i)
    {
        Harm harm = harms.each[i];
        Creature* const enemy = botAI->GetCreature(ObjectGuid(harm.enemyId));
        if (!enemy || !enemy->IsInWorld() || !enemy->IsAlive())
            continue;
        harm.x = enemy->GetPositionX();
        harm.y = enemy->GetPositionY();
        harm.z = enemy->GetPositionZ();
        harm.follows = Follows(enemy, botAI->GetBot());
        if (harm.kind == Kind::Death)
        {
            if (!reading)
                reading = ReadLife(botAI);
            harm.lifeSeconds = EstimatedLifeSeconds(*reading, enemy);
            harm.health = static_cast<float>(enemy->GetHealth());
            harm.fought = reading->othersDps > 0.0f;
        }
        harms.edge[kept] = harms.edge[i];
        harms.each[kept++] = harm;
    }
    harms.count = kept;
}
}  // namespace EnemyHarms
