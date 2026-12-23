/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBANKCOMMANDS_H
#define _PLAYERBOT_GUILDBANKCOMMANDS_H

class ChatHandler;

// Console and GM commands of the guild bank's visit (guilds WGU2b, GuildBankVisit.h), on the world thread between the
// map updates. A member is an online bot of the guild
namespace BankMail
{
// playerbots guild bank visit <bot>: the visit of the nearest guild vault, at most the visit commands' reach away
bool HandleGuildBankVisitCommand(ChatHandler* handler, char const* args);
// Fixture: playerbots guild bank ask <bot> <items>: the chat command `gb` as its master would give it
bool HandleGuildBankAskCommand(ChatHandler* handler, char const* args);
// Fixture: playerbots guild bank tab <member> [slots=N] [rights=put|view|none]: the guild gets its next bank tab
// (paid with granted money), and every rank below the leader's these rights in every tab (first: put, 10 slots a day)
bool HandleGuildBankTabCommand(ChatHandler* handler, char const* args);
// Fixture: playerbots guild bank fill <member> <entry> [stacks=N] [units=N] [tab=N]: new items into the bank
bool HandleGuildBankFillCommand(ChatHandler* handler, char const* args);
// Test check: playerbots guild bank check <member> [tabs=N] [money=N] [gifts=N] [slots=N] [taken=N] [<entry>=N]
// [bags:<entry>=N] [marked:<entry>=N] [all:<entry>=N]: the bank's units of an item, the member's (worn, bags, own
// bank), its marked ones, and those of the bank and all online members. money: the guild's copper; gifts: what the
// online members gave since they logged in; slots: the stacks the core lets the member take today from the last tab
// (none of a leader's: no limit). Answers `FIXTURE check <member>: ok|gap, ..`
bool HandleGuildBankCheckCommand(ChatHandler* handler, char const* args);
}  // namespace BankMail

#endif
