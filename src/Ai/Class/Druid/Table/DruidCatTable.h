/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DRUIDCATTABLE_H
#define PLAYERBOTS_DRUIDCATTABLE_H

#include "DruidRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The cat druid's combat (combat-foundation CFK12), the Feral tab's table while druid::PlaysCat holds; one table at
// every level: rows in band order, the rotation in the old list's order. Cat Form, then Prowl, head the Move band; the
// openers are due only prowled (the Opener kind's gate, INTERFACE 15.3). Option "offheal" adds the party heals, which
// step out of the form through their actions' prerequisites (druid::LeaveFormFor) and back in by the Cat Form row, and
// the healer's walk to a patient out of range (INTERFACE 15.8)

namespace druid
{
inline constexpr auto CatRows = spec::Rows(
    // Survive: Survival Instincts and Barkskin at low health, Barkskin at almost full; Cower on threat
    InstinctsRows, BarkskinRow, spec::Defensive("cower", HealthTier::Low).Instead("medium threat"),
    // Dispel (option "cure")
    CureRows,
    // Move, at its head: Cat Form, then Prowl toward the engage target
    spec::Form("cat form"), spec::Form("prowl").Instead("prowl"),
    // the flag dashes; Feral Charge (option "feral charge") and Dash to close in
    DashRows, spec::MoveTool("feral charge - cat", spec::Purpose::Close).Option("feral charge"),
    spec::MoveTool("dash", spec::Purpose::Close),
    // the openers, prowled: Ravage, then Pounce, at full energy or while the combo points are not full
    spec::Opener("ravage").When(spec::PowerAtLeast(90)),
    spec::Opener("ravage").When(spec::Trigger("combo points not full")),
    spec::Opener("pounce").When(spec::PowerAtLeast(90)),
    spec::Opener("pounce").When(spec::Trigger("combo points not full")),
    // Flight (awareness AS12b): the move tools and the racials
    FleeDashRow, race::RaceRows,
    // Heal (option "offheal"): Regrowth, then Healing Touch at critical health, Healing Touch at low, Rejuvenation at
    // medium
    spec::Heal("regrowth on party", HealthTier::Critical).Option("offheal"),
    spec::Heal("healing touch on party", HealthTier::Critical).Option("offheal"),
    spec::Heal("healing touch on party", HealthTier::Low).Option("offheal"),
    spec::Heal("rejuvenation on party", HealthTier::Medium).Option("offheal"),
    // Rotation, at its head: crowd control while Predator's Swiftness lasts (option "cc"); Nature's Grasp
    CatCcRows, GraspRow,
    // Innervate on a healer low on mana, Rebirth, Berserk (option "boost"), Tiger's Fury low on energy, Savage Roar
    spec::Cooldown("innervate on healer").When(spec::Trigger("healer low mana")), RebirthRow, BerserkRow,
    spec::Cooldown("tiger's fury").When(spec::PowerBelow(30)), spec::Renewal("savage roar", Subject::Self),
    // Swipe on three enemies (option "aoe"), Shred on Clearcasting, Ferocious Bite to execute
    spec::Aoe("swipe (cat)", spec::Centre::Self, 3).Option("aoe"), spec::Proc("shred", "clearcasting"),
    spec::Spender("ferocious bite").When(spec::Trigger("ferocious bite execute")),
    // Innervate low on mana (option "offheal")
    spec::Recover("innervate", spec::ManaTier::Low).Option("offheal"),
    // the finishers at five combo points: Rip, Maim; Ferocious Bite when it is time
    spec::Spender("rip").When(spec::Combo(5)), spec::Spender("maim").When(spec::Combo(5)),
    spec::Spender("ferocious bite").When(spec::Trigger("ferocious bite time")),
    // Mangle and Rake on the target
    spec::Renewal("mangle (cat)", Subject::Target).Instead("mangle (cat)"),
    spec::Renewal("rake", Subject::TargetMine).Instead("rake"),
    // the builders: Shred, Mangle, Claw at full energy or while the combo points are not full
    spec::Builder("shred").When(spec::PowerAtLeast(90)),
    spec::Builder("shred").When(spec::Trigger("combo points not full")),
    spec::Builder("mangle (cat)").When(spec::PowerAtLeast(90)),
    spec::Builder("mangle (cat)").When(spec::Trigger("combo points not full and high energy")),
    spec::Builder("claw").When(spec::PowerAtLeast(90)),
    spec::Builder("claw").When(spec::Trigger("combo points not full and high energy")),
    spec::Renewal("faerie fire (feral)", Subject::Target).Instead("faerie fire (feral)"),
    // Filler
    FillerRow);

inline constexpr spec::Table CatTable{
    "cat", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE, CatRows,
    spec::Also(spec::OptionRole(spec::Role::Healer, "offheal", "party member to heal out of spell range"))};
}  // namespace druid

#endif
