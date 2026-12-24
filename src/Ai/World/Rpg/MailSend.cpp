/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MailSend.h"

#include <algorithm>
#include <optional>
#include <vector>

#include "BankMailService.h"
#include "BankMailState.h"
#include "EventLog.h"
#include "GameTime.h"
#include "GuildOrderWork.h"
#include "Item.h"
#include "Log.h"
#include "MailPackets.h"
#include "MailRulesInput.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace BankMail
{
void FinishSend(PlayerbotAI* botAI, Player* bot, SendWord word)
{
    MailVisitData& visit = botAI->bankMail.mailData;
    MailSendOrder const& order = *visit.send;
    uint32 const purse = bot->GetMoney();
    uint32 const paid = word == SendWord::Sent && visit.moneyBefore > purse ? visit.moneyBefore - purse : 0;
    botAI->bankMail.lastSend = MailSendResult{.receiver = order.receiver, .word = word, .paid = paid};
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Mail, "send", SendWordOf(word),
                       static_cast<float>(order.money),
                       {{"items", static_cast<float>(order.items.size())},
                        {"postage", static_cast<float>(Postage(order.items.size()))},
                        {"paid", static_cast<float>(paid)}},
                       order.receiver);
    if (word == SendWord::Sent)
        for (WaitingUnits const& sent : visit.sendUnits)
            EventLog::Emit(bot, EventLog::EventType::ItemOut, "mail", sent.entry, sent.units);
    LOG_DEBUG("playerbots", "[Bank mail] {} mail to {}: {}, {} items and {} copper, {} paid", bot->GetName(),
              order.receiverName, SendWordOf(word), order.items.size(), order.money, paid);
    Guilds::NoteOrderSend(botAI, order, word);
    visit.sendAwaited = false;
    visit.sendUnits.clear();
    visit.send.reset();
}

SendWord ReadSend(Player* bot, MailVisitData const& visit)
{
    std::vector<uint32> const& items = visit.send->items;
    auto const gone = std::count_if(items.begin(), items.end(), [bot](uint32 itemGuid)
                                    { return !bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid)); });
    return JudgeSent(static_cast<uint32>(items.size()), static_cast<uint32>(gone), visit.moneyBefore, bot->GetMoney(),
                     SendCost(items.size(), visit.send->money));
}

VisitTurn StartSend(PlayerbotAI* botAI, Player* bot)
{
    MailVisitData& visit = botAI->bankMail.mailData;
    MailSendOrder const& order = *visit.send;
    std::vector<SendItemIn> const items = BuildSendIn(botAI, order);
    SendWord word = JudgeSend(order.receiver != 0, items, order.money, bot->GetMoney());
    if (word == SendWord::None)
    {
        visit.moneyBefore = bot->GetMoney();
        visit.stepTick = static_cast<uint32>(GameTime::GetGameTimeMS().count());
        for (SendItemIn const& item : items)
            visit.sendUnits.push_back({item.entry, item.count});
        visit.sendAwaited = QueueSend(bot, botAI->bankMail.visit.object, order);
        if (visit.sendAwaited)
            return VisitTurn{VisitNext::Await};
        word = SendWord::Core;
    }
    // Another guild order's mail may follow a refused one
    bool const ordered = order.order != 0;
    FinishSend(botAI, bot, word);
    return ordered ? VisitTurn{VisitNext::Pending} : VisitTurn{VisitNext::End, VisitEnd::Done};
}

VisitTurn StartOrderMail(PlayerbotAI* botAI, Player* bot)
{
    MailVisitData& visit = botAI->bankMail.mailData;
    std::optional<Guilds::OrderMail> const next = Guilds::NextOrderMail(botAI, visit.ordersTried);
    if (!next)
        return VisitTurn{VisitNext::End, VisitEnd::Done};
    if (next->split)
    {
        Item const* stack = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(next->split->guid));
        if (stack && QueueSplit(bot, *next->split))
        {
            visit.splitGuid = next->split->guid;
            visit.splitOrder = next->order;
            visit.splitBefore = stack->GetCount();
            visit.stepTick = static_cast<uint32>(GameTime::GetGameTimeMS().count());
            return VisitTurn{VisitNext::Await};
        }
        visit.ordersTried.push_back(next->order);
        return VisitTurn{VisitNext::Pending};
    }
    visit.ordersTried.push_back(next->order);
    visit.send = next->send;
    return StartSend(botAI, bot);
}

// The awaited split: a stack the core did not split would be asked again and again, so its order waits for a later
// visit
void TakeSplit(Player* bot, MailVisitData& visit)
{
    Item const* stack = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(visit.splitGuid));
    if (!stack || stack->GetCount() >= visit.splitBefore)
        visit.ordersTried.push_back(visit.splitOrder);
    visit.splitGuid = 0;
}
}  // namespace BankMail
