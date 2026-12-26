/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAGEARCANETABLE_H
#define PLAYERBOTS_MAGEARCANETABLE_H

#include "MageRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Arcane mage's combat (combat-foundation CFK9), one table at every level: rows in band order, the rotation in the
// old list's order; a spell not learned yet stands unknown and the next row plays. The role's flee answers the dead
// zone below Blink

namespace mage
{
inline constexpr auto ArcaneRows = spec::Rows(
    // Survive, Dispel, Interrupt, Move
    SurviveRows, CureRows, StealRow, InterruptRows, HoldFirstRows, NovaRow, ConeRow, BlinkRow,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    FleeMoveRows, race::RaceRows,
    // Rotation
    WardRows, ManaRows, CcRow, SlowRow,
    // option "boost": Arcane Power, Icy Veins (only a build that took the talent knows it), Mirror Image
    race::RaceCooldownRows, spec::Cooldown("arcane power", spec::CooldownUse::Damage).Option("boost"),
    // Presence of Mind while Arcane Power is not up (KC.52, MAGE-02)
    spec::Cooldown("presence of mind", spec::CooldownUse::Damage).When(spec::Lacks("arcane power")).Option("boost"),
    spec::Cooldown("icy veins", spec::CooldownUse::Damage).Option("boost"),
    spec::Cooldown("mirror image", spec::CooldownUse::Damage).Option("boost"), AoeRows, ArmorRows,
    // Against a player what is instant and short comes first (class matchups VM10): a long cast is interrupted, and the
    // stacks cost more mana than a fight of players leaves
    spec::Spender("arcane barrage").When(spec::TargetIsPlayer()),
    spec::Proc("arcane missiles", "missile barrage", spec::Subject::Target).When(spec::TargetIsPlayer()),
    // Missile Barrage on four Arcane Blast stacks, and on any proc where Arcane Blast is not learned yet (KC.47)
    spec::Proc("arcane missiles", "missile barrage", spec::Subject::Target).When(spec::Has("arcane blast", 4)),
    spec::Proc("arcane missiles", "missile barrage", spec::Subject::Target).Requires(spec::NotKnows("arcane blast")),
    // The Arcane Blast phase (KC.48): above 40 % mana Blast at any stack count; below it four stacks are released by
    // Arcane Missiles before the next Blast
    spec::Spender("arcane missiles").When(spec::Has("arcane blast", 4), spec::PowerBelow(40)),
    // Arcane Blast, Arcane Barrage where it cannot be cast, then Fire Blast and Frostbolt as the levelling filler
    spec::Spender("arcane blast"), spec::Spender("arcane barrage"), spec::Spender("fire blast"),
    spec::Spender("frostbolt"),
    // Filler
    FillerRows);

inline constexpr spec::Table ArcaneTable{"arcane", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                         ArcaneRows};
}  // namespace mage

#endif
