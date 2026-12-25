/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "GuildBankCommands.h"
#include "GuildBankReport.h"
#include "GuildBook.h"
#include "GuildOrderPerson.h"
#include "GuildOrderWish.h"
#include "ScriptMgr.h"

using namespace Acore::ChatCommands;

class playerbots_guild_commandscript : public CommandScript
{
public:
    playerbots_guild_commandscript() : CommandScript("playerbots_guild_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        // Guilds WGU2b: the guild's bank. The report by guild name and check read; the others change the world
        static ChatCommandTable playerbotsGuildBankCommandTable = {
            {"visit", BankMail::HandleGuildBankVisitCommand, SEC_GAMEMASTER, Console::Yes},
            {"ask", BankMail::HandleGuildBankAskCommand, SEC_GAMEMASTER, Console::Yes},
            {"tab", BankMail::HandleGuildBankTabCommand, SEC_GAMEMASTER, Console::Yes},
            {"fill", BankMail::HandleGuildBankFillCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", BankMail::HandleGuildBankCheckCommand, SEC_PLAYER, Console::Yes},
            {"", HandleGuildBankCommand, SEC_PLAYER, Console::Yes},
        };

        // Guilds WGU4c: the members' orders; ask, person and age are fixtures, list reads
        static ChatCommandTable playerbotsGuildOrderCommandTable = {
            {"ask", Guilds::HandleOrderAskCommand, SEC_GAMEMASTER, Console::Yes},
            {"person", Guilds::HandleOrderPersonCommand, SEC_GAMEMASTER, Console::Yes},
            {"list", Guilds::HandleOrderListCommand, SEC_PLAYER, Console::Yes},
            {"age", Guilds::HandleOrderAgeCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Guilds WGU1b: the guild book. list, show and check read; the others are fixtures that change the world
        static ChatCommandTable playerbotsGuildCommandTable = {
            {"list", GuildBook::HandleListCommand, SEC_PLAYER, Console::Yes},
            {"show", GuildBook::HandleShowCommand, SEC_PLAYER, Console::Yes},
            {"check", GuildBook::HandleCheckCommand, SEC_PLAYER, Console::Yes},
            {"bank", playerbotsGuildBankCommandTable},
            {"order", playerbotsGuildOrderCommandTable},
            {"found", GuildBook::HandleFoundCommand, SEC_GAMEMASTER, Console::Yes},
            {"join", GuildBook::HandleJoinCommand, SEC_GAMEMASTER, Console::Yes},
            {"leave", GuildBook::HandleLeaveCommand, SEC_GAMEMASTER, Console::Yes},
            {"aim", GuildBook::HandleAimCommand, SEC_GAMEMASTER, Console::Yes},
            {"reserve", GuildBook::HandleReserveCommand, SEC_GAMEMASTER, Console::Yes},
            {"recruit", GuildBook::HandleRecruitCommand, SEC_GAMEMASTER, Console::Yes},
            {"target", GuildBook::HandleTargetCommand, SEC_GAMEMASTER, Console::Yes},
            {"age", GuildBook::HandleAgeCommand, SEC_GAMEMASTER, Console::Yes},
            {"away", GuildBook::HandleAwayCommand, SEC_GAMEMASTER, Console::Yes},
            {"review", GuildBook::HandleReviewCommand, SEC_GAMEMASTER, Console::Yes},
            {"event", GuildBook::HandleEventCommand, SEC_GAMEMASTER, Console::Yes},
            {"charter", GuildBook::HandleCharterCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"guild", playerbotsGuildCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }
};

void AddPlayerbotsGuildCommandscript() { new playerbots_guild_commandscript(); }
