/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MailVisit.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

#include "BankMailConfig.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "EarnFeed.h"
#include "EventLog.h"
#include "GameObject.h"
#include "GameTime.h"
#include "GuildBook.h"
#include "GuildOrderWork.h"
#include "InventorySlots.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "MailRulesInput.h"
#include "Map.h"
#include "Opcodes.h"
#include "PlaceFeed.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace BankMail
{
namespace
{
// The bot looks for the mailbox once it is this close to the spawn (the spawn is the mailbox's own position)
constexpr float MAILBOX_SEARCH_YARDS = 20.0f;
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

bool SameStep(Step const& left, Step const& right)
{
    return left.kind == right.kind && left.mailId == right.mailId && left.itemGuid == right.itemGuid;
}

// Mail list read: the bot's own map thread inside its AI update only (StepVisit; BankMailState.h)
bool StepShows(Player* bot, Step const& step)
{
    Mail const* mail = bot->GetMail(step.mailId);
    if (!mail || mail->state == MAIL_STATE_DELETED)
        return true;

    switch (step.kind)
    {
        case StepKind::MarkRead:
            return (mail->checked & MAIL_CHECK_MASK_READ) != 0;
        case StepKind::TakeMoney:
            return !mail->money;
        case StepKind::TakeItem:
            return std::none_of(mail->items.begin(), mail->items.end(),
                                [&step](MailItemInfo const& info) { return info.item_guid == step.itemGuid; });
        default:
            return false;
    }
}

// The awaited step's answer: a take the list does not show was refused and is left for the rest of the visit
void TakeAnswer(Player* bot, MailVisitData& visit)
{
    Step const& step = visit.awaiting;
    bool const shows = StepShows(bot, step);
    auto verdict = std::find_if(visit.verdicts.begin(), visit.verdicts.end(),
                                [&step](MailVerdict const& known) { return known.mailId == step.mailId; });
    if (step.kind == StepKind::TakeMoney)
    {
        uint32 const gained = bot->GetMoney() > visit.moneyBefore ? bot->GetMoney() - visit.moneyBefore : 0;
        if (!shows)
            visit.options.refusedMoney.push_back(step.mailId);
        visit.moneyTaken = AddSaturating(visit.moneyTaken, gained);
        if (verdict != visit.verdicts.end())
            verdict->moneyTaken = AddSaturating(verdict->moneyTaken, gained);
    }
    else if (step.kind == StepKind::TakeItem)
    {
        if (!shows)
            visit.options.refusedItems.push_back(step.itemGuid);
        else
        {
            ++visit.itemsTaken;
            if (verdict != visit.verdicts.end())
                ++verdict->itemsTaken;
        }
    }
    // The materials of an open order went back; one that is over hears nothing
    else if (step.kind == StepKind::Return && shows && step.order)
        GuildBook::Instance().TellOrder(step.order, bot->GetGUID().GetCounter(),
                                        GuildOrderRules::Event::MaterialsReturned);
    visit.answered.push_back(step);
}

// One mail decision row per mail of the first plan: its outcome from the last plan, emptied when it is gone
void WriteMailRows(Player* bot, MailVisitData const& visit, VisitPlan const& last)
{
    for (MailVerdict const& first : visit.verdicts)
    {
        MailVerdict row = first;
        auto now = std::find_if(last.verdicts.begin(), last.verdicts.end(),
                                [&first](MailVerdict const& known) { return known.mailId == first.mailId; });
        // Gone from the list: emptied, or returned to its sender
        bool const returned = std::any_of(visit.answered.begin(), visit.answered.end(), [&first](Step const& step)
                                          { return step.kind == StepKind::Return && step.mailId == first.mailId; });
        row.choice = now != last.verdicts.end() ? now->choice : returned ? MailChoice::Return : MailChoice::Take;
        row.reason = now != last.verdicts.end() ? now->reason : returned ? MailReason::OrderOver : MailReason::Emptied;
        row.itemsLeft = now != last.verdicts.end() ? now->itemsLeft : 0;
        row.worthLeft = now != last.verdicts.end() ? now->worthLeft : 0;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Mail, ChoiceWord(row.choice), ReasonWord(row.reason),
                           static_cast<float>(row.worthLeft),
                           {{"money", static_cast<float>(row.moneyTaken)},
                            {"taken", static_cast<float>(row.itemsTaken)},
                            {"left", static_cast<float>(row.itemsLeft)}},
                           row.mailId);
    }
}

// The order is through: its row, the items that left, and the result its caller reads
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

// The queued send's answer, once the drain ran
SendWord ReadSend(Player* bot, MailVisitData const& visit)
{
    std::vector<uint32> const& items = visit.send->items;
    auto const gone = std::count_if(items.begin(), items.end(), [bot](uint32 itemGuid)
                                    { return !bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid)); });
    return JudgeSent(static_cast<uint32>(items.size()), static_cast<uint32>(gone), visit.moneyBefore, bot->GetMoney(),
                     SendCost(items.size(), visit.send->money));
}

