/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMBATTARGET_H
#define PLAYERBOTS_COMBATTARGET_H

#include <cstdint>

#include "EngineRules.h"

class Aura;
class Player;
class PlayerbotAI;
class SpellInfo;
class Unit;

// Whether a bot may fight a unit, as a refusal code (EngineRules::Refusal; None: it may). The one predicate both
// `invalid target` (the combat engine's exit for its current target) and the engine rule (EngineRules.h) ask
namespace CombatTarget
{
// AttackersValue::IsPossibleTarget's tests. A PvP-prohibited player or pet also stops the bot's pets attacking it
EngineRules::Refusal PossibleRefusal(Unit* attacker, Player* bot);
// PossibleRefusal, then the sight the bot's role needs to act (Steering::SeesToAct; AttackersValue::IsValidTarget)
EngineRules::Refusal ValidRefusal(Unit* attacker, Player* bot);
// The current target's test: gone, other map, flags, visibility, the control clause (RefusedForControl), friendly,
// then ValidRefusal. The attack door (AttackAction::Attack) asks it for every attack
EngineRules::Refusal Refusal(Player* bot, Unit* target);
// invalid target's clauses in their order (CF.89); Predicate: the predicate (Refusal) names the cause
enum class Clause : std::uint8_t
{
    None = 0,
    Unavailable,  // gone, dead or a ghost (IsUnavailableCombatTarget)
    NoFight,      // a test bot under nofight and a creature the core refuses it (TestConstraints)
    LeftAlone,    // world PvP (WP24): a player or a player's pet the bot leaves alone
    Range,        // over the search bound's range, and it fights neither the bot nor a mate (pathing-2 PB47b); or left
                  // behind: beyond the bot's sight distance, its victim neither the bot nor a mate, the bot in no
                  // combat with it, not ordered (LeftBehind)
    Predicate
};

// The first clause of invalid target's one function that holds, and the predicate's refusal under Predicate
struct Cause
{
    Clause clause = Clause::None;
    EngineRules::Refusal refusal = EngineRules::Refusal::None;

    constexpr explicit operator bool() const { return clause != Clause::None; }

