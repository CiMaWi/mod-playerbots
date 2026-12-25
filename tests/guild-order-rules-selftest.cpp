/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the guild orders' rules (src/Bot/GuildOrderRules.h, guilds WGU4b): each rule's cases, the
// invariants over random guilds and orders, and a control per rule (a broken rule must trip a case, and an invariant
// where the world can see it).
//
// The invariants, checked against the world's own ledger of where each order's materials and product are:
// - every order ends exactly once, and time alone ends it;
// - at most one product is delivered for an order, and none is called filled without one;
// - no material (or product made of it) lies with a crafter that no order holds to it, unless the order ended by its
//   last deadline or by the asker's deletion; and what the end says of the materials is where they are;
// - an order is asked only of an active guildmate, within both caps, once per item, and below the offer;
// - no member is the asker of two open gifts or the sponsor of two, a day passes after one, and a gift keeps its item,
//   auction and sum over every restart.
// The bots act on the view of the last tick, their words wait in a queue for the next one, and a crash loses the queue
// but no mail. Only then may a gatherer or a sponsor deliver twice: it cannot know that its word was lost.

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "GuildOrderRules.h"

namespace
{
using namespace GuildOrderRules;
using GuildRules::HOUR;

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

// The rules under test, one of them broken in a control
struct Rules
{
    Ask (*ask)(AskFacts const&) = JudgeAsk;
    uint32_t (*pick)(std::vector<Crafter> const&, uint32_t, Kind) = PickCrafter;
    bool (*apply)(Order&, Event) = Apply;
    bool (*pass)(Order&, uint32_t) = PassTime;
    std::optional<Event> (*guilds)(Order const&, bool, uint32_t, uint32_t) = JudgeGuilds;
    MailStep (*mail)(Order const*) = JudgeMaterialMail;
    Row (*write)(Order const&) = WriteRow;
    std::optional<Order> (*read)(Row const&) = ReadRow;
};

// ---- Cases

struct Case
{
    std::string name;
    bool ok;
};

Order CraftOrder(State state = State::Asked)
{
    Order order;
    order.id = 7;
    order.guild = 1;
    order.asker = 10;
    order.crafter = 11;
    order.item = 100;
    order.units = 2;
    order.spell = 200;
    order.materials = {{300, 4}, {301, 1}};
    MoveTo(order, state);
    return order;
}

Order GatherOrder()
{
    Order order = CraftOrder();
    order.kind = Kind::Gather;
    order.spell = 0;
    order.materials.clear();
    MoveTo(order, State::Asked);
    return order;
}

Order PersonOrder(State state)
{
    Order order = CraftOrder(state);
    order.byPerson = true;
    order.afterMail = 50;
    if (state != State::Asked && state != State::Ended)
    {
        order.mail = 51;
        order.extra = {{300, 7}};
    }
    return order;
}

Order GiftOrder()
{
    Order order = GatherOrder();
    order.kind = Kind::Gift;
    order.units = 1;
    order.auction = 900;
    order.money = 5000;
    return order;
}

Order GoldGift()
{
    Order order = GiftOrder();
    order.item = order.units = order.auction = 0;
    return order;
}

AskFacts Wanted()
{
    AskFacts facts;
    facts.mailable = true;
    facts.crafter = 11;
    facts.supplied = true;
    facts.materials = 100;
    facts.postage = 30;
    facts.offer = 200;
    return facts;
}

std::vector<Case> Cases(Rules const& r)
{
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    auto const ask = [&](std::string const& name, Ask expected, auto change)
    {
        AskFacts facts = Wanted();
        change(facts);
        add("ask: " + name, r.ask(facts) == expected);
    };
    ask("cheaper made", Ask::Ask, [](AskFacts&) {});
    ask("none on offer", Ask::Ask, [](AskFacts& f) { f.offer = 0; });
    ask("bound to its maker", Ask::NotMailable, [](AskFacts& f) { f.mailable = false; });
    ask("open already", Ask::AlreadyOpen, [](AskFacts& f) { f.openForItem = true; });
    ask("one other open", Ask::Ask, [](AskFacts& f) { f.openOfAsker = ASKER_MOST_OPEN - 1; });
    ask("too many open", Ask::TooMany, [](AskFacts& f) { f.openOfAsker = ASKER_MOST_OPEN; });
    ask("just unfilled", Ask::TooSoon, [](AskFacts& f) { f.sinceUnfilled = ASK_AGAIN_AFTER - 1; });
    ask("unfilled a day ago", Ask::Ask, [](AskFacts& f) { f.sinceUnfilled = ASK_AGAIN_AFTER; });
    ask("nobody makes it", Ask::Nobody, [](AskFacts& f) { f.crafter = 0; });
    ask("a material is nowhere", Ask::NoMaterials, [](AskFacts& f) { f.supplied = false; });
    ask("the postage decides", Ask::CheaperBought, [](AskFacts& f) { f.offer = 130; });
    ask("one copper cheaper", Ask::Ask, [](AskFacts& f) { f.offer = 131; });
    ask("a gatherer needs no materials", Ask::Ask,
        [](AskFacts& f)
        {
            f.kind = Kind::Gather;
            f.supplied = false;
            f.offer = 1;
        });

    auto const gift = [&ask](std::string const& name, Ask expected, auto change)
    {
        ask("a gift " + name, expected,
            [&change](AskFacts& f)
            {
                f.kind = Kind::Gift;
                f.supplied = false;
                f.offer = 1;
                change(f);
            });
    };
    gift("needs no materials", Ask::Ask, [](AskFacts&) {});
    gift("while one is open", Ask::TooMany, [](AskFacts& f) { f.openOfAsker = 1; });
    gift("for an item ordered already", Ask::AlreadyOpen, [](AskFacts& f) { f.openForItem = true; });
    gift("within a day of one", Ask::TooSoon, [](AskFacts& f) { f.sinceUnfilled = DAY - 1; });
    gift("a day after one", Ask::Ask, [](AskFacts& f) { f.sinceUnfilled = DAY; });
    gift("from nobody", Ask::Nobody, [](AskFacts& f) { f.crafter = 0; });

    auto const pick = [&r](std::vector<Crafter> const& crafters, uint32_t asker, Kind kind = Kind::Craft)
    { return r.pick(crafters, asker, kind); };
    add("pick: a sponsor without a gift open", pick({{2, 0, 1}, {3, 60, 0}}, 1, Kind::Gift) == 3);
    add("pick: nobody", pick({}, 1) == 0);
    add("pick: never the asker", pick({{1, 0, 0}, {2, 0, 2}}, 1) == 2);
    add("pick: online first", pick({{2, 60, 0}, {3, 0, 2}}, 1) == 3);
    add("pick: fewest open", pick({{2, 0, 1}, {3, 0, 0}}, 1) == 3);
    add("pick: lowest guid", pick({{3, 0, 1}, {2, 0, 1}}, 1) == 2);
    add("pick: offline time does not rank", pick({{3, 60, 0}, {2, 600, 0}}, 1) == 2);
    add("pick: recently active", pick({{2, GuildRules::ACTIVE_WITHIN - 1, 0}}, 1) == 2);
    add("pick: long gone", pick({{2, GuildRules::ACTIVE_WITHIN, 0}}, 1) == 0);
    add("pick: at its cap", pick({{2, 0, CRAFTER_MOST_OPEN}}, 1) == 0);

    // Each event in each open state: the state, the end and the holder after it. Ended: End and Holder are read
    struct Step
    {
        State from;
        Event event;
        State to;
        End end;
        Holder holder;
    };
    using enum State;
    Step const steps[] = {
        {Asked, Event::MaterialsSent, Sent, End::None, Holder::Crafter},
        {Asked, Event::ProductSent, Ended, End::Filled, Holder::Asker},
        {Asked, Event::MaterialsReturned, Asked, End::None, Holder::Asker},
        {Asked, Event::GaveUp, Ended, End::GaveUp, Holder::Asker},
        {Asked, Event::AskerLeft, Ended, End::AskerLeft, Holder::Asker},
        {Asked, Event::CrafterLeft, Ended, End::CrafterLeft, Holder::Asker},
        {Asked, Event::GuildGone, Ended, End::GuildGone, Holder::Asker},
        {Asked, Event::AskerDeleted, Ended, End::AskerDeleted, Holder::Deleted},
        {Asked, Event::CrafterDeleted, Ended, End::CrafterDeleted, Holder::Asker},
        {Asked, Event::Lapsed, Ended, End::Lapsed, Holder::Asker},
        {Sent, Event::MaterialsSent, Sent, End::None, Holder::Crafter},
        {Sent, Event::ProductSent, Ended, End::Filled, Holder::Used},
        {Sent, Event::MaterialsReturned, Ended, End::Returned, Holder::Asker},
        {Sent, Event::GaveUp, Returning, End::None, Holder::Crafter},
        {Sent, Event::AskerLeft, Returning, End::None, Holder::Crafter},
        {Sent, Event::CrafterLeft, Returning, End::None, Holder::Crafter},
        {Sent, Event::GuildGone, Returning, End::None, Holder::Crafter},
        {Sent, Event::AskerDeleted, Ended, End::AskerDeleted, Holder::Crafter},
        {Sent, Event::CrafterDeleted, Ended, End::CrafterDeleted, Holder::Deleted},
        {Sent, Event::Lapsed, Returning, End::None, Holder::Crafter},
        {Returning, Event::MaterialsSent, Returning, End::None, Holder::Crafter},
        {Returning, Event::ProductSent, Ended, End::Filled, Holder::Used},
        {Returning, Event::MaterialsReturned, Ended, End::Returned, Holder::Asker},
        {Returning, Event::GaveUp, Returning, End::None, Holder::Crafter},
        {Returning, Event::AskerLeft, Returning, End::None, Holder::Crafter},
        {Returning, Event::CrafterLeft, Returning, End::None, Holder::Crafter},
        {Returning, Event::GuildGone, Returning, End::None, Holder::Crafter},
        {Returning, Event::AskerDeleted, Ended, End::AskerDeleted, Holder::Crafter},
        {Returning, Event::CrafterDeleted, Ended, End::CrafterDeleted, Holder::Deleted},
        {Returning, Event::Lapsed, Ended, End::MaterialsKept, Holder::Crafter},
        {Asked, Event::Cancelled, Ended, End::Cancelled, Holder::Asker},
        {Sent, Event::Cancelled, Returning, End::None, Holder::Crafter},
        {Returning, Event::Cancelled, Returning, End::None, Holder::Crafter},
        {Asked, Event::PartSent, Asked, End::None, Holder::Asker},
        {Sent, Event::PartSent, Sent, End::None, Holder::Crafter},
        {Returning, Event::PartSent, Returning, End::None, Holder::Crafter},
    };
    for (Step const& step : steps)
    {
        std::string const name = std::string(StateWord(step.from)) + " + " + std::string(EventWord(step.event));
        Order order = CraftOrder(step.from);
        order.inState.seconds = Deadline(order.kind, order.state);
        bool const changed = r.apply(order, step.event);
        add(name, changed == (step.from != step.to) && order.state == step.to && order.end == step.end &&
                      order.holder == step.holder);
        add(name + ": a new state counts from 0",
            !changed || (order.inState.seconds == 0 && order.inState.stored == 0));
        if (IsOpen(order))
            continue;
        for (std::size_t event = 0; event < EVENT_WORDS.size(); ++event)
            add(name + ", then " + std::string(EVENT_WORDS[event]),
                !r.apply(order, static_cast<Event>(event)) && order.end == step.end && order.holder == step.holder);
    }

    // A person's order: what differs
    for (Step const& step :
         std::initializer_list<Step>{{Sent, Event::Lapsed, Returning, End::None, Holder::Crafter},
                                     {Returning, Event::Lapsed, Returning, End::None, Holder::Crafter},
                                     {Returning, Event::MaterialsReturned, Ended, End::Returned, Holder::Asker},
                                     {Asked, Event::PartSent, Asked, End::None, Holder::Asker},
                                     {Sent, Event::PartSent, State::Rest, End::None, Holder::Crafter},
                                     {Returning, Event::PartSent, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::PartSent, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::MaterialsReturned, Ended, End::Returned, Holder::Asker},
                                     {State::Rest, Event::ProductSent, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::MaterialsSent, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::Cancelled, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::GaveUp, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::AskerLeft, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::Lapsed, State::Rest, End::None, Holder::Crafter},
                                     {State::Rest, Event::AskerDeleted, Ended, End::AskerDeleted, Holder::Crafter},
                                     {State::Rest, Event::CrafterDeleted, Ended, End::CrafterDeleted, Holder::Deleted}})
    {
        Order order = PersonOrder(step.from);
        order.inState.seconds = 100 * DAY;
        r.apply(order, step.event);
        add("a person's: " + std::string(StateWord(step.from)) + " + " + std::string(EventWord(step.event)),
            order.state == step.to && order.end == step.end && order.holder == step.holder);
    }

    for (Order const& bare : {GatherOrder(), GiftOrder(), GoldGift()})
        for (std::size_t each = 0; each < EVENT_WORDS.size(); ++each)
        {
            Event const event = static_cast<Event>(each);
            Order order = bare;
            order.inState.seconds = Deadline(order.kind, order.state);
            r.apply(order, event);
            bool const ignored =
                event == Event::MaterialsSent || event == Event::MaterialsReturned || event == Event::PartSent;
            std::string const name = std::string(KindWord(order.kind)) + " + " + std::string(EventWord(event));
            add(name, IsOpen(order) == ignored && order.holder == Holder::None && (order.end == End::None) == ignored);
            add(name + ": what the end says",
                ignored || order.end == (event == Event::ProductSent      ? End::Filled
                                         : event == Event::AskerDeleted   ? End::AskerDeleted
                                         : event == Event::CrafterDeleted ? End::CrafterDeleted
                                                                          : EndBeforeSend(event)));
        }

    for (State const state : {Asked, Sent, Returning})
    {
        Order order = CraftOrder(state);
        uint32_t const deadline = Deadline(Kind::Craft, state);
        add(std::string(StateWord(state)) + ": not over before its deadline",
            !r.apply(order, Event::Lapsed) && !r.pass(order, deadline - 1) && order.state == state);
        add(std::string(StateWord(state)) + ": over at its deadline", r.pass(order, 1) && order.state != state);
        add(std::string(StateWord(state)) + ": what its lapse says",
            order.end == (state == Asked       ? End::Lapsed
                          : state == Returning ? End::MaterialsKept
                                               : End::None));
    }
    for (Order bare : {GatherOrder(), GiftOrder(), GoldGift()})
        add(std::string(KindWord(bare.kind)) + ": waits longer",
            !r.pass(bare, SEND_WITHIN) && r.pass(bare, GATHER_WITHIN - SEND_WITHIN) && bare.end == End::Lapsed);

    Order const order = CraftOrder();
    add("guilds: both in", !r.guilds(order, true, 1, 1));
    add("guilds: the asker elsewhere", r.guilds(order, true, 2, 1) == Event::AskerLeft);
    add("guilds: the crafter in none", r.guilds(order, true, 1, 0) == Event::CrafterLeft);
    add("guilds: gone", r.guilds(order, false, 0, 0) == Event::GuildGone);

    Order const sent = CraftOrder(Sent);
    Order const returning = CraftOrder(Returning);
    add("mail: sent, take it", r.mail(&sent) == MailStep::Take);
    add("mail: its word is missing", r.mail(&order) == MailStep::Tell);
    add("mail: owed back", r.mail(&returning) == MailStep::SendBack);
    add("mail: no order", r.mail(nullptr) == MailStep::SendBack);

    for (Order each :
         {CraftOrder(Asked), CraftOrder(Sent), CraftOrder(Returning), GatherOrder(), GiftOrder(), GoldGift()})
    {
        each.inState.seconds = 4000;
        std::optional<Order> const back = r.read(r.write(each));
        add("row: " + std::string(KindWord(each.kind)) + " " + std::string(StateWord(each.state)),
            back && back->id == each.id && back->guild == each.guild && back->kind == each.kind &&
                back->asker == each.asker && back->crafter == each.crafter && back->item == each.item &&
                back->units == each.units && back->spell == each.spell && back->materials == each.materials &&
                back->state == each.state && back->holder == each.holder && back->end == End::None &&
                back->auction == each.auction && back->money == each.money && back->inState.seconds == 4000 &&
                back->inState.stored == 4000 && !back->byPerson);
    }
    for (Order each :
         {PersonOrder(Asked), PersonOrder(Sent), PersonOrder(Returning), PersonOrder(State::Rest), PersonOrder(Ended)})
    {
        std::optional<Order> const back = r.read(r.write(each));
        add("row: a person's " + std::string(StateWord(each.state)),
            back && back->byPerson && back->state == each.state && back->afterMail == each.afterMail &&
                back->mail == each.mail && back->extra == each.extra && back->materials == each.materials);
    }
    auto const damagedHand = [&](std::string const& name, Order const& sound, auto change)
    {
        Row row = WriteRow(sound);
        change(row);
        add("row refused: a person's " + name, !r.read(row));
    };
    damagedHand("mail as old as the order", PersonOrder(Sent), [](Row& row) { row.mail = row.afterMail; });
    damagedHand("mail before it was sent", PersonOrder(Asked), [](Row& row) { row.mail = 60; });
    damagedHand("rest of nothing", PersonOrder(State::Rest), [](Row& row) { row.extra.clear(); });
    damagedHand("part on a bot's order", PersonOrder(Sent), [](Row& row) { row.person = 0; });
    damagedHand("closed order, a bot's", PersonOrder(Ended), [](Row& row) { row.person = row.afterMail = 0; });
    damagedHand("gift", GiftOrder(), [](Row& row) { row.person = 1; });
    auto const damaged = [&](std::string const& name, auto change)
    {
        Row row = WriteRow(CraftOrder(Sent));
        change(row);
        add("row refused: " + name, !r.read(row));
    };
    damaged("an ended order", [](Row& row) { row.state = static_cast<uint8_t>(Ended); });
    damaged("an unknown state", [](Row& row) { row.state = 9; });
    damaged("an unknown kind", [](Row& row) { row.kind = 3; });
    damaged("no id", [](Row& row) { row.id = 0; });
    damaged("one bot for both", [](Row& row) { row.asker = row.crafter; });
    damaged("a craft without materials", [](Row& row) { row.materials = "x"; });
    damaged("a craft of nothing", [](Row& row) { row.item = 0; });
    damaged("a craft with a sum", [](Row& row) { row.money = 1; });
    damaged("a craft with an auction", [](Row& row) { row.auction = 1; });
    auto const damagedGift = [&](std::string const& name, Order const& sound, auto change)
    {
        Row row = WriteRow(sound);
        change(row);
        add("row refused: a gift " + name, !r.read(row));
    };
    damagedGift("without a sum", GiftOrder(), [](Row& row) { row.money = 0; });
    damagedGift("of an item without its auction", GiftOrder(), [](Row& row) { row.auction = 0; });
    damagedGift("of no units", GiftOrder(), [](Row& row) { row.units = 0; });
    damagedGift("with materials", GiftOrder(), [](Row& row) { row.materials = "300:4"; });
    damagedGift("past asked", GiftOrder(), [](Row& row) { row.state = static_cast<uint8_t>(Sent); });
    damagedGift("of gold without a sum", GoldGift(), [](Row& row) { row.money = 0; });
    damagedGift("of gold with units", GoldGift(), [](Row& row) { row.units = 1; });
    damagedGift("of gold with an auction", GoldGift(), [](Row& row) { row.auction = 1; });
    damaged("a gather with materials", [](Row& row) { row.kind = static_cast<uint8_t>(Kind::Gather); });
    return cases;
}

void SmallRules()
{
    Check(CastsFor(5, 2) == 3 && CastsFor(4, 2) == 2 && CastsFor(1, 5) == 1 && CastsFor(3, 0) == 0,
          "the casts make at least the wanted units");
    Check(MaterialsFor({{1, 2}, {2, 1}}, 3) == std::vector<Material>{{1, 6}, {2, 3}}, "the materials of three casts");
    Check(WriteMaterials({{1, 6}, {2, 3}}) == "1:6,2:3" && WriteMaterials({}).empty(), "the materials' text");
    Check(ReadMaterials("1:6,2:0,junk").size() == 1, "only what is a material is read");
    Check(MaterialsFor({{1, 2}}, 0).size() == 1 && ReadMaterials("").empty(), "no casts, no text");
}

// ---- The world

enum class Place
{
    None,
    Bags,
    Mail,
    Used,
    Destroyed
};

struct Thing
{
    Place place = Place::None;
    uint32_t who = 0;  // whose bags or mailbox
};

// What really became of an order
struct Truth
{
    Order asked;
    Thing materials;
    Thing product;
    bool cameBack = false;  // the materials' mail went back once: the core returns none twice
    bool wordLost = false;
    uint32_t actedAt = 0;  // the tick a gatherer or sponsor last mailed in
    uint32_t delivered = 0;
    uint32_t ends = 0;
    End end = End::None;
    Holder holder = Holder::None;
};

struct Totals
{
    std::array<uint32_t, END_WORDS.size()> ends{};
    uint32_t asked = 0;
    uint32_t gifts = 0;
    uint32_t returning = 0;
    uint32_t crashes = 0;
    uint32_t sentBack = 0;
    uint32_t told = 0;
};

class World
{
public:
    World(uint32_t seed, Rules const& rules, Totals& totals) : _random(seed), _rules(rules), _totals(totals)
    {
        _bots.emplace_back();  // guid 0
        _bots[0].alive = false;
        _guilds = {false, true, true};
        for (uint32_t i = 0; i < BOTS; ++i)
            _bots.push_back({true, 1 + i % 2});
    }

