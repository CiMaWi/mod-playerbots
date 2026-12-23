/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEATHKNIGHTFROSTTABLE_H
#define PLAYERBOTS_DEATHKNIGHTFROSTTABLE_H

#include "DeathKnightRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Frost death knight's combat (combat-foundation CFK8, class combat KC20c-1), one table at every level: rows in
// band order; a spell not learned yet stands unknown and the next row plays. The file name carries the class: the
// mage's Frost table has its own

namespace deathknight
{
inline constexpr auto FrostRows = spec::Rows(
    // Survive: Death Strike heals only with a disease of the bot's on the target
    SurviveHeadRows, spec::Defensive("death strike", HealthTier::Low).When(spec::TargetHas("frost fever", spec::Mine)),
    // Interrupt
    InterruptRows,
    // Move: Blood Presence, against players who beat on the bot Frost Presence
    PresenceRows,
    // Flight (awareness AS12b): the class's freeing tool, the closing tools, the race's freeing tools, the hinders
    FreeRows, CloseRows, race::RaceRows, FleeHinderRows,
    // Rotation: first the answers to a cast at the bot and to a member's chaser
    ShellRow, ChainsReliefRow, AoeHeadRows, race::RaceCooldownRows,
    // a ghoul for its damage in a hard fight (KC.256)
    spec::Cooldown("raise dead", spec::CooldownUse::Damage),
    // the runic power Arcane Torrent: the mana and energy forms share its name and keep the racials strategy
    // (CF.218)
    spec::Cooldown("arcane torrent", spec::CooldownUse::Damage),
    spec::Cooldown("army of the dead", spec::CooldownUse::Damage),
    spec::Aoe("howling blast", spec::Centre::Target, 3).Option("frost aoe"), DiseaseRows, EmpowerRow, PestilenceAoeRow,
    BloodBoilAoeRow, HornRows,
    // the frost and unholy pair: Obliterate, before level 61 Death Strike (KC.250)
    spec::Builder("obliterate"), spec::Builder("death strike").Requires(spec::NotKnows("obliterate")),
    // Unbreakable Armor taps a blood rune first (its action's)
    spec::Cooldown("unbreakable armor", spec::CooldownUse::Damage),
    // a blood rune comes back as a death rune for the pair, so a death rune never pays for Blood Strike (KC.252)
    spec::Builder("blood strike").When(spec::Trigger("blood rune ready")),
    spec::Proc("howling blast", "freezing fog", spec::Subject::Target),
    // Death Coil spends runic power before Frost Strike is learned, and on a target out of melee reach
    spec::Spender("frost strike"), spec::Spender("death coil"),
    // what is left while the other half of the pair cools
    spec::Builder("icy touch").When(spec::Trigger("frost pair ready")),
    spec::Builder("plague strike").When(spec::Trigger("unholy pair ready")), spec::Builder("horn of winter"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table FrostTable{"frost", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE, FrostRows};
}  // namespace deathknight

#endif
