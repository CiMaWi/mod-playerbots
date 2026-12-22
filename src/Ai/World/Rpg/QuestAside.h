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

// Questing-4 QU36 (3.6 rule 3, QU.24): a quest whose fields give the bot nothing is set aside for it. A round of a
// quest runs from its first note to its next credit; a quest whose every listed node (the nodes of its open
// objectives, read at the round's first look) the bot saw empty in one round, or that ended ASIDE_STALLS orders by
// the stall net in one round, is set aside (planner-3 PV6, PV.2: the seen-empty cause only when the targets have no
// known respawn or two respawn times have passed since every node was seen empty; until then the bot waits for a
// respawn within the paid wait's cap and holds the quest to a farther one). Set aside means: the route lists no stop
// for it (Goals::Situation::setAsideQuests) until the bot gains a level or earns a credit of it. The planner's own
// memory, lost at an AI reset; a given-up quest stays QuestFailRecord's
namespace Planner::QuestAside
{
constexpr std::uint32_t ASIDE_STALLS = 2;              // a tuning value (QU.20)
constexpr std::size_t MAX_QUESTS = 25;                 // the quest log's slots: a round and a set-aside per quest held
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
    StallNet,
    Danger  // planner-3 PV3 (PV.1): the same danger ended its order again (NoteDangerEnd)
};

inline std::string_view CauseName(Cause cause)
{
    if (cause == Cause::Danger)
        return "danger";
    return cause == Cause::SeenEmpty ? "seen_empty" : "stall_net";
}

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
    std::uint64_t untilMs{0};  // held out while now is before this; 0: not held
};

// Planner-4 PW2: how long the memory of one danger lasts, in game ms (a tuning value: a creature respawns in minutes).
// Both memories of "the same danger" lapse by it: the spot of the last danger end (GoalApply::SpotEnds) and a danger
// set-aside (Aside::sinceMs, Returns); the other causes keep their ends (level, credit, the quest leaving the log)
constexpr std::uint64_t DANGER_LAPSE_MS = 10ULL * 60 * 1000;

// A stamp `sinceMs` taken at game time `nowMs` still holds; unsigned, so a stamp ahead of the clock holds too
inline bool Fresh(std::uint64_t sinceMs, std::uint64_t nowMs)
{
    return nowMs < sinceMs || nowMs - sinceMs < DANGER_LAPSE_MS;
}

struct Aside
{
    std::uint32_t quest{0};
    std::uint8_t level{0};      // the bot's level at the set-aside: a higher one brings the quest back
    std::uint32_t progress{0};  // the quest's progress then: a credit brings it back
    Cause cause{Cause::SeenEmpty};
    std::uint32_t count{0};  // the row's value: the listed nodes, or the stall ends
    std::uint64_t sinceMs{
        0};  // Planner-4 PW2: game time of a danger set-aside (cause Danger lapses DANGER_LAPSE_MS on)
};

struct Book
{
    std::vector<Round> rounds;  // at most MAX_QUESTS
    std::vector<Aside> aside;   // at most MAX_QUESTS
};

namespace Detail
{
inline bool IsAside(Book const& book, std::uint32_t quest)
{
    return std::any_of(book.aside.begin(), book.aside.end(),
                       [quest](Aside const& entry) { return entry.quest == quest; });
}

inline Round NewRound(std::uint32_t quest, std::uint32_t progress)
{
    Round round;
    round.quest = quest;
    round.progress = progress;
    return round;
}

// The quest's round; a changed progress (a credit) starts it anew
inline Round& RoundOf(Book& book, std::uint32_t quest, std::uint32_t progress)
{
    auto const found = std::find_if(book.rounds.begin(), book.rounds.end(),
                                    [quest](Round const& round) { return round.quest == quest; });
    if (found != book.rounds.end())
    {
        if (found->progress != progress)
            *found = NewRound(quest, progress);
        return *found;
    }
    if (book.rounds.size() >= MAX_QUESTS)
        book.rounds.erase(book.rounds.begin());
    book.rounds.push_back(NewRound(quest, progress));
    return book.rounds.back();
}

// The round's quest set aside; the round ends with it, so a return begins a new one
inline Aside SetAside(Book& book, Round const& round, std::uint8_t level, Cause cause, std::uint32_t count,
                      std::uint64_t sinceMs = 0)
{
    Aside const entry{round.quest, level, round.progress, cause, count, sinceMs};
    std::erase_if(book.rounds, [quest = round.quest](Round const& other) { return other.quest == quest; });
    if (book.aside.size() >= MAX_QUESTS)
        book.aside.erase(book.aside.begin());
    book.aside.push_back(entry);
    return entry;
}
}  // namespace Detail