    // The first violation, or nothing
    std::string Run(uint32_t steps)
    {
        for (uint32_t step = 0; step < steps && _violation.empty(); ++step)
        {
            if (Roll(4) == 0)
                TryAsk(Roll(4) ? Kind::Craft : Kind::Gather);
            if (Roll(20) == 0)
                TryAsk(Kind::Gift);
            for (uint32_t acts = Roll(6); acts; --acts)
                Act();
            if (Roll(12) == 0)
                Incident();
            Tick(Roll(3) ? Roll(2 * HOUR) : Roll(DAY));
        }

        // Nothing happens any more
        uint32_t const longest = SEND_WITHIN + GATHER_WITHIN + CRAFT_WITHIN + RETURN_WITHIN;
        for (uint32_t hours = 0; hours <= longest / HOUR && !_orders.empty() && _violation.empty(); ++hours)
            Tick(HOUR);
        if (!_orders.empty())
            Violate("an order without an end", _orders.begin()->first);

        // The mail is read at last
        for (int visit = 0; visit < 4; ++visit)
            for (auto& [id, truth] : _truths)
                for (uint32_t const bot : {truth.asked.asker, truth.asked.crafter})
                    ReadMail(id, truth, bot);
        Tick(0);
        for (auto const& [id, truth] : _truths)
            JudgeEnd(id, truth);
        return _violation;
    }

private:
    static constexpr uint32_t BOTS = 10;
    static constexpr uint32_t ITEMS = 6;

