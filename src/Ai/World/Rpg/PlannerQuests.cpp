/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The server side of the quest index (travel plan WT13a): the world-thread gather, the worker build, the published
// index. The population's quest statistics are PlannerQuestStats.cpp's.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "AuctionIndex.h"
#include "Awareness.h"
#include "CatchUpRules.h"
#include "Chat.h"
#include "ClassQuestJoin.h"
#include "ConditionMgr.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "EliteQuestRules.h"
#include "GameObjectData.h"
#include "GatherLive.h"
#include "GoalModel.h"
#include "GoalRoute.h"
#include "Log.h"
#include "NeedGoalBridge.h"
#include "NewRpgHelpers.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerCommands.h"
#include "PlannerFishing.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerPool.h"
#include "PlannerQuestInternal.h"
#include "PlannerRecipes.h"
#include "PlannerRouteCost.h"
#include "PlannerService.h"
#include "PlannerSmartWalk.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "QueryResult.h"
#include "QuestBenchFixture.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "QuestLevelRules.h"
#include "QuestPlaceGate.h"
#include "QuestPlanTypes.h"
#include "QuestPoiZStore.h"
#include "QuestStats.h"
#include "QuestUseRules.h"
#include "QuestingConfig.h"
#include "SkillPathBridge.h"
#include "SkillPathLive.h"
#include "SmartScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StrengthBuy.h"
#include "StrengthRead.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "WaypointMgr.h"
#include "World.h"

