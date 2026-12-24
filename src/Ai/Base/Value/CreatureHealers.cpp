/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CreatureHealers.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "CreatureData.h"
#include "CreatureHealRules.h"
#include "DBCStores.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "SharedDefines.h"
#include "SmartScriptMgr.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace
{
using namespace CreatureHealRules;

static_assert(EFFECT_APPLY_AURA == SPELL_EFFECT_APPLY_AURA && EFFECT_HEAL == SPELL_EFFECT_HEAL);
static_assert(EFFECT_TRIGGER_SPELL == SPELL_EFFECT_TRIGGER_SPELL && EFFECT_HEAL_PCT == SPELL_EFFECT_HEAL_PCT);
static_assert(EFFECT_HEAL_MAX_HEALTH == SPELL_EFFECT_HEAL_MAX_HEALTH);
static_assert(EFFECT_HEAL_MECHANICAL == SPELL_EFFECT_HEAL_MECHANICAL);
static_assert(AURA_PERIODIC_HEAL == SPELL_AURA_PERIODIC_HEAL && AURA_OBS_MOD_HEALTH == SPELL_AURA_OBS_MOD_HEALTH);
static_assert(AURA_PERIODIC_TRIGGER_SPELL == SPELL_AURA_PERIODIC_TRIGGER_SPELL);
static_assert(TARGET_CASTER == TARGET_UNIT_CASTER && EVENT_UPDATE_IC == SMART_EVENT_UPDATE_IC);

std::unordered_map<std::uint32_t, float> healPerSecond;

// A spell's facts, and those of the spells its effects trigger (one level)
struct Facts
{
    SpellFacts spell;
    std::array<SpellFacts, 3> triggered;
};

void Copy(SpellInfo const& info, SpellFacts& facts)
{
    facts.baseLevel = info.BaseLevel;
    facts.maxLevel = info.MaxLevel;
    facts.spellLevel = info.SpellLevel;
    facts.durationMs = info.GetDuration();
    facts.cooldownMs = std::max(info.RecoveryTime, info.CategoryRecoveryTime);
    facts.castMs = info.CalcCastTime();
    for (std::size_t i = 0; i < facts.effects.size(); ++i)
    {
        SpellEffectInfo const& from = info.Effects[i];
        CreatureHealRules::Effect& to = facts.effects[i];
        to.effect = from.Effect;
        to.aura = from.ApplyAuraName;
        to.targetA = from.TargetA.GetTarget();
        to.targetB = from.TargetB.GetTarget();
        to.chainTargets = from.ChainTarget;
        to.basePoints = from.BasePoints;
        to.dieSides = from.DieSides;
        to.perLevel = from.RealPointsPerLevel;
        to.amplitudeMs = from.Amplitude;
    }
}

// The rate of one cast of this spell by this creature, 0 for none or an unknown spell
float Rate(std::uint32_t spellId, CreatureTemplate const& creature, Cast const& cast)
{
    SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return 0.0f;

    Facts facts;
    Copy(*info, facts.spell);
    for (std::size_t i = 0; i < facts.triggered.size(); ++i)
        if (SpellInfo const* next = sSpellMgr->GetSpellInfo(info->Effects[i].TriggerSpell))
        {
            Copy(*next, facts.triggered[i]);
            facts.spell.effects[i].triggered = &facts.triggered[i];
        }

    CreatureBaseStats const* stats = sObjectMgr->GetCreatureBaseStats(creature.maxlevel, creature.unit_class);
    Healer const healer{creature.maxlevel, stats ? static_cast<float>(stats->GenerateHealth(&creature)) : 0.0f};
    return HealPerSecond(facts.spell, healer, cast);
}

// The spell a script action casts, 0 for an action that casts none
std::uint32_t CastSpell(SmartScriptHolder const& event, bool& self)
{
    bool const onSelf = event.GetTargetType() == SMART_TARGET_SELF;
    switch (event.GetActionType())
    {
        case SMART_ACTION_CAST:
            self = onSelf;
            return event.action.cast.spell;
        case SMART_ACTION_SELF_CAST:
            self = true;
            return event.action.cast.spell;
        case SMART_ACTION_CROSS_CAST:
            self = false;
            return event.action.crossCast.spell;
        case SMART_ACTION_INVOKER_CAST:
            self = false;
            return event.action.cast.spell;
        case SMART_ACTION_CUSTOM_CAST:
            self = onSelf;
            return event.action.castCustom.spell;
        default:
            return 0;
    }
}

struct Scripted
{
    CreatureTemplate const& creature;
    std::unordered_set<std::uint32_t> lists;  // timed lists already read
    std::unordered_set<std::uint32_t> spells;
    float rate = 0.0f;

    // inherited: the repeat of the event that calls a timed list, -1 for the creature's own events
    void Read(SmartAIEventList const& events, std::int32_t inherited)
    {
        for (SmartScriptHolder const& event : events)
        {
            std::int32_t const repeatMs =
                inherited >= 0
                    ? inherited
                    : RepeatMs(event.GetEventType(), !(event.event.event_flags & SMART_EVENT_FLAG_NOT_REPEATABLE),
                               event.event.raw.param3, event.event.raw.param4);
            bool self = false;
            if (std::uint32_t const spellId = CastSpell(event, self))
            {
                spells.insert(spellId);
                rate = Stronger(rate, Rate(spellId, creature, {true, self, repeatMs}));
            }
            else if (event.GetActionType() == SMART_ACTION_CALL_TIMED_ACTIONLIST)
                Follow(event.action.timedActionList.id, repeatMs);
            else if (event.GetActionType() == SMART_ACTION_CALL_RANDOM_TIMED_ACTIONLIST)
                for (std::uint32_t const id : event.action.randTimedActionList.actionLists)
                    Follow(id, repeatMs);
            else if (event.GetActionType() == SMART_ACTION_CALL_RANDOM_RANGE_TIMED_ACTIONLIST)
                for (std::uint32_t id = event.action.randRangeTimedActionList.idMin;
                     id <= event.action.randRangeTimedActionList.idMax; ++id)
                    Follow(id, repeatMs);
        }
    }

    void Follow(std::uint32_t id, std::int32_t repeatMs)
    {
        if (id && lists.insert(id).second)
            Read(sSmartScriptMgr->GetScript(static_cast<std::int32_t>(id), SMART_SCRIPT_TYPE_TIMED_ACTIONLIST),
                 repeatMs);
    }
};

// The entries with a spawn in a dungeon or raid, with their other difficulties' entries
std::unordered_set<std::uint32_t> DungeonEntries()
{
    std::unordered_set<std::uint32_t> spawned;
    for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        if (MapEntry const* map = sMapStore.LookupEntry(data.mapid); map && map->IsDungeon())
            for (std::uint32_t const id : {data.id, data.id2, data.id3})
                if (id)
                    spawned.insert(id);

    std::unordered_set<std::uint32_t> entries = spawned;
    for (std::uint32_t const id : spawned)
        if (CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(id))
            for (std::uint32_t const other : creature->DifficultyEntry)
                if (other)
                    entries.insert(other);
    return entries;
}
}  // namespace

