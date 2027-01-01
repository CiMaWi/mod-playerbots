/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <list>
#include <memory>
#include <string_view>
#include <vector>

#include "BotMotion.h"
#include "GameObject.h"
#include "GossipDef.h"
#include "ItemUse.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "NewRpgAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectUse.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestFieldExec.h"
#include "QuestIndex.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

// WT35e: the objects of a quest's objectives. A container that holds an item the bot needs goes to the loot path,
// which opens and loots it; an object the objective names is used once as a client uses it (ObjectUse.h: the plain use,
// its lock's opening spell or its key). The log says whether it counted. Ported/adapted from mod-playerbots PR #2632
// (head d4e5d110): its EngageGameObject and HoldForLoot, without its visited-object map and timers (the passed ring and
// the hold do that)
namespace
{
constexpr float QUEST_OBJECT_REACH_YARDS = INTERACTION_DISTANCE - 2.0f;  // within this: the use or the loot
constexpr uint32 QUEST_OBJECT_USE_HOLD_MS = 2 * IN_MILLISECONDS;         // after a use: the handler's credit
constexpr uint32 QUEST_OBJECT_RETRY_MS = 1500;                           // after a refused or broken opening
constexpr uint32 QUEST_OBJECT_LOOT_HOLD_MS = 15 * IN_MILLISECONDS;       // after a hand-over: the loot path's turn

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
}

Planner::QuestExec::ObjectSeen See(Player* bot, NewRpgInfo::DoQuest const& data, GameObject* go)
{
    Planner::QuestExec::ObjectSeen seen;
    if (!go || !go->IsInWorld())
        return seen;
    seen.present = go->isSpawned();
    // In use (a goober's or a door's active state), not selectable, or a conditional object the bot's quests do not
    // activate (the server's call for a client, as LootObject::IsLootPossible makes it)
    // An object at rest has the state it was spawned with, which is the open one for some (q12185's pedestal)
    GameObjectData const* const spawn = go->GetGameObjectData();
    seen.ready = go->GetGoState() == (spawn ? spawn->go_state : GO_STATE_READY) &&
                 !go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NOT_SELECTABLE) &&
                 (!go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_INTERACT_COND) || go->ActivateToQuest(bot));
    seen.passed = Planner::QuestExec::Remembered(data.passed, go->GetGUID());
    // A container whose opening brings a source out is used, whatever it holds
    seen.chest = go->GetGoType() == GAMEOBJECT_TYPE_CHEST && !data.bringing;
    float const yards = bot->GetDistance(go);
    seen.inReach = yards <= QUEST_OBJECT_REACH_YARDS;
    if (seen.chest)
    {
        // LootObject reads the container's quest items and its lock; its IsLootPossible the bot's key or skill, asked
        // within the core's reach (questing-2 QS.28: an act from short of the bot's own)
        LootObject loot(bot, go->GetGUID());
        seen.needed = !loot.IsEmpty();
        seen.opens = seen.needed && yards <= INTERACTION_DISTANCE && loot.IsLootPossible(bot);
    }
    else
        seen.opens =
            yards <= INTERACTION_DISTANCE && ObjectUse::WayOf(bot, go) != Planner::QuestExec::ObjectWay::Locked;
    return seen;
}

// The objective's count of the object's uses in the log, 0 for a quest that left it (the core's getter would add it)
uint16 CountOf(Player* bot, uint32 questId, uint32 entry)
{
    return bot->GetQuestStatus(questId) == QUEST_STATUS_NONE
               ? 0
               : bot->GetReqKillOrCastCurrentCount(questId, -static_cast<int32>(entry));
}

// The worked objective's record in the index, null without one
Planner::QuestObjective const* WorkedObjective(Planner::QuestIndex const* index, NewRpgInfo::DoQuest const& data)
{
    Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
    uint32 const at = Planner::QuestExec::ObjectiveOf(data.place);
    return record && at < Planner::QuestExec::ObjectiveCount(*record) ? &Planner::QuestExec::ObjectiveAt(*record, at)
                                                                      : nullptr;
}

// The object's own talk (an act of QuestActRules.h): the menu that its use opened shows the option that the script
// credits. True when the option was picked
bool TalksToObject(Player* bot, NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestObjective const* objective = WorkedObjective(index.get(), data);
    if (!objective || objective->act.how != Planner::ActHow::Click || objective->talk.how != Planner::TalkHow::Select)
        return false;
    Planner::TalkCredit const& talk = objective->talk;
    GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
    if (menu.GetSenderGUID() != data.held.targetGuid || menu.GetMenuId() != talk.menu || !menu.GetItem(talk.option))
        return false;
    NewRpgInternal::SelectOption(bot, data.held.targetGuid, talk.menu, talk.option);
    Trace(bot, "object_talk", "select", 0.0f, data.questId,
          {{"entry", static_cast<float>(data.held.targetGuid.GetEntry())},
           {"menu", static_cast<float>(talk.menu)},
           {"option", static_cast<float>(talk.option)}});
    return true;
}

