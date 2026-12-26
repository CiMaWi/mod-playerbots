/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MAGEROWS_H
#define PLAYERBOTS_MAGEROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Mage row groups (combat-foundation INTERFACE §9): the old generic list, which every spec played, with the options
// every tab carries (cure, cc, aoe, bdps, bmana), cut where the spec tables' rows fall between its old numbers

namespace mage
{
using spec::DispelOn;
using spec::DispelType;
using spec::HealthTier;
using spec::ManaTier;
using spec::Subject;

// Survive (KC.45, KC.54): Ice Block at critical health while the core allows it (Hypothermia refuses it), Mana Shield
// at low health while none is up, at any mana (a dry mage trades mana it cannot cast with for health; the power gate
// still refuses a shield it cannot pay; against players the last of it is kept for Ice Block, PvP survival VR18),
// Invisibility on threat
inline constexpr auto SurviveRows = spec::Rows(
    spec::Defensive("ice block", HealthTier::Critical).When(spec::Lacks("hypothermia")),
    spec::Defensive("drop mana shield", HealthTier::Low).AtOnce().Instead("mana for ice block"),
    spec::Defensive("mana shield", HealthTier::Low).When(spec::Lacks("mana shield")), spec::Shed("invisibility"));

// Rotation, at its head: the wards against a spell of their school the target casts at the bot (KC.25)
inline constexpr auto WardRows = spec::Rows(spec::Renewal("fire ward", Subject::Self).When(spec::CastAtMe()),
                                            spec::Renewal("frost ward", Subject::Self).When(spec::CastAtMe()));

// Dispel, option "cure": Remove Curse on the party, the bot itself among it (CF.278)
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("remove curse on party", DispelOn::Party, DispelType::Curse).Option("cure"));

// Dispel: Spellsteal a magic buff off the enemy
inline constexpr auto StealRow = spec::Rows(spec::Dispel("spellsteal", DispelOn::Enemy, DispelType::Magic));

// Interrupt (KC.46): Counterspell on the bot's own target first (the healer pick excludes it), then on an enemy
// healer's cast
inline constexpr auto InterruptRows = spec::Rows(
    spec::Interrupt("counterspell"), spec::Interrupt("counterspell on enemy healer", spec::Who::EnemyHealer));

// The escape rows (Frost Nova, Cone of Cold, Blink, Dragon's Breath, Blast Wave) answer a creature on the bot (KC.44):
// a target in the dead zone that fights the tank is not the mage's to flee, so each row also needs an attacker on the
// bot

// Move, at its head: a neighbour of the target is held before the fight begins (awareness-5 AX7d2), so above every row
// that could begin it
inline constexpr auto HoldFirstRows = spec::Rows(spec::ReachHold(), spec::HoldFirst("polymorph"));

// Move: Frost Nova as an enemy closes in, unless the bot walks in under "firestarter"
inline constexpr auto NovaRow = spec::Rows(spec::MoveTool("frost nova", spec::Purpose::Escape)
                                               .When(spec::Trigger("no firestarter strategy"), spec::Attackers(1)));

// Move, after Frost Nova (KC.43): while the target is held, frozen or rooted, no escape row is due, so the role's flee
// steps away from a creature frozen in melee reach; once it is free and on the bot again, Cone of Cold slows it
inline constexpr auto ConeRow =
    spec::Rows(spec::MoveTool("cone of cold", spec::Purpose::Escape)
                   .When(spec::Trigger("no firestarter strategy"), spec::TargetUnheld(), spec::Attackers(1)));

// Move: Blink away in the dead zone from a target that is not held, above the role's flee on the same trigger
// (INTERFACE 15.14, KC.43)
inline constexpr auto BlinkRow =
    spec::Rows(spec::MoveTool("blink back", spec::Purpose::Escape)
                   .When(spec::Trigger("no firestarter strategy"), spec::TargetUnheld(), spec::Attackers(1)));

