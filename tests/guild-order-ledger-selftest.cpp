/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the guild orders' memory (src/Bot/GuildOrderLedger.h, guilds WGU4b): its cases, and random
// servers with a table beside the ledger. The server asks, tells, looks, deletes bots, writes, stops and crashes. Held
// against its table and its world log after every write:
// - the table holds exactly the open orders, in their state;
// - no row of a deleted bot comes back;
// - every order has one ask row first and one end row last. A crash may lose the end's write: then it ends once more.
//   Or the ask's: then the order is gone, before any bot saw it in the view;
// - an id is not used again; a clean stop loses no running time but that since each order's last look;
// - the view shows each open order once to its asker and once to its crafter.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "GuildOrderLedger.h"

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

constexpr uint32_t GUILD = 7;
constexpr uint32_t T0 = 1000000;

Order Craft(uint32_t asker, uint32_t crafter, uint32_t item)
{
    Order order;
    order.guild = GUILD;
    order.asker = asker;
    order.crafter = crafter;
    order.item = item;
    order.units = 1;
    order.spell = 500;
    order.materials = {{2589, 4}, {2320, 1}};
    return order;
}

Order Gather(uint32_t asker, uint32_t crafter, uint32_t item)
{
    Order order = Craft(asker, crafter, item);
    order.kind = Kind::Gather;
    order.spell = 0;
    order.materials.clear();
    return order;
}

constexpr Standing BOTH_IN = {true, true, true, GUILD, GUILD};

uint32_t OnlyId(Ledger& ledger) { return ledger.Next() ? ledger.Next()->id : 0; }

void Asking()
{
    Ledger ledger(T0);
    Check(ledger.Put(Craft(1, 2, 100), T0) == Ask::Ask, "an order is asked");
    uint32_t const id = OnlyId(ledger);
    Check(id == T0, "the first id is the start's");
    std::vector<Ledger::Change> const changes = ledger.TakeChanges();
    Check(changes.size() == 1 && !changes[0].event && changes[0].order.id == id, "an ask gives one row");
    std::vector<Row> const rows = ledger.TakeWrites();
    Check(rows.size() == 1 && rows[0].id == id && rows[0].materials == "2589:4,2320:1", "an ask is written");
    Check(!ledger.HasWrites(), "written once");

    Check(ledger.Put(Craft(1, 3, 100), T0) == Ask::AlreadyOpen, "one open order for an item");
    Check(ledger.Put(Craft(1, 3, 101), T0) == Ask::Ask, "a second item");
    Check(ledger.Put(Craft(1, 3, 102), T0) == Ask::TooMany, "the asker's cap");
    Check(ledger.Put(Craft(4, 2, 100), T0) == Ask::Ask && ledger.Put(Craft(5, 2, 100), T0) == Ask::Ask,
          "a crafter's three orders");
    Check(ledger.Put(Craft(6, 2, 100), T0) == Ask::Nobody, "the crafter's cap");
    Check(ledger.Put(Craft(6, 6, 100), T0) != Ask::Ask, "no order to oneself");
    Order bare = Craft(6, 3, 100);
    bare.materials.clear();
    Check(ledger.Put(bare, T0) == Ask::NoMaterials, "a craft order has materials");
    Order none = Gather(6, 3, 100);
    none.units = 0;
    Check(ledger.Put(none, T0) != Ask::Ask, "an order wants something");
    Check(ledger.Put(Gather(6, 3, 100), T0) == Ask::Ask, "a gather order");
    Check(ledger.TakeChanges().size() == 4 && ledger.Size() == 5, "a refused order leaves nothing");

    Order used = Craft(8, 9, 100);
    used.state = State::Returning;
    used.inState = {50, 50};
    Check(ledger.Put(used, T0) == Ask::Ask, "an order is always asked anew");
    Order const last = ledger.TakeChanges()[0].order;
    Check(last.state == State::Asked && last.holder == Holder::Asker && !last.inState.seconds, "and begins as asked");
}

