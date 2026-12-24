/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTEVENTTYPES_H
#define _PLAYERBOT_BOTEVENTTYPES_H

#include <cstdint>

// The scheduler's types that PlayerbotAI.h holds (BotEvents.h has the rules)
namespace BotEvents
{
// What woke the bot's last check (the watch's idle line, the scheduler's counts)
enum class Cause : std::uint8_t
{
    Fallback,  // the regular check
    Event,
    Timer,
    Step,  // the standing work's short check
    Hold   // the end of a wait an action asked for
};

// Where the unit a bot attacks is, as seen from the bot
struct VictimPlace
{
    bool melee = false;  // within its melee reach
    bool front = false;  // in its front
    float yards = 0.0f;
};
}  // namespace BotEvents

#endif
