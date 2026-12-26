/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDBEARTABLE_H
#define PLAYERBOTS_DRUIDBEARTABLE_H

#include "DruidRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The bear druid's combat (combat-foundation CFK12), the Feral tab's table unless druid::PlaysCat holds; one table at
// every level: rows in band order, the rotation in the old list's order. Dire Bear Form heads the Move band, Bear Form
// until Dire Bear Form is learned; the form actions step out of another form through their prerequisites
// (druid::LeaveFormFor). Growl and Faerie Fire (Feral) answer a lost enemy (INTERFACE 15.12, 15.13)

namespace druid
{
inline constexpr auto BearRows = spec::Rows(
    // Survive: Survival Instincts at low health, Barkskin and Frenzied Regeneration at medium
    InstinctsRows, BarkskinRow, spec::Defensive("frenzied regeneration", HealthTier::Medium),
    // Dispel, solo: Remove Curse, Abolish Poison on the bot
    FeralCureRows,
    // Interrupt: Bash, Bash on an enemy healer; Growl, then Faerie Fire (Feral), on an enemy that left the bear
    spec::Interrupt("bash"), spec::Interrupt("bash on enemy healer", spec::Who::EnemyHealer), spec::Taunt("growl"),
    spec::Taunt("faerie fire (feral)"),
    // Move, at its head: Dire Bear Form, Bear Form while Dire Bear Form is not known; the flag dashes; Feral Charge
    // on an enemy out of melee (option "feral charge"); the form taken again against a root or snare, low on rage
    // (KC.222), before them
    spec::Form("dire bear form"), spec::Form("bear form").Requires(spec::NotKnows("dire bear form")), BearReshiftRows,
    HoldFirstRows, DashRows, spec::MoveTool("feral charge - bear", spec::Purpose::Close).Option("feral charge"),
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    race::RaceRows,
    // Heal, solo: Regrowth on the bot at low health, Healing Touch before it
    SoloSelfHealRows,
    // Rotation, at its head: the hold while solo; Berserk (option "boost")
    SoloCcRows, race::RaceCooldownRows, BerserkRow,
    // Challenging Roar on two lost enemies; Mangle (a spender, its cooldown leaves the area rows the gaps);
    // Demoralizing Roar on three, Swipe on two; Faerie Fire (Feral); Lacerate to five stacks; Demoralizing Roar on the
    // target (the core's AP-debuff group keeps it off a target a Curse of Weakness, Demoralizing Shout or Vindication
    // holds, KC.21)
    spec::Aoe("challenging roar", spec::Centre::Self, 2), spec::Spender("mangle (bear)"),
    spec::Aoe("demoralizing roar", spec::Centre::Self, 3), spec::Aoe("swipe (bear)", spec::Centre::Self, 2),
    spec::Spender("faerie fire (feral)"), spec::Renewal("lacerate", Subject::TargetMine).Stacks(5),
    spec::Renewal("demoralizing roar", Subject::Target),
    // Maul: the one rage spender before Mangle (Bear) is known, then only from 45 rage, so the rage stays for Mangle,
    // Lacerate and Swipe (KC.218); Enrage only below 20 rage (its armour cost)
    spec::Spender("maul").Requires(spec::NotKnows("mangle (bear)")), spec::Spender("maul").When(spec::PowerAtLeast(45)),
    spec::Cooldown("enrage", spec::CooldownUse::Recover).When(spec::PowerBelow(20)),
    // Filler
    FillerRow);

inline constexpr spec::Table BearTable{"bear", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE, BearRows};
}  // namespace druid

#endif
