/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUESTAWAY_H
#define PLAYERBOTS_QUESTAWAY_H

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "FailureBook.h"
#include "GoalInterface.h"

// Planner PT5 (PLAN 3.3): a bot that finds the ender of its quest away (dead or despawned, a respawn pending) did not
// fail a hand-in. Its order ends `ender_away`: no failure row, no give-up; the quest's hand-in stays out of the route
// and of the lone turn-in's pick until the spawn's respawn time has passed, then it is offered again. The third away
// in a row for a quest counts as today's no_ender. An ender that stands there and refuses the bot is no_ender at once
// and ends the count. The hold and the count are one entry of the book of failures (FailureBook.h, EnderAway), which
// leaves with its quest (a hand-in takes it from the log).
// Consolidation-4 CN24e2: a giver that is away is judged the same way (JudgeGiver). Its planned takes are no give-up
// (cannot_take) and stay out of the route until the respawn; the third time in a row counts as one. The entry is the
// giver's (GiverGone) and names the quests; a talk that takes or hands in there ends the count
namespace Planner::QuestAway
{
enum class Verdict : std::uint8_t
{
    Away,    // no living ender: the order ends ender_away, the quest is held
    NoEnder  // an ender stands and refused, or the third away in a row: today's no_ender (a giver: cannot_take)
};

// Why a hand-in's order ended no_ender (a word beside the end, not a new end: the end's name, row and outcome stay).
// The decision row `quest_exec no_ender` carries it as its reason
enum class NoEnderCause : std::uint8_t
{
    Refused,    // an ender of the quest stands near the bot and did not take the hand-in (or: a first look found none
                // away to hold)
    ThirdAway,  // the third away in a row (FailureBook::GIVE_UP_IN_ROW)
    NotNear,    // no usable ender of the quest on the bot's map within the order's reach
    OutOfReach  // a usable ender lies within the order's reach (the look's yards plus the arrival's) but not within
                // the look's, so the look never saw it
};

constexpr char const* NoEnderCauseName(NoEnderCause cause)
{
    switch (cause)
    {
        case NoEnderCause::Refused:
            return "refused";
        case NoEnderCause::ThirdAway:
            return "third_away";
        case NoEnderCause::NotNear:
            return "not_near";
        case NoEnderCause::OutOfReach:
            return "out_of_reach";
    }
    return "refused";
}

// The cause of a no_ender end, from what the look saw: usableNear: a usable ender's place lies within the look's
// yards; usableInReach: one within the order's reach; stands: a living ender stands at one of those places;
// thirdStrike: the verdict was the third away in a row
constexpr NoEnderCause Classify(bool usableNear, bool usableInReach, bool stands, bool thirdStrike)
{
    if (usableNear)
        return thirdStrike && !stands ? NoEnderCause::ThirdAway : NoEnderCause::Refused;
    return usableInReach ? NoEnderCause::OutOfReach : NoEnderCause::NotNear;
}

struct Judged
{
    Verdict verdict{Verdict::NoEnder};
    std::uint32_t strikes{0};  // away in a row, this one included
};

// What the bot found at the end of a look: `failure` is the entry to write, holdMs how long the spawn's respawn is
// still pending (none: a living NPC stands there, so it refused the bot). Away holds for the respawn; the third in a
// row, and a refusal, end the count and say no_ender. So does a subject the book cannot name
inline Judged JudgeLook(GoalApply::BotGoals& goals, FailureBook::Failure failure, std::uint64_t nowMs,
                        std::optional<std::uint64_t> holdMs)
{
    namespace FB = FailureBook;
    Judged judged;
    if (holdMs)
    {
        failure.endsMs = nowMs + *holdMs;
        FB::Added const added = GoalApply::NoteFailure(goals, failure, nowMs);
        if (!added.written)
            return judged;
        judged.strikes = added.repeats + 1;
        if (!added.giveUp)
        {
            judged.verdict = Verdict::Away;
            return judged;
        }
    }
    else
        for (FB::Entry const& entry : goals.failures.entries)
            if (entry.subject == failure.subject && entry.cause == failure.cause &&
                FB::PhaseOf(entry, failure.level, nowMs) != FB::Phase::Gone)
                judged.strikes = entry.repeats + 1;
    FB::Success(goals.failures, failure.subject, FB::Question::HandIn);
    return judged;
}

// The look at `quest`'s ender
inline Judged Judge(GoalApply::BotGoals& goals, std::uint32_t quest, std::uint8_t level, std::uint64_t nowMs,
                    std::optional<std::uint64_t> holdMs)
{
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Quest, quest};
    failure.cause = FailureBook::Cause::EnderAway;
    failure.level = level;
    return JudgeLook(goals, std::move(failure), nowMs, holdMs);
}

// The book's id of a giver that is gone: its spawn's, since a body's guid does not outlive it (a skipped giver goes by
// its guid). An object's and a creature's spawns share their numbers, a guid is never this small. 0: no spawn
constexpr std::uint64_t GiverId(bool isObject, std::uint32_t spawn)
{
    return spawn ? (isObject ? std::uint64_t{1} << 32 : 0) | spawn : 0;
}

// The look at the giver of the planned takes `quests`. A quest it already holds stays held beside them
inline Judged JudgeGiver(GoalApply::BotGoals& goals, std::uint64_t giver, std::vector<std::uint32_t> quests,
                         std::uint8_t level, std::uint64_t nowMs, std::optional<std::uint64_t> holdMs)
{
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Giver, giver};
    failure.cause = FailureBook::Cause::GiverGone;
    failure.level = level;
    if (FailureBook::Entry const* const live =
            FailureBook::LiveOf(goals.failures, failure.subject, failure.cause, level, nowMs))
        for (std::uint32_t const quest : live->quests)
            if (std::find(quests.begin(), quests.end(), quest) == quests.end())
                quests.push_back(quest);
    failure.quests = std::move(quests);
    return JudgeLook(goals, std::move(failure), nowMs, holdMs);
}
}  // namespace Planner::QuestAway

#endif
