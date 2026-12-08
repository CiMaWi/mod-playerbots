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
// from an attacker (15.14). Desperate Prayer and Hymn of Hope stay, though Shadowform forbids them, as before (CF.20)

namespace priest
{
inline constexpr auto ShadowRows = spec::Rows(
    // Survive: Dispersion beside Desperate Prayer, which the old list held at the same relevance
    spec::Defensive("dispersion", HealthTier::Critical), SurviveRows,
    // Dispel
    CureRows,
    // Interrupt
    spec::Interrupt("silence"), spec::Interrupt("silence on enemy healer", spec::Who::EnemyHealer),
    // Move: the shield needs no step out of Shadowform, which the spell allows (15.4)
    spec::Form("shadowform"),
    // Rotation
    RotationRows, spec::Recover("dispersion", spec::ManaTier::Low), ManaRows,
    // option "shadow aoe"
    spec::Spender("cancel channel").When(spec::Trigger("mind sear channel check")).Option("shadow aoe"),
    spec::Aoe("mind sear", spec::Centre::Target, 3).Option("shadow aoe"),
    // option "shadow debuff"
    spec::Renewal("vampiric touch", spec::Subject::TargetMine).Option("shadow debuff"),
    spec::Renewal("devouring plague", spec::Subject::TargetMine).Option("shadow debuff"),
    spec::Renewal("shadow word: pain", spec::Subject::TargetMine).Option("shadow debuff"),
    // option "shadow aoe": the other attackers
    spec::Renewal("shadow word: pain on attacker", spec::Subject::Target)
        .Instead("shadow word: pain on attacker")
        .Option("shadow aoe"),
    spec::Renewal("vampiric touch on attacker", spec::Subject::Target)
        .Instead("vampiric touch on attacker")
        .Option("shadow aoe"),
    // Shadow Word: Death casts while moving; Smite only for a bot without Mind Flay, as the old fall-back chain had it
    spec::Spender("mind blast"), spec::Spender("mind flay"), spec::Spender("shadow word: death"),
    spec::Spender("smite").Requires(NotKnows("mind flay")),
    // Filler: the wand, then the staff or mace
    spec::Filler("shoot").Requires(spec::Wields(spec::Gear::Wand)), spec::Filler("melee"));

inline constexpr spec::Table ShadowTable{"shadow", spec::Role::Ranged, STRATEGY_TYPE_DPS | STRATEGY_TYPE_RANGED,
                                         ShadowRows};
}  // namespace priest

#endif
