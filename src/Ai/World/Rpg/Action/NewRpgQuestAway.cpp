/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Planner PT5: an ender that is away. The look at a ready quest's ender ended without a hand-in; when no living ender
// of the quest stands at its spawn near the bot, the hand-in is held to the spawn's respawn (QuestAway). The same for
// the giver of a planned take (consolidation-4 CN24e2). The skip of the giver the bot walks to is here too. Split from
// NewRpgQuest.cpp at planner-2's landing (CS13's ceiling)

#include <algorithm>
#include <cmath>
#include <ctime>
#include <iterator>
#include <list>
#include <memory>
#include <optional>
#include <vector>

#include "Creature.h"
#include "GameObject.h"
#include "GameTime.h"
#include "GoalInterface.h"
#include "Map.h"
#include "NewRpgBaseAction.h"
#include "NewRpgInternal.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestAway.h"
#include "QuestFailRecord.h"
#include "QuestIndex.h"
#include "QuestLogRules.h"
#include "QuestLogWalk.h"
#include "QuestPlaceGate.h"
#include "RpgMemos.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace
{
// An ender's and a giver's
constexpr float ENDER_AWAY_NEAR_YARDS = 60.0f;    // the enders the bot's look could have shown: those this near it
constexpr float ENDER_AWAY_SPAWN_YARDS = 30.0f;   // a living ender within this of its spawn point stands there
constexpr float ENDER_AWAY_REACH_YARDS = 110.0f;  // the look's yards plus the node's arrival beyond them (50)
constexpr uint32 ENDER_AWAY_MARGIN_S = 3;         // the hold ends this long after the respawn time

// Seconds until the spawn's respawn: the dead body's own time, else the map's pending one, else the data's
// spawntimesecs (capped by FailureBook::FIRST_PAUSE_MS where it is used)
uint32 RespawnPendingS(Player* bot, Planner::QuestPlace const& place, time_t bodyAt)
{
    time_t const now = GameTime::GetGameTime().count();
    time_t at = bodyAt;
    if (at <= now && place.spawn)
        at = place.isObject ? bot->GetMap()->GetGORespawnTime(place.spawn)
                            : bot->GetMap()->GetCreatureRespawnTime(place.spawn);
    if (at > now)
        return static_cast<uint32>(at - now);
    if (bodyAt > 0 || !place.spawn)
        return 0;
    if (place.isObject)
    {
        GameObjectData const* const data = sObjectMgr->GetGameObjectData(place.spawn);
        return data && data->spawntimesecs > 0 ? static_cast<uint32>(data->spawntimesecs) : 0;
    }
    CreatureData const* const data = sObjectMgr->GetCreatureData(place.spawn);
    return data ? data->spawntimesecs : 0;
}

// What the look at a quest's enders, or its givers, saw
struct EnderLook
{
    std::optional<uint64> hold;  // milliseconds the enders near the bot stay away (the soonest respawn); none when one
                                 // stands there or none of them is near
    bool usableNear{false};      // a usable ender's place lies within the look's yards
    bool usableInReach{false};   // one lies within the order's reach
    bool stands{false};          // a living ender stands at its spawn
    uint64 id{0};                // QuestAway::GiverId of the one that stands, else of the one back first
};

EnderLook EnderAwayLook(Player* bot, uint32 questId, bool givers = false)
{
    EnderLook look;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(questId) : nullptr;
    if (!record)
        return look;
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    std::optional<uint32> soonest;
    for (uint32 const at : givers ? record->givers : record->enders)
    {
        if (at >= index->places.size())
            continue;
        Planner::QuestPlace const& place = index->places[at];
        if (place.mapId != bot->GetMapId() || !Planner::EnderUsable(place, team) ||
            !Planner::PlaceGate::OpenFor(bot, place))
            continue;
        float const yards = std::hypot(place.x - bot->GetPositionX(), place.y - bot->GetPositionY());
        look.usableInReach = look.usableInReach || yards <= ENDER_AWAY_REACH_YARDS;
        if (yards > ENDER_AWAY_NEAR_YARDS)
            continue;
        look.usableNear = true;
        uint64 const id = Planner::QuestAway::GiverId(place.isObject, place.spawn);
        time_t bodyAt = 0;
        if (place.isObject)
        {
            if (bot->FindNearestGameObject(place.entry, ENDER_AWAY_NEAR_YARDS + ENDER_AWAY_SPAWN_YARDS, true))
            {
                look.stands = true;
                look.id = id;
                return look;
            }
        }
        else
        {
            std::list<Creature*> found;
            bot->GetCreatureListWithEntryInGrid(found, place.entry, ENDER_AWAY_NEAR_YARDS + ENDER_AWAY_SPAWN_YARDS);
            for (Creature const* const creature : found)
            {
                if (creature->GetDistance2d(place.x, place.y) > ENDER_AWAY_SPAWN_YARDS)
                    continue;
                if (creature->IsAlive())
                {
                    look.stands = true;
                    look.id = id;
                    return look;
                }
                bodyAt = std::max(bodyAt, creature->GetRespawnTime());
            }
        }
        uint32 const pending = RespawnPendingS(bot, place, bodyAt);
        if (soonest && *soonest <= pending)
            continue;
        soonest = pending;
        look.id = id;
    }
    if (soonest)
        look.hold = (static_cast<uint64>(*soonest) + ENDER_AWAY_MARGIN_S) * IN_MILLISECONDS;
    return look;
}
}  // namespace