void Telling()
{
    Ledger ledger(T0);
    ledger.Put(Craft(1, 2, 100), T0);
    uint32_t const id = OnlyId(ledger);
    ledger.TakeChanges();
    ledger.TakeWrites();

    Check(!ledger.Tell(id + 1, 1, Event::MaterialsSent, T0), "an unknown order");
    Check(!ledger.Tell(id, 3, Event::MaterialsSent, T0), "a stranger's word");
    Check(!ledger.Tell(id, 1, Event::GaveUp, T0), "the asker does not give up for the crafter");
    for (Event const event : {Event::AskerLeft, Event::CrafterLeft, Event::GuildGone, Event::AskerDeleted,
                              Event::CrafterDeleted, Event::Lapsed})
        Check(!ledger.Tell(id, 2, event, T0), "a bot does not tell " + std::string(EventWord(event)));
    Check(!ledger.HasWrites() && ledger.TakeChanges().empty(), "nothing of it is written");

    ledger.Look(id, BOTH_IN, T0 + 100);
    Check(ledger.Tell(id, 1, Event::MaterialsSent, T0 + 160), "the asker tells its mail");
    Check(!ledger.Tell(id, 2, Event::MaterialsSent, T0 + 161), "told twice changes nothing");
    std::vector<Ledger::Change> changes = ledger.TakeChanges();
    Check(changes.size() == 1 && changes[0].event == Event::MaterialsSent && changes[0].lasted == 100 &&
              changes[0].order.state == State::Sent,
          "a step's row holds its event and the time before");
    ledger.Look(id, BOTH_IN, T0 + 170);
    ledger.StoreTimes();
    std::vector<Row> rows = ledger.TakeWrites();
    Check(rows.size() == 1 && rows[0].state == 1 && rows[0].seconds == 10, "a new state counts from its change");
    ledger.StoreTimes();
    Check(!ledger.HasWrites(), "a written time is not written again");

    Check(ledger.Tell(id, 2, Event::ProductSent, T0 + 200), "the crafter tells its mail");
    changes = ledger.TakeChanges();
    Check(changes.size() == 1 && changes[0].order.end == End::Filled, "one end row");
    Check(!ledger.Size() && ledger.TakeWrites().empty() && ledger.TakeDeletes() == std::set<uint32_t>{id},
          "an ended order leaves its row");
    Check(!ledger.Tell(id, 1, Event::ProductSent, T0 + 201), "it is over");
    Check(ledger.Put(Craft(1, 2, 100), T0 + 201) == Ask::Ask, "a filled order may be asked again at once");
}

void Looking()
{
    struct Case
    {
        Standing standing;
        End end;
    };
    for (Case const& each :
         {Case{{false, true, true, GUILD, GUILD}, End::GuildGone}, Case{{true, true, true, 0, GUILD}, End::AskerLeft},
          Case{{true, true, true, GUILD, 8}, End::CrafterLeft}, Case{{true, false, true, 0, GUILD}, End::AskerDeleted},
          Case{{true, true, false, GUILD, 0}, End::CrafterDeleted}})
    {
        Ledger ledger(T0);
        ledger.Put(Craft(1, 2, 100), T0);
        ledger.TakeChanges();
        ledger.Look(OnlyId(ledger), each.standing, T0 + 1);
        std::vector<Ledger::Change> const changes = ledger.TakeChanges();
        Check(changes.size() == 1 && changes[0].order.end == each.end,
              "the look finds " + std::string(EndWord(each.end)));
        Check(ledger.TakeWrites().empty(), "asked and ended unwritten: no row");
    }

    Ledger ledger(T0);
    ledger.Put(Craft(1, 2, 100), T0);
    uint32_t const id = OnlyId(ledger);
    ledger.Tell(id, 1, Event::MaterialsSent, T0);
    ledger.TakeWrites();
    ledger.TakeChanges();
    ledger.View();
    Standing left = BOTH_IN;
    left.crafterGuild = 0;
    ledger.Look(id, left, T0 + 10);
    Check(ledger.TakeChanges().size() == 1 && ledger.IsViewStale(), "a leaver owes the materials");
    ledger.View();
    ledger.TakeWrites();
    uint32_t now = T0 + 10;
    ledger.Look(id, left, now += HOUR - 1);
    Check(!ledger.HasWrites() && !ledger.IsViewStale(), "time alone writes nothing within the hour");
    ledger.Look(id, left, ++now);
    Check(ledger.TakeWrites().size() == 1 && !ledger.IsViewStale(), "it is written hourly");
    ledger.Look(id, left, T0 + 10 + RETURN_WITHIN);
    std::vector<Ledger::Change> const changes = ledger.TakeChanges();
    Check(changes.size() == 1 && changes[0].order.end == End::MaterialsKept && changes[0].lasted == RETURN_WITHIN,
          "and time ends it still");
}

void Ageing()
{
    Ledger ledger(T0);
    Order order;
    order.guild = 1;
    order.kind = Kind::Gather;
    order.asker = 10;
    order.crafter = 11;
    order.item = 100;
    order.units = 1;
    Check(ledger.Put(order, T0) == Ask::Ask, "a gather order stands");
    Check(!ledger.Age(12, GATHER_WITHIN, T0), "another bot's age is none of it");
    ledger.TakeWrites();
    ledger.TakeChanges();
    Check(ledger.Age(11, GATHER_WITHIN - 1, T0) == 1 && ledger.Size() == 1 && ledger.TakeWrites().size() == 1,
          "short of the deadline it stands and is written");
    Check(ledger.Age(11, 1, T0) == 1 && !ledger.Size(), "at the deadline it ends");
    std::vector<Ledger::Change> const changes = ledger.TakeChanges();
    Check(changes.size() == 1 && changes[0].order.end == End::Lapsed && changes[0].lasted == GATHER_WITHIN,
          "it lapsed");
}

