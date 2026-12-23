/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEATHKNIGHTUNHOLYTABLE_H
#define PLAYERBOTS_DEATHKNIGHTUNHOLYTABLE_H

#include "DeathKnightRows.h"
#include "SpecTable.h"
#include "Strategy.h"

// The Unholy death knight's combat (combat-foundation CFK8, class combat KC20c-2), one table at every level: rows in
// band order; a spell not learned yet stands unknown and the next row plays. Death and Decay is for a pack (KC.257)

namespace deathknight
{
inline constexpr auto UnholyRows = spec::Rows(
    // Survive: Death Strike heals by each disease of the bot's on the target; no glyph renews both here, so the row
    // steps aside while one is missing and the disease rows play. Then Anti-Magic Zone, an unholy talent
    SurviveHeadRows,
    spec::Defensive("death strike", HealthTier::Low)
        .When(spec::TargetHas("frost fever", spec::Mine), spec::TargetHas("blood plague", spec::Mine)),
    spec::Defensive("anti-magic zone", HealthTier::Low),
    // Interrupt
    InterruptRows,
    // Move: Blood Presence, against players who beat on the bot Frost Presence
    PresenceRows,
    // Flight (awareness AS12b): the class's freeing tool, the closing tools, the race's freeing tools, the hinders
    FreeRows, CloseRows, race::RaceRows, FleeHinderRows,
    // Rotation: the answers to a cast at the bot and to a member's chaser
    ShellRow, ChainsReliefRow,
    // the ghoul raised when missing, its stance and spells set once per new ghoul (KC.19)
    spec::Pet("raise dead", spec::PetUse::Summon), spec::Pet("set pet stance", spec::PetUse::Order),
    spec::Pet("toggle pet spell", spec::PetUse::Order),
    // Rotation
    AoeHeadRows, race::RaceCooldownRows,
    // the runic power Arcane Torrent: the mana and energy forms share its name and keep the racials strategy
    // (CF.218)
    spec::Cooldown("arcane torrent", spec::CooldownUse::Damage),
    spec::Cooldown("army of the dead", spec::CooldownUse::Damage),
    spec::Cooldown("summon gargoyle", spec::CooldownUse::Damage), spec::Renewal("bone shield", Subject::Self),
    DiseaseRows, EmpowerRow, BloodTapRow, PestilenceAoeRow,
    // Blood Boil as the other tables have it, but it leaves its rune for Death and Decay too
    spec::Aoe("blood boil", spec::Centre::Self, 3).Option("unholy aoe").When(spec::Trigger("no decay soon")), HornRows,
    spec::Renewal("ghoul frenzy", Subject::Pet),
    // the rune spenders, held in a pack while Death and Decay is due (it needs one rune of each kind at once). Before
    // Scourge Strike's talent Death Strike takes the pair; a blood rune turns up often enough to keep Desolation up
    spec::Builder("scourge strike").When(spec::Trigger("no decay soon")),
    spec::Builder("death strike").When(spec::Trigger("no decay soon")).Requires(spec::NotKnows("scourge strike")),
    spec::Builder("blood strike").When(spec::Trigger("blood rune ready"), spec::Trigger("no decay soon")),
    // the Gargoyle's runic power is saved while it is about to be cast (KC.256)
    spec::Spender("death coil").When(spec::Trigger("no gargoyle due")),
    spec::Builder("icy touch").When(spec::Trigger("frost pair ready"), spec::Trigger("no decay soon")),
    spec::Builder("plague strike").When(spec::Trigger("unholy pair ready"), spec::Trigger("no decay soon")),
    spec::Builder("horn of winter"),
    // Filler
    spec::Filler("melee"));

inline constexpr spec::Table UnholyTable{"unholy", spec::Role::Melee, STRATEGY_TYPE_DPS | STRATEGY_TYPE_MELEE,
                                         UnholyRows};
}  // namespace deathknight

#endif
