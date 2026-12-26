/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MAILRULES_H
#define _PLAYERBOT_MAILRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "BankMailTypes.h"

// The Player-free rules of a persistent bot's mailbox visit (bank-mail plan, WB.4 and WB.5): what it takes from its
// mail and in which order, and what a mail errand is worth. Header-only so tests/mail-rules-selftest.cpp checks the
// same code the server runs. All worth is in copper.
//
// The visit uses (signatures kept stable):
//   VisitPlan PlanMailVisit(std::vector<MailIn> const& mails, BagSpace const& space, MailOptions const& options);
//   uint32_t MailErrandWorth(uint32_t waiting, uint32_t defaultWorth, uint32_t seen, uint32_t expected,
//                            float orderlinessWeight);
//   SendWord JudgeSend(bool receiverKnown, std::vector<SendItemIn> const& items, uint32_t money, uint32_t purse);
//   SendWord JudgeSent(uint32_t attached, uint32_t gone, uint32_t purseBefore, uint32_t purseNow, uint64_t due);
//   bool MayHaveGone(uint32_t attached, uint32_t gone, uint32_t purseBefore, uint32_t purseNow);
// MailRulesInput.h turns the live mail list into these inputs (BuildMailIn, BuildBagSpace, BuildMailOptions). The
// plan is recomputed from the live list after each answer of the server, so a changed list never leaves a stale plan;
// a take the server refuses goes into MailOptions so the next plan leaves that item or money in the mail.
namespace BankMail
{
constexpr uint32_t MAIL_WORTH_CAP = std::numeric_limits<uint32_t>::max();
// The orderliness weight of a bot with no trait (a unit of 0)
constexpr float DEFAULT_ORDERLINESS_WEIGHT = 1.0f;
// A messy bot (unit -1) still fetches its mail at half the worth, a tidy one (unit +1) at one and a half times: a
// weight of 0 would make MailErrandWorth 0 and a messy bot would never fetch anything (WB8)
constexpr float ORDERLINESS_SPREAD = 0.5f;

struct MailItemIn
{
    uint32_t itemGuid = 0;  // the item's low guid, the key of a take
    uint32_t entry = 0;
    uint32_t count = 1;
    uint32_t stackMax = 1;
    uint32_t worth = 0;       // copper, finite
    bool priority = false;    // an upgrade, quest or kept item: taken before every other item
    bool untakeable = false;  // the core's CanTakeMoreSimilarItems refuses it: left, with no worth (R6, NE.5)
};

struct MailIn
{
    uint32_t id = 0;
    bool delivered = true;  // its delivery time has come
    bool cod = false;       // cash on delivery: never paid
    bool deleted = false;
    bool unread = true;
    bool hasText = false;
    uint32_t money = 0;
    std::vector<MailItemIn> items;
    // Guilds WGU4c: a mail of materials the bot is to make something of is left alone or goes back (GuildOrderLegs.h)
    bool orderPending = false;
    bool orderOver = false;
    uint32_t order = 0;  // Step::order of its return
};

// How many more of an entry fit on the partial stacks in the bot's bags
struct StackRoom
{
    uint32_t entry = 0;
    uint32_t room = 0;
};

struct BagSpace
{
    uint32_t freeSlots = 0;  // empty slots of the backpack and the plain bags
    std::vector<StackRoom> stackRoom;
};

struct VisitPlan
{
    std::vector<Step> steps;            // in order: mark read, money, items by worth, deletes
    std::vector<MailVerdict> verdicts;  // one per mail, in list order
    uint32_t mailsOpened = 0;
    uint32_t money = 0;
    uint32_t itemsTaken = 0;
    uint32_t itemsLeft = 0;
    uint32_t deletes = 0;
    uint32_t seenAfter = 0;  // worth left in the opened mails: the bot's seen worth after the visit
};

inline uint32_t AddSaturating(uint32_t sum, uint32_t value)
{
    return value > MAIL_WORTH_CAP - sum ? MAIL_WORTH_CAP : sum + value;
}

inline char const* ChoiceWord(MailChoice choice)
{
    switch (choice)
    {
        case MailChoice::Take:
            return "take";
        case MailChoice::Leave:
            return "leave";
        case MailChoice::Return:
            return "return";
        default:
            return "skip";
    }
}

inline char const* ReasonWord(MailReason reason)
{
    switch (reason)
    {
        case MailReason::Emptied:
            return "emptied";
        case MailReason::NoSpace:
            return "no_space";
        case MailReason::Refused:
            return "refused";
        case MailReason::Cod:
            return "cod";
        case MailReason::NotDelivered:
            return "not_delivered";
        case MailReason::Later:
            return "later";
        case MailReason::Unique:
            return "unique";
        case MailReason::OrderPending:
            return "order_pending";
        case MailReason::OrderOver:
            return "order_over";
        default:
            return "deleted";
    }
}

inline char const* SendWordOf(SendWord word)
{
    switch (word)
    {
        case SendWord::Sent:
            return "sent";
        case SendWord::UnknownReceiver:
            return "unknown_receiver";
        case SendWord::TooMany:
            return "too_many";
        case SendWord::Gone:
            return "gone";
        case SendWord::Bound:
            return "bound";
        case SendWord::Marked:
            return "marked";
        case SendWord::NoGold:
            return "no_gold";
        case SendWord::Core:
            return "core";
        case SendWord::Unanswered:
            return "unanswered";
        case SendWord::Cut:
            return "cut";
        default:
            return "none";
    }
}

// The core's price for a mail (WorldSession::HandleSendMail): per item, and once for a mail with none
constexpr uint32_t POSTAGE_COPPER = 30;

inline uint32_t Postage(size_t items) { return POSTAGE_COPPER * static_cast<uint32_t>(std::max<size_t>(items, 1)); }

// What leaves the purse; 64 bits, since the core refuses a sum beyond 32
inline uint64_t SendCost(size_t items, uint32_t money) { return static_cast<uint64_t>(money) + Postage(items); }

struct SendItemIn
{
    uint32_t entry = 0;
    uint32_t count = 1;
    uint32_t free = 0;  // units of the entry in the bags that may go into this mail
    bool held = true;   // it is in the bags
    bool bound = false;
};

// Guilds WGU4a: why the order is not worth asking the core; None: it is. A stack that holds a marked unit goes only
// when enough unmarked units of its entry are in the bags for all the stacks sent.
inline SendWord JudgeSend(bool receiverKnown, std::vector<SendItemIn> const& items, uint32_t money, uint32_t purse)
{
    if (!receiverKnown)
        return SendWord::UnknownReceiver;
    if (items.size() > SEND_ITEMS_MAX)
        return SendWord::TooMany;
    if (std::any_of(items.begin(), items.end(), [](SendItemIn const& item) { return !item.held; }))
        return SendWord::Gone;
    if (std::any_of(items.begin(), items.end(), [](SendItemIn const& item) { return item.bound; }))
        return SendWord::Bound;
    for (SendItemIn const& item : items)
    {
        uint64_t units = 0;
        for (SendItemIn const& other : items)
            if (other.entry == item.entry)
                units += other.count;
        if (units > item.free)
            return SendWord::Marked;
    }
    return SendCost(items.size(), money) > purse ? SendWord::NoGold : SendWord::None;
}

// The core's answer read from the bot. The items decide when there are some (the core moves all or none), so money
// that came in meanwhile cannot make a sent parcel look refused; a mail with money only is judged by the purse.
inline SendWord JudgeSent(uint32_t attached, uint32_t gone, uint32_t purseBefore, uint32_t purseNow, uint64_t due)
{
    bool const sent = attached ? gone == attached : purseBefore >= purseNow && purseBefore - purseNow >= due;
    return sent ? SendWord::Sent : SendWord::Core;
}

// A send without a clear answer, judged later. Any fall of the purse counts for a mail with money only, as other
// money may have come in since: gold taken for sent costs one gift, gold sent again costs its sender twice.
inline bool MayHaveGone(uint32_t attached, uint32_t gone, uint32_t purseBefore, uint32_t purseNow)
{
    return attached ? gone == attached : purseNow < purseBefore;
}

namespace MailRulesDetail
{
inline bool Contains(std::vector<uint32_t> const& values, uint32_t value)
{
    return std::find(values.begin(), values.end(), value) != values.end();
}

// Partial stacks first, then one free slot per item; the rest of a new stack takes later items of its entry. The
// server's CanStoreItem has the last word (a refused take comes back through MailOptions::refusedItems).
inline bool Fits(BagSpace& space, MailItemIn const& item)
{
    auto stack = std::find_if(space.stackRoom.begin(), space.stackRoom.end(),
                              [&item](StackRoom const& room) { return room.entry == item.entry; });
    uint32_t const room = stack == space.stackRoom.end() ? 0 : stack->room;
    if (room >= item.count)
    {
        stack->room -= item.count;
        return true;
    }

    if (!space.freeSlots)
        return false;

    --space.freeSlots;
    uint32_t const newRoom = room + (item.stackMax > item.count ? item.stackMax - item.count : 0);
    if (stack != space.stackRoom.end())
        stack->room = newRoom;
    else if (newRoom)
        space.stackRoom.push_back({item.entry, newRoom});
    return true;
}

struct Candidate
{
    size_t mail = 0;
    MailItemIn const* item = nullptr;
};

// A mail with no money whose every item the core would refuse the bot
inline bool HoldsOnlyHeldCopies(MailIn const& mail)
{
    return !mail.money && !mail.items.empty() &&
           std::all_of(mail.items.begin(), mail.items.end(), [](MailItemIn const& item) { return item.untakeable; });
}
}  // namespace MailRulesDetail

// WB.5: mail not yet delivered and cash-on-delivery mail are left alone; money first (it needs no space); then items
// by worth, highest first, while they fit; an item that does not fit stays and its worth is seen; a mail with nothing
// left in it (text only included) is marked read and deleted; no bag item is ever destroyed for mail. A mail an
// earlier visit left only for unique copies is not opened again while the core still refuses them (needs NR.7).
inline VisitPlan PlanMailVisit(std::vector<MailIn> const& mails, BagSpace const& space, MailOptions const& options)
{
    using namespace MailRulesDetail;

    VisitPlan plan;
    plan.verdicts.resize(mails.size());
    std::vector<bool> opened(mails.size(), false);
    for (size_t i = 0; i < mails.size(); ++i)
    {
        MailIn const& mail = mails[i];
        MailVerdict& verdict = plan.verdicts[i];
        verdict.mailId = mail.id;
        if (mail.deleted)
            verdict.reason = MailReason::Deleted;
        else if (!mail.delivered)
            verdict.reason = MailReason::NotDelivered;
        else if (mail.cod)
            verdict.reason = MailReason::Cod;
        else if (mail.orderPending)
            verdict.reason = MailReason::OrderPending;
        else if (mail.orderOver)
        {
            verdict.choice = MailChoice::Return;
            verdict.reason = MailReason::OrderOver;
            plan.steps.push_back({StepKind::Return, mail.id, 0, mail.order});
        }
        else if (HoldsOnlyHeldCopies(mail) && Contains(options.uniqueMails, mail.id))
            verdict.reason = MailReason::Unique;
        else if (plan.mailsOpened < options.mailsPerVisit)
        {
            opened[i] = true;
            ++plan.mailsOpened;
            verdict.choice = MailChoice::Take;
            verdict.reason = MailReason::Emptied;
            if (mail.unread)
                plan.steps.push_back({StepKind::MarkRead, mail.id, 0});
        }
    }

    for (size_t i = 0; i < mails.size(); ++i)
    {
        if (!opened[i] || !mails[i].money)
            continue;
        MailVerdict& verdict = plan.verdicts[i];
        if (Contains(options.refusedMoney, mails[i].id))
        {
            verdict.choice = MailChoice::Leave;
            verdict.reason = MailReason::Refused;
            verdict.worthLeft = AddSaturating(verdict.worthLeft, mails[i].money);
            plan.seenAfter = AddSaturating(plan.seenAfter, mails[i].money);
            continue;
        }
        plan.steps.push_back({StepKind::TakeMoney, mails[i].id, 0});
        verdict.moneyTaken = mails[i].money;
        plan.money = AddSaturating(plan.money, mails[i].money);
    }

    std::vector<Candidate> candidates;
    for (size_t i = 0; i < mails.size(); ++i)
        if (opened[i])
            for (MailItemIn const& item : mails[i].items)
                candidates.push_back({i, &item});
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](Candidate const& left, Candidate const& right)
                     {
                         if (left.item->priority != right.item->priority)
                             return left.item->priority;
                         return left.item->worth > right.item->worth;
                     });

    BagSpace left = space;
    for (Candidate const& candidate : candidates)
    {
        MailVerdict& verdict = plan.verdicts[candidate.mail];
        MailItemIn const& item = *candidate.item;
        if (item.untakeable)
        {
            // The core would refuse the take: it stays in the mail, takes no space and is seen with no worth
            ++verdict.itemsLeft;
            ++plan.itemsLeft;
            verdict.choice = MailChoice::Leave;
            if (verdict.reason != MailReason::NoSpace && verdict.reason != MailReason::Refused)
                verdict.reason = MailReason::Unique;
            continue;
        }

        bool const refused = Contains(options.refusedItems, item.itemGuid);
        if (!refused && Fits(left, item))
        {
            plan.steps.push_back({StepKind::TakeItem, verdict.mailId, item.itemGuid});
            ++verdict.itemsTaken;
            ++plan.itemsTaken;
            continue;
        }

        ++verdict.itemsLeft;
        ++plan.itemsLeft;
        verdict.worthLeft = AddSaturating(verdict.worthLeft, item.worth);
        plan.seenAfter = AddSaturating(plan.seenAfter, item.worth);
        verdict.choice = MailChoice::Leave;
        if (verdict.reason != MailReason::NoSpace)
            verdict.reason = refused ? MailReason::Refused : MailReason::NoSpace;
    }

    for (size_t i = 0; i < mails.size(); ++i)
    {
        if (!opened[i] || plan.verdicts[i].choice != MailChoice::Take)
            continue;
        plan.steps.push_back({StepKind::Delete, mails[i].id, 0});
        ++plan.deletes;
    }

    return plan;
}

