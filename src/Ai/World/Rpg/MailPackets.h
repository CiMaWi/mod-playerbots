/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MAILPACKETS_H
#define _PLAYERBOT_MAILPACKETS_H

#include "Define.h"
#include "MailRules.h"
#include "ObjectGuid.h"

class Player;

namespace Guilds
{
struct SplitOff;
}

// The client packets of a mailbox, queued on the bot's session (it takes ownership); the world thread runs the handler
// when it drains the session. Each returns false without a session; none calls a handler.
namespace BankMail
{
bool QueueMarkRead(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueTakeMoney(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueTakeItem(Player* bot, ObjectGuid const& mailbox, uint32 mailId, uint32 itemLowGuid);
bool QueueDelete(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueReturn(Player* bot, ObjectGuid const& mailbox, uint32 mailId);
bool QueueMailStep(Player* bot, ObjectGuid const& mailbox, Step const& step);
bool QueueSend(Player* bot, ObjectGuid const& mailbox, MailSendOrder const& order);
// Before a mail, which takes whole stacks: a part of a bag stack onto an empty slot
bool QueueSplit(Player* bot, Guilds::SplitOff const& split);
}  // namespace BankMail

#endif
