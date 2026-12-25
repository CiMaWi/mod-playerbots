/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpCover.h"

#include <algorithm>
#include <variant>

#include "BankMailState.h"
#include "BotTravel.h"
#include "Creature.h"
#include "FightEnthusiasm.h"
#include "HeldTrip.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectiveTable.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpThreat.h"
#include "QuestExecRules.h"
#include "QuestOrderTypes.h"
#include "RpgMemos.h"
#include "Steering.h"
#include "ThreatManager.h"
#include "Timer.h"
#include "WorldLog.h"

namespace WorldPvp
{
namespace
{
// A giver this near the service's place is the one the bot came for
constexpr float SERVICE_NEAR_YARDS = 30.0f;
// A bot this near a contested point is at it: the look for threats (THREAT_LOOK_YARDS) and the point's radius
constexpr float CONTEST_YARDS = 100.0f;

CoverPoint PointOf(Position const& at) { return {at.GetPositionX(), at.GetPositionY(), at.GetPositionZ()}; }
CoverPoint PointOf(TravelRoute::Point const& at) { return {at.x, at.y, at.z}; }

Cover CoverOf(Player* bot, NearThreats const& threats)
{
    Cover cover;
    cover.count = threats.count;
    if (!cover.count)
        return cover;
    cover.reachYards = ThreatReachYards(threats.threat) + Steering::KeepOutYards(bot);
    cover.bandYards = REACH_HEIGHT_YARDS;
    for (std::size_t i = 0; i < threats.count; ++i)
        cover.each[i] = PointOf(*threats.each[i].player);
    return cover;
}

// The memo lives with the threats: without one ever seen nothing was covered
CoverMemo* MemoOf(PlayerbotAI* botAI) { return botAI->pvpThreats ? &botAI->pvpThreats->cover : nullptr; }

void Row(Player* bot, char const* choice, CoverWork work)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, choice, "covered", 0.0f, {{Word(work), 1.0f}});
}

// The service the bot came for: the nearest thing it goes to first (a giver beside the way of an errand)
std::optional<CoverPoint> ServicePlace(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    uint32 const mapId = bot->GetMapId();
    BankMail::VisitState const& visit = botAI->bankMail.visit;
    if (visit.phase != BankMail::VisitPhase::None && !visit.inPlace && visit.mapId == mapId)
        return CoverPoint{visit.x, visit.y, visit.z};
    RpgMemos const& memos = botAI->rpgMemos;
    if (!memos.questGiver.IsEmpty() && Planner::QuestExec::GiverHeld(memos.questGiverLastTry, getMSTime()))
        if (WorldObject const* const giver = ObjectAccessor::GetWorldObject(*bot, memos.questGiver))
            return PointOf(*giver);
    if (HeldTrip const* const trip = botAI->GetTravel().Trip())
    {
        std::vector<TravelRoute::Leg> const& legs = trip->trip.legs;
        std::size_t const at = trip->trip.legIdx;
        bool const walks = at < legs.size() && legs[at].type == TravelRoute::LegType::Walk;
        if (at < legs.size() && legs[at].type == TravelRoute::LegType::Flight && legs[at].from.mapId == mapId)
            return PointOf(legs[at].from);
        if (walks && at + 1 < legs.size())
            return legs[at + 1].type == TravelRoute::LegType::Flight && legs[at].to.mapId == mapId
                       ? std::optional<CoverPoint>(PointOf(legs[at].to))
                       : std::nullopt;
        if (trip->bindInn && trip->dest.GetMapId() == mapId)
            return PointOf(trip->dest);
    }
    auto const onMap = [mapId](WorldPosition const& pos)
    { return pos.GetMapId() == mapId ? std::optional<CoverPoint>(PointOf(pos)) : std::nullopt; };
    NewRpgInfo const& info = botAI->rpgInfo;
    if (auto const* errands = std::get_if<NewRpgInfo::Errands>(&info.data))
        return errands->stop < errands->stops.size() ? onMap(errands->stops[errands->stop].pos) : std::nullopt;
    if (auto const* flight = std::get_if<NewRpgInfo::TravelFlight>(&info.data))
        return flight->inFlight ? std::nullopt : onMap(flight->flightMasterPos);
    if (auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&info.data))
    {
        // An objective that is a talk, or a hand-in
        bool const talks = quest->work == static_cast<uint8>(Planner::QuestExec::Work::Talk);
        if (talks && !quest->held.targetGuid.IsEmpty())
            return onMap(quest->held.targetPos);
        if (quest->order ? quest->order->order.word == Planner::QuestOrderWord::HandIn
                         : talks || bot->GetQuestStatus(quest->questId) == QUEST_STATUS_COMPLETE)
            return onMap(quest->pos);
    }
    return std::nullopt;
}