void LoadCreatureHealers()
{
    std::uint32_t const started = getMSTime();
    std::unordered_set<std::uint32_t> const dungeon = DungeonEntries();
    std::uint32_t fromSpells = 0;
    std::uint32_t fromScripts = 0;
    std::uint32_t elite = 0;
    std::uint32_t eliteHealers = 0;
    healPerSecond.clear();
    for (auto const& [entry, creature] : *sObjectMgr->GetCreatureTemplates())
    {
        Scripted script{creature, {}, {}};
        if (creature.AIName == "SmartAI")
            script.Read(sSmartScriptMgr->GetScript(static_cast<std::int32_t>(entry), SMART_SCRIPT_TYPE_CREATURE), -1);

        // A template spell the script casts is the script's: it knows the repeat and the target
        float templateRate = 0.0f;
        for (std::uint32_t const spellId : creature.spells)
            if (!script.spells.count(spellId))
                templateRate = Stronger(templateRate, Rate(spellId, creature, {}));

        bool const eliteInDungeon = creature.rank > 0 && dungeon.count(entry);
        elite += eliteInDungeon;
        float const rate = Stronger(templateRate, script.rate);
        if (!(rate > 0.0f))
            continue;
        healPerSecond.emplace(entry, rate);
        fromSpells += templateRate > 0.0f;
        fromScripts += script.rate > 0.0f;
        eliteHealers += eliteInDungeon;
        LOG_DEBUG("playerbots", "Creature healer {} {:.0f}/s", entry, rate);
    }

    std::uint32_t const healers = healPerSecond.size();
    std::uint32_t const rest = sObjectMgr->GetCreatureTemplates()->size() - elite;
    LOG_INFO("server.loading",
             ">> Creature healers: {} kinds ({} by template spells, {} by scripts); elite dungeon {} of {}, rest {} of "
             "{}, in {} ms",
             healers, fromSpells, fromScripts, eliteHealers, elite, healers - eliteHealers, rest,
             GetMSTimeDiffToNow(started));
}

float CreatureHealPerSecond(std::uint32_t entry)
{
    auto const found = healPerSecond.find(entry);
    return found != healPerSecond.end() ? found->second : 0.0f;
}
