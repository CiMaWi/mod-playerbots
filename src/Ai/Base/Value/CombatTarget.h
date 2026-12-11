/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMBATTARGET_H
#define PLAYERBOTS_COMBATTARGET_H

#include "EngineRules.h"

class Player;
class PlayerbotAI;
class Unit;

// Whether a bot may fight a unit, as a refusal code (EngineRules::Refusal; None: it may). The one predicate both
// `invalid target` (the combat engine's exit for its current target) and the engine rule (EngineRules.h) ask
namespace CombatTarget
{
// AttackersValue::IsPossibleTarget's tests. A PvP-prohibited player or pet also stops the bot's pets attacking it
EngineRules::Refusal PossibleRefusal(Unit* attacker, Player* bot);
// PossibleRefusal, then line of sight (AttackersValue::IsValidTarget)
EngineRules::Refusal ValidRefusal(Unit* attacker, Player* bot);
// The current target's test: gone, other map, flags, visibility, the control clause (RefusedForControl), friendly,
// then ValidRefusal. The attack door (AttackAction::Attack) asks it for every attack
EngineRules::Refusal Refusal(Player* bot, Unit* target);
// The master's order exempts the unit (CF.88: the "ordered target" value)
bool Ordered(PlayerbotAI* botAI, Unit* unit);
// The control clause (CF.88, I-C8): banished; or held by a control damage breaks while the attackers scan found a free
// enemy (AttackersValue::FreeEnemy) and the master did not order the unit. The predicate and the picks' seam
// (GatherStrategyTargetExclusions) ask it, so no pick offers the door a unit it refuses (I-C9)
bool RefusedForControl(PlayerbotAI* botAI, Unit* unit);
}  // namespace CombatTarget

#endif
