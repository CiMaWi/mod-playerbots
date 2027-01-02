/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The acts that bring a hidden source of a quest item out (QuestBringRules.h), gathered on the world thread from the
// game's data: SmartAI rows, the events and spells of gameobjects and quest items, and a table for the core's own
// scripts, which tell nothing here

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ConditionMgr.h"
#include "CreatureData.h"
#include "DBCStores.h"
#include "GameObjectData.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "MapMgr.h"
#include "ObjectMgr.h"
#include "PlannerQuestInternal.h"
#include "QuestBringRules.h"
#include "QuestDef.h"
#include "QuestIndex.h"
#include "SmartScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TemporarySummon.h"
#include "ThreadCheck.h"

namespace Planner
{
namespace
{
constexpr uint32 LINK_DEPTH = 8;              // links followed from a SmartAI row
constexpr uint32 SPELL_DEPTH = 2;             // a spell, and the spell that it or its aura triggers
constexpr uint32 AREATRIGGER_LIMIT = 0xFFFF;  // the area trigger ids looked up for a script

// What comes out: an entry and whether it is a gameobject
using Source = std::pair<uint32, bool>;
using Sources = std::vector<Source>;

// The core's scripts by name (gameobject_template and areatrigger_scripts): what a click or a walk into them brings out
struct ScriptBring
{
    std::string_view script;
    BringHow how;
    uint32 source;
};
constexpr std::array<ScriptBring, 21> SCRIPT_BRINGS = {{
    {"go_hive_pod", BringHow::Object, 13301},        {"go_resonite_cask", BringHow::Object, 11920},
    {"go_ethereum_prison", BringHow::Object, 20783}, {"go_ethereum_prison", BringHow::Object, 20784},
    {"go_ethereum_prison", BringHow::Object, 20785}, {"go_ethereum_prison", BringHow::Object, 20786},
    {"go_ethereum_prison", BringHow::Object, 20788}, {"go_ethereum_prison", BringHow::Object, 20789},
    {"go_ethereum_prison", BringHow::Object, 20790}, {"go_ethereum_prison", BringHow::Object, 22810},
    {"go_ethereum_prison", BringHow::Object, 22811}, {"go_ethereum_prison", BringHow::Object, 22812},
    {"go_ethereum_prison", BringHow::Object, 22813}, {"go_ethereum_prison", BringHow::Object, 22814},
    {"go_ethereum_prison", BringHow::Object, 22815}, {"go_ethereum_stasis", BringHow::Object, 20888},
    {"go_ethereum_stasis", BringHow::Object, 22825}, {"go_ethereum_stasis", BringHow::Object, 22826},
    {"go_ethereum_stasis", BringHow::Object, 22827}, {"go_sacred_fire_of_life", BringHow::Object, 10882},
    {"at_scent_larkorwi", BringHow::Trigger, 9683},
}};

// npc_the_scourge_cauldron (zone_western_plaguelands.cpp): the one creature brings out another lord at each of its four
// spawns, when a player who works one of the field's two quests comes near
struct CauldronBring
{
    uint32 alliance;
    uint32 horde;
    uint32 lord;
    float x;
    float y;
};
constexpr uint32 NPC_SCOURGE_CAULDRON = 11152;
constexpr float CAULDRON_FIELD_YARDS = 100.0f;
constexpr std::array<CauldronBring, 4> CAULDRON_BRINGS = {{
    {5216, 5229, 11075, 1726.8f, -1179.0f},  // Felstone Field
    {5219, 5231, 11077, 1867.3f, -1563.5f},  // Dalson's Tears
    {5222, 5233, 11076, 1474.9f, -1867.7f},  // the Writhing Haunt
    {5225, 5235, 11078, 1680.6f, -2282.8f},  // Gahrron's Withering
}};

void OfEvent(uint32 event, Sources& sources)
{
    auto const script = sEventScripts.find(event);
    if (!event || script == sEventScripts.end())
        return;
    for (auto const& [delay, step] : script->second)
        if (step.command == SCRIPT_COMMAND_TEMP_SUMMON_CREATURE && step.TempSummonCreature.CreatureEntry)
            sources.emplace_back(step.TempSummonCreature.CreatureEntry, false);
}

// The spells of quest items whose only effect a core script replaces by casting the summon (spell_item.cpp): the data
// names no summon there. Spell of the item, spell its script casts
constexpr std::array<std::pair<uint32, uint32>, 1> SCRIPTED_SUMMONS = {{
    {61122, 55038},  // item 40971
}};

void OfSpell(uint32 spellId, Sources& sources, uint32 depth = SPELL_DEPTH)
{
    SpellInfo const* const info = spellId && depth ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info)
        return;
    for (auto const& [spell, cast] : SCRIPTED_SUMMONS)
        if (spell == spellId)
            OfSpell(cast, sources, depth - 1);
    for (SpellEffectInfo const& effect : info->GetEffects())
    {
        uint32 const value = effect.MiscValue > 0 ? static_cast<uint32>(effect.MiscValue) : 0;
        switch (effect.Effect)
        {
            case SPELL_EFFECT_SUMMON:
                if (value)
                    sources.emplace_back(value, false);
                break;
            case SPELL_EFFECT_TRANS_DOOR:
            case SPELL_EFFECT_SUMMON_OBJECT_WILD:
            case SPELL_EFFECT_SUMMON_OBJECT_SLOT1:
            case SPELL_EFFECT_SUMMON_OBJECT_SLOT2:
            case SPELL_EFFECT_SUMMON_OBJECT_SLOT3:
            case SPELL_EFFECT_SUMMON_OBJECT_SLOT4:
                if (value)
                    sources.emplace_back(value, true);
                break;
            case SPELL_EFFECT_SEND_EVENT:
                OfEvent(value, sources);
                break;
            case SPELL_EFFECT_TRIGGER_SPELL:
                OfSpell(effect.TriggerSpell, sources, depth - 1);
                break;
            case SPELL_EFFECT_APPLY_AURA:
                if (effect.ApplyAuraName == SPELL_AURA_PERIODIC_TRIGGER_SPELL)
                    OfSpell(effect.TriggerSpell, sources, depth - 1);
                break;
            default:
                break;
        }
    }
}

void OfAction(int32 entry, SmartScriptType type, SmartAction const& action, Sources& sources)
{
    switch (action.type)
    {
        case SMART_ACTION_SUMMON_CREATURE:
            sources.emplace_back(action.summonCreature.creature, false);
            break;
        case SMART_ACTION_SUMMON_CREATURE_GROUP:
        {
            SummonerType const summoner =
                type == SMART_SCRIPT_TYPE_GAMEOBJECT ? SUMMONER_TYPE_GAMEOBJECT : SUMMONER_TYPE_CREATURE;
            if (std::vector<TempSummonData> const* group = sObjectMgr->GetSummonGroup(
                    static_cast<uint32>(entry), summoner, static_cast<uint8>(action.creatureGroup.group)))
                for (TempSummonData const& summon : *group)
                    sources.emplace_back(summon.entry, false);
            break;
        }
        case SMART_ACTION_SUMMON_GO:
            sources.emplace_back(action.summonGO.entry, true);
            break;
        case SMART_ACTION_CAST:
        case SMART_ACTION_SELF_CAST:
        case SMART_ACTION_INVOKER_CAST:
        case SMART_ACTION_CROSS_CAST:
            OfSpell(action.cast.spell, sources);  // the first field of each of these actions
            break;
        default:
            break;
    }
}

// The actions of a script's rows: the rows that `starts` takes, the rows they link and their action lists
void ForSteps(uint32 entry, SmartScriptType type, std::function<bool(SmartEvent const&)> const& starts,
              std::function<void(SmartScriptHolder const&)> const& visit)
{
    SmartAIEventList const script = sSmartScriptMgr->GetScript(static_cast<int32>(entry), type);
    for (SmartScriptHolder const& start : script)
    {
        if (!starts(start.event))
            continue;
        SmartScriptHolder const* row = &start;
        for (uint32 depth = 0; row && depth < LINK_DEPTH; ++depth)
        {
            visit(*row);
            std::vector<uint32> lists;
            if (row->action.type == SMART_ACTION_CALL_TIMED_ACTIONLIST)
                lists.push_back(row->action.timedActionList.id);
            else if (row->action.type == SMART_ACTION_CALL_RANDOM_TIMED_ACTIONLIST)
                for (uint32 const list : row->action.randTimedActionList.actionLists)
                    lists.push_back(list);
            for (uint32 const list : lists)
                if (list)
                    for (SmartScriptHolder const& step :
                         sSmartScriptMgr->GetScript(static_cast<int32>(list), SMART_SCRIPT_TYPE_TIMED_ACTIONLIST))
                        visit(step);
            auto const next = std::find_if(script.begin(), script.end(), [link = row->link](SmartScriptHolder const& to)
                                           { return link && to.event_id == link; });
            row = next == script.end() ? nullptr : &*next;
        }
    }
}

// The sources that a script's rows bring out
Sources OfScript(uint32 entry, SmartScriptType type, std::function<bool(SmartEvent const&)> const& starts)
{
    Sources sources;
    ForSteps(entry, type, starts, [entry, type, &sources](SmartScriptHolder const& step)
             { OfAction(static_cast<int32>(entry), type, step.action, sources); });
    return sources;
}

bool IsDeath(SmartEvent const& event) { return event.type == SMART_EVENT_DEATH; }

// The sources of a scene: those of its first rows, and of the points of a walk that these start (q1713's ritual)
Sources OfScene(uint32 entry, std::function<bool(SmartEvent const&)> const& starts)
{
    Sources sources = OfScript(entry, SMART_SCRIPT_TYPE_CREATURE, starts);
    bool walks = false;
    ForSteps(entry, SMART_SCRIPT_TYPE_CREATURE, starts, [&walks](SmartScriptHolder const& step)
             { walks = walks || step.action.type == SMART_ACTION_ESCORT_START; });
    if (walks)
    {
        Sources const later = OfScript(entry, SMART_SCRIPT_TYPE_CREATURE, [](SmartEvent const& event)
                                       { return event.type == SMART_EVENT_ESCORT_REACHED; });
        sources.insert(sources.end(), later.begin(), later.end());
    }
    return sources;
}

// Whether the creature comes out as one that a player cannot attack, until another event of its script
bool SpawnsClosed(uint32 entry)
{
    bool closed = false;
    ForSteps(
        entry, SMART_SCRIPT_TYPE_CREATURE,
        [](SmartEvent const& event) { return event.type == SMART_EVENT_RESPAWN || event.type == SMART_EVENT_AI_INIT; },
        [&closed](SmartScriptHolder const& step)
        {
            closed = closed || (step.action.type == SMART_ACTION_SET_UNIT_FLAG &&
                                (step.action.unitFlag.flag &
                                 (UNIT_FLAG_IMMUNE_TO_PC | UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE)));
        });
    return closed;
}

// The creature a step of a script sends data to; 0: none
uint32 DataSentTo(SmartScriptHolder const& step)
{
    if (step.action.type != SMART_ACTION_SET_DATA)
        return 0;
    switch (step.target.type)
    {
        case SMART_TARGET_CREATURE_GUID:
            return step.target.unitGUID.entry;
        case SMART_TARGET_CREATURE_RANGE:
            return step.target.unitRange.creature;
        case SMART_TARGET_CREATURE_DISTANCE:
            return step.target.unitDistance.creature;
        case SMART_TARGET_CLOSEST_CREATURE:
            return step.target.unitClosest.entry;
        default:
            return 0;
    }
}

// The owners of the loot that holds an item of a quest's objective, by its own row or a reference's, and the creatures
// to kill, which only matter where no spawn is one
std::unordered_set<uint64> WantedOwners(QuestGather const& input)
{
    std::unordered_set<uint32> items;
    for (QuestRecord const& record : input.quests)
        for (QuestObjective const& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Item)
                items.insert(objective.target);
    std::unordered_set<uint32> references;
    for (LootRow const& row : input.sources.references)
        if (items.count(row.item))
            references.insert(row.lootId);
    std::array<std::unordered_set<uint32>, SOURCE_KINDS> loot;
    for (std::size_t kind = 0; kind < SOURCE_KINDS; ++kind)
        for (LootRow const& row : input.sources.tables[kind])
            if (row.reference ? references.count(row.reference) : items.count(row.item))
                loot[kind].insert(row.lootId);
    std::unordered_set<uint64> owners;
    for (LootOwner const& owner : input.sources.owners)
        if (owner.kind != SourceKind::Skin && loot[static_cast<std::size_t>(owner.kind)].count(owner.lootId))
            owners.insert(Detail::EntryKey(owner.entry, owner.kind == SourceKind::Object));
    for (QuestRecord const& record : input.quests)
        for (QuestObjective const& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Kill)
                owners.insert(Detail::EntryKey(objective.target, false));
    return owners;
}

// Adds the facts of one act: the wanted sources among those it brings out, and those that a creature it brings out
// brings in turn, right after it came or by its own death (q4021's banner, which the warlord drops)
void Add(QuestGather& input, std::unordered_set<uint64> const& wanted, BringFact const& act, Sources sources)
{
    std::size_t const direct = sources.size();
    for (std::size_t i = 0; i < direct; ++i)
        if (!sources[i].second)
        {
            Sources const more =
                OfScript(sources[i].first, SMART_SCRIPT_TYPE_CREATURE,
                         [](SmartEvent const& event)
                         {
                             return event.type == SMART_EVENT_JUST_SUMMONED || event.type == SMART_EVENT_RESPAWN ||
                                    event.type == SMART_EVENT_AI_INIT || event.type == SMART_EVENT_UPDATE_OOC;
                         });
            sources.insert(sources.end(), more.begin(), more.end());
        }
    std::sort(sources.begin(), sources.end());
    sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
    for (auto const& [entry, isObject] : sources)
        if (wanted.count(Detail::EntryKey(entry, isObject)) && !(act.how == BringHow::Kill && entry == act.via))
        {
            BringFact fact = act;
            fact.source = entry;
            fact.sourceObject = isObject;
            input.brings.push_back(fact);
        }
    for (auto const& [step, stepObject] : sources)
        if (!stepObject && step != act.via)
            for (auto const& [entry, isObject] : OfScript(step, SMART_SCRIPT_TYPE_CREATURE, IsDeath))
                if (wanted.count(Detail::EntryKey(entry, isObject)))
                {
                    BringFact fact = act;
                    fact.source = entry;
                    fact.sourceObject = isObject;
                    fact.step = step;
                    input.brings.push_back(fact);
                }
}

// An ender that an item calls comes out where the bot uses the item, which many of them allow at the turn-in POI alone.
// The baked floors have a POI only of quests with other work there, so such a point stands on the ground nearest to the
// height of the spawn next to it
void GroundCallPlaces(QuestGather& input)
{
    constexpr float NEAR_YARDS = 80.0f;
    constexpr float RISE_YARDS = 10.0f;  // the ground is searched from so far above the spawn's height
    std::unordered_set<uint32> called;
    for (QuestCall const& call : input.calls)
        if (call.ender)
            called.insert(call.quest);
    for (PoiInput& poi : input.pois)
    {
        if (poi.objectiveIndex != POI_TURNIN || !called.count(poi.questId) || poi.floors.size() != poi.points.size() ||
            std::any_of(poi.floors.begin(), poi.floors.end(), [](float floor) { return std::isfinite(floor); }))
            continue;
        for (std::size_t i = 0; i < poi.points.size(); ++i)
        {
            auto const [x, y] = poi.points[i];
            float best = NEAR_YARDS * NEAR_YARDS;
            float z = NO_FLOOR;
            auto const nearest = [&, x = x, y = y](auto const& spawns)
            {
                for (auto const& [guid, data] : spawns)
                {
                    float const dx = data.posX - x;
                    float const dy = data.posY - y;
                    if (data.mapid == poi.mapId && dx * dx + dy * dy < best)
                    {
                        best = dx * dx + dy * dy;
                        z = data.posZ;
                    }
                }
            };
            nearest(sObjectMgr->GetAllCreatureData());
            nearest(sObjectMgr->GetAllGOData());
            if (!std::isfinite(z))
                continue;
            Map const* const map = sMapMgr->CreateBaseMap(poi.mapId);
            float const ground = map ? map->GetHeight(x, y, z + RISE_YARDS) : INVALID_HEIGHT;
            poi.floors[i] = ground > INVALID_HEIGHT ? ground : z;
        }
    }
}

// The points of the quest's objectives where the game refuses the item's spell are no places, unless it refuses all
void KeepUsablePoints(QuestGather& input, uint32 questId, SpellInfo const& spell)
{
    // The answer for such a spell depends on the bot, and CheckLocation reads the player for it
    if (spell.HasAttribute(SPELL_ATTR4_ONLY_FLYING_AREAS))
        return;
    for (PoiInput& poi : input.pois)
    {
        if (poi.questId != questId || poi.objectiveIndex < 0)
            continue;
        std::vector<float> floors = poi.floors;
        for (std::size_t i = 0; i < floors.size() && i < poi.points.size(); ++i)
            if (std::isfinite(floors[i]))
            {
                uint32 zone = 0;
                uint32 area = 0;
                sMapMgr->GetZoneAndAreaId(PHASEMASK_NORMAL, zone, area, poi.mapId, poi.points[i].first,
                                          poi.points[i].second, floors[i]);
                if (spell.CheckLocation(poi.mapId, zone, area) != SPELL_CAST_OK)
                    floors[i] = NO_FLOOR;
            }
        if (std::any_of(floors.begin(), floors.end(), [](float floor) { return std::isfinite(floor); }))
            poi.floors = std::move(floors);
    }
}

// A click: the object's own event and spell, its trap's spell, its SmartAI's rows of the use
Sources OfClick(GameObjectTemplate const& info)
{
    Sources sources;
    if (info.type == GAMEOBJECT_TYPE_GOOBER)
    {
        OfEvent(info.goober.eventId, sources);
        OfSpell(info.goober.spellId, sources);
    }
    else if (info.type == GAMEOBJECT_TYPE_CHEST)
        OfEvent(info.chest.eventId, sources);
    if (GameObjectTemplate const* trap = sObjectMgr->GetGameObjectTemplate(info.GetLinkedGameObjectEntry()))
        if (trap->type == GAMEOBJECT_TYPE_TRAP)
            OfSpell(trap->trap.spellId, sources);
    if (info.AIName == "SmartGameObjectAI")
    {
        Sources const scripted =
            OfScript(info.entry, SMART_SCRIPT_TYPE_GAMEOBJECT, [](SmartEvent const& event)
                     { return event.type == SMART_EVENT_GOSSIP_HELLO || event.type == SMART_EVENT_GO_STATE_CHANGED; });
        sources.insert(sources.end(), scripted.begin(), scripted.end());
    }
    return sources;
}

// What an option of the object's own talk brings out (its SmartAI's rows)
Sources OfTalk(GameObjectTemplate const& info)
{
    return info.AIName == "SmartGameObjectAI"
               ? OfScript(info.entry, SMART_SCRIPT_TYPE_GAMEOBJECT,
                          [](SmartEvent const& event) { return event.type == SMART_EVENT_GOSSIP_SELECT; })
               : Sources{};
}

static_assert(QUESTGIVER_FLAG == UNIT_NPC_FLAG_QUESTGIVER);

// What the creature's own rows do to its npc flags at its reset and by the spells that hit it
std::vector<NpcFlagStep> FlagStepsOf(uint32 entry)
{
    std::vector<NpcFlagStep> steps;
    auto const read = [entry, &steps](uint32 spell, std::function<bool(SmartEvent const&)> const& starts)
    {
        ForSteps(entry, SMART_SCRIPT_TYPE_CREATURE, starts,
                 [spell, &steps](SmartScriptHolder const& row)
                 {
                     if (row.target.type != SMART_TARGET_SELF)
                         return;
                     uint32 const flags = row.action.unitFlag.flag;
                     if (row.action.type == SMART_ACTION_SET_NPC_FLAG)
                         steps.push_back({spell, NpcFlagStep::Do::Set, flags});
                     else if (row.action.type == SMART_ACTION_ADD_NPC_FLAG)
                         steps.push_back({spell, NpcFlagStep::Do::Add, flags});
                     else if (row.action.type == SMART_ACTION_REMOVE_NPC_FLAG)
                         steps.push_back({spell, NpcFlagStep::Do::Remove, flags});
                 });
    };
    read(0,
         [](SmartEvent const& event)
         {
             return event.type == SMART_EVENT_RESET || event.type == SMART_EVENT_RESPAWN ||
                    event.type == SMART_EVENT_AI_INIT;
         });
    std::set<uint32> hits;
    for (SmartScriptHolder const& row :
         sSmartScriptMgr->GetScript(static_cast<int32>(entry), SMART_SCRIPT_TYPE_CREATURE))
        if (row.event.type == SMART_EVENT_SPELLHIT && row.event.spellHit.spell)
            hits.insert(row.event.spellHit.spell);
    for (uint32 const spell : hits)
        read(spell, [spell](SmartEvent const& event)
             { return event.type == SMART_EVENT_SPELLHIT && event.spellHit.spell == spell; });
    return steps;
}

// Whether the game offers the quest only until the other one is rewarded
bool OpenUntilRewarded(uint32 questId, uint32 other)
{
    ConditionList const conditions =
        sConditionMgr->GetConditionsForNotGroupedEntry(CONDITION_SOURCE_TYPE_QUEST_AVAILABLE, questId);
    return std::any_of(conditions.begin(), conditions.end(),
                       [other](Condition const* condition)
                       {
                           return condition->NegativeCondition && condition->ConditionValue1 == other &&
                                  (condition->ConditionType == CONDITION_QUESTREWARDED ||
                                   (condition->ConditionType == CONDITION_QUESTSTATE &&
                                    condition->ConditionValue2 == 1u << QUEST_STATUS_REWARDED));
                       });
}

// The enders that lie without their quest flag until an item's spell hits them, and the quests that pay such an item
// to a bot that lost it
void GatherRevivals(QuestGather& input)
{
    std::unordered_map<uint32, std::vector<uint32>> items;  // by the spell of their use
    for (auto const& [entry, item] : *sObjectMgr->GetItemTemplateStore())
        for (_Spell const& spell : item.Spells)
            if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                items[static_cast<uint32>(spell.SpellId)].push_back(entry);
    std::vector<QuestCall> revivals;
    for (QuestRelation const& relation : input.relations)
    {
        CreatureTemplate const* const person =
            relation.ender && !relation.isObject ? sObjectMgr->GetCreatureTemplate(relation.entry) : nullptr;
        if (!person || person->AIName != "SmartAI")
            continue;
        for (uint32 const spell : RevivingSpells(person->npcflag, FlagStepsOf(relation.entry)))
            for (uint32 const item : items[spell])
                revivals.push_back({relation.questId, item, relation.entry, false, true, true});
    }
    std::sort(revivals.begin(), revivals.end(), [](QuestCall const& a, QuestCall const& b)
              { return std::tie(a.quest, a.item, a.person) < std::tie(b.quest, b.item, b.person); });
    for (QuestCall const& call : revivals)
    {
        LOG_DEBUG("playerbots", "Quest {}: item {} revives the ender {}", call.quest, call.item, call.person);
        for (QuestRecord& record : input.quests)
        {
            Quest const* const quest =
                record.Has(QuestFlag::REPEATABLE) ? sObjectMgr->GetQuestTemplate(record.id) : nullptr;
            if (!quest || record.partnerOf ||
                std::find(std::begin(quest->RewardItemId), std::end(quest->RewardItemId), call.item) ==
                    std::end(quest->RewardItemId) ||
                !OpenUntilRewarded(record.id, call.quest))
                continue;
            record.partnerOf = call.quest;
            record.partnerItem = call.item;
        }
    }
    LOG_INFO("playerbots", "Quest index: {} calls of a dead ender by an item that revives it", revivals.size());
    input.calls.insert(input.calls.end(), revivals.begin(), revivals.end());
}
}  // namespace

