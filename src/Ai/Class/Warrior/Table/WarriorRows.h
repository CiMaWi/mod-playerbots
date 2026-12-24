/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARRIORROWS_H
#define PLAYERBOTS_WARRIORROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Rows the Arms and Protection tables share (combat-foundation CFK3), from the warrior's generic list and its `aoe`
// option. Each is a single row, so each table places it among its own rows in the old list's order

namespace warrior
{
// Move: Berserker Rage frees the bot from a fear, sap or knockout (CF.192)
inline constexpr spec::Row BerserkerRage =
    spec::MoveTool("berserker rage", spec::Purpose::Free)
        .Frees(spec::MechanicMask(spec::Mechanic::Fear, spec::Mechanic::Sapped, spec::Mechanic::Knockout));

// Survive (KC.242): Enraged Regeneration needs an Enrage effect on the warrior, so Berserker Rage is pressed for it
// when nothing else gives one
inline constexpr spec::Row BerserkerRageEnrage = spec::Defensive("berserker rage", spec::HealthTier::Low)
                                                     .AtOnce()
                                                     .When(spec::Trigger("enrage wanted"))
                                                     .Requires(spec::Knows("enraged regeneration"));
// Heal (KC.242): the self-heal at the low line
inline constexpr spec::Row EnragedRegeneration =
    spec::Heal("enraged regeneration", spec::HealthTier::Low, spec::HealScope::Self);
// Survive (KC.243): the only answer to a pack, alone only (a grouped warrior's shout scatters the tank's pack)
inline constexpr auto ShoutRows =
    spec::Rows(spec::Defensive("intimidating shout", spec::HealthTier::Low)
                   .When(spec::Attackers(2), spec::Solo(), spec::Lacks("retaliation")),
               spec::Defensive("intimidating shout", spec::HealthTier::Critical).When(spec::Solo()));

// Rotation: the `aoe` option's rows
inline constexpr spec::Row SweepingStrikesAoe = spec::Aoe("sweeping strikes", spec::Centre::Self, 2).Option("aoe");
inline constexpr spec::Row BladestormAoe = spec::Aoe("bladestorm", spec::Centre::Self, 2).Option("aoe");
inline constexpr spec::Row ThunderClapAoe = spec::Aoe("thunder clap", spec::Centre::Self, 2).Option("aoe");
inline constexpr spec::Row ShockwaveAoe = spec::Aoe("shockwave", spec::Centre::Self, 2).Option("aoe");
inline constexpr spec::Row DemoralizingShoutAoe =
    spec::Aoe("demoralizing shout without life time check", spec::Centre::Self, 2).Option("aoe");
inline constexpr spec::Row CleaveAoe = spec::Aoe("cleave", spec::Centre::Target, 2).Option("aoe");
inline constexpr spec::Row ShockwaveOnSnareTarget =
    spec::Control("shockwave on snare target", spec::ControlUse::Relieve).Option("aoe");

// Flight (awareness AS12b, AS.28): Hamstring (Arms, Fury) or Concussion Blow (Protection) on the nearest chaser in
// strike reach
inline constexpr auto FleeHamstringRow = spec::Rows(spec::Control("hamstring").Instead("fleeing in reach"));
inline constexpr auto FleeConcussionRow = spec::Rows(spec::Control("concussion blow").Instead("fleeing in reach"));
}  // namespace warrior

#endif
