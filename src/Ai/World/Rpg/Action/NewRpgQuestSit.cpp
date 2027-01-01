/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The quest executor's wait at an arrived order's place: it sits the quiet out (questing-2 QS7a) at a drawn place
// (planner PN44). Split from NewRpgQuestExec.cpp at planner-2's landing (CS13's ceiling)

#include <cmath>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "BotTravel.h"
#include "CheckMountStateAction.h"
#include "MountRules.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PullAsk.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestOrderWait.h"
#include "Random.h"
#include "RpgNavMeshSnap.h"
#include "Timer.h"
#include "WantedThings.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace
{
// A quest_exec decision row (world-log.md): ref is the quest. A transition of the executor: its next step in the
// same check when this one took no time (questing WQ55)
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ChainOn();
}
}  // namespace

// Questing-2 QS7a (the user, 2026-11-28): the quiet wait at an arrived order's place is sat out, so a waiting bot is
// told from a stuck one; once per quiet (QuestFieldExec::SitsDown), its ways out stand it up
// (NewRpgHelpers::StandFromOrderWait). O(1)
void NewRpgInternal::SitOut(Player* bot, Planner::QuestOrderRun& run, uint32 questId, float yards)
{
    uint32 const now = getMSTime();
    // Stood up by something else (a cast, a hit): it may sit again once still for a while
    if (run.wait.sitting && bot->IsStandState())
        Trace(bot, "stand_up", "other", Planner::QuestFieldExec::StoodUp(run, now, true) / 1000.0f, questId,
              {{"mounted", bot->IsMounted() ? 1.0f : 0.0f},
               {"casting", bot->IsNonMeleeSpellCast(false) ? 1.0f : 0.0f},
               {"moving", bot->isMoving() ? 1.0f : 0.0f}});
    bool const still = bot->IsStandState() && !bot->isMoving() && !bot->IsInCombat() && !bot->IsInWater() &&
                       !bot->IsFalling() && !bot->IsInFlight() && !bot->GetTransport() &&
                       !bot->IsNonMeleeSpellCast(true);
    if (!Planner::QuestFieldExec::SitsDown(run, still, now))
        return;
    // WQC17: a mounted bot gets off first and sits at its next check; a flyer in the air is left alone
    if (bot->IsMounted())
    {
        if (!bot->IsFlying())
            CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
        return;
    }
    bot->SetStandState(UNIT_STAND_STATE_SIT);
    // Planner PN44: the sit at a drawn place lasts a drawn length (MovesOn); the row names where the bot sits and its
    // yards to the nearest spawn of a sought entry at the node (-1: none), once per sit (a row keeps 3 alternatives)
    Planner::QuestFieldExec::SatDown(run, now, Planner::QuestFieldExec::SitLengthMs(run, frand(0.0f, 1.0f)));
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const spawnYards =
        Planner::QuestFieldExec::NearestSpawnYards(Planner::QuestFieldExec::ViewOf(nodes.get()), run, x, y);
    Trace(bot, "sit", "wait", yards, questId, {{"spawn_yd", spawnYards}, {"x", x}, {"y", y}});
}

bool NewRpgHelpers::StoodInOrderWait(PlayerbotAI* botAI)
{
    auto const* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return doing && doing->order.wait.sitting && botAI->GetBot()->IsStandState();
}

namespace
{
// Logic cost LI27j: the ms until a look of the waiting order can find what no event tells. Now: a sought thing stands
// in sight (left, tapped, out of reach: any of it may change), a group's member (its mates' fights, spot and party), or
// an order that names nothing it seeks. Else only the look for players to group with (SightLook) has a time
uint32 LookLeftMs(PlayerbotAI* botAI, NewRpgInfo::DoQuest const& data, uint32 now)
{
    Player* const bot = botAI->GetBot();
    if (bot->GetGroup() || WantedThings::OrderInSight(botAI) ||
        (data.order.seeks.empty() && data.order.order.word != Planner::QuestOrderWord::HandIn))
        return 0;
    if (!QuestGroupBoard::MayForm(botAI))
        return Planner::QuestFieldExec::NOT_DUE;
    uint32 const last = data.order.sightLookMs;
    return last ? Planner::QuestFieldExec::Left(getMSTimeDiff(last, now),
                                                QuestGroupConfigStorage().SightSeconds * IN_MILLISECONDS)
                : 0;
}
}  // namespace

