/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "VehicleActions.h"

#include "BattlegroundIC.h"
#include "ItemVisitors.h"
#include "ObjectDefines.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "QuestValues.h"
#include "ServerFacade.h"
#include "SideTypes.h"
#include "Unit.h"
#include "Vehicle.h"

namespace
{
constexpr float NEAR_YARDS = 40.0f;
constexpr float CREW_YARDS = 80.0f;  // the plan sent it to where the engines stand
constexpr float GUN_YARDS = 95.0f;   // from the walls to where engines stand before the gate
constexpr uint32 GUN_SHOT = 67452;
constexpr uint32 MOST_GUNNERS = 4;  // of a side

// The side's plan says who drives; without one whoever stands beside an engine
bool Drives(std::optional<BgSide::Task> const& task) { return !task || task->Key.Kind == BgSide::TaskKind::Crew; }

// The enemy's engine with a driver nearest to a unit, within a reach
Unit* EngineBefore(Player const* bot, Unit const* from, float least = GUN_YARDS)
{
    BattlegroundIC* const isle = bot->GetBattleground() ? bot->GetBattleground()->ToBattlegroundIC() : nullptr;
    if (!isle)
        return nullptr;

    constexpr std::array<std::pair<uint32, uint32>, 3> allianceEngines = {
        {{BG_IC_NPC_SIEGE_ENGINE_A, BG_IC_NPC_SIEGE_ENGINE_A},
         {BG_IC_NPC_DEMOLISHER_1_A, BG_IC_NPC_DEMOLISHER_4_A},
         {BG_IC_NPC_GLAIVE_THROWER_1_A, BG_IC_NPC_GLAIVE_THROWER_2_A}}};
    constexpr std::array<std::pair<uint32, uint32>, 3> hordeEngines = {
        {{BG_IC_NPC_SIEGE_ENGINE_H, BG_IC_NPC_SIEGE_ENGINE_H},
         {BG_IC_NPC_DEMOLISHER_1_H, BG_IC_NPC_DEMOLISHER_4_H},
         {BG_IC_NPC_GLAIVE_THROWER_1_H, BG_IC_NPC_GLAIVE_THROWER_2_H}}};
    Unit* nearest = nullptr;
    for (auto const& [first, last] : bot->GetBgTeamId() == TEAM_ALLIANCE ? hordeEngines : allianceEngines)
    {
        for (uint32 number = first; number <= last; ++number)
        {
            Creature* const engine = bot->GetMap()->GetCreature(isle->BgCreatures[number]);
            if (!engine || !engine->IsAlive() || !engine->GetVehicleKit() || !engine->GetVehicleKit()->IsVehicleInUse())
                continue;

            if (float const yards = from->GetExactDist2d(engine); yards < least)
            {
                least = yards;
                nearest = engine;
            }
        }
    }

    return nearest;
}
}  // namespace

