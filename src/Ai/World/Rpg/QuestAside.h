/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUESTASIDE_H
#define PLAYERBOTS_QUESTASIDE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// Questing-4 QU36 (3.6 rule 3, QU.24): what shows that a quest's fields give the bot nothing. A round of a quest runs
// from its first note to its next credit; a quest whose every listed node (the nodes of its open objectives, read at
// the round's first look) the bot saw empty in one round, or that ended ASIDE_STALLS orders by the stall net in one
// round, is set aside (planner-3 PV6, PV.2: the seen-empty cause only when the targets have no known respawn or two
// respawn times have passed since every node was seen empty; until then the bot waits for a respawn within the paid
// wait's cap and holds the quest to a farther one). The set-aside and the hold are entries of the book of failures
// (FailureBook.h, GivesNothing and TargetsDead), which the caller writes; the rounds are lost at an AI reset
namespace Planner::QuestAside
{
constexpr std::uint32_t ASIDE_STALLS = 2;              // a tuning value (QU.20)
constexpr std::uint64_t RESPAWN_MARGIN_MS = 3000;      // a wait and a hold end this long after the respawn time
constexpr std::uint64_t MAX_HOLD_MS = 10 * 60 * 1000;  // a respawn read longer than this holds this long

// What the spawns of the quest's open objectives say of their return
struct Respawn
{
    std::uint64_t pendingMs{0};  // until the soonest of them is back
    std::uint64_t fullMs{0};     // that spawn's respawn time
    bool dead{false};            // the map holds its respawn: pendingMs is known, not the data's guess
};

// Planner-3 PVL1 (pv-spawn-wait): what one listed spawn says of its return, or nothing while it is alive: a wait or a
// hold is paid only for a dead spawn. `atS` is the map's respawn time (at or before `nowS`: none pending), `fullS` the
// spawn's respawn time from its data
inline std::optional<Respawn> SpawnReturn(bool alive, std::int64_t atS, std::int64_t nowS, std::uint64_t fullS)
{
    if (alive)
        return std::nullopt;
    Respawn one;
    one.dead = atS > nowS;
    one.pendingMs = (one.dead ? static_cast<std::uint64_t>(atS - nowS) : fullS) * 1000;
    one.fullMs = fullS * 1000;
    return one;
}

// How long the bot waits or the quest is held after a look that saw every listed node empty; one of them, or none
struct EmptyAnswer
{
    std::uint64_t waitMs{0};
    std::uint64_t holdMs{0};
};

enum class Cause : std::uint8_t
{
    SeenEmpty,
    StallNet
};

inline std::string_view CauseName(Cause cause) { return cause == Cause::SeenEmpty ? "seen_empty" : "stall_net"; }

// A quest's round: since its first note or its last credit
struct Round
{
    std::uint32_t quest{0};
    std::uint32_t progress{0};          // the quest's progress at the round's start (QuestProgress)
    bool listedRead{false};             // listed is read at the round's first look at an empty node
    std::vector<std::uint32_t> listed;  // sorted: the nodes of its open objectives
    std::vector<std::uint32_t> empty;   // sorted: the listed nodes seen empty in the round
    std::uint32_t stalls{0};            // its orders the stall net ended in the round
    bool allEmpty{false};               // every listed node was seen empty; emptySince says when first (game time, ms)
    std::uint64_t emptySince{0};
    std::uint64_t untilMs{0};  // the hold's end: its nodes are then no longer known empty (HoldsEnded); 0: none
};

using Rounds = std::vector<Round>;

// Planner-4 PW2: how long the spot of the last danger end (GoalApply::SpotEnds) is "the same danger", in game ms (a
// tuning value: a creature respawns in minutes)
constexpr std::uint64_t DANGER_LAPSE_MS = 10ULL * 60 * 1000;

// A stamp `sinceMs` taken at game time `nowMs` still holds; unsigned, so a stamp ahead of the clock holds too
inline bool Fresh(std::uint64_t sinceMs, std::uint64_t nowMs)
{
    return nowMs < sinceMs || nowMs - sinceMs < DANGER_LAPSE_MS;
}

// The answer that sets a quest aside
struct Aside
{
    std::uint32_t quest{0};
    Cause cause{Cause::SeenEmpty};
    std::uint32_t count{0};  // the row's value: the listed nodes, or the stall ends
};

namespace Detail
{
inline Round NewRound(std::uint32_t quest, std::uint32_t progress)
{
    Round round;
    round.quest = quest;
    round.progress = progress;
    return round;
}

// The quest's round; a changed progress (a credit) starts it anew
inline Round& RoundOf(Rounds& rounds, std::uint32_t quest, std::uint32_t progress)
{
    auto const found =
        std::find_if(rounds.begin(), rounds.end(), [quest](Round const& round) { return round.quest == quest; });
    if (found != rounds.end())
    {
        if (found->progress != progress)
            *found = NewRound(quest, progress);
        return *found;
    }
    rounds.push_back(NewRound(quest, progress));
    return rounds.back();
}

// The round's quest is set aside; the round ends with it, so a return begins a new one
inline Aside SetAside(Rounds& rounds, Round const& round, Cause cause, std::uint32_t count)
{
    Aside const aside{round.quest, cause, count};
    std::erase_if(rounds, [quest = aside.quest](Round const& other) { return other.quest == quest; });
    return aside;
}
}  // namespace Detail

// The bot saw `node` empty on an order expecting a field objective of `quest` at nowMs (game time); listedOf() gives
// the nodes of the quest's open objectives and is called once per round, respawnOf(listed) their spawns' return
// (none: no spawn or no respawn time) and only once every listed node was seen empty. Returns the set-aside,
// or writes the wait or the hold into `answer`. A node the list lacks counts for nothing, so a quest with no listed
// node is never set aside. capMs: the paid wait's cap. Not asked for a quest that is set aside
template <typename ListedOf, typename RespawnOf>
std::optional<Aside> NoteEmptyNode(Rounds& rounds, std::uint32_t quest, std::uint32_t node, ListedOf const& listedOf,
                                   RespawnOf const& respawnOf, std::uint64_t capMs, std::uint64_t nowMs,
                                   std::uint32_t progress, EmptyAnswer& answer)
{
    answer = {};
    if (!quest || !node)
        return std::nullopt;
    Round& round = Detail::RoundOf(rounds, quest, progress);
    if (!round.listedRead)
    {
        round.listed = listedOf();
        std::sort(round.listed.begin(), round.listed.end());
        round.listed.erase(std::unique(round.listed.begin(), round.listed.end()), round.listed.end());
        round.listedRead = true;
    }
    if (!std::binary_search(round.listed.begin(), round.listed.end(), node))
        return std::nullopt;
    auto const at = std::lower_bound(round.empty.begin(), round.empty.end(), node);
    if (at == round.empty.end() || *at != node)
        round.empty.insert(at, node);
    if (round.empty.size() < round.listed.size())  // empty only holds listed nodes: equal sizes are every one
        return std::nullopt;
    std::optional<Respawn> const respawn = respawnOf(round.listed);
    if (!respawn || !respawn->fullMs)
        return Detail::SetAside(rounds, round, Cause::SeenEmpty, static_cast<std::uint32_t>(round.listed.size()));
    if (!round.allEmpty)
    {
        round.allEmpty = true;
        round.emptySince = nowMs;
    }
    if (nowMs - round.emptySince >= 2 * respawn->fullMs)
        return Detail::SetAside(rounds, round, Cause::SeenEmpty, static_cast<std::uint32_t>(round.listed.size()));
    std::uint64_t const back = respawn->pendingMs + RESPAWN_MARGIN_MS;
    if (respawn->dead && back <= capMs)
        answer.waitMs = back;
    else
    {
        answer.holdMs = std::min(back, MAX_HOLD_MS);
        round.untilMs = nowMs + answer.holdMs;
    }
    return std::nullopt;
}

// Planner-3 PV7 (PV6 review): a look saw a living target of `quest`: the round's empty nodes and their clock start
// anew (a kill without its drop leaves the progress, so a later empty node would otherwise find the old clock run out
// and set the quest aside at once), and a hold ends (CN.24; the book's part: FailureBook::SeenAlive). O(the rounds)
inline void NoteAlive(Rounds& rounds, std::uint32_t quest, std::uint64_t nowMs)
{
    for (Round& round : rounds)
        if (round.quest == quest)
        {
            round.empty.clear();
            round.allEmpty = false;
            round.emptySince = 0;
            round.untilMs = std::min(round.untilMs, nowMs);
        }
}

// The listed nodes of the holds that ended by nowMs, each hold once: the caller asks a plan and forgets the nodes as
// seen empty, so the route offers them again
inline std::vector<std::uint32_t> HoldsEnded(Rounds& rounds, std::uint64_t nowMs)
{
    std::vector<std::uint32_t> nodes;
    for (Round& round : rounds)
        if (round.untilMs && round.untilMs <= nowMs)
        {
            round.untilMs = 0;
            nodes.insert(nodes.end(), round.listed.begin(), round.listed.end());
        }
    return nodes;
}

// The stall net ended an order expecting a field objective of `quest` (once per order and quest). Not asked for a quest
// that is set aside
inline std::optional<Aside> NoteStallEnd(Rounds& rounds, std::uint32_t quest, std::uint32_t progress)
{
    if (!quest)
        return std::nullopt;
    Round& round = Detail::RoundOf(rounds, quest, progress);
    if (++round.stalls < ASIDE_STALLS)
        return std::nullopt;
    return Detail::SetAside(rounds, round, Cause::StallNet, round.stalls);
}
}  // namespace Planner::QuestAside

#endif