void AskingAgain()
{
    Ledger ledger(T0);
    ledger.Put(Craft(1, 2, 100), T0);
    ledger.Tell(OnlyId(ledger), 2, Event::GaveUp, T0 + 5);
    Check(ledger.Put(Craft(1, 3, 100), T0 + 5 + DAY - 1) == Ask::TooSoon, "not within a day of an unfilled one");
    OrderView const view = ledger.View();
    AskFacts facts;
    AddOwnOrders(facts, view.at(1), 100, T0 + 15);
    Check(facts.sinceUnfilled == 10 && !facts.openOfAsker && !facts.openForItem, "the view tells the asker so");
    AskFacts other;
    AddOwnOrders(other, view.at(1), 101, T0 + 15);
    Check(other.sinceUnfilled == GuildRules::NEVER, "of that item only");
    Check(ledger.Put(Craft(1, 3, 101), T0 + 6) == Ask::Ask, "another item");
    Check(ledger.Put(Craft(1, 3, 100), T0 + 5 + DAY) == Ask::Ask, "after a day it is asked again");
    ledger.Tell(OnlyId(ledger), 2, Event::GaveUp, T0 + 5 + DAY);
    ledger.Forget(1, T0 + 5 + DAY);
    Check(ledger.View().empty(), "a deleted bot leaves nothing in the view");
}

void Restarting()
{
    Ledger ledger(T0);
    Row row = WriteRow(
        []
        {
            Order order = Craft(1, 2, 100);
            order.id = T0 + 50;
            order.inState = {90, 0};
            return order;
        }());
    Check(ledger.Load(row), "a stored order");
    Check(!ledger.HasWrites() && ledger.TakeChanges().empty(), "a load writes nothing");
    ledger.Look(row.id, BOTH_IN, T0 + 9999);
    ledger.StoreTimes();
    Check(!ledger.HasWrites(), "the first look counts nothing");
    row.id = 3;
    row.state = 9;
    Check(!ledger.Load(row) && ledger.TakeDeletes() == std::set<uint32_t>{3}, "a row of no open order goes");
    ledger.Put(Craft(4, 5, 100), T0);
    Check(ledger.TakeChanges()[0].order.id == T0 + 51, "a new id is above the stored ones");
}

// ---- Random servers

struct Server
{
    explicit Server(uint32_t seed) : random(seed) { ledger.StartAt(now); }

    uint32_t Roll(uint32_t below) { return static_cast<uint32_t>(random() % below); }

    void Say(std::string const& what)
    {
        if (fault.empty())
            fault = what;
    }

    void ReadLog()
    {
        for (Ledger::Change const& change : ledger.TakeChanges())
        {
            uint32_t const id = change.order.id;
            if (!change.event && !asks.insert(id).second)
                Say("an id was used twice");
            if (!asks.contains(id))
                Say("a row before the ask");
            if (ended.contains(id))
                Say("a row after the end");
            if (!IsOpen(change.order))
            {
                ended.insert(id);
                endedAgain += everEnded.insert(id).second ? 0 : 1;
            }
        }
    }

    void Write()
    {
        std::set<uint32_t> const deletes = ledger.TakeDeletes();
        for (uint32_t const id : deletes)
            table.erase(id);
        for (Row const& row : ledger.TakeWrites())
        {
            if (deletes.contains(row.id))
                Say("a row deleted and written");
            table[row.id] = row;
        }
        settled = ended;

        OrderView const view = ledger.View();
        std::size_t asked = 0;
        std::size_t toMake = 0;
        for (auto const& [bot, orders] : view)
        {
            asked += orders.asked.size();
            toMake += orders.toMake.size();
            if (orders.asked.size() > ASKER_MOST_OPEN || orders.toMake.size() > CRAFTER_MOST_OPEN)
                Say("over a cap");
            for (Order const& order : orders.asked)
            {
                auto const row = table.find(order.id);
                if (order.asker != bot)
                    Say("another's order in the view");
                if (row == table.end() || row->second.state != static_cast<uint8_t>(order.state))
                    Say("an open order is not in the table");
            }
        }
        if (asked != ledger.Size() || toMake != ledger.Size() || table.size() != ledger.Size())
            Say("the table is not the open orders");
        for (auto const& [id, row] : table)
            if (deleted.contains(row.asker) || deleted.contains(row.crafter))
                Say("a deleted bot's row came back");
    }

