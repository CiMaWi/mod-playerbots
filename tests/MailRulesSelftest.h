/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MAILRULESSELFTEST_H
#define _PLAYERBOT_MAILRULESSELFTEST_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "MailRules.h"
#include "UnspentRules.h"

// The scenarios of the mail rules (MailRules.h), run by tests/mail-rules-selftest.cpp.
// Each scenario adds its decisions to lines; a failed check adds a "FAIL:" line.
namespace BankMail
{
namespace MailSelftestDetail
{
constexpr uint32_t GOLD = 10000;
constexpr uint32_t DEFAULT_WORTH = 100;
constexpr uint32_t STACK_20 = 20;

struct Result
{
    uint32_t checks = 0;
    uint32_t failed = 0;
};

class Checker
{
public:
    Checker(std::vector<std::string>& lines, Result& result) : _lines(lines), _result(result) {}

    void Check(bool ok, std::string const& what)
    {
        ++_result.checks;
        if (ok)
            return;
        ++_result.failed;
        _lines.push_back("FAIL: " + what);
    }

    void Show(std::string const& scenario, VisitPlan const& plan)
    {
        _lines.push_back(scenario + ": " + DescribePlan(plan));
        for (MailVerdict const& verdict : plan.verdicts)
            _lines.push_back("  " + DescribeVerdict(verdict));
    }

private:
    std::vector<std::string>& _lines;
    Result& _result;
};

inline MailItemIn MakeItem(uint32_t guid, uint32_t worth, uint32_t entry = 0, uint32_t count = 1, uint32_t stackMax = 1)
{
    MailItemIn item;
    item.itemGuid = guid;
    item.entry = entry ? entry : guid;
    item.count = count;
    item.stackMax = stackMax;
    item.worth = worth;
    return item;
}

inline MailIn MakeMail(uint32_t id, uint32_t money, std::vector<MailItemIn> items = {})
{
    MailIn mail;
    mail.id = id;
    mail.money = money;
    mail.items = std::move(items);
    return mail;
}

inline uint32_t CountSteps(VisitPlan const& plan, StepKind kind)
{
    uint32_t count = 0;
    for (Step const& step : plan.steps)
        if (step.kind == kind)
            ++count;
    return count;
}

inline bool HasStep(VisitPlan const& plan, StepKind kind, uint32_t mailId, uint32_t itemGuid = 0)
{
    for (Step const& step : plan.steps)
        if (step.kind == kind && step.mailId == mailId && step.itemGuid == itemGuid)
            return true;
    return false;
}

// The index of the first step of a kind, or the step count
inline size_t FirstStep(VisitPlan const& plan, StepKind kind)
{
    for (size_t i = 0; i < plan.steps.size(); ++i)
        if (plan.steps[i].kind == kind)
            return i;
    return plan.steps.size();
}

inline size_t LastStep(VisitPlan const& plan, StepKind kind)
{
    size_t last = 0;
    for (size_t i = 0; i < plan.steps.size(); ++i)
        if (plan.steps[i].kind == kind)
            last = i;
    return last;
}

inline BagSpace Space(uint32_t freeSlots) { return BagSpace{freeSlots, {}}; }

inline void CheckFits(Checker& checker)
{
    std::vector<MailIn> const mails = {MakeMail(1, 5 * GOLD, {MakeItem(11, 300), MakeItem(12, 200)}),
                                       MakeMail(2, GOLD, {MakeItem(21, 50)})};
    VisitPlan const plan = PlanMailVisit(mails, Space(10), MailOptions{});
    checker.Show("money and items that fit", plan);
    checker.Check(plan.mailsOpened == 2 && plan.money == 6 * GOLD && plan.itemsTaken == 3 && plan.itemsLeft == 0,
                  "every mail opened, all money and items taken");
    checker.Check(CountSteps(plan, StepKind::MarkRead) == 2, "each unread mail is marked read");
    checker.Check(LastStep(plan, StepKind::TakeMoney) < FirstStep(plan, StepKind::TakeItem), "money before items");
    checker.Check(plan.deletes == 2 && FirstStep(plan, StepKind::Delete) > LastStep(plan, StepKind::TakeItem),
                  "both emptied mails deleted after the takes");
    checker.Check(plan.seenAfter == 0, "nothing left: nothing seen");
    checker.Check(plan.verdicts[0].choice == MailChoice::Take && plan.verdicts[0].reason == MailReason::Emptied,
                  "an emptied mail's verdict is take/emptied");
}

inline void CheckShortSpace(Checker& checker)
{
    std::vector<MailIn> const mails = {MakeMail(1, 0, {MakeItem(11, 40), MakeItem(12, 900)}),
                                       MakeMail(2, 0, {MakeItem(21, 500), MakeItem(22, 70)})};
    VisitPlan const plan = PlanMailVisit(mails, Space(2), MailOptions{});
    checker.Show("more items than space", plan);
    checker.Check(
        HasStep(plan, StepKind::TakeItem, 1, 12) && HasStep(plan, StepKind::TakeItem, 2, 21) && plan.itemsTaken == 2,
        "the two highest-worth items are taken, across mails");
    checker.Check(plan.steps.size() > 3 && plan.steps[2].itemGuid == 12 && plan.steps[3].itemGuid == 21,
                  "items are taken highest worth first");
    checker.Check(plan.itemsLeft == 2 && plan.seenAfter == 110, "the two left are seen: 40 + 70");
    checker.Check(plan.deletes == 0, "a mail that still holds an item is not deleted");
    checker.Check(plan.verdicts[0].choice == MailChoice::Leave && plan.verdicts[0].reason == MailReason::NoSpace,
                  "a mail with an item left is leave/no_space");

    std::vector<MailIn> priority = {MakeMail(3, 0, {MakeItem(31, 5000), MakeItem(32, 10)})};
    priority[0].items[1].priority = true;
    VisitPlan const upgrade = PlanMailVisit(priority, Space(1), MailOptions{});
    checker.Show("an upgrade before a dearer vendor item", upgrade);
    checker.Check(HasStep(upgrade, StepKind::TakeItem, 3, 32) && upgrade.seenAfter == 5000,
                  "a priority item is taken first, the vendor item seen");
}

inline void CheckLeftAlone(Checker& checker)
{
    MailIn cod = MakeMail(1, 0, {MakeItem(11, 800)});
    cod.cod = true;
    MailIn later = MakeMail(2, 3 * GOLD, {MakeItem(21, 800)});
    later.delivered = false;
    MailIn gone = MakeMail(3, GOLD);
    gone.deleted = true;
    VisitPlan const plan =
        PlanMailVisit({cod, later, gone, MakeMail(4, 0, {MakeItem(41, 1)})}, Space(8), MailOptions{});
    checker.Show("cash on delivery, not delivered, deleted", plan);
    checker.Check(plan.verdicts[0].choice == MailChoice::Skip && plan.verdicts[0].reason == MailReason::Cod,
                  "cash-on-delivery mail is skipped");
    checker.Check(plan.verdicts[1].choice == MailChoice::Skip && plan.verdicts[1].reason == MailReason::NotDelivered,
                  "mail not yet delivered is skipped");
    checker.Check(plan.verdicts[2].reason == MailReason::Deleted, "a deleted mail is skipped");
    bool touched = false;
    for (Step const& step : plan.steps)
        touched = touched || step.mailId != 4;
    checker.Check(!touched, "no step touches a skipped mail (no payment, no delete, no mark read)");
    checker.Check(plan.mailsOpened == 1 && plan.money == 0 && plan.seenAfter == 0,
                  "skipped mail is neither opened nor seen");
}

inline void CheckTextAndEmpty(Checker& checker)
{
    MailIn text = MakeMail(1, 0);
    text.hasText = true;
    MailIn readText = MakeMail(2, 0);
    readText.hasText = true;
    readText.unread = false;
    VisitPlan const plan = PlanMailVisit({text, readText}, Space(0), MailOptions{});
    checker.Show("text-only mail", plan);
    checker.Check(HasStep(plan, StepKind::MarkRead, 1) && HasStep(plan, StepKind::Delete, 1),
                  "unread text-only mail is marked read and deleted");
    checker.Check(!HasStep(plan, StepKind::MarkRead, 2) && HasStep(plan, StepKind::Delete, 2),
                  "read text-only mail is deleted");
    checker.Check(FirstStep(plan, StepKind::MarkRead) < FirstStep(plan, StepKind::Delete), "read before delete");

    VisitPlan const none = PlanMailVisit({}, Space(4), MailOptions{});
    checker.Show("an empty mail list", none);
    checker.Check(none.steps.empty() && none.verdicts.empty() && none.mailsOpened == 0 && none.seenAfter == 0,
                  "an empty list plans nothing");
}

inline void CheckMoneyAndBigItem(Checker& checker)
{
    MailIn mail = MakeMail(1, 2 * GOLD, {MakeItem(11, 700)});
    mail.unread = false;
    VisitPlan const plan = PlanMailVisit({mail}, Space(0), MailOptions{});
    checker.Show("money and an item that does not fit", plan);
    checker.Check(HasStep(plan, StepKind::TakeMoney, 1) && plan.money == 2 * GOLD, "the money is taken");
    checker.Check(plan.itemsTaken == 0 && plan.itemsLeft == 1 && plan.seenAfter == 700, "the item stays and is seen");
    checker.Check(plan.deletes == 0 && !HasStep(plan, StepKind::Delete, 1), "the mail is not deleted");

    VisitPlan const emptied = PlanMailVisit({MakeMail(2, GOLD, {MakeItem(21, 5)})}, Space(1), MailOptions{});
    checker.Show("mail emptied by the take", emptied);
    checker.Check(HasStep(emptied, StepKind::Delete, 2) && emptied.steps.back().kind == StepKind::Delete,
                  "mail emptied by the take is deleted last");
}

inline void CheckStacksAndRefusals(Checker& checker)
{
    constexpr uint32_t CLOTH = 2589;
    BagSpace space = Space(0);
    space.stackRoom.push_back({CLOTH, 15});
    std::vector<MailIn> const mails = {
        MakeMail(1, 0, {MakeItem(11, 60, CLOTH, 10, STACK_20), MakeItem(12, 60, CLOTH, 10, STACK_20)})};
    VisitPlan const plan = PlanMailVisit(mails, space, MailOptions{});
    checker.Show("stacks onto a partial stack, no free slot", plan);
    checker.Check(plan.itemsTaken == 1 && plan.itemsLeft == 1, "15 room takes one stack of 10, not two");

    space.freeSlots = 1;
    VisitPlan const slot = PlanMailVisit(mails, space, MailOptions{});
    checker.Check(slot.itemsTaken == 2, "one free slot and the stack room take both stacks");

    MailOptions refused;
    refused.refusedItems.push_back(11);
    refused.refusedMoney.push_back(2);
    VisitPlan const again =
        PlanMailVisit({MakeMail(1, 0, {MakeItem(11, 300), MakeItem(12, 30)}), MakeMail(2, GOLD)}, Space(4), refused);
    checker.Show("the server refused an item and money", again);
    checker.Check(!HasStep(again, StepKind::TakeItem, 1, 11) && HasStep(again, StepKind::TakeItem, 1, 12),
                  "a refused item is not tried again, the other is taken");
    checker.Check(!HasStep(again, StepKind::TakeMoney, 2) && !HasStep(again, StepKind::Delete, 2) &&
                      again.verdicts[1].reason == MailReason::Refused,
                  "refused money stays, its mail is kept");
    checker.Check(again.seenAfter == 300 + GOLD, "what stays after a refusal is seen");

    MailOptions few;
    few.mailsPerVisit = 1;
    VisitPlan const limited = PlanMailVisit({MakeMail(1, GOLD), MakeMail(2, GOLD)}, Space(4), few);
    checker.Check(limited.mailsOpened == 1 && limited.verdicts[1].reason == MailReason::Later &&
                      !HasStep(limited, StepKind::MarkRead, 2),
                  "mail beyond the visit's limit waits, unopened");
}

inline void CheckErrandWorth(Checker& checker, std::vector<std::string>& lines)
{
    uint32_t const none = MailErrandWorth(0, DEFAULT_WORTH, 0, 0, DEFAULT_ORDERLINESS_WEIGHT);
    uint32_t const one = MailErrandWorth(1, DEFAULT_WORTH, 0, 0, DEFAULT_ORDERLINESS_WEIGHT);
    uint32_t const many = MailErrandWorth(12, DEFAULT_WORTH, 0, 0, DEFAULT_ORDERLINESS_WEIGHT);
    uint32_t const seen = MailErrandWorth(2, DEFAULT_WORTH, 700, 0, DEFAULT_ORDERLINESS_WEIGHT);
    uint32_t const expected = MailErrandWorth(0, DEFAULT_WORTH, 0, 4 * GOLD, DEFAULT_ORDERLINESS_WEIGHT);
    uint32_t const tidy = MailErrandWorth(2, DEFAULT_WORTH, 700, 0, 1.5f);
    uint32_t const untidy = MailErrandWorth(2, DEFAULT_WORTH, 700, 0, 0.5f);
    uint32_t const huge = MailErrandWorth(MAIL_WORTH_CAP, MAIL_WORTH_CAP, MAIL_WORTH_CAP, MAIL_WORTH_CAP, 2.0f);
    uint32_t const negative = MailErrandWorth(5, DEFAULT_WORTH, 700, 0, -1.0f);
    lines.push_back("errand worth: 0 waiting " + std::to_string(none) + ", 1 waiting " + std::to_string(one) +
                    ", 12 waiting " + std::to_string(many) + ", 2 waiting + 700 seen " + std::to_string(seen) +
                    ", 4 gold expected " + std::to_string(expected) + ", tidy 1.5 " + std::to_string(tidy) +
                    ", untidy 0.5 " + std::to_string(untidy) + ", saturated " + std::to_string(huge));
    checker.Check(none == 0 && one == DEFAULT_WORTH && many == 12 * DEFAULT_WORTH, "waiting mail x the default");
    checker.Check(seen == 900 && expected == 4 * GOLD, "seen and expected add");
    checker.Check(tidy == 1350 && untidy == 450, "orderliness scales the worth");
    checker.Check(huge == MAIL_WORTH_CAP && negative == 0, "saturates; a weight at or below 0 gives 0");

    VisitPlan const plan = PlanMailVisit({MakeMail(1, 0, {MakeItem(11, MAIL_WORTH_CAP), MakeItem(12, MAIL_WORTH_CAP)})},
                                         Space(0), MailOptions{});
    checker.Check(plan.seenAfter == MAIL_WORTH_CAP && plan.verdicts[0].worthLeft == MAIL_WORTH_CAP,
                  "seen worth saturates");
}

inline MailItemIn MakeUntakeable(uint32_t guid, uint32_t worth)
{
    MailItemIn item = MakeItem(guid, worth);
    item.untakeable = true;
    return item;
}

inline void CheckUnique(Checker& checker)
{
    VisitPlan const a = PlanMailVisit({MakeMail(1, 0, {MakeUntakeable(11, 5000)})}, Space(10), MailOptions{});
    checker.Show("an untakeable item", a);
    checker.Check(a.verdicts[0].choice == MailChoice::Leave && a.verdicts[0].reason == MailReason::Unique,
                  "an untakeable item is left as unique");
    checker.Check(a.itemsTaken == 0 && CountSteps(a, StepKind::TakeItem) == 0 && CountSteps(a, StepKind::Delete) == 0,
                  "no take and no delete for it");
    checker.Check(a.seenAfter == 0 && a.verdicts[0].worthLeft == 0, "it adds 0 to the seen worth");

    VisitPlan const b = PlanMailVisit({MakeMail(1, 0, {MakeItem(11, 5000)})}, Space(10), MailOptions{});
    checker.Check(b.itemsTaken == 1 && b.deletes == 1 && b.seenAfter == 0, "the same item, not held: taken");

    VisitPlan const c = PlanMailVisit({MakeMail(1, 0, {MakeUntakeable(11, 5000)}), MakeMail(2, 0, {MakeItem(21, 50)})},
                                      Space(10), MailOptions{});
    checker.Show("a copy and an ordinary mail", c);
    checker.Check(c.itemsTaken == 1 && HasStep(c, StepKind::TakeItem, 2, 21) && HasStep(c, StepKind::Delete, 2),
                  "the ordinary item is taken and its mail deleted");
    checker.Check(c.verdicts[0].reason == MailReason::Unique && c.seenAfter == 0 && c.deletes == 1,
                  "the copy stays as unique with no seen worth");

    VisitPlan const d =
        PlanMailVisit({MakeMail(1, 0, {MakeUntakeable(11, 5000), MakeItem(12, 300)})}, Space(0), MailOptions{});
    checker.Check(d.verdicts[0].reason == MailReason::NoSpace && d.seenAfter == 300,
                  "a real no-space item keeps its reason and worth; the untakeable adds none");

    uint32_t const none = MailErrandWorth(0, DEFAULT_WORTH, 0, 0, DEFAULT_ORDERLINESS_WEIGHT);
    checker.Check(std::string(ReasonWord(MailReason::Unique)) == "unique", "the reason word is unique");
    checker.Check(MailErrandWorth(0, DEFAULT_WORTH, a.seenAfter, 0, DEFAULT_ORDERLINESS_WEIGHT) == none,
                  "an untakeable mail opens no detour");
}
inline void CheckWaiting(Checker& checker)
{
    VisitPlan const left = PlanMailVisit({MakeMail(1, 0, {MakeItem(11, 5000)})}, Space(0), MailOptions{});
    uint32_t const expected = UnseenCopper({{1, 4000}, {2, 700}}, SeenMailIds(left));
    checker.Check(left.seenAfter == 5000 && expected == 700,
                  "an auction item left for space is seen worth only, not expected again");
    checker.Check(MailErrandWorth(0, DEFAULT_WORTH, left.seenAfter, expected, DEFAULT_ORDERLINESS_WEIGHT) == 5700,
                  "the mail's worth counts it once");

    std::vector<MailIn> const copy = {MakeMail(1, 0, {MakeUntakeable(11, 5000)})};
    MailOptions options;
    options.uniqueMails = UniqueMailIds(PlanMailVisit(copy, Space(10), options));
    checker.Check(options.uniqueMails == std::vector<uint32_t>{1}, "a mail left for unique copies is remembered");

    VisitPlan const again = PlanMailVisit(copy, Space(10), options);
    checker.Show("a remembered copy, still held", again);
    checker.Check(again.mailsOpened == 0 && again.steps.empty() && again.itemsLeft == 0 &&
                      again.verdicts[0].choice == MailChoice::Skip && again.verdicts[0].reason == MailReason::Unique,
                  "it is not planned again while the bot holds the item");
    checker.Check(UniqueMailIds(again) == options.uniqueMails, "a skipped mail stays remembered");

    VisitPlan const freed = PlanMailVisit({MakeMail(1, 0, {MakeItem(11, 5000)})}, Space(10), options);
    checker.Check(freed.mailsOpened == 1 && freed.itemsTaken == 1 && freed.deletes == 1,
                  "once the bot does not hold it, the mail is opened and taken");
    VisitPlan const full =
        PlanMailVisit({MakeMail(1, 0, {MakeUntakeable(11, 5000), MakeItem(12, 300)})}, Space(0), MailOptions{});
    checker.Check(UniqueMailIds(full).empty(), "a mail with an item left for space is not remembered as unique");

    checker.Check(AuctionMailCopper(0, {{35, 20}}) == 700, "a returned stack of 20 is worth 20 units (ED11a)");
    checker.Check(AuctionMailCopper(1000, {{35, 2}, {10, 0}}) == 1080 && AuctionMailCopper(1000, {}) == 1000,
                  "the money and every item count, one of unknown size as one unit");
}

// Planner PW12: the unspent record (UnspentRules.h). The mail half is stored from a real plan's verdicts
inline UnspentNow NowAt(uint32_t freeSlots, uint32_t waiting = 0, uint32_t expected = 0)
{
    UnspentNow now;
    now.level = 20;
    now.freeSlots = freeSlots;
    now.waiting = waiting;
    now.expected = expected;
    return now;
}

inline void CheckUnspentMail(Checker& checker)
{
    // EC43: the bank record stores a visit that moved nothing, and holds at no more room and no more due
    UnspentBank const idle = BankLeft(true, 2, 3, 1);
    checker.Check(idle.on && idle.freeSlots == 2 && idle.due == 3 && idle.deposit == 1 && !BankLeft(false, 2, 3, 1).on,
                  "a bank visit that moved nothing stores room and due count; one that moved something stores none");
    checker.Check(BankStands(idle, 2, 3, 1) && BankStands(idle, 1, 2, 0) && !BankStands(idle, 3, 3, 1) &&
                      !BankStands(idle, 2, 4, 1) && !BankStands(idle, 2, 3, 2),
                  "the bank record holds at the same or less room, due and deposit slots, and ends at more of any");
    std::vector<MailIn> const mails = {MakeMail(1, 0, {MakeItem(11, 5000)})};
    VisitPlan const full = PlanMailVisit(mails, Space(0), MailOptions{});
    UnspentRecord record;
    record.mail = MailLeft(LeftForSpace(full.verdicts), 0, 0, 0);
    checker.Check(record.mail.on && record.mail.freeSlots == 0, "a no_space leave stores the bot's free slots");

    UnspentOffer const same = CountedOffer(record, NowAt(0), {5000, 0, 0});
    checker.Check(same.seenCopper == 0 && record.mail.on,
                  "same free slots, no new mail: the seen worth is not offered");

    UnspentRecord later = record;
    checker.Check(CountedOffer(later, NowAt(0), {5000, 0, 0}).seenCopper == 0 &&
                      CountedOffer(later, NowAt(0), {5000, 0, 0}).seenCopper == 0,
                  "it keeps holding at every check while nothing changes");

    UnspentRecord freed = record;
    checker.Check(CountedOffer(freed, NowAt(1), {5000, 0, 0}).seenCopper == 5000 && !freed.mail.on,
                  "one more free slot: the seen worth is offered again and the record ends");
    checker.Check(CountedOffer(freed, NowAt(0), {5000, 0, 0}).seenCopper == 5000,
                  "an ended record does not hold again when the slots fall back (it ends by a change)");

    UnspentRecord mailed = record;
    checker.Check(CountedOffer(mailed, NowAt(0, 1), {5000, 0, 0}).seenCopper == 5000 && !mailed.mail.on,
                  "a new unread mail ends it");
    UnspentRecord sold = record;
    checker.Check(CountedOffer(sold, NowAt(0, 0, 700), {5000, 0, 0}).seenCopper == 5000 && !sold.mail.on,
                  "a sale's mail (more copper expected) ends it");

    checker.Check(
        MailStands(record.mail, 0, 0, 0) && !MailStands(record.mail, 1, 0, 0) && !MailStands(UnspentMail{}, 0, 0, 0),
        "the errand trigger's read: holds at the same slots, not above them, not without a record");

    VisitPlan const took = PlanMailVisit(mails, Space(5), MailOptions{});
    checker.Check(!MailLeft(LeftForSpace(took.verdicts), 5, 0, 0).on, "a visit that took everything stores no record");
    MailOptions refusing;
    refusing.refusedItems = {11};
    VisitPlan const refused = PlanMailVisit(mails, Space(5), refusing);
    checker.Check(refused.itemsLeft == 1 && !LeftForSpace(refused.verdicts) &&
                      !MailLeft(LeftForSpace(refused.verdicts), 5, 0, 0).on,
                  "an item the core refused is not a leave for room: no record");
    VisitPlan const copy = PlanMailVisit({MakeMail(1, 0, {MakeUntakeable(11, 5000)})}, Space(0), MailOptions{});
    checker.Check(!LeftForSpace(copy.verdicts), "a unique copy left is not a leave for room: no record");
}

// Economy 2 ED12: a purchase refused for want of room is offered again when a slot frees
inline void CheckUnspentShop(Checker& checker)
{
    constexpr std::uint16_t WATER = 1 << 1;
    constexpr std::uint16_t AMMO = 1 << 2;
    constexpr std::uint32_t DRINK = 159;
    constexpr std::uint32_t ARROW = 2512;
    auto const none = [](std::uint32_t, std::uint32_t) { return false; };
    UnspentRecord record;
    ShopRefused(record.shop, {WATER, DRINK, 5}, 0);
    checker.Check(RefusedKinds(record.shop, 0, none) == WATER,
                  "a refused water purchase with full bags: water is refused, the other kinds are not");
    ShopRefused(record.shop, {AMMO, ARROW, 200}, 0);
    checker.Check(
        RefusedKinds(record.shop, 0, none) == (WATER | AMMO) && RefusedKinds(record.shop, 0, none) == (WATER | AMMO),
        "a second refused kind is remembered beside the first, at every check while nothing changes");
    UnspentRecord shot = record;
    auto const arrowsFit = [](std::uint32_t item, std::uint32_t units) { return item == ARROW && units == 200; };
    checker.Check(RefusedKinds(shot.shop, 0, arrowsFit) == WATER && RefusedKinds(shot.shop, 0, none) == WATER,
                  "a lot of arrows fits the quiver again with the bags still full: ammo is offered, water is not");
    ShopRefused(shot.shop, {AMMO, ARROW, 200}, 0);
    ShopRefused(shot.shop, {AMMO, ARROW + 3, 200}, 0);
    checker.Check(RefusedKinds(shot.shop, 0, arrowsFit) == (WATER | AMMO),
                  "the last refusal of a kind counts, so two vendors do not lift each other's");
    checker.Check(RefusedKinds(record.shop, 1, none) == 0, "a slot frees: both are offered");
    checker.Check(RefusedKinds(record.shop, 0, none) == 0,
                  "an ended record does not hold again when the slots fall back");

    UnspentRecord other;
    ShopRefused(other.shop, {WATER, DRINK, 5}, 3);
    checker.Check(RefusedKinds(other.shop, 0, none) == 0, "a refusal with a slot free is no bag problem: no record");
}

inline void CheckUnspentAuction(Checker& checker)
{
    // Held lots: the gain is read at the first check after the visit, and the level is the visit's
    UnspentRecord record;
    record.auction = AuctionLeft(20, true, false);
    UnspentNow now = NowAt(0);
    now.gainKnown = true;
    now.stockGain = 4000;
    checker.Check(CountedOffer(record, now, {0, 4000, 0}).stockGain == 0 && record.auction.heldSettled,
                  "a held lot: the first check after the visit reads the stock and offers none of it");
    checker.Check(CountedOffer(record, now, {0, 4000, 0}).stockGain == 0, "same level, same gain: no auction offer");

    UnspentRecord rose = record;
    now.stockGain = 4001;
    checker.Check(CountedOffer(rose, now, {0, 4001, 0}).stockGain == 4001 && !rose.auction.held,
                  "a gain above the one held (a new stack, a better price): the stock is offered and the record ends");

    UnspentRecord fell = record;
    now.stockGain = 1000;
    checker.Check(CountedOffer(fell, now, {0, 1000, 0}).stockGain == 0 && fell.auction.gain == 1000,
                  "a gain that fell (a lot sold off) lowers the line and offers nothing");
    now.stockGain = 3000;
    checker.Check(CountedOffer(fell, now, {0, 3000, 0}).stockGain == 3000,
                  "a rise from the lowered line is new stock and is offered, though under the first gain");

    UnspentRecord leveled = record;
    UnspentNow up = NowAt(0);
    up.level = 21;
    up.gainKnown = true;
    up.stockGain = 4000;
    checker.Check(CountedOffer(leveled, up, {0, 4000, 0}).stockGain == 4000 && !leveled.auction.held,
                  "another level: the stock is offered and the record ends");

    UnspentRecord kept;
    kept.auction = AuctionLeft(20, false, false);
    now.stockGain = 4000;
    checker.Check(CountedOffer(kept, now, {0, 4000, 0}).stockGain == 4000,
                  "a visit that held no lot in the bags leaves no stock record");

    // Wanted lines no live lot satisfied: the same purse and no better lines buy nothing more
    UnspentRecord wanted;
    wanted.auction = AuctionLeft(20, false, true);
    UnspentNow idle = NowAt(0);
    idle.wantedWorth = 800;
    idle.spendable = 4000;
    checker.Check(CountedOffer(wanted, idle, {0, 0, 800}).wantedWorth == 0 && wanted.auction.wantedSettled,
                  "a visit that bought nothing: the wanted lines are not offered again at the same purse");
    UnspentRecord poorer = wanted;
    idle.spendable = 3000;
    checker.Check(CountedOffer(poorer, idle, {0, 0, 700}).wantedWorth == 0,
                  "less gold can buy no more than the visit could: still no offer");
    idle.spendable = 4000;
    UnspentRecord richer = wanted;
    idle.spendable = 4001;
    checker.Check(CountedOffer(richer, idle, {0, 0, 800}).wantedWorth == 800 && !richer.auction.wanted,
                  "more gold to spend: the wanted lines are offered and the record ends");
    UnspentRecord line = wanted;
    idle.spendable = 4000;
    idle.wantedWorth = 1200;
    checker.Check(CountedOffer(line, idle, {0, 0, 1200}).wantedWorth == 1200 && !line.auction.wanted,
                  "a new wanted line (more worth): offered and the record ends");

    UnspentRecord acted;
    acted.auction = AuctionLeft(20, false, false);
    idle.wantedWorth = 800;
    checker.Check(CountedOffer(acted, idle, {0, 0, 800}).wantedWorth == 800,
                  "a visit that listed or bought something leaves no wanted record");

    // A visit's record replaces the one before it
    UnspentRecord replaced;
    replaced.auction = AuctionLeft(20, true, true);
    replaced.auction = AuctionLeft(20, false, false);
    checker.Check(!replaced.auction.held && !replaced.auction.wanted, "the next visit's end replaces the record");
}

// Guilds WGU4a: a mail to send
inline SendItemIn SendItem(uint32_t entry, uint32_t count, uint32_t free)
{
    SendItemIn item;
    item.entry = entry;
    item.count = count;
    item.free = free;
    return item;
}

inline void CheckSend(Checker& checker)
{
    constexpr uint32_t CLOTH = 2589;
    constexpr uint32_t ORE = 2770;
    checker.Check(Postage(0) == 30 && Postage(1) == 30 && Postage(12) == 360, "30 copper an item, 30 with none");
    checker.Check(SendCost(2, GOLD) == GOLD + 60 && SendCost(1, MAIL_WORTH_CAP) == uint64_t{MAIL_WORTH_CAP} + 30,
                  "the cost is the money and the postage, and does not wrap");

    std::vector<SendItemIn> const cloth = {SendItem(CLOTH, 20, 20)};
    checker.Check(JudgeSend(true, cloth, 0, 30) == SendWord::None, "a stack and its postage: asked");
    checker.Check(JudgeSend(true, cloth, 0, 29) == SendWord::NoGold, "one copper short of the postage");
    checker.Check(JudgeSend(true, {}, GOLD, GOLD + 30) == SendWord::None &&
                      JudgeSend(true, {}, GOLD, GOLD + 29) == SendWord::NoGold,
                  "gold needs its sum and 30 copper");
    checker.Check(JudgeSend(true, {}, MAIL_WORTH_CAP, MAIL_WORTH_CAP) == SendWord::NoGold,
                  "a sum beyond 32 bits is no small one");
    checker.Check(
        JudgeSend(true, std::vector<SendItemIn>(12, SendItem(CLOTH, 1, 13)), 0, GOLD) == SendWord::None &&
            JudgeSend(true, std::vector<SendItemIn>(13, SendItem(CLOTH, 1, 13)), 0, GOLD) == SendWord::TooMany,
        "twelve items a mail");
    checker.Check(JudgeSend(false, cloth, 0, GOLD) == SendWord::UnknownReceiver, "no such receiver");

    std::vector<SendItemIn> bound = {SendItem(CLOTH, 20, 20), SendItem(ORE, 1, 1)};
    bound[1].bound = true;
    checker.Check(JudgeSend(true, bound, 0, GOLD) == SendWord::Bound, "one bound item refuses the mail");
    checker.Check(JudgeSend(true, bound, 0, 0) == SendWord::Bound, "the item's reason comes before the purse's");
    bound[0].held = false;
    checker.Check(JudgeSend(true, bound, 0, GOLD) == SendWord::Gone, "an item that left the bags");

    checker.Check(JudgeSend(true, {SendItem(CLOTH, 20, 25), SendItem(CLOTH, 5, 25)}, 0, GOLD) == SendWord::None,
                  "two stacks within the unmarked units");
    checker.Check(JudgeSend(true, {SendItem(CLOTH, 20, 24), SendItem(CLOTH, 5, 24)}, 0, GOLD) == SendWord::Marked,
                  "two stacks that each fit, but not together");
    checker.Check(JudgeSend(true, {SendItem(CLOTH, 20, 20), SendItem(ORE, 10, 9)}, 0, GOLD) == SendWord::Marked,
                  "each entry has its own marks");

    checker.Check(JudgeSent(2, 2, GOLD, GOLD - 60, 60) == SendWord::Sent, "both items left");
    checker.Check(JudgeSent(2, 2, GOLD, GOLD + 500, 60) == SendWord::Sent, "sent, though money came in meanwhile");
    checker.Check(JudgeSent(2, 0, GOLD, GOLD, 60) == SendWord::Core && JudgeSent(2, 0, GOLD, 0, 60) == SendWord::Core,
                  "the items stayed: the core refused, whatever the purse did");
    checker.Check(JudgeSent(0, 0, GOLD, GOLD - 130, 130) == SendWord::Sent &&
                      JudgeSent(0, 0, GOLD, GOLD, 130) == SendWord::Core &&
                      JudgeSent(0, 0, GOLD, GOLD - 129, 130) == SendWord::Core &&
                      JudgeSent(0, 0, GOLD, GOLD + 1, 130) == SendWord::Core,
                  "gold only: the purse fell by the sum and the postage");
    checker.Check(MayHaveGone(2, 2, GOLD, GOLD + 500) && !MayHaveGone(2, 0, GOLD, 0) && !MayHaveGone(2, 1, GOLD, 0),
                  "judged later: the items decide");
    checker.Check(MayHaveGone(0, 0, GOLD, GOLD - 1) && !MayHaveGone(0, 0, GOLD, GOLD),
                  "judged later, gold only: any fall of the purse, as other gold may have come in");
    checker.Check(std::string(SendWordOf(SendWord::Sent)) == "sent" &&
                      std::string(SendWordOf(SendWord::UnknownReceiver)) == "unknown_receiver" &&
                      std::string(SendWordOf(SendWord::Bound)) == "bound" &&
                      std::string(SendWordOf(SendWord::Marked)) == "marked" &&
                      std::string(SendWordOf(SendWord::NoGold)) == "no_gold",
                  "the row's words");
}
}  // namespace MailSelftestDetail

// Guilds WGU4c: a mail of an order's materials is left for the order's word or goes back, nothing taken from it
namespace MailSelftestDetail
{
inline void CheckOrderMail(Checker& checker)
{
    std::vector<MailIn> mails = {MakeMail(1, 5, {MakeItem(11, 40)}), MakeMail(2, 5, {MakeItem(21, 40)}),
                                 MakeMail(3, 5, {MakeItem(31, 40)}), MakeMail(4, 5, {MakeItem(41, 40)})};
    mails[0].orderPending = true;
    mails[1].orderOver = true;
    mails[1].order = 77;
    mails[2].orderOver = true;
    mails[2].delivered = false;
    BagSpace space;
    space.freeSlots = 5;
    VisitPlan const plan = PlanMailVisit(mails, space, MailOptions{});
    checker.Show("order mail", plan);
    checker.Check(plan.verdicts[0].choice == MailChoice::Skip && plan.verdicts[0].reason == MailReason::OrderPending,
                  "materials of an order that waits for the word stay in the mail");
    checker.Check(plan.verdicts[1].choice == MailChoice::Return && plan.verdicts[1].reason == MailReason::OrderOver,
                  "materials of an order that is over go back");
    checker.Check(plan.verdicts[2].reason == MailReason::NotDelivered, "not before the mail is delivered");
    checker.Check(plan.verdicts[3].itemsTaken == 1 && plan.itemsTaken == 1 && plan.money == 5 && plan.mailsOpened == 1,
                  "another mail is taken as ever");
    bool const once =
        std::count_if(plan.steps.begin(), plan.steps.end(), [](Step const& step)
                      { return step.kind == StepKind::Return && step.mailId == 2 && step.order == 77; }) == 1;
    bool const only = std::all_of(plan.steps.begin(), plan.steps.end(), [](Step const& step)
                                  { return step.mailId == 4 || (step.mailId == 2 && step.kind == StepKind::Return); });
    checker.Check(once && only, "one return with its order, no other step on the order mails");
    checker.Check(std::string(ChoiceWord(MailChoice::Return)) == "return" &&
                      std::string(ReasonWord(MailReason::OrderPending)) == "order_pending" &&
                      std::string(ReasonWord(MailReason::OrderOver)) == "order_over",
                  "the order mail's words");
}
}  // namespace MailSelftestDetail

// Runs every scenario; returns the checks run and failed
inline MailSelftestDetail::Result RunMailRulesSelftest(std::vector<std::string>& lines)
{
    using namespace MailSelftestDetail;
    Result result;
    Checker checker(lines, result);
    CheckFits(checker);
    CheckShortSpace(checker);
    CheckLeftAlone(checker);
    CheckTextAndEmpty(checker);
    CheckMoneyAndBigItem(checker);
    CheckStacksAndRefusals(checker);
    CheckErrandWorth(checker, lines);
    CheckUnique(checker);
    CheckWaiting(checker);
    CheckUnspentMail(checker);
    CheckUnspentShop(checker);
    CheckUnspentAuction(checker);
    CheckSend(checker);
    CheckOrderMail(checker);
    lines.push_back("MAIL selftest: " + std::to_string(result.checks) + " checks, " + std::to_string(result.failed) +
                    " failed" + (result.failed ? "" : " (PASS)"));
    return result;
}
}  // namespace BankMail

#endif
