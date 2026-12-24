/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDEAIM_H
#define PLAYERBOTS_SIDEAIM_H

#include <span>

#include "SideTypes.h"

// What the score and the clock ask of a side
namespace BgSide
{
enum class AimKind : uint8_t
{
    Even,       // play the map
    MustScore,  // time works against us
    KeepLead,   // time works for us
    Trade       // our losses cost less than theirs: give places away for theirs
};

struct Aim
{
    AimKind Kind = AimKind::Even;
    uint8_t Places = 0;  // how many we need; 0: as many as we can
};

// `income[k]` is the points a second from k places; its size is the number of places plus one. The least number that
// wins the race if nothing changes again; all of them when no number does. With `ahead` above 1 the enemy may score
// that much faster, from what the places do not count.
inline uint8_t PlacesNeeded(float ours, float theirs, float goal, std::span<float const> income, float ahead = 1.0f)
{
    size_t const places = income.size() - 1;
    auto const secondsLeft = [&](float score, size_t held)
    { return income[held] > 0.0f ? (goal - score) / income[held] : std::numeric_limits<float>::infinity(); };

    for (size_t held = 0; held <= places; ++held)
        if (secondsLeft(ours, held) * ahead < secondsLeft(theirs, places - held))
            return static_cast<uint8_t>(held);
    return static_cast<uint8_t>(places);
}

inline Aim AimForPlaces(float ours, float theirs, float goal, std::span<float const> income, size_t held,
                        float ahead = 1.0f)
{
    Aim aim;
    aim.Places = PlacesNeeded(ours, theirs, goal, income, ahead);
    aim.Kind = held >= aim.Places ? AimKind::KeepLead : AimKind::Even;
    return aim;
}

// How many flags a minute one more tower is worth
inline float FlagsPerPlace(size_t held, std::span<float const> income, std::span<float const> flagPoints)
{
    constexpr float minute = 60.0f;
    if (held + 1 >= income.size() || flagPoints[held] <= 0.0f)
        return 0.0f;
    return (income[held + 1] - income[held]) * minute / flagPoints[held];
}

// A flag match with a time limit. An equal score goes to the side that captured last; without any capture to nobody.
inline Aim AimForCaptures(uint8_t ours, uint8_t theirs, Side lastCapture, uint32_t leftMs, uint32_t lateMs)
{
    Aim aim;
    if (leftMs > lateMs)
        return aim;
    bool const ahead = ours > theirs || (ours == theirs && lastCapture == Side::Us);
    aim.Kind = ahead ? AimKind::KeepLead : AimKind::MustScore;
    return aim;
}

// Reinforcements: what each side loses a minute against what it has left
inline Aim AimForLosses(float ours, float theirs, float oursAMinute, float theirsAMinute)
{
    constexpr float clearly = 1.25f;
    Aim aim;
    float const us = ours * theirsAMinute;
    float const them = theirs * oursAMinute;
    if (us > them * clearly)
        aim.Kind = AimKind::KeepLead;
    else if (them > us * clearly)
        aim.Kind = AimKind::Trade;
    return aim;
}
}  // namespace BgSide

#endif
