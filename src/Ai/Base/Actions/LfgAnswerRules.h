/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LFGANSWERRULES_H
#define PLAYERBOTS_LFGANSWERRULES_H

#include <cstdint>

// A bot's answer to a proposal of the dungeon finder. Header-only so tests/lfg-answer-selftest.cpp checks the same
// code the server runs.
namespace LfgAnswerRules
{
// A proposal lives 40 s (LFG_TIME_PROPOSAL); a bot in a fight declines this long after it came
constexpr std::uint32_t PROPOSAL_WAIT_SECONDS = 30;

enum class Answer
{
    Wait,
    Accept,
    Decline
};

// canAccept: neither in a fight nor dead. silent: the proposal is for its own group that queues again. waited: the
// seconds since the proposal came
inline Answer AnswerProposal(bool canAccept, bool silent, std::uint32_t waited)
{
    if (canAccept)
        return Answer::Accept;

    // Of a silent proposal it counts as accepted already: its no would end it for the others
    if (silent || waited < PROPOSAL_WAIT_SECONDS)
        return Answer::Wait;

    return Answer::Decline;
}
}  // namespace LfgAnswerRules

#endif
