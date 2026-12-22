/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Upstream #3022, moved out of PlayerbotAI.cpp, which is at its size ceiling (CS16)
#include <algorithm>
#include <cmath>

#include "Map.h"
#include "MovementTypedefs.h"
#include "Player.h"
#include "PlayerbotAI.h"

// A client stops at a ceiling, a bot's spline has no collision. Keep the rise under the first model straight above the
// bot's head.
float PlayerbotAI::SpeedUnderCeiling(float verticalSpeed) const
{
    constexpr float minRise = 0.3f;
    float const botX = bot->GetPositionX();
    float const botY = bot->GetPositionY();
    float const headZ = bot->GetPositionZ() + bot->GetCollisionHeight();
    float const rise = verticalSpeed * verticalSpeed / (2.0f * Movement::gravity);
    float ceilingZ = headZ + rise;
    float hitX, hitY, hitZ;
    auto const& collision = bot->GetMap()->GetMapCollisionData();
    if (collision.GetStaticTree().GetObjectHitPos(botX, botY, headZ, botX, botY, headZ + rise, hitX, hitY, hitZ, 0.0f))
        ceilingZ = std::min(ceilingZ, hitZ);

    if (collision.GetDynamicTree().GetObjectHitPos(bot->GetPhaseMask(), botX, botY, headZ, botX, botY, headZ + rise,
                                                   hitX, hitY, hitZ, 0.0f))
        ceilingZ = std::min(ceilingZ, hitZ);

    if (ceilingZ >= headZ + rise)
        return verticalSpeed;

    return std::sqrt(2.0f * Movement::gravity * std::max(ceilingZ - headZ, minRise));
}