    // The drop row's reason (MEASURES §8): the clause's word, the predicate's own word, none without a cause
    constexpr char const* Word() const
    {
        switch (clause)
        {
            case Clause::Unavailable:
                return "unavailable";
            case Clause::NoFight:
                return "nofight";
            case Clause::LeftAlone:
                return "left_alone";
            case Clause::Range:
                return "range";
            case Clause::Predicate:
                return EngineRules::Word(refusal);
            default:
                return "none";
        }
    }
};

// Whether the bot has left the unit behind (dungeons-4 WJ5b): beyond its sight distance, its victim neither the bot nor
// a mate, and the bot in no combat with it. A bot teleported off its target, or carried off, would else run back to it
// in its combat engine. A unit behind a corner is near and stays (CF.110), as does one the master ordered
constexpr bool LeftBehind(bool beyondSight, bool fightsUs, bool ordered)
{
    return beyondSight && !fightsUs && !ordered;
}

// Whether `invalid target` drops the held target for its cause (CF.110): no cause keeps it, a clause before the
// predicate drops it; of the predicate's refusals, sight keeps it (choosing and the attack door ask sight, holding
// does not: the bot follows its target round cover), a unit the bot does not perceive is dropped at once (VP.1), and
// the others drop it unless it is the enemy player target. The door refuses every cause, so I-C10 holds one way: the
// door admits nothing this drops
constexpr bool DropsHeld(Cause cause, bool enemyPlayer)
{
    if (!cause)
        return false;
    if (cause.clause != Clause::Predicate)
        return true;
    if (cause.refusal == EngineRules::Refusal::LineOfSight)
        return false;
    return !enemyPlayer || cause.refusal == EngineRules::Refusal::Unseen;
}

// invalid target's one function (CF.89, I-C10): the first cause that holds for the unit, none when the bot may fight
// it: unavailable, nofight, left_alone, range, then the predicate (Refusal). `invalid target` and the attack door
// (AttackAction::Attack) ask it and nothing beside it, so the door admits no unit the value drops in one state
Cause InvalidCause(PlayerbotAI* botAI, Unit* target);
// Whether the bot's DropMarks refuse the unit now. Every pick asks it: PossibleRefusal, the walk's judgement and the
// quest executor's choice (an ordered unit is the predicate's to except)
bool Marked(PlayerbotAI* botAI, Unit const* unit);
// The bot leaves a unit it cannot reach (KE2e), until either has moved, the unit reaches it or the time ends. place:
// the reason of its row (`engine mark`), "leave" or "clock"; "hold": the neighbour to hold first has no way to it;
// "deep": LeaveTooDeep
void LeaveUnreached(PlayerbotAI* botAI, Unit* unit, char const* place);
// LeaveUnreached for a creature no dive of the bot leads to in one breath, once for the two places. Not one that
// reaches whom it fights: it comes, and the mark would sleep
void LeaveTooDeep(PlayerbotAI* botAI, Unit* unit);
// The leave-combat hook: LeaveUnreached for the creature whose reach mark made the core's clock end the fight
void NoteClockEnd(PlayerbotAI* botAI);
// The bot leaves the unit alone for lastMs (EngineRules::DropMarks): every pick, the attack door and `invalid target`
// refuse it until then. For a module that knows the unit is no fight (mod-dungeon-clear: a creature nobody can reach)
void LeaveAlone(PlayerbotAI* botAI, Unit* unit, std::uint32_t lastMs);
// The unit is a fight again before that time. The bot's own out-of-reach mark (LeaveUnreached) is not ended
void EndLeaveAlone(PlayerbotAI* botAI, Unit* unit);
// The master's order exempts the unit (CF.88: the "ordered target" value)
bool Ordered(PlayerbotAI* botAI, Unit* unit);
// The aura half of the control test: a control damage breaks is on the unit, the core's
// Unit::HasBreakableByDamageCrowdControlAura or Hex, which the core's test misses (GroupClaims::CappedHold, KC.74)
bool BreakableAura(Unit const* unit);
// The one per-unit control test (CF.88, CF.126 5): the unit is held by a control damage breaks (BreakableAura; banish
// aside, as no damage breaks it). The predicate's control clause and
// the area rule's veto (AreaRules, I-FP10) and the attackers value's free-enemy bit ask it. A grouped bot also reads
// a seen live Control claim of another bot whose spell damage breaks (CF14b, CF.141, I-CC2)
bool BreakableControl(PlayerbotAI* botAI, Unit* unit);
// The longest control on the unit that stops it acting (CF.140 (4), CF.148): the stun, fear, confuse and charm auras,
// Hex (KC.74) and a banish, whether damage breaks them or not; a root or a silence holds nothing. leftMs -1 for one
// without an end
struct ControlOn
{
    bool present = false;
    std::int32_t leftMs = 0;
};
// The one test of a held enemy (CF.148 (1)): the hold's `controlled` and relieve's read its time left, the danger's
// sample (NearUnit::held) its presence
ControlOn ReadControl(Unit* unit);
// Hex on the unit (KC.74), null for none; a unit without a transform aura costs one empty list
Aura const* CappedHoldOn(Unit const* unit);
// The control clause (CF.88, I-C8): banished; or held by a control damage breaks while the attackers scan found a free
// enemy (AttackersValue::FreeEnemy) and the master did not order the unit. The predicate and the picks' seam
// (GatherStrategyTargetExclusions) ask it, so no pick offers the door a unit it refuses (I-C9)
bool RefusedForControl(PlayerbotAI* botAI, Unit* unit);
// The core answers "evade" to the bot's spell at the unit now (KD.1): WorldObject::SpellHitResult's test of a creature
// in its evade state or under its reach mark. No refusal of the target: the mark comes and goes
bool EvadesSpell(Player const* bot, Unit const* unit, SpellInfo const* spellInfo);
}  // namespace CombatTarget

#endif
