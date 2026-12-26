/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LastMovementValue.h"

#include <algorithm>

#include "BotMotionRules.h"
#include "BotStepRows.h"
#include "Timer.h"

LastMovement::LastMovement() { clear(); }

LastMovement::LastMovement(LastMovement& other)
    : taxiNodes(other.taxiNodes),
      taxiMaster(other.taxiMaster),
      lastFollow(other.lastFollow),
      lastAreaTrigger(other.lastAreaTrigger),
      lastMoveToX(other.lastMoveToX),
      lastMoveToY(other.lastMoveToY),
      lastMoveToZ(other.lastMoveToZ),
      lastMoveToOri(other.lastMoveToOri)
{
    lastMoveShort = other.lastMoveShort;
    nextTeleport = other.nextTeleport;
    priority = other.priority;
}

void LastMovement::clear()
{
    lastMoveShort = WorldPosition();
    lastMoveToMapId = 0;
    lastMoveToX = 0;
    lastMoveToY = 0;
    lastMoveToZ = 0;
    lastMoveToOri = 0;
    lastFollow = nullptr;
    lastAreaTrigger = 0;
    nextTeleport = 0;
    msTime = 0;
    priority = MovementPriority::MOVEMENT_NORMAL;
    Release();
}

void LastMovement::Set(Unit* follow)
{
    Set(0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    setShort(WorldPosition());
    lastFollow = follow;
    // A clear (no one to follow) orders no move; the Set above counted one
    if (!follow)
        --BotStepRows::tally.moves;
}

void LastMovement::Set(uint32 mapId, float x, float y, float z, float ori, float holdMs, MovementPriority pri)
{
    lastMoveToMapId = mapId;
    lastMoveToX = x;
    lastMoveToY = y;
    lastMoveToZ = z;
    lastMoveToOri = ori;
    lastFollow = nullptr;
    lastMoveShort = WorldPosition(mapId, x, y, z, ori);
    msTime = getMSTime();
    ++BotStepRows::tally.moves;
    hold = {msTime, static_cast<uint32>(std::max(holdMs, 0.0f)), pri};
    walk = 0;
    priority = pri;
}

void LastMovement::Wait(WorldPosition const& here, uint32 ms, MovementPriority pri)
{
    BotMotionRules::Hold const kept = BotMotionRules::SetHold(hold, ms, pri, getMSTime());
    uint32 const launch = walk;
    // The place goes too: the last move's would count as a repeat after the wait
    Set(here.GetMapId(), here.GetPositionX(), here.GetPositionY(), here.GetPositionZ(), here.GetOrientation(), 0.0f,
        kept.priority);
    hold = kept;
    walk = launch;
}

void LastMovement::Release()
{
    hold = {};
    walk = 0;
}

void LastMovement::setShort(WorldPosition point)
{
    lastMoveShort = point;
    lastFollow = nullptr;
}
