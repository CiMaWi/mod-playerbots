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
// While enemy players beat on the cat it fights as a bear (PvP survival VR17): its armor and health, Frenzied
// Regeneration, Bash and a short rotation
inline constexpr spec::Row CatAsBearRegenerationRow =
    spec::Defensive("frenzied regeneration", HealthTier::Medium).When(spec::Has("dire bear form"));
inline constexpr auto CatAsBearBashRows =
    spec::Rows(spec::Interrupt("bash").When(spec::Has("dire bear form")),
               spec::Interrupt("bash on enemy healer", spec::Who::EnemyHealer).When(spec::Has("dire bear form")));
inline constexpr auto CatAsBearRows =
    spec::Rows(spec::Spender("mangle (bear)").When(spec::Has("dire bear form")),
               spec::Renewal("demoralizing roar", Subject::Target).When(spec::Has("dire bear form")),
               spec::Spender("maul").When(spec::Has("dire bear form"), spec::PowerAtLeast(30)));

inline constexpr auto CatRows = spec::Rows(
    // Survive: Survival Instincts at low health, Barkskin at medium; Cower on threat
    InstinctsRows, BarkskinRow, CatAsBearRegenerationRow, spec::Shed("cower"),
    // Dispel, solo: Remove Curse, Abolish Poison on the bot
    FeralCureRows,
    // Interrupt, as a bear
    CatAsBearBashRows,
    // Move, at its head: Cat Form (against players who beat on it Dire Bear Form), then Prowl toward the current target
    spec::Form("dire bear form").When(spec::Trigger("beset")),
    spec::Form("cat form").When(spec::Trigger("not beset")),
    spec::Form("cat form").Requires(spec::NotKnows("dire bear form")),
    spec::Form("prowl").When(spec::Trigger("enemy out of melee"), spec::Trigger("not beset")),
    // Cat Form taken again against a root or snare, low on energy (KC.222), before a move tool that a root wastes
    CatReshiftRow,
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
    // Heal: the instant Healing Touch after a finisher (Predatory Strikes), in a group too: it costs the form for a
    // moment
    spec::Heal("healing touch on party", HealthTier::Medium).When(spec::Has("predator's swiftness")),
    // Heal, solo: Regrowth on the bot at low health, Healing Touch before it
    SoloSelfHealRows,
    // Heal (option "offheal"): Regrowth, then Healing Touch at critical health, Healing Touch at low, Rejuvenation at
    // medium
    spec::Heal("regrowth on party", HealthTier::Critical).Option("offheal"),
    spec::Heal("healing touch on party", HealthTier::Critical).Option("offheal"),
    spec::Heal("healing touch on party", HealthTier::Low).Option("offheal"),
    spec::Heal("rejuvenation on party", HealthTier::Medium).Option("offheal"),
    // Rotation, at its head, solo: the hold
    SoloCcRows,
    // Innervate on a healer low on mana, Rebirth, Berserk (option "boost"), Tiger's Fury low on energy
    spec::Cooldown("innervate on healer", spec::CooldownUse::Recover).When(spec::Trigger("healer low mana")),
    RebirthRow, race::RaceCooldownRows, BerserkRow,
    spec::Cooldown("tiger's fury", spec::CooldownUse::Recover).When(spec::PowerBelow(30)),
    // Ferocious Bite with the points held on a target that dies before the next point (KC.216, the base's rule with the
    // cat's builders), above Savage Roar: a dying target takes the bite, no Roar and no Rip
    spec::Spender("ferocious bite").When(spec::Trigger("target dies before next point")),
    // Savage Roar from one point (KC.217: a Roar at 0 points is refused; a low-point Roar is valid)
    spec::Renewal("savage roar", Subject::Self).When(spec::Combo(1)),
    // Swipe on three enemies (option "aoe"), Shred on Clearcasting from behind (the core refuses it from the front)
    spec::Aoe("swipe (cat)", spec::Centre::Self, 3).Option("aoe"),
    spec::Proc("shred", "clearcasting", spec::Subject::Target).When(spec::Trigger("behind target")),
    // Innervate low on mana (option "offheal")
    spec::Recover("innervate", spec::ManaTier::Low).Option("offheal"),
    // the finishers at five combo points: Rip, Maim; Ferocious Bite when it is time
    spec::Spender("rip").When(spec::Combo(5)), spec::Spender("maim").When(spec::Combo(5)),
    spec::Spender("ferocious bite").When(spec::Trigger("ferocious bite time")),
    CatAsBearRows,
    // Mangle and Rake on the target
    spec::Renewal("mangle (cat)", Subject::Target).When(spec::Lacks("prowl")),
    spec::Renewal("rake", Subject::TargetMine).When(spec::Lacks("prowl")),
    // the builders at their cost, held at five combo points by their rule (CF.78; KC.217: no energy pooled for
    // nothing): Shred from behind, Mangle, Claw until Mangle is known
    spec::Builder("shred").When(spec::Trigger("behind target")), spec::Builder("mangle (cat)"),
    spec::Builder("claw").Requires(spec::NotKnows("mangle (cat)")),
    // Faerie Fire (Feral) kept on the target, not prowled
    spec::Renewal("faerie fire (feral)", Subject::Target).When(spec::Lacks("prowl")),
    // Filler
    FillerRow);

inline constexpr spec::Table CatTable{
    "cat", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE, CatRows,
    spec::Also(spec::OptionRole(spec::Role::Healer, "offheal", "party member to heal out of spell range"))};
}  // namespace druid

#endif