namespace Planner
{
static_assert(QuestType::ELITE == QUEST_TYPE_ELITE && QuestType::PVP == QUEST_TYPE_PVP &&
                  QuestType::RAID == QUEST_TYPE_RAID && QuestType::DUNGEON == QUEST_TYPE_DUNGEON &&
                  QuestType::HEROIC == QUEST_TYPE_HEROIC && QuestType::RAID_10 == QUEST_TYPE_RAID_10 &&
                  QuestType::RAID_25 == QUEST_TYPE_RAID_25,
              "the planner's quest types are the core's");
static_assert(POI_FIRST_ITEM == QUEST_OBJECTIVES_COUNT, "item POIs follow the creature or object slots");
static_assert(QuestPlan::SLOT_COMPLETE == static_cast<uint32>(QUEST_STATE_COMPLETE),
              "the route reads the log slot's complete flag");

namespace
{
enum class QuestIndexState : uint8
{
    NotStarted,
    Building,
    Ready,
    Failed
};

constexpr uint32 AREATRIGGER_ID_LIMIT = 0xFFFF;  // the area trigger ids looked up for exploration quests
constexpr double BYTES_PER_MB = 1024.0 * 1024.0;

std::atomic<QuestIndexState> questState{QuestIndexState::NotStarted};
QuestBook questBook;

uint16 FlagsOf(Quest const* quest)
{
    uint32 const type = quest->GetType();
    uint16 flags = 0;
    if (type == QuestType::ELITE)
        flags |= QuestFlag::ELITE;
    if (quest->GetSuggestedPlayers() > 1)
        flags |= QuestFlag::GROUP;
    if (type == QuestType::DUNGEON || type == QuestType::HEROIC)
        flags |= QuestFlag::DUNGEON;
    if (type == QuestType::RAID || type == QuestType::RAID_10 || type == QuestType::RAID_25)
        flags |= QuestFlag::RAID;
    if (type == QuestType::PVP || quest->HasFlag(QUEST_FLAGS_FLAGS_PVP))
        flags |= QuestFlag::PVP;
    if (quest->IsDaily())
        flags |= QuestFlag::DAILY;
    if (quest->IsWeekly())
        flags |= QuestFlag::WEEKLY;
    if (quest->IsRepeatable())
        flags |= QuestFlag::REPEATABLE;
    if (quest->IsSeasonal() && !NewRpgHelpers::HolidayRuns(quest))
        flags |= QuestFlag::SEASONAL;
    if (quest->HasFlag(QUEST_FLAGS_SHARABLE))
        flags |= QuestFlag::SHAREABLE;
    return flags;
}

QuestRecord RecordOf(Quest const* quest)
{
    QuestRecord record;
    record.id = quest->GetQuestId();
    record.level = quest->GetQuestLevel();
    record.minLevel = quest->GetMinLevel();
    record.maxLevel = quest->GetMaxLevel();
    record.raceMask = quest->GetAllowableRaces();
    record.classMask = quest->GetRequiredClasses();
    record.zoneOrSort = quest->GetZoneOrSort();
    record.type = quest->GetType();
    record.suggestedPlayers = quest->GetSuggestedPlayers();
    record.flags = FlagsOf(quest);
    // A scaling quest (level -1) is valued at its minimum level
    int32 const level = record.level > 0 ? record.level : static_cast<int32>(record.minLevel);
    uint8 const at = static_cast<uint8>(std::clamp<int32>(level, 1, std::numeric_limits<uint8>::max()));
    record.xpBase = quest->XPValue(at);
    record.holidayRuns = NewRpgHelpers::HolidayRuns(quest);
    record.holidayPays = record.holidayRuns && (quest->GetRewItemsCount() || quest->GetRewChoiceItemsCount());
    record.copperReward = quest->GetRewOrReqMoney(at);
    record.prev = quest->GetPrevQuestId();
    record.prevAny.assign(quest->prevQuests.begin(), quest->prevQuests.end());
    record.next = quest->GetNextQuestId();
    record.nextInChain = quest->GetNextQuestInChain();
    record.exclusiveGroup = quest->GetExclusiveGroup();
    record.breadcrumbFor = quest->GetBreadcrumbForQuestId();
    // WT35a: an event the gather names (an escort) or BuildObjectives clears (an area trigger's)
    if (quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT))
        record.event = QuestEvent::Script;
    // WQ41a: availability that reads the world's events or states, which other threads write (map scripts start
    // events, battlefields set states): the map thread's take set leaves the quest out (QuestRecord::worldState)
    for (Condition const* condition :
         sConditionMgr->GetConditionsForNotGroupedEntry(CONDITION_SOURCE_TYPE_QUEST_AVAILABLE, record.id))
        if (condition->ConditionType == CONDITION_ACTIVE_EVENT || condition->ConditionType == CONDITION_WORLD_STATE)
            record.worldState = true;
    for (int32 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
    {
        int32 const npcOrGo = quest->RequiredNpcOrGo[i];
        if (!npcOrGo)
            continue;
        bool const object = npcOrGo < 0;
        // Groups and guilds WS3a: the strongest creature to kill is the quest's foe (QuestRecord::foeLevel)
        if (CreatureTemplate const* creature =
                object ? nullptr : sObjectMgr->GetCreatureTemplate(static_cast<uint32>(npcOrGo)))
        {
            EliteQuest::Foe const foe{creature->maxlevel, static_cast<std::uint8_t>(Awareness::RankOf(creature))};
            if (!record.foeLevel || EliteQuest::Stronger(foe, {record.foeLevel, record.foeRank}))
            {
                record.foeLevel = foe.level;
                record.foeRank = foe.rank;
            }
        }
        record.objectives.push_back({object ? ObjectiveKind::Object : ObjectiveKind::Kill,
                                     static_cast<uint32>(std::abs(npcOrGo)),
                                     quest->RequiredNpcOrGoCount[i],
                                     i,
                                     {}});
    }
    // WT36a: an item the taking gives: the start item (at least one, Player::GiveQuestSourceItem), or a reward of a
    // quest that must be rewarded first
    auto const given = [quest](uint32 item, uint32 count)
    {
        if (item == quest->GetSrcItemId() && std::max<uint32>(quest->GetSrcItemCount(), 1) >= count)
            return true;
        for (int32 const prev : quest->prevQuests)
            if (Quest const* before = prev > 0 ? sObjectMgr->GetQuestTemplate(static_cast<uint32>(prev)) : nullptr)
                if (std::find(std::begin(before->RewardItemId), std::end(before->RewardItemId), item) !=
                        std::end(before->RewardItemId) ||
                    std::find(std::begin(before->RewardChoiceItemId), std::end(before->RewardChoiceItemId), item) !=
                        std::end(before->RewardChoiceItemId))
                    return true;
        return false;
    };
    // A repeatable quest open only beside another one, which asks for what it pays (QuestRecord::partnerOf). What the
    // taking of that other one gave is given for it too
    Quest const* const served = quest->IsRepeatable() && quest->GetPrevQuestId() < 0
                                    ? sObjectMgr->GetQuestTemplate(static_cast<uint32>(-quest->GetPrevQuestId()))
                                    : nullptr;
    for (uint32 const item : quest->RewardItemId)
        if (served && item && !record.partnerOf &&
            std::find(std::begin(served->RequiredItemId), std::end(served->RequiredItemId), item) !=
                std::end(served->RequiredItemId))
        {
            record.partnerOf = served->GetQuestId();
            record.partnerItem = item;
        }
    for (int32 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (quest->RequiredItemId[i])
        {
            record.objectives.push_back(
                {ObjectiveKind::Item, quest->RequiredItemId[i], quest->RequiredItemCount[i], POI_FIRST_ITEM + i, {}});
            record.objectives.back().given = given(quest->RequiredItemId[i], quest->RequiredItemCount[i]) ||
                                             (served && served->GetSrcItemId() == quest->RequiredItemId[i]);
        }
    return record;
}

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
        spell.weakOnly = true;
}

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
        spell.weakOnly = spell.weakOnly || info->TargetAuraState == AURA_STATE_HEALTHLESS_20_PERCENT;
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

// World thread, in GatherQuests (WT35a): whether the creature's SmartAI starts a path or a follow when a player
// accepts the quest, in the accept row itself, the rows it links or its timed action list
bool StartsEscort(uint32 creature, uint32 questId)
{
    SmartAIEventList const script =
        sSmartScriptMgr->GetScript(static_cast<int32>(creature), SMART_SCRIPT_TYPE_CREATURE);
    auto const leads = [](SmartScriptHolder const& row)
    {
        return row.action.type == SMART_ACTION_ESCORT_START || row.action.type == SMART_ACTION_FOLLOW ||
               row.action.type == SMART_ACTION_START_CLOSEST_WAYPOINT;
    };
    for (SmartScriptHolder const& accept : script)
        if (accept.event.type == SMART_EVENT_ACCEPTED_QUEST &&
            (!accept.event.quest.quest || accept.event.quest.quest == questId) && LeadsTo(script, accept, leads))
            return true;
    return false;
}

// World thread, in GatherQuests (questing-4 QU25, QU.10): whether the creature's SmartAI turns on the player who
// accepts the quest (accept rows leading to a faction change and to an attack) and credits the quest's event when
// beaten down (a health row leading to the event's credit): the event is the giver's beating (TalkHow::Beat)
bool BeatenForEvent(uint32 creature, uint32 questId)
{
    SmartAIEventList const script =
        sSmartScriptMgr->GetScript(static_cast<int32>(creature), SMART_SCRIPT_TYPE_CREATURE);
    auto const onAccept = [&script, questId](auto leads)
    {
        for (SmartScriptHolder const& accept : script)
            if (accept.event.type == SMART_EVENT_ACCEPTED_QUEST &&
                (!accept.event.quest.quest || accept.event.quest.quest == questId) && LeadsTo(script, accept, leads))
                return true;
        return false;
    };
    if (!onAccept([](SmartScriptHolder const& row) { return row.action.type == SMART_ACTION_SET_FACTION; }) ||
        !onAccept([](SmartScriptHolder const& row) { return row.action.type == SMART_ACTION_ATTACK_START; }))
        return false;
    auto const credits = [questId](SmartScriptHolder const& row)
    { return row.action.type == SMART_ACTION_CALL_AREAEXPLOREDOREVENTHAPPENS && row.action.quest.quest == questId; };
    for (SmartScriptHolder const& row : script)
        if (row.event.type == SMART_EVENT_HEALTH_PCT && LeadsTo(script, row, credits))
            return true;
    return false;
}

// World thread, in GatherQuests (WQC1 `escort`): whether taking the quest at the creature may start a scene: its
// SmartAI answers the accept, or a script of the core's own does (it tells nothing here; a quest whose event comes from
// elsewhere stays on the list of the undoable, playerbots_quest_impossible). `spawns`: the creature's spawns
bool StartsScene(uint32 creature, uint32 questId, std::vector<uint32> const* spawns)
{
    CreatureTemplate const* const info = sObjectMgr->GetCreatureTemplate(creature);
    if (info && info->ScriptID)
        return true;
    auto const answers = [questId](int32 script)
    {
        for (SmartScriptHolder const& row : sSmartScriptMgr->GetScript(script, SMART_SCRIPT_TYPE_CREATURE))
            if (row.event.type == SMART_EVENT_ACCEPTED_QUEST &&
                (!row.event.quest.quest || row.event.quest.quest == questId))
                return true;
        return false;
    };
    if (answers(static_cast<int32>(creature)))
        return true;
    // A spawn's own script stands in for its entry's
    return spawns && std::any_of(spawns->begin(), spawns->end(),
                                 [&answers](uint32 spawn) { return answers(-static_cast<int32>(spawn)); });
}

// World thread, in GatherQuests (WQC1): whether the giver's SmartAI brings the creature out when the quest is accepted,
// by its own action or by a spell
bool SummonsAtAccept(uint32 giver, uint32 questId, uint32 creature)
{
    SmartAIEventList const script = sSmartScriptMgr->GetScript(static_cast<int32>(giver), SMART_SCRIPT_TYPE_CREATURE);
    auto const summons = [creature](SmartScriptHolder const& row)
    {
        if (row.action.type == SMART_ACTION_SUMMON_CREATURE)
            return row.action.summonCreature.creature == creature;
        if (row.action.type != SMART_ACTION_CAST && row.action.type != SMART_ACTION_SELF_CAST)
            return false;
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(row.action.cast.spell);
        return spell && std::any_of(spell->GetEffects().begin(), spell->GetEffects().end(),
                                    [creature](SpellEffectInfo const& effect) {
                                        return effect.Effect == SPELL_EFFECT_SUMMON &&
                                               effect.MiscValue == static_cast<int32>(creature);
                                    });
    };
    return std::any_of(script.begin(), script.end(),
                       [&](SmartScriptHolder const& accept)
                       {
                           return accept.event.type == SMART_EVENT_ACCEPTED_QUEST &&
                                  (!accept.event.quest.quest || accept.event.quest.quest == questId) &&
                                  LeadsTo(script, accept, summons);
                       });
}

}  // namespace

// The choices that lead through a creature's gossip pages to its menu `goal` (QuestTalkWay.h): the talk opens with the
// template's menu or one a hello row sends, an option opens its own next menu or the one its select row sends. Nothing
// when no page leads to `goal`
std::optional<std::vector<TalkWay::Choice>> WayTo(CreatureTemplate const& info, SmartAIEventList const& script,
                                                  uint32 goal)
{
    auto const sent = [&script](SmartScriptHolder const& row, std::vector<uint32>& menus)
    {
        LeadsTo(script, row,
                [&menus](SmartScriptHolder const& step)
                {
                    if (step.action.type == SMART_ACTION_SEND_GOSSIP_MENU && step.action.sendGossipMenu.gossipMenuId)
                        menus.push_back(step.action.sendGossipMenu.gossipMenuId);
                    return false;
                });
    };
    std::vector<uint32> first{info.GossipMenuId};
    for (SmartScriptHolder const& row : script)
        if (row.event.type == SMART_EVENT_GOSSIP_HELLO)
            sent(row, first);
    auto const opensOf = [&script, &sent](uint32 menu)
    {
        std::vector<TalkWay::Opens> opens;
        GossipMenuItemsMapBounds const items = sObjectMgr->GetGossipMenuItemsMapBounds(menu);
        for (auto it = items.first; it != items.second; ++it)
        {
            GossipMenuItems const& item = it->second;
            if (item.BoxCoded)
                continue;
            std::vector<uint32> next;
            if (item.ActionMenuID)
                next.push_back(item.ActionMenuID);
            for (SmartScriptHolder const& row : script)
                if (row.event.type == SMART_EVENT_GOSSIP_SELECT && row.event.gossip.sender == menu &&
                    row.event.gossip.action == item.OptionID)
                    sent(row, next);
            for (uint32 const to : next)
                opens.push_back({item.OptionID, to});
        }
        return opens;
    };
    return TalkWay::Find(first, goal, opensOf);
}

namespace
{
// The items a SmartAI row puts into the player's bags, by its own action or by a spell it casts; `gives(item)` for each
template <typename Gives>
void ItemsGivenBy(SmartScriptHolder const& row, Gives gives)
{
    switch (row.action.type)
    {
        case SMART_ACTION_ADD_ITEM:
            gives(row.action.item.entry);
            break;
        case SMART_ACTION_CAST:
        case SMART_ACTION_CROSS_CAST:
        case SMART_ACTION_INVOKER_CAST:
            if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(row.action.cast.spell))
            {
                for (SpellEffectInfo const& effect : spell->GetEffects())
                    if (effect.Effect == SPELL_EFFECT_CREATE_ITEM)
                        gives(effect.ItemType);
            }
            break;
        default:
            break;
    }
}

// World thread, in GatherQuests (questing-coverage WQC1): whether taking the quest at the creature gives its event with
// nothing for the bot to do: an accept row leads to the event's credit and summons no one to fight or guard. The event
// is then no work: the quest turns complete by itself and is handed in
bool GivenByAccept(uint32 creature, uint32 questId)
{
    SmartAIEventList const script =
        sSmartScriptMgr->GetScript(static_cast<int32>(creature), SMART_SCRIPT_TYPE_CREATURE);
    bool gives = false;
    for (SmartScriptHolder const& accept : script)
    {
        if (accept.event.type != SMART_EVENT_ACCEPTED_QUEST ||
            (accept.event.quest.quest && accept.event.quest.quest != questId))
            continue;
        bool const summons = LeadsTo(script, accept,
                                     [](SmartScriptHolder const& row) {
                                         return row.action.type == SMART_ACTION_SUMMON_CREATURE ||
                                                row.action.type == SMART_ACTION_SUMMON_CREATURE_GROUP;
                                     });
        if (summons)
            return false;
        LeadsTo(script, accept,
                [&gives, questId](SmartScriptHolder const& row)
                {
                    CreditsOf(row, [&gives, questId](uint32 entry, bool isQuest)
                              { gives = gives || (isQuest && entry == questId); });
                    return false;
                });
    }
    return gives;
}

// A talker that walks a long way (q9978's on the road) is met along it: places at even distances of its path
void AlongPath(QuestGather& input, ObjectGuid::LowType guid, CreatureData const& data)
{
    constexpr float APART_YARDS = 150.0f;
    WaypointPath const* const path = PathOf(guid, data);
    if (!path)
        return;
    std::vector<std::pair<float, float>> taken{{data.posX, data.posY}};
    for (WaypointNode const& node : path->Nodes)
        if (std::all_of(taken.begin(), taken.end(), [&node](std::pair<float, float> const& at)
                        { return std::hypot(node.X - at.first, node.Y - at.second) >= APART_YARDS; }))
        {
            taken.emplace_back(node.X, node.Y);
            input.targets.push_back({data.id, false, data.mapid, node.X, node.Y, node.Z});
        }
}

// The credits creatures give through their gossip, each with its talk (TalkCredit::creature: who gives it)
struct TalkCredits
{
    std::unordered_map<uint64, TalkCredit> own;  // creature << 32 | the entry it credits
    std::unordered_map<uint32, TalkCredit>
        kills;  // credited entry -> the creature that gives it (a spawned one, the lowest)
    std::unordered_map<uint32, TalkCredit> events;              // quest -> the creature that gives its event
    std::unordered_map<uint32, std::vector<TalkCredit>> items;  // item -> the creatures that hand it out
    std::unordered_map<uint32, std::vector<uint32>> spawned;    // every creature the world spawns -> its spawns
};

// World thread, in GatherQuests (WT35f, WT35g, questing-coverage WQC1): how the SmartAI creatures give credits by
// talk. A row of the gossip hello or of an option's select that leads to a credit (the row, its links, a timed action
// list) tells it; a hello row wins, since the hello comes first, then the first select row a page of the talk leads
// to. Only a select no page leads to: Unknown
TalkCredits GatherTalkCredits()
{
    constexpr uint32 GOSSIP_HELLO_REPORT_USE_ONLY = 2;  // a hello row's filter that runs on an object's use only
    TalkCredits found;
    std::vector<uint32> entries;
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
        if (info.npcflag && info.AIName == "SmartAI")
            entries.push_back(entry);
    std::sort(entries.begin(), entries.end());
    std::unordered_map<uint32, std::vector<uint32>>& spawned = found.spawned;
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
        spawned[data.id].push_back(guid);
    // A creature with a spawn before one a scene brings, then a hello before a select a page leads to
    auto const better = [&spawned](TalkCredit const& talk, TalkCredit const& held)
    {
        auto const rank = [&spawned](TalkCredit const& credit)
        {
            int const how = credit.how == TalkHow::Hello ? 0 : (credit.how == TalkHow::Select ? 1 : 2);
            return std::make_tuple(how == 2, !spawned.count(credit.creature), how);
        };
        return rank(talk) < rank(held);
    };
    for (uint32 const creature : entries)
    {
        CreatureTemplate const& info = *sObjectMgr->GetCreatureTemplate(creature);
        SmartAIEventList const script =
            sSmartScriptMgr->GetScript(static_cast<int32>(creature), SMART_SCRIPT_TYPE_CREATURE);
        for (SmartScriptHolder const& row : script)
        {
            bool const hello = row.event.type == SMART_EVENT_GOSSIP_HELLO &&
                               row.event.gossipHello.filter != GOSSIP_HELLO_REPORT_USE_ONLY;
            // A row bound to an event phase is a scene's step another script starts (q10935): no plain talk credit
            if ((!hello && row.event.type != SMART_EVENT_GOSSIP_SELECT) || row.event.event_phase_mask)
                continue;
            std::vector<std::pair<uint32, bool>> credits;  // the entry, whether it is a quest
            std::vector<uint32> items;
            LeadsTo(script, row,
                    [&credits, &items](SmartScriptHolder const& step)
                    {
                        ItemsGivenBy(step,
                                     [&items](uint32 item)
                                     {
                                         if (item)
                                             items.push_back(item);
                                     });
                        CreditsOf(step,
                                  [&credits](uint32 entry, bool isQuest)
                                  {
                                      if (entry)
                                          credits.emplace_back(entry, isQuest);
                                  });
                        return false;
                    });
            if (credits.empty() && items.empty())
                continue;
            TalkCredit talk;
            talk.creature = creature;
            talk.how = TalkHow::Hello;
            if (!hello)
            {
                talk.menu = row.event.gossip.sender;
                talk.option = row.event.gossip.action;
                std::optional<std::vector<TalkWay::Choice>> way = WayTo(info, script, talk.menu);
                talk.how = way ? TalkHow::Select : TalkHow::Unknown;
                if (way)
                    talk.way = std::move(*way);
            }
            auto const keep = [&talk, &better](auto& credited, auto key)
            {
                auto const [held, added] = credited.try_emplace(key, talk);
                if (!added && better(talk, held->second))
                    held->second = talk;
            };
            for (uint32 const item : items)
                if (talk.how != TalkHow::Unknown)
                    found.items[item].push_back(talk);
            for (auto const& [entry, isQuest] : credits)
            {
                if (isQuest)
                    keep(found.events, entry);
                else
                {
                    keep(found.own, (static_cast<uint64>(creature) << 32) | entry);
                    keep(found.kills, entry);
                }
            }
        }
    }
    return found;
}

// Whether the option of a talk is there for a bot on the quest, as far as its conditions name quests: 2 when one names
// this quest, 1 when none names any, 0 when they name others only
uint32 OffersFor(TalkCredit const& talk, uint32 questId)
{
    uint32 offers = 1;
    if (talk.how != TalkHow::Select)
        return offers;
    GossipMenuItemsMapBounds const items = sObjectMgr->GetGossipMenuItemsMapBounds(talk.menu);
    for (auto it = items.first; it != items.second; ++it)
    {
        if (it->second.OptionID != talk.option)
            continue;
        for (Condition const* condition : it->second.Conditions)
        {
            if (condition->NegativeCondition ||
                (condition->ConditionType != CONDITION_QUESTTAKEN && condition->ConditionType != CONDITION_QUESTSTATE))
                continue;
            if (condition->ConditionValue1 == questId)
                return 2;
            offers = 0;
        }
    }
    return offers;
}

// The talk that hands out a quest's item: one whose option names the quest first, a creature the world spawns before
// another, the lowest entry
TalkCredit ItemTalkOf(TalkCredits const& credits, uint32 questId, uint32 item)
{
    TalkCredit found;
    std::pair<uint32, bool> best{0, false};
    if (auto const it = credits.items.find(item); it != credits.items.end())
        for (TalkCredit const& talk : it->second)
        {
            std::pair const rank{OffersFor(talk, questId), credits.spawned.count(talk.creature) != 0};
            if (!rank.first || (found.creature && rank <= best))
                continue;
            found = talk;
            best = rank;
        }
    return found;
}

// How a kill objective's creature gives its credit by talk: its own gossip, else another creature's (TalkCredit's
// creature); a gossip creature without such a row is Unknown
TalkCredit TalkOf(TalkCredits const& credits, uint32 target)
{
    TalkCredit talk;
    CreatureTemplate const* info = sObjectMgr->GetCreatureTemplate(target);
    if (auto const own = credits.own.find((static_cast<uint64>(target) << 32) | target); own != credits.own.end())
    {
        talk = own->second;
        talk.creature = 0;
    }
    else if (info && (info->npcflag & UNIT_NPC_FLAG_GOSSIP))
        talk.how = TalkHow::Unknown;
    if (talk.how == TalkHow::None || talk.how == TalkHow::Unknown)
        if (auto const other = credits.kills.find(target);
            other != credits.kills.end() && other->second.how != TalkHow::Unknown && other->second.creature != target)
            talk = other->second;
    return talk;
}

// World thread, in GatherQuests (WT32a): the loot rows of creatures, skinning and objects and the reference loot, one
// query per table with the core's column types (LootStore::LoadLootTable), and the templates owning each loot id
void GatherSources(SourceGather& sources)
{
    auto const load = [](char const* table, std::vector<LootRow>& rows)
    {
        // The default loot mode only: the other modes are hard-mode loot a boss script switches on
        QueryResult result = WorldDatabase.Query(
            "SELECT Entry, Item, Reference, Chance, QuestRequired, GroupId, MinCount, "
            "MaxCount FROM {} WHERE LootMode = 0 OR (LootMode & {}) <> 0",
            table, static_cast<uint32>(LOOT_MODE_DEFAULT));
        if (!result)
            return;
        rows.reserve(result->GetRowCount());
        do
        {
            Field* fields = result->Fetch();
            LootRow row;
            row.lootId = fields[0].Get<uint32>();
            row.reference = static_cast<uint32>(std::abs(fields[2].Get<int32>()));
            row.item = row.reference ? 0 : fields[1].Get<uint32>();
            row.chance = fields[3].Get<float>();
            row.questRequired = fields[4].Get<bool>();
            row.groupId = fields[5].Get<uint8>();
            row.minCount = fields[6].Get<uint8>();
            row.maxCount = fields[7].Get<uint8>();
            // The core never drops an item without a template (LootGroupInvalidSelector, Loot::AddItem)
            if (row.reference || sObjectMgr->GetItemTemplate(row.item))
                rows.push_back(row);
        } while (result->NextRow());
    };
    load("creature_loot_template", sources.tables[static_cast<std::size_t>(SourceKind::Corpse)]);
    load("skinning_loot_template", sources.tables[static_cast<std::size_t>(SourceKind::Skin)]);
    load("gameobject_loot_template", sources.tables[static_cast<std::size_t>(SourceKind::Object)]);
    load("reference_loot_template", sources.references);
    for (auto const& [entry, creature] : *sObjectMgr->GetCreatureTemplates())
    {
        if (creature.lootid)
            sources.owners.push_back({SourceKind::Corpse, creature.lootid, entry});
        if (creature.SkinLootId)
            sources.owners.push_back({SourceKind::Skin, creature.SkinLootId, entry});
    }
    // Chests (herbs and veins too) and fishing holes
    for (auto const& [entry, object] : *sObjectMgr->GetGameObjectTemplates())
        if (uint32 const lootId = object.GetLootId())
            sources.owners.push_back({SourceKind::Object, lootId, entry});
}

// World thread, in GatherQuests: the start items that put on an aura which a talk (15), an object's or area trigger's
// script (22) or a menu (14) asks for
void GatherWears(std::vector<QuestRecord>& quests)
{
    std::unordered_set<uint32> asked;
    QueryResult result = WorldDatabase.Query(
        "SELECT DISTINCT ConditionValue1 FROM conditions WHERE ConditionTypeOrReference = {} AND NegativeCondition = 0 "
        "AND SourceTypeOrReferenceId IN ({}, {}, {})",
        static_cast<uint32>(CONDITION_AURA), static_cast<uint32>(CONDITION_SOURCE_TYPE_GOSSIP_MENU),
        static_cast<uint32>(CONDITION_SOURCE_TYPE_GOSSIP_MENU_OPTION),
        static_cast<uint32>(CONDITION_SOURCE_TYPE_SMART_EVENT));
    if (!result)
        return;
    do
        asked.insert(result->Fetch()[0].Get<uint32>());
    while (result->NextRow());
    for (QuestRecord& record : quests)
    {
        Quest const* const quest = sObjectMgr->GetQuestTemplate(record.id);
        ItemTemplate const* const item =
            quest && quest->GetSrcItemId() ? sObjectMgr->GetItemTemplate(quest->GetSrcItemId()) : nullptr;
        if (!item)
            continue;
        for (auto const& use : item->Spells)
        {
            uint32 const spellId = use.SpellId > 0 && use.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE ? use.SpellId : 0;
            SpellInfo const* const spell = asked.count(spellId) ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
            if (!spell)
                continue;
            for (SpellEffectInfo const& effect : spell->Effects)
                if (effect.IsAura() && effect.TargetA.GetTarget() == TARGET_UNIT_CASTER)
                {
                    record.wearItem = item->ItemId;
                    record.wearAura = spellId;
                }
        }
    }
}

// World thread only: copies the quest templates, relations, POIs, area triggers and the spawns of givers, enders and
// kill or object targets (GM commands change these stores at runtime), so the worker reads only this copy. WT33b: each
// POI point carries its baked floor from `floors`. WQ13: `fields` gets every continent spawn for the node targets
QuestGather GatherQuests(QuestPoiZStore const& floors, std::vector<FieldSpawn>& fields)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::GatherQuests");
    QuestGather input;
    std::unordered_set<uint64> targets;  // EntryKey of kill and object targets
    for (auto const& [id, quest] : sObjectMgr->GetQuestTemplates())
    {
        if (!quest)
            continue;
        QuestRecord record = RecordOf(quest);
        for (QuestObjective const& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Kill || objective.kind == ObjectiveKind::Object)
                targets.insert(Detail::EntryKey(objective.target, objective.kind == ObjectiveKind::Object));
        if (QuestPOIVector const* pois = sObjectMgr->GetQuestPOIVector(id))
            for (QuestPOI const& poi : *pois)
            {
                PoiInput entry{id, poi.ObjectiveIndex, poi.MapId, {}, {}, poi.Id};
                entry.points.reserve(poi.points.size());
                entry.floors.reserve(poi.points.size());
                // The core loads the points ordered by Idx2, dense from 0: a point's index is the table's PointIdx
                for (std::size_t i = 0; i < poi.points.size(); ++i)
                {
                    entry.points.emplace_back(static_cast<float>(poi.points[i].x), static_cast<float>(poi.points[i].y));
                    std::optional<float> const floor = floors.Floor(id, poi.Id, static_cast<uint32>(i), poi.MapId);
                    entry.floors.push_back(floor ? *floor : NO_FLOOR);
                }
                input.pois.push_back(std::move(entry));
            }
        input.quests.push_back(std::move(record));
    }
    GatherWears(input.quests);

