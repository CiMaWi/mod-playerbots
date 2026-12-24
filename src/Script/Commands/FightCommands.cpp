/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <string_view>

#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "FightListValue.h"
#include "PlayerbotAI.h"
#include "PvpFlag.h"
#include "PvpPlace.h"
#include "PvpThreat.h"
#include "ScriptMgr.h"
#include "WorldPvp.h"

using namespace Acore::ChatCommands;

class playerbots_fight_commandscript : public CommandScript
{
public:
    playerbots_fight_commandscript() : CommandScript("playerbots_fight_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        // World PvP (WP23): enthusiasm shows a bot's value and thresholds and sets the value. list (VW5): who is in a
        // bot's fight, with the names of players around it, so it is for game masters. flag (WP58): the bot's PvP flag
        // and why; it also raises the flag for a test, and the bot's own choice (WP59). threats (WP66): which enemy
        // players around the bot it keeps away from
        static ChatCommandTable playerbotsFightCommandTable = {
            {"enthusiasm", HandleFightEnthusiasmCommand, SEC_GAMEMASTER, Console::Yes},
            {"list", HandleFightListCommand, SEC_GAMEMASTER, Console::Yes},
            {"flag", HandleFightFlagCommand, SEC_GAMEMASTER, Console::Yes},
            {"threats", HandleFightThreatsCommand, SEC_GAMEMASTER, Console::Yes},
            {"place", HandleFightPlaceCommand, SEC_PLAYER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"fight", playerbotsFightCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }

    // `playerbots fight enthusiasm <bot> [set|rise <0..100>]`: the bot's enthusiasm, its thresholds and the cached
    // terms; `set` and `rise` write the value (a cheat). The world thread runs commands between map updates, so the
    // bot's AI is read and written here directly
    static bool HandleFightEnthusiasmCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleEnthusiasmCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight list <bot> [expect=..]` (VW5): who is in the bot's fight and why (FightListValue.h)
    static bool HandleFightListCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && FightListValue::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight flag <bot> [test|willing on|off] | clear | expire` (WP58): the bot's PvP flag, its reasons and
    // timer (PvpFlag.h)
    static bool HandleFightFlagCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleFlagCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight threats <bot> [expect=..]` (WP66): the enemy players the bot sees and what each is to it
    // (PvpThreat.h)
    static bool HandleFightThreatsCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleThreatsCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight place <bot> [expect=elsewhere]` (WP68): the grounds the bot gave up (PvpPlace.h)
    static bool HandleFightPlaceCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandlePlaceCommand(handler, botAI, std::string_view(rest));
    }
};

void AddPlayerbotsFightCommandscript() { new playerbots_fight_commandscript(); }
