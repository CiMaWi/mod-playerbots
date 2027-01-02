/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The part of the quest index's gather that reads the quest items' uses: their spells, what those take and bring forth
// (GatherUses), the scripts that answer a spell's hit (QuestUseCredits.h) and the uses written down by hand
// (QuestHandUses.h)

#include <algorithm>
#include <iterator>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ConditionMgr.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObjectData.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PlannerQuestInternal.h"
#include "QuestBringRules.h"
#include "QuestDef.h"
#include "QuestHandUses.h"
#include "QuestIndex.h"
#include "QuestUseCredits.h"
#include "QuestUseRules.h"
#include "SmartScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace Planner
{
// A creature spawned lying dead (stand state or dynamic flag), as the corpses Symbol of Life and the vessels revive
bool LooksDead(uint32 entry)
{
    constexpr uint32 STAND_STATE_MASK = 0xFF;
    if (CreatureAddon const* addon = sObjectMgr->GetCreatureTemplateAddon(entry))
        if ((addon->bytes1 & STAND_STATE_MASK) == UNIT_STAND_STATE_DEAD)
            return true;
    CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
    return creature && (creature->dynamicflags & UNIT_DYNFLAG_DEAD);
}

// The entries a spell's own effects give kill credit for
std::vector<uint32> SpellCredits(uint32 spellId)
{
    std::vector<uint32> credited;
    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId))
        for (SpellEffectInfo const& effect : info->GetEffects())
            if ((effect.Effect == SPELL_EFFECT_KILL_CREDIT || effect.Effect == SPELL_EFFECT_KILL_CREDIT2) &&
                effect.MiscValue > 0)
                credited.push_back(static_cast<uint32>(effect.MiscValue));
    return credited;
}

// The spells a spell's effects cast, and those theirs, ascending (UseSpell::triggers)
std::vector<uint32> TriggersOf(uint32 spellId)
{
    constexpr std::size_t MAX_TRIGGERS = 8;
    std::vector<uint32> found{spellId};
    for (std::size_t i = 0; i < found.size() && found.size() <= MAX_TRIGGERS; ++i)
        if (SpellInfo const* info = sSpellMgr->GetSpellInfo(found[i]))
            for (SpellEffectInfo const& effect : info->GetEffects())
                if (effect.IsEffect() && effect.TriggerSpell &&
                    std::find(found.begin(), found.end(), effect.TriggerSpell) == found.end())
                    found.push_back(effect.TriggerSpell);
    found.erase(found.begin());
    std::sort(found.begin(), found.end());
    return found;
}

namespace
{
// A smart script as the credit walk reads it (QuestUseCredits.h)
std::vector<UseScript::Line> LinesOf(SmartAIEventList const& script)
{
    std::vector<UseScript::Line> lines;
    lines.reserve(script.size());
    for (SmartScriptHolder const& holder : script)
    {
        UseScript::Line line;
        line.id = holder.event_id;
        line.link = holder.link;
        line.phases = holder.event.event_phase_mask;
        switch (holder.event.type)
        {
            case SMART_EVENT_SPELLHIT:
                line.on = UseScript::On::Hit;
                line.onArg = holder.event.spellHit.spell;
                break;
            case SMART_EVENT_TIMED_EVENT_TRIGGERED:
                line.on = UseScript::On::Timer;
                line.onArg = holder.event.timedEvent.id;
                break;
            case SMART_EVENT_UPDATE:
            case SMART_EVENT_UPDATE_IC:
            case SMART_EVENT_UPDATE_OOC:
                line.on = UseScript::On::Tick;
                break;
            default:
                break;
        }
        SmartAction const& action = holder.action;
        switch (action.type)
        {
            case SMART_ACTION_CALL_KILLEDMONSTER:
                line.does = UseScript::Does::Credit;
                line.args = {action.killedMonster.creature};
                break;
            case SMART_ACTION_CAST:
            case SMART_ACTION_SELF_CAST:
            case SMART_ACTION_INVOKER_CAST:
                line.does = UseScript::Does::Credit;
                line.args = SpellCredits(action.cast.spell);
                break;
            case SMART_ACTION_CROSS_CAST:
                line.does = UseScript::Does::Credit;
                line.args = SpellCredits(action.crossCast.spell);
                break;
            case SMART_ACTION_CALL_TIMED_ACTIONLIST:
                line.does = UseScript::Does::Lists;
                line.args = {action.timedActionList.id};
                break;
            case SMART_ACTION_CALL_RANDOM_TIMED_ACTIONLIST:
                line.does = UseScript::Does::Lists;
                std::copy_if(action.randTimedActionList.actionLists.begin(),
                             action.randTimedActionList.actionLists.end(), std::back_inserter(line.args),
                             [](uint32 id) { return id != 0; });
                break;
            case SMART_ACTION_CALL_RANDOM_RANGE_TIMED_ACTIONLIST:
                line.does = UseScript::Does::Lists;
                for (uint32 id = action.randRangeTimedActionList.idMin; id <= action.randRangeTimedActionList.idMax;
                     ++id)
                    line.args.push_back(id);
                break;
            case SMART_ACTION_CREATE_TIMED_EVENT:
            case SMART_ACTION_TRIGGER_TIMED_EVENT:
                line.does = UseScript::Does::Timer;
                line.args = {action.timeEvent.id};
                break;
            case SMART_ACTION_SET_EVENT_PHASE:
                line.does = UseScript::Does::Phase;
                line.args = {action.setEventPhase.phase};
                break;
            default:
                break;
        }
        lines.push_back(std::move(line));
    }
    return lines;
}
}  // namespace