// The opened mails that hold worth the bot saw and left: the seen worth counts them
inline std::vector<uint32_t> SeenMailIds(VisitPlan const& plan)
{
    std::vector<uint32_t> ids;
    for (MailVerdict const& verdict : plan.verdicts)
        if (verdict.worthLeft)
            ids.push_back(verdict.mailId);
    return ids;
}

// The mails nothing more can be taken from but unique copies (left now, or skipped as remembered). A mail with a
// take still pending is none: an interrupted visit has more to take from it
inline std::vector<uint32_t> UniqueMailIds(VisitPlan const& plan)
{
    std::vector<uint32_t> ids;
    for (MailVerdict const& verdict : plan.verdicts)
        if (verdict.reason == MailReason::Unique && !verdict.itemsTaken)
            ids.push_back(verdict.mailId);
    return ids;
}

// The orderliness trait (a unit in -1..1) as the weight of the bank-mail errands: 1 + spread * unit, so 0.5 .. 1.5 and
// never 0 or below; no trait value (NaN) counts as a neutral bot
inline float OrderlinessWeight(float unit)
{
    if (!(unit == unit))
        return DEFAULT_ORDERLINESS_WEIGHT;

    float const clamped = std::min(1.0f, std::max(-1.0f, unit));
    return DEFAULT_ORDERLINESS_WEIGHT + ORDERLINESS_SPREAD * clamped;
}

