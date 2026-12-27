/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUEST_CALL_RULES_H
#define PLAYERBOTS_QUEST_CALL_RULES_H

#include <algorithm>
#include <cstdint>
#include <vector>

// Questing-coverage: when a quest's person is called again, without game types. Each quest keeps the time of its own
// last call; that is the pace inside a running order, no memory of a failed thing (FailureBook.h)
namespace Planner::QuestCalls
{
constexpr std::uint32_t AGAIN_MS = 60000;  // before the same quest's person is called again

struct Asked
{
    std::uint32_t quest{0};
    std::uint32_t at{0};
    bool refused{false};  // for good: no one is on the way
};

// Only the calls of the last AGAIN_MS; an older one says the same as none
using Memo = std::vector<Asked>;

inline void Note(Memo& calls, std::uint32_t quest, std::uint32_t now, bool refused)
{
    std::erase_if(calls, [=](Asked const& call) { return call.quest == quest || now - call.at >= AGAIN_MS; });
    calls.push_back({quest, now, refused});
}

// A call that may be tried again at once leaves nothing behind
inline void Forget(Memo& calls, std::uint32_t quest)
{
    std::erase_if(calls, [=](Asked const& call) { return call.quest == quest; });
}

inline bool Due(Memo const& calls, std::uint32_t quest, std::uint32_t now)
{
    return std::none_of(calls.begin(), calls.end(),
                        [=](Asked const& call) { return call.quest == quest && now - call.at < AGAIN_MS; });
}

// Whether someone called for the quest is on the way; quest 0: for any
inline bool Awaits(Memo const& calls, std::uint32_t quest, std::uint32_t now)
{
    return std::any_of(calls.begin(), calls.end(), [=](Asked const& call)
                       { return (!quest || call.quest == quest) && !call.refused && now - call.at < AGAIN_MS; });
}
}  // namespace Planner::QuestCalls

#endif
