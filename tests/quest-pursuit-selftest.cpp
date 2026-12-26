/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the failure record and the give-up words (questing WT35c, PursuitRules.h, QuestFailBook.h): the
// record survives a save and a load, writes explicit totals and forgets a deleted bot with its pending writes; a quest
// given up at the limit is offered no more; an order's end writes a failure row only for a failed hand-in and a use
// that failed. Mutants that break each rule must fail.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot
//   tests/quest-pursuit-selftest.cpp
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "ClassQuestRules.h"
#include "PursuitRules.h"
#include "QuestExecRules.h"
#include "QuestFailBook.h"
#include "TestConstraints.h"

using namespace Pursuit;

namespace
{
constexpr std::uint32_t QUEST_A = 7;
constexpr std::uint32_t QUEST_B = 33;
constexpr std::uint32_t BOT = 1234;
constexpr std::uint32_t NOW = 1700000000;

struct Tally
{
    int passed{0};
    int failed{0};
    bool print{true};
};

Tally total;
Tally* tally = &total;

void Check(bool pass, std::string const& text)
{
    if (pass)
        ++tally->passed;
    else
    {
        ++tally->failed;
        if (tally->print)
            std::printf("FAIL: %s\n", text.c_str());
    }
}

// The rules under test; a mutant replaces one
struct Rules
{
    std::function<std::vector<std::uint32_t>(std::vector<std::pair<std::uint32_t, QuestFail::Row>> const&,
                                             std::uint32_t)>
        givenUp = [](std::vector<std::pair<std::uint32_t, QuestFail::Row>> const& rows, std::uint32_t limit)
    { return QuestFail::GivenUp(rows, limit); };
    std::function<bool(StatusEnd::Outcome, char const*)> writes = [](StatusEnd::Outcome outcome, char const* word)
    { return WritesFailure(outcome, word); };
};

// 1. The record survives a save and a load; its writes are explicit totals; a deleted bot leaves nothing to write
void RecordSurvivesSaveAndLoad()
{
    QuestFail::Book book;
    book.Note(BOT, QUEST_A, "timeout", 12, NOW);
    book.Note(BOT, QUEST_A, "no_target", 3, NOW + 60);
    book.Note(BOT, QUEST_B, "unsupported:escort", 0, NOW + 120);
    book.Note(BOT + 1, QUEST_A, "no_place", 0, NOW + 180);
    std::optional<QuestFail::Row> const a = book.Find(BOT, QUEST_A);
    Check(a && a->giveUps == 2 && a->lastCause == "no_target" && a->minutes == 15 && a->lastTime == NOW + 60,
          "two give-ups: counted, the last cause and time kept, minutes summed");
    std::vector<QuestFail::Written> const written = book.TakeDirty();
    Check(written.size() == 3, "the flush takes each changed row once");
    Check(book.TakeDirty().empty(), "nothing changed since: nothing to write");

    QuestFail::Book loaded;  // the next start: what the flush wrote, read back
    for (QuestFail::Written const& row : written)
        loaded.Restore(row.guid, row.quest, row.row);
    bool same = true;
    for (std::uint32_t const guid : {BOT, BOT + 1})
        for (std::uint32_t const quest : {QUEST_A, QUEST_B})
            same = same && book.Find(guid, quest) == loaded.Find(guid, quest);
    Check(same && loaded.RowsOf(BOT).size() == 2, "save and load: the same record");
    Check(loaded.TakeDirty().empty(), "a loaded row is not written again");

    QuestFail::Row row;
    row.giveUps = 2;
    row.lastCause = "no_target";
    row.minutes = 15;
    row.lastTime = NOW + 60;
    Check(QuestFail::UpsertText({BOT, QUEST_A, row}) ==
              "INSERT INTO playerbots_bot_quest_fail (guid, quest_id, give_ups, last_cause, minutes, last_time) "
              "VALUES (1234, 7, 2, 'no_target', 15, 1700000060) ON DUPLICATE KEY UPDATE give_ups = 2, last_cause = "
              "'no_target', minutes = 15, last_time = 1700000060",
          "the write carries explicit totals: a repeated or late write leaves the same row");
    Check(QuestFail::CleanCause("unsupported:escort") == "unsupported:escort" &&
              QuestFail::CleanCause("a'b; DROP") == "ab" &&
              QuestFail::CleanCause(std::string(40, 'x')).size() == QuestFail::CAUSE_MAX,
          "a cause is stored as a clean word of at most CAUSE_MAX");

    loaded.Note(BOT, QUEST_A, "timeout", 2, NOW + 240);
    loaded.Forget(BOT);
    Check(!loaded.Find(BOT, QUEST_A) && loaded.RowsOf(BOT).empty() && loaded.Find(BOT + 1, QUEST_A),
          "a deleted bot's rows go, another bot's stay");
    Check(loaded.TakeDirty().empty(), "a deleted bot's pending write goes too");
}

// 2. The readers' rule (WT35d): a quest given up GIVE_UP_LIMIT times is no longer offered, once is; sorted, per bot,
// the same after a save and a load
void GivenUpReader(Rules const& rules)
{
    std::uint32_t const limit = Planner::ClassQuests::GIVE_UP_LIMIT;
    QuestFail::Book book;
    std::uint32_t const quests[] = {QUEST_B, QUEST_A, 5};
    for (std::uint32_t i = 0; i < limit; ++i)
        for (std::uint32_t const quest : quests)
            book.Note(BOT, quest, "timeout", 1, NOW + i);
    book.Note(BOT, 900, "no_target", 0, NOW);  // given up once
    book.Note(BOT + 1, 901, "no_place", 0, NOW);
    book.Note(BOT + 1, 901, "no_place", 0, NOW + 1);
    std::vector<std::uint32_t> const ids = rules.givenUp(book.RowsOf(BOT), limit);
    Check(ids == std::vector<std::uint32_t>{5, QUEST_A, QUEST_B}, "the quests given up at the limit, sorted");
    Check(!QuestFail::IsGivenUp(ids, 900) && QuestFail::IsGivenUp(ids, QUEST_A),
          "a quest given up once is offered again, at the limit it is not");
    Check(!QuestFail::IsGivenUp(ids, 901) &&
              rules.givenUp(book.RowsOf(BOT + 1), limit) == std::vector<std::uint32_t>{901},
          "another bot's give-ups stay its own");
    Check(rules.givenUp(book.RowsOf(BOT + 2), limit).empty(), "a bot without a record has nothing given up");

    QuestFail::Book loaded;
    for (QuestFail::Written const& row : book.TakeDirty())
        loaded.Restore(row.guid, row.quest, row.row);
    Check(rules.givenUp(loaded.RowsOf(BOT), limit) == ids, "the given-up quests survive a save and a load");
}

// 3. WQ19b: which ends of an order write the failure row at the door: the failed hand-in no_ender (WQ.43 point 6) and
// a use that failed
void FailureRows(Rules const& rules)
{
    using StatusEnd::Outcome;
    Check(rules.writes(Outcome::Abandoned, NO_ENDER), "an order's failed hand-in writes its row");
    Check(rules.writes(Outcome::Abandoned, "no_item") && rules.writes(Outcome::Abandoned, "refused:far"),
          "an order's use that really fails writes its row (WQ19a)");
    Check(!rules.writes(Outcome::TimedOut, "no_item") && !rules.writes(Outcome::Abandoned, "abandoned") &&
              !rules.writes(Outcome::Abandoned, "no_target"),
          "and only when the use's word gives the quest up");
    Check(!rules.writes(Outcome::Abandoned, "no_path") && !rules.writes(Outcome::TimedOut, TIMEOUT) &&
              !rules.writes(Outcome::TimedOut, "dry") && !rules.writes(Outcome::TimedOut, "time") &&
              !rules.writes(Outcome::Finished, "done"),
          "an order writes no row for anything else: a dry or time end's refused takes are written by the order's "
          "end (QuestFieldExec::RefusedTakes, WQ18c), never a row of the end's word");
    Check(AbandonOf(NO_ENDER) == AbandonCount::CannotTurnIn && AbandonOf(TIMEOUT) == AbandonCount::NoProgress &&
              AbandonOf("no_item") == AbandonCount::NoProgress && AbandonOf(nullptr) == AbandonCount::NoProgress,
          "a failed hand-in counts a quest that could not be turned in, any other give-up one without progress");
    Check(AbandonOf(CANNOT_TAKE) == AbandonCount::None && AbandonOf("cannot_take") == AbandonCount::None,
          "cannot_take counts no abandon: the quest was never in the log (WQ43, L8)");
}

void All(Rules const& rules)
{
    GivenUpReader(rules);
    FailureRows(rules);
}

void Mutant(char const* name, Rules const& rules)
{
    Tally local;
    local.print = false;
    tally = &local;
    All(rules);
    tally = &total;
    Check(local.failed > 0, std::string("mutant ") + name + " is caught");
}
}  // namespace

int main()
{
    All(Rules{});
    RecordSurvivesSaveAndLoad();

    Rules limitOffByOne;
    limitOffByOne.givenUp = [](std::vector<std::pair<std::uint32_t, QuestFail::Row>> const& rows, std::uint32_t limit)
    { return QuestFail::GivenUp(rows, limit - 1); };
    Mutant("the given-up limit off by one", limitOffByOne);

    Rules writesAll;
    writesAll.writes = [](StatusEnd::Outcome outcome, char const*) { return outcome == StatusEnd::Outcome::Abandoned; };
    Mutant("an order writes a row for every give-up", writesAll);

    Rules handInOnly;
    handInOnly.writes = [](StatusEnd::Outcome, char const* word) { return word && std::string_view(word) == NO_ENDER; };
    Mutant("an order's failed use writes no row", handInOnly);

    Rules dryRow;
    dryRow.writes = [](StatusEnd::Outcome outcome, char const* word)
    { return WritesFailure(outcome, word) || (word && std::string_view(word) == "dry"); };
    Mutant("an order's dry end writes a row of its own word (WQ18c)", dryRow);

    std::printf("%d passed, %d failed\n", total.passed, total.failed);
    return total.failed ? 1 : 0;
}