bool NewRpgInternal::NoteEnderAway(PlayerbotAI* botAI, uint32 questId)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals)
        return false;
    EnderLook const look = EnderAwayLook(bot, questId);
    std::optional<uint64> const& hold = look.hold;
    uint32 strikes = 0;
    bool const away = Planner::NoteEnderLook(botAI, questId, hold, strikes);
    if (away)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "ender_away", "held",
                           static_cast<float>(*hold) / IN_MILLISECONDS, {{"strikes", static_cast<float>(strikes)}},
                           questId);
        return true;
    }
    // no_ender: one row per quest at the order's end, its reason the cause (QuestAway::NoEnderCause)
    Planner::QuestAway::NoEnderCause const cause =
        Planner::QuestAway::Classify(look.usableNear, look.usableInReach, look.stands, hold.has_value());
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::QuestExec, "no_ender", Planner::QuestAway::NoEnderCauseName(cause),
        hold ? static_cast<float>(*hold) / IN_MILLISECONDS : 0.0f, {{"strikes", static_cast<float>(strikes)}}, questId);
    return false;
}

std::vector<uint32> NewRpgInternal::RefusedByGiver(PlayerbotAI* botAI, std::vector<uint32> const& quests)
{
    // One visit is one time away, however many quests were to be taken there
    struct Giver
    {
        uint64 id{0};
        std::optional<uint64> hold;
        std::vector<uint32> quests;
    };
    Player* const bot = botAI->GetBot();
    std::vector<Giver> givers;
    for (uint32 const questId : quests)
    {
        EnderLook const look = EnderAwayLook(bot, questId, true);
        auto const known =
            std::find_if(givers.begin(), givers.end(), [&look](Giver const& giver) { return giver.id == look.id; });
        if (known != givers.end())
            known->quests.push_back(questId);
        else
            givers.push_back({look.id, look.hold, {questId}});
    }
    std::vector<uint32> refused;
    for (Giver const& giver : givers)
    {
        uint32 strikes = 0;
        bool const away = Planner::NoteGiverLook(botAI, giver.id, giver.quests, giver.hold, strikes);
        if (!away)
            refused.insert(refused.end(), giver.quests.begin(), giver.quests.end());
        if (!giver.hold || !strikes)
            continue;
        for (uint32 const questId : giver.quests)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "giver_away", away ? "held" : "third_away",
                               static_cast<float>(*giver.hold) / IN_MILLISECONDS,
                               {{"strikes", static_cast<float>(strikes)}}, questId);
    }
    return refused;
}

void NewRpgBaseAction::SkipApproachedGiver()
{
    // The next giver in reach (or none) answers on the next read, not the skipped one until the value's next turn
    RpgMemos& memo = botAI->rpgMemos;
    if (!memo.questGiver.IsEmpty())
        Planner::NoteGiverSkipped(botAI, memo.questGiver);
    memo.questGiver.Clear();
    approachWalk.reset();
    context->GetValue<ObjectGuid>("new rpg quest giver")->Reset();
}

std::vector<uint32> NewRpgInternal::GivenUpQuests(Player* bot)
{
    std::vector<uint32> quests = Planner::QuestLog::Read(QuestFailRecord::RowsOf(bot->GetGUID().GetCounter())).givenUp;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !botAI->planner.goals)
        return quests;
    // Planner PT5 and planner-3 PV6: the quests held for an ender or giver that is away or a dead target
    std::vector<uint32> const held = Planner::HeldQuests(botAI);
    if (held.empty())
        return quests;
    std::vector<uint32> merged;
    std::set_union(quests.begin(), quests.end(), held.begin(), held.end(), std::back_inserter(merged));
    return merged;
}
