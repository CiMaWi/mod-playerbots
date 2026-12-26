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
using EnemyPictureRules::Style;
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;

// Survive: Fade drops threat above the shield, as the old lists had it (fade 55 over the shield's 20; CFLK1: under it
// it was live and untried in groups); the low-health shield waits out Weakened Soul, which the core refuses (KC.58);
// Psychic Scream answers two attackers at the low line as the warlock's Howl of Terror (KC.59; Shadowform allows it),
// and one melee player a line earlier (class matchups VM5)
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("desperate prayer", HealthTier::Critical), spec::Shed("fade"),
               spec::Defensive("power word: shield", HealthTier::Low).When(spec::Lacks("weakened soul")),
               spec::Defensive("psychic scream", HealthTier::Low).When(spec::Attackers(2)),
               spec::Defensive("psychic scream", HealthTier::Medium).When(spec::FearableOnMe(Style::Melee)));

// Rotation, at its head: the shield standing on the bot while attacked, without Weakened Soul and behind the mana
// line (KC.58; the old "being attacked" Instead row, KC.26's end 3 as the mage's Ice Barrier)
inline constexpr auto ShieldRows =
    spec::Rows(spec::Renewal("power word: shield", spec::Subject::Self)
                   .When(spec::Attackers(1), spec::Lacks("weakened soul"), spec::Trigger("damage mana")));

// Rotation, right after ShieldRows, against players (class matchups): Fear Ward on the group's healer, else the bot
// itself, while an enemy may have a fear, and Psychic Scream as soon as a melee player stands on it (VM5, VM6)
inline constexpr auto DuelRows = spec::Rows(spec::Spender("fear ward").When(spec::EnemyReady(EnemyPictureRules::Fear)),
                                            spec::Spender("psychic scream").When(spec::FearableOnMe(Style::Melee)));

// Rotation, above a healer's own damage and when it comes: Mana Burn on an enemy healer (VM8)
inline constexpr auto HealerManaBurnRow =
    spec::Rows(spec::Spender("mana burn on enemy").When(spec::TargetToDrain(), spec::Trigger("healer should attack")));

// Option "cure": Abolish Disease, Cure Disease below it; the party pick holds the bot itself (CF.278)
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("dispel magic on party", DispelOn::Party, DispelType::Magic).Option("cure"),
               spec::Dispel("abolish disease on party", DispelOn::Party, DispelType::Disease).Option("cure"),
               spec::Dispel("cure disease on party", DispelOn::Party, DispelType::Disease).Option("cure"));

// Move, at its head: a neighbour of the target is held before the fight begins (awareness-5 AX7d2, AX7d3)
inline constexpr auto HoldFirstRows = spec::Rows(spec::ReachHold(), spec::HoldFirst("shackle undead"));

// Rotation: the new pet's stance and spells (once per new pet, KC.19), then the cooldowns and the fear ward
inline constexpr auto RotationRows =
    spec::Rows(spec::Pet("set pet stance", spec::PetUse::Order), spec::Pet("toggle pet spell", spec::PetUse::Order),
               spec::Cooldown("power infusion", spec::CooldownUse::Damage).Option("boost"),
               spec::Control("shackle undead"), spec::Renewal("fear ward on main tank", spec::Subject::Tank));

// Rotation, right after RotationRows: the old node (15.15), Shadowfiend and Inner Focus at medium mana, Hymn of Hope
// at low
inline constexpr auto ManaRows = spec::Rows(spec::Recover("shadowfiend", spec::ManaTier::Medium),
                                            spec::Recover("inner focus", spec::ManaTier::Medium),
                                            spec::Recover("hymn of hope", spec::ManaTier::Medium));

// Rotation, right after ManaRows: Inner Fire back on the bot in a fight at the mana line (KC.64): it lasts 30 minutes
// but runs out of charges when hit, and the out-of-fight buff comes only once the fight is over
inline constexpr auto InnerFireRows =
    spec::Rows(spec::Renewal("inner fire", spec::Subject::Self).When(spec::Trigger("damage mana")));

// Dispel, right after CureRows of the damage tables: Dispel Magic takes a magic buff off the creature (KC.64; the
// base's target aura trigger, as the mage's Spellsteal)
inline constexpr auto PurgeRows =
    spec::Rows(spec::Dispel("dispel magic on target", DispelOn::Enemy, DispelType::Magic));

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
