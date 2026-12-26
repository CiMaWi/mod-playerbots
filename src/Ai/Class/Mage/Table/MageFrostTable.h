/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAGEFROSTTABLE_H
#define PLAYERBOTS_MAGEFROSTTABLE_H

#include "MageRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Frost mage's combat (combat-foundation CFK9), one table at every level: rows in band order, the rotation in the
// old list's order; a spell not learned yet stands unknown and the next row plays. The role's flee answers the dead
// zone below Blink

namespace mage
{
inline constexpr auto FrostRows = spec::Rows(
    // Survive: Ice Barrier at medium health
    SurviveRows, spec::Defensive("ice barrier", HealthTier::Medium),
    // Dispel, Interrupt, Move
    CureRows, StealRow, InterruptRows, HoldFirstRows, NovaRow, BlinkRow,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    FleeMoveRows, race::RaceRows,
    // Rotation, at its head: Ice Barrier standing while attacked (KC.45), the wards (KC.25); the Water Elemental's
    // stance and spells set once per new elemental, it summoned when missing (KC.19)
    spec::Renewal("ice barrier", Subject::Self).When(spec::Attackers(1)), WardRows,
    spec::Pet("set pet stance", spec::PetUse::Order), spec::Pet("toggle pet spell", spec::PetUse::Order),
    spec::Pet("summon water elemental", spec::PetUse::Summon),
    // Rotation
    ManaRows, CcRow,
    // option "boost": Cold Snap while Icy Veins and Deep Freeze are cooling, then Icy Veins
    spec::Cooldown("cold snap", spec::CooldownUse::Reset)
        .When(spec::Trigger("icy veins on cd"), spec::Trigger("deep freeze on cd"))
        .Option("boost"),
    race::RaceCooldownRows, spec::Cooldown("icy veins", spec::CooldownUse::Damage).Option("boost"),
    spec::Cooldown("mirror image", spec::CooldownUse::Damage).Option("boost"), AoeRows,
    spec::Aoe("cone of cold", spec::Centre::Self, 2).Option("aoe"),
    // Brain Freeze: Frostfire Bolt, Fireball where it is not learned
    spec::Proc("frostfire bolt", "fireball!", spec::Subject::Target),
    spec::Proc("fireball", "fireball!", spec::Subject::Target), ArmorRows,
    // Deep Freeze and Ice Lance on Fingers of Frost or a frozen target (Shatter, KC.51)
    spec::Proc("deep freeze", "fingers of frost", spec::Subject::Target),
    // the bot's own Frostbite: an enemy mage's talent is an aura of that name on him
    spec::Cooldown("deep freeze", spec::CooldownUse::Damage).When(spec::TargetHas("frostbite", spec::Mine)),
    spec::Cooldown("deep freeze", spec::CooldownUse::Damage).When(spec::TargetHas("frost nova", spec::Owner::Any)),
    spec::Proc("ice lance", "fingers of frost", spec::Subject::Target),
    spec::Spender("ice lance").When(spec::TargetHas("frostbite", spec::Mine)),
    spec::Spender("ice lance").When(spec::TargetHas("frost nova", spec::Owner::Any)),
    // the old defaults; Ice Lance while moving
    spec::Spender("frostbolt"), spec::Spender("ice lance"), spec::Spender("fire blast"), spec::Spender("fireball"),
    // Filler
    FillerRows);

inline constexpr spec::Table FrostTable{"frost", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                        FrostRows};
}  // namespace mage

#endif
