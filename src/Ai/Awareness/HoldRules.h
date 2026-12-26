/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HOLDRULES_H
#define _PLAYERBOT_HOLDRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "ControlRules.h"
#include "PictureRules.h"
#include "TakeRules.h"
#include "WorthRules.h"

// AX7c: which of a bot's spells may hold a neighbour through the fight with its target. Part of no umbrella header:
// JudgeTarget reads only what comes out (AwarenessRules::HoldSet)
namespace HoldRules
{
struct Tool
{
    std::uint32_t spell = 0;
    bool ready = false;        // known, off its cooldown, paid for, castable as the bot stands now
    std::int32_t holdMs = 0;   // below 0: without an end
    std::uint32_t castMs = 0;  // the bot's own cast time
    std::uint32_t cooldownMs = 0;
    bool stealthOnly = false;
    bool roots = false;  // it only roots: a creature that casts fights on
};

// AX.12: a hold counts when it outlasts the bot's usual fight, or can be cast again within it: no cooldown, no stealth,
// and long enough that the bot renews its own hold (ControlRules::OwnControlBlocks). A usual fight counts as at least
// FIGHT_SECONDS_FIRST, so a bot of short fights does not count Cyclone, Gouge or Blind
inline bool Lasts(Tool const& tool, float fightSeconds)
{
    float const usual = std::max(fightSeconds, AwarenessRules::FIGHT_SECONDS_FIRST);
    if (tool.holdMs < 0 || static_cast<float>(tool.holdMs) > usual * 1000.0f)
        return true;
    return !tool.cooldownMs && !tool.stealthOnly && !ControlRules::OwnControlBlocks(0, tool.holdMs, tool.castMs, false);
}

// Whether the tool holds this unit through the fight; that it lands on it is the engine's question
// (Awareness::HoldsFor)
inline bool Fits(Tool const& tool, AwarenessRules::Seen const& unit, float fightSeconds)
{
    return tool.ready && unit.type == AwarenessRules::UnitType::Creature && !(tool.roots && unit.casts) &&
           Lasts(tool, fightSeconds);
}

// The joiner `slot` can be held by `spell`; `brings`: who answers its own call and its formation when it is
inline void Add(AwarenessRules::HoldSet& holds, std::int16_t slot, std::uint32_t spell,
                AwarenessRules::UnitList const& brings)
{
    if (holds.count >= holds.list.size())
        return;
    AwarenessRules::Hold& hold = holds.list[holds.count++];
    hold = AwarenessRules::Hold{slot, spell, 0, brings.formation};
    for (std::uint8_t i = 0; i < brings.size; ++i)
        if (brings.refs[i] >= 0)
            hold.brings |= AwarenessRules::UnitBit(static_cast<std::size_t>(brings.refs[i]));
}
}  // namespace HoldRules

#endif