// Rotation, at its head after the pet rows: a mana gem at high mana missing, the best gem held first (each action
// is useful only with its gem in the bags), then Evocation at low mana whenever it is ready (KC.54): its channel's
// interrupt flags (Spell.dbc 12051, 0x7c0c) hold the pushback flag without take-damage, so a hit shortens the channel
// and only the bot's own move, cast or melee ends it
inline constexpr auto ManaRows =
    spec::Rows(spec::Recover("use mana sapphire", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana emerald", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana ruby", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana citrine", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana jade", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana agate", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("evocation", ManaTier::Medium));

// The hold: Polymorph on the hold's target
inline constexpr auto CcRow = spec::Rows(spec::Control("polymorph"));

// Rotation, after the hold: Slow on a melee player that comes for the bot (class matchups VM7)
inline constexpr auto SlowRow = spec::Rows(spec::Renewal("slow", Subject::Target).When(spec::TargetToSnare()));

// Option "aoe" (KC.49, KC.55): Arcane Explosion on a pack around the bot with an attacker on it, then Flamestrike
// and Blizzard on a pack; Blizzard only with no attacker on the bot (a pack on the bot is Arcane Explosion's, and a hit
// pushes the channel back; a pack the tank holds is the channel's and Flamestrike's from range, cheaper than Arcane
// Explosion's presses)
inline constexpr auto AoeRows =
    spec::Rows(spec::Aoe("arcane explosion", spec::Centre::Self, 3).When(spec::Attackers(1)).Option("aoe"),
               spec::Aoe("flamestrike", spec::Centre::Ground, 3).Option("aoe"),
               spec::Aoe("blizzard", spec::Centre::Ground, 3).When(spec::Unattacked()).Option("aoe"));

// Options "bdps" and "bmana": the armor family (KC.21); casting one replaces any other armor of the mage
inline constexpr auto ArmorRows = spec::Rows(spec::Renewal("molten armor", Subject::Self).Option("bdps"),
                                             spec::Renewal("mage armor", Subject::Self).Option("bmana"));

// The Fire tab's rows, which both of its tables play (fire, frostfire: the same old nodes)

// Option "firestarter": the walk into melee while Blast Wave is ready and a pack is near (INTERFACE 15.8)
inline constexpr spec::ExtraRoles Firestarter =
    spec::Also(spec::OptionRole(spec::Role::Melee, "firestarter", "blast wave off cd and medium aoe"));

// Move, between Frost Nova and Cone of Cold: Dragon's Breath in the dead zone, Blast Wave as an enemy closes in, both
// only at a target that is not held (KC.43)
inline constexpr auto FireMoveRows =
    spec::Rows(spec::MoveTool("dragon's breath", spec::Purpose::Escape).When(spec::TargetUnheld(), spec::Attackers(1)),
               spec::MoveTool("blast wave", spec::Purpose::Escape).When(spec::TargetUnheld(), spec::Attackers(1)));

// Option "aoe": Flamestrike on a Firestarter proc, then Dragon's Breath and Blast Wave on a pack around the bot
inline constexpr auto FireAoeRows =
    spec::Rows(spec::Proc("flamestrike", "firestarter", spec::Subject::Target).Option("aoe"),
               spec::Aoe("dragon's breath", spec::Centre::Self, 3).Option("aoe"),
               spec::Aoe("blast wave", spec::Centre::Self, 3).Option("aoe"));

// Pyroblast on a Hot Streak
inline constexpr auto HotStreakRow = spec::Rows(spec::Proc("pyroblast", "hot streak", spec::Subject::Target));

// Option "aoe": Living Bomb on an attacker without it
inline constexpr auto BombAttackersRow =
    spec::Rows(spec::Renewal("living bomb on attackers", Subject::Attacker).Option("aoe"));

// Scorch while the target lacks Improved Scorch, anyone's, and a crit debuff that covers it (spell_group, KC.21), only
// with the talent that leaves it (without it the row would be due for ever, above every nuke); then the bot's Living
// Bomb
inline constexpr auto FireDebuffRows = spec::Rows(
    spec::Renewal("scorch", Subject::Target).Effect("improved scorch").When(spec::Trigger("improved scorch talent")),
    spec::Renewal("living bomb", Subject::TargetMine));

// Filler: the wand below every spell, then melee
inline constexpr auto FillerRows =
    spec::Rows(spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): Frost Nova and Blink away while a chaser is in strike reach; Blink also frees the
// bot from a stun or root (CF.192)
inline constexpr auto FleeMoveRows =
    spec::Rows(spec::MoveTool("frost nova", spec::Purpose::Escape).Instead("fleeing in reach"),
               spec::MoveTool("blink back", spec::Purpose::Escape).Instead("fleeing in reach"),
               spec::MoveTool("blink back", spec::Purpose::Free)
                   .Frees(spec::MechanicMask(spec::Mechanic::Stun, spec::Mechanic::Root)));
}  // namespace mage

#endif
