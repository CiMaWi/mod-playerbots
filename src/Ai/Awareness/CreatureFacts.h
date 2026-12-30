/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CREATUREFACTS_H
#define PLAYERBOTS_CREATUREFACTS_H

#include <cstdint>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "Creature.h"
#include "MotionMaster.h"
#include "MovementGenerator.h"
#include "Player.h"

// CN23a: the engine's facts about one unit against the bot, worked out once for the picture (Awareness) and the
// steering layer. Plain reads on the bot's map thread. `npc` is a creature no player controls
namespace Awareness
{
// Two questions about a player's class. It fights with spells: what makes it a caster in the picture
constexpr bool CastsByClass(std::uint8_t playerClass)
{
    return playerClass == CLASS_MAGE || playerClass == CLASS_PRIEST || playerClass == CLASS_WARLOCK;
}

// It hurts from a distance, by spells or shots: what steering keeps out of the reach of
constexpr bool AttacksFromRangeByClass(std::uint8_t playerClass)
{
    return CastsByClass(playerClass) || playerClass == CLASS_HUNTER || playerClass == CLASS_DRUID ||
           playerClass == CLASS_SHAMAN;
}

// The same two of every other unit, which have one answer (AS28, S1): a creature by the engine's range mode, a pet by
// its mana
inline bool FightsFromRange(Unit const* unit, Creature const* npc)
{
    return npc ? CastingOf(npc).casts : unit->GetMaxPower(POWER_MANA) > 0;
}

// `hostile`: unit->IsHostileTo(bot), which the callers need too
inline AwarenessRules::Side SideOf(Player const* bot, Unit const* unit, bool hostile)
{
    using AwarenessRules::Side;
    if (hostile)
        return Side::Enemy;
    if (unit->IsFriendlyTo(bot))
        return Side::Ally;
    // A neutral unit is an enemy while it fights the bot's side
    Unit const* victim = unit->GetVictim();
    bool const fightsOurs = unit->IsInCombat() && victim && (victim == bot || victim->IsFriendlyTo(bot));
    return fightsOurs ? Side::Enemy : Side::Neither;
}

// The engine's proximity aggro (Creature::CanStartAttack): the template's detection range, not the fixed 20 of
// GetAttackDistance; 0 for a creature that starts no attack on a player. Whether this one is the bot's enemy is the
// caller's question
inline float AggroReach(Creature const* npc, Player* bot)
{
    if (!npc->HasReactState(REACT_AGGRESSIVE) || npc->IsCivilian() || npc->IsImmuneToPC())
        return 0.0f;
    return npc->GetAggroRange(bot) + npc->m_CombatDistance;
}

// AZ10: how near a neutral creature joins the bot's fight with a friend of it: from its aggro range, and within melee
// distance only when the engine asks it nothing farther off (CreatureAI::MoveInLineOfSight: no script, a faction
// hostile to nobody, as most beasts); 0 for one neutral to all or that starts no attack (Creature::CanStartAttack)
inline float SightJoinReach(Creature* npc, Player* bot)
{
    float const reach = npc->IsNeutralToAll() ? 0.0f : AggroReach(npc, bot);
    return npc->IsMoveInLineOfSightDisabled() ? std::min(reach, ATTACK_DISTANCE) : reach;
}

// AT1b (AT.5): the engine's height band (Creature::CanStartAttack: 3 yd and the combat distance between the two
// bodies' edges, WorldObject::GetDistanceZ), none for a flyer
inline float HeightBand(Creature const* npc, Player const* bot)
{
    return npc->CanFly()
               ? AwarenessRules::NO_BAND_YARDS
               : CREATURE_Z_ATTACK_RANGE + npc->m_CombatDistance + npc->GetObjectSize() + bot->GetObjectSize();
}

// The centre of a unit's leash and where it runs when it gives up (Creature::CanCreatureAttack,
// HomeMovementGenerator): the reset point of the idle generator (a patroller: its path's node; a wanderer: the end of
// its last walk), else its home position. Where it will be when nobody fights it is another question, which its spawn
// answers (GetHomePosition). A player and a pet have no leash: where they stand
inline Position LeashPoint(Unit const* unit)
{
    Creature const* creature = unit->ToCreature();
    if (!creature || unit->IsControlledByPlayer())
        return unit->GetPosition();
    float x = 0.0f, y = 0.0f, z = 0.0f;
    MovementGenerator* idle = creature->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_IDLE);
    return idle && idle->GetResetPosition(x, y, z) ? Position(x, y, z) : creature->GetHomePosition();
}
}  // namespace Awareness

#endif
