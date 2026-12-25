/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTPLACEGATE_H
#define _PLAYERBOT_QUESTPLACEGATE_H

#include <cstdint>

class Player;

namespace Planner
{
class QuestIndex;
struct QuestPlace;
struct QuestRecord;

// Quest givers and enders that only a quest's state opens (questing-coverage, `giver_phase` and `giver_unfriendly`):
// one in another phase, or one hostile until the area's aura makes its faction friendly (a disguise). The core gives
// both by the `spell_area` rows of the place's area and zone, so the rows are read here too, and no list is kept. The
// reverse holds as well: one of the default phase is out of sight while a row puts the bot into another phase only
namespace PlaceGate
{
// World thread, in the gather, after the place's zone, area and hostileTo are set: a place outside the default phase or
// hostile to a side, which a row can open, becomes a gated one (QuestPlace::gatePhase, gateFaction); another stays as
// it is. `phaseMask` is the spawn's, `faction` the creature's faction (Faction.dbc), 0 for an object
void Mark(QuestPlace& place, std::uint32_t phaseMask, std::uint32_t faction);

// The bot's thread: whether the rows open a gated place for the bot with its quests as they are; true for a place
// without a gate, unless the rows put the bot into phases its spawn does not stand in
bool OpenFor(Player const* bot, QuestPlace const& place);

// The bot's thread: whether a giver of the quest that the bot's side can use is open for the bot; true when none is
// gated, and when the side can use none (the caller's rules decide that)
bool GiverOpen(Player const* bot, QuestIndex const& index, QuestRecord const& quest);
}  // namespace PlaceGate
}  // namespace Planner

#endif
