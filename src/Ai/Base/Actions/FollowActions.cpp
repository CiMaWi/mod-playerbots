/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FollowActions.h"

#include "BotMotion.h"
#include "BotTravel.h"
#include "Event.h"
#include "Formations.h"
#include "GroupPlaces.h"
#include "GroupPurposeMgr.h"
#include "LastMovementValue.h"
#include "Map.h"
#include "MoveSpline.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ServerFacade.h"

// The one a follower with a named target (melee: the group leader; queue: the line target) goes to while that target
// reads as absent: its master, else its group leader, when the list of whereabouts has it beyond the reach (map
// chunks MC27; MC35's far path took only a formation without a named target). Null: the target is not beyond the reach
static Player* FarFollowed(PlayerbotAI* botAI, Player* bot)
{
    Player* followed = botAI->GetMaster();
    if (!followed)
        followed = ReachRule::GroupLeaderAnyReach(botAI);
    if (!followed || followed == bot)
        return nullptr;
    std::optional<GroupPlaces::Place> const place = GroupPlaces::PlaceOf(bot, followed->GetGUID());
    return place && !place->live ? followed : nullptr;
}

bool FollowAction::Execute(Event /*event*/)
{
    Formation* formation = AI_VALUE(Formation*, "formation");
    std::string const target = formation->GetTargetName();

    Player* master = botAI->GetMaster();
    bool moved = false;
    float offsetYards = 0.f;
    float offsetAngle = 0.f;
    // The master as the bot may read it (map chunks MC35): live within the reach, else the list of whereabouts
    std::optional<GroupPlaces::Place> const place =
        master ? GroupPlaces::PlaceOf(bot, master->GetGUID()) : std::nullopt;
    bool const followTrip = botAI->GetTravel().Trip() && botAI->GetTravel().TripHolder() == RpgStatus::FOLLOW_HOLDER;
    if (!target.empty())
    {
        Unit* const named = AI_VALUE(Unit*, target);
        // A named target beyond the reach reads as absent: the master or leader is followed by the far rule
        Player* const farFollowed = named ? nullptr : FarFollowed(botAI, bot);
        moved = Follow(named ? named : farFollowed);
    }
    else if ((master && !place) || (!master && followTrip))
    {
        // A master gone (logged out) or beyond the reach and not listed: the far rule ends its trip, nothing moves
        moved = Follow(nullptr);
    }
    else if (place && !place->live)
    {
        // A master on another map (PA170): a continent's by the far rule's trip, an instance's by one wait row; one
        // beyond the reach on the bot's map by the far rule's trip
        moved = Follow(master);
    }
    else if (place && formation->GetFollowOffset(offsetYards, offsetAngle))
    {
        // A point round the master is the follow generator's to place (pathing PA170): never a point move to an
        // unchecked point, which over a shaft or below a ledge led the follower the long way round
        moved = Follow(master, offsetYards, offsetAngle);
    }
    else
    {
        // WM16: this point move too waits above a leader that only works under water
        Unit* followed = place ? place->live : nullptr;
        if (!master)
            if (Player* const leader = ReachRule::GroupLeaderAnyReach(botAI); leader && leader != bot)
                if (auto const seen = GroupPlaces::PlaceOf(bot, leader->GetGUID()))
                    followed = seen->live;
        if (followed)
            if (std::optional<BotMotion::AboveHold> const hold = BotMotion::HoldAbove(*botAI, *bot, *followed))
            {
                std::optional<Position> const& to = hold->goTo;
                return to && MoveTo(bot->GetMapId(), to->GetPositionX(), to->GetPositionY(), to->GetPositionZ(), false,
                                    false, false, true);
            }

        WorldLocation loc = formation->GetLocation();
        if (Formation::IsNullLocation(loc) || loc.GetMapId() == MAPID_INVALID)
            return false;

        MovementPriority priority = botAI->GetState() == BOT_STATE_COMBAT ? MovementPriority::MOVEMENT_COMBAT
                                                                          : MovementPriority::MOVEMENT_NORMAL;
        moved = MoveTo(loc.GetMapId(), loc.GetPositionX(), loc.GetPositionY(), loc.GetPositionZ(), false, false, false,
                       true, priority, true);
    }

    // This section has been commented out because it was forcing the pet to
    // follow the bot on every "follow" action tick, overriding any attack or
    // stay commands that might have been issued by the player.
    // if (Pet* pet = bot->GetPet())
    // {
    //     botAI->PetFollow();
    // }
    // if (moved)
    // botAI->SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);

    return moved;
}