    std::unordered_set<uint64> related;  // EntryKey of givers and enders
    auto const givesQuests = [](uint32 entry)
    {
        CreatureTemplate const* const creature = sObjectMgr->GetCreatureTemplate(entry);
        return creature && (creature->npcflag & UNIT_NPC_FLAG_QUESTGIVER) != 0;
    };
    auto const relate = [&input, &related, &givesQuests](QuestRelations const* relations, bool isObject, bool ender)
    {
        if (!relations)
            return;
        for (auto const& [entry, questId] : *relations)
        {
            // Events WHE3d: a running holiday hands its quests to commoners of every city; one whose template is no
            // quest giver offers nothing, and a bot sent there finds no quest
            if (!isObject && !givesQuests(entry))
                continue;
            input.relations.push_back({questId, entry, isObject, ender});
            related.insert(Detail::EntryKey(entry, isObject));
        }
    };
    relate(sObjectMgr->GetCreatureQuestRelationMap(), false, false);
    relate(sObjectMgr->GetCreatureQuestInvolvedRelationMap(), false, true);
    relate(sObjectMgr->GetGOQuestRelationMap(), true, false);
    relate(sObjectMgr->GetGOQuestInvolvedRelationMap(), true, true);
    GatherCalls(input);
    for (QuestRelation const& relation : input.relations)
        related.insert(Detail::EntryKey(relation.entry, relation.isObject));