    struct Bot
    {
        bool alive = true;
        uint32_t guild = 0;
    };

    uint32_t Roll(uint32_t below) { return static_cast<uint32_t>(_random() % below); }

    void Violate(std::string const& what, uint32_t order)
    {
        if (_violation.empty())
            _violation =
                what + " (order " + std::to_string(order) + ", " + std::string(EndWord(_truths[order].end)) + ")";
    }

    Order const* Viewed(uint32_t id) const
    {
        auto const found = _view.find(id);
        return found == _view.end() ? nullptr : &found->second;
    }

    void Tell(uint32_t id, Event event) { _queue.emplace_back(id, event); }

    // ---- The world thread

    void Store(Order& order)
    {
        order.inState.stored = order.inState.seconds;
        _rows[order.id] = _rules.write(order);
    }

    void After(uint32_t id, bool changed)
    {
        Order& order = _orders[id];
        if (order.state == State::Ended)
        {
            Truth& truth = _truths[id];
            if (changed)
            {
                ++truth.ends;
                truth.end = order.end;
                truth.holder = order.holder;
                ++_totals.ends[static_cast<std::size_t>(order.end)];
                if (order.kind == Kind::Gift)
                    _gifts[order.asker] = _now;
                else if (order.end != End::Filled)
                    _unfilled[{order.asker, order.item}] = _now;
            }
            _ended[id] = order;
            _orders.erase(id);
            _rows.erase(id);
            return;
        }
        if (changed)
            _totals.returning += order.state == State::Returning;
        if (changed || GuildRules::IsStoreDue(order.inState))
            Store(order);
    }

