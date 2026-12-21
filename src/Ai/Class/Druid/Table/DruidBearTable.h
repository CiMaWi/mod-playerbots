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
    // on an enemy out of melee (option "feral charge")
    spec::Form("dire bear form"), spec::Form("bear form").Requires(spec::NotKnows("dire bear form")), DashRows,
    spec::MoveTool("feral charge - bear", spec::Purpose::Close).Option("feral charge"),
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    race::RaceRows,
    // Heal, solo: Regrowth on the bot at low health, Healing Touch before it
    SoloSelfHealRows,
    // Rotation, at its head: the hold while solo; Berserk (option "boost")
    SoloCcRows, race::RaceCooldownRows, BerserkRow,
    // Challenging Roar on four enemies, Mangle while Berserk lasts, Demoralizing Roar on three, Swipe on two
    spec::Aoe("challenging roar", spec::Centre::Self, 4), spec::Proc("mangle (bear)", "berserk", spec::Subject::Target),
    spec::Aoe("demoralizing roar", spec::Centre::Self, 3), spec::Aoe("swipe (bear)", spec::Centre::Self, 2),
    // Mangle, Faerie Fire (Feral), Lacerate and its Maul, Demoralizing Roar on the target
    spec::Renewal("mangle (bear)", Subject::Target).Instead("mangle (bear)"),
    spec::Renewal("faerie fire (feral)", Subject::Target).Instead("faerie fire (feral)"),
    spec::Renewal("lacerate", Subject::TargetMine).Stacks(5),
    spec::Spender("maul").When(spec::Trigger("lacerate")),
    spec::Renewal("demoralizing roar", Subject::Target)
        .When(spec::TargetLacks("curse of weakness", spec::Any), spec::TargetLacks("demoralizing shout", spec::Any),
              spec::TargetLacks("vindication", spec::Any)),
    // the old defaults: Maul, Enrage
    spec::Spender("maul"), spec::Cooldown("enrage", spec::CooldownUse::Recover),
    // Filler
    FillerRow);

inline constexpr spec::Table BearTable{"bear", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE, BearRows};
}  // namespace druid

#endif
