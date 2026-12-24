/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LEAP_LANDING_H
#define PLAYERBOTS_LEAP_LANDING_H

#include "LeapLandingRules.h"
#include "MovementTypedefs.h"
#include "Player.h"
#include "PvpValues.h"
#include "RpgNavMeshSnap.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"

namespace LeapLanding
{
// Whether the bot's leap by `spellId` away from `target` has a landing (FP9). Both leaps go along the line away from
// the target, so it is asked before the bot turns; a held bot does not turn, its leap goes along its facing (CF.194);
// nor does one whose target is an enemy player it cannot see (VP24, PlayerbotAI::Face), whose place is not read.
// The point is the knockback's own (MotionMaster::MoveKnockbackFrom) and for Blink the collision position at the
// radius. Map update thread only (NavMeshSnap). A spell without a leap effect is not refused. A landing that does not
// serve against a chaser that is not the target is none (VP4, Steering::LeapServes).
inline bool Holds(Player* bot, Unit* target, uint32 spellId)
{
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return true;

    float dist = 0.0f;
    bool leapBack = false;
    for (SpellEffectInfo const& effect : spellInfo->GetEffects())
    {
        if (effect.Effect == SPELL_EFFECT_LEAP_BACK)
        {
            float const speedXY = effect.MiscValue / 10.0f;
            float const speedZ = effect.CalcValue(bot) / 10.0f;
            dist = 2.0f * (speedZ / static_cast<float>(Movement::gravity)) * speedXY;
            leapBack = true;
        }
        else if (effect.Effect == SPELL_EFFECT_LEAP)
            dist = effect.CalcRadius(bot);
    }

    if (dist <= 0.0f)
        return true;

    // As the door decides it: the landing asked for is the one the leap takes
    bool const hidden = IsHiddenEnemyPlayer(bot, target);
    bool const keeps = hidden || bot->HasUnitState(UNIT_STATE_CONTROLLED);
    float const awayRad = keeps ? 0.0f : target->GetAngle(bot) - bot->GetOrientation();
    Position landing = bot->GetPosition();
    bot->MovePositionToFirstCollision(landing, dist, LeapAngle(keeps, leapBack, awayRad));
    Map* const map = bot->GetMap();
    float const x = landing.GetPositionX();
    float const y = landing.GetPositionY();
    if (!hidden && !Steering::LeapServes(bot, target, x, y))
        return false;
    // The fall counts from the bot's height: over a drop the collision point's own height is already the ground below
    return Judge(std::max(landing.GetPositionZ(), bot->GetPositionZ()), [map, x, y](float z, float vertical)
                 { return NavMeshSnap::HoldsFloor(map, x, y, z, ACROSS_YARDS, vertical); }) != Verdict::None;
}
}  // namespace LeapLanding

#endif
