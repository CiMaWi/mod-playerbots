/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The part of the quest index's gather that finds what a quest item's use credits (Questing-coverage): the scripts that
// answer its spell's hit (QuestUseCredits.h) and the uses written down by hand (QuestHandUses.h)

#include <algorithm>
#include <iterator>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "Creature.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PlannerQuestInternal.h"
#include "QuestHandUses.h"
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
        read(sSmartScriptMgr->GetScript(-static_cast<int32>(guid), SMART_SCRIPT_TYPE_CREATURE), data.id, false);
    for (auto const& [guid, data] : sObjectMgr->GetAllGOData())
        read(sSmartScriptMgr->GetScript(-static_cast<int32>(guid), SMART_SCRIPT_TYPE_GAMEOBJECT), data.id, true);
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
}  // namespace Planner
