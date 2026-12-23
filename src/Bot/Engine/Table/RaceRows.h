/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RACEROWS_H
#define PLAYERBOTS_RACEROWS_H

#include "SpecTable.h"

// The racials of every class table: one shared list each table takes once, between its move rows and its heal rows; a
// row of a racial the bot does not have stands as unknown. A freeing racial is one Free row with the mechanics it ends
// (CF.191, CF.192). The "racials" strategy no longer holds these five (one owner per tool). RaceCooldownRows is the
// second list, of the damage racials: a Cooldown row belongs to the Rotation band, so each table takes it there beside
// its own damage cooldowns (CF.218)

namespace race
{
inline constexpr auto RaceRows = spec::Rows(
    // Move: Escape Artist breaks a root or slow, Every Man for Himself every loss of control and slow (the core's
    // mask), Will of the Forsaken a fear, sleep or charm
    spec::MoveTool("escape artist", spec::Purpose::Free)
        .Frees(spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare)),
    spec::MoveTool("every man for himself", spec::Purpose::Free).Frees(spec::LOSS_OF_CONTROL_AND_MOVEMENT),
    spec::MoveTool("will of the forsaken", spec::Purpose::Free)
        .Frees(spec::MechanicMask(spec::Mechanic::Fear, spec::Mechanic::Sleep, spec::Mechanic::Charm)),
    // The worn PvP trinket (VR5): in fights with players, after the race's own tool
    spec::MoveTool("pvp trinket", spec::Purpose::Free).Effect("pvp trinket").Frees(spec::LOSS_OF_CONTROL_AND_MOVEMENT),
    // Heal: Gift of the Naaru and Lifeblood on the bot itself, by the defensive rule at the medium tier (CF.189)
    spec::Heal("gift of the naaru", spec::HealthTier::Medium, spec::HealScope::Self),
    spec::Heal("lifeblood", spec::HealthTier::Medium, spec::HealScope::Self));

// Rotation: Blood Fury and Berserking, used by the big-cooldown rule with their own ids (use Damage)
inline constexpr auto RaceCooldownRows = spec::Rows(spec::Cooldown("blood fury", spec::CooldownUse::Damage),
                                                    spec::Cooldown("berserking", spec::CooldownUse::Damage));
}  // namespace race

#endif
