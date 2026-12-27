/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The quest gather's reading of the SmartAI (PlannerQuests.cpp): what a giver does when its quest is accepted, and the
// credits creatures give by talk. World thread only

#include <algorithm>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CreatureData.h"
#include "ObjectMgr.h"
#include "PlannerQuestInternal.h"
#include "PlannerSmartWalk.h"
#include "QuestIndex.h"
#include "QuestTalkWay.h"
#include "SmartScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

namespace Planner
{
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
                                    [creature](SpellEffectInfo const& effect)
                                    {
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
                                     [](SmartScriptHolder const& row)
                                     {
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
        for (SpawnEntry const& one : EntriesOfSpawn(data.id, data.id2, data.id3))
            spawned[one.entry].push_back(guid);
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

namespace
{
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
}  // namespace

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
}  // namespace Planner
