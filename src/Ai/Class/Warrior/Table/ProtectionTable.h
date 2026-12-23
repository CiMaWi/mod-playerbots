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
// `aoe` option's rows placed among the rotation. A row right after one with the same condition is its alternative

namespace warrior
{
inline constexpr auto ProtectionRows = spec::Rows(
    // Survive: Shield Wall from low health, before the critical tier's answers (WARRIOR-01)
    spec::Defensive("shield wall", spec::HealthTier::Low),
    // Last Stand waits while Shield Wall runs, but for the last seventh of the health (KC.242)
    spec::Defensive("last stand", spec::HealthTier::Critical).When(spec::Lacks("shield wall")),
    spec::Defensive("last stand", spec::HealthTier::Critical).When(spec::Has("shield wall"), spec::HealthBelow(15)),
    ShoutRows, BerserkerRageEnrage,
    // Interrupt: the taunts (Mocking Blow while Taunt cools, KC.245), then the interrupts; Heroic Throw stops a
    // player's cast by Gag Order's silence (GroupClaims::SilencesByTalent; without it the row stays silent) and leaves
    // Shield Bash for the next (class matchups VM10)
    spec::Taunt("taunt"), spec::Taunt("mocking blow"),
    spec::Taunt("heroic throw").When(spec::Trigger("heroic throw free")), spec::Taunt("shield slam"),
    spec::Interrupt("heroic throw").When(spec::TargetIsPlayer()), spec::Interrupt("shield bash"),
    spec::Interrupt("shield bash on enemy healer", spec::Who::EnemyHealer),
    // Move: the stance heads it, but for a Charge from the Battle Stance taken at rest (KC.247), then Heroic Throw and
    // Charge; walking is the role's node
    spec::Form("defensive stance").When(spec::Trigger("charge over")),
    spec::MoveTool("heroic throw", spec::Purpose::Close).When(spec::Trigger("heroic throw free")),
    spec::MoveTool("charge", spec::Purpose::Close),
    // Flight (awareness AS12b): the move tools, the class's and the race's freeing tools, the hinders
    BerserkerRage, race::RaceRows, EnragedRegeneration,
    // Rotation, at its head: Spell Reflection against a magic spell the target casts at the bot (KC.25)
    spec::Renewal("spell reflection", spec::Subject::Self).When(spec::CastAtMe()), FleeConcussionRow,
    // Rotation: what a tank keeps up, then Shield Slam and Revenge at their cost, Devastate as filler (KC.244)
    spec::Renewal("thunder clap", spec::Subject::Target), spec::Renewal("shield block", spec::Subject::Self),
    spec::Control("concussion blow", spec::ControlUse::Relieve), race::RaceCooldownRows,
    spec::Proc("shield slam", "sword and board", spec::Subject::Target),
    spec::Renewal("commanding shout", spec::Subject::Self),
    spec::Renewal("battle shout", spec::Subject::Self).When(spec::Lacks("commanding shout")),
    spec::Renewal("vigilance", spec::Subject::Party), ThunderClapAoe, ShockwaveOnSnareTarget, ShockwaveAoe,
    // alone nobody else holds threat (WARRIOR-18)
    spec::Aoe("challenging shout", spec::Centre::Self, 4).When(spec::Grouped()),
    spec::Recover("bloodrage", spec::Resource::Rage).When(spec::Trigger("bloodrage")), spec::Spender("shield slam"),
    spec::Spender("revenge").When(spec::Trigger("revenge")),
    spec::Spender("devastate").When(spec::Trigger("sunder armor")),
    spec::Spender("sunder armor").When(spec::Trigger("sunder armor")), DemoralizingShoutAoe,
    spec::Renewal("disarm", spec::Subject::Target), spec::Renewal("demoralizing shout", spec::Subject::Target),
    // Rend is a low tank's button (WARRIOR-17)
    spec::Renewal("rend", spec::Subject::TargetMine).Requires(spec::NotKnows("shield slam")),
    spec::Renewal("rend on attacker", spec::Subject::Attacker).Effect("rend").Requires(spec::NotKnows("shield slam")),
    // rage is held only for a button the warrior knows (KC.240): Shield Slam's 20 stays behind each filler
    spec::Spender("devastate").When(spec::PowerAtLeast(35)),
    spec::Spender("sunder armor")
        .When(spec::PowerAtLeast(35))
        .Requires(spec::Knows("shield slam"), spec::NotKnows("devastate")),
    spec::Spender("sunder armor").Requires(spec::NotKnows("shield slam")),
    spec::Spender("heroic strike").When(spec::PowerAtLeast(30)).Requires(spec::NotKnows("shield slam")),
    spec::Spender("heroic strike").When(spec::PowerAtLeast(60)).Requires(spec::Knows("shield slam")),
    CleaveAoe.When(spec::PowerAtLeast(40)).Requires(spec::Knows("shield slam")),
    CleaveAoe.Requires(spec::NotKnows("shield slam")),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table ProtectionTable{"prot", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE,
                                             ProtectionRows};
}  // namespace warrior

#endif
