/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgOutdoorPvP.h"

#include "NewRpgStatusEnd.h"
#include "ObjectMgr.h"
#include "OutdoorPvP.h"
#include "OutdoorPvPMgr.h"

bool NewRpgOutdoorPvpAction::Execute(Event)
{
    if (!bot->IsPvP())
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned);
        return false;
    }
    if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL) || !bot->IsOutdoorPvPActive())
        return false;

    uint32 zoneId = bot->GetZoneId();
    OutdoorPvP* outdoorPvP = sOutdoorPvPMgr->GetOutdoorPvPToZoneId(zoneId);
    if (!outdoorPvP || zoneId == AREA_NAGRAND)
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned);
        return false;
    }

    OutdoorPvP::OPvPCapturePointMap const& capturePointMap = outdoorPvP->GetCapturePoints();

    NewRpgInfo& info = botAI->rpgInfo;
    auto* dataPtr = std::get_if<NewRpgInfo::OutdoorPvP>(&info.data);
    if (!dataPtr)
        return false;
    auto& data = *dataPtr;
    // Re-resolve stored spawn ID from the capture point map each tick (avoids dangling pointers)
    OPvPCapturePoint* objective = nullptr;
    if (data.capturePointSpawnId && !capturePointMap.empty())
    {
        auto it = capturePointMap.find(data.capturePointSpawnId);
        if (it != capturePointMap.end())
        {
            // Only the point's values, never its game object: the script sets and clears that pointer on the
            // object's own map update (map chunks MC24)
            OPvPCapturePoint* capturePoint = it->second;
            if (capturePoint)
            {
                float threshold = capturePoint->GetMinValue();
                float slider = capturePoint->GetSlider();
                uint8 faction = bot->GetTeamId();
                LOG_DEBUG("playerbots", "[NEW RPG] Bot {} with faction {} is evaluating existing RPG objective {} with threshold {} and slider value {}", bot->GetName(), faction, data.capturePointSpawnId, threshold, slider);
                if ((faction == TEAM_HORDE && slider >= -threshold) ||
                    (faction == TEAM_ALLIANCE && slider <= threshold))
                    objective = capturePoint;
            }
        }
        if (!objective)
            data.capturePointSpawnId = 0;
    }

    if (!objective)
    {
        objective = SelectNewObjective(capturePointMap);
        if (!objective)
        {
            RpgStatus::End(botAI, StatusEnd::Outcome::Finished);
            return true;
        }
        data.capturePointSpawnId = objective->m_capturePointSpawnId;
        LOG_DEBUG("playerbots","[NEW RPG] Bot {} selected OutDoorPvP target capturePointSpawnId {}", bot->GetName(), data.capturePointSpawnId);
    }

    // The point's spawn (static data), not its game object
    GameObjectData const* const spawn = sObjectMgr->GetGameObjectData(objective->m_capturePointSpawnId);
    GameObjectTemplate const* const goInfo = spawn ? sObjectMgr->GetGameObjectTemplate(spawn->id) : nullptr;
    if (!goInfo || goInfo->type != GAMEOBJECT_TYPE_CAPTURE_POINT || spawn->mapid != bot->GetMapId())
        return false;

    float radius = goInfo->capturePoint.radius / 2.0f;
    if (!bot->IsWithinDist3d(spawn->posX, spawn->posY, spawn->posZ, radius))
        return Away(WorldPosition(spawn->mapid, spawn->posX, spawn->posY, spawn->posZ), radius).value_or(true);

    return PatrolCapturePoint(radius);
}

OPvPCapturePoint* NewRpgOutdoorPvpAction::SelectNewObjective(OutdoorPvP::OPvPCapturePointMap const& capturePointMap)
{
    OPvPCapturePoint* objective = nullptr;
    uint8 faction = bot->GetTeamId();
    std::vector<OPvPCapturePoint*> candidateObjectives;

    if (capturePointMap.empty())
    {
        return objective;
    }
    for (auto const& [guid, point] : capturePointMap)
    {
        if (!point || !sObjectMgr->GetGameObjectData(point->m_capturePointSpawnId))
            continue;

        float threshold = point->GetMinValue();
        float slider = point->GetSlider();
        if (faction == TEAM_HORDE && slider > -threshold)
            candidateObjectives.push_back(point);
        else if (faction == TEAM_ALLIANCE && slider < threshold)
            candidateObjectives.push_back(point);
    }
    if (candidateObjectives.empty())
    {
        LOG_DEBUG("playerbots", "[New RPG] Bot {} found no valid outdoor PVP objectives to capture", bot->GetName());
        return objective;
    }
    int randomIndex = urand(0, candidateObjectives.size() - 1);
    objective = candidateObjectives[randomIndex];
    return objective;
}

bool NewRpgOutdoorPvpAction::PatrolCapturePoint(float radius)
{
    if (IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
        return false;

    // Randomly pause at the current spot before picking a new patrol point
    if (urand(0, 2) == 0)
        return ForceToWait(urand(3000, 6000));

    float patrolRadius = radius * 0.8f;
    if (MoveRandomNear(patrolRadius, MovementPriority::MOVEMENT_NORMAL))
        return true;

    return ForceToWait(urand(3000, 6000));
}
