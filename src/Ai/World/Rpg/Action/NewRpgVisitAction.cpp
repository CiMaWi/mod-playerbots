/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgVisitAction.h"

#include "BankMailState.h"
#include "BotEvents.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "GoToRules.h"
#include "Log.h"
#include "MoveSpline.h"
#include "NewRpgAction.h"
#include "NewRpgInternal.h"
#include "PlayerbotAI.h"
#include "Random.h"
#include "StandRules.h"
#include "Timer.h"
#include "Transport.h"
#include "Visit.h"
#include "VisitLifecycle.h"

namespace
{
char const* WalkWord(::GoTo::Answer answer)
{
    return answer == ::GoTo::Answer::There ? "there" : answer == ::GoTo::Answer::Going ? "going" : "failed";
}

// A unit under a move (its flags, or a spline not yet finished); an object never moves
bool Moving(WorldObject const* object)
{
    Unit const* unit = object ? object->ToUnit() : nullptr;
    return unit && (unit->isMoving() || !unit->movespline->Finalized());
}
}  // namespace

// A bot getting off a vessel with no trip (PA39b: NewRpgInternal::VesselLeaveStep, under the status action) is left to
// it: the visit's walk only waits aboard, and its ticks kept the get-off from running (pathing PA115e, stuck aboard)
bool NewRpgVisitAction::isUseful()
{
    return BankMail::VisitRuns(botAI->bankMail) && !botAI->GetTravel().VesselOff().trip.offFirst.sinceMs;
}

bool NewRpgVisitAction::Execute(Event /*event*/)
{
    BankMail::VisitStep const step = BankMail::StepVisit(botAI);
    // LI27h: the server's answer shows from the next world tick on, and no event tells of it
    if (step.result == BankMail::VisitResult::Pending)
        botAI->LookAt(BotEvents::Due::Errand, BotEvents::STEP_CHECK_MS);
    if (step.result != BankMail::VisitResult::Walk)
        return step.result != BankMail::VisitResult::Idle;

    // True while walking too: the lower RPG actions would lead the bot away from the visit's object
    if (step.object.IsEmpty())
    {
        uint32 const started = botAI->bankMail.visit.startedMs;
        if (spotVisit != started)
        {
            spotVisit = started;
            spotAimed = false;
        }
        // Decided at the first walk the bot is not carried on (a taxi or a vessel: the walk waits until it is off)
        if (!spotAimed && !bot->IsInFlight() && !bot->GetTransport() &&
            !bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT))
        {
            spotAim = AimSpot(step);
            spotAimed = true;
        }
        if (spotAimed && spotAim == BankMail::SpotAim::Unreached)
        {
            BankMail::EndVisits(botAI, step.unreached);
            return true;
        }
        bool const toEnd = spotAimed && spotAim == BankMail::SpotAim::RegionEnd;
        ::GoTo::Answer answer = ::GoTo::Answer::Going;
        std::optional<bool> const away = Away(toEnd ? spotEnd : WorldPosition(step.mapId, step.x, step.y, step.z),
                                              toEnd ? spotReach : step.reach, &answer);
        if (answer != ::GoTo::Answer::Going)
            botAI->LookAt(BotEvents::Due::Errand, BotEvents::STEP_CHECK_MS);
        if (botAI->testConstraints)
            ProbeWalk("spot", WalkWord(answer));
        // An auction visit ends at a failed walk to the spawn too (auction house AH4); the other kinds wait for their
        // limit
        if (answer == ::GoTo::Answer::Failed &&
            BankMail::VisitRunsOf(botAI->bankMail.visit, BankMail::VisitKind::Auction))
            BankMail::EndVisits(botAI, step.unreached);
        return away.value_or(true);
    }
    // The last yards into the kind's reach (WT64g, WT68): an object whose region the mesh does not reach ends the visit
    // (its Stuck row); no other move is tried. The approach's There lets the step use the object (PA148); a There
    // while the step found the object out of reach, with both standing still, ends the visit too (NR9: an end a floor
    // away), unreached
    ::GoTo::Answer const answer = Approach(step.object, step.reach);
    // The approach waits for the status's trip, or the bot is carried: this action runs before the follower
    if (answer == ::GoTo::Answer::Going && botAI->GetTravel().Trip() &&
        botAI->GetTravel().TripHolder() == static_cast<uint32>(botAI->rpgInfo.GetStatus()) &&
        (!ApproachState().awaited.IsEmpty() || bot->GetTransport() ||
         bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT)))
        NewRpgTravelAction(botAI).StepHeld();
    if (botAI->testConstraints)
        ProbeWalk("reach", WalkWord(answer));
    bool const there = answer == ::GoTo::Answer::There;
    if (there)
    {
        botAI->bankMail.visit.approached = true;
        botAI->LookAt(BotEvents::Due::Errand, BotEvents::STEP_CHECK_MS);  // the use is the next check's
    }
    bool const shortOfReach = there && !step.inReach;
    if (BankMail::ApproachEndsVisit(answer == ::GoTo::Answer::Failed, shortOfReach, shortOfReach && Moving(bot),
                                    shortOfReach && Moving(botAI->GetWorldObject(step.object))))
        BankMail::EndVisits(botAI, step.unreached);
    return true;
}

