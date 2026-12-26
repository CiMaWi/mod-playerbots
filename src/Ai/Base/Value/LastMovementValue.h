/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LASTMOVEMENTVALUE_H
#define PLAYERBOTS_LASTMOVEMENTVALUE_H

#include "BotMotionRules.h"
#include "MovementPriority.h"
#include "ObjectGuid.h"
#include "Value.h"
#include "WorldPosition.h"

class PlayerbotAI;
class Unit;

class LastMovement
{
public:
    LastMovement();
    LastMovement(LastMovement& other);

    LastMovement& operator=(LastMovement const& other)
    {
        taxiNodes = other.taxiNodes;
        taxiMaster = other.taxiMaster;
        lastFollow = other.lastFollow;
        lastAreaTrigger = other.lastAreaTrigger;
        lastMoveShort = other.lastMoveShort;
        nextTeleport = other.nextTeleport;
        priority = other.priority;
        return *this;
    };

    void clear();

    void Set(Unit* follow);
    // A move that was ordered. `holdMs`: how long moves of its priority or a lower one wait, for a move that the door
    // does not record (BotMotion.h); a recorded walk keeps them waiting by itself (`walk`)
    void Set(uint32 mapId, float x, float y, float z, float ori, float holdMs,
             MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    // A wait: the bot orders no move of this priority or a lower one for `ms`. A walk under way goes on
    void Wait(WorldPosition const& here, uint32 ms, MovementPriority priority);
    // Nothing keeps the next move waiting any more: no hold, and not the walk under way
    void Release();

    void setShort(WorldPosition point);

    std::vector<uint32> taxiNodes;
    ObjectGuid taxiMaster;
    Unit* lastFollow;
    uint32 lastAreaTrigger;
    uint32 lastMoveToMapId;
    float lastMoveToX;
    float lastMoveToY;
    float lastMoveToZ;
    float lastMoveToOri;
    WorldPosition lastMoveShort;
    uint32 msTime;
    BotMotionRules::Hold hold;
    // The launch in the door's record (MoveRecord::launch) whose walk keeps others waiting, 0: none
    uint32 walk;
    MovementPriority priority;
    time_t nextTeleport;
};

class LastMovementValue : public ManualSetValue<LastMovement&>
{
public:
    LastMovementValue(PlayerbotAI* botAI) : ManualSetValue<LastMovement&>(botAI, data) {}

private:
    LastMovement data = LastMovement();
};

class StayTimeValue : public ManualSetValue<time_t>
{
public:
    StayTimeValue(PlayerbotAI* botAI) : ManualSetValue<time_t>(botAI, 0) {}
};

#endif
