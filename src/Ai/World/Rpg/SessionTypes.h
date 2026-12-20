/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SESSIONTYPES_H
#define _PLAYERBOT_SESSIONTYPES_H

// A profession session's per-skill input (profession coverage WPC28), std only: the skill path's bot carries it
// (SkillPathTypes.h), the session's rules read it (SessionRules.h)

#include <cstdint>

namespace SessionRules
{
struct SkillState
{
    std::uint16_t skill{0};
    std::uint32_t value{0};
    std::uint32_t max{0};
    std::uint32_t reference{0};        // 0: none known
    float nodesAboveShare{0.0f};       // a gatherer's or fisher's: the share of the zone's nodes asking above the skill
    bool crafter{false};               // a crafter's (or cook's, first aider's): productLevelGap is read
    std::uint32_t productLevelGap{0};  // levels between the bot and its nearest product it can make; none: 99
};
}  // namespace SessionRules

#endif
