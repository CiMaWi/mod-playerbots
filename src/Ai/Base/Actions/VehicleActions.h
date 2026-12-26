/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_VEHICLEACTIONS_H
#define PLAYERBOTS_VEHICLEACTIONS_H

#include "AttackAction.h"
#include "Event.h"
#include "MovementActions.h"

class PlayerbotAI;

class EnterVehicleAction : public MovementAction
{
public:
    EnterVehicleAction(PlayerbotAI* botAI, std::string const& name = "enter vehicle") : MovementAction(botAI, name) {}

    bool Execute(Event event) override;

protected:
    bool EnterVehicle(Unit* vehicleBase, bool moveIfFar);

private:
    // Isle of Conquest: a gun on the own keep's wall that has an enemy engine to shoot at
    bool WantsGun(Unit const* gun) const;
    // At the engine nearest to it
    bool FireGun();
};

class LeaveVehicleAction : public MovementAction
{
public:
    LeaveVehicleAction(PlayerbotAI* botAI, std::string const& name = "leave vehicle") : MovementAction(botAI, name) {}

    bool Execute(Event event) override;

private:
    bool Stays(Unit const& vehicle);
};

// Isle of Conquest: whom the side's plan sends for an enemy engine attacks it once there
class HuntEngineAction : public AttackAction
{
public:
    HuntEngineAction(PlayerbotAI* botAI) : AttackAction(botAI, "hunt engine") {}

    bool Execute(Event event) override;
    bool isUseful() override;
};

#endif