// The bot saw `node` empty on an order expecting a field objective of `quest` at nowMs (game time); listedOf() gives
// the nodes of the quest's open objectives and is called once per round, respawnOf(listed) their spawns' return
// (none: no spawn or no respawn time) and only once every listed node was seen empty. Returns the set-aside it makes,
// once per set-aside, or writes the wait or the hold into `answer`. A node the list lacks counts for nothing, so a
// quest with no listed node is never set aside. capMs: the paid wait's cap
template <typename ListedOf, typename RespawnOf>
std::optional<Aside> NoteEmptyNode(Book& book, std::uint32_t quest, std::uint32_t node, ListedOf const& listedOf,
                                   RespawnOf const& respawnOf, std::uint64_t capMs, std::uint64_t nowMs,
                                   std::uint8_t level, std::uint32_t progress, EmptyAnswer& answer)
{
    answer = {};
    if (!quest || !node || Detail::IsAside(book, quest))
        return std::nullopt;
    Round& round = Detail::RoundOf(book, quest, progress);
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
        return Detail::SetAside(book, round, level, Cause::SeenEmpty, static_cast<std::uint32_t>(round.listed.size()));
    if (!round.allEmpty)
    {
        round.allEmpty = true;
        round.emptySince = nowMs;
    }
    if (nowMs - round.emptySince >= 2 * respawn->fullMs)
        return Detail::SetAside(book, round, level, Cause::SeenEmpty, static_cast<std::uint32_t>(round.listed.size()));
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
// and set the quest aside at once); a hold stays. O(the rounds)
inline void NoteAlive(Book& book, std::uint32_t quest)
{
    for (Round& round : book.rounds)
        if (round.quest == quest)
        {
            round.empty.clear();
            round.allEmpty = false;
            round.emptySince = 0;
        }
}

// The quests held out for a respawn, sorted; a credit ends a hold (progressOf, as Returns)
template <typename ProgressOf>
std::vector<std::uint32_t> Held(Book const& book, std::uint64_t nowMs, ProgressOf const& progressOf)
{
    std::vector<std::uint32_t> quests;
    for (Round const& round : book.rounds)
        if (round.untilMs > nowMs && progressOf(round.quest) == round.progress)
            quests.push_back(round.quest);
    std::sort(quests.begin(), quests.end());
    return quests;
}

// The listed nodes of the holds that ended by nowMs, each hold once: the caller asks a plan and forgets the nodes as
// seen empty, so the route offers them again
inline std::vector<std::uint32_t> HoldsEnded(Book& book, std::uint64_t nowMs)
{
    std::vector<std::uint32_t> nodes;
    for (Round& round : book.rounds)
        if (round.untilMs && round.untilMs <= nowMs)
        {
            round.untilMs = 0;
            nodes.insert(nodes.end(), round.listed.begin(), round.listed.end());
        }
    return nodes;
}

// The stall net ended an order expecting a field objective of `quest` (once per order and quest)
inline std::optional<Aside> NoteStallEnd(Book& book, std::uint32_t quest, std::uint8_t level, std::uint32_t progress)
{
    if (!quest || Detail::IsAside(book, quest))
        return std::nullopt;
    Round& round = Detail::RoundOf(book, quest, progress);
    if (++round.stalls < ASIDE_STALLS)
        return std::nullopt;
    return Detail::SetAside(book, round, level, Cause::StallNet, round.stalls);
}

// Planner-3 PV3 (PV.1): a route order expecting anything of `quest` ended by danger where the danger end before it
// was (GoalApply::SpotEnd::SameDanger): the bot gives the place up, and the quest is set aside at once (the user: a
// place judged too dangerous is given up for another quest)
inline std::optional<Aside> NoteDangerEnd(Book& book, std::uint32_t quest, std::uint8_t level, std::uint32_t progress,
                                          std::uint64_t nowMs)
{
    if (!quest || Detail::IsAside(book, quest))
        return std::nullopt;
    return Detail::SetAside(book, Detail::RoundOf(book, quest, progress), level, Cause::Danger, 1, nowMs);
}

// The quests still set aside, sorted; progressOf(quest) gives the quest's progress, none when it left the log. A
// set-aside ends at a level above its own, a changed progress or the quest's leaving; a round ends with its quest.
// Planner-4 PW2: a danger set-aside also ends DANGER_LAPSE_MS after nowMs (its sinceMs); the others never lapse by time
template <typename ProgressOf>
std::vector<std::uint32_t> Returns(Book& book, std::uint8_t level, ProgressOf const& progressOf,
                                   std::uint64_t nowMs = 0)
{
    std::erase_if(book.aside,
                  [&](Aside const& entry)
                  {
                      std::optional<std::uint32_t> const progress = progressOf(entry.quest);
                      bool const lapsed = entry.cause == Cause::Danger && !Fresh(entry.sinceMs, nowMs);
                      return !progress || *progress != entry.progress || level > entry.level || lapsed;
                  });
    std::erase_if(book.rounds, [&](Round const& round) { return !progressOf(round.quest).has_value(); });
    std::vector<std::uint32_t> quests;
    quests.reserve(book.aside.size());
    for (Aside const& entry : book.aside)
        quests.push_back(entry.quest);
    std::sort(quests.begin(), quests.end());
    return quests;
}
}  // namespace Planner::QuestAside

#endif
