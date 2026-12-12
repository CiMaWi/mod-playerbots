/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_HUNTERROWS_H
#define PLAYERBOTS_HUNTERROWS_H

#include <string_view>

#include "RaceRows.h"
#include "SpecTable.h"

// Hunter row groups (combat-foundation INTERFACE §9): the old generic list, which every spec played, and its options,
// joined in place by the hunter tables

namespace hunter
{
using spec::DispelOn;
using spec::DispelType;
using spec::Subject;

// The flee of every hunter table answers the dead zone, too close for Auto Shot (INTERFACE 15.14)
inline constexpr std::string_view FleeTrigger = "enemy too close for auto shot";

// Option "trap weave": the walk into melee while Immolation Trap is ready (INTERFACE 15.25)
inline constexpr spec::ExtraRoles TrapWeave =
    spec::Also(spec::OptionRole(spec::Role::Melee, "trap weave", "immolation trap no cd"));

// Survive and Dispel: Deterrence at low health, Feign Death on threat, Tranquilizing Shot on an enrage or a magic buff
inline constexpr auto DefenceRows = spec::Rows(
    spec::Defensive("deterrence", spec::HealthTier::Low),
    spec::Defensive("feign death", spec::HealthTier::Low).Instead("medium threat"),
    spec::Dispel("tranquilizing shot", DispelOn::Enemy, DispelType::Magic).Instead("tranquilizing shot enrage"),
    spec::Dispel("tranquilizing shot", DispelOn::Enemy, DispelType::Magic));

// Move: Disengage in the dead zone, above the role's flee on the same trigger
inline constexpr auto EscapeRows =
    spec::Rows(spec::MoveTool("disengage", spec::Purpose::Escape).Instead("enemy too close for auto shot"));

// The pet's rows, at the head of every hunter table's Rotation: Mend Pet at medium and at low pet health (INTERFACE
// 15.6); calling, feeding and the pet's spells stay with the non-combat "pet" list
inline constexpr auto PetRows = spec::Rows(spec::Pet("mend pet").Instead("hunters pet medium health"),
                                           spec::Pet("mend pet").Instead("hunters pet low health"));

// The traps at an enemy in melee, ammunition, the mark, Rapid Fire and the mana aspect; Survival's Lock and Load rows
// follow them
inline constexpr auto UpkeepRows =
    spec::Rows(spec::Spender("explosive trap").When(spec::Trigger("enemy within melee")),
               spec::Spender("immolation trap").When(spec::Trigger("enemy within melee")),
               // the ammunition the shots spend, equipped in the fight (CF.57)
               spec::Recover("equip upgrades packet action").Instead("no ammo"),
               spec::Renewal("hunter's mark", Subject::TargetMine), spec::Cooldown("rapid fire").Instead("rapid fire"),
               spec::Cooldown("readiness").Instead("rapid fire"),
               spec::Renewal("aspect of the viper", Subject::Self).Instead("aspect of the viper"));

// Misdirection, the options' rows at their old places, the melee answers and the aspects, the snares last
inline constexpr auto UtilityRows = spec::Rows(
    spec::Cooldown("misdirection on main tank").Instead("low tank threat"),
    spec::Spender("cancel channel").When(spec::Trigger("volley channel check")).Option("aoe"),
    spec::Control("scare beast on cc").Instead("scare beast").Option("cc"),
    spec::Control("freezing trap on cc").Instead("freezing trap").Option("cc"),
    spec::Aoe("volley", spec::Centre::Ground, 3).Option("aoe"),
    spec::Spender("mongoose bite").When(spec::Trigger("enemy within melee")),
    spec::Spender("raptor strike").When(spec::Trigger("enemy within melee")),
    spec::Aoe("multi-shot", spec::Centre::Target, 2).Option("aoe"),
    spec::Control("wing clip").Instead("enemy within melee"),
    // one aspect switch group: the factory's "bdps", the hand-set "bspeed" and "rnature" (INTERFACE 15.4, 15.25)
    spec::Renewal("aspect of the dragonhawk", Subject::Self).Instead("aspect of the dragonhawk").Option("bdps"),
    spec::Renewal("aspect of the hawk", Subject::Self).Instead("aspect of the dragonhawk").Option("bdps"),
    spec::Renewal("aspect of the monkey", Subject::Self).Instead("aspect of the dragonhawk").Option("bdps"),
    spec::Renewal("aspect of the pack", Subject::Self).Instead("aspect of the pack").Option("bspeed"),
    spec::Renewal("aspect of the cheetah", Subject::Self).Instead("aspect of the pack").Option("bspeed"),
    spec::Renewal("aspect of the wild", Subject::Self).Option("rnature"),
    spec::Control("concussive shot").Instead("has aggro"),
    spec::Control("concussive shot").Instead("concussive shot on snare target"));

// Flight (awareness AS12b, AS.28): Concussive Shot, then Wing Clip, on the nearest chaser in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("concussive shot").Instead("fleeing in reach"),
                                                  spec::Control("wing clip").Instead("fleeing in reach"));
}  // namespace hunter

#endif
