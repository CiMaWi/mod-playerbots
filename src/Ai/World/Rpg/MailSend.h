/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MAILSEND_H
#define _PLAYERBOT_MAILSEND_H

#include "BankMailTypes.h"
#include "MailRules.h"
#include "Visit.h"

class Player;
class PlayerbotAI;

// The mails a visit sends after its takes (guilds WGU4a, WGU4c; MailVisit.h says when): the one it was given, then
// those the bot owes for its guild orders. The bot's own map thread inside its AI update, but FinishSend, which the
// visit's end also calls from the world thread.
namespace BankMail
{
struct MailVisitData;

// The visit's mail, once nothing is left to take: queued, or refused with its row
VisitTurn StartSend(PlayerbotAI* botAI, Player* bot);
// The next mail the bot owes for a guild order: sent, or a stack split for it; none: the visit is done
VisitTurn StartOrderMail(PlayerbotAI* botAI, Player* bot);
// The answers, once the drain ran: of the queued send, and of the split
SendWord ReadSend(Player* bot, MailVisitData const& visit);
void TakeSplit(Player* bot, MailVisitData& visit);
// The mail is through: its row, the items that left, and the result its caller reads
void FinishSend(PlayerbotAI* botAI, Player* bot, SendWord word);
}  // namespace BankMail

#endif