// The worth of a mail errand: what unopened mail is expected to hold, plus what the bot saw and left, plus what it
// expects from its own sales, scaled by its orderliness. The default per mail is small, so unopened mail alone joins
// a stop but earns no detour.
inline uint32_t MailErrandWorth(uint32_t waiting, uint32_t defaultWorth, uint32_t seen, uint32_t expected,
                                float orderlinessWeight)
{
    if (!(orderlinessWeight > 0.0f))
        return 0;

    double const base = static_cast<double>(waiting) * defaultWorth + seen + expected;
    double const scaled = base * orderlinessWeight;
    return scaled >= static_cast<double>(MAIL_WORTH_CAP) ? MAIL_WORTH_CAP : static_cast<uint32_t>(scaled);
}

// One line of what a plan does, for the selftest and the command
inline std::string DescribePlan(VisitPlan const& plan)
{
    return "open " + std::to_string(plan.mailsOpened) + ", money " + std::to_string(plan.money) + ", take " +
           std::to_string(plan.itemsTaken) + " items, leave " + std::to_string(plan.itemsLeft) + ", delete " +
           std::to_string(plan.deletes) + ", seen after " + std::to_string(plan.seenAfter) + ", " +
           std::to_string(plan.steps.size()) + " steps";
}

inline std::string DescribeVerdict(MailVerdict const& verdict)
{
    return "mail " + std::to_string(verdict.mailId) + ": " + ChoiceWord(verdict.choice) + " " +
           ReasonWord(verdict.reason) + ", money " + std::to_string(verdict.moneyTaken) + ", items " +
           std::to_string(verdict.itemsTaken) + " taken " + std::to_string(verdict.itemsLeft) + " left (worth " +
           std::to_string(verdict.worthLeft) + ")";
}
}  // namespace BankMail

#endif
