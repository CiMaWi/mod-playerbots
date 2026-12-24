/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERSMARTWALK_H
#define _PLAYERBOT_PLANNERSMARTWALK_H

// How the quest index's gather follows a SmartAI script: from a row to what it leads to, and what a row credits.
// World thread, at startup. Included by the gather's .cpp files only
#include <algorithm>
#include <optional>
#include <vector>

#include "CreatureData.h"
#include "QuestTalkWay.h"
#include "SmartScriptMgr.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "WaypointMgr.h"

namespace Planner
{
// Whether a SmartAI row leads to an action `leads` names: the row itself, the rows it links or their timed action lists
template <typename Leads>
bool LeadsTo(SmartAIEventList const& script, SmartScriptHolder const& start, Leads leads)
{
    constexpr uint32 LINK_DEPTH = 8;  // links followed from the start row
    SmartScriptHolder const* row = &start;
    for (uint32 depth = 0; row && depth < LINK_DEPTH; ++depth)
    {
        if (leads(*row))
            return true;
        std::vector<uint32> lists;
        if (row->action.type == SMART_ACTION_CALL_TIMED_ACTIONLIST)
            lists.push_back(row->action.timedActionList.id);
        else if (row->action.type == SMART_ACTION_CALL_RANDOM_TIMED_ACTIONLIST)
            for (uint32 const list : row->action.randTimedActionList.actionLists)
                if (list)
                    lists.push_back(list);
        for (uint32 const list : lists)
            for (SmartScriptHolder const& step :
                 sSmartScriptMgr->GetScript(static_cast<int32>(list), SMART_SCRIPT_TYPE_TIMED_ACTIONLIST))
                if (leads(step))
                    return true;
        uint32 const link = row->link;
        row = nullptr;
        for (SmartScriptHolder const& next : script)
            if (link && next.event_id == link)
                row = &next;
    }
    return false;
}

// What a SmartAI row credits the player with: a creature's kill or a quest's event, by its own action or by a spell it
// casts. `credit(entry, isQuest)` is called for each
template <typename Credit>
void CreditsOf(SmartScriptHolder const& row, Credit credit)
{
    switch (row.action.type)
    {
        case SMART_ACTION_CALL_KILLEDMONSTER:
            credit(row.action.killedMonster.creature, false);
            break;
        case SMART_ACTION_CALL_AREAEXPLOREDOREVENTHAPPENS:
        case SMART_ACTION_CALL_GROUPEVENTHAPPENS:
            credit(row.action.quest.quest, true);
            break;
        case SMART_ACTION_CAST:
        case SMART_ACTION_SELF_CAST:
        case SMART_ACTION_CROSS_CAST:
        case SMART_ACTION_INVOKER_CAST:
            if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(row.action.cast.spell))
                for (SpellEffectInfo const& effect : spell->GetEffects())
                    if (effect.Effect == SPELL_EFFECT_KILL_CREDIT || effect.Effect == SPELL_EFFECT_KILL_CREDIT2)
                        credit(static_cast<uint32>(std::max(effect.MiscValue, 0)), false);
                    else if (effect.Effect == SPELL_EFFECT_QUEST_COMPLETE)
                        credit(static_cast<uint32>(std::max(effect.MiscValue, 0)), true);
            break;
        default:
            break;
    }
}

// PlannerQuests.cpp: the choices that lead through a creature's gossip pages to its menu `goal`
std::optional<std::vector<TalkWay::Choice>> WayTo(CreatureTemplate const& info, SmartAIEventList const& script,
                                                  uint32 goal);

// PlannerIndexes.cpp: the waypoint path a spawn walks, null for one that has none. The addon is the core's
// (Creature::GetCreatureAddon: the spawn's own, else its template's)
WaypointPath const* PathOf(ObjectGuid::LowType guid, CreatureData const& data);
}  // namespace Planner

#endif