// How long the foes of a script's click may take to come (QuestActs::HoldMs); 0: the click brings none
uint32 FoesHoldMs(NewRpgInfo::DoQuest const& data)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestObjective const* objective = WorkedObjective(index.get(), data);
    return objective && Planner::QuestExec::FightsAfterAct(*objective) ? Planner::QuestActs::HoldMs(objective->act) : 0;
}

char const* WordOf(Planner::QuestExec::ObjectWay way)
{
    switch (way)
    {
        case Planner::QuestExec::ObjectWay::Spell:
            return "spell";
        case Planner::QuestExec::ObjectWay::Key:
            return "key";
        default:
            return "use";
    }
}
}  // namespace

bool NewRpgDoQuestAction::SeekObject(NewRpgInfo::DoQuest& data, float maxYards, uint32 only)
{
    Quest const* quest = data.quest;
    int32 const slot = data.objectiveIdx;
    std::vector<uint32> entries;
    // An object objective names its gameobject (negative in the quest's slot); a chest objective's containers are its
    // item's object sources (QuestIndex.h SeekObjects)
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (Planner::QuestObjective const* work = WorkedObjective(index.get(), data);
        work && work->act.how == Planner::ActHow::Click)
        entries = work->act.entries;
    else if (quest && slot >= 0 && slot < QUEST_OBJECTIVES_COUNT && quest->RequiredNpcOrGo[slot] < 0)
        entries.push_back(static_cast<uint32>(-quest->RequiredNpcOrGo[slot]));
    else if (data.work == static_cast<uint8>(Planner::QuestExec::Work::Chest) ||
             data.work == static_cast<uint8>(Planner::QuestExec::Work::Bring))
    {
        Planner::QuestRecord const* record = index ? index->Find(data.questId) : nullptr;
        uint32 const objective = Planner::QuestExec::ObjectiveOf(data.place);
        if (record && objective < record->objectives.size())
            entries = Planner::QuestExec::SeekContainers(
                record->objectives[objective], static_cast<Planner::QuestExec::Work>(data.work), data.bringing);
    }
    Planner::QuestFieldExec::Narrow(entries, only, data.work == static_cast<uint8>(Planner::QuestExec::Work::Chest));
    if (entries.empty())
        return false;

    float const range = std::min(maxYards, sPlayerbotAIConfig.SightDistance);
    std::list<GameObject*> objects;
    bot->GetGameObjectListWithEntryInGrid(objects, entries, range);
    GameObject* nearest = nullptr;
    float nearestYards = range;
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    for (GameObject* go : objects)
    {
        if (SkipListed(data, go) || !OnOrder(data, go, nodes.get()))
            continue;  // questing WQ20: one the order does not take (not of its place, off the way)
        Planner::QuestExec::ObjectAct const act = Planner::QuestExec::ObjectVerdict(See(bot, data, go));
        // An object in use is waited for: the look round of the place is held while one is in sight
        if (act == Planner::QuestExec::ObjectAct::Wait)
            data.lastEngage = getMSTime();
        if (act == Planner::QuestExec::ObjectAct::Skip || act == Planner::QuestExec::ObjectAct::Wait)
            continue;
        float const yards = bot->GetDistance(go);
        if (yards < nearestYards && !LeavesCovered(go))
        {
            nearest = go;
            nearestYards = yards;
        }
    }
    if (!nearest)
        return false;

    data.held.targetGuid = nearest->GetGUID();
    data.askMs = 0;  // a target taken ends the look's asking (AV8c)
    data.held.targetPos =
        WorldPosition(bot->GetMapId(), nearest->GetPositionX(), nearest->GetPositionY(), nearest->GetPositionZ());
    data.held.engagedMs = 0;
    data.held.ticking = false;
    data.held.actedAt = 0;
    data.held.selected = false;
    ResetWalk(data);
    LOG_DEBUG("playerbots", "[New RPG] {} holds quest object {} ({} yd) for quest {} objective {}", bot->GetName(),
              data.held.targetGuid.ToString(), nearestYards, data.questId, data.objectiveIdx);
    Trace(bot, "hold", "object", nearestYards, data.questId,
          {{"entry", static_cast<float>(nearest->GetEntry())}, {"candidates", static_cast<float>(objects.size())}});
    return true;
}

