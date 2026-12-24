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

// Survive and Dispel: at low health Feign Death hands the enemy to the pet; at critical health it ends the fight, so it
// stands above Deterrence, the other answer at low health. All three ask for an attacker, since Feign Death takes it
// off without healing (KC.77, KC.84). On threat Feign Death sheds it. Then Tranquilizing Shot on enrage or magic buff
inline constexpr auto DefenceRows =
    spec::Rows(spec::Defensive("feign death", spec::HealthTier::Low).When(spec::Trigger("has pet"), spec::Attackers(1)),
               spec::Defensive("feign death", spec::HealthTier::Critical).When(spec::Attackers(1)),
               spec::Defensive("deterrence", spec::HealthTier::Low).When(spec::Attackers(1)), spec::Shed("feign death"),
               // against players the pet frees a rooted or slowed member (PvP survival VR17)
               spec::Dispel("master's call on party", DispelOn::Party, DispelType::Magic)
                   .Instead("master's call on party"),
               spec::Dispel("tranquilizing shot", DispelOn::Enemy, DispelType::Enrage),
               spec::Dispel("tranquilizing shot", DispelOn::Enemy, DispelType::Magic));

// Move: Disengage and Wing Clip in the dead zone, above the role's flee on the same trigger. Wing Clip only while a
// creature attacks the hunter and it is hurt (KC.78): the hard fights, which the kiting rule steps out of
// Before them the pet frees the hunter from roots and snares (PvP survival VR17)
inline constexpr auto EscapeRows =
    spec::Rows(spec::MoveTool("master's call", spec::Purpose::Free)
                   .Frees(spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare)),
               spec::MoveTool("disengage", spec::Purpose::Escape),
               spec::MoveTool("wing clip", spec::Purpose::Escape).When(spec::Attackers(1), spec::HealthBelow(65)));

// The pet's row, a heal right above every hunter table's Rotation: Mend Pet below the medium line (KC.19; the low line
// it had too lies under it); feeding, reviving and the pet's spells stay with the non-combat "pet" list
inline constexpr auto PetRows = spec::Rows(spec::Heal("mend pet", spec::HealthTier::Medium, spec::HealScope::Pet));

// The head of every hunter table's Rotation: a pet that is not out is called in the fight too (KC.76)
inline constexpr auto CallPetRows = spec::Rows(spec::Pet("call pet", spec::PetUse::Summon));

// Above everything but the pet's call and the racials: Kill Shot, the strongest shot, while the target's health is
// critical (KC.80)
inline constexpr auto KillShotRows =
    spec::Rows(spec::Spender("kill shot").When(spec::Trigger("target critical health")));

// Rotation, after Kill Shot: Auto Shot takes no global cooldown and runs beside every other shot, so it starts with the
// fight and anew at every change of target. As the filler alone it waited for a moment without any shot due, which a
// hunter with mana never has
inline constexpr auto AutoShotRow = spec::Rows(spec::Spender("auto shot"));

// Against a player whose side has a healer: Aimed Shot, whose wound halves its heals, before the other shots
inline constexpr auto WeakenRow = spec::Rows(spec::Spender("aimed shot").When(spec::TargetToWeaken()));

// Against players, above the rest but the wound (class matchups VM7): Concussive Shot on a melee player that comes for
// the bot
inline constexpr auto SnareRows = spec::Rows(spec::Spender("concussive shot on enemy").When(spec::TargetToSnare()));

// The stings against players, above Serpent Sting, which yields to it: Viper Sting on a healer with mana (VM8);
// no Renewal, whose family would keep the turn while Viper Sting cools
inline constexpr auto DrainRows = spec::Rows(
    spec::Spender("viper sting on enemy").When(spec::TargetToDrain(), spec::TargetLacks("viper sting", spec::Mine)));

// In arenas against two healers and more, after Kill Shot and Auto Shot: Viper Sting on any of them in reach. Such a match
// lasts for minutes and mana decides it (arena-teams VA9: +5.8 ± 4.0 points of wins)
inline constexpr auto LongMatchRow =
    spec::Rows(spec::Spender("viper sting on enemy healer").When(spec::HealerToDrain()));

// Ammunition, the mark, Rapid Fire and the aspects; Survival's Explosive Shot follows them
inline constexpr auto UpkeepRows = spec::Rows(
    // the ammunition the shots spend, equipped in the fight on a cast refused for it (CF.57, CF.78)
    spec::Recover("equip upgrades packet action", spec::Resource::Ammo).When(spec::Trigger("no ammo")),
    spec::Renewal("hunter's mark", Subject::TargetMine), spec::Cooldown("rapid fire", spec::CooldownUse::Damage),
    // Readiness once Rapid Fire cools and its effect is over, so that it is ready for the next hard fight (KC.81)
    spec::Cooldown("readiness", spec::CooldownUse::Reset)
        .When(spec::Trigger("rapid fire on cd"), spec::Lacks("rapid fire")),
    // one aspect family (KC.21): the hand-set "bspeed" and "rnature" first, the mana aspect under half the low-mana
    // line and held under 60 % once up, then the factory's "bdps" (INTERFACE 15.4, 15.25)
    spec::Renewal("aspect of the pack", Subject::Self).Option("bspeed"),
    spec::Renewal("aspect of the cheetah", Subject::Self).When(spec::Lacks("aspect of the pack")).Option("bspeed"),
    spec::Renewal("aspect of the wild", Subject::Self).Option("rnature"),
    spec::Renewal("aspect of the viper", Subject::Self).When(spec::PowerBelow(7)),
    spec::Renewal("aspect of the viper", Subject::Self).When(spec::PowerBelow(60), spec::Has("aspect of the viper")),
    spec::Renewal("aspect of the dragonhawk", Subject::Self).Option("bdps"),
    spec::Renewal("aspect of the hawk", Subject::Self).Option("bdps"),
    spec::Renewal("aspect of the monkey", Subject::Self).Option("bdps"));

// Misdirection, the options' rows at their old places, Explosive Trap for two or more enemies around the hunter (one
// enemy gets Immolation Trap, lower in each table; KC.79), the melee answers, the snares last
inline constexpr auto UtilityRows =
    spec::Rows(spec::Redirect("misdirection on main tank"), spec::Control("scare beast on cc"),
               spec::Control("freezing trap on cc"), spec::Aoe("volley", spec::Centre::Ground, 3).Option("aoe"),
               spec::Aoe("explosive trap", spec::Centre::Self, 2).Option("aoe"),
               spec::Spender("mongoose bite").When(spec::Trigger("enemy within melee")),
               spec::Spender("raptor strike").When(spec::Trigger("enemy within melee")),
               spec::Aoe("multi-shot", spec::Centre::Target, 2).Option("aoe"),
               spec::Control("concussive shot", spec::ControlUse::Relieve));

// Flight (awareness AS12b, AS.28): Concussive Shot, then Wing Clip, on the nearest chaser in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("concussive shot").Instead("fleeing in reach"),
                                                  spec::Control("wing clip").Instead("fleeing in reach"));
}  // namespace hunter

#endif