// The creatures and objects, by the script of their entry or of one spawn, that credit a kill target when one of the
// quest items' spells hits them (HitCredit), and the hand rows the world has everything for (QuestHandUses.h)
void GatherUseCredits(QuestUseGather& uses, std::unordered_set<uint32> const& kills)
{
    std::unordered_set<uint32> spells;
    for (UseItem const& item : uses.items)
        spells.insert(item.spellId);
    for (UseSpell const& spell : uses.spells)
        if (spells.count(spell.spellId))
            spells.insert(spell.triggers.begin(), spell.triggers.end());

    auto const listOf = [](uint32 id)
    { return LinesOf(sSmartScriptMgr->GetScript(static_cast<int32>(id), SMART_SCRIPT_TYPE_TIMED_ACTIONLIST)); };
    auto const read = [&](SmartAIEventList const& script, uint32 entry, bool isObject)
    {
        if (std::none_of(
                script.begin(), script.end(), [&spells](SmartScriptHolder const& holder)
                { return holder.event.type == SMART_EVENT_SPELLHIT && spells.count(holder.event.spellHit.spell); }))
            return;
        std::vector<UseScript::Line> const lines = LinesOf(script);
        for (std::size_t i = 0; i < lines.size(); ++i)
            if (lines[i].on == UseScript::On::Hit && spells.count(lines[i].onArg))
                for (uint32 const credited : UseScript::CreditsAfter(lines, i, listOf))
                    if (kills.count(credited))
                        uses.hitCredits.push_back(
                            {lines[i].onArg, entry, isObject, !isObject && LooksDead(entry), credited});
    };
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
        if (info.AIName == "SmartAI")
            read(sSmartScriptMgr->GetScript(static_cast<int32>(entry), SMART_SCRIPT_TYPE_CREATURE), entry, false);
    for (auto const& [entry, info] : *sObjectMgr->GetGameObjectTemplates())
        if (info.AIName == "SmartGameObjectAI")
            read(sSmartScriptMgr->GetScript(static_cast<int32>(entry), SMART_SCRIPT_TYPE_GAMEOBJECT), entry, true);
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
        for (SpawnEntry const& one : EntriesOfSpawn(data))
            read(sSmartScriptMgr->GetScript(-static_cast<int32>(guid), SMART_SCRIPT_TYPE_CREATURE), one.entry, false);
    for (auto const& [guid, data] : sObjectMgr->GetAllGOData())
        for (SpawnEntry const& one : EntriesOfSpawn(data))
            read(sSmartScriptMgr->GetScript(-static_cast<int32>(guid), SMART_SCRIPT_TYPE_GAMEOBJECT), one.entry, true);
    auto const key = [](HitCredit const& hit) { return std::tie(hit.credited, hit.spellId, hit.isObject, hit.entry); };
    std::sort(uses.hitCredits.begin(), uses.hitCredits.end(),
              [&key](HitCredit const& a, HitCredit const& b) { return key(a) < key(b); });
    uses.hitCredits.erase(std::unique(uses.hitCredits.begin(), uses.hitCredits.end(),
                                      [&key](HitCredit const& a, HitCredit const& b) { return key(a) == key(b); }),
                          uses.hitCredits.end());

    for (HandUse& use : HandUses::Rows())
    {
        bool const objects = use.kind == UseKind::Object || use.kind == UseKind::Focus;
        bool const known = std::all_of(use.entries.begin(), use.entries.end(),
                                       [objects](uint32 entry)
                                       {
                                           return objects ? sObjectMgr->GetGameObjectTemplate(entry) != nullptr
                                                          : sObjectMgr->GetCreatureTemplate(entry) != nullptr;
                                       });
        if (known && sSpellMgr->GetSpellInfo(use.spellId) && (!use.itemId || sObjectMgr->GetItemTemplate(use.itemId)))
            uses.handUses.push_back(std::move(use));
        else
            LOG_ERROR("playerbots", "Quest index: hand use of quest {} spell {} names what the world does not have",
                      use.questId, use.spellId);
    }
}

