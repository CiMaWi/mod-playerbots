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
// (aoe, cc, tank, the four hand-set curses), cut where the spec tables' rows fall between its old numbers. The damage
// over time and curse rows take the kind's reading: their actions ask the target's life (INTERFACE 15.29)

namespace warlock
{
using EnemyPictureRules::Style;
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;
using spec::ManaTier;
using spec::Subject;

// The Demonology state: the walk into melee while Immolation Aura is up, and its end with the aura (INTERFACE 15.25,
// CF.119, CF.120)
inline constexpr spec::ExtraRoles MetaMelee = spec::Also(spec::StateRole(spec::Role::Melee, "immolation aura active"));

// Survive: Soulshatter on threat; at the low line Death Coil (its damage heals the bot), the voidwalker's Sacrifice
// (known only while it is out) and, with two attackers on the bot, Howl of Terror (KC.32); on one melee player a line
// earlier (class matchups VM5)
inline constexpr auto SurviveRows =
    spec::Rows(spec::Shed("soulshatter"), spec::Defensive("death coil", HealthTier::Low),
               spec::Defensive("sacrifice", HealthTier::Low),
               spec::Defensive("howl of terror", HealthTier::Low).When(spec::Attackers(2)),
               spec::Defensive("howl of terror", HealthTier::Medium).When(spec::FearableOnMe(Style::Melee)));

// Heal, after the racial heals: Drain Life on the bot itself, a channel under the defensive rule (KC.31); Affliction's
// at the medium line (its drain-and-tap cycle), the other specs' at the low line
inline constexpr auto DrainLifeRow = spec::Rows(spec::Heal("drain life", HealthTier::Medium, spec::HealScope::Self));
inline constexpr auto DrainLifeLowRow = spec::Rows(spec::Heal("drain life", HealthTier::Low, spec::HealScope::Self));

// Heal, after Drain Life: Health Funnel on the bot's pet under the low line (KC.41; its action reads the health bound)
inline constexpr auto HealthFunnelRow = spec::Rows(spec::Heal("health funnel", HealthTier::Low, spec::HealScope::Pet));

// Dispel and Interrupt: the felhunter's Devour Magic on an enemy's magic buff and on a party member's magic effect
// (KC.41), its Spell Lock on the target's cast, then on another enemy's (known only while the felhunter is out); the
// dispels stand before the interrupt (band order)
inline constexpr auto FelhunterRows = spec::Rows(
    spec::Dispel("devour magic purge", DispelOn::Enemy, DispelType::Magic),
    spec::Dispel("devour magic on party", DispelOn::Party, DispelType::Magic), spec::Interrupt("spell lock"),
    spec::Interrupt("spell lock on enemy healer", spec::Who::EnemyHealer));

// Rotation, at its head: a pet lost in a fight comes back only on the shortened summon, Fel Domination's; the summon is
// the rule's pet, else the Imp (KC.34)
inline constexpr auto PetRows =
    spec::Rows(spec::Pet("fel domination", spec::PetUse::Summon),
               spec::Pet("summon pet", spec::PetUse::Summon).When(spec::Has("fel domination")));

// Rotation, at its head after the pet rows: the one Life Tap row, below the medium mana line (KC.33); the health bound
// is the action's (WarlockTap::HealthAllows)
inline constexpr auto TapRow = spec::Rows(spec::Recover("life tap", ManaTier::Medium));

// Affliction: Dark Pact after the tap, the pet's mana when the tap may not (KC.33)
inline constexpr auto DarkPactRow = spec::Rows(spec::Recover("dark pact", ManaTier::Medium));

// Rotation: a soul shard made when a cast was refused for lack of one (the handout, for a bot granted the Reagent
// upkeep); the bags are the non-combat upkeep's (KC.35)
inline constexpr auto ShardRows = spec::Rows(spec::Recover("create soul shard", spec::Resource::Reagent));

// Rotation, at its head: Howl of Terror as soon as a melee player stands on the bot (class matchups VM5)
inline constexpr auto DuelRows = spec::Rows(spec::Spender("howl of terror").When(spec::FearableOnMe(Style::Melee)));

// Move, at its head: a neighbour of the target is held before the fight begins (awareness-5 AX7d2, AX7d3)
inline constexpr auto HoldFirstRows = spec::Rows(spec::ReachHold(), spec::HoldFirst("banish on cc"));

// The hold: Banish, then Fear on the hold's target
inline constexpr auto CcRows = spec::Rows(spec::Control("banish on cc"), spec::Control("fear on cc"));

// Life Tap while the glyph's buff is missing
inline constexpr auto GlyphTapRow =
    spec::Rows(spec::Renewal("life tap", Subject::Self).When(spec::Has("glyph of life tap")));

// Shadow Ward on a shadow spell cast at the bot (KC.25, KC.32), for every warlock
inline constexpr auto WardRow = spec::Rows(spec::Renewal("shadow ward", Subject::Self).When(spec::CastAtMe()));

// Option "tank": Searing Pain for threat
inline constexpr auto TankRows = spec::Rows(spec::Builder("searing pain").Option("tank"));

// Option "aoe": Immolation Aura on a pack around the bot (Metamorphosis only)
inline constexpr auto ImmolationAuraRow = spec::Rows(spec::Aoe("immolation aura", spec::Centre::Self, 3).Option("aoe"));

// Option "aoe": the other spells on a pack, Seed of Corruption (an attacker without it, then the target), then Rain of
// Fire, which follows Seed by this order (KC.39; the base ends its channel, CF.81)
inline constexpr auto AoeRows =
    spec::Rows(spec::Aoe("shadowfury", spec::Centre::Ground, 3).Option("aoe"),
               spec::Aoe("shadowflame", spec::Centre::Self, 3).Option("aoe"),
               spec::Aoe("seed of corruption on attacker", spec::Centre::Target, 3).Option("aoe"),
               spec::Aoe("seed of corruption", spec::Centre::Target, 3).Option("aoe"),
               spec::Aoe("rain of fire", spec::Centre::Ground, 3).Option("aoe"));

// One curse by context, every spec the same, after the target's own damage over time (KC.36): a curse set by hand
// (each under its own strategy, one at a time), else against players (class matchups VM7, VM8) Exhaustion on a melee
// player that comes for the bot, kept while it stands, and Tongues on who lives by casts, else in a group the Curse of
// the Elements, else the Curse of Agony. One family (KC.21): only the first row that holds can be due; Elements and
// Weakness count anyone's, so with another warlock's or a covering debuff (spell_group) on the target the turn passes
// to the next curse
inline constexpr auto CurseFamily =
    spec::Rows(spec::Renewal("curse of doom", Subject::TargetMine).Option("curse of doom"),
               spec::Renewal("curse of exhaustion", Subject::TargetMine).Option("curse of exhaustion"),
               spec::Renewal("curse of tongues", Subject::TargetMine).Option("curse of tongues"),
               spec::Renewal("curse of weakness", Subject::Target).Option("curse of weakness"),
               spec::Renewal("curse of exhaustion", Subject::TargetMine).When(spec::TargetToSnare()),
               spec::Renewal("curse of exhaustion", Subject::TargetMine)
                   .When(spec::TargetHas("curse of exhaustion", spec::Mine), spec::TargetStyle(Style::Melee)),
               spec::Renewal("curse of tongues", Subject::TargetMine).When(spec::TargetCasts()),
               spec::Renewal("curse of the elements", Subject::Target).When(spec::Grouped()),
               spec::Renewal("curse of agony", Subject::TargetMine));

// The Curse of Agony on an attacker without it, after the target's own (KC.37)
inline constexpr auto AgonyOnAttackerRow =
    spec::Rows(spec::Renewal("curse of agony on attacker", Subject::Attacker).Effect("curse of agony"));

// Filler: the wand below every spell, then melee
inline constexpr auto FillerRows =
    spec::Rows(spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): Death Coil on the nearest chaser in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("death coil").Instead("fleeing in reach"));
}  // namespace warlock

#endif
