/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEATHKNIGHTROWS_H
#define PLAYERBOTS_DEATHKNIGHTROWS_H

#include "RaceRows.h"
#include "SpecTable.h"

// Death knight row groups (combat-foundation INTERFACE §9): the old generic list, which every spec played, cut where
// the spec tables' rows fall between its old numbers. Rune conditions are the old triggers until runes are atoms
// (INTERFACE 15.5); the bot's runic power gates its spenders in the action itself

namespace deathknight
{
using spec::HealthTier;
using spec::Subject;

// Survive, at its head (KC20b-1): Icebound Fortitude at low health, but not on top of Vampiric Blood above critical
// health; then a ghoul raised only to feed Death Pact (a summon used as a defensive, INTERFACE 15.6), so only with the
// spell and its 40 runic power at hand, and Death Pact itself
inline constexpr auto SurviveHeadRows =
    spec::Rows(spec::Defensive("icebound fortitude", HealthTier::Low).When(spec::Lacks("vampiric blood")),
               spec::Defensive("icebound fortitude", HealthTier::Critical),
               spec::Defensive("raise dead", HealthTier::Critical)
                   .When(spec::PowerAtLeast(40))
                   .Requires(spec::Knows("death pact")),
               spec::Defensive("death pact", HealthTier::Critical));

// Survive: Anti-Magic Shell at low health
inline constexpr auto ShellRow = spec::Rows(spec::Defensive("anti-magic shell", HealthTier::Low));

// Interrupt: Mind Freeze on a cast
inline constexpr auto InterruptRows = spec::Rows(spec::Interrupt("mind freeze"));

// Rotation, at its head: Death and Decay on a pack; Pestilence while the glyph is up and a disease of the bot's is
// about to end
inline constexpr auto AoeHeadRows =
    spec::Rows(spec::Aoe("death and decay", spec::Centre::Ground, 3),
               spec::Renewal("pestilence", Subject::TargetMine).Instead("pestilence glyph"));

// Empower Rune Weapon on a cast refused for runes while all six runes are cooling
inline constexpr auto EmpowerRow =
    spec::Rows(spec::Recover("empower rune weapon", spec::Resource::Runes).When(spec::Trigger("no rune")));

// Pestilence and Blood Boil on a pack, each at its own old number
inline constexpr auto PestilenceAoeRow = spec::Rows(spec::Aoe("pestilence", spec::Centre::Target, 3));
inline constexpr auto BloodBoilAoeRow = spec::Rows(spec::Aoe("blood boil", spec::Centre::Self, 3));

// Horn of Winter while it is not up
inline constexpr auto HornRows = spec::Rows(spec::Renewal("horn of winter", Subject::Self));

// The diseases on the target while the bot's own is missing or in the renewal lead (INTERFACE 15.29); the three
// specs play these rows
inline constexpr auto DiseaseRows =
    spec::Rows(spec::Renewal("icy touch", Subject::TargetMine).Effect("frost fever"),
               spec::Renewal("plague strike", Subject::TargetMine).Effect("blood plague"));

// Move: Lichborne frees the bot from a charm, fear or sleep (CF.192)
inline constexpr auto FreeRows =
    spec::Rows(spec::MoveTool("lichborne", spec::Purpose::Free)
                   .Frees(spec::MechanicMask(spec::Mechanic::Charm, spec::Mechanic::Fear, spec::Mechanic::Sleep)));

// Flight (awareness AS12b, AS.28): Chains of Ice on the nearest chaser in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("chains of ice").Instead("fleeing in reach"));
}  // namespace deathknight

#endif
