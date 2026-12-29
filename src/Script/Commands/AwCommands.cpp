/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <string_view>

#include "Awareness.h"
#include "AwarenessRedirect.h"
#include "AwarenessWalk.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "PlayerbotAI.h"
#include "ScriptMgr.h"
#include "Steering.h"

using namespace Acore::ChatCommands;

class playerbots_aw_commandscript : public CommandScript
{
public:
    playerbots_aw_commandscript() : CommandScript("playerbots_aw_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        // Awareness AW3: a bot's picture (look), a test's check of it and the counters (stats). look and check show
        // what stands around any bot, players of the other faction too, so they are for game masters
        static ChatCommandTable playerbotsAwCommandTable = {
            {"look", HandleAwLookCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", HandleAwCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"stats", HandleAwStatsCommand, SEC_PLAYER, Console::Yes},
            {"judge", HandleAwJudgeCommand, SEC_GAMEMASTER, Console::Yes},
            {"worth", HandleAwWorthCommand, SEC_GAMEMASTER, Console::Yes},
            {"safe", HandleAwSafeCommand, SEC_GAMEMASTER, Console::Yes},
            {"danger", HandleAwDangerCommand, SEC_PLAYER, Console::Yes},
            {"way", HandleAwWayCommand, SEC_GAMEMASTER, Console::Yes},
            {"ways", HandleAwWaysCommand, SEC_GAMEMASTER, Console::Yes},
            {"term", HandleAwTermCommand, SEC_GAMEMASTER, Console::Yes},
            {"walk", HandleAwWalkCommand, SEC_GAMEMASTER, Console::Yes},
            {"redirect", HandleAwRedirectCommand, SEC_GAMEMASTER, Console::Yes},
            {"steer", HandleAwSteerCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"aw", playerbotsAwCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }

    // `playerbots aw look <bot> [target=<..>]`: the bot's picture, rebuilt first when it is older than its age, and
    // who would join the target. The world thread runs commands between map updates, so the bot's AI is read here
    static bool HandleAwLookCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleLookCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw check <bot> <wants>`: a test's verdict on the picture (FIXTURE check line), the listing to the log
    static bool HandleAwCheckCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleCheckCommand(handler, botAI, std::string_view(rest));
    }

    static bool HandleAwStatsCommand(ChatHandler* handler) { return Awareness::HandleStatsCommand(handler); }

    // `playerbots aw judge <bot> point <x> <y> <z> [expect=..]` (AW7): who reaches that point of the bot's map
    static bool HandleAwJudgeCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleJudgeCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw worth <bot> [reset [<fight seconds>]]` (AY7): the worth it fights with, and what it has learned
    // forgotten; its own fight time is then the first fight's, or the one given (water-movement WM17b)
    static bool HandleAwWorthCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleWorthCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw safe <bot> <radius> [expect=..]` (AW7): where within the radius of the bot nobody reaches
    static bool HandleAwSafeCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleSafeCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw danger [<player>] | <map> <x> <y> <z> <side> <level>` (AW36b): the known danger of a place, from
    // the world data; naming another player is for game masters (the handler checks)
    static bool HandleAwDangerCommand(ChatHandler* handler, Tail rest)
    {
        return Awareness::HandleDangerCommand(handler, std::string_view(rest));
    }

    // `playerbots aw way <bot> <map> <x> <y> <z> [expect=..]` (AW37a): the way the search answers for the bot now and
    // its danger
    static bool HandleAwWayCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleWayCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw ways <side> <level> | all` (AW37a): the capitals' ways to the hubs a level plays, judged; the
    // world thread waits for its searches
    static bool HandleAwWaysCommand(ChatHandler* handler, Tail rest)
    {
        return Awareness::HandleWaysCommand(handler, std::string_view(rest));
    }

    // `playerbots aw term off|on` (AW37a): the route search's danger term off or on again
    static bool HandleAwTermCommand(ChatHandler* handler, Tail rest)
    {
        return Awareness::HandleTermCommand(handler, std::string_view(rest));
    }

    // `playerbots aw walk <bot> away <yd> | to <x> <y> <z>` (tests, AW16): the bot walks away from its fight under the
    // constraint passive; its Mark rows walk_* say what its chasers did (AwarenessWalk.h)
    static bool HandleAwWalkCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && AwarenessWalk::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw redirect <bot> <interval ms> <course> ..` (tests, awareness-2 AS1): the scripted mover replaces
    // the bot's movement order every interval along a course; its Mark rows redirect_* (AwarenessRedirect.h)
    static bool HandleAwRedirectCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && AwarenessRedirect::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw steer <bot> [clear | set [once <ms>] <item> ..]` (tests, awareness-2 AS5b): the steering layer's
    // test source; with no verb a print of the bot's list, report and counters (Steering.h)
    static bool HandleAwSteerCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Steering::HandleCommand(handler, botAI, std::string_view(rest));
    }
};

void AddPlayerbotsAwCommandscript() { new playerbots_aw_commandscript(); }
