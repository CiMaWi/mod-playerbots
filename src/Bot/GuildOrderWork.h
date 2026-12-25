/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERWORK_H
#define _PLAYERBOT_GUILDORDERWORK_H

#include <optional>
#include <vector>

#include "BankMailTypes.h"
#include "Define.h"
#include "GuildOrderLegs.h"

class Player;
class PlayerbotAI;
struct Mail;

// A bot's part of its open guild orders (rules GuildOrderLegs.h): what it owes by mail, what it crafts, and what the
// mails of its orders mean. All of it reads the bags and the mail list: the bot's own map thread inside its AI update,
// or the world thread between the map updates. Cheap for a bot without an order: a view lookup
namespace Guilds
{
struct SplitOff
{
    uint32 guid = 0;  // the stack
    uint32 units = 0;
    uint8 fromBag = 0;
    uint8 fromSlot = 0;
    uint8 toBag = 0;
    uint8 toSlot = 0;
};

// A mail the bot owes: ready to send, or a stack to split before it
struct OrderMail
{
    uint32 order = 0;
    BankMail::MailSendOrder send;
    std::optional<SplitOff> split;
};

// At the mailbox: the first mail owed that is not one of `tried`, and that the bags and the purse allow now. A sponsor
// that may not pay its gift of gold any more gives it up here
std::optional<OrderMail> NextOrderMail(PlayerbotAI* botAI, std::vector<uint32> const& tried);
// The bot has something to do at a mailbox for an order: a mail owed, or an unopened one of an order in its box
bool HasOrderMail(PlayerbotAI* botAI);
// The units of an item in the bags that may go into the mail of the bot's order to `receiver` (its other end)
uint32 MailUnitsFor(PlayerbotAI* botAI, uint32 order, uint32 receiver, uint32 entry);
// The units of an item in the bags that a mail takes: neither bound nor a bag in use
uint32 MailableInBags(Player const* bot, uint32 entry);
// A send of the bot's order mail is through: its word goes to the guild book
void NoteOrderSend(PlayerbotAI* botAI, BankMail::MailSendOrder const& sent, BankMail::SendWord word);

// What the bot does with a mail in its box; nothing special for one that is no order's
GuildOrderRules::MailRead ReadOrderMail(Player* bot, Mail const* mail);
// At the mailbox: the bot tells what the delivered mails of its orders show. True: one stays closed until its order has
// heard of it, which takes a tick or two; telling it again does no harm
bool TellOrderMails(Player* bot);
// Guilds WGU6g: the mail goes back now, and the person that sent it for an order hears so
void TellReturn(Player* bot, uint32 mailId);

struct OrderCraft
{
    uint32 order = 0;
    uint32 spell = 0;
    uint32 casts = 0;
};
// The orders the bot can work on now, the materials in its bags. One it cannot fill is given up here
std::vector<OrderCraft> OrderCrafts(PlayerbotAI* botAI);
}  // namespace Guilds

#endif