    // A word for an order that is over is offered to it too: a rule that takes it ends the order again
    void Apply(uint32_t id, Event event)
    {
        if (_orders.contains(id))
            After(id, _rules.apply(_orders[id], event));
        else if (auto const over = _ended.find(id); over != _ended.end() && _rules.apply(over->second, event))
            ++_truths[id].ends;
    }

    void Drain()
    {
        for (auto const& [id, event] : _queue)
            Apply(id, event);
        _queue.clear();
    }

    void Tick(uint32_t elapsed)
    {
        ++_tick;
        _now += elapsed;
        Drain();
        std::vector<uint32_t> open;
        for (auto const& [id, order] : _orders)
            open.push_back(id);
        for (uint32_t const id : open)
        {
            Order const order = _orders[id];
            if (std::optional<Event> const gone =
                    _rules.guilds(order, _guilds[order.guild], _bots[order.asker].guild, _bots[order.crafter].guild))
                Apply(id, *gone);
            if (_orders.contains(id))
                After(id, _rules.pass(_orders[id], elapsed));
        }
        _view = _orders;
        for (auto const& [id, truth] : _truths)
            JudgeNow(id, truth);
    }

    void Restart(bool crash)
    {
        if (crash)
        {
            for (auto const& [id, event] : _queue)
                _truths[id].wordLost |= event == Event::ProductSent;
            _queue.clear();
            ++_totals.crashes;
        }
        else
        {
            Drain();
            for (auto& [id, order] : _orders)
                Store(order);
        }
        std::map<uint32_t, Order> const before = std::move(_orders);
        _orders.clear();
        for (auto const& [id, row] : _rows)
            if (std::optional<Order> const order = _rules.read(row))
                _orders[id] = *order;
        for (auto const& [id, order] : before)
            if (!_orders.contains(id))
                Violate("an order lost at the restart", id);
        _view = _orders;
    }

