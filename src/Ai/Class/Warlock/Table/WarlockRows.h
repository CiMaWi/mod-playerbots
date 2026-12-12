/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARLOCKROWS_H
#define PLAYERBOTS_WARLOCKROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Warlock row groups (combat-foundation INTERFACE §9): the old generic list, which every spec played, with the options
// (aoe, cc, tank, the six curses), cut where the spec tables' rows fall between its old numbers. The damage over time
// and curse rows read their old triggers (the actions skip the debuff action's life test, INTERFACE 15.31)

namespace warlock
{
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;
using spec::ManaTier;
using spec::Subject;

// Option "meta melee" (Demonology): the walk into melee while Immolation Aura is up (INTERFACE 15.25)
inline constexpr spec::ExtraRoles MetaMelee =
    spec::Also(spec::OptionRole(spec::Role::Melee, "meta melee", "immolation aura active"));

// Survive: Soulshatter on threat
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("soulshatter", HealthTier::Low).Instead("medium threat"));

// Dispel and Interrupt: the felhunter's Devour Magic on an enemy's magic buff, its Spell Lock on a cast (known only
// while the felhunter is out)
inline constexpr auto FelhunterRows =
    spec::Rows(spec::Dispel("devour magic purge", DispelOn::Enemy, DispelType::Magic), spec::Interrupt("spell lock"));

// Rotation, at its head after the pet rows: Life Tap at low mana
inline constexpr auto TapRow = spec::Rows(spec::Recover("life tap", ManaTier::Low));

// Rotation: a soul shard made when none is held, shards destroyed when too many are
inline constexpr auto ShardRows = spec::Rows(spec::Recover("create soul shard").Instead("no soul shard"),
                                             spec::Recover("destroy soul shard").Instead("too many soul shards"));

// Option "cc": Banish, then Fear on a crowd-control target
inline constexpr auto CcRows = spec::Rows(spec::Control("banish on cc").Instead("banish").Option("cc"),
                                          spec::Control("fear on cc").Instead("fear").Option("cc"));

// Life Tap while the glyph's buff is missing
inline constexpr auto GlyphTapRow = spec::Rows(spec::Renewal("life tap", Subject::Self).Instead("life tap glyph buff"));

// The curses other than Agony, each under its own strategy (one curse at a time); Elements and Weakness not over a
// debuff that replaces them
inline constexpr auto CurseRows = spec::Rows(
    spec::Renewal("curse of doom", Subject::TargetMine).Instead("curse of doom").Option("curse of doom"),
    spec::Renewal("curse of the elements", Subject::TargetMine)
        .Instead("curse of the elements")
        .Option("curse of elements"),
    spec::Renewal("curse of exhaustion", Subject::TargetMine)
        .Instead("curse of exhaustion")
        .Option("curse of exhaustion"),
    spec::Renewal("curse of tongues", Subject::TargetMine).Instead("curse of tongues").Option("curse of tongues"),
    spec::Renewal("curse of weakness", Subject::TargetMine).Instead("curse of weakness").Option("curse of weakness"));

// Option "tank": Shadow Ward, then Searing Pain for threat
inline constexpr auto TankRows =
    spec::Rows(spec::Cooldown("shadow ward").Option("tank"), spec::Builder("searing pain").Option("tank"));

// Option "aoe": Immolation Aura on a pack around the bot (Metamorphosis only)
inline constexpr auto ImmolationAuraRow = spec::Rows(spec::Aoe("immolation aura", spec::Centre::Self, 3).Option("aoe"));

// Option "aoe": the other spells on a pack, a Rain of Fire channel stopped once the pack is gone
inline constexpr auto AoeRows =
    spec::Rows(spec::Aoe("shadowfury", spec::Centre::Ground, 3).Option("aoe"),
               spec::Aoe("shadowflame", spec::Centre::Self, 3).Option("aoe"),
               spec::Aoe("seed of corruption on attacker", spec::Centre::Target, 3).Option("aoe"),
               spec::Aoe("seed of corruption", spec::Centre::Target, 3).Option("aoe"),
               spec::Spender("cancel channel").When(spec::Trigger("rain of fire channel check")).Option("aoe"),
               spec::Aoe("rain of fire", spec::Centre::Ground, 3).Option("aoe"));

// Option "curse of agony": the curse on an attacker without it, then on the target, among the specs' renewals
inline constexpr auto AgonyOnAttackerRow = spec::Rows(spec::Renewal("curse of agony on attacker", Subject::Target)
                                                          .Instead("curse of agony on attacker")
                                                          .Option("curse of agony"));
inline constexpr auto AgonyRow =
    spec::Rows(spec::Renewal("curse of agony", Subject::TargetMine).Instead("curse of agony").Option("curse of agony"));

// Rotation's last row: Life Tap below the old mana mark while health allows
inline constexpr auto LastTapRow = spec::Rows(spec::Recover("life tap").Instead("life tap"));

// Filler: the wand below every spell, then melee
inline constexpr auto FillerRows =
    spec::Rows(spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): Death Coil on the nearest chaser in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("death coil").Instead("fleeing in reach"));
}  // namespace warlock

#endif
