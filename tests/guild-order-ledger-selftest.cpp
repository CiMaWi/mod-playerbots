/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the guild orders' memory (src/Bot/GuildOrderLedger.h, guilds WGU4b): its cases, and random
// servers with a table beside the ledger. The server asks, tells, looks, deletes bots, writes, stops and crashes. Held
// against its table and its world log after every write:
// - the table holds exactly the open orders, in their state, and persons' craft orders for a while after their end;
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

Order Gift(uint32_t asker, uint32_t sponsor, uint32_t item)
{
    Order order = Gather(asker, sponsor, item);
    order.kind = Kind::Gift;
    order.units = item ? 1 : 0;
    order.auction = item ? 900 : 0;
    order.money = 5000;
    return order;
}

Order ByPerson(Order order, uint32_t afterMail = 50)
{
    order.byPerson = true;
    order.afterMail = TakesMaterials(order.kind) ? afterMail : 0;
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

void Giving()
{
    Ledger ledger(T0);
    for (uint32_t const item : {100, 101})
        ledger.Put(Craft(1, 2, item), T0);
    ledger.Put(Gather(5, 2, 100), T0);
    ledger.TakeChanges();
    Check(ledger.Put(Gift(1, 2, 102), T0) == Ask::Ask, "other orders do not count as gifts, of either end");
    uint32_t const id = ledger.TakeChanges()[0].order.id;
    std::optional<Row> stored;
    for (Row const& row : ledger.TakeWrites())
        if (row.id == id)
            stored = row;
    Check(stored && stored->kind == 2 && stored->auction == 900 && stored->money == 5000,
          "its auction and sum are written");
    Check(ledger.Put(Gift(1, 3, 103), T0) == Ask::TooMany, "one gift open for a member");
    Check(ledger.Put(Gift(4, 2, 103), T0) == Ask::Nobody, "one gift open of a sponsor");
    Check(ledger.Put(Gift(2, 1, 103), T0) == Ask::Ask, "a sponsor may be given one itself");
    Check(ledger.Put(Gift(5, 3, 100), T0) == Ask::AlreadyOpen, "no gift of what is ordered already");
    Check(!ledger.Tell(id, 1, Event::MaterialsSent, T0), "a gift takes no materials");

    Check(ledger.Tell(id, 2, Event::ProductSent, T0 + 5), "the sponsor mails it");
    Check(ledger.Put(Gift(1, 3, 103), T0 + 5 + DAY - 1) == Ask::TooSoon, "a filled gift too is followed by a pause");
    OrderView const view = ledger.View();
    AskFacts facts;
    facts.kind = Kind::Gift;
    AddOwnOrders(facts, view.at(1), 103, T0 + 15);
    Check(facts.sinceUnfilled == 10 && !facts.openOfAsker, "the view tells the asker so");
    Check(ledger.Put(Gift(4, 2, 103), T0 + 6) == Ask::Ask, "the sponsor gives on at once");
    Check(ledger.Put(Gift(1, 3, 103), T0 + 5 + DAY) == Ask::Ask, "and after a day the member is given another");

    Ledger other(T0);
    other.Put(Gift(1, 2, 100), T0);
    other.Tell(OnlyId(other), 2, Event::GaveUp, T0 + 5);
    Check(other.Put(Gift(1, 3, 101), T0 + 6) == Ask::TooSoon, "a gift that failed is followed by a pause");
    Check(other.Put(Craft(1, 3, 100), T0 + 6) == Ask::Ask, "but the item may be ordered");
    other.Tell(OnlyId(other), 3, Event::GaveUp, T0 + 7);
    Check(other.Put(Gift(1, 3, 100), T0 + 5 + DAY) == Ask::Ask, "an unfilled craft order holds no gift back");
    other.Forget(1, T0 + 5 + DAY);
    Check(other.View().empty(), "a deleted bot's gifts leave nothing in the view");

    Ledger gold(T0);
    Check(gold.Put(Gift(1, 2, 0), T0) == Ask::Ask, "a gift of gold has no item");
    Row const row = gold.TakeWrites()[0];
    Ledger later(T0 + 60);
    Check(later.Load(row) && later.Next()->money == 5000 && !later.Next()->item, "and is read back");
    Check(later.Put(Gift(1, 3, 100), T0 + 60) == Ask::TooMany, "it stays the one open after a restart");
    Order none = Gift(3, 2, 0);
    none.money = 0;
    Check(later.Put(none, T0 + 60) == Ask::NoMaterials, "a gift of nothing");
    Order unseen = Gift(3, 4, 100);
    unseen.auction = 0;
    Check(later.Put(unseen, T0 + 60) == Ask::NoMaterials, "a gift of an item names its auction");
    Order bare = Gather(3, 4, 0);
    Check(later.Put(bare, T0 + 60) == Ask::NoMaterials, "only a gift does without an item");
}

void GoldForTheMount()
{
    Ledger ledger(T0);
    Check(!ledger.LowerGold(1, 100, T0), "no gift of gold to lower");
    ledger.Put(Gift(1, 2, 100), T0);
    Check(!ledger.MayBeGiven(1, true) && !ledger.LowerGold(1, 100, T0) && ledger.Next()->money == 5000,
          "a gift of a thing is not lowered");
    ledger.Tell(OnlyId(ledger), 2, Event::ProductSent, T0);
    Check(ledger.TakeMountGold().empty() && !ledger.View().at(1).mountGold, "and is no gold for the mount");

    uint32_t now = T0 + DAY;
    ledger.Put(Gift(1, 2, 0), now);
    ledger.TakeWrites();
    ledger.TakeDeletes();
    ledger.View();
    Check(ledger.LowerGold(1, 7000, now) && ledger.Next()->money == 5000 && !ledger.HasWrites(), "the sum never rises");
    Check(ledger.LowerGold(1, 3000, now) && ledger.IsViewStale() && ledger.View().at(2).toMake[0].money == 3000,
          "the sponsor sees what is missing now");
    std::vector<Row> const rows = ledger.TakeWrites();
    Check(rows.size() == 1 && rows[0].money == 3000, "and it is written");

    ledger.Tell(OnlyId(ledger), 2, Event::ProductSent, now);
    Check(ledger.View().at(1).mountGold == 3000 && ledger.HasWrites(), "given: the bot has it");
    std::vector<std::pair<uint32_t, uint32_t>> const given = ledger.TakeMountGold();
    Check(given.size() == 1 && given[0] == std::pair<uint32_t, uint32_t>{1, 3000}, "one row for its life");
    ledger.TakeDeletes();
    Check(!ledger.HasWrites() && ledger.TakeMountGold().empty(), "written once");
    now += 2 * DAY;
    Check(!ledger.MayBeGiven(1, true) && ledger.Put(Gift(1, 3, 0), now) == Ask::TooMany, "never gold again");
    Check(ledger.MayBeGiven(1, false) && ledger.Put(Gift(1, 3, 100), now) == Ask::Ask, "but things");

    Ledger later(now);
    later.LoadMountGold(1, 3000);
    Check(!later.HasWrites() && later.View().at(1).mountGold == 3000 && later.Put(Gift(1, 3, 0), now) == Ask::TooMany,
          "also after a restart");
    later.Put(Gift(4, 3, 0), now);
    later.TakeWrites();
    Check(later.LowerGold(4, 0, now) && !later.Size() && later.TakeMountGold().empty() && later.MayBeGiven(4, true),
          "nothing is missing any more: the gift ends, and was none");
    later.Put(Gift(4, 3, 0), now + DAY);
    later.Tell(OnlyId(later), 3, Event::ProductSent, now + DAY);
    later.Forget(4, now + DAY);
    later.Forget(1, now + DAY);
    Check(later.TakeMountGold().empty() && later.View().empty(), "a deleted bot leaves no row behind");
}

// The sponsor's word of its mail comes after the order's end
void GoldForAnOrderThatIsOver()
{
    uint32_t now = T0;
    Ledger ledger(now);
    ledger.Put(Gift(1, 2, 0), now);
    uint32_t const id = OnlyId(ledger);
    ledger.LowerGold(1, 0, now);
    Check(!ledger.Tell(id, 2, Event::ProductSent, now) && ledger.MayBeGiven(1, true), "its own word comes too late");
    ledger.TakeDeletes();
    ledger.MailGold(1, 5000, now);
    Check(ledger.HasWrites() && ledger.IsViewStale() && ledger.View().at(1).mountGold == 5000,
          "the gold counts all the same");
    std::vector<std::pair<uint32_t, uint32_t>> const rows = ledger.TakeMountGold();
    Check(rows.size() == 1 && rows[0] == std::pair<uint32_t, uint32_t>{1, 5000}, "and is written");
    now += 2 * DAY;
    Check(!ledger.MayBeGiven(1, true) && ledger.Put(Gift(1, 3, 0), now) == Ask::TooMany, "so it is given once");

    ledger.Put(Gift(4, 2, 0), now);
    ledger.MailGold(4, 5000, now);
    Check(!ledger.Size() && !ledger.MayBeGiven(4, true), "a second gift of gold asked since ends");

    ledger.Put(Gift(5, 2, 0), now);
    ledger.LowerGold(5, 3000, now);
    ledger.Tell(OnlyId(ledger), 2, Event::ProductSent, now);
    ledger.MailGold(5, 5000, now);
    Check(ledger.View().at(5).mountGold == 5000, "the sum that was mailed counts, not a later lower one");
    ledger.Put(Gift(6, 2, 100), now + DAY);
    ledger.MailGold(6, 5000, now + DAY);
    Check(ledger.Size() == 1, "a gift of a thing goes on");
}

void PayingForGifts()
{
    Ledger ledger(T0);
    ledger.Put(Gift(1, 2, 100), T0);
    uint32_t const id = OnlyId(ledger);
    ledger.View();
    ledger.AddGiven(2, 900, T0 + 10);
    Check(ledger.IsViewStale() && ledger.View().at(2).given.Today(T0 + 10) == 900, "a sponsor's payment is seen");
    ledger.Tell(id, 2, Event::GaveUp, T0 + 20);
    Check(ledger.View().at(2).given.Today(T0 + 20) == 900, "it counts though the gift failed");
    ledger.AddGiven(2, 100, T0 + 9 + DAY);
    GivenGold const given = ledger.View().at(2).given;
    Check(given.Today(T0 + 9 + DAY) == 1000, "a day's payments add up");
    Check(!given.Today(T0 + 10 + DAY), "a day after the first they are over, without a new view");
    ledger.AddGiven(2, 50, T0 + 10 + DAY);
    Check(ledger.View().at(2).given.Today(T0 + 10 + DAY) == 50, "the next day begins with the next payment");
    ledger.AddGiven(3, 70, T0 + 11 + DAY);
    OrderView const view = ledger.View();
    Check(view.at(2).given.copper == 50 && view.at(3).given.copper == 70 && !view.at(1).given.copper,
          "each sponsor has its own sum");
    ledger.Forget(2, T0 + 11 + DAY);
    Check(ledger.IsViewStale() && !ledger.View().contains(2), "a deleted sponsor leaves nothing");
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

void Persons()
{
    Ledger ledger(T0);
    Order asked = ByPerson(Craft(1, 2, 100));
    asked.mail = 77;
    asked.extra = {{1, 1}};
    Check(ledger.Put(asked, T0) == Ask::Ask, "a person asks");
    uint32_t const id = OnlyId(ledger);
    Check(!ledger.Next()->mail && ledger.Next()->extra.empty(), "and has sent nothing yet");
    Check(ledger.Put(ByPerson(Craft(1, 3, 100)), T0) == Ask::AlreadyOpen &&
              ledger.Put(ByPerson(Craft(1, 3, 101)), T0) == Ask::Ask &&
              ledger.Put(ByPerson(Gather(1, 3, 102)), T0) == Ask::TooMany,
          "the caps are the bots'");

    Check(!ledger.Tell(id, 1, Event::MaterialsSent, T0, {60, {}}), "a person's word is none");
    Check(!ledger.Tell(id, 2, Event::MaterialsSent, T0), "the materials came in a mail");
    Check(!ledger.Tell(id, 2, Event::MaterialsSent, T0, {50, {}}), "that is no older than the order");
    Check(!ledger.Tell(id, 2, Event::PartSent, T0, {0, {{2589, 1}}}), "nothing to send a part of");
    Check(ledger.Tell(id, 2, Event::MaterialsSent, T0, {60, {{2589, 3}}}), "the crafter names the mail");
    Check(!ledger.Tell(id, 2, Event::MaterialsSent, T0, {61, {}}), "once");
    Order const sent = ledger.View()[2].toMake[0];
    Check(sent.mail == 60 && sent.extra == std::vector<Material>{{2589, 3}}, "the order keeps it");
    Check(!ledger.Cancel(id, 3, T0) && ledger.Cancel(id, 1, T0) && !ledger.Cancel(id, 1, T0),
          "the asker alone cancels, once");
    ledger.Age(2, 100 * DAY, T0);
    Check(ledger.Size() == 2 && ledger.View()[2].toMake[0].state == State::Returning, "what is owed does not lapse");
    Check(!ledger.Tell(id, 2, Event::PartSent, T0), "a part leaves a rest");
    Check(ledger.Tell(id, 2, Event::PartSent, T0, {0, {{2320, 1}}}) &&
              ledger.View()[2].toMake[0].extra == std::vector<Material>{{2320, 1}},
          "the rest is owed");
    ledger.TakeDeletes();
    ledger.TakeWrites();
    Check(ledger.Tell(id, 2, Event::MaterialsReturned, T0) && ledger.ClosedSize() == 1, "a closed order is remembered");
    std::vector<Row> const rows = ledger.TakeWrites();
    Check(rows.size() == 1 && rows[0].id == id && rows[0].state == static_cast<uint8_t>(State::Ended) &&
              !rows[0].mail && ledger.TakeDeletes().empty(),
          "in its row");
    Check(ledger.View()[2].closed.size() == 1 && ledger.View()[1].asked.size() == 1, "its crafter sees it");

    // A restart, and the ids of deleted mails come again
    Ledger later(T0);
    Check(later.Load(rows[0]) && !later.Size() && later.ClosedSize() == 1 && later.KnowsMails(), "a restart keeps it");
    later.MailsUpTo(1000);
    Check(!later.HasWrites(), "all its mails are there");
    later.MailsUpTo(20);
    Check(later.View()[2].closed[0].afterMail == 20 && later.TakeWrites().size() == 1, "a new mail may have a low id");
    later.PassClosed(T0 + 9999);
    later.PassClosed(T0 + 9999 + LATE_WITHIN - 1);
    Check(later.ClosedSize() == 1, "not forgotten before its time");
    later.TakeWrites();
    later.PassClosed(T0 + 9999 + LATE_WITHIN);
    Check(!later.ClosedSize() && later.TakeDeletes() == std::set<uint32_t>{id} && later.TakeWrites().empty(),
          "then forgotten");

    Ledger gone(T0);
    gone.Load(rows[0]);
    gone.Forget(1, T0);
    Check(!gone.ClosedSize() && gone.TakeDeletes() == std::set<uint32_t>{id}, "a deleted asker's is not remembered");
    Ledger herbs(T0);
    herbs.Put(ByPerson(Gather(1, 2, 100)), T0);
    Check(!herbs.KnowsMails() && herbs.Tell(OnlyId(herbs), 2, Event::ProductSent, T0) && !herbs.ClosedSize(),
          "a gather order knows no mail");
    Ledger bots(T0);
    bots.Put(Craft(1, 2, 100), T0);
    Check(!bots.Cancel(OnlyId(bots), 1, T0), "a bot does not cancel");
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
            if (change.order.kind == Kind::Gift)
            {
                auto const last = giftEnds.find(change.order.asker);
                if (!change.event && last != giftEnds.end() && now - last->second < DAY)
                    Say("a gift without a pause");
                if (!IsOpen(change.order))
                    giftEnds[change.order.asker] = now;
                if (IsGoldGift(change.order) && change.order.end == End::Filled &&
                    !mountGold.emplace(change.order.asker, change.order.money).second)
                    Say("gold for a mount twice in a life");
            }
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
        for (auto const& [bot, copper] : ledger.TakeMountGold())
            mountTable[bot] = copper;
        if (mountTable != mountGold)
            Say("the gold given for a mount is not in the table");

        OrderView const view = ledger.View();
        for (auto const& [bot, copper] : mountGold)
            if (!view.contains(bot) || view.at(bot).mountGold != copper)
                Say("the gold given for a mount is not in the view");
        std::size_t asked = 0;
        std::size_t toMake = 0;
        for (auto const& [bot, orders] : view)
        {
            asked += orders.asked.size();
            toMake += orders.toMake.size();
            for (Kind const kind : {Kind::Craft, Kind::Gift})
                if (OpenOf(orders.asked, kind) > AskerMostOpen(kind) ||
                    OpenOf(orders.toMake, kind) > CrafterMostOpen(kind))
                    Say("over a cap");
            for (Order const& order : orders.asked)
            {
                auto const row = table.find(order.id);
                if (order.asker != bot)
                    Say("another's order in the view");
                if (row == table.end() || row->second.state != static_cast<uint8_t>(order.state) ||
                    row->second.money != order.money || row->second.auction != order.auction)
                    Say("an open order is not in the table");
            }
        }
        std::size_t closed = 0;
        for (auto const& [bot, orders] : view)
            for (Order const& order : orders.closed)
            {
                ++closed;
                auto const row = table.find(order.id);
                if (order.crafter != bot || row == table.end() ||
                    row->second.state != static_cast<uint8_t>(State::Ended) || !row->second.person)
                    Say("a closed order is not in the table");
            }
        if (asked != ledger.Size() || toMake != ledger.Size() || table.size() != ledger.Size() + closed ||
            closed != ledger.ClosedSize())
            Say("the table is not the open orders and the closed ones");
        remembered += closed;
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
        giftEnds.clear();
        mountGold = mountTable;
        for (auto const& [bot, copper] : mountTable)
            ledger.LoadMountGold(bot, copper);
        for (auto const& [id, row] : table)
            if (!ledger.Load(row))
                Say("a written row does not load");
    }

    void Step()
    {
        now += Roll(4) ? 1 : Roll(DAY);
        uint32_t const bot = 1 + Roll(BOTS);
        uint32_t const other = 1 + Roll(BOTS);
        switch (Roll(13))
        {
            case 0:
            case 1:
            case 2:
                if (!deleted.contains(bot) && !deleted.contains(other))
                {
                    Order order = Roll(4)   ? Craft(bot, other, 100 + Roll(3))
                                  : Roll(2) ? Gather(bot, other, 100 + Roll(3))
                                            : Gift(bot, other, Roll(3) ? 100 + Roll(3) : 0);
                    ledger.Put(bot <= PERSONS && order.kind != Kind::Gift ? ByPerson(order) : order, now);
                }
                break;
            case 3:
            case 4:
            case 5:
            {
                Order const* order = ledger.Next();
                if (!order)
                    break;
                Order const known = *order;
                ledger.Tell(known.id, Roll(2) ? known.asker : known.crafter, static_cast<Event>(Roll(12)), now,
                            {51 + Roll(9), {{2589, 1 + Roll(5)}}});
                if (!Roll(6))
                    ledger.Cancel(known.id, known.asker, now);
                break;
            }
            case 12:
                ledger.LowerGold(bot, Roll(3) * (1 + Roll(6000)), now);
                break;
            case 6:
                if (!Roll(10))
                {
                    ReadLog();
                    mountGold.erase(bot);
                    mountTable.erase(bot);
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
                ledger.PassClosed(now);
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
    static constexpr uint32_t PERSONS = 3;  // the first of them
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
    std::map<uint32_t, uint32_t> giftEnds;    // by asker, since the start
    std::map<uint32_t, uint32_t> mountGold;   // by who was given it
    std::map<uint32_t, uint32_t> mountTable;  // of them, those whose write is done
    uint32_t endedAgain = 0;
    uint32_t crashes = 0;
    std::size_t remembered = 0;
};

void Servers()
{
    constexpr uint32_t COUNT = 500;
    uint32_t asks = 0;
    uint32_t endedAgain = 0;
    uint32_t lost = 0;
    uint32_t crashes = 0;
    std::size_t remembered = 0;
    std::string fault;
    for (uint32_t seed = 1; seed <= COUNT && fault.empty(); ++seed)
    {
        Server server(seed);
        for (uint32_t step = 0; step < 400 && server.fault.empty(); ++step)
            server.Step();
        // Time alone ends the rest, but for what is owed to a person
        for (uint32_t look = 0; look < 1000 && server.ledger.Size() + server.ledger.ClosedSize(); ++look)
        {
            server.now += DAY;
            if (Order const* order = server.ledger.Next())
            {
                Order const known = *order;
                server.ledger.Look(known.id, BOTH_IN, server.now);
                if (known.byPerson && (known.state == State::Returning || known.state == State::Rest))
                    server.ledger.Tell(known.id, known.crafter, Event::MaterialsReturned, server.now);
            }
            server.ledger.PassClosed(server.now);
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
        remembered += server.remembered;
    }
    Check(remembered > COUNT, "the servers remember closed orders of persons");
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
    Giving();
    GoldForTheMount();
    GoldForAnOrderThatIsOver();
    PayingForGifts();
    Restarting();
    Persons();
    Servers();

    std::cout << "\nguild-order-ledger: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