// The follower's step at its master's vessel (BotTravel::FollowAboard): a walk to the boarding row's dock point is
// this action's move; any other act the step issued itself or waits for. The walk under way keeps the action (the
// follow move waits for it); a move before it that has ended, or a lower one under way, holds it no longer. A walk
// whose move ended short of the dock point is walked again while it brings the bot nearer; one that did not, or one
// refused for lack of a path, gives the row up and the next row's walk follows in the same check (WT70d-b replay 6;
// TravelLegs::CrossWalkEnded). Moving not allowed or a vehicle seat refuse the walk as ever: false, no row spent
bool FollowAboardAction::Execute(Event /*event*/)
{
    BotTravel& travel = botAI->GetTravel();
    TravelLegs::FollowCrossing& state = travel.FollowState();
    // Each pass returns or spends a row, and a stop has a few rows
    for (uint32 pass = 0; pass < 8; ++pass)
    {
        Position dock;
        TravelLegs::FollowAct const act = travel.FollowAboard(dock);
        if (act != TravelLegs::FollowAct::Walk)
            return act != TravelLegs::FollowAct::None;
        LastMovement& lastMove = AI_VALUE(LastMovement&, "last movement");
        float const yards = bot->GetExactDist(dock);
        bool const moving = !bot->movespline->Finalized();
        TravelLegs::Crossing& crossing = state.crossing;
        bool const ours = crossing.walkYards > 0.0f && lastMove.walk == crossing.walkLaunch;
        if (moving && ours)
            return true;
        if (moving && lastMove.priority > MovementPriority::MOVEMENT_NORMAL)
            return false;
        if (ours && !NewRpgInternal::FollowWalkEnded(bot, state, yards, false))
            continue;
        if (!IsMovingAllowed() || bot->GetVehicle())
            return false;
        lastMove.msTime = 0;
        lastMove.Release();
        if (MoveTo(bot->GetMapId(), dock.GetPositionX(), dock.GetPositionY(), dock.GetPositionZ()))
        {
            TravelLegs::CrossWalkBegun(crossing, yards, lastMove.walk);
            return true;
        }
        NewRpgInternal::FollowWalkEnded(bot, state, yards, true);
    }
    return false;
}

bool FollowAboardAction::isUseful()
{
    return NewRpgInternal::FollowAboardDue(botAI, bot, botAI->GetTravel().FollowState());
}

bool FollowAction::isUseful()
{
    // move from group takes priority over follow as it's added and removed automatically
    // (without removing/adding follow)
    if (botAI->HasStrategy("move from group", BOT_STATE_COMBAT) ||
        botAI->HasStrategy("move from group", BOT_STATE_NON_COMBAT))
        return false;

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
        return false;

    // A member of a group with a live purpose follows no bot leader, only a master (groups and guilds WS1a: Part A's
    // kinds never make members follow)
    if (!botAI->GetMaster() && bot->GetGroup() && GroupPurposeMgr::Instance().ServesPurpose(bot->GetGroup()))
        return false;

    Formation* formation = AI_VALUE(Formation*, "formation");
    if (!formation)
        return false;

    std::string const target = formation->GetTargetName();

    Unit* fTarget = nullptr;
    if (!target.empty())
        fTarget = AI_VALUE(Unit*, target);
    else if (botAI->GetMaster())
        fTarget = botAI->GetMaster();
    else
        fTarget = AI_VALUE(Unit*, "group leader");

    if (fTarget)
    {
        // Read as the bot may (map chunks MC35): a far member's state from the list of whereabouts
        std::optional<GroupPlaces::Place> const seen = GroupPlaces::PlaceOf(bot, fTarget->GetGUID());
        if (seen && !CanDeadFollow(seen->seen.alive, seen->seen.ghost))
            return false;

        if (fTarget->GetGUID() == bot->GetGUID())
            return false;
    }

    // A master on another map (PA170, the coordinator's rule): a continent's is reached by the far rule's trip; an
    // instance's gets one wait row (FollowFarStep), then the action rests until the master is back. Read from the list
    // of whereabouts (map chunks MC35); one beyond the reach on the bot's map is beyond every formation's distance
    Player* const master = botAI->GetMaster();
    Player* const farNamed = !target.empty() && !fTarget && bot->IsInWorld() ? FarFollowed(botAI, bot) : nullptr;
    Player* const farMaster = farNamed ? farNamed : target.empty() && master && fTarget == master ? master : nullptr;
    if (farMaster && bot->IsInWorld())
        if (std::optional<GroupPlaces::Place> const place = GroupPlaces::PlaceOf(bot, farMaster->GetGUID());
            place && !place->live && place->seen.inWorld)
        {
            if (place->seen.at.map == bot->GetMapId() && place->seen.instance == bot->GetInstanceId())
                return true;
            return (!place->seen.instanced && !bot->GetMap()->Instanceable()) ||
                   botAI->GetTravel().FollowMemo().cause != FollowFar::WaitCause::Instance;
        }

    // A follow trip held is stepped and ended by this action, also once the bot stands beside its master (PA170b
    // way-round: a trip whose walk ended there was never stepped again)
    if ((target.empty() || farNamed) && botAI->GetTravel().Trip() &&
        botAI->GetTravel().TripHolder() == RpgStatus::FOLLOW_HOLDER)
        return true;

    float distance = 0.f;
    if (!target.empty())
    {
        distance = AI_VALUE2(float, "distance", target);
    }
    else
    {
        WorldLocation loc = formation->GetLocation();
        if (Formation::IsNullLocation(loc) || bot->GetMapId() != loc.GetMapId())
            return false;

        distance = bot->GetDistance(loc.GetPositionX(), loc.GetPositionY(), loc.GetPositionZ());
    }
    if (botAI->HasStrategy("master fishing", BOT_STATE_NON_COMBAT))
        return ServerFacade::instance().IsDistanceGreaterThan(distance, sPlayerbotAIConfig.FishingDistanceFromMaster);

    return ServerFacade::instance().IsDistanceGreaterThan(distance, formation->GetMaxDistance());
}

bool FollowAction::CanDeadFollow(bool targetAlive, bool targetGhost)
{
    // In battleground, wait for spirit healer
    if (bot->InBattleground() && !bot->IsAlive())
        return false;

    // Move to corpse when dead and player is alive or not a ghost.
    if (!bot->IsAlive() && (targetAlive || !targetGhost))
        return false;

    return true;
}