// The visit's mail, once nothing is left to take: queued, or refused with its row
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

// The next mail the bot owes for a guild order: sent, or a stack split for it; none: the visit is done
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

// The drain that answers the step queued last has not run
bool DrainIsDue(Player* bot, MailVisitData const& visit)
{
    return static_cast<uint32>(GameTime::GetGameTimeMS().count()) == visit.stepTick || bot->IsBeingTeleported();
}

uint32 LimitSeconds() { return sPlayerbotAIConfig.BankMail.MailVisitDeadlineSeconds; }

// By its type: the service index's mailbox spawns name no template the search needs
ObjectGuid FindMailbox(Player* bot, VisitState const& /*visit*/)
{
    GameObject const* found = bot->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_MAILBOX, MAILBOX_SEARCH_YARDS);
    return found ? found->GetGUID() : ObjectGuid::Empty;
}

WorldObject const* ResolveMailbox(Player* bot, ObjectGuid mailbox) { return bot->GetMap()->GetGameObject(mailbox); }

// The handlers' own check (WorldSession::CanOpenMailBox): out of reach they ignore the packet
bool MailboxInReach(Player* bot, WorldObject const& mailbox, float& /*range*/)
{
    return bot->GetGameObjectIfCanInteractWith(mailbox.GetGUID(), GAMEOBJECT_TYPE_MAILBOX);
}

// The handler runs in the world thread's drain after this tick's map update: the answer shows from the next world
// tick on (a teleport skips the drain)
VisitTurn AwaitAnswer(PlayerbotAI* botAI, Player* bot)
{
    MailVisitData& visit = botAI->bankMail.mailData;
    if (DrainIsDue(bot, visit))
        return VisitTurn{VisitNext::Pending};
    if (visit.sendAwaited)
        FinishSend(botAI, bot, ReadSend(bot, visit));
    else if (visit.splitGuid)
        TakeSplit(bot, visit);
    else
        TakeAnswer(bot, visit);
    return VisitTurn{VisitNext::Continue};
}

// Mail list read: the bot's own map thread inside its AI update (BankMailState.h). Planned again from the live list
// at every step; the first planned step not answered yet is queued
VisitTurn QueueNext(PlayerbotAI* botAI, Player* bot)
{
    MailVisitData& visit = botAI->bankMail.mailData;
    if (!visit.planned)
        Guilds::TellOrderMails(bot);
    VisitPlan const plan = PlanMailVisit(BuildMailIn(botAI), BuildBagSpace(bot), visit.options);
    if (!visit.planned)
    {
        visit.planned = true;
        visit.mailsOpened = plan.mailsOpened;
        visit.verdicts = plan.verdicts;
        for (MailVerdict& verdict : visit.verdicts)
        {
            verdict.moneyTaken = 0;
            verdict.itemsTaken = 0;
        }
    }

    auto next = std::find_if(plan.steps.begin(), plan.steps.end(),
                             [&visit](Step const& planned)
                             {
                                 return std::none_of(visit.answered.begin(), visit.answered.end(),
                                                     [&planned](Step const& done) { return SameStep(planned, done); });
                             });
    if (next == plan.steps.end())
        return visit.send ? StartSend(botAI, bot) : StartOrderMail(botAI, bot);

    visit.moneyBefore = bot->GetMoney();
    if (!QueueMailStep(bot, botAI->bankMail.visit.object, *next))
    {
        visit.answered.push_back(*next);  // no session: never sent, not tried again
        return VisitTurn{VisitNext::Pending};
    }
    visit.awaiting = *next;
    visit.stepTick = static_cast<uint32>(GameTime::GetGameTimeMS().count());
    return VisitTurn{VisitNext::Await};
}