BankMail::SpotAim NewRpgVisitAction::AimSpot(BankMail::VisitStep const& step)
{
    TravelRoute::Point const at{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    TravelRoute::Point const spawn{step.mapId, step.x, step.y, step.z};
    bool const searched = step.mapId == bot->GetMapId() &&
                          bot->GetExactDist(step.x, step.y, step.z) <= ::GoTo::LOCAL_RANGE_YARDS &&
                          NewRpgInternal::NavTileLoaded(bot, at) && NewRpgInternal::NavTileLoaded(bot, spawn) &&
                          // under water no floor's region is asked: the walk goes to the spawn (WM8b)
                          !BotMotion::WaterHolds(*bot->GetMap(), bot->GetPhaseMask(), step.x, step.y, step.z);
    NewRpgInternal::RegionEnd region;
    if (searched)
    {
        // The same occupants and claims as an approach's (NewRpgInternal::StandOccupants, by place)
        uint32 const now = getMSTime();
        StandRules::Target const place =
            StandRules::ForSpot(step.x, step.y, step.z, BankMail::SpotRegionYards(step.reach));
        region =
            NewRpgInternal::AskRegion(bot, {at.x, at.y, at.z}, place, NewRpgInternal::StandOccupants(bot, place, now),
                                      static_cast<float>(rand_norm()));
        if (region.step == StandRules::RegionStep::Take)
            NewRpgInternal::ClaimStand(bot, region.end[0], region.end[1], region.end[2], now);
    }
    bool const taken = searched && region.step == StandRules::RegionStep::Take;
    BankMail::SpotAim const aim = BankMail::SpotAimOf(
        searched, taken, searched && region.way.why == TravelWalk::ProbeWhy::NoStart, searched && region.tooLong);
    float const endYards =
        taken ? StandRules::Distance(region.end[0], region.end[1], region.end[2], step.x, step.y, step.z) : 0.0f;
    if (aim == BankMail::SpotAim::RegionEnd)
    {
        spotEnd = WorldPosition(step.mapId, region.end[0], region.end[1], region.end[2]);
        spotReach = BankMail::SpotReach(step.reach, endYards);
    }
    if (botAI->testConstraints)
        LOG_INFO("playerbots",
                 "[Probe] {} visit spot region {} (searched {}, found {}) end ({:.1f}, {:.1f}, {:.1f}) {:.1f} yd from "
                 "the spawn ({:.1f}, {:.1f}, {:.1f}), from ({:.1f}, {:.1f}, {:.1f})",
                 bot->GetName(),
                 aim == BankMail::SpotAim::RegionEnd   ? "end"
                 : aim == BankMail::SpotAim::Unreached ? "unreached"
                                                       : "spawn",
                 searched ? 1 : 0,
                 region.shortOf ? "nearest" : (region.alone ? "crowded" : (region.wide ? "wide" : "ok")), region.end[0],
                 region.end[1], region.end[2], endYards, step.x, step.y, step.z, at.x, at.y, at.z);
    return aim;
}

void NewRpgVisitAction::ProbeWalk(char const* leg, char const* answer)
{
    uint32 const started = botAI->bankMail.visit.startedMs;
    if (started != probeVisit)
    {
        probeVisit = started;
        probeAsks = 0;
        probeLast.clear();
    }
    ++probeAsks;
    std::string const now = std::string(leg) + " " + answer;
    if (now == probeLast)
        return;
    probeLast = now;
    LOG_INFO("playerbots", "[Probe] {} visit walk {} at ask {} transport {} at ({:.1f}, {:.1f}, {:.1f})",
             bot->GetName(), now, probeAsks, bot->GetTransport() ? bot->GetTransport()->GetEntry() : 0,
             bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
}