bool NewRpgHelpers::OrderLooksOnWay(PlayerbotAI* botAI)
{
    auto const* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return doing && (!doing->held.targetGuid.IsEmpty() || !LookLeftMs(botAI, *doing, getMSTime()));
}

uint32 NewRpgHelpers::OrderWaitMs(PlayerbotAI* botAI, uint32 now, uint32 mostMs)
{
    namespace Exec = Planner::QuestFieldExec;
    auto const* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    // A pull that stands has looks of its own pace; a real player's bot answers at the poll's
    if (!doing || botAI->HasGameClientMaster() || Steering::StandsForPull(botAI) || StoodInOrderWait(botAI))
        return 0;
    Exec::WaitStamps stamps{
        .lastScan = doing->lastScan, .lookLeftMs = LookLeftMs(botAI, *doing, now), .relookAt = doing->relookAt};
    if (doing->relookAt)
        stamps.flightMs = Awareness::ReadAfterFlight(botAI).flightLeftMs;
    if (std::optional<std::int64_t> const left = Awareness::WaitSecondsLeft(botAI))
        stamps.asideMs = Exec::AsideLeftMs(*left);
    stamps.giverMs = Planner::GiverDueMs(botAI);
    Exec::WaitDues const dues = Exec::DuesOf(doing->order, stamps, now);
    if (Exec::AsksGiverAnew(dues))
        botAI->GetAiObjectContext()->GetValue<ObjectGuid>("new rpg quest giver")->Reset();
    return Exec::NextDueMs(dues, mostMs);
}

// Planner PN44 (PN.50): the wait's next place (QuestFieldExec::DrawPlace) put on the mesh round its spawn; a place the
// mesh does not carry there (or whose tile is not loaded) is the spawn's own point. None drawn: the node's point. Once
// at the arrival and once after each sit at a place, never per look
void NewRpgInternal::DrawWaitPlace(Player* bot, NewRpgInfo::DoQuest& data, bool move)
{
    constexpr float SNAP_ACROSS_YARDS = 2.0f;
    constexpr float SNAP_VERTICAL_YARDS = 8.0f;
    Planner::QuestOrderRun& run = data.order;
    std::shared_ptr<Planner::NodeTargets const> const nodes = Planner::Nodes();
    std::optional<Planner::QuestFieldExec::WaitPlace> const place = Planner::QuestFieldExec::DrawPlace(
        Planner::QuestFieldExec::ViewOf(nodes.get()), run, frand(0.0f, 1.0f), frand(0.0f, 1.0f), frand(0.0f, 1.0f),
        GET_PLAYERBOT_AI(bot)->GetTravel().BlockedSpots());
    if (!place)
    {
        Planner::QuestFieldExec::TakePlace(run, 0, 0.0f, 0.0f, 0.0f);
        return;
    }
    float x = place->at.x;
    float y = place->at.y;
    float z = place->at.z;
    if (NavMeshSnap::Nearest(bot->GetMap(), x, y, z, SNAP_ACROSS_YARDS, SNAP_VERTICAL_YARDS) !=
        NavMeshSnap::Result::Found)
    {
        x = place->spawn.x;
        y = place->spawn.y;
        z = place->spawn.z;
    }
    Planner::QuestFieldExec::TakePlace(run, place->spot, x, y, z);
    run.waitSpawn = {place->spawn.x, place->spawn.y, place->spawn.z};
    Trace(bot, "wait_place", move ? "move" : "arrival", bot->GetExactDist2d(x, y), data.questId,
          {{"x", x}, {"y", y}, {"spawn_yd", std::hypot(x - place->spawn.x, y - place->spawn.y)}});
}

bool NewRpgInternal::PassWaitPlace(Player* bot, NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun& run = data.order;
    Trace(bot, "pass_over", "way_blocked",
          run.waitSpot ? bot->GetExactDist2d(run.waitX, run.waitY) : bot->GetDistance(data.pos), data.questId);
    // a walk to the node's point passes over no spot, though one may be drawn by now
    if (run.waitSpot && !(data.walkDest == data.pos))
        run.passedSpots.push_back(run.waitSpawn);
    DrawWaitPlace(bot, data, true);
    return run.waitSpot != 0;
}
