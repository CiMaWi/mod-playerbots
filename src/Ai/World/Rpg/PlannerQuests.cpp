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
#include "ErrandTrip.h"
#include "GameObjectData.h"
#include "GatherLive.h"
#include "GoalModel.h"
#include "GoalRoute.h"
#include "GoalTrip.h"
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
#include "ProfessionQuests.h"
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
    for (uint32 const spell : TaughtByReward(*quest))
        if (Recipes::SpecialisationRuleOf(spell))
            flags |= QuestFlag::SPECIALISATION;
    return flags;
}

// Whether the item that the quest's taking gives covers the demand
bool StartItemCovers(Quest const& quest, uint32 item, uint32 count)
{
    return item == quest.GetSrcItemId() && std::max<uint32>(quest.GetSrcItemCount(), 1) >= count;
}

// The skill that alone opens a chest and the value its lock asks (ChestSkill)
std::pair<uint16, uint16> ChestSkillOf(uint32 entry)
{
    static_assert(LOCK_HERBALISM == SKILL_HERBALISM && LOCK_MINING == SKILL_MINING &&
                  LOCK_LOCKPICKING == SKILL_LOCKPICKING);
    GameObjectTemplate const* const info = sObjectMgr->GetGameObjectTemplate(entry);
    LockEntry const* const lock =
        info && info->type == GAMEOBJECT_TYPE_CHEST ? sLockStore.LookupEntry(info->GetLockId()) : nullptr;
    if (!lock)
        return {0, 0};
    std::vector<ChestLockCase> cases;
    for (uint32 i = 0; i < MAX_LOCK_CASE; ++i)
    {
        if (lock->Type[i] == LOCK_KEY_NONE)
            continue;
        bool const skillCase = lock->Type[i] == LOCK_KEY_SKILL;
        uint32 const skill = skillCase ? SkillByLockType(static_cast<LockType>(lock->Index[i])) : SKILL_NONE;
        cases.push_back({skillCase, static_cast<uint16>(skill), static_cast<uint16>(lock->Skill[i])});
    }
    GameObjectTemplateAddon const* const addon = sObjectMgr->GetGameObjectTemplateAddon(entry);
    return ChestSkill(cases, addon && (addon->flags & GO_FLAG_LOCKED));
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
    // A repeatable quest whose reward starts a class quest (QuestRecord::starts)
    for (uint32 const item : quest->RewardItemId)
    {
        ItemTemplate const* const paid = quest->IsRepeatable() && item ? sObjectMgr->GetItemTemplate(item) : nullptr;
        Quest const* const started =
            paid && paid->StartQuest ? sObjectMgr->GetQuestTemplate(paid->StartQuest) : nullptr;
        if (!started || started == quest || !started->GetRequiredClasses())
            continue;
        record.starts = started->GetQuestId();
        record.startItem = item;
        break;
    }
    for (int32 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (quest->RequiredItemId[i])
        {
            record.objectives.push_back(
                {ObjectiveKind::Item, quest->RequiredItemId[i], quest->RequiredItemCount[i], POI_FIRST_ITEM + i, {}});
            // WT36a, and what the taking of the served quest gave
            record.objectives.back().given =
                GivenWithQuest(*quest, quest->RequiredItemId[i], quest->RequiredItemCount[i]) ||
                (served && StartItemCovers(*served, quest->RequiredItemId[i], quest->RequiredItemCount[i]));
        }
    return record;
}

// A talker that walks a long way (q9978's on the road) is met along it: places at even distances of its path
void AlongPath(QuestGather& input, ObjectGuid::LowType guid, CreatureData const& data, uint32 entry)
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
            input.targets.push_back({entry, false, data.mapid, node.X, node.Y, node.Z});
        }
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

// World thread: what the positive conditions of one type ask for, in these source types: 14 a menu, 15 a menu option,
// 22 an object's or area trigger's script
std::unordered_set<uint32> AskedBy(ConditionTypes type, char const* sources)
{
    std::unordered_set<uint32> asked;
    if (QueryResult result = WorldDatabase.Query(
            "SELECT DISTINCT ConditionValue1 FROM conditions WHERE ConditionTypeOrReference = {} AND "
            "NegativeCondition = 0 AND SourceTypeOrReferenceId IN ({})",
            static_cast<uint32>(type), sources))
        do
            asked.insert(result->Fetch()[0].Get<uint32>());
        while (result->NextRow());
    return asked;
}