    void TryAsk(Kind kind)
    {
        uint32_t const asker = 1 + Roll(static_cast<uint32_t>(_bots.size()) - 1);
        uint32_t const guild = _bots[asker].guild;
        if (!_bots[asker].alive || !guild)
            return;

        AskFacts facts;
        facts.kind = kind;
        bool const gift = kind == Kind::Gift;
        uint32_t const item = gift && !Roll(3) ? 0 : 1 + Roll(ITEMS);
        std::map<uint32_t, uint32_t> load;
        for (auto const& [id, order] : _orders)
        {
            bool const counts = (order.kind == Kind::Gift) == gift;
            facts.openOfAsker += counts && order.asker == asker;
            facts.openForItem |= order.asker == asker && order.item == item;
            load[order.crafter] += counts;
        }
        std::vector<Crafter> crafters;
        std::map<uint32_t, uint32_t> offline;
        for (uint32_t bot = 1; bot < _bots.size(); ++bot)
            if (_bots[bot].guild == guild && Roll(2))
                crafters.push_back({bot, offline[bot] = Roll(2) ? 0 : Roll(5 * DAY), load[bot]});
        facts.crafter = _rules.pick(crafters, asker, facts.kind);
        facts.mailable = Roll(10) > 0;
        facts.supplied = Roll(10) > 0;
        facts.materials = Roll(200);
        facts.postage = 30;
        facts.offer = Roll(3) ? Roll(400) : 0;
        if (gift && _gifts.contains(asker))
            facts.sinceUnfilled = _now - _gifts[asker];
        else if (auto const last = _unfilled.find({asker, item}); !gift && last != _unfilled.end())
            facts.sinceUnfilled = _now - last->second;
        if (_rules.ask(facts) != GuildOrderRules::Ask::Ask)
            return;

        Order order;
        order.id = ++_lastId;
        order.guild = guild;
        order.kind = facts.kind;
        order.asker = asker;
        order.crafter = facts.crafter;
        order.item = item;
        order.units = item ? 1 + Roll(5) : 0;
        if (gift)
        {
            order.auction = item ? 1 + Roll(1000) : 0;
            order.money = 1 + Roll(100000);
            ++_totals.gifts;
        }
        if (order.kind == Kind::Craft)
        {
            order.spell = 1000 + item;
            order.materials = {{2000 + item, 1 + Roll(9)}, {3000, 1}};
        }
        order.holder = HolderWhileOpen(order.kind, order.state);
        Truth& truth = _truths[order.id];
        truth.asked = order;
        if (order.kind == Kind::Craft)
            truth.materials = {Place::Bags, asker};
        ++_totals.asked;

        if (!order.crafter || order.crafter == asker || _bots[order.crafter].guild != guild)
            Violate("an order to no guildmate", order.id);
        else if (offline[order.crafter] >= 3 * DAY)
            Violate("an order to one long gone", order.id);
        else if (gift && (facts.openOfAsker || load[order.crafter]))
            Violate("two gifts open", order.id);
        else if (gift && facts.sinceUnfilled < DAY)
            Violate("a gift without a pause", order.id);
        else if (load[order.crafter] >= 3)
            Violate("too many orders for a crafter", order.id);
        else if (facts.openOfAsker >= 2 || facts.openForItem)
            Violate("too many orders of an asker", order.id);
        else if (facts.sinceUnfilled < DAY)
            Violate("asked again at once", order.id);
        else if (!facts.mailable || (order.kind == Kind::Craft && !facts.supplied))
            Violate("an order that cannot be filled", order.id);
        else if (order.kind == Kind::Craft && facts.offer && facts.materials + 30 >= facts.offer)
            Violate("an order dearer than the offer", order.id);
        else
        {
            _orders[order.id] = order;
            Store(_orders[order.id]);
            _view = _orders;
        }
    }

