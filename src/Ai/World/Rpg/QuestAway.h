/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUESTAWAY_H
#define PLAYERBOTS_QUESTAWAY_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// Planner PT5 (PLAN 3.3): a bot that finds the ender of its quest away (dead or despawned, a respawn pending) did not
// fail a hand-in. Its order ends `ender_away`: no failure row, no give-up; the quest's hand-in stays out of the route
// and of the lone turn-in's pick until the spawn's respawn time has passed, then it is offered again. The third away
// in a row for a quest counts as today's no_ender. An ender that stands there and refuses the bot is no_ender at once
// and ends the count. The planner's own memory (BotGoals::away), lost at an AI reset like QuestAside's book: the
// strikes too. Entries leave with their quest (a hand-in takes it from the log)
namespace Planner::QuestAway
{
constexpr std::uint32_t AWAY_LIMIT = 3;                // the third away in a row is no_ender
constexpr std::size_t MAX_QUESTS = 25;                 // the quest log's slots
constexpr std::uint64_t MAX_HOLD_MS = 10 * 60 * 1000;  // a respawn read longer than this holds this long

enum class Verdict : std::uint8_t
{
    Away,    // no living ender: the order ends ender_away, the quest is held
    NoEnder  // an ender stands and refused, or the third away in a row: today's no_ender
};

struct Entry
{
    std::uint32_t quest{0};
    std::uint32_t strikes{0};  // away in a row; survives the hold's end
    std::uint64_t untilMs{0};  // held out while now is before this
};

struct Book
{
    std::vector<Entry> entries;  // at most MAX_QUESTS
};

namespace Detail
{
inline Entry& EntryOf(Book& book, std::uint32_t quest)
{
    auto const found = std::find_if(book.entries.begin(), book.entries.end(),
                                    [quest](Entry const& entry) { return entry.quest == quest; });
    if (found != book.entries.end())
        return *found;
    if (book.entries.size() >= MAX_QUESTS)
        book.entries.erase(book.entries.begin());
    book.entries.push_back(Entry{quest, 0, 0});
    return book.entries.back();
}
}  // namespace Detail

// The bot found `quest`'s ender at the end of the look. holdMs: how long the spawn's respawn is still pending (none:
// a living ender stands there, so the hand-in was refused). Away holds the quest for the respawn; the third in a row,
// and a refusal, end the count and say no_ender
inline Verdict Judge(Book& book, std::uint32_t quest, std::uint64_t nowMs, std::optional<std::uint64_t> holdMs)
{
    if (!holdMs)
    {
        std::erase_if(book.entries, [quest](Entry const& entry) { return entry.quest == quest; });
        return Verdict::NoEnder;
    }
    Entry& entry = Detail::EntryOf(book, quest);
    if (++entry.strikes >= AWAY_LIMIT)
    {
        std::erase_if(book.entries, [quest](Entry const& other) { return other.quest == quest; });
        return Verdict::NoEnder;
    }
    entry.untilMs = nowMs + std::min(*holdMs, MAX_HOLD_MS);
    return Verdict::Away;
}

// A hand-in done (or any end of the count): the quest's entry goes
inline void Cleared(Book& book, std::uint32_t quest)
{
    std::erase_if(book.entries, [quest](Entry const& entry) { return entry.quest == quest; });
}

// The quests still held out, sorted. An entry whose quest left the log goes (a hand-in takes it out of the log);
// strikes outlive the hold, so three in a row count across it
template <typename InLog>
std::vector<std::uint32_t> Held(Book& book, std::uint64_t nowMs, InLog const& inLog)
{
    std::erase_if(book.entries, [&](Entry const& entry) { return !inLog(entry.quest); });
    std::vector<std::uint32_t> quests;
    for (Entry const& entry : book.entries)
        if (entry.untilMs > nowMs)
            quests.push_back(entry.quest);
    std::sort(quests.begin(), quests.end());
    return quests;
}
}  // namespace Planner::QuestAway

#endif
