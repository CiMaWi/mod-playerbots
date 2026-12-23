/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MAILVISIT_H
#define _PLAYERBOT_MAILVISIT_H

#include <optional>
#include <string>

#include "Define.h"
#include "MailRules.h"
#include "ObjectGuid.h"
#include "Visit.h"
#include "VisitLifecycle.h"

class Player;
class PlayerbotAI;

// A persistent bot's mailbox visit (bank-mail plan, PLAN §3.3): walk into reach of the mailbox, take what the mail
// rules (MailRules.h) say one step at a time, wait for each answer, finish. Every step is a client packet queued on
// the bot's session; the world thread runs its handler when it drains the session (PlayerbotHolder::HandleBotPackets,
// after the map updates), so the answer shows in the mail list from the bot's next tick on. A kind of the visit driver
// (Visit.h): the lifecycle is PlayerbotAI::bankMail.visit, the mail's own data PlayerbotAI::bankMail.mailData
// (BankMailState.h); every end writes its row (VisitLifecycle.h).
//
// Used unchanged by the chat command (MailAction) and the trips (signatures kept stable):
//   bool QueueMarkRead(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
//   bool QueueTakeMoney(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
//   bool QueueTakeItem(Player* bot, ObjectGuid const& mailbox, uint32 mailId, uint32 itemLowGuid);
//   bool QueueDelete(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
//   bool QueueMailStep(Player* bot, ObjectGuid const& mailbox, Step const& step);
//   std::optional<MailboxSpot> FindMailboxSpot(Player* bot, char const*& refusal);
//   bool BeginMailVisit(PlayerbotAI* botAI, MailboxSpot const& spot, MailSendOrder const* send = nullptr);
// The visit is stepped by the visit driver (Visit.h StepVisit) through `new rpg visit`.
// Each Queue* returns false without a session; none calls a handler, and none reads the mail list.
//
// Guilds WGU4a: a visit can carry one mail to send. It goes after the takes (their money may pay the postage), is
// checked by JudgeSend, tried once, and read back from the bags and the purse. Its end is one `mail` decision row of
// choice `send` and BotBankMail::lastSend, whatever ended the visit.
//
// Guilds WGU4c: then the mails the bot owes for its guild orders, each with the same check and row (GuildOrderWork.h).
// A mail takes whole stacks, so a stack may be split before one. A mail of materials for an order that is over goes
// back to its sender unopened.
namespace BankMail
{
// A mailbox's spawn: the planner's service index entry nearest the bot on its map (no entry: the mailbox is looked
// for by its type)
using MailboxSpot = VisitSpot;

// The client packets of a mailbox, queued on the bot's session (it takes ownership)
bool QueueMarkRead(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueTakeMoney(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueTakeItem(Player* bot, ObjectGuid const& mailbox, uint32 mailId, uint32 itemLowGuid);
bool QueueDelete(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueReturn(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueMailStep(Player* bot, ObjectGuid const& mailbox, Step const& step);

// World thread or the bot's map thread: the nearest mailbox spawn on the bot's map; refusal names why there is none
std::optional<MailboxSpot> FindMailboxSpot(Player* bot, char const*& refusal);
// The nearest mailbox spawn within yards of a place (an errand stop's own mailbox); distance is from the bot
std::optional<MailboxSpot> MailboxSpotNear(Player* bot, uint32 mapId, float x, float y, float z, float yards);
// World thread or the bot's map thread: starts a visit to the spot; false while a visit of any kind runs (the order is
// then not taken, and lastSend stays as it was)
bool BeginMailVisit(PlayerbotAI* botAI, MailboxSpot const& spot, MailSendOrder const* send = nullptr);

// Visits started and ended since the server start, by how they ended (any thread)
std::string MailVisitCounters();
}  // namespace BankMail

#endif
