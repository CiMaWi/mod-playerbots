/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ARMSTABLE_H
#define PLAYERBOTS_ARMSTABLE_H

#include "SpecTable.h"
#include "Strategy.h"
#include "WarriorRows.h"

// The Arms warrior's combat (combat-foundation CFK3), one table at every level: rows in band order, the `aoe` option's
// rows placed among the rotation. Rage is held only for a button the warrior knows (KC.240): a gate is the cost of the
// button held for plus the row's own, and stands once that button is known

namespace warrior
{
inline constexpr auto ArmsRows = spec::Rows(
    // Survive: Retaliation from medium health (its action asks for two melee attackers, WARRIOR-03), the shout against
    // a pack (KC.243), the Enrage for Enraged Regeneration (KC.242)
    spec::Defensive("retaliation", spec::HealthTier::Medium), ShoutRows, BerserkerRageEnrage,
    // Interrupt (KC.239): Shield Bash works in Battle Stance, so with a shield on no swap is paid for; else Pummel
    // after a swap into Berserker Stance (its action asks whether the rage survives), and the Form row takes the stance
    // back
    spec::Interrupt("shield bash").Requires(spec::Wields(spec::Gear::Shield)),
    spec::Interrupt("pummel swap").When(spec::Trigger("not beset")),
    spec::Interrupt("pummel swap on enemy healer", spec::Who::EnemyHealer).When(spec::Trigger("not beset")),
    // Move: the stance heads it, Defensive Stance while enemy players beat on the bot (PvP survival VR17), then Charge;
    // walking is the role's node
    spec::Form("defensive stance").When(spec::Trigger("beset")),
    spec::Form("battle stance").When(spec::Trigger("not beset")), spec::MoveTool("charge", spec::Purpose::Close),
    // Flight (awareness AS12b): the move tools, the class's and the race's freeing tools, the hinders
    BerserkerRage, race::RaceRows, EnragedRegeneration, FleeHamstringRow,
    // Rotation, at its head: Shattering Throw at an enemy that is immune, no dispel of magic (KC.246)
    spec::Spender("shattering throw").When(spec::Trigger("shattering throw trigger")),
    spec::Spender("victory rush").When(spec::Trigger("victory rush")),
    spec::Renewal("battle shout", spec::Subject::Self), spec::Renewal("rend", spec::Subject::TargetMine),
    spec::Renewal("rend on attacker", spec::Subject::Attacker).Effect("rend"), SweepingStrikesAoe, BladestormAoe,
    ThunderClapAoe,
    // Execute works below a fifth of the target's health, or on Sudden Death
    spec::Spender("execute").When(spec::TargetHealthBelow(20)),
    spec::Proc("execute", "sudden death", spec::Subject::Target),
    spec::Spender("overpower").When(spec::Trigger("overpower")),
    // due when it is ready, not when its debuff ends (KC.241)
    spec::Spender("mortal strike"),
    // Bloodrage on a cast refused for rage, above its health bound (CF.78)
    spec::Recover("bloodrage", spec::Resource::Rage).When(spec::Trigger("bloodrage")), race::RaceCooldownRows,
    DemoralizingShoutAoe,
    // Mortal Strike's 30 stays behind Slam's 15; before it Slam leaves one cheap button
    spec::Spender("slam").When(spec::PowerAtLeast(45)).Requires(spec::Knows("mortal strike")),
    spec::Spender("slam").When(spec::PowerAtLeast(25)).Requires(spec::NotKnows("mortal strike")),
    spec::Spender("heroic strike").When(spec::PowerAtLeast(30)).Requires(spec::NotKnows("slam")),
    spec::Spender("heroic strike").When(spec::PowerAtLeast(60)).Requires(spec::Knows("slam")),
    // the snare of an enemy that runs or goes for a group member, answered with Hamstring alone (WARRIOR-08, CF.20)
    spec::Control("hamstring", spec::ControlUse::Relieve),
    CleaveAoe.When(spec::PowerAtLeast(50)).Requires(spec::Knows("mortal strike")),
    CleaveAoe.Requires(spec::NotKnows("mortal strike")),
    // on one enemy only for a long fight (KC.246)
    spec::Spender("bladestorm").When(spec::Trigger("long target life")),
    spec::Spender("sunder armor").When(spec::Trigger("long target life")),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table ArmsTable{"arms", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE, ArmsRows};
}  // namespace warrior

#endif
