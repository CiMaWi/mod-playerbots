/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Chat.h"
#include "CommandShared.h"
#include "EncounterBook.h"
#include "EncounterGateCheck.h"
#include "ScriptMgr.h"

using namespace Acore::ChatCommands;

class playerbots_encounter_commandscript : public CommandScript
{
public:
    playerbots_encounter_commandscript() : CommandScript("playerbots_encounter_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        // PvE development WPE21: the encounters a person cleared; list prints the opened ones only
        static ChatCommandTable playerbotsEncounterCommandTable = {
            {"list", EncounterBook::HandleListCommand, SEC_PLAYER, Console::Yes},
            {"learn", EncounterBook::HandleLearnCommand, SEC_GAMEMASTER, Console::Yes},
            {"forget", EncounterBook::HandleForgetCommand, SEC_GAMEMASTER, Console::Yes},
            // WPE22: read only, but they read bots' engines, which only the world thread's console may
            {"check", EncounterGateCheck::HandleCheckCommand, SEC_CONSOLE, Console::Yes},
            {"bot", EncounterGateCheck::HandleBotCommand, SEC_CONSOLE, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"encounter", playerbotsEncounterCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }
};

void AddPlayerbotsEncounterCommandscript() { new playerbots_encounter_commandscript(); }
