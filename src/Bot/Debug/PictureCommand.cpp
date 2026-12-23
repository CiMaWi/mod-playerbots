/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PictureCommand.h"

#include <array>
#include <sstream>
#include <string>

#include "Chat.h"
#include "EnemyPicture.h"
#include "ObjectAccessor.h"
#include "Playerbots.h"

namespace PictureCommand
{
namespace
{
using namespace EnemyPictureRules;

constexpr std::array<char const*, TOOL_KINDS> KIND_NAMES = {
    "interrupt", "silence", "stun",    "fear",  "disorient", "root",      "snare",      "closer", "escape", "stealth",
    "immunity",  "defence", "breakcc", "burst", "disarm",    "stopspell", "manaattack", "reset",  "horror", "charm"};
constexpr std::array<char const*, EnemyHabitRules::HABITS> HABIT_NAMES = {"defends_early", "holds_defence",
                                                                          "breaks_stun", "interrupts", "chases"};
constexpr std::array<char const*, 3> TENDENCY_NAMES = {"usual", "seldom", "often"};
constexpr std::array<char const*, 4> STYLE_NAMES = {"unknown", "melee", "ranged", "healer"};

std::string NamesOf(uint32 kinds)
{
    std::string names;
    for (std::size_t i = 0; i < TOOL_KINDS; ++i)
        if (kinds & (1u << i))
            names += (names.empty() ? "" : ",") + std::string(KIND_NAMES[i]);
    return names.empty() ? "-" : names;
}
}  // namespace

bool HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string botName;
    std::string enemyName;
    if (!(in >> botName >> enemyName))
    {
        handler->SendErrorMessage("Usage: playerbots picture <bot> <enemy player>");
        return false;
    }

    Player* const bot = ObjectAccessor::FindPlayerByName(botName);
    Player* const enemy = ObjectAccessor::FindPlayerByName(enemyName);
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI || !enemy || !enemy->IsInMap(bot))
    {
        handler->SendErrorMessage("PICTURE: needs a bot and a player on its map");
        return false;
    }

    Kinds const kinds = EnemyPicture::KindsOf(botAI, enemy);
    uint8 const hurts = EnemyPicture::HurtsOf(botAI, enemy);
    std::string back;
    for (std::size_t i = 0; i < TOOL_KINDS; ++i)
        if (Back const seen = EnemyPicture::BackOf(botAI, enemy, 1u << i); seen.known)
            back += Acore::StringFormat(" {}={}..{}", KIND_NAMES[i], seen.earliestMs, seen.latestMs);
    std::string habits;
    for (std::size_t i = 0; i < EnemyHabitRules::HABITS; ++i)
    {
        EnemyHabitRules::Habit const habit = static_cast<EnemyHabitRules::Habit>(i);
        EnemyHabitRules::Moments const seen = EnemyPicture::MomentsOf(botAI, enemy, habit);
        habits += Acore::StringFormat(
            " {}={}/{}:{}", HABIT_NAMES[i], seen.did, seen.seen,
            TENDENCY_NAMES[static_cast<std::size_t>(EnemyPicture::TendencyOf(botAI, enemy, habit))]);
    }
    handler->PSendSysMessage(
        "PICTURE {} of {}: style {} hurts {} locked {} may {} ready {} spent {} back{} habits{}", bot->GetName(),
        enemy->GetName(), STYLE_NAMES[static_cast<std::size_t>(EnemyPicture::StyleOf(botAI, enemy))],
        hurts ? std::string(hurts & PHYSICAL ? "p" : "") + (hurts & MAGIC ? "m" : "") : std::string("-"),
        EnemyPicture::LockedSchools(botAI, enemy), NamesOf(kinds.may), NamesOf(kinds.ready), NamesOf(kinds.spent),
        back.empty() ? " -" : back, habits);
    return true;
}
}  // namespace PictureCommand
