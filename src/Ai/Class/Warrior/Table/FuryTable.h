/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FURYTABLE_H
#define PLAYERBOTS_FURYTABLE_H

#include "SpecTable.h"
#include "Strategy.h"
#include "WarriorRows.h"

// The Fury warrior's combat (combat-foundation CF7), one table at every level: rows in band order, the rotation in
// the old list's order at level 80. Whirlwind decides the stance: before it a Fury warrior has no Berserker kit and
// fights from Battle Stance with the Arms rows it played until now (WARRIOR-13). A row whose spell wants a stance
// stands only on its side of Whirlwind, so no cast fails on the stance (WARRIOR-05), but for Charge: its Battle Stance
// is taken at rest at every level (KC.247)

namespace warrior
{
using spec::Knows;
using spec::NotKnows;

inline constexpr auto FuryRows = spec::Rows(
    // Survive: before Whirlwind, Retaliation from medium health (its action asks for two melee attackers,
    // WARRIOR-03); at every level the shout against a pack (KC.243) and the Enrage for Enraged Regeneration (KC.242)
    spec::Defensive("retaliation", spec::HealthTier::Medium).Requires(NotKnows("whirlwind")), ShoutRows,
    BerserkerRageEnrage,
    // Interrupt: before Whirlwind the stance is Battle Stance, where Shield Bash works with a shield on (KC.239)
    spec::Interrupt("shield bash").Requires(spec::Wields(spec::Gear::Shield), NotKnows("whirlwind")),
    spec::Interrupt("pummel"), spec::Interrupt("pummel on enemy healer", spec::Who::EnemyHealer),
    // Move: the stance heads it (a form comes before the approach, CF.41), then Charge from Battle Stance, taken at
    // rest (KC.247), and Intercept from Berserker Stance; walking is the role's node. Defensive Stance while enemy
    // players beat on the bot (PvP survival VR17)
    spec::Form("defensive stance").When(spec::Trigger("beset")),
    spec::Form("battle stance").When(spec::Trigger("not beset")).Requires(NotKnows("whirlwind")),
    spec::Form("berserker stance")
        .When(spec::Trigger("charge over"), spec::Trigger("not beset"))
        .Requires(Knows("whirlwind")),
    spec::MoveTool("charge", spec::Purpose::Close),
    spec::MoveTool("intercept", spec::Purpose::Close).Requires(Knows("whirlwind")),
    // Flight (awareness AS12b): the move tools, the class's freeing tools (Heroic Fury a root, CF.192) and the race's,
    // the hinders
    BerserkerRage, spec::MoveTool("heroic fury", spec::Purpose::Free).Frees(spec::MechanicMask(spec::Mechanic::Root)),
    race::RaceRows, EnragedRegeneration, FleeHamstringRow,
    // Rotation
    spec::Spender("victory rush").When(spec::Trigger("victory rush")),
    // the old trigger also skips the shout when a stronger attack power buff is on the bot
    spec::Renewal("battle shout", spec::Subject::Self),
    // due when it is ready, not when its buff ends (KC.241)
    spec::Spender("bloodthirst"), spec::Spender("whirlwind"), spec::Spender("slam").When(spec::Trigger("instant slam")),
    // before Whirlwind: the Arms rows
    spec::Renewal("rend", spec::Subject::TargetMine).Requires(NotKnows("whirlwind")),
    // the Arms list's Rend on the other attackers, which Fury played below Whirlwind (CF.19)
    spec::Renewal("rend on attacker", spec::Subject::Attacker).Effect("rend").Requires(NotKnows("whirlwind")),
    spec::Spender("overpower").When(spec::Trigger("overpower")).Requires(NotKnows("whirlwind")),
    spec::Aoe("thunder clap", spec::Centre::Self, 2).Option("aoe").Requires(NotKnows("whirlwind")),
    spec::Aoe("demoralizing shout without life time check", spec::Centre::Self, 2).Option("aoe"),
    spec::Aoe("cleave", spec::Centre::Target, 2).Option("aoe"),
    spec::Recover("bloodrage", spec::Resource::Rage).When(spec::Trigger("bloodrage")), race::RaceCooldownRows,
    spec::Cooldown("death wish", spec::CooldownUse::Damage), spec::Cooldown("recklessness", spec::CooldownUse::Damage),
    // above Sunder Armor (WARRIOR-10); Execute works below a fifth of the target's health
    spec::Spender("execute").When(spec::TargetHealthBelow(20)),
    // before Whirlwind, the Arms list's snare of an enemy that runs or goes for a group member, answered with
    // Hamstring alone (WARRIOR-08, CF.20)
    spec::Control("hamstring", spec::ControlUse::Relieve).Requires(NotKnows("whirlwind")),
    // only for a long fight (KC.246)
    spec::Spender("sunder armor").When(spec::Trigger("long target life")),
    // rage is held only for a button the warrior knows (KC.240)
    spec::Spender("heroic strike").When(spec::PowerAtLeast(30)).Requires(NotKnows("whirlwind")),
    spec::Spender("heroic strike").When(spec::PowerAtLeast(40)).Requires(Knows("whirlwind")),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table FuryTable{"fury", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE, FuryRows};
}  // namespace warrior

#endif
