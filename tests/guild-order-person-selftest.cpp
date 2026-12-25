/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the craft orders a person asks (src/Bot/GuildOrderLegs.h JudgeHandMail, GuildOrderLedger.h,
// guilds WGU6g): cases, random courses and a control per rule.
//
// The world is a person who mails what it likes, a crafter bot that acts by the rules the server asks, their mailboxes,
// the real ledger and its table. The person sends too little, too much, other things, gold, cash on delivery, two
// halves, the same twice, too late, and gifts before it ever ordered. It cancels, one of the two leaves the guild, the
// crafter loses its tool, its bags are full, an order lapses, the server stops or crashes, and the ids of deleted mails
// come again. Held against it:
// - whatever the person sent for an order comes back to it, as sent or as the product;
// - the crafter keeps what was no order's, and it goes back to nobody; cash on delivery is not touched;
// - what of the person's lies in the crafter's bags is held (HeldUnits);
// - every order ends, and no mail of the person's lies unread.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "GuildOrderLegs.h"

namespace
{
using namespace GuildOrderRules;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

constexpr uint32_t PERSON = 10;
constexpr uint32_t CRAFTER = 11;
constexpr uint32_t ROBE = 100;  // 4 cloth and a gem
constexpr uint32_t BELT = 101;  // 3 cloth
constexpr uint32_t CLOTH = 300;
constexpr uint32_t GEM = 301;
constexpr uint32_t FISH = 302;

struct Rules
{
    MailRead (*read)(MailFacts const&, BotOrders const&) = JudgeMail;
    Duty (*duty)(Order const&, uint32_t, WorkFacts const&) = DutyOf;
    std::vector<Material> (*load)(Order const&, Leg, WorkFacts const&) = LoadOf;
    Event (*event)(Order const&, Leg, Parcel const&) = EventOfSend;
    uint32_t (*held)(BotOrders const&, uint32_t) = HeldUnits;
    bool (*inMail)(MailFacts const&, Order const&) = IsMaterialMail;
    bool mailsUpTo = true;
};

Order OrderOf(uint32_t item, uint32_t casts, uint32_t perCast = 1)
{
    Order order;
    order.id = 7;
    order.guild = 1;
    order.asker = PERSON;
    order.crafter = CRAFTER;
    order.item = item;
    order.units = casts * perCast;
    order.spell = item + 100;
    order.materials = item == ROBE ? std::vector<Material>{{CLOTH, 4 * casts}, {GEM, casts}}
                                   : std::vector<Material>{{CLOTH, 3 * casts}};
    order.byPerson = true;
    order.afterMail = 50;
    return order;
}

Order In(State state, std::vector<Material> extra = {})
{
    Order order = OrderOf(ROBE, 2);
    MoveTo(order, state);
    order.mail = 51;
    order.extra = std::move(extra);
    return order;
}

struct Case
{
    std::string name;
    bool ok;
};

std::vector<Case> Cases(Rules const& r)
{
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    using Items = std::vector<Material>;
    auto const mail = [](Items items, uint32_t id = 60, uint32_t money = 0)
    { return MailFacts{{}, PERSON, false, false, id, false, money, std::move(items)}; };
    BotOrders waits;
    waits.toMake = {OrderOf(ROBE, 2)};  // 8 cloth and 2 gems
    auto const is = [](MailRead const& read, MailStep step, HandMail hand, Items const& units = {})
    { return read.step == step && read.hand == hand && read.units == units; };

    MailRead const exact = r.read(mail({{CLOTH, 8}, {GEM, 2}}), waits);
    add("exact",
        is(exact, MailStep::Tell, HandMail::Accepted) && exact.tell == Event::MaterialsSent && exact.order == 7);
    add("in several stacks",
        is(r.read(mail({{CLOTH, 5}, {GEM, 1}, {CLOTH, 3}, {GEM, 1}}), waits), MailStep::Tell, HandMail::Accepted));
    add("more than needed",
        is(r.read(mail({{CLOTH, 11}, {GEM, 3}}), waits), MailStep::Tell, HandMail::Accepted, {{CLOTH, 3}, {GEM, 1}}));
    MailRead const less = r.read(mail({{CLOTH, 6}}), waits);
    add("less: back, and what is missing", is(less, MailStep::SendBack, HandMail::Short, {{CLOTH, 2}, {GEM, 2}}));
    add("less: the order still waits", !less.tell && less.order == 7);
    add("with a fish", is(r.read(mail({{CLOTH, 8}, {GEM, 2}, {FISH, 1}}), waits), MailStep::SendBack, HandMail::Mixed));
    add("with gold", is(r.read(mail({{CLOTH, 8}, {GEM, 2}}, 60, 1), waits), MailStep::SendBack, HandMail::Mixed));

    add("a letter", is(r.read(mail({}), waits), MailStep::Take, HandMail::None));
    add("gold alone", is(r.read(mail({}, 60, 500), waits), MailStep::Take, HandMail::None));
    add("a fish alone", is(r.read(mail({{FISH, 1}}), waits), MailStep::Take, HandMail::None));
    add("a mail from before the order",
        is(r.read(mail({{CLOTH, 8}, {GEM, 2}}, 50), waits), MailStep::Take, HandMail::None));
    MailFacts other = mail({{CLOTH, 8}, {GEM, 2}});
    other.sender = 12;
    add("another person's cloth", is(r.read(other, waits), MailStep::Take, HandMail::None));
    MailFacts cod = mail({{CLOTH, 8}, {GEM, 2}});
    cod.cod = true;
    add("cash on delivery", is(r.read(cod, waits), MailStep::Take, HandMail::None));
    MailFacts returned = mail({{CLOTH, 8}, {GEM, 2}});
    returned.returned = true;
    add("the crafter's own mail, come back", is(r.read(returned, waits), MailStep::Take, HandMail::None));

    // A person that answers a bot's mail keeps its mark in the subject
    for (Leg const leg : {Leg::Materials, Leg::Product, Leg::Back})
    {
        MailFacts answer = mail({{CLOTH, 6}});
        answer.mark = {7, leg};
        add("a mark is no proof",
            is(r.read(answer, waits), MailStep::SendBack, HandMail::Short, {{CLOTH, 2}, {GEM, 2}}));
        answer.items.clear();
        MailRead const letter = r.read(answer, waits);
        add("a mark on a letter", letter.step == MailStep::Take && !letter.tell);
    }

    // Once judged
    BotOrders works;
    works.toMake = {In(State::Sent)};
    add("the accepted mail, half empty", r.read(mail({{GEM, 1}}, 51), works).step == MailStep::Take);
    add("a second mail", is(r.read(mail({{CLOTH, 8}, {GEM, 2}}), works), MailStep::SendBack, HandMail::NotWaiting));
    works.toMake = {In(State::Returning)};
    MailRead const owed = r.read(mail({{CLOTH, 8}, {GEM, 2}}, 51), works);
    add("the accepted mail, owed back unopened",
        owed.step == MailStep::SendBack && owed.tell == Event::MaterialsReturned && owed.order == 7);
    MailFacts opened = mail({{GEM, 1}}, 51);
    opened.opened = true;
    add("the accepted mail, owed back opened", r.read(opened, works).step == MailStep::Take);
    BotOrders over;
    over.closed = {OrderOf(ROBE, 2)};
    EndOrder(over.closed[0], End::Cancelled, Holder::Asker);
    add("too late", is(r.read(mail({{CLOTH, 8}, {GEM, 2}}), over), MailStep::SendBack, HandMail::NotWaiting));
    add("too late, a part", is(r.read(mail({{CLOTH, 1}}), over), MailStep::SendBack, HandMail::NotWaiting));
    add("a fish after the end", is(r.read(mail({{FISH, 1}}), over), MailStep::Take, HandMail::None));
    add("no order at all", is(r.read(mail({{CLOTH, 8}, {GEM, 2}}), {}), MailStep::Take, HandMail::None));

    // Two orders wait
    BotOrders two = waits;
    two.toMake.push_back(OrderOf(BELT, 3));
    two.toMake[1].id = 8;
    add("two: the one it fits", r.read(mail({{CLOTH, 9}}), two).order == 8);
    add("two: the one it fits best", r.read(mail({{CLOTH, 12}}), two).order == 8);
    two.toMake[1] = OrderOf(ROBE, 2);
    two.toMake[1].id = 8;
    add("two: the older one", r.read(mail({{CLOTH, 8}, {GEM, 2}}), two).order == 7);
    two.toMake[0] = In(State::Sent);
    add("two: the one that waits", r.read(mail({{CLOTH, 8}, {GEM, 2}}), two).order == 8);
    two.closed = over.closed;
    add("two: a closed one does not count", r.read(mail({{CLOTH, 8}, {GEM, 2}}), two).order == 8);

    // The crafter's part
    using Do = Duty::Kind;
    Order const extra = In(State::Sent, {{CLOTH, 3}});
    WorkFacts const done{{0, 0}, 2, 1, false, true, {3}};
    add("the product, with what was over", r.duty(extra, CRAFTER, done) == Duty{Do::Send, Leg::Product} &&
                                               r.load(extra, Leg::Product, done) == Items{{ROBE, 2}, {CLOTH, 3}});
    Order const owes = In(State::Returning, {{CLOTH, 3}});
    add("the materials, with what was over",
        r.load(owes, Leg::Back, {{8, 2}, 0, 1, false, true, {3}}) == Items{{CLOTH, 11}, {GEM, 2}});
    add("nothing left to give", r.duty(owes, CRAFTER, {{0, 0}, 0, 1, false, true, {0}}) == Duty{Do::Settle});
    add("nothing left, but its mail is there", r.duty(owes, CRAFTER, {{0, 0}, 0, 1, true, true, {0}}) == Duty{});
    Order bots = owes;
    bots.byPerson = false;
    bots.extra.clear();
    add("a bot's order waits", r.duty(bots, CRAFTER, {{0, 0}, 0, 1, false, true, {}}) == Duty{});
    Order const rest = In(State::Rest, {{ROBE, 1}, {CLOTH, 3}});
    add("the rest", r.duty(rest, CRAFTER, {{0, 0}, 0, 1, false, true, {1, 3}}) == Duty{Do::Send, Leg::Back} &&
                        r.load(rest, Leg::Back, {{0, 0}, 0, 1, false, true, {1, 3}}) == rest.extra);

    BotOrders holds;
    holds.toMake = {extra};
    add("held: the materials and what was over", r.held(holds, CLOTH) == 11 && r.held(holds, ROBE) == 2);
    holds.toMake = {rest};
    add("held: the rest alone", r.held(holds, CLOTH) == 3 && r.held(holds, ROBE) == 1 && r.held(holds, GEM) == 0);

    std::vector<BagStack> many;
    for (uint32_t guid = 1; guid <= 14; ++guid)
        many.push_back({guid, guid < 14 ? CLOTH : GEM, 1});
    Parcel const part = ParcelOf(many, {{CLOTH, 13}, {GEM, 1}}, true);
    add("a mail too small for all", part.items.size() == ORDER_STACKS && part.rest == Items{{CLOTH, 1}, {GEM, 1}} &&
                                        r.event(owes, Leg::Back, part) == Event::PartSent &&
                                        r.event(extra, Leg::Product, part) == Event::PartSent &&
                                        r.event(bots, Leg::Back, part) == Event::MaterialsReturned);
    add("a mail for all", r.event(extra, Leg::Product, {}) == Event::ProductSent);
    add("the materials' mail", r.inMail(mail({}, 51), extra) && !r.inMail(mail({}, 52), extra));
    return cases;
}

// ---- Random courses

struct Letter
{
    MailFacts facts;  // its items: what is left in it
    std::vector<BagStack> stacks;
    uint32_t delay = 0;
    bool forOrder = false;  // it holds a material the person had ordered with: all of it is to come back
};

struct Totals
{
    uint32_t filled = 0;
    uint32_t parts = 0;
    uint32_t accepted = 0;
    uint32_t extra = 0;
    uint32_t sentBack[5] = {};  // by HandMail
    uint32_t settled = 0;
    uint32_t restarts = 0;
    uint32_t reused = 0;  // restarts that give a mail id once more
};

struct World
{
    World(Rules const& rules, uint32_t seed, Totals& totals) : r(rules), t(totals), random(seed) {}

    uint32_t Below(uint32_t end) { return std::uniform_int_distribution<uint32_t>(0, end - 1)(random); }

    uint32_t Worth(uint32_t entry, uint32_t units) const
    {
        return units * (entry == ROBE ? 10 / perCast : entry == BELT ? 6 / perCast : entry == FISH ? 100 : 2);
    }
    uint32_t WorthOf(Letter const& letter) const
    {
        uint32_t worth = letter.facts.money * 1000;
        for (BagStack const& stack : letter.stacks)
            worth += Worth(stack.entry, stack.units);
        return worth;
    }
    uint32_t PersonsWorth() const
    {
        uint32_t worth = gold * 1000;
        for (auto const& [entry, units] : persons)
            worth += Worth(entry, units);
        for (Letter const& letter : personsBox)
            worth += WorthOf(letter);
        return worth;
    }
    uint32_t InBags(uint32_t entry) const
    {
        uint32_t units = 0;
        for (BagStack const& stack : bags)
            units += stack.entry == entry ? stack.units : 0;
        return units;
    }
    uint32_t BagsWorth() const
    {
        uint32_t worth = 0;
        for (BagStack const& stack : bags)
            worth += Worth(stack.entry, stack.units);
        return worth;
    }

    void Refresh(Letter& letter)
    {
        letter.facts.items.clear();
        for (BagStack const& stack : letter.stacks)
            letter.facts.items.push_back({stack.entry, stack.units});
    }

    // ---- The server

    // The write comes before the view, as in GuildBook::Flush
    void Flush()
    {
        for (Ledger::Change const& change : ledger.TakeChanges())
            t.filled += change.order.end == End::Filled;
        for (uint32_t const id : ledger.TakeDeletes())
            table.erase(id);
        for (Row const& row : ledger.TakeWrites())
            table[row.id] = row;
        view = ledger.View()[CRAFTER];
    }

    void Restart()
    {
        ++t.restarts;
        ledger = Ledger(1766600000);
        for (auto const& [id, row] : table)
            if (!ledger.Load(row))
                fault = "a written row does not load";
        uint32_t highest = 0;
        for (std::vector<Letter> const* box : {&personsBox, &craftersBox})
            for (Letter const& letter : *box)
                highest = std::max(highest, letter.facts.id);
        t.reused += highest + 1 < nextMail;
        nextMail = highest + 1;
        if (r.mailsUpTo && ledger.KnowsMails())
            ledger.MailsUpTo(highest);
        Flush();
    }

    void Tell(uint32_t id, Event event, Brought const& brought = {})
    {
        ledger.Tell(id, CRAFTER, event, 0, brought);
        Flush();
    }
    // The word of a mail that is out is lost in a crash
    void TellSent(uint32_t id, Event event, Brought const& brought = {})
    {
        if (crashes && !Below(4))
            Restart();
        else
            Tell(id, event, brought);
    }

    // ---- The person

    void Ask()
    {
        Order order = OrderOf(Below(2) ? ROBE : BELT, 1 + Below(8), perCast);
        order.afterMail = 0;
        for (Letter const& letter : craftersBox)
            order.afterMail = std::max(order.afterMail, letter.facts.id);
        if (ledger.Put(order, 0) == Ask::Ask)
            for (Material const& each : order.materials)
                wanted.insert(each.entry);
        Flush();
    }

    void Mail(std::map<uint32_t, uint32_t> const& contents, uint32_t money, bool cod)
    {
        Letter letter;
        for (auto const& [entry, units] : contents)
            for (uint32_t left = std::min(units, persons[entry]); left && letter.stacks.size() < ORDER_STACKS;)
            {
                uint32_t const part = letter.stacks.size() > 8 ? left : std::min(left, 1 + Below(grain));
                letter.stacks.push_back({nextGuid++, entry, part});
                persons[entry] -= part;
                left -= part;
                letter.forOrder |= wanted.contains(entry);
            }
        letter.facts.money = std::min(money, gold);
        gold -= letter.facts.money;
        letter.facts.sender = PERSON;
        letter.facts.id = nextMail++;
        letter.facts.cod = cod;
        // An answer to a mail of the crafter's: a product, or materials given back
        if (!Below(5) && !view.toMake.empty())
            letter.facts.mark = {view.toMake[0].id, static_cast<Leg>(2 + Below(2))};
        letter.delay = Below(4);
        Refresh(letter);
        craftersBox.push_back(std::move(letter));
    }

    void MailSomething()
    {
        std::map<uint32_t, uint32_t> units;
        if (!view.toMake.empty())
        {
            Order const& order = view.toMake[Below(static_cast<uint32_t>(view.toMake.size()))];
            for (Material const& each : order.materials)
                units[each.entry] = each.units;
        }
        else
            units = {{CLOTH, 1 + Below(20)}, {GEM, Below(4)}};
        uint32_t money = 0;
        bool cod = false;
        switch (Below(10))
        {
            case 0:
                units[CLOTH] += 1 + Below(30);
                units[GEM] += Below(2);
                break;
            case 1:
                units[CLOTH] -= 1;
                break;
            case 2:
                units[FISH] = 1;
                break;
            case 3:
                money = 1;
                break;
            case 4:
                units = {{FISH, Below(2)}};
                money = Below(2);
                break;
            case 5:
                cod = true;
                break;
            case 6:
            {
                std::map<uint32_t, uint32_t> half = units;
                for (auto& [entry, count] : half)
                    units[entry] -= count /= 2;
                Mail(half, 0, false);
                break;
            }
            case 7:
                Mail(units, 0, false);
                break;
            default:
                break;
        }
        Mail(units, money, cod);
    }

    void TakeAll()
    {
        std::erase_if(personsBox,
                      [this](Letter& letter)
                      {
                          if (letter.delay && letter.delay--)
                              return false;
                          for (BagStack const& stack : letter.stacks)
                              persons[stack.entry] += stack.units;
                          gold += letter.facts.money;
                          return true;
                      });
    }

    // ---- The crafter

    void Visit()
    {
        for (std::size_t i = 0; i < craftersBox.size() && fault.empty();)
        {
            Letter& letter = craftersBox[i];
            if (letter.delay)
            {
                --letter.delay;
                ++i;
                continue;
            }
            MailRead const read = r.read(letter.facts, view);
            if (read.step == MailStep::Tell)
            {
                ++t.accepted;
                t.extra += !read.units.empty();
                Tell(read.order, *read.tell, {letter.facts.id, read.units});
                ++i;
                continue;
            }
            if (read.step == MailStep::SendBack)
            {
                if (!letter.forOrder || letter.facts.cod)
                    fault = "a mail that was no order's went back";
                ++t.sentBack[static_cast<std::size_t>(read.hand)];
                Letter back = std::move(letter);
                back.facts.sender = CRAFTER;
                back.facts.returned = true;
                back.delay = Below(3);
                personsBox.push_back(std::move(back));
                craftersBox.erase(craftersBox.begin() + static_cast<std::ptrdiff_t>(i));
                if (read.tell)
                    TellSent(read.order, *read.tell);
                continue;
            }
            if (letter.facts.cod)
            {
                ++i;
                continue;
            }
            letter.facts.opened = true;
            if (!letter.forOrder)
                gifts += WorthOf(letter);
            takenGold += letter.facts.money * 1000;
            letter.facts.money = 0;
            bool const full = letter.forOrder && letter.stacks.size() > 1 && !Below(4);
            for (std::size_t const left = full ? 1 + Below(static_cast<uint32_t>(letter.stacks.size()) - 1) : 0;
                 letter.stacks.size() > left; letter.stacks.pop_back())
                bags.push_back(letter.stacks.back());
            Refresh(letter);
            if (full)
                ++i;
            else
                craftersBox.erase(craftersBox.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    void Use(uint32_t entry, uint32_t units)
    {
        for (BagStack& stack : bags)
            if (stack.entry == entry)
            {
                uint32_t const part = std::min(stack.units, units);
                stack.units -= part;
                units -= part;
            }
        if (units)
            fault = "a cast without its materials";
        std::erase_if(bags, [](BagStack const& stack) { return !stack.units; });
    }

    void Work()
    {
        std::vector<OrderWork> works;
        for (Order const& order : view.toMake)
        {
            WorkFacts facts;
            facts.perCast = perCast;
            facts.canMake = canMake;
            facts.inMail = std::any_of(craftersBox.begin(), craftersBox.end(), [&](Letter const& letter)
                                       { return !letter.stacks.empty() && r.inMail(letter.facts, order); });
            works.push_back({&order, facts});
        }
        if (works.empty())
            return;
        ShareBags(works, CRAFTER, [this](uint32_t entry) { return InBags(entry); }, [](uint32_t) { return 0u; });
        OrderWork const& work = works[Below(static_cast<uint32_t>(works.size()))];
        Order const order = *work.order;
        Duty const duty = r.duty(order, CRAFTER, work.facts);
        switch (duty.kind)
        {
            case Duty::Kind::GiveUp:
                Tell(order.id, Event::GaveUp);
                break;
            case Duty::Kind::Settle:
                ++t.settled;
                Tell(order.id, Event::MaterialsReturned);
                break;
            case Duty::Kind::Craft:
                for (uint32_t casts = 1 + Below(duty.casts); casts && fault.empty(); --casts)
                {
                    Use(CLOTH, order.item == ROBE ? 4 : 3);
                    if (order.item == ROBE)
                        Use(GEM, 1);
                    bags.push_back({nextGuid++, order.item, perCast});
                }
                break;
            case Duty::Kind::Send:
                Send(order, duty.leg, work.facts);
                break;
            default:
                break;
        }
    }

    void Send(Order const& order, Leg leg, WorkFacts const& facts)
    {
        Parcel const parcel = ParcelOf(bags, r.load(order, leg, facts), MayGoInParts(order, leg));
        if (parcel.split)
        {
            auto const stack = std::find_if(bags.begin(), bags.end(),
                                            [&parcel](BagStack const& each) { return each.guid == parcel.split; });
            stack->units -= parcel.splitUnits;
            BagStack const off{nextGuid++, stack->entry, parcel.splitUnits};
            bags.push_back(off);
            return;
        }
        if (parcel.items.empty())
            return;
        Letter letter;
        letter.facts.sender = CRAFTER;
        letter.facts.id = nextMail++;
        letter.delay = Below(3);
        for (uint32_t const guid : parcel.items)
        {
            auto const stack =
                std::find_if(bags.begin(), bags.end(), [guid](BagStack const& each) { return each.guid == guid; });
            letter.stacks.push_back(*stack);
            bags.erase(stack);
        }
        personsBox.push_back(std::move(letter));
        Event const event = r.event(order, leg, parcel);
        t.parts += event == Event::PartSent;
        TellSent(order.id, event, {0, parcel.rest});
    }

    // ---- The course

    void Incident()
    {
        switch (Below(12))
        {
            case 0:
            case 1:
                if (!view.toMake.empty())
                    ledger.Cancel(view.toMake[Below(static_cast<uint32_t>(view.toMake.size()))].id, PERSON, 0);
                break;
            case 2:
                canMake = !canMake;
                break;
            case 3:
                personGuild = 0;
                break;
            case 4:
            case 5:
            case 6:
                Restart();
                break;
            case 7:
                // The closed ones have a time of their own
                if (!ledger.ClosedSize())
                    ledger.Age(CRAFTER, Below(2) ? SEND_WITHIN : CRAFT_WITHIN, 0);
                break;
            default:
                break;
        }
        if (Order const* open = ledger.Next())
            ledger.Look(open->id, {true, true, true, personGuild, 1}, 0);
        Flush();
    }

    bool IsOver() const
    {
        return !ledger.Size() && personsBox.empty() &&
               std::all_of(craftersBox.begin(), craftersBox.end(), [](Letter const& each) { return each.facts.cod; });
    }

    // The first fault; empty: none
    std::string Run()
    {
        perCast = 1 + Below(2);
        crashes = !Below(3);
        grain = Below(3) ? 20 : 3;
        // A crafter with materials of its own may send twice after a crash
        uint32_t const own = crashes ? 0 : Below(3);
        for (uint32_t i = 0; i < own; ++i)
            for (uint32_t const entry : {CLOTH, GEM, ROBE})
                bags.push_back({nextGuid++, entry, 1 + Below(6)});
        persons = {{CLOTH, 200}, {GEM, 40}, {FISH, 5}};
        gold = 5;
        uint32_t const persons0 = PersonsWorth();
        uint32_t const crafters0 = BagsWorth();

        uint32_t const active = 30 + Below(50);
        for (uint32_t step = 0; step < 900 && fault.empty(); ++step)
        {
            if (step > active + 100 && IsOver())
                break;
            if (step == active + 100)
                while (Order const* open = ledger.Next())
                    if (!ledger.Cancel(open->id, PERSON, 0))
                        break;
            Flush();
            switch (Below(step < active ? 9 : 4))
            {
                case 0:
                    Visit();
                    break;
                case 1:
                case 2:
                    Work();
                    break;
                case 3:
                    TakeAll();
                    break;
                case 4:
                    Ask();
                    break;
                case 5:
                case 6:
                    MailSomething();
                    break;
                case 7:
                    Incident();
                    break;
                default:
                    break;
            }
            if (!crashes && fault.empty())
                CheckHeld(crafters0);
        }
        if (!fault.empty())
            return fault;
        if (ledger.Size())
            return "an order without an end";
        if (!IsOver())
            return "a mail without a reader";
        uint32_t cod = 0;
        for (Letter const& letter : craftersBox)
            cod += WorthOf(letter);
        uint32_t const persons1 = PersonsWorth() + cod + gifts;
        if (persons1 < persons0)
            return "the person lost by it";
        // After a crash a gift may have gone where an order's units were
        if (!crashes && persons1 != persons0)
            return "the crafter lost by it";
        return "";
    }

    // The person's units in the crafter's bags are those above its own and the gifts
    void CheckHeld(uint32_t own)
    {
        uint32_t held = 0;
        for (uint32_t const entry : {ROBE, BELT, CLOTH, GEM, FISH})
            held += Worth(entry, std::min(InBags(entry), r.held(view, entry)));
        uint32_t given = gifts;
        given -= std::min(given, takenGold);
        if (BagsWorth() > own + given + held)
            fault = "units that nobody holds";
    }

    Rules const& r;
    Totals& t;
    std::mt19937 random;
    Ledger ledger{1766500000};
    std::map<uint32_t, Row> table;
    BotOrders view;
    uint32_t nextGuid = 1;
    uint32_t nextMail = 1000;
    uint32_t perCast = 1;
    uint32_t grain = 20;                   // the most units in a stack the person mails
    std::map<uint32_t, uint32_t> persons;  // units by entry
    uint32_t gold = 0;
    std::vector<BagStack> bags;  // the crafter's
    std::vector<Letter> personsBox;
    std::vector<Letter> craftersBox;
    uint32_t gifts = 0;         // the worth of what the crafter took that was no order's
    uint32_t takenGold = 0;     // worth, in no bag
    std::set<uint32_t> wanted;  // the materials it ever ordered with
    bool canMake = true;
    bool crashes = false;
    uint32_t personGuild = 1;
    std::string fault;
};

std::string Search(Rules const& r, uint32_t courses, Totals& totals)
{
    for (uint32_t seed = 1; seed <= courses; ++seed)
        if (std::string const fault = World(r, seed, totals).Run(); !fault.empty())
            return fault + " (seed " + std::to_string(seed) + ")";
    return "";
}

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
    char const* seen;  // how the courses' fault begins; empty: any fault
};

using Read = MailRead;

Control const CONTROLS[] = {
    {"takes a person's mail as any other", [](Rules& r)
     { r.read = [](MailFacts const&, BotOrders const&) { return Read{MailStep::Take, std::nullopt, 0}; }; }, ""},
    {"forgets what was over",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             Read read = JudgeMail(mail, own);
             read.units.clear();
             return read;
         };
     },
     ""},
    {"accepts gold and other things",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             MailFacts blind = mail;
             blind.money = 0;
             std::erase_if(blind.items, [](Material const& each) { return each.entry == FISH; });
             return JudgeMail(blind, own);
         };
     },
     ""},
    {"accepts too little",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             Read read = JudgeMail(mail, own);
             return read.hand == HandMail::Short ? Read{MailStep::Tell, Event::MaterialsSent, read.order} : read;
         };
     },
     ""},
    {"forgets a closed order",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             BotOrders blind = own;
             blind.closed.clear();
             return JudgeMail(mail, blind);
         };
     },
     ""},
    {"judges mails from before the order",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             BotOrders blind = own;
             for (std::vector<Order>* const side : {&blind.toMake, &blind.closed})
                 for (Order& order : *side)
                     order.afterMail = 0;
             return JudgeMail(mail, blind);
         };
     },
     "a mail that was no order's went back"},
    {"judges the accepted mail again",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             BotOrders blind = own;
             for (Order& order : blind.toMake)
                 order.mail = 0;
             return JudgeMail(mail, blind);
         };
     },
     ""},
    {"returns whatever comes while an order waits",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             Read const read = JudgeMail(mail, own);
             bool const waits = !mail.cod && read.hand == HandMail::None && !read.order && !own.toMake.empty();
             return waits ? Read{MailStep::SendBack, std::nullopt, 0} : read;
         };
     },
     "a mail that was no order's went back"},
    {"returns cash on delivery",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             MailFacts blind = mail;
             blind.cod = false;
             return JudgeMail(blind, own);
         };
     },
     ""},
    {"does not find the materials' mail",
     [](Rules& r) { r.inMail = [](MailFacts const&, Order const&) { return false; }; }, ""},
    {"ends the order with a part of it",
     [](Rules& r) { r.event = [](Order const&, Leg leg, Parcel const&) { return EventOf(leg); }; }, ""},
    {"mails the product without what was over",
     [](Rules& r)
     {
         r.load = [](Order const& order, Leg leg, WorkFacts const& facts)
         {
             WorkFacts blind = facts;
             if (leg == Leg::Product)
                 blind.extra.clear();
             return LoadOf(order, leg, blind);
         };
     },
     ""},
    {"never settles",
     [](Rules& r)
     {
         r.duty = [](Order const& order, uint32_t bot, WorkFacts const& facts)
         {
             Duty const duty = DutyOf(order, bot, facts);
             return duty.kind == Duty::Kind::Settle ? Duty{} : duty;
         };
     },
     "an order without an end"},
    {"holds the materials alone",
     [](Rules& r)
     {
         r.held = [](BotOrders const& own, uint32_t entry)
         {
             BotOrders blind = own;
             for (Order& order : blind.toMake)
                 order.extra.clear();
             return HeldUnits(blind, entry);
         };
     },
     "units that nobody holds"},
    {"trusts the mail ids after a restart", [](Rules& r) { r.mailsUpTo = false; }, ""},
};
}  // namespace