    void Start()
    {
        now += 60;
        ledger = Ledger();
        ledger.StartAt(now);
        for (uint32_t const id : asks)
            if (!table.contains(id) && !settled.contains(id))
                lost.insert(id);
        ended = settled;  // an end whose write was lost comes again
        for (auto const& [id, row] : table)
            if (!ledger.Load(row))
                Say("a written row does not load");
    }

    void Step()
    {
        now += Roll(4) ? 1 : Roll(DAY);
        uint32_t const bot = 1 + Roll(BOTS);
        uint32_t const other = 1 + Roll(BOTS);
        switch (Roll(12))
        {
            case 0:
            case 1:
            case 2:
                if (!deleted.contains(bot) && !deleted.contains(other))
                    ledger.Put(Roll(4) ? Craft(bot, other, 100 + Roll(3)) : Gather(bot, other, 100 + Roll(3)), now);
                break;
            case 3:
            case 4:
            case 5:
            {
                Order const* order = ledger.Next();
                if (!order)
                    break;
                Order const known = *order;
                ledger.Tell(known.id, Roll(2) ? known.asker : known.crafter, static_cast<Event>(Roll(10)), now);
                break;
            }
            case 6:
                if (!Roll(10))
                {
                    ledger.Forget(bot, now);
                    deleted.insert(bot);
                    std::erase_if(table, [bot](auto const& each)
                                  { return each.second.asker == bot || each.second.crafter == bot; });
                }
                break;
            case 7:
                if (!Roll(5))
                {
                    uint32_t const before = Counted();
                    ledger.StoreTimes();
                    ReadLog();
                    Write();
                    Start();
                    if (Counted() != before)
                        Say("a clean stop lost time");
                }
                break;
            case 8:
                if (!Roll(5))
                {
                    ReadLog();  // the world log is written on its own
                    Start();
                    ++crashes;
                }
                break;
            default:
                if (Order const* order = ledger.Next())
                {
                    Standing standing = BOTH_IN;
                    if (!Roll(20))
                        standing.askerGuild = 0;
                    if (!Roll(20))
                        standing.crafterGuild = 0;
                    ledger.Look(order->id, standing, now);
                }
        }
        ReadLog();
        if (Roll(3))
            Write();
    }

    uint32_t Counted()
    {
        uint32_t sum = 0;
        for (auto const& [bot, orders] : ledger.View())
            for (Order const& order : orders.asked)
                sum += order.inState.seconds;
        return sum;
    }

    static constexpr uint32_t BOTS = 12;
    std::mt19937 random;
    uint32_t now = T0;
    Ledger ledger;
    std::map<uint32_t, Row> table;
    std::set<uint32_t> asks;
    std::set<uint32_t> ended;
    std::set<uint32_t> settled;  // of them, those whose write is done
    std::set<uint32_t> lost;     // asked, and a crash took the write
    std::set<uint32_t> deleted;
    std::string fault;
    std::set<uint32_t> everEnded;
    uint32_t endedAgain = 0;
    uint32_t crashes = 0;
};

void Servers()
{
    constexpr uint32_t COUNT = 500;
    uint32_t asks = 0;
    uint32_t endedAgain = 0;
    uint32_t lost = 0;
    uint32_t crashes = 0;
    std::string fault;
    for (uint32_t seed = 1; seed <= COUNT && fault.empty(); ++seed)
    {
        Server server(seed);
        for (uint32_t step = 0; step < 400 && server.fault.empty(); ++step)
            server.Step();
        // Time alone ends the rest
        for (uint32_t look = 0; look < 1000 && server.ledger.Size(); ++look)
        {
            server.now += DAY;
            server.ledger.Look(server.ledger.Next()->id, BOTH_IN, server.now);
        }
        server.ReadLog();
        server.Write();
        if (server.ledger.Size() || !server.table.empty())
            server.Say("an order without an end");
        for (uint32_t const id : server.asks)
            if (!server.ended.contains(id) && !server.lost.contains(id))
                server.Say("an ask without an end row");
        if (!server.fault.empty())
            fault = server.fault + " (seed " + std::to_string(seed) + ")";
        asks += static_cast<uint32_t>(server.asks.size());
        endedAgain += server.endedAgain;
        lost += static_cast<uint32_t>(server.lost.size());
        crashes += server.crashes;
    }
    Check(fault.empty(), "the servers: " + fault);
    Check(crashes > COUNT && endedAgain && lost, "the servers crash, and lose the writes of asks and ends");
    std::cout << COUNT << " servers, " << asks << " orders, " << endedAgain << " ended twice by a crash, " << lost
              << " lost by one, " << crashes << " crashes\n";
}
}  // namespace

int main()
{
    Asking();
    Telling();
    Looking();
    Ageing();
    AskingAgain();
    Restarting();
    Servers();

    std::cout << "\nguild-order-ledger: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
