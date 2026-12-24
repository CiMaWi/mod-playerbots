/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BGQUEUERULES_H
#define PLAYERBOTS_BGQUEUERULES_H

#include <algorithm>
#include <cstdint>

// Who may queue for a battleground: free of the game, tests/bg-queue-selftest.cpp. A match opens with sides that can
// play, so the last spots of a side are kept for healers. Nothing bars a side for long: after a while anyone fills
// them.
namespace BgQueue
{
constexpr uint32_t HEALERS_FIRST_MS = 60000;

// One side of one map and bracket: its queue and its matches together
struct SideCount
{
    uint32_t Slots = 0;  // in the matches that run and the one that should open
    uint32_t Members = 0;
    uint32_t Healers = 0;
    uint32_t OpenMs = 0;  // for how long spots have been free
};

enum class Answer : uint8_t
{
    Join,
    Full,
    HealersFirst,
    EnoughHealers
};

// Two of ten, three of fifteen, eight of forty
constexpr uint32_t HealersWanted(uint32_t slots) { return slots ? std::max<uint32_t>(slots / 5, 1) : 0; }

constexpr Answer Ask(SideCount const& side, bool heals)
{
    if (side.Members >= side.Slots)
        return Answer::Full;

    if (side.OpenMs >= HEALERS_FIRST_MS)
        return Answer::Join;

    uint32_t const wanted = HealersWanted(side.Slots);
    if (heals)
        return side.Healers < 2 * wanted ? Answer::Join : Answer::EnoughHealers;

    uint32_t const missing = wanted - std::min(side.Healers, wanted);
    return side.Members + missing < side.Slots ? Answer::Join : Answer::HealersFirst;
}
}  // namespace BgQueue

#endif
