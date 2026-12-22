/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVEBOARD_H
#define _PLAYERBOT_OBJECTIVEBOARD_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "ObjectiveStateRules.h"
#include "ObjectiveTable.h"

class ChatHandler;
class PlayerbotAI;

// What a player in an outdoor PvP zone sees of it (outdoor-pvp-objectives WOP11; rules in ObjectiveStateRules.h). Once
// a second the world thread asks each script for the packet of a client that enters its zone and publishes the decoded
// states, immutable; any thread reads them. A bot reads its own zone's state only (See), and elsewhere its memory.
namespace ObjectiveBoard
{
// An area without a running script holds nothing
using Board = std::array<std::optional<Objectives::AreaState>, Objectives::AREA_COUNT>;

// World thread, every world update: a timer add between refreshes
void Update(std::uint32_t diff);
// Any thread; null before the first refresh
std::shared_ptr<Board const> Current();

// The bot's map thread: what the bot knows of the area. In the zone it is the zone's state now, which also enters the
// bot's memory; elsewhere what it remembers; empty: nothing
std::optional<Objectives::AreaState> See(PlayerbotAI* botAI, Objectives::Area area);

// A point as the client draws its bar inside the radius
struct Reading
{
    std::uint32_t bar{50};  // 0 all horde, 100 all alliance
    std::uint8_t owner{Objectives::SIDE_NEUTRAL};
};
// The bot's map thread, for a bot inside the point's radius only; takes the scripts' lock
std::optional<Reading> ReadPoint(Objectives::Area area, std::size_t point);

// `playerbots objectives` (read only)
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace ObjectiveBoard

#endif
