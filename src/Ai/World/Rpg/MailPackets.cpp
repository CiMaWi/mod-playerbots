/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MailPackets.h"

#include <string>

#include "EarnFeed.h"
#include "GuildOrderWork.h"
#include "Mail.h"
#include "Opcodes.h"
#include "PlaceFeed.h"
#include "Player.h"
#include "PlayerbotTextMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace BankMail
{
namespace
{
// A mailbox packet: the mailbox guid and the mail id, some with one more uint32
constexpr size_t MAIL_PACKET_BYTES = sizeof(uint64) + sizeof(uint32);

bool Queue(Player* bot, OpcodeClient opcode, ObjectGuid const& mailbox, uint32 mailId, std::optional<uint32> last)
{
    WorldSession* session = bot ? bot->GetSession() : nullptr;
    if (!session)
        return false;

    // QueuePacket takes ownership; the world thread runs the handler when it drains the bot's session
    WorldPacket* packet = new WorldPacket(opcode, MAIL_PACKET_BYTES + (last ? sizeof(uint32) : 0));
    *packet << mailbox << mailId;
    if (last)
        *packet << *last;
    session->QueuePacket(packet);
    return true;
}
}  // namespace

// CMSG_SEND_MAIL as the client writes it (WorldSession::HandleSendMail)
bool QueueSend(Player* bot, ObjectGuid const& mailbox, MailSendOrder const& order)
{
    constexpr size_t SEND_PACKET_BYTES = 256;
    constexpr uint32 DEFAULT_STATIONERY = 41;
    WorldSession* session = bot->GetSession();
    if (!session)
        return false;

    std::string const subject =
        order.subject.empty() ? PlayerbotTextMgr::instance().GetBotTextOrDefault("mail_send_subject", "For you", {})
                              : order.subject;
    WorldPacket* packet = new WorldPacket(CMSG_SEND_MAIL, SEND_PACKET_BYTES);
    *packet << mailbox << order.receiverName << subject << std::string();  // no body
    *packet << DEFAULT_STATIONERY << uint32(0);
    *packet << static_cast<uint8>(order.items.size());
    uint8 slot = 0;
    for (uint32 const itemGuid : order.items)
        *packet << slot++ << ObjectGuid::Create<HighGuid::Item>(itemGuid);
    *packet << order.money << uint32(0);  // no cash on delivery
    *packet << uint64(0) << uint8(0);
    session->QueuePacket(packet);
    return true;
}

static_assert(SEND_ITEMS_MAX == MAX_MAIL_ITEMS);

// CMSG_SPLIT_ITEM as the client writes it: a part of a bag stack onto an empty slot
bool QueueSplit(Player* bot, Guilds::SplitOff const& split)
{
    WorldSession* session = bot->GetSession();
    if (!session)
        return false;

    WorldPacket* packet = new WorldPacket(CMSG_SPLIT_ITEM, 4 * sizeof(uint8) + sizeof(uint32));
    *packet << split.fromBag << split.fromSlot << split.toBag << split.toSlot << split.units;
    session->QueuePacket(packet);
    return true;
}

bool QueueMarkRead(Player* bot, ObjectGuid const& mailbox, uint32 mailId)
{
    return Queue(bot, CMSG_MAIL_MARK_AS_READ, mailbox, mailId, std::nullopt);
}

bool QueueTakeMoney(Player* bot, ObjectGuid const& mailbox, uint32 mailId)
{
    // An auction sale's money is income when the take pays it (economy EC4); the hook does not see the mail
    Mail const* const mail = bot ? bot->GetMail(mailId) : nullptr;
    EarnFeed::NoteTake(bot, mail);
    PlaceFeed::NoteAuctionSale(bot, mail);  // economy EC36b
    return Queue(bot, CMSG_MAIL_TAKE_MONEY, mailbox, mailId, std::nullopt);
}

bool QueueTakeItem(Player* bot, ObjectGuid const& mailbox, uint32 mailId, uint32 itemLowGuid)
{
    return Queue(bot, CMSG_MAIL_TAKE_ITEM, mailbox, mailId, itemLowGuid);
}

bool QueueDelete(Player* bot, ObjectGuid const& mailbox, uint32 mailId)
{
    constexpr uint32 NO_MAIL_TEMPLATE = 0;
    return Queue(bot, CMSG_MAIL_DELETE, mailbox, mailId, NO_MAIL_TEMPLATE);
}

bool QueueReturn(Player* bot, ObjectGuid const& mailbox, uint32 mailId)
{
    WorldSession* session = bot ? bot->GetSession() : nullptr;
    if (!session)
        return false;

    WorldPacket* packet = new WorldPacket(CMSG_MAIL_RETURN_TO_SENDER, MAIL_PACKET_BYTES + sizeof(uint64));
    *packet << mailbox << mailId << uint64(0);  // the sender, which the core reads from the mail
    session->QueuePacket(packet);
    return true;
}

bool QueueMailStep(Player* bot, ObjectGuid const& mailbox, Step const& step)
{
    switch (step.kind)
    {
        case StepKind::MarkRead:
            return QueueMarkRead(bot, mailbox, step.mailId);
        case StepKind::TakeMoney:
            return QueueTakeMoney(bot, mailbox, step.mailId);
        case StepKind::TakeItem:
            return QueueTakeItem(bot, mailbox, step.mailId, step.itemGuid);
        case StepKind::Return:
            return QueueReturn(bot, mailbox, step.mailId);
        default:
            return QueueDelete(bot, mailbox, step.mailId);
    }
}
}  // namespace BankMail
