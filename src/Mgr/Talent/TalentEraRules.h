/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TALENTERARULES_H
#define _PLAYERBOT_TALENTERARULES_H

#include <cstdint>

// Global progression GP45: which premade link a bot follows under the server's level cap. Game-free, so the talent-link
// selftest runs the server's rule. When a talent group is reset is loadouts' rule (LoadoutRules::ResetOf, WLO2).
namespace TalentEraRules
{
// GP45's lasting per-bot mark, the cap the bot's build followed: read only once, as the cap stamp of a talent group
// that has no stamp of its own yet (LoadoutRules::Migrated)
constexpr char const* CapEvent = "talent_cap";

// The level whose link a bot of botLevel follows under cap: the first linked level at or above both (normally the cap
// itself), else the highest linked level below them; 0 when the spec has none. hasLink(level) for levels below
// maxLevel. The one place that picks a link: creation, level-up and the era reset learn only this link.
template <typename HasLink>
std::uint32_t LinkLevel(std::uint32_t cap, std::uint32_t botLevel, std::uint32_t maxLevel, HasLink const& hasLink)
{
    std::uint32_t const want = cap > botLevel ? cap : botLevel;
    for (std::uint32_t level = want; level < maxLevel; ++level)
        if (hasLink(level))
            return level;
    for (std::uint32_t level = want < maxLevel ? want : maxLevel; level-- > 1;)
        if (hasLink(level))
            return level;
    return 0;
}
}  // namespace TalentEraRules

#endif
