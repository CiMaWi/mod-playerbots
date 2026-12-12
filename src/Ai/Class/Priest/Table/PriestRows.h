/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PRIESTROWS_H
#define PLAYERBOTS_PRIESTROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Priest row groups (combat-foundation INTERFACE §9), joined in place by the priest tables: one group per band they
// fill, since a table lists its rows in band order

namespace priest
{
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;

// Survive: the shield on being attacked joins the bot's own survival; Fade drops threat above both shield rows, as
// the old lists had it (fade 55 over the shield's 20; CFLK1: under them it was live and untried in groups)
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("desperate prayer", HealthTier::Critical),
               spec::Defensive("fade", HealthTier::Low).Instead("medium threat"),
               spec::Defensive("power word: shield", HealthTier::Low),
               spec::Defensive("power word: shield", HealthTier::Low).Instead("being attacked"));

// Option "cure": Abolish Disease, Cure Disease below it
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("dispel magic", DispelOn::Self, DispelType::Magic).Option("cure"),
               spec::Dispel("dispel magic on party", DispelOn::Party, DispelType::Magic).Option("cure"),
               spec::Dispel("abolish disease", DispelOn::Self, DispelType::Disease).Option("cure"),
               spec::Dispel("cure disease", DispelOn::Self, DispelType::Disease).Option("cure"),
               spec::Dispel("abolish disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("cure disease on party", DispelOn::Party, DispelType::Disease).Option("cure"));

// Rotation: the new pet's stance and spells, then the cooldowns and the fear ward
inline constexpr auto RotationRows =
    spec::Rows(spec::Pet("set pet stance").Instead("new pet"), spec::Pet("toggle pet spell").Instead("new pet"),
               spec::Cooldown("power infusion").Instead("power infusion").Option("boost"),
               spec::Control("shackle undead").Instead("shackle undead").Option("cc"),
               spec::Renewal("fear ward on main tank", spec::Subject::Party).Instead("fear ward on main tank"));

// Rotation, right after RotationRows: the old node (15.15), Shadowfiend and Inner Focus at medium mana, Hymn of Hope
// at low
inline constexpr auto ManaRows = spec::Rows(spec::Recover("shadowfiend", spec::ManaTier::Medium),
                                            spec::Recover("inner focus", spec::ManaTier::Medium),
                                            spec::Recover("hymn of hope", spec::ManaTier::Low));

// Rotation, option "healer dps" of the heal tables: damage while nobody needs a heal; Mind Blast above Smite
// (PRIEST-12)
inline constexpr auto HealerDpsRows = spec::Rows(
    spec::Aoe("mind sear", spec::Centre::Target, 3).When(spec::Trigger("healer should attack")).Option("healer dps"),
    spec::Renewal("shadow word: pain", spec::Subject::TargetMine)
        .When(spec::Trigger("healer should attack"))
        .Option("healer dps"),
    spec::Renewal("holy fire", spec::Subject::TargetMine)
        .When(spec::Trigger("healer should attack"))
        .Option("healer dps"),
    spec::Spender("mind blast").When(spec::Trigger("healer should attack")).Option("healer dps"),
    spec::Spender("smite").When(spec::Trigger("healer should attack")).Option("healer dps"));

// Flight (awareness AS12b, AS.28): Psychic Scream while a chaser is in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("psychic scream").Instead("fleeing in reach"));
}  // namespace priest

#endif