bool NewRpgDoQuestAction::EngageObject(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::ObjectAct;
    // A fight holds the engagement; the combat actions fight. The walk to the object is bounded by its stall (WalkOn),
    // the pursuit clock counts in reach only
    if (bot->IsInCombat())
    {
        // A container opened as the fight began still holds its loot: it is opened again after it
        GameObject const* const opened =
            data.held.actedAt && !data.bringing ? botAI->GetGameObject(data.held.targetGuid) : nullptr;
        if (opened && opened->GetGoType() == GAMEOBJECT_TYPE_CHEST && !LootObject(bot, data.held.targetGuid).IsEmpty())
            data.held.actedAt = 0;
        return false;
    }
    uint32 const sinceLast = data.lastEngage ? GetMSTimeDiffToNow(data.lastEngage) : 0;
    data.lastEngage = getMSTime();

    // PY23: an opening that takes time: the hold after the use starts at its end, a broken one is asked again within
    // the pursuit clock
    if (data.held.openSpell || data.held.usePending)
    {
        Planner::QuestExec::Pursue(data.held.engagedMs, data.held.ticking, false, true, sinceLast);
        Spell const* const running = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (data.held.usePending ? ItemUse::Pending(bot)
                                 : running && running->GetSpellInfo()->Id == data.held.openSpell)
            return true;
        bool const broken = data.held.openSpell || ItemUse::LastInterrupted(bot);
        data.held.openSpell = 0;
        data.held.usePending = false;
        if (broken)
            data.held.useAskedAt = getMSTime();
        else
            data.held.actedAt = getMSTime();
        return true;
    }

    GameObject* go = botAI->GetGameObject(data.held.targetGuid);
    if (data.held.actedAt)
    {
        // Acted once: a container stays held while the loot path loots it (it still holds a needed item), bounded;
        // a used object for the handler's credit. Then it is written off and the log says whether it counted
        bool const chest = go && go->GetGoType() == GAMEOBJECT_TYPE_CHEST && !data.bringing;
        uint32 const since = GetMSTimeDiffToNow(data.held.actedAt);
        if (chest ? botAI->Waits(data.held.actedAt, QUEST_OBJECT_LOOT_HOLD_MS, BotEvents::Due::Act) &&
                        !LootObject(bot, data.held.targetGuid).IsEmpty()
                  : botAI->Waits(data.held.actedAt, QUEST_OBJECT_USE_HOLD_MS, BotEvents::Due::Act))
            return true;
        if (!data.held.selected && TalksToObject(bot, data))
        {
            data.held.selected = true;
            data.held.actedAt = getMSTime();
            return true;
        }
        // What a script's click brings out is fought when it comes, and the object is not clicked again before that
        if (!chest && botAI->Waits(data.held.actedAt, FoesHoldMs(data), BotEvents::Due::Act))
        {
            if (botAI->Waits(data.lastScan, IN_MILLISECONDS, BotEvents::Due::Act))
                return true;
            data.lastScan = getMSTime();
            botAI->LookAt(BotEvents::Due::Act, IN_MILLISECONDS);
            ObjectGuid const clicked = data.held.targetGuid;
            bool const sought = SeekFoes(data);
            // The look may have ended the status, and data with it
            if (auto* const still = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data); sought && still)
            {
                Planner::QuestExec::Remember(still->passed, still->passedNext, clicked);
                still->held.actedAt = 0;
            }
            return true;
        }
        uint32 const entry = data.held.targetGuid.GetEntry();
        if (chest)
            Trace(bot, "object_done", "loot", since / 1000.0f, data.questId, {{"entry", static_cast<float>(entry)}});
        else
            Trace(bot, "object_done", "use", since / 1000.0f, data.questId,
                  {{"entry", static_cast<float>(entry)},
                   {"credit", CountOf(bot, data.questId, entry) > data.held.openCount ? 1.0f : 0.0f}});
        // The act that brings a quest item's source out: the look waits for what comes (QuestBringRules.h)
        if (data.bringing)
        {
            data.broughtAt = std::max<uint32>(getMSTime(), 1);
            data.broughtQuest = data.questId;
            data.broughtObjective = Planner::QuestExec::ObjectiveOf(data.place);
        }
        Planner::QuestExec::Remember(data.passed, data.passedNext, data.held.targetGuid);
        ClearTarget(data);
        return true;
    }

    Planner::QuestExec::ObjectSeen seen = See(bot, data, go);
    ObjectAct act = Planner::QuestExec::ObjectVerdict(seen);
    // Questing-2 QS.28: out of the core's own reach (a container's spell also asks sight) the walk
    bool const walks = act == ObjectAct::Walk &&
                       (bot->GetDistance(go) > INTERACTION_DISTANCE || (seen.chest && !bot->IsWithinLOSInMap(go)));
    Planner::QuestExec::Pursue(data.held.engagedMs, data.held.ticking, false, !walks, sinceLast);
    if (act == ObjectAct::Skip || act == ObjectAct::Wait)
    {
        // Gone or in use: not remembered, so the seek takes it again once it is back or ready
        Trace(bot, "pass_over", act == ObjectAct::Wait ? "in_use" : "gone", data.held.engagedMs / 1000.0f, data.questId,
              {{"entry", static_cast<float>(data.held.targetGuid.GetEntry())}});
        ClearTarget(data);
        return true;
    }
    if (act == ObjectAct::Locked)
    {
        PassOver(data, "locked");
        return true;
    }
    if (Planner::QuestExec::PursuitOver(data.held.engagedMs))
    {
        PassOver(data, "clock");
        return true;
    }
    float const yards = bot->GetDistance(go);
    // A failed approach out of reach passes the object over (WalkOn)
    if (walks)
        return WalkOn(data, data.held.targetPos, yards, true, go->GetEntry(), QUEST_OBJECT_REACH_YARDS);
    // In reach: the use or the loot waits for the approach's There on its stand point (pathing G352, as the visits
    // do); an approach that cannot end there (Failed) leaves the act to the reach, which the core's own check allows,
    // also short of the bot's own reach (QS.28: a floor the mesh does not join). The pursuit clock bounds the last
    // yards
    ::GoTo::Answer const approach = Approach(data.held.targetGuid, QUEST_OBJECT_REACH_YARDS);
    seen.approached = approach != ::GoTo::Answer::Going;
    seen.shortReach = !seen.inReach && approach == ::GoTo::Answer::Failed;
    act = Planner::QuestExec::ObjectVerdict(seen);
    if (act == ObjectAct::Walk)
        return true;

    ResetWalk(data);
    if (bot->isMoving())
        BotMotion::Stop(botAI, *bot);
    // Off the mount and on with the use in the same step: an idle bot's mount action could mount it again before the
    // next one, as long as no cast runs
    if (bot->IsMounted())
    {
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        Trace(bot, "dismount", "object", yards, data.questId);
    }
    if (NewRpgHelpers::RealShapeshift(bot))  // a stance or shadowform stays
    {
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
        return true;
    }

    if (data.held.useAskedAt && botAI->Waits(data.held.useAskedAt, QUEST_OBJECT_RETRY_MS, BotEvents::Due::Act))
        return true;
    char const* way = "loot";
    if (act == ObjectAct::Loot)
    {
        data.held.actedAt = getMSTime();
        // The core grants a container's items through its loot: the loot path opens it (its lock's spell) and loots
        context->GetValue<LootObject>("loot target")->Set(LootObject(bot, data.held.targetGuid));
        LootObjectStack* const loot = AI_VALUE(LootObjectStack*, "available loot");
        loot->ForgetEmpty(data.held.targetGuid);
        loot->Add(data.held.targetGuid);
    }
    else
    {
        uint32 const entry = go->GetEntry();
        data.held.openCount = CountOf(bot, data.questId, entry);
        ObjectUse::Result const used = ObjectUse::Use(bot, go, ItemUse::Caller::Quest);
        way = WordOf(used.way);
        switch (used.state)
        {
            case ObjectUse::State::Locked:
                PassOver(data, "locked");
                return true;
            case ObjectUse::State::Refused:
                // The first refusal of a hold writes its row; the pursuit clock bounds the next ones
                if (!data.held.useAskedAt)
                    Trace(bot, "object_refused", way, yards, data.questId,
                          {{"entry", static_cast<float>(entry)}, {"cause", static_cast<float>(used.cause)}});
                data.held.useAskedAt = getMSTime();
                return true;
            case ObjectUse::State::Casting:
                data.held.openSpell = used.id;
                break;
            case ObjectUse::State::Pending:
                data.held.usePending = true;
                break;
            case ObjectUse::State::Done:
                data.held.actedAt = getMSTime();
                break;
        }
    }
    StandWorked(data);
    uint32 const entry = data.held.targetGuid.GetEntry();
    LOG_DEBUG("playerbots", "[New RPG] {} opens quest object {} for quest {} ({})", bot->GetName(), entry, data.questId,
              way);
    Trace(bot, "object_used", way, yards, data.questId, {{"entry", static_cast<float>(entry)}});
    return true;
}

void NewRpgDoQuestAction::NoteOpened(Spell const* spell, Unit* caster)
{
    ObjectGuid const target = spell->m_targets.GetGOTargetGUID();
    Player* const bot = target && caster ? caster->ToPlayer() : nullptr;
    PlayerbotAI* const botAI = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
    auto* const data = botAI ? std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data) : nullptr;
    if (!data || !data->held.openSpell || data->held.openSpell != spell->GetSpellInfo()->Id ||
        data->held.targetGuid != target)
        return;
    data->held.openSpell = 0;
    data->held.actedAt = getMSTime();
}