void GatherCalls(QuestGather& input)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::GatherCalls");
    std::unordered_map<uint64, std::vector<QuestRelation>> wanted;  // the related entries that no spawn holds
    for (QuestRelation const& relation : input.relations)
        wanted[Detail::EntryKey(relation.entry, relation.isObject)].push_back(relation);
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
        for (SpawnEntry const& one : EntriesOfSpawn(data))
            wanted.erase(Detail::EntryKey(one.entry, false));
    std::unordered_set<uint32> objects;  // the gameobjects that stand somewhere
    for (auto const& [guid, data] : sObjectMgr->GetAllGOData())
    {
        for (SpawnEntry const& one : EntriesOfSpawn(data))
        {
            wanted.erase(Detail::EntryKey(one.entry, true));
            objects.insert(one.entry);
        }
    }

    for (auto const& [entry, item] : *sObjectMgr->GetItemTemplateStore())
    {
        Sources sources;
        for (_Spell const& spell : item.Spells)
            if (spell.SpellId > 0 && spell.SpellTrigger == ITEM_SPELLTRIGGER_ON_USE)
                OfSpell(static_cast<uint32>(spell.SpellId), sources);
        for (auto const& [person, isObject] : sources)
            if (auto const calls = wanted.find(Detail::EntryKey(person, isObject)); calls != wanted.end())
                for (QuestRelation const& relation : calls->second)
                    input.calls.push_back({relation.questId, entry, person, isObject, relation.ender});
    }
    auto const order = [](QuestCall const& call)
    { return std::tie(call.quest, call.item, call.person, call.isObject, call.ender); };
    std::sort(input.calls.begin(), input.calls.end(),
              [&order](QuestCall const& a, QuestCall const& b) { return order(a) < order(b); });
    input.calls.erase(std::unique(input.calls.begin(), input.calls.end(),
                                  [&order](QuestCall const& a, QuestCall const& b) { return order(a) == order(b); }),
                      input.calls.end());

    GroundCallPlaces(input);

    std::set<std::tuple<uint32, uint32, bool>> clicked;  // quest, object, ender
    for (auto const& [entry, info] : *sObjectMgr->GetGameObjectTemplates())
    {
        if (!objects.count(entry))
            continue;
        Sources sources = OfClick(info);
        Sources const talked = OfTalk(info);
        sources.insert(sources.end(), talked.begin(), talked.end());
        for (auto const& [person, isObject] : sources)
            if (auto const calls = wanted.find(Detail::EntryKey(person, isObject)); calls != wanted.end())
                for (QuestRelation const& relation : calls->second)
                {
                    clicked.emplace(relation.questId, entry, relation.ender);
                    LOG_DEBUG("playerbots", "Quest {}: the {} {} comes out at object {}", relation.questId,
                              relation.ender ? "ender" : "giver", person, entry);
                }
    }
    for (auto const& [questId, object, ender] : clicked)
        input.relations.push_back({questId, object, true, ender});
    LOG_INFO("playerbots", "Quest index: {} calls of a giver or an ender by an item, {} by an object",
             input.calls.size(), clicked.size());
    GatherRevivals(input);
}