// The place the bot set out for: a service, or that of its status. None for one that wanders or rests, and none for a
// service of a bot whose flag is down: it goes there beside a threat (OpenService)
std::optional<CoverPoint> PlaceCameFor(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (std::optional<CoverPoint> const service = ServicePlace(botAI))
        return bot->IsPvP() ? service : std::nullopt;
    NewRpgInfo::RpgData const& data = botAI->rpgInfo.data;
    WorldPosition const* place = nullptr;
    if (auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&data))
        place = &quest->pos;
    else if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&data))
        place = &gather->nodePos;
    else if (auto const* fish = std::get_if<NewRpgInfo::DoFish>(&data))
        place = &fish->shore;
    else if (auto const* grind = std::get_if<NewRpgInfo::GoGrind>(&data))
        place = &grind->pos;
    else if (auto const* camp = std::get_if<NewRpgInfo::GoCamp>(&data))
        place = &camp->pos;
    else if (auto const* travel = std::get_if<NewRpgInfo::Travel>(&data))
        place = &travel->dest;
    if (!place || !*place || place->GetMapId() != bot->GetMapId())
        return std::nullopt;
    return PointOf(*place);
}
}  // namespace

Cover LookForCover(PlayerbotAI* botAI) { return CoverOf(botAI->GetBot(), LookForThreats(botAI)); }

bool Covers(Cover const& cover, Player const* bot, WorldObject const* target, bool kept)
{
    if (!cover.count || !Covers(cover, PointOf(*target), kept))
        return false;
    Creature const* const creature = target->ToCreature();
    return !creature || !creature->IsAlive() || !creature->GetThreatMgr().IsThreatenedBy(bot, true);
}

CoverAct PickUnderCover(PlayerbotAI* botAI, CoverWork work, bool open, bool covered, bool cameFor)
{
    CoverMemo* const memo = MemoOf(botAI);
    if (!memo)
        return CoverAct::All;
    if (open)
        NoteOpen(*memo, work);
    if (!covered)
        return CoverAct::All;
    uint32 const now = getMSTime();
    Player* const bot = botAI->GetBot();
    if (open)
    {
        if (CoverRowDue(*memo, now))
            Row(bot, "left", work);
        return CoverAct::Open;
    }
    if (cameFor && NoteCovered(*memo, work, now))
        Row(bot, "wait", work);
    return ActUnderCover(false, true, Steering::HeldByThreat(botAI, cameFor));
}

bool LetsGoCovered(PlayerbotAI* botAI, WorldObject const* target)
{
    CoverMemo* const memo = MemoOf(botAI);
    if (!memo || !target)
        return false;
    Player* const bot = botAI->GetBot();
    if (bot->GetDistance(target) <= INTERACTION_DISTANCE || !Covers(LookForCover(botAI), bot, target, true))
        return false;
    return LetsGo(*memo, Steering::HeldByThreat(botAI, false), getMSTime());
}

void NoteEndCovered(PlayerbotAI* botAI)
{
    if (CoverMemo* const memo = MemoOf(botAI))
        NoteCovered(*memo, CoverWork::Place, getMSTime());
}

void OpenService(PlayerbotAI* botAI, NearThreats& threats)
{
    Player* const bot = botAI->GetBot();
    std::optional<CoverPoint> const service =
        threats.count && !bot->IsPvP() ? ServicePlace(botAI) : std::optional<CoverPoint>();
    if (!service)
        return;
    Cover one = CoverOf(bot, threats);
    one.count = 1;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < threats.count; ++i)
    {
        one.each[0] = PointOf(*threats.each[i].player);
        if (!Covers(one, *service, true))
            threats.each[kept++] = threats.each[i];
    }
    threats.count = kept;
}

bool ClosedByThreat(PlayerbotAI* botAI, Cover const& cover, WorldObject const* giver)
{
    Player* const bot = botAI->GetBot();
    if (!cover.count || !bot->IsPvP() || !Covers(cover, PointOf(*giver)) || Steering::HeldByThreat(botAI, false))
        return false;
    std::optional<CoverPoint> const service = ServicePlace(botAI);
    return !service || giver->GetExactDist2d(service->x, service->y) > SERVICE_NEAR_YARDS;
}

CoveredWork WorkUnderCover(PlayerbotAI* botAI)
{
    CoveredWork work;
    CoverMemo const* const memo = MemoOf(botAI);
    if (!memo)
        return work;
    uint32 const now = getMSTime();
    work.ms = CoveredForMs(*memo, now, false);
    uint32 const endMs = CoveredForMs(*memo, CoverWork::Place, now);
    if (endMs <= work.ms)
        return work;
    std::optional<CoverPoint> const place = PlaceCameFor(botAI);
    if (place && Covers(LookForCover(botAI), *place, true))
        work = {endMs, place};
    return work;
}

bool ContestsPlace(PlayerbotAI* botAI)
{
    if (!botAI->enthusiasm || !botAI->enthusiasm->atObjective)
        return false;
    auto const* visit = std::get_if<NewRpgInfo::OutdoorPvP>(&botAI->rpgInfo.data);
    if (!visit || visit->area >= Objectives::Area::Count)
        return false;
    Objectives::AreaRow const& row = Objectives::RowOf(visit->area);
    Player const* const bot = botAI->GetBot();
    return visit->point < row.points.size() && row.map == bot->GetMapId() &&
           bot->GetExactDist2d(row.points[visit->point].x, row.points[visit->point].y) <= CONTEST_YARDS;
}
}  // namespace WorldPvp
