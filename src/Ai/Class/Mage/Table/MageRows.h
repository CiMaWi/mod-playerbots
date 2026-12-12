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

// Survive: Ice Block at critical health, the wards against a spell aimed at the bot, Mana Shield at low health,
// Invisibility on threat
inline constexpr auto SurviveRows =
    spec::Rows(spec::Defensive("ice block", HealthTier::Critical),
               spec::Defensive("fire ward", HealthTier::Critical).Instead("fire ward"),
               spec::Defensive("frost ward", HealthTier::Critical).Instead("frost ward"),
               spec::Defensive("mana shield", HealthTier::Low),
               spec::Defensive("invisibility", HealthTier::Low).Instead("medium threat"));

// Dispel, option "cure": Remove Curse on the bot, then on the party
inline constexpr auto CureRows =
    spec::Rows(spec::Dispel("remove curse", DispelOn::Self, DispelType::Curse).Option("cure"),
               spec::Dispel("remove curse on party", DispelOn::Party, DispelType::Curse).Option("cure"));

// Dispel: Spellsteal a magic buff off the enemy
inline constexpr auto StealRow = spec::Rows(spec::Dispel("spellsteal", DispelOn::Enemy, DispelType::Magic));

// Interrupt: Counterspell on an enemy healer's cast
inline constexpr auto InterruptRow =
    spec::Rows(spec::Interrupt("counterspell on enemy healer", spec::Who::EnemyHealer));

// Move: Frost Nova as an enemy closes in, unless the bot walks in under "firestarter"
inline constexpr auto NovaRow =
    spec::Rows(spec::MoveTool("frost nova", spec::Purpose::Escape).When(spec::Trigger("no firestarter strategy")));

// Move: Blink away in the dead zone, above the role's flee on the same trigger (INTERFACE 15.14)
inline constexpr auto BlinkRow = spec::Rows(spec::MoveTool("blink back", spec::Purpose::Escape)
                                                .Instead("enemy too close for spell")
                                                .When(spec::Trigger("no firestarter strategy")));

// Rotation, at its head after the pet rows: a mana gem at high mana missing, the best gem held first (each action
// is useful only with its gem in the bags), then Evocation at low mana
inline constexpr auto ManaRows =
    spec::Rows(spec::Recover("use mana sapphire", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana emerald", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana ruby", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana citrine", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana jade", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("use mana agate", ManaTier::High).Requires(spec::Knows("conjure mana gem")),
               spec::Recover("evocation", ManaTier::Low));

// Option "cc": Polymorph on a crowd-control target
inline constexpr auto CcRow = spec::Rows(spec::Control("polymorph").Instead("polymorph").Option("cc"));

// Option "aoe": a Blizzard channel stopped once the pack is gone
inline constexpr auto ChannelRow =
    spec::Rows(spec::Spender("cancel channel").When(spec::Trigger("blizzard channel check")).Option("aoe"));

// Option "aoe": Blizzard on a pack inside the bot's own Flamestrike, then Flamestrike and Blizzard on a pack
inline constexpr auto AoeRows =
    spec::Rows(spec::Aoe("blizzard", spec::Centre::Ground, 3).When(spec::Trigger("flamestrike nearby")).Option("aoe"),
               spec::Aoe("flamestrike", spec::Centre::Ground, 3).Option("aoe"),
               spec::Aoe("blizzard", spec::Centre::Ground, 3).Option("aoe"));

// Options "bdps" and "bmana": the armor while none of the mage's armors is up (the old triggers' reading)
inline constexpr auto ArmorRows =
    spec::Rows(spec::Renewal("molten armor", Subject::Self).Instead("molten armor").Option("bdps"),
               spec::Renewal("mage armor", Subject::Self).Instead("mage armor").Option("bmana"));

// The Fire tab's rows, which both of its tables play (fire, frostfire: the same old nodes)

// Option "firestarter": the walk into melee while Blast Wave is ready and a pack is near (INTERFACE 15.8)
inline constexpr spec::ExtraRoles Firestarter =
    spec::Also(spec::OptionRole(spec::Role::Melee, "firestarter", "blast wave off cd and medium aoe"));

// Move, between Frost Nova and Blink: Dragon's Breath in the dead zone, Blast Wave as an enemy closes in
inline constexpr auto FireMoveRows =
    spec::Rows(spec::MoveTool("dragon's breath", spec::Purpose::Escape).Instead("enemy too close for spell"),
               spec::MoveTool("blast wave", spec::Purpose::Escape));

// Option "aoe": Flamestrike on a Firestarter proc, then Dragon's Breath and Blast Wave on a pack around the bot
inline constexpr auto FireAoeRows = spec::Rows(spec::Proc("flamestrike", "firestarter").Option("aoe"),
                                               spec::Aoe("dragon's breath", spec::Centre::Self, 3).Option("aoe"),
                                               spec::Aoe("blast wave", spec::Centre::Self, 3).Option("aoe"));

// Pyroblast on a Hot Streak
inline constexpr auto HotStreakRow = spec::Rows(spec::Proc("pyroblast", "hot streak"));

// Option "aoe": Living Bomb on an attacker without it
inline constexpr auto BombAttackersRow = spec::Rows(
    spec::Renewal("living bomb on attackers", Subject::Target).Instead("living bomb on attackers").Option("aoe"));

// Scorch while the target lacks the bot's Improved Scorch (or a debuff that replaces it), then the bot's Living Bomb
inline constexpr auto FireDebuffRows =
    spec::Rows(spec::Renewal("scorch", Subject::TargetMine).Instead("improved scorch"),
               spec::Renewal("living bomb", Subject::TargetMine).Instead("living bomb"));

// Filler: the wand below every spell, then melee
inline constexpr auto FillerRows =
    spec::Rows(spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

// Flight (awareness AS12b, AS.28): Frost Nova and Blink away while a chaser is in strike reach; Blink also breaks a
// root or stun on the bot
inline constexpr auto FleeMoveRows =
    spec::Rows(spec::MoveTool("frost nova", spec::Purpose::Escape).Instead("fleeing in reach"),
               spec::MoveTool("blink back", spec::Purpose::Escape).Instead("fleeing in reach"),
               spec::MoveTool("blink back", spec::Purpose::Free));
}  // namespace mage

#endif
