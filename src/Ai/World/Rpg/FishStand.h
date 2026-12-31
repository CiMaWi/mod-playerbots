/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FISHSTAND_H
#define PLAYERBOTS_FISHSTAND_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// Which of the shore's points a fisher takes for its stand (economy-3 EF6b). Free of the game's headers
// (tests/fish-rules-selftest.cpp)
namespace Fish
{
// Two stands this near towards one water are one: a stand refused a step away is refused again
inline constexpr float STAND_APART_YARDS = 3.0f;

// A stand and the water it faces
struct Stand
{
    float x{0.0f};
    float y{0.0f};
    float waterX{0.0f};
    float waterY{0.0f};
};

// Where the walk to a stand ends
enum class StandWalk : std::uint8_t
{
    Wet,        // with water in the cast sector there, or too far off to judge
    Dry,        // without
    Unreached,  // short of the stand: the mesh does not carry the bot to it
};

struct Judged
{
    StandWalk walk{StandWalk::Dry};
    Stand end;  // where the bot would stand
};

struct StandPick
{
    std::optional<std::size_t> taken;
    std::optional<std::size_t> unreached;  // the first the walk does not reach: a last resort
    std::uint32_t dry{0};
};

inline bool SameStand(Stand const& a, Stand const& b)
{
    return std::hypot(a.x - b.x, a.y - b.y) < STAND_APART_YARDS &&
           std::hypot(a.waterX - b.waterX, a.waterY - b.waterY) < STAND_APART_YARDS;
}

inline bool Refused(std::vector<Stand> const& refused, Stand const& stand)
{
    for (Stand const& each : refused)
        if (SameStand(each, stand))
            return true;
    return false;
}

// The first stand in the list's order whose walk ends with water in its sector and that is none the trip refused, by
// its point or by its walk's end. The judge asks the mesh for a path, so at most `tries` stands are judged
template <class Judge>
StandPick PickStand(std::vector<Stand> const& stands, std::vector<Stand> const& refused, std::uint32_t tries,
                    Judge&& judge)
{
    StandPick pick;
    for (std::size_t i = 0; i < stands.size() && tries; ++i)
    {
        if (Refused(refused, stands[i]))
            continue;
        --tries;
        Judged const judged = judge(i);
        if (judged.walk == StandWalk::Dry)
            ++pick.dry;
        else if (judged.walk == StandWalk::Unreached)
        {
            if (!pick.unreached)
                pick.unreached = i;
        }
        else if (!Refused(refused, judged.end))
        {
            pick.taken = i;
            return pick;
        }
    }
    return pick;
}
}  // namespace Fish

#endif
