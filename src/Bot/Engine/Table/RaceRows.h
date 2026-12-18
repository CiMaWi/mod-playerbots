/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RACEROWS_H
#define PLAYERBOTS_RACEROWS_H

#include "SpecTable.h"

// The racials a fleeing bot uses (awareness AS12b; AS.36, tentative): one shared list every class table takes once,
// between its move rows and its heal rows; a row of a racial the bot does not have stands as unknown. A get-free racial
// has its flight row (purpose Free, rule "fleeing held") and keeps its old rule as a second row. The "racials" strategy
// no longer holds these four (one owner per tool)

namespace race
{
inline constexpr auto RaceRows = spec::Rows(
    // Move: Escape Artist breaks a root or slow; Every Man for Himself a stun, fear, root or slow
    spec::MoveTool("escape artist", spec::Purpose::Free),
    spec::MoveTool("escape artist", spec::Purpose::Free).Instead("movement impaired"),
    spec::MoveTool("every man for himself", spec::Purpose::Free),
    spec::MoveTool("every man for himself", spec::Purpose::Free).Instead("loss of control"),
    // Heal: Gift of the Naaru and Lifeblood on the bot itself, by the defensive rule at the medium tier (CF.189)
    spec::Heal("gift of the naaru", spec::HealthTier::Medium, spec::HealScope::Self),
    spec::Heal("lifeblood", spec::HealthTier::Medium, spec::HealScope::Self));
}  // namespace race

#endif
