/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEQUESTREFUSAL_H
#define PLAYERBOTS_BRIDGEQUESTREFUSAL_H

#include <cstddef>
#include <iterator>

#include "BridgeIntentEffect.h"
#include "BridgeTexts.h"
#include "QuestLogRules.h"

// LC33 (LC.62): what accept_quest answers when the quest log's one accept refuses a quest. Pure;
// tests/quest-log-selftest.cpp checks it
namespace PlayerbotBridge
{
struct QuestRefusalRow
{
    Planner::QuestLog::Refusal Rule;
    Refusal Code;
    char const* Sentence;
};

// Indexed by the rule's reason. Game is the game's own no, which the ability asks first
constexpr QuestRefusalRow QuestRefusalRows[] = {
    {Planner::QuestLog::Refusal::None, Refusal::None, ""},
    {Planner::QuestLog::Refusal::Game, Refusal::CannotNow, BridgeTexts::Refusals::CANNOT_NOW},
    {Planner::QuestLog::Refusal::Grey, Refusal::QuestGrey, BridgeTexts::Refusals::QUEST_GREY},
    {Planner::QuestLog::Refusal::Repeats, Refusal::QuestRepeats, BridgeTexts::Refusals::QUEST_REPEATS},
    {Planner::QuestLog::Refusal::HolidayEnded, Refusal::QuestHolidayOver, BridgeTexts::Refusals::QUEST_HOLIDAY_OVER},
    {Planner::QuestLog::Refusal::GivenUp, Refusal::QuestGivenUp, BridgeTexts::Refusals::QUEST_GIVEN_UP},
    {Planner::QuestLog::Refusal::Listed, Refusal::QuestImpossible, BridgeTexts::Refusals::QUEST_IMPOSSIBLE},
    {Planner::QuestLog::Refusal::GreenBesideYellow, Refusal::QuestOutranked, BridgeTexts::Refusals::QUEST_OUTRANKED},
    {Planner::QuestLog::Refusal::Abroad, Refusal::QuestAbroad, BridgeTexts::Refusals::QUEST_ABROAD},
    {Planner::QuestLog::Refusal::CraftChoice, Refusal::QuestCraftChoice, BridgeTexts::Refusals::QUEST_CRAFT_CHOICE}};

constexpr bool QuestRefusalRowsInOrder()
{
    for (std::size_t index = 0; index < std::size(QuestRefusalRows); ++index)
        if (static_cast<std::size_t>(QuestRefusalRows[index].Rule) != index)
            return false;

    return static_cast<std::size_t>(Planner::QuestLog::Refusal::Count) == std::size(QuestRefusalRows);
}
static_assert(QuestRefusalRowsInOrder(), "one row per QuestLog::Refusal, in the enum's order");

constexpr QuestRefusalRow const& QuestRefusalOf(Planner::QuestLog::Refusal reason)
{
    return QuestRefusalRows[static_cast<std::size_t>(reason)];
}

// The answer to an accept: the game's no first, then the log's rule (a call that gives its reason) for a bot it covers,
// for another only a specialisation it did not choose (NewRpgHelpers::SpecialisesUnchosen)
template <typename Rule>
Refusal AcceptAnswer(bool gameTakes, bool keepsLogRule, bool specialisesUnchosen, Rule&& rule)
{
    if (!gameTakes)
        return Refusal::CannotNow;

    if (!keepsLogRule)
        return specialisesUnchosen ? Refusal::QuestCraftChoice : Refusal::None;

    return QuestRefusalOf(rule()).Code;
}
}  // namespace PlayerbotBridge

#endif
