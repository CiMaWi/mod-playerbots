/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LEAP_LANDING_RULES_H
#define PLAYERBOTS_LEAP_LANDING_RULES_H

// Whether a leap (Disengage, Blink) has a landing (combat-foundation FP9). No game includes: the caller answers the
// two floor questions.
namespace LeapLanding
{
constexpr float HALF_TURN_RAD = 3.14159265358979f;

// CF.194 (N1): a bot under a stun, fear or confusion cannot turn, so its leap goes the way it faces; any other bot
// turns first, and its leap goes away from the target
constexpr bool TurnsFirst(bool controlled) { return !controlled; }

// The leap's direction relative to the bot's facing: awayRad (the target's opposite, relative) after the turn; held,
// ahead for a leap (Blink) and behind for a leap back (Disengage)
constexpr float LeapAngle(bool controlled, bool leapBack, float awayRad)
{
    if (TurnsFirst(controlled))
        return awayRad;
    return leapBack ? HALF_TURN_RAD : 0.0f;
}

constexpr float ACROSS_YARDS = 3.0f;      // to each side of the computed landing
constexpr float LEVEL_YARDS = 3.0f;       // up and down of it that count as floor at the landing's height
constexpr float SAFE_FALL_YARDS = 14.0f;  // the core's fall damage starts around 14.5 yd

enum class Verdict
{
    Floor,  // floor at the landing
    Below,  // no floor there, but floor below within a safe fall: a drop onto it is a fine landing
    None    // neither: the leap is refused
};

// holds(z, vertical): whether floor lies within `vertical` yd of z at the landing's x and y. The second question is
// asked only when the first finds nothing.
template <typename Holds>
Verdict Judge(float landingZ, Holds&& holds)
{
    if (holds(landingZ, LEVEL_YARDS))
        return Verdict::Floor;

    if (holds(landingZ - SAFE_FALL_YARDS / 2.0f, SAFE_FALL_YARDS / 2.0f))
        return Verdict::Below;

    return Verdict::None;
}
}  // namespace LeapLanding

#endif