    // WT35a: an event quest a giver escorts or leads (QuestEvent::Escort); questing-4 QU25: one whose giver is beaten
    // down for it, the lowest such giver (TalkHow::Beat)
    std::unordered_set<uint32> escorts;
    std::unordered_map<uint32, uint32> beaten;  // quest -> giver
    std::unordered_set<uint32> accepted;        // WQC1: given by the accept alone (GivenByAccept)
    std::unordered_map<uint32, uint32> scenes;  // WQC1: quest -> the giver whose scene gives its event
    auto const lowest = [](std::unordered_map<uint32, uint32>& givers, uint32 questId, uint32 entry)
    {
        if (auto const [found, added] = givers.try_emplace(questId, entry); !added)
            found->second = std::min(found->second, entry);
    };
    TalkCredits const talkCredits = GatherTalkCredits();
    if (QuestRelations const* starters = sObjectMgr->GetCreatureQuestRelationMap())
        for (auto const& [entry, questId] : *starters)
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
            if (!quest || !quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT))
                continue;
            if (StartsEscort(entry, questId))
                escorts.insert(questId);
            else if (BeatenForEvent(entry, questId))
                lowest(beaten, questId, entry);
            auto const spawns = talkCredits.spawned.find(entry);
            if (StartsScene(entry, questId, spawns == talkCredits.spawned.end() ? nullptr : &spawns->second))
                lowest(scenes, questId, entry);
            if (!escorts.count(questId) && !beaten.count(questId) && GivenByAccept(entry, questId))
                accepted.insert(questId);
        }
    for (QuestRecord& record : input.quests)
        if (record.event == QuestEvent::Script && escorts.count(record.id))
            record.event = QuestEvent::Escort;
        else if (record.event == QuestEvent::Script && accepted.count(record.id))
            record.event = QuestEvent::None;

    GatherSources(input.sources);
    std::unordered_set<uint64> sourceEntries;  // EntryKey of loot owners
    for (LootOwner const& owner : input.sources.owners)
        sourceEntries.insert(Detail::EntryKey(owner.entry, owner.kind == SourceKind::Object));

    // WT32b: the facts of a loot-owning creature the per-bot filters need, once per template. The sides are the
    // player factions of a human (template 1) and an orc (2); a creature friendly to a side is no place for it
    FactionTemplateEntry const* const sideFactions[2] = {sFactionTemplateStore.LookupEntry(1),
                                                         sFactionTemplateStore.LookupEntry(2)};
    std::unordered_map<uint32, std::pair<uint16, uint8>> creatureFacts;
    auto const factsOf = [&creatureFacts, &sideFactions](uint32 entry)
    {
        auto const [cached, added] = creatureFacts.try_emplace(entry);
        if (!added)
            return cached->second;
        if (CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry))
        {
            cached->second.first = static_cast<uint16>(creature->GetRequiredLootSkill());
            FactionTemplateEntry const* faction = sFactionTemplateStore.LookupEntry(creature->faction);
            for (uint32 team = 0; faction && team < 2; ++team)
                if (sideFactions[team] && faction->IsFriendlyTo(*sideFactions[team]) &&
                    !faction->IsHostileTo(*sideFactions[team]))
                    cached->second.second |= static_cast<uint8>(1u << team);
        }
        return cached->second;
    };
    // WT35f: a kill objective's creature that gives its credit through its gossip, for the sides it is friendly to;
    // WQC1: another creature that gives it, for the sides it is not hostile to (a neutral town's has a talk too)
    auto const talkerSides = [](uint32 entry)
    {
        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry);
        return static_cast<uint8>(creature ? 3 & ~GiverHostility(creature->faction) : 0);
    };
    std::unordered_map<uint32, TalkCredit> talks;
    std::unordered_set<uint32> talkers;
    for (QuestRecord& record : input.quests)
        for (QuestObjective& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Kill)
            {
                auto const [cached, added] = talks.try_emplace(objective.target);
                if (added)
                {
                    TalkCredit& talk = cached->second;
                    talk = TalkOf(talkCredits, objective.target);
                    talk.friendlyTo = talk.creature ? talkerSides(talk.creature) : factsOf(objective.target).second;
                    if (talk.creature)
                        targets.insert(Detail::EntryKey(talk.creature, false));
                    if (talk.how != TalkHow::None)
                        talkers.insert(talk.creature ? talk.creature : objective.target);
                }
                objective.talk = cached->second;
            }
    // Questing-coverage: an item a creature hands out in its talk; the index drops the talk where the item has another
    // source (placeTalk)
    for (QuestRecord& record : input.quests)
        for (QuestObjective& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Item)
            {
                objective.talk = ItemTalkOf(talkCredits, record.id, objective.target);
                if (!objective.talk.creature)
                    continue;
                objective.talk.friendlyTo = talkerSides(objective.talk.creature);
                targets.insert(Detail::EntryKey(objective.talk.creature, false));
            }
    // WQC1: a creature to kill that no spawn holds and the giver brings out at the accept: the giver's scene
    std::unordered_map<uint32, QuestRecord*> summoned;
    for (QuestRecord& record : input.quests)
        for (QuestObjective& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Kill && objective.talk.how == TalkHow::None &&
                !talkCredits.spawned.count(objective.target))
                summoned.emplace(record.id, &record);
    if (QuestRelations const* starters = sObjectMgr->GetCreatureQuestRelationMap())
        for (auto const& [entry, questId] : *starters)
            if (auto const found = summoned.find(questId); found != summoned.end())
                for (QuestObjective& objective : found->second->objectives)
                    if (objective.kind == ObjectiveKind::Kill && objective.talk.how == TalkHow::None &&
                        !talkCredits.spawned.count(objective.target) &&
                        SummonsAtAccept(entry, questId, objective.target))
                        objective.talk = {TalkHow::Guard, 0, 0, factsOf(entry).second, entry};
    // WT35g: an event quest's talker, the chain's last link after its use; WQC1: or the event's own work
    for (QuestRecord& record : input.quests)
        if (auto const scene = scenes.find(record.id); record.event == QuestEvent::Escort && scene != scenes.end())
        {
            record.event = QuestEvent::Script;
            record.eventUse.talk = {TalkHow::Guard, 0, 0, factsOf(scene->second).second, scene->second};
        }
        else if (record.event == QuestEvent::Script)
            if (auto const it = talkCredits.events.find(record.id); it != talkCredits.events.end())
            {
                record.eventUse.talk = it->second;
                record.eventUse.talk.friendlyTo = talkerSides(it->second.creature);
                targets.insert(Detail::EntryKey(it->second.creature, false));
                talkers.insert(it->second.creature);
            }
            // Questing-4 QU25: the beaten giver, sought as the event's creature (QuestExec::KillEntries)
            else if (auto const giver = beaten.find(record.id); giver != beaten.end())
            {
                record.eventUse.talk = {TalkHow::Beat, 0, 0, factsOf(giver->second).second, giver->second};
                record.eventUse.seek = {giver->second};
            }
            else if (scene != scenes.end())
                record.eventUse.talk = {TalkHow::Guard, 0, 0, factsOf(scene->second).second, scene->second};

    // WT35h: the sides a giver or ender creature is hostile to, once per template (GiverHostility). Questing-3 QT45b:
    // a faction with reputation too, by the sides' base standings, so the other side's city givers are hostile to a
    // bot; a faction both sides earn standing with is left to the bot's standing, which the runtime hand-in test reads
    std::unordered_map<uint32, uint8> hostility;
    auto const hostileTo = [&hostility](uint32 entry)
    {
        auto const [cached, added] = hostility.try_emplace(entry, uint8(0));
        if (added)
            if (CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(entry))
                cached->second = GiverHostility(creature->faction);
        return cached->second;
    };
    auto const spawn =
        [&input, &related, &targets, &sourceEntries, &factsOf, &hostileTo](
            bool isObject, uint32 guid, uint32 entry, uint32 mapId, float x, float y, float z, uint32 phaseMask)
    {
        uint64 const key = Detail::EntryKey(entry, isObject);
        if (related.count(key))
        {
            QuestPlace place{mapId, x, y, z, entry, isObject};
            place.spawn = guid;
            if (!ResolveArea(mapId, x, y, z, place.zoneId, place.areaId))
                ++input.unresolved;
            place.hostileTo = isObject ? 0 : hostileTo(entry);
            place.otherPhase = !(phaseMask & PHASEMASK_NORMAL);
            if (place.otherPhase || place.hostileTo)
            {
                CreatureTemplate const* const creature = isObject ? nullptr : sObjectMgr->GetCreatureTemplate(entry);
                FactionTemplateEntry const* const faction =
                    creature ? sFactionTemplateStore.LookupEntry(creature->faction) : nullptr;
                PlaceGate::Mark(place, phaseMask, faction ? faction->faction : 0);
            }
            input.places.push_back(place);
        }
        if (targets.count(key))
            input.targets.push_back({entry, isObject, mapId, x, y, z});
        if (sourceEntries.count(key))
        {
            SourceSpawn source{entry, isObject, mapId, x, y, z};
            if (!isObject)
                std::tie(source.skill, source.friendlyTo) = factsOf(entry);
            input.sources.spawns.push_back(source);
        }
    };
    // WT35b: the spawns of every creature or object a use rule may name (the index places a rule's objective there)
    GatherUses(input);
    for (UseSpell const& spell : input.uses.spells)
    {
        for (UseEntry const& named : spell.named)
            targets.insert(Detail::EntryKey(named.entry, named.isObject));
        for (uint32 const object : spell.focusObjects)
            targets.insert(Detail::EntryKey(object, true));
    }
    std::unordered_set<uint32> itemQuests;
    for (UseItem const& item : input.uses.items)
    {
        itemQuests.insert(item.questId);
        for (uint32 const object : item.lockObjects)
            targets.insert(Detail::EntryKey(object, true));
    }
    // An item that needs no place is used at the quest's giver (QuestUseTable::AnywhereRule)
    for (QuestRelation const& relation : input.relations)
        if (!relation.ender && itemQuests.count(relation.questId))
            targets.insert(Detail::EntryKey(relation.entry, relation.isObject));
    for (SpellHit const& hit : input.uses.hits)
        targets.insert(Detail::EntryKey(hit.creature, false));
    for (CreatorObject const& creator : input.uses.creators)
        targets.insert(Detail::EntryKey(creator.object, true));
    // The spawns of what brings a hidden source out
    GatherBrings(input, [&factsOf](uint32 entry) { return factsOf(entry).second; });
    input.handBrings = HandBrings::Rows();
    for (HandBring const& row : input.handBrings)
    {
        if (row.anchor)
            targets.insert(Detail::EntryKey(row.anchor, false));
        for (uint32 const foe : row.foes)
            targets.insert(Detail::EntryKey(foe, false));
    }
    for (BringFact const& fact : input.brings)
        if (BringsAtTarget(fact.how))
            targets.insert(Detail::EntryKey(fact.via, fact.how == BringHow::Object));
    // The kill objectives whose creature no player can attack: a marker, or one that a script opens
    constexpr uint32 CLOSED_FLAGS = UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_IMMUNE_TO_PC | UNIT_FLAG_NOT_SELECTABLE;
    for (QuestRecord const& record : input.quests)
        for (QuestObjective const& objective : record.objectives)
            if (CreatureTemplate const* goal =
                    objective.kind == ObjectiveKind::Kill ? sObjectMgr->GetCreatureTemplate(objective.target) : nullptr)
                if ((goal->unit_flags & CLOSED_FLAGS) || (goal->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER) ||
                    factsOf(objective.target).second == 3)
                    input.closed.insert(objective.target);
    // The acts a script credits, and the spawns they are done at
    GatherActs(input);
    for (QuestActFact const& fact : input.acts)
    {
        if (fact.row.creature)
            targets.insert(Detail::EntryKey(fact.row.creature, false));
        for (uint32 const entry : fact.row.act.entries)
            targets.insert(Detail::EntryKey(entry, fact.row.act.how == ActHow::Click));
    }
    // The creatures whose kills credit another one, which the index seeks where that one is not to be killed
    for (KillCreditSource const& source : input.uses.killCredits)
        targets.insert(Detail::EntryKey(source.creature, false));
    // The vendors of the quests' items
    GatherQuestItems(input, hostileTo);
    for (SellFact const& sell : input.sells)
        targets.insert(Detail::EntryKey(sell.vendor, false));
    for (HitCredit const& hit : input.uses.hitCredits)
        targets.insert(Detail::EntryKey(hit.entry, hit.isObject));
    for (HandUse const& use : input.uses.handUses)
        for (uint32 const entry : use.entries)
            targets.insert(Detail::EntryKey(entry, use.kind == UseKind::Object || use.kind == UseKind::Focus));
    // Game event spawns exist only while their event runs; the holidays that run now do so until the next start
    std::unordered_set<uint32> const creatureEvents = AbsentEventCreatureSpawns();
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
        if (!creatureEvents.count(guid))
        {
            spawn(false, guid, data.id, data.mapid, data.posX, data.posY, data.posZ, data.phaseMask);
            if (talkers.count(data.id))
                AlongPath(input, guid, data);
            if (std::optional<FieldSpawn> const field = FieldCreature(guid, data))
                fields.push_back(*field);
        }
    std::unordered_set<uint32> const objectEvents = AbsentEventObjectSpawns();
    for (auto const& [guid, data] : sObjectMgr->GetAllGOData())
        if (!objectEvents.count(guid))
        {
            spawn(true, guid, data.id, data.mapid, data.posX, data.posY, data.posZ, data.phaseMask);
            if (std::optional<FieldSpawn> const field = FieldObject(guid, data))
                fields.push_back(*field);
        }

    for (uint32 trigger = 1; trigger < AREATRIGGER_ID_LIMIT; ++trigger)
    {
        uint32 const questId = sObjectMgr->GetQuestForAreaTrigger(trigger);
        AreaTrigger const* at = questId ? sObjectMgr->GetAreaTrigger(trigger) : nullptr;
        if (!at)
            continue;
        float const radius = at->radius > 0.0f ? at->radius : 0.5f * std::hypot(at->length, at->width);
        input.triggers.push_back({questId, trigger, at->map, at->x, at->y, at->z, radius});
    }
    MarkDungeonEnders(input,
                      [](uint32 mapId)
                      {
                          MapEntry const* map = sMapStore.LookupEntry(mapId);
                          return map && map->IsDungeon();
                      });
    return input;
}

}  // namespace

