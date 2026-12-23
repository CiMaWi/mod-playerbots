/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARDRULES_H
#define PLAYERBOTS_WARDRULES_H

#include <cstddef>
#include <cstdint>
#include <span>

// PvP survival (VR15): the member of a side who gets the lasting protections (Earth Shield, Beacon of Light, Sacred
// Shield, a rolling Lifebloom): players do not go for the tank, so it is the one they go for. Pure: the game side reads
// the facts
namespace WardRules
{
constexpr std::uint32_t LEFT_ALONE_MS = 3000;  // the ward stays on a member until the enemies left it alone this long
constexpr std::uint32_t MANY_MORE = 2;         // or until so many more enemies are on another one

struct Member
{
    std::uint32_t enemies = 0;        // players who aim at it
    float toughness = 0.0f;           // the damage it takes to kill it from full health
    bool seen = true;                 // in reach and sight of the caster: only such a member becomes the ward
    bool ward = false;                // it is the ward now
    std::uint32_t aloneMs = 3600000;  // since an enemy aimed at it
};

// Whom the enemies go for; before a fight the member who falls first. members.size(): nobody
constexpr std::size_t Pick(std::span<Member const> members)
{
    std::size_t best = members.size();
    std::size_t ward = members.size();
    for (std::size_t at = 0; at < members.size(); ++at)
    {
        Member const& member = members[at];
        if (member.ward)
            ward = at;
        if (!member.seen)
            continue;
        if (best == members.size() || member.enemies > members[best].enemies ||
            (member.enemies == members[best].enemies && member.toughness < members[best].toughness))
            best = at;
    }
    if (best == members.size())
        return ward;
    if (ward == members.size() || best == ward)
        return best;

    Member const& now = members[ward];
    Member const& other = members[best];
    bool const alone = now.aloneMs >= LEFT_ALONE_MS && other.enemies > 0;
    bool const manyMore = now.seen && other.enemies >= now.enemies + MANY_MORE;
    return alone || manyMore ? best : ward;
}
}  // namespace WardRules

#endif
