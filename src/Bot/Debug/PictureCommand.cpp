/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PictureCommand.h"

#include <array>
#include <map>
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

// Every bot's counts together, by the enemy's class: what players do in general (EnemyHabitRules::USUAL_PCT), and how
// many of the enemies met are told apart from it
bool ShowHabits(ChatHandler* handler)
{
    struct Sum
    {
        uint32 did = 0;
        uint32 seen = 0;
        uint32 pages = 0;  // with moments enough to tell
        uint32 told = 0;
    };
    std::map<uint8, std::array<Sum, EnemyHabitRules::HABITS>> sums;  // by class, 0: all
    for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
    {
        PlayerbotAI* const botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
        if (!botAI || !botAI->enemyPicture)
            continue;
        for (EnemyHabitRules::Player const& page : botAI->enemyPicture->habits.players)
        {
            Player const* const enemy =
                page.guid ? ObjectAccessor::FindConnectedPlayer(ObjectGuid(page.guid)) : nullptr;
            if (!enemy)
                continue;
            for (std::size_t i = 0; i < EnemyHabitRules::HABITS; ++i)
                for (uint8 const of : {static_cast<uint8>(0), enemy->getClass()})
                {
                    Sum& sum = sums[of][i];
                    sum.did += page.habits[i].did;
                    sum.seen += page.habits[i].seen;
                    sum.pages += page.habits[i].seen >= EnemyHabitRules::MOMENTS_MIN;
                    sum.told += EnemyHabitRules::TendencyOf(&page, static_cast<EnemyHabitRules::Habit>(i)) !=
                                EnemyHabitRules::Tendency::AsAnybody;
                }
        }
    }
    for (auto const& [of, habits] : sums)
    {
        std::string line;
        for (std::size_t i = 0; i < EnemyHabitRules::HABITS; ++i)
            line += Acore::StringFormat(" {}={}/{} told {}/{}", HABIT_NAMES[i], habits[i].did, habits[i].seen,
                                        habits[i].told, habits[i].pages);
        handler->PSendSysMessage("HABITS class {}:{}", of, line);
    }
    return true;
}
}  // namespace

bool HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string botName;
    std::string enemyName;
    if (in >> botName && botName == "habits")
        return ShowHabits(handler);
    if (!(in >> enemyName))
    {
        handler->SendErrorMessage("Usage: playerbots picture <bot> <enemy player> | habits");
        return false;
    }

    Player* const bot = ObjectAccessor::FindPlayerByName(botName);
    Player* const enemy = ObjectAccessor::FindPlayerByName(enemyName);
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI || !enemy)
    {
        handler->SendErrorMessage("PICTURE: needs a bot and a player in the world");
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
