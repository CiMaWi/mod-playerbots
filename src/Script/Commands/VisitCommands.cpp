/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BankCommands.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "CraftCommands.h"
#include "MailCommands.h"
#include "ScriptMgr.h"

using namespace Acore::ChatCommands;

class playerbots_visit_commandscript : public CommandScript
{
public:
    playerbots_visit_commandscript() : CommandScript("playerbots_visit_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable playerbotsMailCommandTable = {
            {"status", BankMail::HandleMailStatusCommand, SEC_PLAYER, Console::Yes},
            {"visit", BankMail::HandleMailVisitCommand, SEC_GAMEMASTER, Console::Yes},
            {"send", BankMail::HandleMailSendCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsBankCommandTable = {
            {"status", BankMail::HandleBankStatusCommand, SEC_PLAYER, Console::Yes},
            {"visit", BankMail::HandleBankVisitCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Test commands that make a bot cast (professions WR7): GM only, the counters line too
        static ChatCommandTable playerbotsCraftCommandTable = {
            {"visit", BankMail::HandleCraftVisitCommand, SEC_GAMEMASTER, Console::Yes},
            {"process", BankMail::HandleCraftProcessCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"mail", playerbotsMailCommandTable},
            {"bank", playerbotsBankCommandTable},
            {"craft", playerbotsCraftCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }
};

void AddPlayerbotsVisitCommandscript() { new playerbots_visit_commandscript(); }
