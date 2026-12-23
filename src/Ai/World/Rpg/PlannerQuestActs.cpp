/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The acts that a script credits (QuestActRules.h), gathered on the world thread from the SmartAI rows of creatures,
// gameobjects and area triggers, and the rows written by hand (QuestHandActs.h) for what no row tells

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "DBCStores.h"
#include "GameObjectData.h"
#include "ObjectMgr.h"
#include "PlannerQuestInternal.h"
#include "PlannerSmartWalk.h"
#include "QuestActRules.h"
#include "QuestHandActs.h"
#include "QuestIndex.h"
#include "SmartScriptMgr.h"
#include "ThreadCheck.h"

namespace Planner
{
namespace
{
constexpr uint32 AREATRIGGER_LIMIT = 0xFFFF;  // the area trigger ids looked up for a script

// The quests that wait for a credit: a kill objective's creature, or the quest itself for its event
struct Wanted
{
    std::unordered_map<uint32, std::vector<uint32>> kills;
    std::unordered_set<uint32> events;
};

Wanted WantedOf(QuestGather const& input)
{
    Wanted wanted;
    for (QuestRecord const& quest : input.quests)
    {
        if (quest.event == QuestEvent::Script)
            wanted.events.insert(quest.id);
        for (QuestObjective const& objective : quest.objectives)
            if (objective.kind == ObjectiveKind::Kill)
                wanted.kills[objective.target].push_back(quest.id);
    }
    return wanted;
}

using Goals = std::set<std::pair<uint32, uint32>>;  // the quest, its goal (ActRow::goal)

// What a script's row leads to that a quest waits for
Goals GoalsOf(Wanted const& wanted, SmartAIEventList const& script, SmartScriptHolder const& row)
{
    Goals goals;
    auto const credit = [&wanted, &goals](uint32 entry, bool isQuest)
    {
        if (isQuest)
        {
            if (wanted.events.count(entry))
                goals.emplace(entry, 0);
        }
        else if (auto const quests = wanted.kills.find(entry); quests != wanted.kills.end())
            for (uint32 const quest : quests->second)
                goals.emplace(quest, entry);
    };
    LeadsTo(script, row,
            [&credit](SmartScriptHolder const& step)
            {
                CreditsOf(step, credit);
                return false;
            });
    return goals;
}

// The gossip option of a creature that turns it on the player
std::optional<TalkCredit> FightTalk(CreatureTemplate const& info, SmartAIEventList const& script)
{
    for (SmartScriptHolder const& row : script)
    {
        if (row.event.type != SMART_EVENT_GOSSIP_SELECT ||
            !LeadsTo(script, row,
                     [](SmartScriptHolder const& step)
                     {
                         return (step.action.type == SMART_ACTION_SET_FACTION && step.action.faction.factionID) ||
                                step.action.type == SMART_ACTION_ATTACK_START;
                     }))
            continue;
        if (std::optional<std::vector<TalkWay::Choice>> way = WayTo(info, script, row.event.gossip.sender))
            return TalkCredit{TalkHow::Select, row.event.gossip.sender, row.event.gossip.action, ANY_SIDE,
                              info.Entry,      std::move(*way)};
    }
    return std::nullopt;
}

class Gathered
{
public:
    void Add(Goals const& goals, ActRow row, std::optional<TalkCredit> const& talk = std::nullopt)
    {
        for (auto const& [quest, goal] : goals)
        {
            row.questId = quest;
            row.goal = goal;
            if (talk)
                _talks.push_back({row, *talk});
            else
                QuestActs::Add(_rows, row);
        }
    }