    void Delete(uint32_t bot)
    {
        _bots[bot] = {false, 0};
        for (auto& [id, truth] : _truths)
        {
            uint32_t const other = truth.asked.asker == bot ? truth.asked.crafter : truth.asked.asker;
            if (truth.materials.who == bot && truth.materials.place == Place::Bags)
                truth.materials.place = Place::Destroyed;
            else if (truth.materials.who == bot && truth.materials.place == Place::Mail)
                GoBack(truth, other);
            if (truth.product.who == bot && truth.product.place == Place::Bags)
                truth.product.place = Place::Destroyed;
            if (truth.asked.asker == bot)
                Apply(id, Event::AskerDeleted);
            else if (truth.asked.crafter == bot)
                Apply(id, Event::CrafterDeleted);
        }
        _bots.push_back({true, 0});
    }

    // The core's return of an unread mail
    void GoBack(Truth& truth, uint32_t sender)
    {
        if (truth.cameBack || !_bots[sender].alive)
            truth.materials.place = Place::Destroyed;
        else
            truth.materials = {Place::Mail, sender};
        truth.cameBack = true;
    }

    void Incident()
    {
        uint32_t const bot = 1 + Roll(static_cast<uint32_t>(_bots.size()) - 1);
        switch (Roll(8))
        {
            case 0:
                if (_bots[bot].alive)
                    Delete(bot);
                break;
            case 1:
            case 2:
                _bots[bot].guild = 0;
                break;
            case 3:
            {
                uint32_t const guild = 1 + Roll(static_cast<uint32_t>(_guilds.size()) - 1);
                if (Roll(3) || !_guilds[guild])
                    break;
                _guilds[guild] = false;
                _guilds.push_back(true);
                for (Bot& each : _bots)
                    if (each.guild == guild)
                        each.guild = 0;
                break;
            }
            case 4:
                Restart(true);
                break;
            case 5:
                Restart(false);
                break;
            default:
                for (Bot& each : _bots)
                    if (each.alive && !each.guild && Roll(2))
                        do
                            each.guild = 1 + Roll(static_cast<uint32_t>(_guilds.size()) - 1);
                        while (!_guilds[each.guild]);
                break;
        }
    }

    // ---- The bots, on their map threads

    void Act()
    {
        if (_truths.empty())
            return;
        // Mostly the young orders; the old ones may have mail left
        uint32_t const back = Roll(4) ? Roll(std::min<uint32_t>(_lastId, 8)) : Roll(_lastId);
        auto const found = _truths.find(_lastId - back);
        if (found == _truths.end())
            return;
        auto& [id, truth] = *found;
        uint32_t const asker = truth.asked.asker;
        uint32_t const crafter = truth.asked.crafter;
        Order const* const order = Viewed(id);
        switch (Roll(6))
        {
            case 0:
                if (order && order->state == State::Asked && Has(truth.materials, asker) && _bots[crafter].alive)
                {
                    truth.materials = {Place::Mail, crafter};
                    Tell(id, Event::MaterialsSent);
                }
                break;
            case 1:
                ReadMail(id, truth, asker);
                break;
            case 2:
                ReadMail(id, truth, crafter);
                break;
            case 3:
                if (order && order->state == State::Sent && Has(truth.materials, crafter))
                {
                    truth.materials = {Place::Used, crafter};
                    truth.product = {Place::Bags, crafter};
                }
                break;
            case 4:
                MailFromCrafter(id, truth, order);
                break;
            default:
                if (order && _bots[crafter].alive && Roll(4) == 0)
                    Tell(id, id % 8 ? Event::GaveUp : Event::Cancelled);
                break;
        }
    }

    bool Has(Thing const& thing, uint32_t bot) const
    {
        return _bots[bot].alive && thing.place == Place::Bags && thing.who == bot;
    }

    void MailFromCrafter(uint32_t id, Truth& truth, Order const* order)
    {
        uint32_t const crafter = truth.asked.crafter;
        uint32_t const asker = truth.asked.asker;
        if (!order || !_bots[crafter].alive || !_bots[asker].alive)
            return;
        bool const gotten = order->kind != Kind::Craft && truth.actedAt != _tick;  // gathered, or bought
        if (gotten || Has(truth.product, crafter))
        {
            truth.actedAt = _tick;
            truth.product = {Place::Mail, asker};
            ++truth.delivered;
            Tell(id, Event::ProductSent);
        }
        else if (order->state == State::Returning && Has(truth.materials, crafter))
        {
            truth.materials = {Place::Mail, asker};
            Tell(id, Event::MaterialsReturned);
        }
    }

    void ReadMail(uint32_t id, Truth& truth, uint32_t bot)
    {
        if (!_bots[bot].alive)
            return;
        bool const isAsker = bot == truth.asked.asker;
        if (isAsker && truth.product.place == Place::Mail)
        {
            truth.product.place = Place::Bags;
            Tell(id, Event::ProductSent);
        }
        if (truth.materials.place != Place::Mail || truth.materials.who != bot)
            return;
        if (isAsker || truth.cameBack)
        {
            truth.materials.place = Place::Bags;
            if (isAsker)
                Tell(id, Event::MaterialsReturned);
            return;
        }
        Order const* const order = Viewed(id);
        switch (_rules.mail(order))
        {
            case MailStep::Take:
                truth.materials.place = Place::Bags;
                break;
            case MailStep::Tell:
                Tell(id, Event::MaterialsSent);
                ++_totals.told;
                break;
            case MailStep::SendBack:
                GoBack(truth, truth.asked.asker);
                if (order)
                    Tell(id, Event::MaterialsReturned);
                ++_totals.sentBack;
                break;
        }
    }

    // ---- The invariants

    bool Gone(Truth const& truth) const { return !_bots[truth.asked.asker].alive || !_bots[truth.asked.crafter].alive; }

    void JudgeNow(uint32_t id, Truth const& truth)
    {
        if (truth.ends > 1)
            Violate("an order ended twice", id);
        if (truth.delivered > (truth.asked.kind != Kind::Craft && truth.wordLost ? 2u : 1u))
            Violate("an order filled twice", id);
        if (truth.end == End::Filled && !truth.delivered)
            Violate("filled with nothing", id);
        if (auto const open = _orders.find(id);
            open != _orders.end() &&
            std::tie(open->second.item, open->second.units, open->second.auction, open->second.money) !=
                std::tie(truth.asked.item, truth.asked.units, truth.asked.auction, truth.asked.money))
            Violate("an order is not what was asked", id);
        bool const crafterHas = Has(truth.materials, truth.asked.crafter) || Has(truth.product, truth.asked.crafter);
        if (crafterHas && !_orders.contains(id) && truth.end != End::MaterialsKept && truth.end != End::AskerDeleted &&
            !(truth.cameBack && !_bots[truth.asked.asker].alive))
            Violate("a material nobody owes", id);
    }

