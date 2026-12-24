/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Planner PT5: an ender that is away. The look at a ready quest's ender ended without a hand-in; when no living ender
// of the quest stands at its spawn near the bot, the hand-in is held to the spawn's respawn (QuestAway). Split from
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
#include "NewRpgInternal.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestAway.h"
#include "QuestFailRecord.h"
#include "QuestIndex.h"
#include "QuestLogRules.h"
#include "QuestLogWalk.h"
#include "QuestPlaceGate.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace
{
constexpr float ENDER_AWAY_NEAR_YARDS = 60.0f;    // the enders the bot's look could have shown: those this near it
constexpr float ENDER_AWAY_SPAWN_YARDS = 30.0f;   // a living ender within this of its spawn point stands there
constexpr float ENDER_AWAY_REACH_YARDS = 110.0f;  // the look's yards plus the node's arrival beyond them (50)
constexpr uint32 ENDER_AWAY_MARGIN_S = 3;         // the hold ends this long after the respawn time

// Seconds until the spawn's respawn: the dead body's own time, else the map's pending one, else the data's
// spawntimesecs (capped by QuestAway::MAX_HOLD_MS where it is used)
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

// What the look at a quest's enders saw
struct EnderLook
{
    std::optional<uint64> hold;  // milliseconds the enders near the bot stay away (the soonest respawn); none when one
                                 // stands there or none of them is near
    bool usableNear{false};      // a usable ender's place lies within the look's yards
    bool usableInReach{false};   // one lies within the order's reach
    bool stands{false};          // a living ender stands at its spawn
};

EnderLook EnderAwayLook(Player* bot, uint32 questId)
{
    EnderLook look;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* const record = index ? index->Find(questId) : nullptr;
    if (!record)
        return look;
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    std::optional<uint32> soonest;
    for (uint32 const at : record->enders)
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
        time_t bodyAt = 0;
        if (place.isObject)
        {
            if (bot->FindNearestGameObject(place.entry, ENDER_AWAY_NEAR_YARDS + ENDER_AWAY_SPAWN_YARDS, true))
            {
                look.stands = true;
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
                    return look;
                }
                bodyAt = std::max(bodyAt, creature->GetRespawnTime());
            }
        }
        uint32 const pending = RespawnPendingS(bot, place, bodyAt);
        soonest = soonest ? std::min(*soonest, pending) : pending;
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
    Planner::QuestAway::Book& book = botAI->planner.goals->away;
    EnderLook const look = EnderAwayLook(bot, questId);
    std::optional<uint64> const& hold = look.hold;
    uint64 const now = GameTime::GetGameTime().count() * 1000ULL;
    uint32 strikes = 0;
    for (Planner::QuestAway::Entry const& entry : book.entries)
        if (entry.quest == questId)
            strikes = entry.strikes;
    bool const away = Planner::QuestAway::Judge(book, questId, now, hold) == Planner::QuestAway::Verdict::Away;
    if (away)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "ender_away", "held",
                           static_cast<float>(*hold) / IN_MILLISECONDS, {{"strikes", static_cast<float>(strikes + 1)}},
                           questId);
        return true;
    }
    // no_ender: one row per quest at the order's end, its reason the cause (QuestAway::NoEnderCause)
    Planner::QuestAway::NoEnderCause const cause =
        Planner::QuestAway::Classify(look.usableNear, look.usableInReach, look.stands, hold.has_value());
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "no_ender",
                       Planner::QuestAway::NoEnderCauseName(cause),
                       hold ? static_cast<float>(*hold) / IN_MILLISECONDS : 0.0f,
                       {{"strikes", static_cast<float>(strikes + (hold ? 1 : 0))}}, questId);
    return false;
}

std::vector<uint32> NewRpgInternal::GivenUpQuests(Player* bot)
{
    std::vector<uint32> quests = Planner::QuestLog::Read(QuestFailRecord::RowsOf(bot->GetGUID().GetCounter())).givenUp;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || !botAI->planner.goals)
        return quests;
    // Planner PT5 and planner-3 PV6: the quests held for an ender that is away or a target that is dead, until its
    // respawn time
    uint64 const nowMs = GameTime::GetGameTime().count() * 1000ULL;
    std::vector<uint32> const away =
        Planner::QuestAway::Held(botAI->planner.goals->away, nowMs, [bot](uint32 quest) { return InLog(bot, quest); });
    std::vector<uint32> const spawn = Planner::QuestAside::Held(
        botAI->planner.goals->aside, nowMs, [bot](uint32 quest) { return QuestProgress(bot, quest); });
    std::vector<uint32> held;
    std::set_union(away.begin(), away.end(), spawn.begin(), spawn.end(), std::back_inserter(held));
    if (held.empty())
        return quests;
    std::vector<uint32> merged;
    std::set_union(quests.begin(), quests.end(), held.begin(), held.end(), std::back_inserter(merged));
    return merged;
}