// TODO methods to enter/exit vehicle should be added to BGTactics or MovementAction (so that we can better control
// whether bot is in vehicle, eg: get out of vehicle to cap flag, if we're down to final boss, etc),
// right now they will enter vehicle based only what's available here, then they're stuck in vehicle until they die
// (LeaveVehicleAction doesnt do much seeing as they, or another bot, will get in immediately after exit)
bool EnterVehicleAction::Execute(Event event)
{
    // do not switch vehicles yet
    if (bot->GetVehicle())
    {
        return FireGun();
    }

    Player* master = botAI->GetMaster();
    // Triggered by a chat command
    if (event.getOwner() && master && master->GetTarget())
    {
        Unit* vehicleBase = botAI->GetUnit(master->GetTarget());
        if (!vehicleBase)
            return false;
        Vehicle* veh = vehicleBase->GetVehicleKit();
        if (vehicleBase->IsVehicle() && veh && veh->GetAvailableSeatCount())
        {
            if (!EnterVehicle(vehicleBase, false))
                return false;

            SET_AI_VALUE(ObjectGuid, "ordered vehicle", vehicleBase->GetGUID());
            return true;
        }
        return false;
    }

    // A gun is for whoever stands beside it
    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    bool const drives = Drives(task);

    GuidVector npcs = AI_VALUE(GuidVector, "nearest vehicles");
    for (GuidVector::iterator i = npcs.begin(); i != npcs.end(); i++)
    {
        Unit* vehicleBase = botAI->GetUnit(*i);
        if (!vehicleBase)
            continue;

        if (vehicleBase->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
            continue;

        // dont let them in catapult they cant use them at all
        if (NPC_CATAPULT == vehicleBase->GetEntry())
            continue;

        bool const isGun = NPC_KEEP_CANNON == vehicleBase->GetEntry();
        if (isGun ? !task || drives || !WantsGun(vehicleBase) : !drives)
            continue;

        if (!vehicleBase->IsFriendlyTo(bot))
            continue;

        if (!vehicleBase->GetVehicleKit()->GetAvailableSeatCount())
            continue;

        // this will avoid adding passengers (which dont really do much for the IOC vehicles which is the only place
        // this code is used)
        if (vehicleBase->GetVehicleKit()->IsVehicleInUse())
            continue;

        if (EnterVehicle(vehicleBase, true))
            return true;
    }

    return false;
}

bool EnterVehicleAction::EnterVehicle(Unit* vehicleBase, bool moveIfFar)
{
    float dist = ServerFacade::instance().GetDistance2d(bot, vehicleBase);
    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    if (dist > (task ? CREW_YARDS : NEAR_YARDS))
        return false;

    if (dist > INTERACTION_DISTANCE && !moveIfFar)
        return false;

    if (dist > INTERACTION_DISTANCE)
        return MoveTo(vehicleBase);
    // Use HandleSpellClick instead of Unit::EnterVehicle to handle special vehicle script (ulduar)
    vehicleBase->HandleSpellClick(bot);

    if (!bot->IsOnVehicle(vehicleBase))
        return false;

    // a siege position is only for the vehicle it was set for: the tactics set one for this vehicle
    PositionMap& posMap = context->GetValue<PositionMap&>("position")->Get();
    PositionInfo siegePos = posMap["bg siege"];
    siegePos.Reset();
    posMap["bg siege"] = siegePos;

    // dismount because bots can enter vehicle on mount
    WorldPacket emptyPacket;
    bot->GetSession()->HandleCancelMountAuraOpcode(emptyPacket);
    return true;
}

bool EnterVehicleAction::WantsGun(Unit const* gun) const
{
    BattlegroundIC* const isle = bot->GetBattleground() ? bot->GetBattleground()->ToBattlegroundIC() : nullptr;
    constexpr float sameWall = 15.0f;
    if (!isle || std::abs(gun->GetPositionZ() - bot->GetPositionZ()) > sameWall || !gun->IsFriendlyTo(bot) ||
        !EngineBefore(bot, gun))
        return false;

    uint32 manned = 0;
    for (uint32 number = BG_IC_NPC_KEEP_CANNON_1; number <= BG_IC_NPC_KEEP_CANNON_25; ++number)
    {
        Creature const* const other = bot->GetMap()->GetCreature(isle->BgCreatures[number]);
        manned +=
            other && other->IsFriendlyTo(bot) && other->GetVehicleKit() && other->GetVehicleKit()->IsVehicleInUse();
    }

    return manned < MOST_GUNNERS;
}

bool EnterVehicleAction::FireGun()
{
    Unit const* const gun = bot->GetVehicleBase();
    if (!gun || gun->GetEntry() != NPC_KEEP_CANNON)
        return false;

    Unit* const engine = EngineBefore(bot, gun);
    return engine && botAI->CastVehicleSpell(GUN_SHOT, engine);
}

// A driver keeps the engine to its end, also when it burns: he gets out of it alive, and a new one comes only for one
// that the enemy has destroyed. A gunner stays while there is something to shoot at, and whoever boarded at its
// player's word until its player says otherwise
bool LeaveVehicleAction::Stays(Unit const& vehicle)
{
    constexpr float backBeforeGun = 20.0f;
    if (vehicle.GetGUID() == AI_VALUE(ObjectGuid, "ordered vehicle"))
        return true;

    if (vehicle.GetEntry() == NPC_KEEP_CANNON)
        return EngineBefore(bot, &vehicle, GUN_YARDS + backBeforeGun);

    return Drives(AI_VALUE(std::optional<BgSide::Task>, "side task"));
}

bool LeaveVehicleAction::Execute(Event event)
{
    Vehicle* myVehicle = bot->GetVehicle();
    if (!myVehicle)
        return false;

    if (!event.getOwner() && Stays(*myVehicle->GetBase()))
        return false;

    VehicleSeatEntry const* seat = myVehicle->GetSeatForPassenger(bot);
    if (!seat || !seat->CanEnterOrExit())
        return false;

    WorldPacket p;
    bot->GetSession()->HandleRequestVehicleExit(p);

    return true;
}

bool HuntEngineAction::isUseful()
{
    std::optional<BgSide::Task> const task = AI_VALUE(std::optional<BgSide::Task>, "side task");
    return task && task->Key.Kind == BgSide::TaskKind::HuntEngine && !task->WaitsAt && !bot->GetVehicle() &&
           bot->IsAlive();
}

bool HuntEngineAction::Execute(Event /*event*/)
{
    // At it already: the class's own attacks go on
    Unit* const engine = EngineBefore(bot, bot, BgSide::AT_PLACE);
    return engine && AI_VALUE(Unit*, "current target") != engine && Attack(engine);
}