bool DeadlyByAwareness(Place const& place, std::uint8_t level, std::uint8_t side)
{
    return Awareness::GroundAt(place.map, place.x, place.y, place.z, level, side ? TEAM_HORDE : TEAM_ALLIANCE) ==
           DangerRules::Ground::Deadly;
}

QuestJobData QuestJobDataNow()
{
    QuestJobData data;
    data.indexes = IndexesReady() ? Indexes() : nullptr;
    data.quests = QuestsReady() ? Quests() : nullptr;
    data.stats = QuestStats();
    data.crowding = Crowding();
    data.nodes = Nodes();
    data.zones = Zones();
    return data;
}

namespace
{
std::string PlaceCensusText(std::array<uint32, PLACE_FROMS> const& counts)
{
    std::string text;
    for (std::size_t i = 0; i < PLACE_FROMS; ++i)
        text += Acore::StringFormat("{}{} {}", i ? ", " : "", counts[i], PLACE_FROM_NAMES[i]);
    return text;
}

// WT32b: objectives by where their places come from (PLAN 3.1's six; `use` and the baked floor do not exist yet, so
// `poi` is what rule 5 would serve), and what the item objectives had before the sources
void LogPlaceCensus(QuestIndexStats const& s)
{
    LOG_INFO("playerbots",
             "Quest index places: {} objectives ({} turn-ins apart) by place source: {}; item objectives: {}; before "
             "the sources they were {} poi, {} none",
             s.objectives - s.turnins, s.turnins, PlaceCensusText(s.placeFrom), PlaceCensusText(s.itemPlaceFrom),
             s.itemBeforePoi, s.itemBeforeNone);
}
}  // namespace