    void JudgeEnd(uint32_t id, Truth const& truth)
    {
        if (truth.ends != 1)
            Violate("an order did not end once", id);
        JudgeNow(id, truth);
        Thing const& materials = truth.materials;
        if (materials.place == Place::Mail)
            Violate("a material left in the mail", id);

        bool said = true;
        switch (truth.holder)
        {
            case Holder::None:
                said = materials.place == Place::None;
                break;
            case Holder::Asker:
                said = Gone(truth) || Has(materials, truth.asked.asker);
                break;
            case Holder::Crafter:  // it may still have sent them after the end
                said = materials.place != Place::None;
                break;
            case Holder::Used:
                said = materials.place == Place::Used;
                break;
            case Holder::Deleted:
                said = Gone(truth);
                break;
        }
        if (!said)
            Violate("the materials are not where the end says", id);
    }

    std::mt19937 _random;
    Rules const& _rules;
    Totals& _totals;
    std::vector<Bot> _bots;
    std::vector<bool> _guilds;
    std::map<uint32_t, Order> _orders;
    std::map<uint32_t, Order> _ended;
    std::map<uint32_t, Order> _view;
    std::map<uint32_t, Row> _rows;
    std::map<uint32_t, Truth> _truths;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> _unfilled;
    std::map<uint32_t, uint32_t> _gifts;  // by asker: when its last one ended
    std::vector<std::pair<uint32_t, Event>> _queue;
    uint32_t _lastId = 0;
    uint32_t _tick = 0;
    uint32_t _now = 0;
    std::string _violation;
};

std::string Search(Rules const& rules, uint32_t worlds, uint32_t steps, Totals& totals)
{
    for (uint32_t seed = 1; seed <= worlds; ++seed)
        if (std::string const seen = World(seed, rules, totals).Run(steps); !seen.empty())
            return seen + " (seed " + std::to_string(seed) + ")";
    return {};
}

// ---- Controls

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
    char const* seen;  // the invariant of the world that must refuse it; none: only a case can
};

// The sound rule, but where `Swallows` holds the event is ignored
template <bool (*Swallows)(Order const&, Event)>
bool ApplyBut(Order& order, Event event)
{
    return !Swallows(order, event) && Apply(order, event);
}

// The sound rule on facts with one of them changed
template <auto Change>
Ask AskBut(AskFacts facts)
{
    Change(facts);
    return JudgeAsk(facts);
}

template <auto Change>
uint32_t PickBut(std::vector<Crafter> crafters, uint32_t asker, Kind kind)
{
    for (Crafter& each : crafters)
        Change(each);
    return PickCrafter(crafters, asker, kind);
}

template <auto Change>
void BreakAsk(Rules& r)
{
    r.ask = [](AskFacts const& facts) { return AskBut<Change>(facts); };
}

template <auto Change>
void BreakPick(Rules& r)
{
    r.pick = [](std::vector<Crafter> const& crafters, uint32_t asker, Kind kind)
    { return PickBut<Change>(crafters, asker, kind); };
}

template <State state>
bool PassBut(Order& order, uint32_t elapsed)
{
    return order.state != state && PassTime(order, elapsed);
}

