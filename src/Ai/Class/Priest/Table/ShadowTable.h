/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SHADOWTABLE_H
#define PLAYERBOTS_SHADOWTABLE_H

#include "PriestRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Shadow priest's combat (combat-foundation CFK4 b), one table at every level: rows in band order, the rotation
// in the old list's order; a spell not learned yet stands unknown and the next row plays. The ranged role backs away
// from an attacker (15.14). Hymn of Hope stays, though Shadowform forbids it, as before (CF.20); for Desperate Prayer
// the bot leaves the form against players (PvP survival VR18), else it stays as Hymn of Hope does.
// The damage rows hold the mana line before the form (KC.56, "damage mana"); in Shadowform they always spend. Before
// the form it heals as any priest (KC.60)

namespace priest
{
inline constexpr auto ShadowRows = spec::Rows(
    // Survive: Dispersion beside Desperate Prayer, which the old list held at the same relevance
    spec::Defensive("dispersion", HealthTier::Critical), SurviveRows,
    // Dispel
    CureRows, PurgeRows,
    // Interrupt
    spec::Interrupt("silence"), spec::Interrupt("silence on enemy healer", spec::Who::EnemyHealer),
    // Move: the shield needs no step out of Shadowform, which the spell allows (15.4)
    spec::Form("shadowform"), HoldFirstRows,
    // Flight (awareness AS12b): the move tools, the racials, the hinders
    race::RaceRows,
    // Heal before the form (KC.60): Shadowform forbids these spells, so each row waits for it to be off
    spec::Heal("flash heal on party", HealthTier::Low).When(spec::Lacks("shadowform")),
    spec::Heal("heal on party", HealthTier::Low).When(spec::Lacks("shadowform")),
    spec::Heal("lesser heal on party", HealthTier::Low).When(spec::Lacks("shadowform")),
    spec::Heal("renew on party", HealthTier::Medium).When(spec::Lacks("shadowform")), FleeHinderRows,
    // Rotation
    ShieldRows, DuelRows, race::RaceCooldownRows, RotationRows, spec::Recover("dispersion", spec::ManaTier::Low),
    ManaRows, InnerFireRows,
    // option "shadow aoe"
    spec::Aoe("mind sear", spec::Centre::Target, 3).When(spec::Trigger("damage mana")).Option("shadow aoe"),
    // option "shadow debuff"
    spec::Renewal("vampiric touch", spec::Subject::TargetMine)
        .When(spec::Trigger("damage mana"))
        .Option("shadow debuff"),
    spec::Renewal("devouring plague", spec::Subject::TargetMine)
        .When(spec::Trigger("damage mana"))
        .Option("shadow debuff"),
    spec::Renewal("shadow word: pain", spec::Subject::TargetMine)
        .When(spec::Trigger("damage mana"))
        .Option("shadow debuff"),
    // option "shadow aoe": the other attackers
    spec::Renewal("shadow word: pain on attacker", spec::Subject::Attacker)
        .Effect("shadow word: pain")
        .When(spec::Trigger("damage mana"))
        .Option("shadow aoe"),
    spec::Renewal("vampiric touch on attacker", spec::Subject::Attacker)
        .Effect("vampiric touch")
        .When(spec::Trigger("damage mana"))
        .Option("shadow aoe"),
    spec::Spender("mana burn on enemy").When(spec::TargetToDrain()),  // class matchups VM8
    // Below Shadowform Smite is above Mind Flay, which against players stays above it for its slow; in the form Smite
    // is out (INTERFACE 15.22). Shadow Word: Death casts while moving
    spec::Spender("mind blast").When(spec::Trigger("damage mana")),
    spec::Spender("mind flay").When(spec::Trigger("damage mana"), spec::TargetToSnare()),
    spec::Spender("smite").When(spec::Trigger("damage mana"), spec::Lacks("shadowform")),
    spec::Spender("mind flay").When(spec::Trigger("damage mana")),
    spec::Spender("shadow word: death").When(spec::Trigger("damage mana")),
    // Filler: the wand, then the staff or mace
    spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

inline constexpr spec::Table ShadowTable{"shadow", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                         ShadowRows};
}  // namespace priest

#endif
