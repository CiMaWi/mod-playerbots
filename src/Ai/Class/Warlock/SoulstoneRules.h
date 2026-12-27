/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SOULSTONERULES_H
#define _PLAYERBOT_SOULSTONERULES_H

#include <cstddef>
#include <span>

// Dungeons WJ20a: whom a warlock's stone goes on in a dungeon party, without the core
// (tests/soulstone-rules-selftest.cpp)
namespace SoulstoneRules
{
struct Candidate
{
    bool healer = false;
    bool raiser = false;  // can raise others
    bool shaman = false;  // rises by itself, so it needs the stone least
};

constexpr int ITSELF = -1;

// The living members beside the warlock: the healer, else another who can raise, a shaman only where no other can;
// without one the warlock itself
constexpr int Pick(std::span<Candidate const> members)
{
    int pick = ITSELF;
    int best = 0;
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        Candidate const& member = members[i];
        if (!member.healer && !member.raiser)
            continue;
        int const rank = member.shaman ? 2 : member.healer ? 0 : 1;
        if (pick == ITSELF || rank < best)
        {
            pick = static_cast<int>(i);
            best = rank;
        }
    }
    return pick;
}
}  // namespace SoulstoneRules

#endif
