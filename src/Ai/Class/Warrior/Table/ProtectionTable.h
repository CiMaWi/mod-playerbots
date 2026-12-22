/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PROTECTIONTABLE_H
#define PLAYERBOTS_PROTECTIONTABLE_H

#include "SpecTable.h"
#include "Strategy.h"
#include "WarriorRows.h"

// The Protection warrior's combat (combat-foundation CFK3), one table at every level: rows in band order, the
// rotation in the old list's order at level 80, the `aoe` option's rows placed among it. A row right after one with
// the same condition is its alternative

namespace warrior
{
inline constexpr auto ProtectionRows = spec::Rows(
    // Survive: Shield Wall from low health, before the critical tier's answers (WARRIOR-01)
    spec::Defensive("shield wall", spec::HealthTier::Low), spec::Defensive("last stand", spec::HealthTier::Critical),
    spec::Defensive("intimidating shout", spec::HealthTier::Critical),
    spec::Defensive("enraged regeneration", spec::HealthTier::Critical),
    spec::Defensive("spell reflection", spec::HealthTier::Critical).Instead("spell reflection"),
    // Interrupt: the taunts, then the interrupts
    spec::Taunt("taunt"), spec::Taunt("heroic throw"), spec::Taunt("shield slam"),
    spec::Taunt("heroic throw on snare target").Instead("taunt on snare target"),
    spec::Taunt("taunt on snare target").Instead("taunt on snare target"), spec::Interrupt("shield bash"),
    spec::Interrupt("shield bash on enemy healer", spec::Who::EnemyHealer),
    // Move: the stance heads it, then Heroic Throw and Charge; walking is the role's node
    spec::Form("defensive stance"), spec::MoveTool("heroic throw", spec::Purpose::Close),
    spec::MoveTool("charge", spec::Purpose::Close),
    // Flight (awareness AS12b): the move tools, the class's and the race's freeing tools, the hinders
    BerserkerRage, race::RaceRows, FleeConcussionRow,
    // Rotation; Thunder Clap's action is no debuff action: the old trigger keeps the rule
    spec::Renewal("thunder clap", spec::Subject::Target).Instead("thunder clap"),
    spec::Renewal("shield block", spec::Subject::Self), spec::Control("concussion blow").Instead("concussion blow"),
    race::RaceCooldownRows, spec::Spender("victory rush").When(spec::Trigger("victory rush")),
    spec::Proc("shield slam", "sword and board", spec::Subject::Target),
    spec::Renewal("commanding shout", spec::Subject::Self),
    spec::Renewal("battle shout", spec::Subject::Self).When(spec::Lacks("commanding shout")),
    spec::Renewal("vigilance", spec::Subject::Party).Instead("vigilance"), SweepingStrikesAoe, BladestormAoe,
    ThunderClapAoe, ShockwaveOnSnareTarget, ShockwaveAoe, spec::Aoe("challenging shout", spec::Centre::Self, 4),
    spec::Recover("bloodrage", spec::Resource::Rage).When(spec::Trigger("bloodrage")),
    spec::Spender("devastate").When(spec::Trigger("sunder armor")),
    spec::Spender("sunder armor").When(spec::Trigger("sunder armor")),
    spec::Spender("shield slam").When(spec::PowerAtLeast(40)), spec::Spender("revenge").When(spec::Trigger("revenge")),
    DemoralizingShoutAoe, spec::Renewal("disarm", spec::Subject::Target),
    spec::Spender("devastate").When(spec::PowerAtLeast(40)), spec::Spender("sunder armor").When(spec::PowerAtLeast(40)),
    spec::Spender("thunder clap").When(spec::PowerAtLeast(40)),
    spec::Spender("heroic strike").When(spec::PowerAtLeast(60)), CleaveAoe,
    spec::Renewal("rend", spec::Subject::TargetMine),
    spec::Renewal("rend on attacker", spec::Subject::Target).Instead("rend on attacker"),
    // the old default actions
    spec::Spender("devastate"), spec::Spender("sunder armor"), spec::Spender("revenge"),
    spec::Spender("demoralizing shout"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table ProtectionTable{"prot", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE,
                                             ProtectionRows};
}  // namespace warrior

#endif
