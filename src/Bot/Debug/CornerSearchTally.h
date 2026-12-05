/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CORNER_SEARCH_TALLY_H
#define PLAYERBOTS_CORNER_SEARCH_TALLY_H

#include <cstdint>

// The corner searches of the calling thread (pathing PA115a), counted by PathGenerator::CornerSearchHook
// (Playerbots.cpp). A test reads it before and after a call it makes on its own thread: the difference is what that
// call searched. A map's updates move between threads, so it says nothing across two updates.
namespace CornerSearchTally
{
struct Tally
{
    std::uint64_t searches = 0;
    std::uint64_t nodes = 0;
    std::uint32_t lastStatus = 0;  // Acore::CornerPath::Status as a number
    std::uint32_t lastMicroseconds = 0;
};

inline Tally& OfThread()
{
    thread_local Tally tally;
    return tally;
}

// The search's answer in a word (Acore::CornerPath::Status): found; no_way, no way joins the two places; limit, the
// search gave up at its node limit and nothing is known; bad_input; too_long, no way within the caller's length limit
// (a flee, a charge); none, no search ran
inline char const* StatusWord(std::uint32_t status)
{
    switch (status)
    {
        case 1:
            return "found";
        case 2:
            return "no_way";
        case 3:
            return "bad_input";
        case 4:
            return "limit";
        case 5:
            return "too_long";
        default:
            return "none";
    }
}
}  // namespace CornerSearchTally

#endif