namespace
{
// What a spell can take: its explicit target mask and its effects' implicit targets
uint8 UseTargetsOf(SpellInfo const& info)
{
    uint8 targets = 0;
    uint32 const mask = info.GetExplicitTargetMask();
    if (mask & TARGET_FLAG_UNIT_MASK)
        targets |= UseTarget::UNIT;
    if (mask & TARGET_FLAG_GAMEOBJECT_MASK)
        targets |= UseTarget::OBJECT;
    if ((mask & TARGET_FLAG_CORPSE_MASK) || (info.AttributesEx2 & SPELL_ATTR2_ALLOW_DEAD_TARGET))
        targets |= UseTarget::DEAD;
    for (SpellEffectInfo const& effect : info.GetEffects())
    {
        if (!effect.IsEffect())
            continue;
        for (SpellImplicitTargetInfo const& target : {effect.TargetA, effect.TargetB})
            switch (target.GetObjectType())
            {
                case TARGET_OBJECT_TYPE_UNIT:
                case TARGET_OBJECT_TYPE_UNIT_AND_DEST:
                    targets |= target.GetTarget() == TARGET_UNIT_CASTER ? UseTarget::SELF : UseTarget::UNIT;
                    break;
                case TARGET_OBJECT_TYPE_GOBJ:
                case TARGET_OBJECT_TYPE_GOBJ_ITEM:
                    targets |= UseTarget::OBJECT;
                    break;
                case TARGET_OBJECT_TYPE_CORPSE:
                case TARGET_OBJECT_TYPE_CORPSE_ENEMY:
                case TARGET_OBJECT_TYPE_CORPSE_ALLY:
                    targets |= UseTarget::DEAD;
                    break;
                case TARGET_OBJECT_TYPE_SRC:
                case TARGET_OBJECT_TYPE_DEST:
                    targets |= UseTarget::SELF;
                    break;
                default:
                    break;
            }
    }
    return targets;
}

void AddNamed(UseSpell& spell, Condition const* condition)
{
    if (!condition || condition->NegativeCondition)
        return;
    if (condition->ConditionType == CONDITION_OBJECT_ENTRY_GUID && condition->ConditionValue2 &&
        (condition->ConditionValue1 == TYPEID_UNIT || condition->ConditionValue1 == TYPEID_GAMEOBJECT))
    {
        bool const object = condition->ConditionValue1 == TYPEID_GAMEOBJECT;
        uint32 const entry = condition->ConditionValue2;
        spell.named.push_back({entry, object, !object && LooksDead(entry)});
    }
    else if (condition->ConditionType == CONDITION_NEAR_CREATURE && condition->ConditionValue1)
        spell.named.push_back({condition->ConditionValue1, false,
                               condition->ConditionValue3 != 0 || LooksDead(condition->ConditionValue1)});
}

// What a spell asks of the creatures near its caster (condition 29 of source type 17): a named one within some yards,
// or none of a living kind
void AddNear(UseSpell& spell, Condition const* condition)
{
    if (!condition || condition->ConditionType != CONDITION_NEAR_CREATURE || !condition->ConditionValue1 ||
        !condition->ConditionValue2)
        return;
    float const yards = static_cast<float>(condition->ConditionValue2);
    if (!condition->NegativeCondition)
        spell.nearYards = spell.nearYards > 0.0f ? std::min(spell.nearYards, yards) : yards;
    else if (!condition->ConditionValue3)
        spell.blockers.emplace_back(condition->ConditionValue1, yards);
}

// The state a spell's conditions want its target in: dead (a corpse the item is used on), or at most some health.
// `target`: which of the condition's targets is the spell's (1 for source type 17, 0 for 13)
void AddState(UseSpell& spell, Condition const* condition, uint8 target)
{
    if (!condition || condition->ConditionTarget != target)
        return;
    if (condition->ConditionType == CONDITION_ALIVE && condition->NegativeCondition)
        spell.requiresDead = true;
    else if (condition->ConditionType == CONDITION_HP_PCT && !condition->NegativeCondition &&
             (condition->ConditionValue2 == COMP_TYPE_LOW || condition->ConditionValue2 == COMP_TYPE_LOW_EQ))
        AskWeak(spell, condition->ConditionValue1);
}
}  // namespace