void GatherBrings(QuestGather& input, std::function<std::uint8_t(uint32)> const& friendlyTo)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::GatherBrings");
    std::unordered_set<uint64> const wanted = WantedOwners(input);

    // A creature that comes out closed to players opens at the death of others; without them its own death is no act
    std::unordered_map<uint32, Sources> closed;
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
        if (info.AIName == "SmartAI")
        {
            Sources sources = OfScript(entry, SMART_SCRIPT_TYPE_CREATURE, IsDeath);
            if (sources.empty())
                continue;
            if (SpawnsClosed(entry))
                closed.emplace(entry, std::move(sources));
            else
                Add(input, wanted, {.how = BringHow::Kill, .via = entry, .friendlyTo = friendlyTo(entry)},
                    std::move(sources));
        }
    std::set<std::pair<uint32, uint32>> opens;  // the closed creature, the creature whose death opens it
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
        if (info.AIName == "SmartAI")
            ForSteps(entry, SMART_SCRIPT_TYPE_CREATURE, IsDeath,
                     [&closed, &opens, opener = entry](SmartScriptHolder const& step)
                     {
                         if (uint32 const to = DataSentTo(step); to != opener && closed.count(to))
                             opens.emplace(to, opener);
                     });
    for (auto const& [entry, opener] : opens)
        for (uint32 const via : {entry, opener})
            Add(input, wanted, {.how = BringHow::Kill, .via = via, .friendlyTo = friendlyTo(via)}, closed.at(entry));

    for (auto const& [entry, info] : *sObjectMgr->GetGameObjectTemplates())
    {
        BringFact act{.how = BringHow::Object, .via = entry};
        if (info.type == GAMEOBJECT_TYPE_GOOBER && info.goober.questId > 0)
            act.quest = static_cast<uint32>(info.goober.questId);
        Sources sources = OfClick(info);
        if (info.ScriptId)
            for (ScriptBring const& row : SCRIPT_BRINGS)
                if (row.how == BringHow::Object && row.script == sObjectMgr->GetScriptName(info.ScriptId))
                    sources.emplace_back(row.source, false);
        if (!sources.empty())
            Add(input, wanted, act, std::move(sources));
    }

    for (uint32 id = 1; id < AREATRIGGER_LIMIT; ++id)
        if (uint32 const script = sObjectMgr->GetAreaTriggerScriptId(id))
            if (AreaTrigger const* trigger = sObjectMgr->GetAreaTrigger(id))
                for (ScriptBring const& row : SCRIPT_BRINGS)
                    if (row.how == BringHow::Trigger && row.script == sObjectMgr->GetScriptName(script))
                    {
                        BringFact act{.how = BringHow::Trigger, .via = id, .mapId = trigger->map};
                        act.x = trigger->x;
                        act.y = trigger->y;
                        act.z = trigger->z;
                        act.radius = trigger->radius > 0.0f ? trigger->radius
                                                            : 0.5f * std::hypot(trigger->length, trigger->width);
                        Add(input, wanted, act, {{row.source, false}});
                    }

    for (CauldronBring const& row : CAULDRON_BRINGS)
        for (uint32 const quest : {row.alliance, row.horde})
        {
            BringFact act{.how = BringHow::Near, .via = NPC_SCOURGE_CAULDRON, .quest = quest};
            act.x = row.x;
            act.y = row.y;
            act.radius = CAULDRON_FIELD_YARDS;
            Add(input, wanted, act, {{row.lord, false}});
        }

    if (QuestRelations const* starters = sObjectMgr->GetCreatureQuestRelationMap())
        for (auto const& [entry, questId] : *starters)
        {
            Sources sources = OfScene(entry,
                                      [quest = questId](SmartEvent const& event)
                                      {
                                          return event.type == SMART_EVENT_ACCEPTED_QUEST &&
                                                 (!event.quest.quest || event.quest.quest == quest);
                                      });
            if (!sources.empty())
                Add(input, wanted, {.how = BringHow::Accept, .via = entry, .quest = questId}, std::move(sources));
        }

    // Only the item that the quest's taking gives: another has to be found first
    for (UseItem const& item : input.uses.items)
    {
        Quest const* const quest = sObjectMgr->GetQuestTemplate(item.questId);
        if (!quest || quest->GetSrcItemId() != item.itemId)
            continue;
        Sources sources;
        OfSpell(item.spellId, sources);
        std::size_t const before = input.brings.size();
        if (!sources.empty())
            Add(input, wanted, {.how = BringHow::Item, .via = item.itemId, .quest = item.questId}, std::move(sources));
        if (input.brings.size() > before)
            if (SpellInfo const* const spell = sSpellMgr->GetSpellInfo(item.spellId))
                KeepUsablePoints(input, item.questId, *spell);
    }
    std::sort(input.brings.begin(), input.brings.end(), [](BringFact const& a, BringFact const& b)
              { return std::tie(a.how, a.via, a.source, a.quest) < std::tie(b.how, b.via, b.source, b.quest); });
}
}  // namespace Planner
