/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEATHKNIGHTBLOODTABLE_H
#define PLAYERBOTS_DEATHKNIGHTBLOODTABLE_H

#include "DeathKnightRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Blood death knight's combat (combat-foundation CFK8), one table at every level: rows in band order, the rotation
// in the old list's order at level 80; a spell not learned yet stands unknown and the next row plays. The file name
// carries the class: headers are included by bare name

namespace deathknight
{
inline constexpr auto BloodRows = spec::Rows(
    // Survive: Vampiric Blood (1 minute) before Icebound Fortitude (2 minutes); Death Strike heals only with a disease
    // of the bot's on the target, and at medium health its row lets it win a death rune
    spec::Defensive("vampiric blood", HealthTier::Low), SurviveHeadRows, spec::Defensive("rune tap", HealthTier::Low),
    spec::Defensive("army of the dead", HealthTier::Low), spec::Defensive("mark of blood", HealthTier::Medium),
    spec::Defensive("death strike", HealthTier::Medium).When(spec::TargetHas("frost fever", spec::Mine)),
    // Interrupt: Dark Command and the old chain behind it, then the interrupt
    spec::Taunt("dark command"), spec::Taunt("death grip"), spec::Taunt("icy touch"), InterruptRows,
    // Move: Frost Presence
    spec::Form("frost presence"),
    // Flight (awareness AS12b): the class's freeing tool, the closing tools, the race's freeing tools, the hinders
    FreeRows, CloseRows, race::RaceRows, FleeHinderRows,
    // Rotation: first the answer to a cast at the bot
    ShellRow, AoeHeadRows, spec::Recover("blood tap", spec::Resource::Runes), DiseaseRows, EmpowerRow,
    spec::Builder("death strike").When(spec::Trigger("high unholy rune")), PestilenceAoeRow, race::RaceCooldownRows,
    // the runic power Arcane Torrent: the mana and energy forms share its name and keep the racials strategy
    // (CF.218)
    spec::Cooldown("arcane torrent", spec::CooldownUse::Damage), spec::Cooldown("hysteria", spec::CooldownUse::Damage),
    BloodBoilAoeRow,
    // Rune Strike whenever it can be cast: only after a dodge or parry
    spec::Spender("rune strike"), HornRows,
    // the old defaults; Blood Strike where Heart Strike is not known
    spec::Builder("icy touch"), spec::Builder("heart strike"), spec::Builder("blood strike"),
    spec::Cooldown("dancing rune weapon", spec::CooldownUse::Damage), spec::Spender("death coil"),
    spec::Builder("horn of winter"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table BloodTable{"blood", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE, BloodRows};
}  // namespace deathknight

#endif