bool WriteMailEnd(PlayerbotAI* botAI, Player* bot, VisitState const& state, VisitEnd end)
{
    MailVisitData& visit = botAI->bankMail.mailData;
    char const* how = VisitEndWord(VisitKind::Mail, end);
    if (visit.send)
        FinishSend(botAI, bot,
                   !visit.sendAwaited       ? SendWord::Cut
                   : DrainIsDue(bot, visit) ? SendWord::Unanswered
                                            : ReadSend(bot, visit));
    // Once the visit planned at the mailbox, the rows come from the live list's plan (the step that found nothing
    // left to queue planned the same list). Mail list read: the bot's own map thread inside its AI update, or the
    // world thread (BankMailState.h)
    std::optional<VisitPlan> last;
    if (visit.planned)
        last = PlanMailVisit(BuildMailIn(botAI), BuildBagSpace(bot), visit.options);

    uint32 const itemsLeft = last ? last->itemsLeft : 0;
    if (last && WorldLog::Active())
        WriteMailRows(bot, visit, *last);
    EventLog::Emit(bot, EventLog::EventType::MailVisit, how,
                   WorldLogFormat::PackVisitCounts(visit.mailsOpened, visit.itemsTaken, itemsLeft), visit.moneyTaken);
    LOG_DEBUG("playerbots",
              "[Bank mail] {} mailbox visit {}: {} mails opened, {} copper and {} items taken, {} left, {} s",
              bot->GetName(), how, visit.mailsOpened, visit.moneyTaken, visit.itemsTaken, itemsLeft,
              getMSTimeDiff(state.startedMs, getMSTime()) / IN_MILLISECONDS);

    MailKnowledge& known = botAI->bankMail.mail;
    if (last)
    {
        known.seenCopper = last->seenAfter;
        known.seenMails = SeenMailIds(*last);
        known.uniqueMails = UniqueMailIds(*last);
    }
    RefreshMailKnowledge(bot, known);
    // PW12: what the visit left for want of room stays out of the mail offer until the bot has more room or new mail
    if (last)
        botAI->bankMail.unspent.mail = MailLeft(LeftForSpace(last->verdicts), WorldTravel::FreeGeneralSlots(bot),
                                                known.waiting, known.expectedCopper);
    bool const took = visit.itemsTaken > 0;
    visit = MailVisitData{};
    return took;
}

constexpr VisitKindRow MAIL_VISIT{.startWord = "mail",
                                  .searchYards = MAILBOX_SEARCH_YARDS,
                                  .missing = VisitEnd::NoSpot,
                                  .limitSeconds = &LimitSeconds,
                                  .find = &FindMailbox,
                                  .resolve = &ResolveMailbox,
                                  .reach = &MailboxInReach,
                                  .approach = nullptr,
                                  .awaited = &AwaitAnswer,
                                  .act = &QueueNext,
                                  .end = &WriteMailEnd};
}  // namespace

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

std::optional<MailboxSpot> FindMailboxSpot(Player* bot, char const*& refusal)
{
    refusal = nullptr;
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!bot || !indexes)
    {
        refusal = "the planner's indexes are not ready";
        return std::nullopt;
    }

    std::vector<Planner::Nearby> const nearest =
        indexes->Nearest(Planner::ServiceKind::Mailbox, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                         bot->GetPositionZ(), 1);
    if (nearest.empty())
    {
        refusal = "no mailbox on the map";
        return std::nullopt;
    }

    Planner::Service const& service = indexes->services[nearest.front().index];
    return MailboxSpot{
        .mapId = service.mapId, .x = service.x, .y = service.y, .z = service.z, .distance = nearest.front().distance};
}

std::optional<MailboxSpot> MailboxSpotNear(Player* bot, uint32 mapId, float x, float y, float z, float yards)
{
    std::shared_ptr<Planner::PlannerIndexes const> const indexes =
        Planner::IndexesReady() ? Planner::Indexes() : nullptr;
    if (!bot || !indexes)
        return std::nullopt;

    std::vector<Planner::Nearby> const nearest =
        indexes->Nearest(Planner::ServiceKind::Mailbox, mapId, x, y, z, 1, yards);
    if (nearest.empty())
        return std::nullopt;
    Planner::Service const& service = indexes->services[nearest.front().index];
    return MailboxSpot{.mapId = service.mapId,
                       .x = service.x,
                       .y = service.y,
                       .z = service.z,
                       .distance = bot->GetExactDist(service.x, service.y, service.z)};
}

VisitKindRow const& MailVisitRow() { return MAIL_VISIT; }

bool BeginMailVisit(PlayerbotAI* botAI, MailboxSpot const& spot, MailSendOrder const* send)
{
    if (!BeginVisit(botAI, VisitKind::Mail, &spot))
        return false;
    botAI->bankMail.mailData = MailVisitData{};
    botAI->bankMail.mailData.options = BuildMailOptions(botAI->bankMail.mail.uniqueMails);
    if (send)
    {
        botAI->bankMail.mailData.send = *send;
        // Each item once: the core charges the postage per line
        std::vector<uint32>& items = botAI->bankMail.mailData.send->items;
        std::sort(items.begin(), items.end());
        items.erase(std::unique(items.begin(), items.end()), items.end());
        botAI->bankMail.lastSend = MailSendResult{.receiver = send->receiver};
    }
    return true;
}

std::string MailVisitCounters() { return VisitCounters(VisitKind::Mail); }
}  // namespace BankMail