int main()
{
    for (Case const& each : Cases(Rules{}))
        Check(each.ok, each.name);

    constexpr uint32_t COURSES = 20000;
    Totals totals;
    std::string const seen = Search(Rules{}, COURSES, totals);
    Check(seen.empty(), "a course: " + seen);
    std::cout << COURSES << " courses: " << totals.accepted << " mails accepted, " << totals.extra
              << " of them with units over; sent back " << totals.sentBack[2] << " with too little, "
              << totals.sentBack[3] << " mixed, " << totals.sentBack[4] << " not waited for, " << totals.sentBack[0]
              << " accepted ones; " << totals.filled << " filled, " << totals.parts << " parts, " << totals.settled
              << " settled, " << totals.restarts << " restarts, " << totals.reused << " with a mail id again\n";
    Check(totals.accepted && totals.extra && totals.sentBack[0] && totals.sentBack[2] && totals.sentBack[3] &&
              totals.sentBack[4] && totals.filled && totals.parts && totals.settled && totals.reused,
          "the courses saw every kind of mail and end");

    std::cout << "\nControls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        std::vector<Case> const cases = Cases(rules);
        auto const refused = std::count_if(cases.begin(), cases.end(), [](Case const& each) { return !each.ok; });
        Totals none;
        std::string const fault = Search(rules, COURSES, none);
        std::cout << "  " << control.name << ": " << refused
                  << " cases, the courses: " << (fault.empty() ? "nothing" : fault) << "\n";
        Check(!fault.empty() && fault.starts_with(control.seen),
              std::string("the courses refuse '") + control.name + "', saw '" + fault + "'");
    }

    std::cout << "\nguild-order-person: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