    // The kinds in their order, so that an objective gets the plainest act a place is known for; a hand row first
    std::vector<QuestActFact> Take()
    {
        for (ActRow& row : _rows)
        {
            TalkCredit talk;
            if (row.creature)
                talk = {row.act.how == ActHow::Beat ? TalkHow::Beat : TalkHow::Hello, 0, 0, ANY_SIDE, row.creature};
            _talks.push_back({std::move(row), std::move(talk)});
        }
        std::stable_sort(_talks.begin(), _talks.end(),
                         [](QuestActFact const& a, QuestActFact const& b)
                         {
                             return std::make_tuple(a.row.questId, a.row.goal, !a.row.byHand, a.row.act.how) <
                                    std::make_tuple(b.row.questId, b.row.goal, !b.row.byHand, b.row.act.how);
                         });
        return std::move(_talks);
    }

private:
    std::vector<ActRow> _rows;
    std::vector<QuestActFact> _talks;
};

void OfCreature(Wanted const& wanted, CreatureTemplate const& info, SmartAIEventList const& script, Gathered& found)
{
    for (SmartScriptHolder const& row : script)
    {
        ActRow act;
        switch (row.event.type)
        {
            case SMART_EVENT_DEATH:
            case SMART_EVENT_HEALTH_PCT:
            case SMART_EVENT_DAMAGED:
                act.act.how = ActHow::Fight;
                break;
            case SMART_EVENT_OOC_LOS:
                act.act.how = ActHow::Near;
                act.act.yards = static_cast<float>(row.event.los.maxDist);
                break;
            case SMART_EVENT_RECEIVE_EMOTE:
                act.act.how = ActHow::Emote;
                act.act.emote = row.event.emote.emote;
                break;
            default:
                continue;
        }
        Goals const goals = GoalsOf(wanted, script, row);
        if (goals.empty())
            continue;
        if (act.act.how != ActHow::Fight)
        {
            act.creature = info.Entry;
            found.Add(goals, act, TalkCredit{TalkHow::Hello, 0, 0, ANY_SIDE, info.Entry});
            continue;
        }
        if (std::optional<TalkCredit> const talk = FightTalk(info, script))
        {
            act.act.how = ActHow::Talk;
            act.act.foes = {info.Entry};
            act.creature = info.Entry;
            found.Add(goals, act, talk);
            continue;
        }
        act.act.entries = {info.Entry};
        found.Add(goals, act);
    }
}

void OfObject(Wanted const& wanted, uint32 entry, SmartAIEventList const& script, Gathered& found)
{
    for (SmartScriptHolder const& row : script)
    {
        bool const select = row.event.type == SMART_EVENT_GOSSIP_SELECT;
        if (!select && row.event.type != SMART_EVENT_GOSSIP_HELLO && row.event.type != SMART_EVENT_GO_STATE_CHANGED)
            continue;
        Goals const goals = GoalsOf(wanted, script, row);
        if (goals.empty())
            continue;
        ActRow act;
        act.act.how = ActHow::Click;
        act.act.entries = {entry};
        if (select)
            found.Add(goals, act,
                      TalkCredit{TalkHow::Select, row.event.gossip.sender, row.event.gossip.action, ANY_SIDE});
        else
            found.Add(goals, act);
    }
}

ActPlace PlaceOf(AreaTrigger const& trigger, uint32 id)
{
    float const radius = trigger.radius > 0.0f ? trigger.radius : 0.5f * std::hypot(trigger.length, trigger.width);
    return {trigger.map, trigger.x, trigger.y, trigger.z, radius, id};
}

void OfTriggers(Wanted const& wanted, Gathered& found)
{
    for (uint32 id = 1; id < AREATRIGGER_LIMIT; ++id)
    {
        AreaTrigger const* trigger = sObjectMgr->GetAreaTriggerScriptId(id) ? sObjectMgr->GetAreaTrigger(id) : nullptr;
        if (!trigger)
            continue;
        SmartAIEventList const script =
            sSmartScriptMgr->GetScript(static_cast<int32>(id), SMART_SCRIPT_TYPE_AREATRIGGER);
        for (SmartScriptHolder const& row : script)
        {
            if (row.event.type != SMART_EVENT_AREATRIGGER_ONTRIGGER)
                continue;
            ActRow act;
            act.act.how = ActHow::Trigger;
            act.places = {PlaceOf(*trigger, id)};
            if (Goals const goals = GoalsOf(wanted, script, row); !goals.empty())
                found.Add(goals, act);
        }
    }
}
}  // namespace

void GatherActs(QuestGather& input)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::GatherActs");
    Wanted const wanted = WantedOf(input);
    Gathered found;
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
        if (info.AIName == "SmartAI")
            OfCreature(wanted, info, sSmartScriptMgr->GetScript(static_cast<int32>(entry), SMART_SCRIPT_TYPE_CREATURE),
                       found);
    // A spawn's own script goes before its creature's
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
    {
        SmartAIEventList const script =
            sSmartScriptMgr->GetScript(-static_cast<int32>(guid), SMART_SCRIPT_TYPE_CREATURE);
        if (CreatureTemplate const* info = script.empty() ? nullptr : sObjectMgr->GetCreatureTemplate(data.id))
            OfCreature(wanted, *info, script, found);
    }
    for (auto const& [entry, info] : *sObjectMgr->GetGameObjectTemplates())
        if (info.AIName == "SmartGameObjectAI")
            OfObject(wanted, entry, sSmartScriptMgr->GetScript(static_cast<int32>(entry), SMART_SCRIPT_TYPE_GAMEOBJECT),
                     found);
    OfTriggers(wanted, found);
    for (HandAct const& hand : HandActs::Rows())
    {
        ActRow row = hand.row;
        row.byHand = true;
        // A trigger's place is the core's
        for (ActPlace& place : row.places)
            if (AreaTrigger const* trigger = place.trigger ? sObjectMgr->GetAreaTrigger(place.trigger) : nullptr)
                place = PlaceOf(*trigger, place.trigger);
        std::optional<TalkCredit> talk;
        if (hand.menu)
        {
            talk = TalkCredit{TalkHow::Select, hand.menu, hand.option, ANY_SIDE, row.creature};
            if (CreatureTemplate const* info = row.creature ? sObjectMgr->GetCreatureTemplate(row.creature) : nullptr)
                if (std::optional<std::vector<TalkWay::Choice>> way = WayTo(
                        *info, sSmartScriptMgr->GetScript(static_cast<int32>(row.creature), SMART_SCRIPT_TYPE_CREATURE),
                        hand.menu))
                    talk->way = std::move(*way);
        }
        found.Add({{row.questId, row.goal}}, row, talk);
    }
    input.acts = found.Take();
}
}  // namespace Planner
