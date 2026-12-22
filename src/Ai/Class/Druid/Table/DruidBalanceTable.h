/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDBALANCETABLE_H
#define PLAYERBOTS_DRUIDBALANCETABLE_H

#include "DruidRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Balance druid's combat (combat-foundation CFK12), one table at every level: rows in band order, the rotation in
// the old list's order; Moonkin Form heads the Move band and stands unknown below its talent. The role's flee answers
// an enemy too close

namespace druid
{
inline constexpr auto BalanceRows = spec::Rows(
    // Survive, Dispel
    BarkskinRow, CureRows,
    // Move, at its head: Moonkin Form, then taken again against a root or snare (KC.222); Typhoon to make room from an
    // enemy in melee (option "aoe")
    spec::Form("moonkin form"), MoonkinReshiftRow,
    spec::MoveTool("typhoon", spec::Purpose::Escape).Option("aoe"),
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    race::RaceRows,
    // Heal: Regrowth on the bot at low health, Healing Touch before it (KC.219)
    SelfHealRows,
    // Rotation, at its head: Force of Nature's treants, their stance set and spells toggled once per new treant
    // (option "boost", KC.19)
    spec::Pet("set pet stance", spec::PetUse::Order).Option("boost"),
    spec::Pet("toggle pet spell", spec::PetUse::Order).Option("boost"),
    // Rotation
    CcRows, GraspRow, spec::Renewal("faerie fire", Subject::Target), RebirthRow,
    spec::Recover("innervate", spec::ManaTier::Low), race::RaceCooldownRows,
    spec::Cooldown("force of nature", spec::CooldownUse::Damage).Option("boost"),
    spec::Cooldown("starfall", spec::CooldownUse::Damage).When(spec::Trigger("starfall")).Option("aoe"), HurricaneRows,
    // Eclipse (KC.225): Wrath in the Solar, Starfire in the Lunar; their turn terms record the Eclipse seen
    spec::Proc("wrath", "eclipse (solar)", spec::Subject::Target).When(spec::Trigger("wrath eclipse turn")),
    spec::Proc("starfire", "eclipse (lunar)", spec::Subject::Target).When(spec::Trigger("starfire eclipse turn")),
    spec::Renewal("insect swarm", Subject::TargetMine), spec::Renewal("moonfire", Subject::TargetMine),
    // Between Eclipses: Wrath until a Lunar has come (Wrath procs it), then Starfire until a Solar; without the talent
    // Starfire, Wrath where Starfire is unknown or refused (a locked school)
    spec::Spender("wrath").When(spec::Trigger("wrath eclipse turn")), spec::Spender("starfire"), spec::Spender("wrath"),
    SwarmOnAttackerRow, MoonfireOnAttackerRow,
    // Filler
    FillerRow);

inline constexpr spec::Table BalanceTable{"balance", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                          BalanceRows};
}  // namespace druid

#endif