Control const CONTROLS[] = {
    {"a bound item is ordered", BreakAsk<[](AskFacts& f) { f.mailable = true; }>, "an order that cannot be filled"},
    {"an item is ordered twice", BreakAsk<[](AskFacts& f) { f.openForItem = false; }>, "too many orders of an asker"},
    {"no cap for an asker", BreakAsk<[](AskFacts& f) { f.openOfAsker = f.kind == Kind::Gift ? f.openOfAsker : 0; }>,
     "too many orders of an asker"},
    {"an asker has two gifts", BreakAsk<[](AskFacts& f) { f.openOfAsker = f.kind == Kind::Gift ? 0 : f.openOfAsker; }>,
     "two gifts open"},
    {"a sponsor has two gifts",
     [](Rules& r)
     {
         r.pick = [](std::vector<Crafter> const& crafters, uint32_t asker, Kind)
         { return PickCrafter(crafters, asker, Kind::Craft); };
     },
     "two gifts open"},
    {"asked again at once",
     BreakAsk<[](AskFacts& f) { f.sinceUnfilled = f.kind == Kind::Gift ? f.sinceUnfilled : GuildRules::NEVER; }>,
     "asked again at once"},
    {"no pause after a gift",
     BreakAsk<[](AskFacts& f) { f.sinceUnfilled = f.kind == Kind::Gift ? GuildRules::NEVER : f.sinceUnfilled; }>,
     "a gift without a pause"},
    {"materials that are nowhere", BreakAsk<[](AskFacts& f) { f.supplied = true; }>, "an order that cannot be filled"},
    {"the postage is forgotten", BreakAsk<[](AskFacts& f) { f.postage = 0; }>, "an order dearer than the offer"},
    {"asked of nobody",
     [](Rules& r)
     {
         r.ask = [](AskFacts const& facts)
         {
             Ask const word = JudgeAsk(facts);
             return word == Ask::Nobody ? Ask::Ask : word;
         };
     },
     "an order to no guildmate"},
    {"the asker makes it itself",
     [](Rules& r)
     {
         r.pick = [](std::vector<Crafter> const& crafters, uint32_t, Kind kind)
         { return PickCrafter(crafters, 0, kind); };
     },
     "an order to no guildmate"},
    {"asked of one long gone", BreakPick<[](Crafter& c) { c.offlineFor = std::min(c.offlineFor, DAY); }>,
     "an order to one long gone"},
    {"no cap for a crafter", BreakPick<[](Crafter& c) { c.open = std::min(c.open, 2u); }>,
     "too many orders for a crafter"},
    {"an ended order takes events",
     [](Rules& r)
     {
         r.apply = [](Order& order, Event event)
         {
             if (order.state == State::Ended && event == Event::ProductSent)
                 return true;
             return Apply(order, event);
         };
     },
     "an order ended twice"},
    {"a delivery is not noticed", [](Rules& r)
     { r.apply = ApplyBut<[](Order const& o, Event e) { return o.kind == Kind::Gather && e == Event::ProductSent; }>; },
     "an order filled twice"},
    {"a refusal ends the order with the materials out",
     [](Rules& r)
     {
         r.apply = [](Order& order, Event event)
         {
             if (order.state != State::Sent || event != Event::GaveUp)
                 return Apply(order, event);
             EndOrder(order, End::GaveUp, Holder::Asker);
             return true;
         };
     },
     "a material nobody owes"},
    {"a leave ends the order with the materials out",
     [](Rules& r)
     {
         r.apply = [](Order& order, Event event)
         {
             if (order.state != State::Sent || event != Event::CrafterLeft)
                 return Apply(order, event);
             EndOrder(order, End::CrafterLeft, Holder::Asker);
             return true;
         };
     },
     "a material nobody owes"},
    {"a deletion calls the materials used",
     [](Rules& r)
     {
         r.apply = [](Order& order, Event event)
         {
             bool const changed = Apply(order, event);
             if (changed && event == Event::CrafterDeleted)
                 order.holder = Holder::Used;
             return changed;
         };
     },
     "the materials are not where the end says"},
    {"an order lapses early",
     [](Rules& r)
     {
         r.apply = [](Order& order, Event event)
         {
             if (event == Event::Lapsed && IsOpen(order))
                 order.inState.seconds = Deadline(order.kind, order.state);
             return Apply(order, event);
         };
     },
     nullptr},
    {"an unsent order has no deadline", [](Rules& r) { r.pass = PassBut<State::Asked>; }, "an order without an end"},
    {"a sent order has no deadline", [](Rules& r) { r.pass = PassBut<State::Sent>; }, "an order without an end"},
    {"the way back has no deadline", [](Rules& r) { r.pass = PassBut<State::Returning>; }, "an order without an end"},
    {"the way back lapses into nothing",
     [](Rules& r)
     {
         r.pass = [](Order& order, uint32_t elapsed)
         {
             bool const changed = PassTime(order, elapsed);
             if (order.end == End::MaterialsKept)
                 order.end = End::Lapsed;
             return changed;
         };
     },
     "a material nobody owes"},
    {"a leave is not noticed",
     [](Rules& r)
     {
         r.guilds = [](Order const&, bool, uint32_t, uint32_t) -> std::optional<Event> { return std::nullopt; };
     },
     nullptr},
    {"a mail without an order is taken",
     [](Rules& r) { r.mail = [](Order const* order) { return order ? JudgeMaterialMail(order) : MailStep::Take; }; },
     "a material nobody owes"},
    {"a mail is taken before its word",
     [](Rules& r)
     {
         r.mail = [](Order const* order)
         { return order && order->state == State::Asked ? MailStep::Take : JudgeMaterialMail(order); };
     },
     "a material nobody owes"},
    {"a restart forgets the state",
     [](Rules& r)
     {
         r.write = [](Order const& order)
         {
             Row row = WriteRow(order);
             row.state = 0;
             return row;
         };
     },
     "a material nobody owes"},
    {"a restart forgets the materials",
     [](Rules& r)
     {
         r.write = [](Order const& order)
         {
             Row row = WriteRow(order);
             row.materials.clear();
             return row;
         };
     },
     "an order lost at the restart"},
    {"a restart forgets a gift's sum",
     [](Rules& r)
     {
         r.write = [](Order const& order)
         {
             Row row = WriteRow(order);
             row.money = 0;
             return row;
         };
     },
     "an order lost at the restart"},
    {"a restart raises a gift's sum",
     [](Rules& r)
     {
         r.write = [](Order const& order)
         {
             Row row = WriteRow(order);
             row.money *= 2;
             return row;
         };
     },
     "an order is not what was asked"},
    {"a restart starts the deadline anew",
     [](Rules& r)
     {
         r.write = [](Order const& order)
         {
             Row row = WriteRow(order);
             row.seconds = 0;
             return row;
         };
     },
     nullptr},
    {"a damaged row is read", [](Rules& r)
     { r.read = [](Row const& row) { return row.materials == "x" ? CraftOrder() : ReadRow(row); }; }, nullptr},
};

void RunControls()
{
    std::cout << "\nControls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        std::vector<Case> const cases = Cases(rules);
        auto const refused = std::count_if(cases.begin(), cases.end(), [](Case const& each) { return !each.ok; });
        Totals totals;
        std::string const seen = Search(rules, 200, 300, totals);
        std::cout << "  " << control.name << ": " << refused
                  << " cases, the world: " << (seen.empty() ? "nothing" : seen) << "\n";
        Check(refused > 0, std::string("a case refuses: ") + control.name);
        if (control.seen)
            Check(seen.starts_with(control.seen), std::string("the world refuses '") + control.name + "' with '" +
                                                      control.seen + "', saw '" + seen + "'");
    }
}
}  // namespace

int main()
{
    for (Case const& each : Cases(Rules{}))
        Check(each.ok, each.name);
    SmallRules();

    constexpr uint32_t WORLDS = 2000;
    Totals totals;
    std::string const seen = Search(Rules{}, WORLDS, 300, totals);
    Check(seen.empty(), "the world: " + seen);
    std::cout << WORLDS << " worlds, " << totals.asked << " orders, " << totals.gifts << " of them gifts, "
              << totals.returning << " owed back, " << totals.crashes << " crashes, " << totals.told
              << " mails before their word, " << totals.sentBack << " mails sent back unopened\nEnds:";
    for (std::size_t end = 1; end < END_WORDS.size(); ++end)
    {
        std::cout << " " << END_WORDS[end] << " " << totals.ends[end];
        Check(totals.ends[end] > 0, "the world saw the end " + std::string(END_WORDS[end]));
    }
    std::cout << "\n";
    Check(totals.told > 0 && totals.sentBack > 0, "the world saw mails out of step with their order");

    RunControls();

    std::cout << "\nguild-order-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