// Questing WQ38: the list of quests known to be impossible (playerbots_quest_impossible: quest, cause word, note), read
// at startup on the world thread as the floors are; each listed quest's record carries its cause word into the index
// (an empty word reads "other"). A change of the list needs a restart
void MarkImpossible(std::vector<QuestRecord>& quests)
{
    std::unordered_map<uint32, std::string> causes;
    if (PreparedQueryResult result =
            PlayerbotsDatabase.Query(PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_QUEST_IMPOSSIBLE)))
    {
        do
        {
            Field* fields = result->Fetch();
            std::string cause = fields[1].Get<std::string>();
            causes[fields[0].Get<uint32>()] = cause.empty() ? std::string("other") : std::move(cause);
        } while (result->NextRow());
    }
    uint32 marked = 0;
    for (QuestRecord& quest : quests)
        if (auto const it = causes.find(quest.id); it != causes.end())
        {
            quest.impossible = it->second;
            ++marked;
        }
    LOG_INFO("server.loading", "Quest index: {} quests listed as impossible ({} rows in playerbots_quest_impossible)",
             marked, causes.size());
}

void StartQuestIndex()
{
    QuestIndexState expected = QuestIndexState::NotStarted;
    if (!questState.compare_exchange_strong(expected, QuestIndexState::Building))
        return;  // once: quest data is static after startup (WT.12)

    // questing-2 QS.6: the plan's copy of the standard quest XP per level (Take::LEVEL_XP) is the server's table
    for (std::size_t level = 1; level <= Take::LEVEL_XP.size(); ++level)
    {
        QuestXPEntry const* entry = sQuestXPStore.LookupEntry(static_cast<uint32>(level));
        if (entry && entry->Exp[Take::LEVEL_XP_COLUMN] == Take::LEVEL_XP[level - 1])
            continue;
        LOG_ERROR("playerbots", "Planner quests: Take::LEVEL_XP differs from QuestXP.dbc at level {}", level);
        break;
    }

    auto const gatherStart = std::chrono::steady_clock::now();
    // WT33b: the floors are read here on the world thread (a startup query, as the gather's WorldDatabase reads) and
    // dropped after the gather: the index carries them
    std::shared_ptr<QuestGather> input;
    auto fieldSpawns = std::make_shared<std::vector<FieldSpawn>>();  // WQ13: apart from `input`, which a worker moves
    {
        QuestPoiZStore floors;
        floors.Load();
        input = std::make_shared<QuestGather>(GatherQuests(floors, *fieldSpawns));
        MarkImpossible(input->quests);
    }
    LeaveOutClosedPlaces(*input, *fieldSpawns);  // GP8 (PlannerFields.cpp)
    uint32 const gatherMs = MsSince(gatherStart);
    LOG_INFO(
        "server.loading",
        "Quest index: gathered {} quests in {} ms ({} relations, {} giver and ender spawns, {} target spawns, {} "
        "POIs, {} area triggers; {} spawns unresolved; {} source items with an on-use spell, {} use spells, {} spell "
        "hits, {} creator objects; {} corpse, {} skin, {} object and {} reference loot rows, {} loot owners, {} "
        "source spawns)",
        input->quests.size(), gatherMs, input->relations.size(), input->places.size(), input->targets.size(),
        input->pois.size(), input->triggers.size(), input->unresolved, input->uses.items.size(),
        input->uses.spells.size(), input->uses.hits.size(), input->uses.creators.size(),
        input->sources.tables[0].size(), input->sources.tables[1].size(), input->sources.tables[2].size(),
        input->sources.references.size(), input->sources.owners.size(), input->sources.spawns.size());

    bool const posted = Pool().Post(
        [input, gatherMs]
        {
            auto const buildStart = std::chrono::steady_clock::now();
            try
            {
                auto index = std::make_shared<QuestIndex>(QuestIndex::Build(std::move(*input)));
                QuestExec::MarkRefusals(index->quests);  // WT36a: before the publish, so every reader sees it
                // Dungeons WD27 (WD.33): a quest done inside a dungeon though handed in outside; the map store is
                // read only after the server's start
                MarkDungeonObjectives(index->quests,
                                      [](std::uint32_t mapId)
                                      {
                                          MapEntry const* map = sMapStore.LookupEntry(mapId);
                                          return map && map->IsDungeon();
                                      });
                // questing-4 QU5: a class quest version for its home's races
                std::uint32_t const narrowed = ClassQuests::NarrowToHomes(*index);
                // questing-4 QU6: the class quests a race has no version of outside another's start zone
                auto const abroad = ClassQuests::MarkAbroad(*index);
                ClassQuests::JoinInto(*index);  // WU38: after the refusals; the planner job reads the rows
                index->stats.gatherMs = gatherMs;
                index->stats.buildMs = MsSince(buildStart);
                QuestIndexStats const& s = index->stats;
                LOG_INFO("playerbots",
                         "Quest index built in {} ms on a worker: {} quests, {} givers, {} enders, {} camps, {} "
                         "objectives ({} without area), {} quests without a giver, about {:.1f} MB (estimate)",
                         s.buildMs, s.quests, s.givers, s.enders, s.camps, s.objectives, s.withoutArea, s.withoutGiver,
                         static_cast<double>(s.estimatedBytes) / BYTES_PER_MB);
                LogPlaceCensus(s);
                ClassQuests::JoinCounts const classCounts = ClassQuests::CountsOf(index->classRows);
                LOG_INFO("playerbots",
                         "Quest index class quests (planner feed): {} class quests, {} steps, {} refused on a side, "
                         "{} not in the index, {} narrowed to their home's races",
                         classCounts.classQuests, classCounts.steps, classCounts.refused, classCounts.missing,
                         narrowed);
                std::string takenAbroad;
                for (auto const& [quest, races] : abroad)
                    takenAbroad += " " + std::to_string(quest) + ":" + std::to_string(races);
                LOG_INFO("playerbots",
                         "Quest index: {} class quests a race may take in another's start zone (quest:races):{}",
                         abroad.size(), takenAbroad);
                LogCapabilityCensus(*index);
                QuestUseStats const& u = index->uses.stats;
                LOG_INFO("playerbots",
                         "Quest index: {} use rules for {} quests ({} summon, {} transform), {} source spells name "
                         "nothing, {} violations",
                         u.rules, u.quests, u.summons, u.transforms, u.unnamed, u.violations);
                SourceStats const& src = index->sources.stats;
                LOG_INFO("playerbots",
                         "Quest index: {} item sources ({} corpse, {} skin, {} object) for {} items, {} source "
                         "spawns; {} references expanded, {} rings ended, {} missing references skipped, {} invalid "
                         "loot rows; built in {} ms, about {:.1f} MB (estimate)",
                         src.sources[0] + src.sources[1] + src.sources[2], src.sources[0], src.sources[1],
                         src.sources[2], src.items, src.spawns, src.references, src.rings, src.missing, src.invalid,
                         src.buildMs, static_cast<double>(index->sources.EstimateBytes()) / BYTES_PER_MB);
                if (u.violations)
                {
                    std::vector<std::string> const violations = index->uses.Violations();
                    constexpr std::size_t SHOWN = 5;
                    for (std::size_t i = 0; i < std::min(SHOWN, violations.size()); ++i)
                        LOG_ERROR("playerbots", "Quest index: use rule violation: {}", violations[i]);
                }
                questBook.Publish(std::move(index));
                questState.store(QuestIndexState::Ready, std::memory_order_release);
                PublishNodeZones();  // questing-3 QT3b: when the node targets came first
                StartDropRows();     // WR20a: the recipe index's drop rows read the source index
            }
            catch (std::exception const& e)
            {
                questState.store(QuestIndexState::Failed, std::memory_order_release);
                LOG_ERROR("playerbots", "Quest index: the build failed: {}", e.what());
                QuestIndexFailed();
            }
        });
    if (!posted)
    {
        questState.store(QuestIndexState::Failed, std::memory_order_release);
        LOG_ERROR("server.loading", "Quest index: the planner pool is not running; no quest index");
        QuestIndexFailed();
    }
    // QS23: the node targets' build, posted after the quest index's so that one's ready time stays as it was
    PostNodeTargetsBuild(std::move(fieldSpawns));
    LoadQuestStats();
}

