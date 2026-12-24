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

#include "FailureBook.h"
#include "GoalInterface.h"

// Planner PT5 (PLAN 3.3): a bot that finds the ender of its quest away (dead or despawned, a respawn pending) did not
// fail a hand-in. Its order ends `ender_away`: no failure row, no give-up; the quest's hand-in stays out of the route
// and of the lone turn-in's pick until the spawn's respawn time has passed, then it is offered again. The third away
// in a row for a quest counts as today's no_ender. An ender that stands there and refuses the bot is no_ender at once
// and ends the count. The hold and the count are one entry of the book of failures (FailureBook.h, EnderAway), which
// leaves with its quest (a hand-in takes it from the log)
namespace Planner::QuestAway
{
enum class Verdict : std::uint8_t
{
    Away,    // no living ender: the order ends ender_away, the quest is held
    NoEnder  // an ender stands and refused, or the third away in a row: today's no_ender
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

// The bot found `quest`'s ender at the end of the look. holdMs: how long the spawn's respawn is still pending (none:
// a living ender stands there, so the hand-in was refused). Away holds the quest for the respawn; the third in a row,
// and a refusal, end the count and say no_ender
inline Judged Judge(GoalApply::BotGoals& goals, std::uint32_t quest, std::uint8_t level, std::uint64_t nowMs,
                    std::optional<std::uint64_t> holdMs)
{
    namespace FB = FailureBook;
    FB::Subject const subject{FB::SubjectKind::Quest, quest};
    Judged judged;
    if (holdMs)
    {
        FB::Added const added =
            GoalApply::NoteQuestFailure(goals, quest, FB::Cause::EnderAway, level, nowMs, nowMs + *holdMs);
        judged.strikes = added.repeats + 1;
        if (!added.giveUp)
        {
            judged.verdict = Verdict::Away;
            return judged;
        }
    }
    else
        for (FB::Entry const& entry : goals.failures.entries)
            if (entry.subject == subject && entry.cause == FB::Cause::EnderAway &&
                FB::PhaseOf(entry, level, nowMs) != FB::Phase::Gone)
                judged.strikes = entry.repeats + 1;
    FB::Success(goals.failures, subject, FB::Question::HandIn);
    return judged;
}
}  // namespace Planner::QuestAway

#endif
