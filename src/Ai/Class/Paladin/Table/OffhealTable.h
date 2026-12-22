/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_OFFHEALTABLE_H
#define PLAYERBOTS_OFFHEALTABLE_H

#include "PaladinRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// "offheal" (combat-foundation CFK7, INTERFACE 15.8): a Retribution paladin who also heals the party, set by hand; one
// table at every level. Melee, with the healer's reach node as second role; rows in band order, in the old list's
// order; a spell not learned yet stands unknown and the next row plays

namespace paladin
{
inline constexpr auto OffhealRows = spec::Rows(
    // Survive: the generic rows, then the bot's own Holy Light at low health
    SurviveRows, spec::Defensive("holy light", HealthTier::Low),
    // Dispel, Interrupt
    CureRows, FreedomRows, InterruptRows,
    // Flight (awareness AS12b): the move tools and the racials
    FleeMoveRows, race::RaceRows,
    // Heal: Hand of Protection and Lay on Hands, then Holy Shock and Holy Light; Flash of Light at medium and near
    // full health, Holy Light standing in for it
    ProtectRows, spec::Heal("holy shock on party", HealthTier::Critical),
    spec::Heal("holy light on party", HealthTier::Critical), spec::Heal("holy light on party", HealthTier::Low),
    spec::Heal("flash of light on party", HealthTier::Medium), spec::Heal("holy light on party", HealthTier::Medium),
    spec::Heal("flash of light on party", HealthTier::AlmostFull),
    spec::Heal("holy light on party", HealthTier::AlmostFull),
    // Flight (awareness AS12b): the hinders
    FleeHinderRows,
    // Rotation: Beacon of Light on the main tank, the low-mana seal swap and Divine Plea, the cooldowns
    SnareRows, spec::Renewal("beacon of light on main tank", Subject::Party).Instead("beacon of light on main tank"),
    ThreatRows, WisdomSwapRows, spec::Recover("divine plea", spec::ManaTier::Low),
    spec::Aoe("divine storm", spec::Centre::Self, 3), spec::Aoe("consecration", spec::Centre::Self, 3),
    race::RaceCooldownRows, spec::Cooldown("avenging wrath", spec::CooldownUse::Damage), CcRows,
    spec::Proc("exorcism", "the art of war", spec::Subject::Target), PleaRows, SealRows, AuraRows,
    // its own Retribution Aura (no option), Devotion standing in while that is not learned
    spec::Renewal("retribution aura", Subject::Self),
    spec::Renewal("devotion aura", Subject::Self).When(spec::Lacks("retribution aura")),
    // the old defaults; Judgement of Light stands in for Judgement of Wisdom
    spec::Spender("hammer of wrath"), spec::Spender("judgement of wisdom"), spec::Spender("judgement of light"),
    spec::Spender("crusader strike"), spec::Spender("divine storm"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table OffhealTable{"offheal", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                          OffhealRows, spec::Also(spec::SecondRole(spec::Role::Healer))};
}  // namespace paladin

#endif
