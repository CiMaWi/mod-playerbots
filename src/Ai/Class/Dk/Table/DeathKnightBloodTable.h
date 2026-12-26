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

// The Blood death knight's combat (combat-foundation CFK8, class combat KC20c-3), one table at every level: rows in
// band order; a spell not learned yet stands unknown and the next row plays. The file name carries the class: headers
// are included by bare name

namespace deathknight
{
inline constexpr auto BloodRows = spec::Rows(
    // Survive: Vampiric Blood (1 minute) before Icebound Fortitude (2 minutes); Death Strike heals only with a disease
    // of the bot's on the target, and at medium health its row lets it win a death rune
    spec::Defensive("vampiric blood", HealthTier::Low).When(spec::Lacks("icebound fortitude")),
    spec::Defensive("vampiric blood", HealthTier::Critical), SurviveHeadRows,
    spec::Defensive("rune tap", HealthTier::Low), spec::Defensive("mark of blood", HealthTier::Medium),
    spec::Defensive("death strike", HealthTier::Medium).AtOnce().When(spec::TargetHas("frost fever", spec::Mine)),
    // Interrupt: Dark Command and the old chain behind it, then the interrupt
    spec::Taunt("dark command"), spec::Taunt("death grip"), spec::Taunt("icy touch"), InterruptRows,
    // Move: Frost Presence, before level 57 Blood Presence
    spec::Form("frost presence"), spec::Form("blood presence").Requires(spec::NotKnows("frost presence")),
    // Flight (awareness AS12b): the class's freeing tool, the closing tools, the race's freeing tools, the hinders
    FreeRows, CloseRows, race::RaceRows, FleeHinderRows,
    // Rotation: first the answer to a cast at the bot
    ShellRow, AoeHeadRows, DiseaseRows, EmpowerRow, BloodTapRow, PestilenceAoeRow, race::RaceCooldownRows,
    // a ghoul for its damage in a hard fight, until the tank knows Death Pact and saves it for that (KC.256)
    spec::Cooldown("raise dead", spec::CooldownUse::Damage).Requires(spec::NotKnows("death pact")),
    // the runic power Arcane Torrent: the mana and energy forms share its name and keep the racials strategy
    // (CF.218)
    spec::Cooldown("arcane torrent", spec::CooldownUse::Damage), spec::Cooldown("hysteria", spec::CooldownUse::Damage),
    // Army of the Dead only alone: its channel roots the tank and its ghouls taunt what a group's tank holds (KC.256)
    spec::Cooldown("army of the dead", spec::CooldownUse::Damage).When(spec::Solo()), BloodBoilAoeRow,
    // Rune Strike whenever it can be cast: only after a dodge or parry
    spec::Spender("rune strike"), HornRows,
    // Heart Strike (Blood Strike where it is not known) before Death Strike: a death rune gives two of its strikes for
    // one pair, and Death Strike takes the frost and unholy runes (KC.253)
    spec::Builder("heart strike"), spec::Builder("blood strike"),
    spec::Builder("death strike").When(spec::Trigger("no decay soon")),
    // 20 runic power stay for Rune Strike, Mind Freeze or Icebound Fortitude
    spec::Cooldown("dancing rune weapon", spec::CooldownUse::Damage),
    spec::Spender("death coil").When(spec::PowerAtLeast(60)),
    // a spare Icy Touch only from two frost runes, so that Death Strike finds its pair
    spec::Builder("icy touch").When(spec::Trigger("frost pair ready")),
    spec::Builder("plague strike").When(spec::Trigger("unholy pair ready")), spec::Builder("horn of winter"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table BloodTable{"blood", spec::Role::Tank, STRATEGY_TYPE_TANK | STRATEGY_TYPE_MELEE, BloodRows};
}  // namespace deathknight

#endif