// Questing-2 QS21, QS24d: `playerbots planner benchfixture`: the quest index's and the node targets' inputs gathered
// again as StartQuestIndex and LoadNodeTargets gather them (read-only, on the world thread; a stall of seconds, for a
// lab) and written to <LogsDir>/quest-bench-fixture.bin for tests/quest-route-bench-selftest.cpp. The counts are the
// startup line's. Nothing is written while the node targets' tables hold no dataset (one build row and its rows)
bool HandleBenchFixtureCommand(ChatHandler* handler, char const* /*args*/)
{
    auto const start = std::chrono::steady_clock::now();
    BenchFixture::Fixture fixture;
    {
        QuestPoiZStore floors;
        floors.Load();
        fixture.gather = GatherQuests(floors, fixture.fieldSpawns);
        MarkImpossible(fixture.gather.quests);
    }
    NodeTargetTables tables = QueryNodeTargetTables();
    if (tables.builds.size() != 1 || tables.rows.empty())
    {
        handler->SendErrorMessage(
            "BENCH: the node targets' tables hold {} build rows and {} target rows, not one build row and its rows: "
            "no fixture written",
            tables.builds.size(), tables.rows.size());
        return false;
    }
    fixture.nodeBuild = std::move(tables.builds.front());
    fixture.nodeRows = std::move(tables.rows);
    uint32 const gatherMs = MsSince(start);
    std::string const bytes = BenchFixture::Write(fixture);
    std::string dir = sConfigMgr->GetOption<std::string>("LogsDir", "", false);
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
        dir += '/';
    std::string const path = dir + "quest-bench-fixture.bin";
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file || !file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())))
    {
        handler->SendErrorMessage("BENCH: cannot write {}", path);
        return false;
    }
    std::string counts;
    for (BenchFixture::Count const& count : BenchFixture::CountsOf(fixture))
        counts += Acore::StringFormat("{}{} {}", counts.empty() ? "" : ", ", count.value, count.name);
    handler->PSendSysMessage(
        "BENCH fixture format {}: gathered in {} ms: {}; node targets {} (graph {} of {} nodes); {} bytes; file {}",
        BenchFixture::FORMAT, gatherMs, counts, fixture.nodeBuild.build, fixture.nodeBuild.graphTag,
        fixture.nodeBuild.graphNodes, bytes.size(), path);
    return true;
}

std::shared_ptr<QuestIndex const> Quests() { return questBook.Current(); }

bool QuestsReady() { return questState.load(std::memory_order_acquire) == QuestIndexState::Ready; }

