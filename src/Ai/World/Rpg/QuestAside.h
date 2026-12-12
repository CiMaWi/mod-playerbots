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
// the stall net in one round, is set aside: the route lists no stop for it (Goals::Situation::setAsideQuests) until
// the bot gains a level or earns a credit of it. The planner's own memory, lost at an AI reset; a given-up quest stays
// QuestFailRecord's
namespace Planner::QuestAside
{
constexpr std::uint32_t ASIDE_STALLS = 2;   // a tuning value (QU.20)
constexpr std::uint32_t ASIDE_DANGERS = 2;  // danger ends at one node, the same (questing-4 QU52)
constexpr std::size_t MAX_QUESTS = 25;      // the quest log's slots: a round and a set-aside per quest held

enum class Cause : std::uint8_t
{
    SeenEmpty,
    StallNet,
    Danger
};

inline std::string_view CauseName(Cause cause)
{
    return cause == Cause::SeenEmpty ? "seen_empty" : cause == Cause::StallNet ? "stall_net" : "danger";
}

// A quest's round: since its first note or its last credit
struct Round
{
    std::uint32_t quest{0};
    std::uint32_t progress{0};               // the quest's progress at the round's start (QuestProgress)
    bool listedRead{false};                  // listed is read at the round's first look at an empty node
    std::vector<std::uint32_t> listed;       // sorted: the nodes of its open objectives
    std::vector<std::uint32_t> empty;        // sorted: the listed nodes seen empty in the round
    std::uint32_t stalls{0};                 // its orders the stall net ended in the round
    std::vector<std::uint32_t> dangerNodes;  // the nodes of its orders that ended in danger (with repeats)
};

struct Aside
{
    std::uint32_t quest{0};
    std::uint8_t level{0};      // the bot's level at the set-aside: a higher one brings the quest back
    std::uint32_t progress{0};  // the quest's progress then: a credit brings it back
    Cause cause{Cause::SeenEmpty};
    std::uint32_t count{0};  // the row's value: the listed nodes, or the stall ends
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
inline Aside SetAside(Book& book, Round const& round, std::uint8_t level, Cause cause, std::uint32_t count)
{
    Aside const entry{round.quest, level, round.progress, cause, count};
    std::erase_if(book.rounds, [quest = round.quest](Round const& other) { return other.quest == quest; });
    if (book.aside.size() >= MAX_QUESTS)
        book.aside.erase(book.aside.begin());
    book.aside.push_back(entry);
    return entry;
}
}  // namespace Detail

// The bot saw `node` empty on an order expecting a field objective of `quest`; listedOf() gives the nodes of the
// quest's open objectives and is called once per round. Returns the set-aside it makes, once per set-aside. A node
// the list lacks counts for nothing, so a quest with no listed node is never set aside
template <typename ListedOf>
std::optional<Aside> NoteEmptyNode(Book& book, std::uint32_t quest, std::uint32_t node, ListedOf const& listedOf,
                                   std::uint8_t level, std::uint32_t progress)
{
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
    return Detail::SetAside(book, round, level, Cause::SeenEmpty, static_cast<std::uint32_t>(round.listed.size()));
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

// An order expecting a field objective of `quest` at `node` ended in danger (once per order and quest: the service
// calls it for the route's running order only, which the first report of the order's end consumes, so an end that
// arrives as an order's end and as a status failure counts once). ASIDE_DANGERS ends at one node set the quest aside
inline std::optional<Aside> NoteDangerEnd(Book& book, std::uint32_t quest, std::uint32_t node, std::uint8_t level,
                                          std::uint32_t progress)
{
    if (!quest || !node || Detail::IsAside(book, quest))
        return std::nullopt;
    Round& round = Detail::RoundOf(book, quest, progress);
    round.dangerNodes.push_back(node);
    auto const ends = static_cast<std::uint32_t>(std::count(round.dangerNodes.begin(), round.dangerNodes.end(), node));
    if (ends < ASIDE_DANGERS)
        return std::nullopt;
    return Detail::SetAside(book, round, level, Cause::Danger, ends);
}

// The quests still set aside, sorted; progressOf(quest) gives the quest's progress, none when it left the log. A
// set-aside ends at a level above its own, a changed progress or the quest's leaving; a round ends with its quest
template <typename ProgressOf>
std::vector<std::uint32_t> Returns(Book& book, std::uint8_t level, ProgressOf const& progressOf)
{
    std::erase_if(book.aside,
                  [&](Aside const& entry)
                  {
                      std::optional<std::uint32_t> const progress = progressOf(entry.quest);
                      return !progress || *progress != entry.progress || level > entry.level;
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
