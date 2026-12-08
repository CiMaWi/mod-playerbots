/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TALENTERARULES_H
#define _PLAYERBOT_TALENTERARULES_H

#include <cstdint>

// Global progression GP45: which premade link a bot follows under the server's level cap, and what its login does when
// the cap was raised since its build was made. Game-free, so the talent-link selftest runs the server's rules.
namespace TalentEraRules
{
// The lasting per-bot mark (an event of the random bot manager that never expires): the cap the bot's build follows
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

enum class EraStep : std::uint8_t
{
    None,   // nothing: not a random bot, or the cap is not above the mark
    Stamp,  // record the cap, keep the talents (a bot with no mark: made before GP45, or new and created next)
    Reset,  // one free reset of both talent groups to the cap's links, then record the cap
};

// A login. A cap at or below the mark changes nothing (a tier is never lowered on a populated instance); a player's
// character (an alt, an addclass bot) is never touched.
constexpr EraStep EraStepOf(bool randomBot, std::uint32_t stamp, std::uint32_t cap)
{
    if (!randomBot)
        return EraStep::None;
    if (!stamp)
        return EraStep::Stamp;
    return stamp < cap ? EraStep::Reset : EraStep::None;
}
}  // namespace TalentEraRules

#endif
