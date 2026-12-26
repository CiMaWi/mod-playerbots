/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PURSUITRULES_H
#define _PLAYERBOT_PURSUITRULES_H

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>

#include "StatusEndTypes.h"

// The words a quest is given up with, and which ends of an order give one up (questing WT35c, WQ19). Pure, for the
// selftest (tests/quest-pursuit-selftest.cpp)
namespace Pursuit
{
// The give-up's cause words (the failure row's source). TIMEOUT stands in old rows only, as no_place, no_target and
// locked do: no quest is worked without an order any more (consolidation-4 CN25h)
constexpr char const* TIMEOUT = "timeout";    // a time without progress
constexpr char const* NO_ENDER = "no_ender";  // no ender the bot can use
// A planned take that ended without the accept (questing WQ18c, WQ.44 item 2; QuestLog::CANNOT_TAKE is this word)
constexpr char const* CANNOT_TAKE = "cannot_take";

// What a give-up counts in the quest statistics (PlayerbotAI::RecordQuestAbandoned; questing WQ43, L8): a failed
// hand-in is a quest that could not be turned in; a take the game refused (cannot_take) counts no abandon, for the
// quest was never in the log; any other cause is one abandoned without progress
enum class AbandonCount : std::uint8_t
{
    None,
    CannotTurnIn,
    NoProgress
};

inline AbandonCount AbandonOf(char const* cause)
{
    std::string_view const text = cause ? std::string_view(cause) : std::string_view();
    if (text == CANNOT_TAKE)
        return AbandonCount::None;
    return text == NO_ENDER ? AbandonCount::CannotTurnIn : AbandonCount::NoProgress;
}

constexpr std::string_view GIVE_UP_PREFIXES[] = {"unsupported:", "refused:"};

// The words of a use that really fails (the executor's use ends, QuestUseExecRules.h): its item or its spell is
// missing, the game refused it, or the executor has no way to do it
constexpr std::string_view USE_FAIL_WORDS[] = {"no_item", "no_spell"};

inline bool IsUseFailWord(char const* word)
{
    if (!word)
        return false;
    std::string_view const text(word);
    return std::find(std::begin(USE_FAIL_WORDS), std::end(USE_FAIL_WORDS), text) != std::end(USE_FAIL_WORDS) ||
           std::any_of(std::begin(GIVE_UP_PREFIXES), std::end(GIVE_UP_PREFIXES),
                       [text](std::string_view prefix) { return text.starts_with(prefix); });
}

// Whether an order's end writes its failure row at the status door (questing WQ19b, WQ.43 point 6): a target that is
// not there writes none. Only no_ender does, the failed hand-in, and an order given up with a use's word (WQ19a; a
// need closed for its use wrote its row at the close, CloseWorked)
inline bool WritesFailure(StatusEnd::Outcome outcome, char const* word)
{
    return word &&
           (std::string_view(word) == NO_ENDER || (outcome == StatusEnd::Outcome::Abandoned && IsUseFailWord(word)));
}
}  // namespace Pursuit

#endif