// World thread only (GatherQuests): every quest's source items with an on-use spell; each spell's targets, the
// creatures and objects its conditions name (source types 17 and 13), its focus objects; the objects a key item
// unlocks; the spell-hit reactions (event 8) of kill targets and the gameobjects whose scripts, directly or through
// an action list, summon or credit one
void GatherUses(QuestGather& input)
{
    QuestUseGather& uses = input.uses;
    std::unordered_map<uint32, std::vector<uint32>> focusObjects;
    std::unordered_map<uint32, float> focusYards;
    std::unordered_map<uint32, std::vector<uint32>> unlockedBy;  // key item -> gameobject templates
    std::vector<uint32> scriptedObjects;
    for (auto const& [entry, info] : *sObjectMgr->GetGameObjectTemplates())
    {
        if (info.type == GAMEOBJECT_TYPE_SPELL_FOCUS && info.spellFocus.focusId)
        {
            focusObjects[info.spellFocus.focusId].push_back(entry);
            float const yards = static_cast<float>(info.spellFocus.dist);
            auto const [it, added] = focusYards.emplace(info.spellFocus.focusId, yards);
            if (!added)
                it->second = std::min(it->second, yards);
        }
        if (uint32 const lockId = info.GetLockId())
            if (LockEntry const* lock = sLockStore.LookupEntry(lockId))
                for (uint32 i = 0; i < MAX_LOCK_CASE; ++i)
                    if (lock->Type[i] == LOCK_KEY_ITEM && lock->Index[i])
                        unlockedBy[lock->Index[i]].push_back(entry);
        if (info.AIName == "SmartGameObjectAI")
            scriptedObjects.push_back(entry);
    }

    std::unordered_set<uint32> gathered;
    auto const addSpell = [&uses, &gathered, &focusObjects, &focusYards](uint32 spellId) -> bool
    {
        if (gathered.count(spellId))
            return true;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info)
            return false;
        gathered.insert(spellId);
        UseSpell spell;
        spell.spellId = spellId;
        spell.targets = UseTargetsOf(*info);
        spell.requiresDead = info->IsRequiringDeadTarget();
        spell.classFamily = info->SpellFamilyName != SPELLFAMILY_GENERIC;
        spell.focusId = info->RequiresSpellFocus;
        spell.rangeYards = info->GetMaxRange(info->IsPositive());
        spell.minYards = info->GetMinRange(info->IsPositive());
        // A spell round its caster reaches as far as its area (q11245's flares)
        if (spell.rangeYards <= 0.0f)
            for (SpellEffectInfo const& effect : info->GetEffects())
                if (effect.IsEffect() && effect.IsTargetingArea())
                    spell.rangeYards = std::max(spell.rangeYards, effect.CalcRadius());
        if (spell.focusId)
            if (auto const it = focusObjects.find(spell.focusId); it != focusObjects.end())
            {
                spell.focusObjects = it->second;
                std::sort(spell.focusObjects.begin(), spell.focusObjects.end());
                spell.focusYards = focusYards[spell.focusId];
            }
        for (Condition const* condition :
             sConditionMgr->GetConditionsForNotGroupedEntry(CONDITION_SOURCE_TYPE_SPELL, spellId))
        {
            AddNamed(spell, condition);
            AddNear(spell, condition);
            AddState(spell, condition, 1);
        }
        std::sort(spell.blockers.begin(), spell.blockers.end());
        if (info->TargetAuraState == AURA_STATE_HEALTHLESS_20_PERCENT)
            AskWeak(spell, 20);
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.ImplicitTargetConditions)
                for (Condition const* condition : *effect.ImplicitTargetConditions)
                {
                    AddNamed(spell, condition);
                    AddState(spell, condition, 0);
                }
        // Of a creature named twice the row that wants it dead is kept: the other only names it
        std::sort(spell.named.begin(), spell.named.end(), [](UseEntry const& a, UseEntry const& b)
                  { return std::tie(a.entry, a.isObject, b.dead) < std::tie(b.entry, b.isObject, a.dead); });
        spell.named.erase(std::unique(spell.named.begin(), spell.named.end(), [](UseEntry const& a, UseEntry const& b)
                                      { return a.entry == b.entry && a.isObject == b.isObject; }),
                          spell.named.end());
        // WT35g: what the spell brings forth (#2632's derivation: summon, kill credit and create-item effects)
        for (SpellEffectInfo const& effect : info->GetEffects())
        {
            if (effect.Effect == SPELL_EFFECT_SUMMON && effect.MiscValue > 0)
                spell.summons.push_back(static_cast<uint32>(effect.MiscValue));
            else if (effect.Effect == SPELL_EFFECT_SEND_EVENT && effect.MiscValue > 0)
            {
                // An event script's summon (q6001's Cenarion Moondust: event 5991 summons Lunaclaw)
                auto const script = sEventScripts.find(static_cast<uint32>(effect.MiscValue));
                if (script != sEventScripts.end())
                {
                    for (auto const& [delay, step] : script->second)
                        if (step.command == SCRIPT_COMMAND_TEMP_SUMMON_CREATURE &&
                            step.TempSummonCreature.CreatureEntry)
                            spell.summons.push_back(step.TempSummonCreature.CreatureEntry);
                        else if (step.command == SCRIPT_COMMAND_QUEST_EXPLORED)
                            spell.explores = step.QuestExplored.QuestID;
                        else if (step.command == SCRIPT_COMMAND_KILL_CREDIT && step.KillCredit.CreatureEntry)
                            spell.credits.push_back(step.KillCredit.CreatureEntry);
                }
            }
            else if ((effect.Effect == SPELL_EFFECT_KILL_CREDIT || effect.Effect == SPELL_EFFECT_KILL_CREDIT2) &&
                     effect.MiscValue > 0)
                spell.credits.push_back(static_cast<uint32>(effect.MiscValue));
            else if (effect.Effect == SPELL_EFFECT_CREATE_ITEM && effect.ItemType)
                spell.creates = effect.ItemType;
            else if (effect.Effect == SPELL_EFFECT_QUEST_COMPLETE && effect.MiscValue > 0)
                spell.completes = static_cast<uint32>(effect.MiscValue);
        }
        spell.triggers = TriggersOf(spellId);
        for (std::vector<uint32>* list : {&spell.summons, &spell.credits})
        {
            std::sort(list->begin(), list->end());
            list->erase(std::unique(list->begin(), list->end()), list->end());
        }
        if (!spell.creates)
            spell.creates = QuestBrings::MadeByScript(spellId);
        for (std::size_t r = 0; spell.creates && r < info->Reagent.size(); ++r)
            if (info->Reagent[r] > 0 && info->ReagentCount[r] > 0)
                spell.reagents.emplace_back(static_cast<uint32>(info->Reagent[r]), info->ReagentCount[r]);
        uses.spells.push_back(std::move(spell));
        return true;
    };

    std::unordered_map<uint32, std::vector<uint32>> const packed = PackedItems();
    std::unordered_set<uint32> kills;
    for (QuestRecord const& record : input.quests)
        for (QuestObjective const& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Kill)
                kills.insert(objective.target);
    for (auto const& [id, quest] : sObjectMgr->GetQuestTemplates())
    {
        if (!quest)
            continue;
        // The start item is held from the taking on; an ItemDrop item is fetched, a required one gathered
        std::vector<UseItem> sources{{id, quest->GetSrcItemId(), 0, {}, POI_NONE}};
        for (int32 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
            sources.push_back({id, quest->ItemDrop[i], 0, {}, POI_FIRST_FETCH + i});
        for (int32 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
            sources.push_back({id, quest->RequiredItemId[i], 0, {}, POI_FIRST_ITEM + i, true});
        // What the start item's package holds is there as soon as the bot has opened it
        if (auto const pack = packed.find(quest->GetSrcItemId()); quest->GetSrcItemId() && pack != packed.end())
            for (uint32 const item : pack->second)
                sources.push_back({id, item, 0, {}, POI_NONE});
        for (std::size_t i = 0; i < sources.size(); ++i)
        {
            bool const known = std::any_of(sources.begin(), sources.begin() + static_cast<std::ptrdiff_t>(i),
                                           [&](UseItem const& other) { return other.itemId == sources[i].itemId; });
            ItemTemplate const* item =
                sources[i].itemId && !known ? sObjectMgr->GetItemTemplate(sources[i].itemId) : nullptr;
            if (!item)
                continue;
            for (auto const& use : item->Spells)
                if (use.SpellId > 0 && use.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE &&
                    addSpell(static_cast<uint32>(use.SpellId)))
                {
                    UseItem entry = sources[i];
                    entry.spellId = static_cast<uint32>(use.SpellId);
                    if (auto const it = unlockedBy.find(item->ItemId); it != unlockedBy.end())
                        entry.lockObjects = it->second;
                    std::sort(entry.lockObjects.begin(), entry.lockObjects.end());
                    uses.items.push_back(std::move(entry));
                }
        }
    }
    for (uint32 const creature : kills)
        for (SmartScriptHolder const& holder : sSmartScriptMgr->GetScript(creature, SMART_SCRIPT_TYPE_CREATURE))
            if (holder.event.type == SMART_EVENT_SPELLHIT && holder.event.spellHit.spell &&
                addSpell(holder.event.spellHit.spell))
                uses.hits.push_back({creature, holder.event.spellHit.spell});
    auto const credit = [&uses, &kills](uint32 object, SmartScriptHolder const& holder)
    {
        uint32 creature = 0;
        if (holder.action.type == SMART_ACTION_SUMMON_CREATURE)
            creature = holder.action.summonCreature.creature;
        else if (holder.action.type == SMART_ACTION_CALL_KILLEDMONSTER)
            creature = holder.action.killedMonster.creature;
        if (creature && kills.count(creature))
            uses.creators.push_back({object, creature});
    };
    for (uint32 const object : scriptedObjects)
        for (SmartScriptHolder const& holder : sSmartScriptMgr->GetScript(object, SMART_SCRIPT_TYPE_GAMEOBJECT))
        {
            credit(object, holder);
            if (holder.action.type == SMART_ACTION_CALL_TIMED_ACTIONLIST)
                for (SmartScriptHolder const& step : sSmartScriptMgr->GetScript(
                         static_cast<int32>(holder.action.timedActionList.id), SMART_SCRIPT_TYPE_TIMED_ACTIONLIST))
                    credit(object, step);
        }

    // WT35g: a spell hit that turns a creature into a kill target (event 8 -> action 36), and the creatures whose
    // kill credits a kill target: their template's KillCredit, their death script's credit or cast of a credit spell
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
    {
        for (uint32 const credited : info.KillCredit)
            if (credited && kills.count(credited))
                uses.killCredits.push_back({entry, credited});
        if (info.AIName != "SmartAI")
            continue;
        for (SmartScriptHolder const& holder : sSmartScriptMgr->GetScript(entry, SMART_SCRIPT_TYPE_CREATURE))
        {
            if (holder.event.type == SMART_EVENT_SPELLHIT && holder.event.spellHit.spell &&
                holder.action.type == SMART_ACTION_UPDATE_TEMPLATE &&
                kills.count(holder.action.updateTemplate.creature))
                uses.transforms.push_back({entry, holder.event.spellHit.spell, holder.action.updateTemplate.creature});
            if (holder.event.type != SMART_EVENT_DEATH)
                continue;
            std::vector<uint32> credited;
            if (holder.action.type == SMART_ACTION_CALL_KILLEDMONSTER)
                credited.push_back(holder.action.killedMonster.creature);
            else if (holder.action.type == SMART_ACTION_CAST)
                credited = SpellCredits(holder.action.cast.spell);
            for (uint32 const creature : credited)
                if (kills.count(creature))
                    uses.killCredits.push_back({entry, creature});
        }
    }
    GatherUseCredits(uses, kills);
}
}  // namespace Planner