// World thread, in GatherQuests: the start items that a talk needs used first. A disguise puts on an aura which a talk,
// a script or a menu asks for; a paper's spell changes the item itself into the item a talk asks for (signed)
void GatherWears(std::vector<QuestRecord>& quests)
{
    std::unordered_set<uint32> const auras = AskedBy(CONDITION_AURA, "14, 15, 22");
    std::unordered_set<uint32> const items = AskedBy(CONDITION_ITEM, "14, 15");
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
            SpellInfo const* const spell = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
            if (!spell)
                continue;
            for (SpellEffectInfo const& effect : spell->Effects)
            {
                bool const disguise =
                    auras.count(spellId) && effect.IsAura() && effect.TargetA.GetTarget() == TARGET_UNIT_CASTER;
                bool const paper = effect.Effect == SPELL_EFFECT_SUMMON_CHANGE_ITEM && items.count(effect.ItemType);
                if (disguise || paper)
                {
                    record.wearItem = item->ItemId;
                    record.wearAura = spellId;
                }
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
    std::unordered_set<uint32> explored;  // quests that an area trigger completes
    for (uint32 trigger = 1; trigger < AREATRIGGER_ID_LIMIT; ++trigger)
        if (uint32 const questId = sObjectMgr->GetQuestForAreaTrigger(trigger))
            explored.insert(questId);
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
            else if (scene != scenes.end() && SceneGivesEvent(explored.count(record.id), escorts.count(record.id)))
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
            if (isObject)
                std::tie(source.skill, source.rank) = ChestSkillOf(entry);
            else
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
            for (SpawnEntry const& one : EntriesOfSpawn(data.id, data.id2, data.id3))
            {
                spawn(false, guid, one.entry, data.mapid, data.posX, data.posY, data.posZ, data.phaseMask);
                if (talkers.count(one.entry))
                    AlongPath(input, guid, data, one.entry);
                if (std::optional<FieldSpawn> const field = FieldCreature(guid, data, one))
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

std::vector<std::uint32_t> TaughtByReward(Quest const& quest)
{
    // The reward casts the one, else the other (Player::RewardQuest)
    int32 const spell = quest.GetRewSpellCast() > 0 ? quest.GetRewSpellCast() : quest.GetRewSpell();
    std::vector<std::uint32_t> taught;
    if (SpellInfo const* info = spell > 0 ? sSpellMgr->GetSpellInfo(static_cast<uint32>(spell)) : nullptr)
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.Effect == SPELL_EFFECT_LEARN_SPELL && effect.TriggerSpell)
                taught.push_back(effect.TriggerSpell);
    return taught;
}

bool GivenWithQuest(Quest const& quest, std::uint32_t item, std::uint32_t count)
{
    if (StartItemCovers(quest, item, count))
        return true;
    for (int32 const prev : quest.prevQuests)
        if (Quest const* before = prev > 0 ? sObjectMgr->GetQuestTemplate(static_cast<uint32>(prev)) : nullptr)
            if (RewardCovers(before->RewardItemId, before->RewardItemIdCount, before->RewardChoiceItemId,
                             before->RewardChoiceItemCount, item, count))
                return true;
    return false;
}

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
                std::string starters;
                for (QuestRecord const& record : index->quests)
                    if (record.starts)
                        starters += Acore::StringFormat(" {}:{}:{}", record.id, record.startItem, record.starts);
                LOG_INFO("playerbots", "Quest index: repeatable quests that start a class quest (quest:item:starts):{}",
                         starters);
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

namespace
{
// The errand trips of a job's options, on its worker. The references are the job's own and outlive its plan. A fault
// costs the bot that option, not its plan; without figures no errand is offered
Goals::TripBuild GoalTrips(std::shared_ptr<WorldTravel::TripFigures const> const& read, Snapshot const& snapshot,
                           RouteCostInputs const& route)
{
    return [&snapshot, &route, read, roads = std::make_shared<WorldTravel::VendorRoads>()](
               Goals::Goal const& goal, Goals::RoutePlan const& plan) -> Goals::TripOffer
    {
        if (!read)
            return {.refused = "no_figures"};
        PerfMonitorScope const timer(sPerfMonitor.acquire(PERF_MON_TOTAL, "planner goals trip"));
        try
        {
            WorldTravel::GoalTripParts parts{.Route = snapshot.route};
            if (!plan.orders.empty())
                parts.FirstWork = {plan.orders.front().mapId, plan.orders.front().x, plan.orders.front().y,
                                   read->Places.Here.Z};
            if (goal.errand == Goals::ErrandPurpose::StrengthGear)
            {
                std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current();
                parts.GearCopper =
                    std::max<uint32>(market ? Strength::TypicalGearPrice(market->items, snapshot.level) : 0, 1);
            }
            auto const figures =
                std::make_shared<WorldTravel::TripFigures const>(WorldTravel::GoalTripFigures(*read, parts));
            WorldTravel::PlannedErrands trip =
                WorldTravel::PlanErrandTrip(*figures, Goals::TripOrderOf(goal), route, roads.get());
            trip.Read = figures;
            return Goals::OfferOf(goal, std::move(trip), figures->Places.RunSpeed);
        }
        catch (...)
        {
            PerfMonitorScope const failed(sPerfMonitor.acquire(PERF_MON_TOTAL, "planner goals trip failed"));
            return {.refused = "trip_failed"};
        }
    };
}
}  // namespace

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
            if (filled.rune.due)
                NeedBridge::PlaceRuneStop(filled, snapshot.position,
                                          JobTravel(route, snapshot.route, NeedBridge::TRAINER_SEARCHES));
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
                                   std::move(timer), meter, drawControlPercent),
                GoalTrips(situation.errandFigures, snapshot, route)));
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