std::string QuestIndexStatus()
{
    QuestIndexState const state = questState.load(std::memory_order_acquire);
    std::shared_ptr<QuestIndex const> const quests = state == QuestIndexState::Ready ? Quests() : nullptr;
    if (!quests)
        return Acore::StringFormat("PLANNER quest index: {}", state == QuestIndexState::Building ? "building"
                                                              : state == QuestIndexState::Failed ? "failed"
                                                                                                 : "not started");
    QuestIndexStats const& s = quests->stats;
    QuestUseStats const& u = quests->uses.stats;
    ClassQuests::JoinCounts const classCounts = ClassQuests::CountsOf(quests->classRows);
    return Acore::StringFormat(
        "PLANNER quest index: ready, {} quests, {} places ({} givers, {} enders, {} unresolved), {} camps, {} "
        "objectives "
        "({} without area), {} quests without a giver, gathered in {} ms, built in {} ms on a worker, about {:.1f} MB "
        "(estimate); use rules: {} for {} quests ({} unit, {} dead, {} object, {} focus), {} source spells name "
        "nothing, {} violations; item sources: {} corpse, {} skin, {} object for {} items; class quests: {} ({} steps, "
        "{} refused on a "
        "side, {} not in the index)",
        s.quests, s.places, s.givers, s.enders, s.unresolved, s.camps, s.objectives, s.withoutArea, s.withoutGiver,
        s.gatherMs, s.buildMs, static_cast<double>(s.estimatedBytes) / BYTES_PER_MB, u.rules, u.quests, u.byKind[0],
        u.byKind[1], u.byKind[2], u.byKind[3], u.unnamed, u.violations, quests->sources.stats.sources[0],
        quests->sources.stats.sources[1], quests->sources.stats.sources[2], quests->sources.stats.items,
        classCounts.classQuests, classCounts.steps, classCounts.refused, classCounts.missing);
}

// The class-quest table's spells the bot's class trainer teaches (upkeep WU20a): their quests are ordinary ones
std::vector<uint32> ClassTrainerTaught(UpkeepIndex const& upkeep, uint8 cls)
{
    std::vector<uint32> taught;
    TrainerList const* list = upkeep.ClassList(cls);
    if (!list)
        return taught;
    for (ClassQuests::Entry const& entry : ClassQuests::TABLE)
        if (entry.learns && (list->Find(entry.learns) != TrainerList::NOT_FOUND ||
                             list->Teacher(entry.learns) != TrainerList::NOT_FOUND))
            taught.push_back(entry.learns);
    std::sort(taught.begin(), taught.end());
    taught.erase(std::unique(taught.begin(), taught.end()), taught.end());
    return taught;
}

Compute GoalsCompute(Goals::Situation const& situation, UpkeepNeeds::NeedRates const& rates,
                     SkillPath::PathInputs pathInputs, NodeRoute::Meter* meter)
{
    QuestJobData data = QuestJobDataNow();
    // Questing-4 QU49: read here, on the world thread, and copied into the job (the worker reads no config)
    uint32 const drawControlPercent = sPlayerbotAIConfig.Questing.DrawControlPercent;
    return [data = std::move(data), route = RouteCostInputsNow(), situation, rates, pathInputs = std::move(pathInputs),
            pathData = PathDataNow(), upkeep = CurrentUpkeepIndex(), meter,
            drawControlPercent](Snapshot const& snapshot) -> std::optional<Payload>
    {
        // A failed job answers without a plan: its bot falls back at once (fallback_failed) instead of waiting out
        // the pool's keep time for a result that never comes
        if (!data.quests)
            return Payload{GoalsAnswer{}};
        auto const started = std::chrono::steady_clock::now();
        std::shared_ptr<Goals::GoalPlan const> plan;
        std::shared_ptr<SkillPath::Path const> path;
        std::shared_ptr<Materials::Rates const> gatherRates;
        try
        {
            // The needs list on the worker: its reserve and shortfall feed the need factor (upkeep WU16, §3.10); the
            // skill path between the needs without it and with its recipes and ranks (professions WR11)
            Goals::Situation filled = situation;
            // Questing-3 QT3b (design 8): the far route is the bot's way on once the nodes' zones are published,
            // which needs the quest index and the node targets (PublishNodeZones)
            filled.routeMoves = data.zones != nullptr;
            if (upkeep && filled.governed)
                filled.trainerTaught = ClassTrainerTaught(*upkeep, snapshot.cls);
            // The way's price from the bot's route snapshot, this job's own (planning WN1a)
            RouteContext context = data.Context(JobTravel(route, snapshot.route));
            if (upkeep)
            {
                UpkeepNeeds::NeedList needs;
                path = NeedsWithPath(snapshot, *upkeep, rates, pathInputs, pathData, needs);
                NeedBridge::Fill(filled, NeedBridge::InputsOf(needs));
                // PY14: the stops of the wanted kind are only candidates; the vendor must sell the item
                NeedBridge::DropUncoveredShops(filled,
                                               UpkeepNeeds::VendorCover(*upkeep, snapshot, needs, filled.stockWanted));
                // NQ7: a pressing training's trainer by the journey, on a search allowance of its own
                TravelCost const trainerTravel =
                    filled.training.due ? JobTravel(route, snapshot.route, NeedBridge::TRAINER_SEARCHES) : TravelCost{};
                NeedBridge::PlaceOwnStops(filled, needs, *upkeep, snapshot.race, snapshot.cls, snapshot.position,
                                          snapshot.runSpeed, trainerTravel);
                // Strength (SG6): at a checkpoint the parts and prices Choose reads, from this needs list; SG7: with
                // gear far behind a typical upgrade's price from the market's immutable snapshot
                if (filled.strengthAsked)
                {
                    filled.strength.parts = snapshot.strength;
                    Strength::CompleteParts(filled.strength.parts, needs);
                    filled.strength.money =
                        Strength::MoneyOf(needs, snapshot.money, filled.reserveCopper, rates.earnCopperPerMinute);
                    if (Strength::LevelOf(Strength::Part::Gear, filled.strength.parts) ==
                        Strength::PartLevel::FarBehind)
                        if (std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current())
                            filled.strength.money.gearPrice = Strength::TypicalGearPrice(market->items, snapshot.level);
                    filled.strength.read = true;
                }
                // The gather circuit at the path's prices (professions WR13b), against the zone's other gatherers
                uint32 competing = 0;
                if (context.crowding)
                    if (auto const zone = context.crowding->byZone.find(snapshot.zone);
                        zone != context.crowding->byZone.end())
                        competing = zone->second.gatherers;
                if (competing && snapshot.currentGoal.kind == static_cast<uint32>(Goals::GoalKind::Gather))
                    --competing;
                gatherRates = std::make_shared<Materials::Rates const>(SkillPathBridge::RatesOf(
                    snapshot, SkillPathBridge::ReserveBeforeProfession(needs), rates.earnCopperPerMinute));
                // Economy EC6b: a checkpoint's catch-up trips price their travel on a search allowance of their own
                uint32 const tripSearches = TripSearches(snapshot, filled.sessionAsked);
                TravelCost const tripTravel =
                    tripSearches ? JobTravel(route, snapshot.route, tripSearches) : TravelCost{};
                FillGatherCircuit(snapshot, path.get(), *gatherRates, pathData, competing,
                                  SkillPathBridge::ShortOfGold(snapshot, needs, rates.earnCopperPerMinute), tripTravel,
                                  filled);
                // Strength SG8: the earning's circuit, when the checkpoint's choice is to earn (the model makes the
                // same choice from the same inputs, Goals::ChoiceOf)
                if (filled.strengthAsked && filled.strength.read)
                    if (Strength::Choice const choice = Goals::ChoiceOf(filled.strength);
                        choice.remedy == Strength::Remedy::Earn)
                        FillEarnCircuit(snapshot, path.get(), *gatherRates, pathData, filled);
                // A fishing trip in the zone at the same prices (professions WR16b)
                FillFishWaters(snapshot, path.get(), *gatherRates, filled);
                // Profession coverage WPC29: at a checkpoint the held professions with their references
                // (SkillPathBridge::FillReferences); the model adds the candidates from its own options
                if (filled.sessionAsked && path)
                    filled.session.skills = path->session;
            }
            // The route's build over the travel graph's node targets (questing-2 QS24c, QS.16), each step's search
            // this job's own from the bot's route snapshot, on this worker: PlanGoals calls it for every planner bot
            // (WQ18b). Its parts are PerfMonitor rows (QS21; the search's
            // own since QS24c); with the monitor off no timer is handed in and the needs are not timed, while the
            // build's own meter (its count of deadly nodes) still laps a clock about a dozen times a job
            auto const routePart = [](char const* part, std::uint64_t micros)
            {
                if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, part))
                    row->Record(micros);
            };
            GoalRoute::PartTimer timer;
            if (PerfMonitor::IsEnabled())
                timer = routePart;
            TravelGraph const& graph = TravelGraph::Instance();
            plan = std::make_shared<Goals::GoalPlan const>(Goals::PlanGoals(
                snapshot, std::move(context), filled,
                GoalRoute::Builder(graph, data.nodes, data.zones, NodeSearch(graph, snapshot.route, route),
                                   std::move(timer), meter, drawControlPercent)));
        }
        catch (...)
        {
            return Payload{GoalsAnswer{}};
        }
        if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner goals compute"))
            row->Record(static_cast<uint64>(std::max<long long>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
                    .count(),
                0)));
        return Payload{GoalsAnswer{std::move(plan), std::move(path), std::move(gatherRates)}};
    };
}
}  // namespace Planner
