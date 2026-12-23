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
// the spec tables' rows fall between its old numbers. The cast gate counts runes and runic power; what a row asks of
// the runes beside it is DeathKnightRuneRules.h's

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

// Move, of the two specs that deal damage: Blood Presence; while enemy players beat on the bot Frost Presence with its
// armor (PvP survival VR17)
inline constexpr auto PresenceRows = spec::Rows(spec::Form("frost presence").When(spec::Trigger("beset")),
                                                spec::Form("blood presence").When(spec::Trigger("not beset")));

// Interrupt (KC20b-2): Mind Freeze (melee reach, 10 s), then Strangulate (30 yards, 2 minutes), whose actions refuse
// while Mind Freeze can answer; each on the target's cast, then on an enemy healer's
inline constexpr auto InterruptRows =
    spec::Rows(spec::Interrupt("mind freeze"), spec::Interrupt("mind freeze on enemy healer", spec::Who::EnemyHealer),
               spec::Interrupt("strangulate"), spec::Interrupt("strangulate on enemy healer", spec::Who::EnemyHealer));

// Rotation, at its very head: Anti-Magic Shell on a magic cast at the bot that no interrupt stopped (KC.25)
inline constexpr auto ShellRow = spec::Rows(spec::Renewal("anti-magic shell", Subject::Self).When(spec::CastAtMe()));

// Rotation: Chains of Ice on an enemy on its way to a group member (KC.23); one that runs at the bot itself only saves
// it the way. Not for the tank, which answers with its taunts
inline constexpr auto ChainsReliefRow =
    spec::Rows(spec::Control("chains of ice", spec::ControlUse::Relieve).When(spec::Trigger("chaser of a member")));

// Rotation, at its head: Death and Decay on a pack; Pestilence while the glyph is up and a disease of the bot's is
// about to end
inline constexpr auto AoeHeadRows = spec::Rows(spec::Aoe("death and decay", spec::Centre::Ground, 3),
                                               spec::Builder("pestilence").When(spec::Trigger("pestilence glyph")));

// Empower Rune Weapon on a cast refused for runes while no rune comes back soon, in a hard fight (KC.256)
inline constexpr auto EmpowerRow =
    spec::Rows(spec::Recover("empower rune weapon", spec::Resource::Runes).When(spec::Trigger("no rune")));

// Blood Tap on a cast refused for runes while a blood rune has a while to cool (KC.252)
inline constexpr auto BloodTapRow =
    spec::Rows(spec::Recover("blood tap", spec::Resource::Runes).When(spec::Trigger("blood rune cooling")));

// Pestilence from the second enemy on, while one of them lacks a disease (KC.251); Blood Boil on a pack
inline constexpr auto PestilenceAoeRow =
    spec::Rows(spec::Aoe("pestilence", spec::Centre::Target, 2).When(spec::Trigger("diseases to spread")));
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

// Move (KC20b-2): the target brought back to the bot. Death Grip where it takes nothing from a tank, Chains of Ice on a
// target that gets away
inline constexpr auto CloseRows =
    spec::Rows(spec::MoveTool("death grip", spec::Purpose::Close).When(spec::Trigger("grip wanted")),
               spec::MoveTool("chains of ice on target", spec::Purpose::Close).When(spec::Trigger("target gets away")));

// Flight (awareness AS12b, AS.28): Chains of Ice on the nearest chaser in strike reach
inline constexpr auto FleeHinderRows = spec::Rows(spec::Control("chains of ice").Instead("fleeing in reach"));
}  // namespace deathknight

#endif
