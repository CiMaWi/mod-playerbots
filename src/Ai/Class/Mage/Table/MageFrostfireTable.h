/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAGEFROSTFIRETABLE_H
#define PLAYERBOTS_MAGEFROSTFIRETABLE_H

#include "MageRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Frostfire mage's combat (combat-foundation CFK9): the Fire tab once Frostfire Bolt is learned and Ice Shards
// taken (mage::PlaysFrostfire). The Fire table's rows down to Living Bomb, then its own boost and Frostfire Bolt

namespace mage
{
inline constexpr auto FrostfireRows = spec::Rows(
    // Survive, Dispel, Interrupt, Move
    SurviveRows, CureRows, StealRow, InterruptRow, NovaRow, FireMoveRows, BlinkRow,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    FleeMoveRows, race::RaceRows,
    // Rotation
    ManaRows, FireAoeRows, CcRow, HotStreakRow, AoeRows, BombAttackersRow, ArmorRows, FireDebuffRows,
    // option "boost": Combustion, Icy Veins, Mirror Image
    spec::Cooldown("combustion", spec::CooldownUse::Damage).Instead("combustion").Option("boost"),
    spec::Cooldown("icy veins", spec::CooldownUse::Damage).Instead("icy veins").Option("boost"),
    spec::Cooldown("mirror image", spec::CooldownUse::Damage).Instead("mirror image").Option("boost"),
    // the old defaults; Fireball where Frostfire Bolt cannot be cast, Fire Blast while moving
    spec::Spender("frostfire bolt"), spec::Spender("fireball"), spec::Spender("fire blast"),
    // Filler
    FillerRows);

inline constexpr spec::Table FrostfireTable{"frostfire", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                            FrostfireRows, Firestarter};
}  // namespace mage

#endif
