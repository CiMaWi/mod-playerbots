/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the auction price index (src/Ai/World/Rpg/AuctionIndexRules.h): planted hook events (adds,
// sales, expiries, cancels; stacks of different counts) against the expected offers, unit prices, medians and counts.
// A seeded search over hook streams checks the invariants against a plain model. Exit code 1 on a failed check.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <string>

#include "AuctionIndexRules.h"
#include "AuctionPricing.h"
#include "MarketRules.h"

namespace
{
using namespace AuctionIndex;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL " << what << "\n";
    }
}

constexpr std::int64_t DAY = SECONDS_PER_DAY;
constexpr std::int64_t NOW = 1800000000;
constexpr std::int64_t WINDOW = 7 * DAY;

AuctionFacts Auction(std::uint32_t id, std::uint32_t item, std::uint32_t count, std::uint32_t startBid,
                     std::uint32_t buyout, std::uint8_t house = 7)
{
    AuctionFacts facts;
    facts.id = id;
    facts.item = item;
    facts.count = count;
    facts.startBid = startBid;
    facts.buyout = buyout;
    facts.endTime = NOW + DAY;
    facts.houseId = house;
    return facts;
}

// The facts as the hook sees them at a buyout: bid = buyout, a bidder set
AuctionFacts Bought(AuctionFacts facts, std::uint64_t buyer)
{
    facts.bid = facts.buyout;
    facts.bidder = buyer;
    return facts;
}

Snapshot Take(Book& book, std::int64_t now = NOW)
{
    book.Prune(now, WINDOW);
    Snapshot snapshot;
    book.Fill(snapshot, now, WINDOW);
    return snapshot;
}

ItemEntry const* Item(Snapshot const& snapshot, std::uint32_t item) { return snapshot.Find(item); }

bool Near(double a, double b) { return std::abs(a - b) <= 1e-9 * std::max(1.0, std::abs(b)); }

void CheckRounding()
{
    Check(UnitPrice(100, 3) == 33, "unit 100/3 rounds to 33");
    Check(UnitPrice(101, 3) == 34, "unit 101/3 rounds to 34");
    Check(UnitPrice(5, 2) == 3, "unit 5/2 rounds half up to 3");
    Check(UnitPrice(500, 5) == 100, "unit 500/5 is 100");
    Check(UnitPrice(4294967295u, 1) == 4294967295u, "unit of the largest copper value does not overflow");
    Check(UnitPrice(7, 0) == 7, "a count of 0 is read as 1");
}

// Adds, one buyout sale, one cancel, one expiry: offers, units, cheapest unit buyout, lines, history counters
void CheckLifecycle()
{
    Book book;
    book.Add(Auction(1, 100, 5, 300, 500));   // unit buyout 100
    book.Add(Auction(2, 100, 1, 60, 90));     // unit buyout 90
    book.Add(Auction(3, 100, 20, 1000, 0));   // no buyout: an offer, not a cheapest buyout
    book.Add(Auction(4, 200, 1, 10, 20, 2));  // another item, another house id

    Snapshot s = Take(book);
    ItemEntry const* e = Item(s, 100);
    Check(e && e->offers.auctions == 3, "three offers of item 100");
    Check(e && e->offers.units == 26, "units 5+1+20");
    Check(e && e->offers.cheapestUnitBuyout == 90, "cheapest unit buyout 90 (the single, not the stack's total)");
    Check(e && e->offers.cheapest.size() == 3 && e->offers.cheapest[0].id == 2 && e->offers.cheapest[1].id == 1 &&
              e->offers.cheapest[2].id == 3,
          "lines ordered by unit buyout, the auction without buyout last");
    Check(e && e->typical.sample == 0 && e->typical.unitPrice == 0, "no sale yet: typical none");
    Check(s.auctions == 4, "four offers in the house");
    Check(Item(s, 200) && Item(s, 200)->offers.cheapest[0].houseId == 2, "the house id is kept per offer");

    // Buyout of the 5-stack: Successful then Remove is one sale at 500/5 = 100 per unit
    book.Sale(Bought(Auction(1, 100, 5, 300, 500), 77), NOW);
    book.Remove(1);
    s = Take(book);
    e = Item(s, 100);
    Check(e && e->offers.auctions == 2 && e->offers.units == 21, "the sold auction is no offer");
    Check(e && e->typical.sample == 1 && e->typical.unitPrice == 100, "one sale, unit price 100");
    Check(s.sales == 1 && s.cancels == 0, "Successful then Remove: one sale, no cancel");

    // Cancel of auction 2: Remove alone
    book.Remove(2);
    s = Take(book);
    e = Item(s, 100);
    Check(e && e->offers.auctions == 1 && e->offers.cheapestUnitBuyout == 0, "the cancelled auction is no offer");
    Check(e && e->offers.cheapest.size() == 1 && e->offers.cheapest[0].id == 3, "only auction 3 stays listed");
    Check(e && e->typical.sample == 1, "a cancel is never counted as a sale");
    Check(s.cancels == 1 && s.sales == 1, "Remove alone: one cancel");

    // Expiry of auction 3: Expire then Remove
    book.Expire(Auction(3, 100, 20, 1000, 0));
    book.Remove(3);
    s = Take(book);
    e = Item(s, 100);
    Check(e && e->offers.auctions == 0 && e->offers.units == 0 && e->offers.cheapest.empty(), "no offer left");
    Check(e && e->typical.sample == 1, "Expire then Remove: no sale");
    Check(book.History(100) && book.History(100)->sales.size() == 1, "Expire then Remove: no history row");
    Check(s.expiries == 1 && s.cancels == 1, "an expiry is no cancel");

    // Negative control: a Remove of an id never seen changes nothing
    std::string const before = Dump(Take(book));
    book.Remove(999);
    Check(Dump(Take(book)) == before, "a Remove of an unknown id changes nothing");
}

// A bid that is not a buyout fires no hook: the publish's refresh reads bid and bidder; a pure bid wins at expiry
void CheckBidAndVanish()
{
    Book book;
    book.Add(Auction(10, 300, 1, 50, 200));
    book.Add(Auction(11, 300, 4, 40, 400));
    book.Refresh(
        [](OfferLine& line)
        {
            if (line.id == 11)
                return false;  // gone from the house without a hook
            line.bid = 70;
            line.bidder = 42;
            return true;
        });
    Snapshot s = Take(book);
    ItemEntry const* e = Item(s, 300);
    Check(e && e->offers.auctions == 1 && e->offers.cheapest[0].bid == 70 && e->offers.cheapest[0].bidder == 42,
          "the refresh copies the current bid and bidder");
    Check(s.vanished == 1 && s.cancels == 0 && s.sales == 0, "a vanished auction is dropped, neither sale nor cancel");

    AuctionFacts won = Auction(10, 300, 1, 50, 200);
    won.bid = 70;
    won.bidder = 42;
    book.Sale(won, NOW);
    book.Remove(10);
    s = Take(book);
    e = Item(s, 300);
    Check(e && e->typical.unitPrice == 70 && e->typical.sample == 1, "a pure bid winning at expiry sells at its bid");
    Check(e && e->offers.auctions == 0, "the won auction is no offer");

    // A sale the book never saw added (an auction older than the index) still counts, nothing goes negative
    book.Sale(Bought(Auction(12, 301, 2, 10, 30), 5), NOW);
    book.Remove(12);
    s = Take(book);
    Check(Item(s, 301) && Item(s, 301)->typical.unitPrice == 15 && Item(s, 301)->offers.auctions == 0,
          "a sale of an unseen auction is recorded");
    Check(s.auctions == 0, "no offers left at all");

    // An Add of an id already listed replaces the line instead of counting twice
    book.Add(Auction(20, 302, 3, 10, 90));
    book.Add(Auction(20, 302, 2, 10, 60));
    s = Take(book);
    Check(Item(s, 302) && Item(s, 302)->offers.auctions == 1 && Item(s, 302)->offers.units == 2,
          "a repeated Add replaces its line");
}

// The recency-weighted median, the window and the caps
void CheckMedian()
{
    Book book;
    std::uint32_t id = 100;
    auto sell = [&](std::uint32_t unit, std::int64_t age)
    {
        AuctionFacts facts = Bought(Auction(++id, 400, 1, unit, unit), 1);
        book.Add(facts);
        book.Sale(facts, NOW - age);
        book.Remove(facts.id);
    };
    sell(10, 0);
    sell(1000, 6 * DAY);
    sell(1000, 6 * DAY + 1);
    Snapshot s = Take(book);
    ItemEntry const* e = Item(s, 400);
    Check(e && e->typical.sample == 3, "three sales in the window");
    Check(e && e->typical.unitPrice == 10, "the fresh sale outweighs two old ones (plain median would be 1000)");

    Book even;
    std::uint32_t evenId = 0;
    for (std::uint32_t unit : {30u, 10u, 20u})
    {
        AuctionFacts facts = Bought(Auction(++evenId, 401, 1, unit, unit), 1);
        even.Add(facts);
        even.Sale(facts, NOW);
        even.Remove(facts.id);
    }
    Check(Item(Take(even), 401) && Item(Take(even), 401)->typical.unitPrice == 20, "same ages: the plain median");

    sell(5, 8 * DAY);  // older than the window
    s = Take(book);
    e = Item(s, 400);
    Check(e && e->typical.sample == 3, "a sale older than HistoryDays is dropped");

    // History cap: the newest SALES_MAX sales stay
    Book many;
    for (std::uint32_t i = 1; i <= SALES_MAX + 12; ++i)
    {
        AuctionFacts facts = Bought(Auction(i, 500, 1, i, i), 1);
        many.Sale(facts, NOW - static_cast<std::int64_t>(SALES_MAX + 12 - i));
        many.Remove(i);
    }
    s = Take(many);
    Check(Item(s, 500) && Item(s, 500)->typical.sample == SALES_MAX, "history capped at SALES_MAX per item");
    Check(many.History(500) && many.History(500)->sales.front().unitPrice == 13, "the cap drops the oldest");

    // Line cap: the cheapest OFFER_LINES_MAX of eight, all eight counted
    Book lines;
    for (std::uint32_t i = 1; i <= 8; ++i)
        lines.Add(Auction(i, 600, 2, 1, (9 - i) * 10));  // unit buyouts 40, 35, ... 5
    s = Take(lines);
    e = Item(s, 600);
    Check(e && e->offers.auctions == 8 && e->offers.cheapest.size() == OFFER_LINES_MAX, "lines capped, all counted");
    Check(e && e->offers.cheapest.front().id == 8 && e->offers.cheapest.back().id == 4, "the cheapest lines kept");
    Check(e && e->offers.cheapestUnitBuyout == 5, "cheapest unit buyout of the 2-stacks");
}

// The same events in the same order give the same snapshot; one more event gives another (negative control)
void CheckDeterminism()
{
    auto play = [](Book& book, bool extraCancel)
    {
        for (std::uint32_t i = 1; i <= 20; ++i)
            book.Add(Auction(i, 700 + i % 3, 1 + i % 4, 10 * i, i % 5 ? 30 * i : 0, i % 2 ? 7 : 2));
        for (std::uint32_t i = 1; i <= 20; i += 3)
        {
            book.Sale(Bought(Auction(i, 700 + i % 3, 1 + i % 4, 10 * i, 30 * i), 9), NOW - i * 3600);
            book.Remove(i);
        }
        for (std::uint32_t i = 2; i <= 20; i += 6)
        {
            book.Expire(Auction(i, 700 + i % 3, 1 + i % 4, 10 * i, 0));
            book.Remove(i);
        }
        book.Remove(3);  // a cancel
        if (extraCancel)
            book.Remove(5);
    };
    Book a;
    Book b;
    Book c;
    play(a, false);
    play(b, false);
    play(c, true);
    std::string const dumpA = Dump(Take(a));
    Check(!dumpA.empty() && dumpA == Dump(Take(b)), "same events, same order: same snapshot");
    Check(dumpA != Dump(Take(c)), "one more cancel: another snapshot (the comparison can fail)");
    Check(Dump(Take(a)) == dumpA, "taking a snapshot does not change the book");
}

bool SameHistory(ItemHistory const* a, ItemHistory const* b)
{
    if (!a || !b)
        return a == b;
    if (a->sales.size() != b->sales.size())
        return false;
    for (std::size_t i = 0; i < a->sales.size(); ++i)
    {
        SaleRecord const& x = a->sales[i];
        SaleRecord const& y = b->sales[i];
        if (x.time != y.time || x.unitPrice != y.unitPrice || x.count != y.count || x.auctionId != y.auctionId)
            return false;
    }
    return true;
}

bool SameTypical(Snapshot const& a, Snapshot const& b, std::uint32_t item)
{
    ItemEntry const* x = a.Find(item);
    ItemEntry const* y = b.Find(item);
    return x && y && x->typical.unitPrice == y->typical.unitPrice && x->typical.sample == y->typical.sample &&
           x->typical.weight == y->typical.weight && x->typical.basis == y->typical.basis;
}

bool SameRows(std::vector<HistoryRow> const& a, std::vector<HistoryRow> const& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].item != b[i].item || a[i].kind != b[i].kind || a[i].time != b[i].time ||
            a[i].unitPrice != b[i].unitPrice || a[i].count != b[i].count || a[i].auctionId != b[i].auctionId)
            return false;
    return true;
}

// WA1d: the table as plain rows, written by the book's export and read by its import
void CheckHistoryStore()
{
    // Round trip: stacks, the cap hit, expiries (no rows), an item with offers only
    Book a;
    for (std::uint32_t i = 1; i <= 60; ++i)
    {
        a.Sale(Bought(Auction(i, 800, 1 + i % 5, 10, 100 + 7 * i), 9), NOW - static_cast<std::int64_t>(i) * 600);
        a.Remove(i);
    }
    for (std::uint32_t i = 101; i <= 110; ++i)
    {
        a.Sale(Bought(Auction(i, 801, 20, 10, 2000 + i), 9), NOW - static_cast<std::int64_t>(i) * 300);
        a.Remove(i);
        a.Expire(Auction(i + 100, 801, 5, 10, 0));
        a.Remove(i + 100);
    }
    for (std::uint32_t i = 301; i <= 350; ++i)
    {
        a.Expire(Auction(i, 802, 1, 10, 50));
        a.Remove(i);
    }
    a.Add(Auction(400, 803, 1, 10, 20));
    std::vector<HistoryRow> const rows = a.ExportHistory();
    Check(rows.size() == SALES_MAX + 10, "export: every sale one row, the cap held, an expiry none");
    Book b;
    HistoryCounts const loaded = b.LoadHistory(rows, NOW, WINDOW);
    Check(loaded.sales == SALES_MAX + 10 && loaded.items == 2 && !a.History(802), "import: the counts of the log line");
    Check(SameHistory(a.History(800), b.History(800)) && SameHistory(a.History(801), b.History(801)) &&
              SameHistory(a.History(802), b.History(802)),
          "round trip: each history equal field by field");
    Check(!b.History(803), "round trip: an item with offers only stores nothing");
    Snapshot const sa = Take(a);
    Snapshot const sb = Take(b);
    Check(SameTypical(sa, sb, 800) && SameTypical(sa, sb, 801) && sb.Find(800)->typical.sample == SALES_MAX,
          "round trip: the same typical prices");
    Check(SameRows(rows, b.ExportHistory()), "round trip: the import exports the same rows");

    // Negative control: one changed price is seen
    std::vector<HistoryRow> changed = rows;
    changed.back().count += 1;
    changed.front().unitPrice += 1;
    Book c;
    c.LoadHistory(changed, NOW, WINDOW);
    Check(!SameHistory(a.History(800), c.History(800)) && !SameHistory(a.History(801), c.History(801)),
          "a changed row gives another history (the comparison can fail)");

    // Order does not matter, duplicates do not double
    std::vector<HistoryRow> reversed(rows.rbegin(), rows.rend());
    reversed.push_back(rows.front());
    reversed.push_back(rows.back());
    Book d;
    d.LoadHistory(reversed, NOW, WINDOW);
    Check(SameRows(rows, d.ExportHistory()), "reversed order and duplicate rows: the same history");

    // The cap holds the newest whatever the order: 60 stored sales of one item keep the newest 48
    std::vector<HistoryRow> many;
    for (std::uint32_t i = 1; i <= 60; ++i)
        many.push_back({900, HISTORY_SALE, NOW - static_cast<std::int64_t>(i) * 60, i, 1, i});
    Book capped;
    capped.LoadHistory(many, NOW, WINDOW);
    ItemHistory const* h = capped.History(900);
    Check(h && h->sales.size() == SALES_MAX && h->sales.front().auctionId == SALES_MAX &&
              h->sales.back().auctionId == 1 && capped.HistoryDirty(),
          "more stored than the cap: the newest kept, the table due a rewrite");

    // Window: older than the window goes, the edge stays, an item with only old rows leaves no entry
    std::vector<HistoryRow> const old = {
        {910, HISTORY_SALE, NOW - WINDOW - 1, 100, 1, 1},
        {910, HISTORY_SALE, NOW - WINDOW, 120, 1, 2},
        {911, HISTORY_SALE, NOW - WINDOW - 5, 80, 1, 3},
        {911, HISTORY_SALE, NOW - 2 * WINDOW, 90, 1, 4},
    };
    Book w;
    HistoryCounts const windowed = w.LoadHistory(old, NOW, WINDOW);
    h = w.History(910);
    Check(h && h->sales.size() == 1 && h->sales.front().time == NOW - WINDOW && h->sales.front().unitPrice == 120,
          "window: the older sale dropped, the one at the edge kept");
    Check(!w.History(911) && windowed.items == 1 && windowed.sales == 1,
          "window: an item with only old rows leaves no entry");
    Check(w.HistoryDirty(), "window: a load that dropped rows leaves the table due a rewrite");

    // Empty table: an empty book, nothing to write
    Book e;
    HistoryCounts const none = e.LoadHistory({}, NOW, WINDOW);
    Check(none.sales == 0 && none.items == 0, "empty: counts 0");
    Check(Take(e).items.empty() && !e.History(800) && e.ExportHistory().empty() && !e.HistoryDirty(),
          "empty: no items, no history, nothing to save");

    // Future times are set to now; an unknown kind and a stored expiry (kind 1) are skipped
    constexpr std::uint8_t STORED_EXPIRY = 1;
    std::vector<HistoryRow> const future = {
        {920, HISTORY_SALE, NOW + 3600, 50, 2, 1},
        {920, STORED_EXPIRY, NOW - 60, 0, 1, 2},
        {921, 7, NOW - 60, 10, 1, 3},
    };
    Book f;
    HistoryCounts const futureCounts = f.LoadHistory(future, NOW, WINDOW);
    h = f.History(920);
    Check(h && h->sales.size() == 1 && h->sales.front().time == NOW, "future: records set to now");
    Check(futureCounts.sales == 1 && futureCounts.items == 1 && f.ExportHistory().size() == 1,
          "a stored expiry row is skipped: no record, the rewrite drops it");
    Check(!f.History(921) && f.HistoryDirty(), "future: an unknown kind skipped, the table due a rewrite");

    // Dirty: clean after a clean import, set by a sale and a pruning erase (an expiry none), cleared by the save
    Book g;
    g.LoadHistory(rows, NOW, WINDOW);
    Check(!g.HistoryDirty(), "dirty: false after a clean import");
    g.Sale(Bought(Auction(500, 800, 1, 10, 99), 9), NOW);
    g.Remove(500);
    Check(g.HistoryDirty(), "dirty: true after a sale");
    g.MarkHistorySaved();
    Check(!g.HistoryDirty(), "dirty: false after the save");
    g.Expire(Auction(501, 800, 1, 10, 99));
    g.Remove(501);
    Check(!g.HistoryDirty(), "dirty: an expiry adds no history row, it stays clean");
    g.MarkHistorySaved();
    g.Prune(NOW, WINDOW);
    Check(!g.HistoryDirty(), "dirty: a prune that drops nothing leaves it clean");
    g.Prune(NOW + WINDOW, WINDOW);
    Check(g.HistoryDirty(), "dirty: true after a prune that dropped records");

    // Loaded ok (WA2a): a failed load keeps the session's records for the index but never saves over the stored rows
    Book lost;
    lost.LoadFailed();
    lost.Sale(Bought(Auction(600, 800, 2, 10, 300), 9), NOW);
    lost.Remove(600);
    lost.Expire(Auction(601, 800, 1, 10, 0));
    lost.Remove(601);
    Check(lost.HistoryDirty() && !lost.SaveDue(), "loaded ok: after a failed load a sale and an expiry are no save");
    Check(lost.ExportHistory().size() == 1, "loaded ok: after a failed load the session's sale is kept");
    Snapshot const sl = Take(lost);
    Check(sl.Find(800) && sl.Find(800)->typical.unitPrice == 150 && sl.Find(800)->typical.sample == 1,
          "loaded ok: after a failed load the typical price reads the session's records");
    Book never;
    never.Sale(Bought(Auction(610, 800, 1, 10, 90), 9), NOW);
    never.Remove(610);
    Check(never.HistoryDirty() && !never.SaveDue(), "loaded ok: a book never loaded saves nothing");
    Book fresh;
    fresh.LoadHistory({}, NOW, WINDOW);
    Check(!fresh.SaveDue(), "loaded ok: after an empty load no save until a change");
    fresh.Sale(Bought(Auction(620, 800, 1, 10, 90), 9), NOW);
    fresh.Remove(620);
    Check(fresh.SaveDue(), "loaded ok: after an empty load a sale makes the save due");
    // Negative control: the old gate without the flag would write the failed book's two rows over the stored ones
    auto const gateWithoutFlag = [](Book const& book) { return book.HistoryDirty(); };
    Check(gateWithoutFlag(lost), "loaded ok control: a gate that ignores the flag saves after a failed load (caught)");
}

// A seeded search over hook streams (PLAN 0, open-ended inputs): adds, sales, expiries and cancels in a random mix
// against a plain model. Invariants: "offers" (the snapshot lists exactly the model's live auctions, no line of an
// ended one), "counters" (sales, expiries and cancels as the model counts them: a cancel never counts as a sale),
// "sample" (each item's sample is its sales in the window, up to the cap). Each fault is a negative control that one
// invariant must catch.
enum class StreamFault
{
    None,
    SaleAsCancel,  // one sale fed as a bare Remove: "counters"
    LostAdd,       // one listing never reaches the book: "offers"
    StaleSale,     // one sale older than the window, counted by the model: "sample"
    KindedAdd      // one listing given a kind, so its item's sales feed records the hooks must not feed yet: "records"
};

struct StreamModel
{
    std::map<std::uint32_t, std::uint32_t> live;     // auction id -> item
    std::map<std::uint32_t, std::uint32_t> salesOf;  // item -> sales in the window
    std::uint64_t sales = 0;
    std::uint64_t expiries = 0;
    std::uint64_t cancels = 0;
};

// The invariants the snapshot breaks against the model, by name; empty when it holds them all
std::string StreamMismatch(Snapshot const& snapshot, StreamModel const& model)
{
    std::map<std::uint32_t, std::uint32_t> offersOf;
    for (auto const& [id, item] : model.live)
        ++offersOf[item];
    bool offers = snapshot.auctions == model.live.size();
    bool sample = true;
    bool records = snapshot.kinds.empty();  // the stream's adds carry no kind (a plain Add)
    for (auto const& [item, entry] : snapshot.items)
    {
        records = records && entry.record.Empty() && !entry.kind.Known();
        auto const listed = offersOf.find(item);
        offers = offers && entry.offers.auctions == (listed == offersOf.end() ? 0u : listed->second);
        for (OfferLine const& line : entry.offers.cheapest)
            offers = offers && model.live.count(line.id) == 1;
        auto const sold = model.salesOf.find(item);
        std::size_t const want = sold == model.salesOf.end() ? 0 : std::min<std::size_t>(sold->second, SALES_MAX);
        sample = sample && entry.typical.sample == want;
    }
    for (auto const& [item, n] : offersOf)
        offers = offers && snapshot.Find(item) != nullptr;
    for (auto const& [item, n] : model.salesOf)
        sample = sample && snapshot.Find(item) != nullptr;
    bool const counters =
        snapshot.sales == model.sales && snapshot.expiries == model.expiries && snapshot.cancels == model.cancels;
    return std::string(offers ? "" : "offers ") + (counters ? "" : "counters ") + (sample ? "" : "sample ") +
           (records ? "" : "records ");
}

// The first mismatch of a seeded stream, "" when none; the seed and step say where to replay it
std::string PlayStream(std::uint32_t seed, StreamFault fault)
{
    std::mt19937 rng(seed);
    Book book;
    StreamModel model;
    std::uint32_t nextId = 1;
    bool faulted = false;
    constexpr int STEPS = 3000;
    for (int step = 0; step < STEPS; ++step)
    {
        bool const faultedBefore = faulted;
        std::uint32_t const roll = rng() % 100;
        if (roll < 40 || model.live.empty())
        {
            std::uint32_t const item = 1000 + rng() % 6;
            std::uint32_t const count = 1 + rng() % 20;
            std::uint32_t const startBid = 5 + rng() % 50;
            std::uint32_t const buyout = rng() % 4 ? 10 + rng() % 5000 : 0;
            if (fault == StreamFault::KindedAdd && !faulted)
                book.Add(Auction(nextId, item, count, startBid, buyout), KindOf(4, 2, 25, 30));
            else if (fault != StreamFault::LostAdd || faulted)
                book.Add(Auction(nextId, item, count, startBid, buyout));
            faulted = faulted || fault == StreamFault::LostAdd || fault == StreamFault::KindedAdd;
            model.live[nextId++] = item;
        }
        else
        {
            auto const it = std::next(model.live.begin(), static_cast<std::ptrdiff_t>(rng() % model.live.size()));
            std::uint32_t const id = it->first;
            std::uint32_t const item = it->second;
            AuctionFacts const facts = Auction(id, item, 1 + rng() % 20, 10, 100 + rng() % 900);
            std::int64_t const at = NOW - static_cast<std::int64_t>(rng() % DAY);
            if (roll < 65)
            {
                if (fault == StreamFault::SaleAsCancel && !faulted)
                    book.Remove(id);
                else if (fault == StreamFault::StaleSale && !faulted)
                    book.Sale(Bought(facts, 9), NOW - 2 * WINDOW);
                else
                    book.Sale(Bought(facts, 9), at);
                faulted = faulted || fault == StreamFault::SaleAsCancel || fault == StreamFault::StaleSale;
                book.Remove(id);
                ++model.sales;
                ++model.salesOf[item];
            }
            else if (roll < 85)
            {
                book.Expire(facts);
                book.Remove(id);
                ++model.expiries;
            }
            else
            {
                book.Remove(id);
                ++model.cancels;
            }
            model.live.erase(it);
        }
        // Every tenth step on average, the last, and the step a fault went in (before a later event can mask it)
        bool const sampled = rng() % 10 == 0;
        if (sampled || faulted != faultedBefore || step + 1 == STEPS)
        {
            std::string const why = StreamMismatch(Take(book), model);
            if (!why.empty())
                return "seed " + std::to_string(seed) + " step " + std::to_string(step) + ": " + why;
        }
    }
    return "";
}

void CheckSeededStreams()
{
    for (std::uint32_t const seed : {20261125u, 1u, 77u, 4242u})
    {
        std::string const found = PlayStream(seed, StreamFault::None);
        Check(found.empty(), "seeded stream holds offers, counters and sample (" + found + ")");
    }
    Check(PlayStream(20261125u, StreamFault::SaleAsCancel).find("counters") != std::string::npos,
          "negative control: a sale fed as a bare Remove breaks the counters");
    Check(PlayStream(20261125u, StreamFault::LostAdd).find("offers") != std::string::npos,
          "negative control: a listing the book never saw breaks the offers");
    Check(PlayStream(20261125u, StreamFault::StaleSale).find("sample") != std::string::npos,
          "negative control: a sale outside the window breaks the sample");
    Check(PlayStream(20261125u, StreamFault::KindedAdd).find("records") != std::string::npos,
          "negative control: a listing given a kind feeds records");
}

// A book with `items` items of one kind (pooled) or of a kind each, each listed once for 24 h and expired unsold
Book ListedUnsold(KindKey kind, std::uint32_t items, bool pooled)
{
    Book book;
    for (std::uint32_t i = 0; i < items; ++i)
        book.Add(Auction(100 + i, 5000 + i, 1, 10, 20), pooled ? kind : KindKey{KIND_KNOWN | (0xFF0000u - i)});
    for (std::int64_t hour = 1; hour <= 24; ++hour)
        book.AccrueListingHours(NOW + hour * 3600, 3600, WINDOW);
    for (std::uint32_t i = 0; i < items; ++i)
    {
        book.Expire(Auction(100 + i, 5000 + i, 1, 10, 20));
        book.Remove(100 + i);
    }
    return book;
}

// AH5: the records (PLAN 3.3). Only offers of a known kind feed them: listing hours at each accrual (lots standing
// times the interval), a sale at its hook, to the item and its kind. They outlive the history's prune, are weighed with
// half the window as half-life and forgotten at last. Items of one kind listed and unsold leave the next one's
// chance at the start (AH.42: only its own record lowers it; control: read through the kind, it falls), and the
// kind's record decays
void CheckRecords()
{
    AuctionConfig const config;
    KindKey const green = KindOf(4, 2, 25, 30);
    Check(green.Known() && green == KindOf(4, 2, 29, 40) && !(green == KindOf(4, 2, 30, 30)) &&
              !(green == KindOf(4, 3, 25, 30)) && !(green == KindOf(2, 2, 25, 30)) &&
              !(KindOf(7, 1, 0, 25) == KindOf(7, 1, 25, 25)) && KindOf(7, 1, 0, 25) == KindOf(7, 1, 0, 29),
          "kind: class, quality and the required level's ten-level band; none required: the item level's, apart");

    Book plain;
    plain.Add(Auction(1, 100, 1, 10, 20));
    plain.AccrueListingHours(NOW, 3600, WINDOW);
    plain.Sale(Bought(Auction(1, 100, 1, 10, 20), 9), NOW);
    plain.Remove(1);
    Snapshot s = Take(plain);
    Check(Item(s, 100) && Item(s, 100)->record.Empty() && s.kinds.empty(),
          "no kind (a plain Add): neither the hours nor the sale feed a record");

    Book book;
    book.Add(Auction(1, 100, 1, 10, 20), green);
    book.Add(Auction(2, 100, 1, 10, 20), green);
    book.AccrueListingHours(NOW, 3600, WINDOW);
    book.Sale(Bought(Auction(1, 100, 1, 10, 20), 9), NOW);
    book.Remove(1);
    s = Take(book);
    ItemEntry const* e = Item(s, 100);
    Record const kind = s.KindRecord(green);
    Check(e && e->kind == green && Near(e->record.hours, 2.0) && Near(e->record.sales, 1.0) && Near(kind.hours, 2.0) &&
              Near(kind.sales, 1.0),
          "two lots standing an hour: 2 lot hours, the sale 1 lot, to the item and its kind");
    double const halfHour = std::exp2(-1800.0 / static_cast<double>(WINDOW / 2));
    book.AccrueListingHours(NOW + 1800, 1800, WINDOW);
    s = Take(book, NOW + 1800);
    e = Item(s, 100);
    Check(e && Near(e->record.hours, 2.0 * halfHour + 0.5) && Near(e->record.sales, halfHour),
          "half an hour later: the sold lot adds no hours, the one left half an hour; both weighed by the half-life");
    book.Expire(Auction(2, 100, 1, 10, 20));
    book.Remove(2);
    s = Take(book, NOW + 2 * WINDOW);
    e = Item(s, 100);
    Check(e && e->typical.sample == 0 && e->offers.auctions == 0 &&
              Near(e->record.hours, (2.0 * halfHour + 0.5) * std::exp2(-4.0 + 1800.0 / (WINDOW / 2))),
          "the record outlives the history's prune, weighed 1/16 two windows on");
    s = Take(book, NOW + 20 * WINDOW);
    Check(!Item(s, 100) && s.kinds.empty(), "forgotten 40 half-lives on: the item and its kind go");

    constexpr std::uint32_t ITEMS = 20;
    std::int64_t const ended = NOW + 24 * 3600;
    auto nextOf = [&](Book& listed, std::int64_t at) { return Take(listed, at).EvidenceOf(6000, green); };
    Book pooled = ListedUnsold(green, ITEMS, true);
    Evidence const next = nextOf(pooled, ended);
    double const chance = AuctionRules::SaleChance(next.item, 24.0, config);
    // The rule before AH.42: the kind's rate, its unsold hours counted, as the next item's prior
    double const startRate = std::log(2.0) / 24.0;
    double const throughKind = 1.0 - std::exp(-24.0 * (next.kind.sales + 48.0 * startRate) / (next.kind.hours + 48.0));
    std::cout << "records: after " << ITEMS << " unsold 24 h listings of one kind its record holds " << next.kind.hours
              << " lot hours; the next item's chance " << chance << " (read through the kind: " << throughKind << ")\n";
    Check(next.kind.hours > 0.0 && chance == 0.5,
          "N items of one kind listed once and unsold: the kind's record holds their hours, the next item's chance "
          "stays at the start (AH.42: only its own record lowers it)");
    Check(throughKind < 0.5, "control: read through the kind, as before AH.42, the same record lowers it (caught)");
    double last = next.kind.hours;
    bool decays = true;
    for (std::int64_t const later : {WINDOW, 3 * WINDOW, 6 * WINDOW})
    {
        double const now = nextOf(pooled, ended + later).kind.hours;
        decays = decays && now < last;
        last = now;
    }
    Check(decays && nextOf(pooled, ended + 40 * WINDOW).kind.Empty(),
          "left alone the kind's record decays, and is gone once forgotten");
}

// The records' store and feed (AH6): a round trip, a clock that went back, rows of no scope, what makes a save due, a
// failed load, and the wa-index case's numbers (the seam's 48 listing hours and one sale)
bool SameRecordRows(std::vector<RecordRow> const& a, std::vector<RecordRow> const& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].scope != b[i].scope || a[i].id != b[i].id || a[i].sales != b[i].sales || a[i].hours != b[i].hours ||
            a[i].time != b[i].time)
            return false;
    return true;
}

void CheckRecordStore()
{
    AuctionConfig const config;
    KindKey const green = KindOf(4, 2, 25, 30);
    KindKey const grey = KindOf(15, 0, 0, 5);

    // Round trip: a sold item, a listed one, one only credited by the seam, one listed without a kind
    Book a;
    a.LoadHistory({}, NOW - DAY, WINDOW);
    a.Add(Auction(1, 100, 1, 10, 20), green);
    a.Add(Auction(2, 101, 1, 10, 20), grey);
    a.Add(Auction(3, 102, 1, 10, 20));
    a.AccrueListingHours(NOW - DAY, 3600, WINDOW);
    a.Sale(Bought(Auction(1, 100, 1, 10, 20), 9), NOW - DAY / 2);
    a.Remove(1);
    a.CreditListing(103, green, 5.0, NOW - DAY / 4, WINDOW);
    std::vector<RecordRow> const rows = a.ExportRecords();
    Check(rows.size() == 5 && rows[0].scope == RECORD_ITEM && rows[0].id == 100 && rows[1].id == 101 &&
              rows[2].id == 103 && rows[3].scope == RECORD_KIND && rows[3].id == green.code && rows[4].id == grey.code,
          "export: the three items' records in id order, then the two kinds'; an item without a kind has none");
    Book b;
    Check(b.LoadRecords(rows, NOW) == 5, "import: every row taken");
    b.LoadHistory(a.ExportHistory(), NOW, WINDOW);
    Snapshot const sa = Take(a);
    Snapshot const sb = Take(b);
    bool same = true;
    for (std::uint32_t const item : {100u, 101u, 103u})
        same = same && Item(sa, item) && Item(sb, item) &&
               Near(Item(sa, item)->record.sales, Item(sb, item)->record.sales) &&
               Near(Item(sa, item)->record.hours, Item(sb, item)->record.hours);
    for (KindKey const kind : {green, grey})
        same = same && Near(sa.KindRecord(kind).sales, sb.KindRecord(kind).sales) &&
               Near(sa.KindRecord(kind).hours, sb.KindRecord(kind).hours);
    Check(same && Near(Item(sb, 103)->record.hours, 5.0 * std::exp2(-0.25 * DAY / (WINDOW / 2))),
          "round trip: the same records, weighed on from their times");
    Check(!Item(sb, 103)->kind.Known() && Item(sb, 103)->offers.auctions == 0,
          "an item only loaded keeps its record through the history's prune, with no kind until an add");
    Check(SameRecordRows(rows, b.ExportRecords()) && !b.SaveDue(), "the import exports the same rows and is clean");
    std::vector<RecordRow> changed = rows;
    changed[0].hours += 1.0;
    Book c;
    c.LoadRecords(changed, NOW);
    Check(!Near(Take(c).Find(100)->record.hours, Item(sa, 100)->record.hours),
          "a changed row gives another record (the comparison can fail)");

    // A clock that went back: a record weighed to a later time is set to now, and decays from now on
    Book future;
    future.LoadRecords({{RECORD_KIND, green.code, 0.0, 10.0, NOW + DAY}}, NOW);
    future.LoadHistory({}, NOW, WINDOW);
    Check(
        Near(Take(future, NOW + WINDOW / 2).KindRecord(green).hours, 5.0) && future.RecordsDirty() && future.SaveDue(),
        "a record of a future time: set to now (half of it half a window on), the table due a rewrite");
    Book bad;
    Check(bad.LoadRecords({{7, 100, 1.0, 1.0, NOW},
                           {RECORD_KIND, 12, 1.0, 1.0, NOW},
                           {RECORD_ITEM, 0, 1.0, 1.0, NOW},
                           {RECORD_ITEM, 100, 1.0, -1.0, NOW}},
                          NOW) == 0 &&
              bad.RecordsDirty() && Take(bad).items.empty() && Take(bad).kinds.empty(),
          "rows of no scope, no kind, no item or a negative value: skipped, the table due a rewrite");

    // What makes a save due: a record fed, not an offer of no kind; one save clears both
    Book d;
    d.LoadHistory({}, NOW, WINDOW);
    d.Add(Auction(1, 100, 1, 10, 20));
    d.AccrueListingHours(NOW + 60, 60, WINDOW);
    Check(!d.SaveDue(), "an accrual over an offer of no kind: nothing to save");
    d.Add(Auction(2, 101, 1, 10, 20), green);
    d.AccrueListingHours(NOW + 120, 60, WINDOW);
    Check(d.SaveDue() && d.RecordsDirty() && !d.HistoryDirty(),
          "an accrual over a kinded offer: the records due a save");
    d.MarkHistorySaved();
    Check(!d.SaveDue(), "saved: nothing due");
    d.CreditListing(102, green, 1.0, NOW + 180, WINDOW);
    Check(d.SaveDue() && d.RecordsDirty(), "a credit: due");
    d.MarkHistorySaved();
    d.CreditListing(102, KindKey{}, 1.0, NOW + 240, WINDOW);
    d.CreditListing(102, green, 0.0, NOW + 240, WINDOW);
    Check(!d.SaveDue(), "a credit without a kind or hours does nothing");
    d.Sale(Bought(Auction(2, 101, 1, 10, 20), 9), NOW + 300);
    d.Remove(2);
    Check(d.SaveDue() && d.RecordsDirty() && d.HistoryDirty(), "a kinded sale: history and records due");

    // A failed load: the session's records still change, nothing is ever due
    Book f;
    f.LoadFailed();
    f.Add(Auction(1, 100, 1, 10, 20), green);
    f.AccrueListingHours(NOW, 3600, WINDOW);
    f.CreditListing(101, green, 2.0, NOW, WINDOW);
    Check(f.RecordsDirty() && !f.SaveDue() && !Take(f).KindRecord(green).Empty(),
          "a failed load: the records fill, no save may overwrite the stored rows");

    // The wa-index case: 48 listing hours by the seam, then one stand-in buyout, to the item and its kind
    Book g;
    g.LoadHistory({}, NOW, WINDOW);
    g.CreditListing(200, green, 48.0, NOW, WINDOW);
    g.Add(Auction(10, 200, 1, 10, 20), green);
    g.Sale(Bought(Auction(10, 200, 1, 10, 20), 9), NOW);
    g.Remove(10);
    Evidence const evidence = Take(g).EvidenceOf(200, green);
    double const start = std::log(2.0) / 24.0;
    double const itemRate = (1.0 + 48.0 * start) / (48.0 + 48.0);
    bool closed = config.ChanceEvenHours == 24 && config.ChanceItemPriorHours == 48;
    std::cout << "records: seam 48 h plus one sale, chance at 12/24/48 h:";
    for (double const hours : {12.0, 24.0, 48.0})
    {
        double const p = AuctionRules::SaleChance(evidence.item, hours, config);
        closed = closed && Near(p, 1.0 - std::exp(-itemRate * hours));
        std::cout << " " << std::lround(p * 1000.0);
    }
    std::cout << " permille\n";
    Check(closed && Near(evidence.item.hours, 48.0) && Near(evidence.item.sales, 1.0) &&
              Near(evidence.kind.hours, 48.0) &&
              std::lround(1000.0 * AuctionRules::SaleChance(evidence.item, 12.0, config)) == 258 &&
              std::lround(1000.0 * AuctionRules::SaleChance(evidence.item, 24.0, config)) == 449 &&
              std::lround(1000.0 * AuctionRules::SaleChance(evidence.item, 48.0, config)) == 697,
          "the case's records: 48 h and 1 sale on item and kind, 258 / 449 / 697 permille at 12 / 24 / 48 h (the "
          "item's own record, AH.42)");
    Evidence unsold = evidence;
    unsold.item.sales = 0.0;
    Check(AuctionRules::SaleChance(unsold.item, 24.0, config) < AuctionRules::SaleChance(evidence.item, 24.0, config),
          "control: without the sale the chance is lower (caught)");
}

// The least line cost per unit of a need among the buyout lines (excess units worth nothing): a fraction cost/covered
std::pair<std::uint64_t, std::uint64_t> BestPerUnit(std::vector<OfferLine> const& lines, std::uint32_t need)
{
    std::pair<std::uint64_t, std::uint64_t> best{0, 0};
    for (OfferLine const& line : lines)
    {
        std::uint64_t const covered = std::min(std::max<std::uint32_t>(line.count, 1), need);
        if (line.buyout && (!best.second || line.buyout * best.second < best.first * covered))
            best = {line.buyout, covered};
    }
    return best;
}

// The short list keeps a smaller lot that costs a line less (WA4a): six 20-stacks at 15 a unit crowd the cheapest five
// by unit; the 4-stack at 72 and the 10-stack at 250 stay, as no larger lot undercuts them; the dearer 4-stack, the
// sixth 20-stack (the same lot as the first) and the lot without a buyout do not
void CheckLotFrontier()
{
    std::vector<OfferLine> all;
    for (std::uint32_t i = 1; i <= 6; ++i)
        all.push_back(Auction(i, 900, 20, 100, 300));
    all.push_back(Auction(7, 900, 4, 50, 72));
    all.push_back(Auction(8, 900, 4, 50, 80));
    all.push_back(Auction(9, 900, 10, 100, 250));
    all.push_back(Auction(10, 900, 3, 10, 0));
    Book book;
    for (OfferLine const& line : all)
        book.Add(line);
    Snapshot const s = Take(book);
    ItemEntry const* e = Item(s, 900);
    std::vector<std::uint32_t> ids;
    if (e)
        for (OfferLine const& line : e->offers.cheapest)
            ids.push_back(line.id);
    Check(ids == std::vector<std::uint32_t>{1, 2, 3, 4, 5, 7, 9},
          "the cheapest five by unit, then the lots no larger lot undercuts, in unit order");
    std::vector<OfferLine> const listed = e ? e->offers.cheapest : std::vector<OfferLine>{};
    std::vector<OfferLine> const unitFive(listed.begin(), listed.begin() + std::min(listed.size(), OFFER_LINES_MAX));
    bool same = true;
    for (std::uint32_t const need : {1u, 4u, 7u, 10u, 20u})
        same = same && BestPerUnit(listed, need) == BestPerUnit(all, need);
    Check(same, "for needs of 1 to 20 the list's best line cost per unit is the whole book's");
    Check(BestPerUnit(unitFive, 4) != BestPerUnit(all, 4),
          "control: the cheapest five by unit miss the 4-stack a need of 4 buys for 72 (caught)");
}
// AH8 (PLAN 3.4): the standing price, the typical price of an item without a recent sale
constexpr std::int64_t STANDING = 3600;

AuctionFacts ListedAt(AuctionFacts facts, std::int64_t added)
{
    facts.added = added;
    return facts;
}

// A publication as the server's: the standing pass, the window, the fill
Snapshot Publish(Book& book, std::int64_t now)
{
    book.TakeStanding(now, STANDING);
    return Take(book, now);
}

TypicalPrice TypicalOf(Snapshot const& snapshot, std::uint32_t item)
{
    ItemEntry const* entry = snapshot.Find(item);
    return entry ? entry->typical : TypicalPrice{};
}

void CheckStanding()
{
    // After the standing time and not before: the stack's unit buyout; a lot without a buyout sets none
    Book book;
    book.Add(ListedAt(Auction(1, 1000, 4, 100, 400), NOW));  // unit 100
    book.Add(ListedAt(Auction(2, 1000, 1, 10, 0), NOW - DAY));
    TypicalPrice t = TypicalOf(Take(book, NOW + STANDING), 1000);
    Check(t.unitPrice == 0 && t.basis == PriceBasis::None, "standing: without the pass no price (the older tests)");
    t = TypicalOf(Publish(book, NOW + STANDING - 1), 1000);
    Check(t.unitPrice == 0 && t.basis == PriceBasis::None,
          "standing: a second short of the standing time no price; a lot without a buyout sets none");
    t = TypicalOf(Publish(book, NOW + STANDING), 1000);
    Check(t.unitPrice == 100 && t.basis == PriceBasis::Offers && t.sample == 0 && t.weight == 0.0,
          "standing: at the standing time the stack's unit buyout 100, basis offers, no sale counted");

    // A cheaper lot not yet stood leaves the price; a lot that came and went inside the standing time leaves none;
    // control: the same lot kept takes over once it stood
    book.Add(ListedAt(Auction(3, 1000, 1, 10, 60), NOW + STANDING));
    t = TypicalOf(Publish(book, NOW + STANDING + 60), 1000);
    Check(t.unitPrice == 100, "standing: a cheaper lot not yet stood leaves the price at 100");
    Book flash;
    flash.Add(ListedAt(Auction(10, 1001, 1, 10, 60), NOW));
    flash.Add(ListedAt(Auction(11, 1002, 1, 10, 60), NOW));
    for (std::int64_t at = NOW; at <= NOW + 2 * STANDING; at += 60)
    {
        if (at == NOW + STANDING - 60)
            flash.Remove(10);
        Publish(flash, at);
    }
    Snapshot const flashed = Take(flash, NOW + 2 * STANDING);
    Check(TypicalOf(flashed, 1001).unitPrice == 0 && !flash.History(1001),
          "standing: a lot that came and went inside the standing time leaves no price");
    Check(TypicalOf(flashed, 1002).unitPrice == 60 && TypicalOf(flashed, 1002).basis == PriceBasis::Offers,
          "standing: control: the same lot kept has its price (caught)");
    t = TypicalOf(Publish(book, NOW + 2 * STANDING), 1000);
    Check(t.unitPrice == 60, "standing: the cheaper lot takes over once it stood");

    // The price outlives its offers by the window and no longer; control: a lot still standing renews it
    Book gone;
    Book stays;
    for (Book* each : {&gone, &stays})
    {
        each->Add(ListedAt(Auction(20, 1003, 1, 10, 250), NOW));
        Publish(*each, NOW + STANDING);
    }
    gone.Remove(20);
    std::int64_t const seen = NOW + STANDING;
    t = TypicalOf(Publish(gone, seen + DAY), 1003);
    Check(t.unitPrice == 250 && t.basis == PriceBasis::Offers, "standing: the price stays after its offer went");
    t = TypicalOf(Publish(gone, seen + WINDOW), 1003);
    Check(t.unitPrice == 250 && gone.History(1003) && gone.History(1003)->standing.time == seen,
          "standing: at the window's edge the price stays with the time it was last seen");
    t = TypicalOf(Publish(gone, seen + WINDOW + 1), 1003);
    Check(t.unitPrice == 0 && t.basis == PriceBasis::None && !gone.History(1003),
          "standing: a second past the window the price and the item are gone");
    t = TypicalOf(Publish(stays, seen + WINDOW + 1), 1003);
    Check(t.unitPrice == 250, "standing: control: a lot still standing keeps the price past the window (caught)");

    // Sales come first; once they leave the window the standing price is back
    Book both;
    both.Add(ListedAt(Auction(30, 1004, 1, 10, 300), NOW));
    Publish(both, NOW + STANDING);
    both.Sale(Bought(Auction(31, 1004, 1, 10, 500), 9), NOW + STANDING);
    both.Remove(31);
    t = TypicalOf(Publish(both, NOW + STANDING + 60), 1004);
    Check(t.unitPrice == 500 && t.basis == PriceBasis::Sales && t.sample == 1, "standing: a recent sale comes first");
    t = TypicalOf(Publish(both, NOW + STANDING + WINDOW + 1), 1004);
    Check(t.unitPrice == 300 && t.basis == PriceBasis::Offers && t.sample == 0,
          "standing: the sale gone from the window, the standing price is back");

    // Save and load keep it: one row per item, Count 1, AuctionId 0
    Book saved;
    saved.Add(ListedAt(Auction(40, 1005, 5, 10, 1000), NOW));
    Publish(saved, NOW + STANDING);
    std::vector<HistoryRow> const rows = saved.ExportHistory();
    Check(rows.size() == 1 && rows[0].item == 1005 && rows[0].kind == HISTORY_STANDING &&
              rows[0].time == NOW + STANDING && rows[0].unitPrice == 200 && rows[0].count == 1 &&
              rows[0].auctionId == 0,
          "standing store: the export writes one standing row");
    Book loaded;
    HistoryCounts const counts = loaded.LoadHistory(rows, NOW + STANDING + 60, WINDOW);
    Check(counts.standing == 1 && counts.items == 1 && counts.sales == 0 && !loaded.HistoryDirty(),
          "standing store: the load counts it, the table clean");
    Check(SameTypical(Take(saved, NOW + STANDING + 60), Take(loaded, NOW + STANDING + 60), 1005) &&
              TypicalOf(Take(loaded, NOW + STANDING + 60), 1005).basis == PriceBasis::Offers &&
              SameRows(rows, loaded.ExportHistory()),
          "standing store: the round trip gives the same typical price and rows");

    // An expired row is dropped, the edge kept, the later of two rows wins in any order, a future one is set to now, a
    // row of no known kind or no price is skipped; each leaves the table due a rewrite
    std::vector<HistoryRow> const stored = {
        {1010, HISTORY_STANDING, NOW - WINDOW - 1, 70, 1, 0},
        {1011, HISTORY_STANDING, NOW - WINDOW, 80, 1, 0},
        {1012, HISTORY_STANDING, NOW - 50, 95, 1, 0},
        {1012, HISTORY_STANDING, NOW - 100, 90, 1, 0},
        {1013, HISTORY_STANDING, NOW + 500, 99, 1, 0},
        {1014, 3, NOW, 5, 1, 0},
        {1015, HISTORY_STANDING, NOW, 0, 1, 0},
    };
    Book odd;
    HistoryCounts const oddCounts = odd.LoadHistory(stored, NOW, WINDOW);
    Snapshot const oddSnapshot = Take(odd, NOW);
    Check(!odd.History(1010) && TypicalOf(oddSnapshot, 1011).unitPrice == 80,
          "standing store: older than the window dropped, the edge kept");
    Check(TypicalOf(oddSnapshot, 1012).unitPrice == 95 && odd.History(1013) &&
              odd.History(1013)->standing.time == NOW && !odd.History(1014) && !odd.History(1015),
          "standing store: the later row wins, a future row set to now, unknown kind and no price skipped");
    Check(oddCounts.standing == 3 && odd.HistoryDirty(), "standing store: three kept, the table due a rewrite");
}

// An offer carries its item's random property id (gear plan WG6): read back from a snapshot, kept through a
// refresh, replaced by a new add
void CheckSuffix()
{
    Book book;
    auto add = [&book](std::uint32_t id, std::uint32_t buyout, std::int32_t randomPropertyId)
    {
        AuctionFacts facts = Auction(id, 1100, 1, 10, buyout);
        facts.randomPropertyId = randomPropertyId;
        book.Add(facts);
    };
    auto idOf = [](Snapshot const& snapshot, std::uint32_t auction) -> std::int32_t
    {
        if (ItemEntry const* entry = Item(snapshot, 1100))
            for (OfferLine const& offer : entry->offers.cheapest)
                if (offer.id == auction)
                    return offer.randomPropertyId;
        return 999999;  // not listed
    };
    add(60, 500, -41);
    add(61, 600, 1203);
    add(62, 700, 0);
    Snapshot const first = Take(book);
    Check(idOf(first, 60) == -41 && idOf(first, 61) == 1203 && idOf(first, 62) == 0,
          "suffix: each offer gives its own random property id back, negative, positive and none");
    book.Refresh(
        [](AuctionFacts& facts)
        {
            facts.bid = 20;
            facts.bidder = 5;
            return true;
        });
    Snapshot const refreshed = Take(book);
    Check(idOf(refreshed, 60) == -41 && idOf(refreshed, 61) == 1203 && idOf(refreshed, 62) == 0,
          "suffix: a refresh that changes the bid keeps the ids");
    add(60, 500, -7);
    Snapshot const again = Take(book);
    Check(idOf(again, 60) == -7 && idOf(again, 61) == 1203, "suffix: the same auction added again replaces its id");
}
// The two memories (AH26): after a price step the short memory follows it and the long one lags; without a step both
// read the same; a step older than half the window moves the long one too; without a recent sale the short memory
// is the long one
void CheckMemories()
{
    // A sale every 6 hours for 6 days, at 100 before the step and at `after` once the sale is younger than stepAge
    auto play = [](Book& book, std::uint32_t item, std::uint32_t after, std::int64_t stepAge)
    {
        std::uint32_t id = item * 1000;
        for (std::int64_t age = 6 * DAY; age >= 0; age -= 6 * 3600)
        {
            std::uint32_t const unit = age < stepAge ? after : 100;
            AuctionFacts const facts = Bought(Auction(++id, item, 1, unit, unit), 1);
            book.Sale(facts, NOW - age);
            book.Remove(facts.id);
        }
    };
    Book book;
    play(book, 1201, 200, 21 * 3600);
    play(book, 1202, 100, 21 * 3600);
    play(book, 1203, 50, 21 * 3600);
    play(book, 1204, 200, 5 * DAY);
    AuctionFacts const old = Bought(Auction(1205001, 1205, 1, 300, 300), 1);
    book.Sale(old, NOW - 3 * DAY);
    book.Remove(old.id);
    book.Add(Auction(1206001, 1206, 1, 10, 40));
    Snapshot const s = Take(book);
    ItemEntry const* up = Item(s, 1201);
    ItemEntry const* flat = Item(s, 1202);
    ItemEntry const* down = Item(s, 1203);
    ItemEntry const* settled = Item(s, 1204);
    ItemEntry const* quiet = Item(s, 1205);
    ItemEntry const* unsold = Item(s, 1206);
    Check(up && up->recent.unitPrice == 200 && up->typical.unitPrice == 100,
          "memories: after a step up the short memory follows it, the long one lags");
    Check(down && down->recent.unitPrice == 50 && down->typical.unitPrice == 100,
          "memories: after a step down the short memory follows it, the long one lags");
    Check(flat && flat->recent.unitPrice == 100 && flat->typical.unitPrice == 100,
          "memories: without a step both read the same (control)");
    Check(up && up->recent.sample == 8 && up->typical.sample == 25 && up->recent.basis == PriceBasis::Sales,
          "memories: the short memory counts the sales of its own window");
    Check(settled && settled->typical.unitPrice == 200,
          "memories: a step older than half the window moves the long one");
    Check(quiet && quiet->recent.unitPrice == 300 && quiet->recent.sample == quiet->typical.sample &&
              quiet->recent.basis == PriceBasis::Sales,
          "memories: without a recent sale the short memory is the long one");
    Check(unsold && unsold->recent.basis == PriceBasis::None && !unsold->recent.unitPrice,
          "memories: without any sale or standing price neither memory has a price");
    Evidence const evidence = s.EvidenceOf(1201, {});
    Check(evidence.recent.unitPrice == 200 && evidence.typical.unitPrice == 100, "memories: the evidence carries both");
}

// The publish's cost (AH26): a large seeded book taken again and again. Prints the fastest take, so a change to the
// index's rules is timed before and after; checks only that every item is published
// EC39: the asks left unbought. The visit's rule (AuctionRules::IsUnmetAsk) counts a skip with no offer or none within
// the limit; a buy, a bid, a budget or bid_cap skip, a flipper's resale line and a lost race leave no mark (controls).
// The book keeps the newest UNMET_ASKS_MAX per item within the unmet window and publishes them newest first; when the
// asks stop the record falls back to empty and an item with nothing else leaves the book
void CheckUnmetAsks()
{
    using AuctionRules::BuyChoice;
    using AuctionRules::BuyKind;
    using AuctionRules::IsUnmetAsk;
    using AuctionRules::LineOwner;
    using AuctionWords::Reason;
    auto const skip = [](Reason reason) { return BuyChoice{BuyKind::Skip, 0, 0, reason}; };
    Check(IsUnmetAsk(skip(Reason::NoOffer), LineOwner::Use, false), "unmet: a no_offer skip is an ask left unbought");
    Check(IsUnmetAsk(skip(Reason::OverCeiling), LineOwner::Bag, false), "unmet: an over_ceiling skip is one");
    Check(IsUnmetAsk(skip(Reason::OverLimit), LineOwner::Gear, false), "unmet: an over_limit skip is one");
    Check(!IsUnmetAsk(skip(Reason::Budget), LineOwner::Use, false), "unmet control: a budget skip leaves no mark");
    Check(!IsUnmetAsk(skip(Reason::BidCap), LineOwner::Use, false), "unmet control: a bid_cap skip leaves no mark");
    Check(!IsUnmetAsk(BuyChoice{BuyKind::Buyout, 500, 1, Reason::UnderCeiling}, LineOwner::Use, false),
          "unmet control: a bought ask leaves no mark");
    Check(!IsUnmetAsk(BuyChoice{BuyKind::Bid, 500, 1, Reason::OverCeiling}, LineOwner::Use, false),
          "unmet control: a bid leaves no mark");
    Check(!IsUnmetAsk(skip(Reason::OverCeiling), LineOwner::Resale, false),
          "unmet control: a flipper's resale line leaves no mark");
    Check(!IsUnmetAsk(skip(Reason::NoOffer), LineOwner::SaleInput, false),
          "unmet control: an input to make for sale leaves no mark");
    Check(IsUnmetAsk(skip(Reason::NoOffer), LineOwner::Buff, false), "unmet: a buff nobody offers is an ask");
    Check(!IsUnmetAsk(skip(Reason::NoOffer), LineOwner::Use, true), "unmet control: a lost race leaves no mark");

    // The verdicts as ChooseBuy gives them: an empty house, an offer over the ceiling, one within it (bought), one
    // the purse cannot pay
    AuctionRules::BuyInput buyer;
    buyer.ceilingPerUnit = 1000;
    buyer.spendable = 100000;
    buyer.now = NOW;
    AuctionRules::OfferInput offer;
    offer.line = Auction(1, 600, 1, 800, 900);
    Check(IsUnmetAsk(AuctionRules::ChooseBuy({}, buyer), LineOwner::Use, false), "unmet: an empty house is an ask");
    AuctionRules::BuyInput low = buyer;
    low.ceilingPerUnit = 500;
    Check(IsUnmetAsk(AuctionRules::ChooseBuy({offer}, low), LineOwner::Use, false),
          "unmet: an offer over the ceiling is an ask");
    Check(!IsUnmetAsk(AuctionRules::ChooseBuy({offer}, buyer), LineOwner::Use, false),
          "unmet control: an offer within the ceiling is bought");
    AuctionRules::BuyInput poor = buyer;
    poor.spendable = 100;
    Check(!IsUnmetAsk(AuctionRules::ChooseBuy({offer}, poor), LineOwner::Use, false),
          "unmet control: an offer the purse cannot pay leaves no mark");
    Check(
        AuctionRules::UnmetLimitEach(1000, 700, true) == 700 && AuctionRules::UnmetLimitEach(1000, 700, false) == 1000,
        "unmet: the limit is the ceiling, with demand at most the drawn limit");

    // The book
    Book book;
    std::int64_t const unmetWindow = UnmetWindow(WINDOW);
    book.Ask({601, 400, 2, NOW - 30});
    book.Ask({601, 650, 1, NOW - 10});
    book.Ask({0, 400, 1, NOW});    // no item
    book.Ask({602, 400, 0, NOW});  // no unit
    Snapshot snapshot = Take(book);
    ItemEntry const* asked = Item(snapshot, 601);
    Check(asked && asked->unmet.asks == 2 && asked->unmet.units == 3 && asked->unmet.topLimit == 650 &&
              asked->unmet.limits.size() == 2 && asked->unmet.limits.front() == 650,
          "unmet: two asks published with their units and limits, newest first");
    Check(asked && asked->offers.auctions == 0 && asked->record.Empty(), "unmet: an ask feeds no offer and no record");
    Check(!Item(snapshot, 602) && !snapshot.Find(0), "unmet control: an ask without an item or a unit is none");
    Book other;
    other.Add(Auction(7, 603, 1, 100, 200), KindOf(7, 1, 0, 10));
    other.Sale(Bought(Auction(7, 603, 1, 100, 200), 99), NOW - 5);
    Snapshot const sold = Take(other);
    Check(Item(sold, 603) && Item(sold, 603)->unmet.Empty(), "unmet control: a sale leaves no ask");
    Check(book.ExportRecords().empty(), "unmet: the asks are no stored record (windowed memory, rebuilt by visits)");

    for (std::uint32_t i = 0; i < UNMET_ASKS_MAX + 4; ++i)
        book.Ask({604, 100 + i, 1, NOW - 100 + i});
    snapshot = Take(book);
    ItemEntry const* capped = Item(snapshot, 604);
    Check(capped && capped->unmet.asks == UNMET_ASKS_MAX && capped->unmet.limits.front() == 100 + UNMET_ASKS_MAX + 3 &&
              capped->unmet.limits.back() == 104,
          "unmet: an item keeps the newest UNMET_ASKS_MAX asks");

    // EC53: the asks price an item for every seller while no offer answers them. A lot at their median limit answers
    // them, so the price can fall again; a dearer lot, or fewer units than asked, does not; without asks nothing
    ItemEntry wanted;
    wanted.typical = {6, 9, 9.0};
    Check(!Market::OpenAsksEach(&wanted) && !Market::OpenAsksEach(nullptr), "asks price: none without asks");
    wanted.unmet = {3, 3, 40, {40, 20, 10}};
    Check(Market::OpenAsksEach(&wanted) == 20 && !Market::AsksPriceEach(&wanted),
          "asks price: the asks' median limit, of an item that sold too (control: a made lot's own reading stops at a "
          "sale)");
    wanted.offers.auctions = 1;
    wanted.offers.units = 3;
    wanted.offers.cheapestUnitBuyout = 21;
    Check(Market::OpenAsksEach(&wanted) == 20, "asks price: a dearer lot answers no ask");
    wanted.offers.cheapestUnitBuyout = 20;
    Check(!Market::OpenAsksEach(&wanted), "asks price: a lot at their median limit answers them, the price is free");
    wanted.offers.units = 2;
    Check(Market::OpenAsksEach(&wanted) == 20, "asks price: two units answer not three");

    snapshot = Take(book, NOW + unmetWindow - 20);
    Check(Item(snapshot, 601) && Item(snapshot, 601)->unmet.asks == 1, "unmet: an ask past the unmet window leaves");
    snapshot = Take(book, NOW + unmetWindow + 1);
    Check(!Item(snapshot, 601) && !Item(snapshot, 604), "unmet: when the asks stop the record falls back to empty");
    Book seen;
    seen.Ask({605, 300, 1, NOW - unmetWindow - 1});
    Snapshot unpruned;
    seen.Fill(unpruned, NOW, WINDOW);
    Check(Item(unpruned, 605) && Item(unpruned, 605)->unmet.Empty(), "unmet: a fill reads only the unmet window");

    // EC47: one buyer is one ask, its purchase ends it
    Book buyers;
    buyers.Ask({606, 400, 2, NOW - 40, 7});
    buyers.Ask({606, 500, 1, NOW - 30, 8});
    buyers.Ask({606, 450, 3, NOW - 20, 7});  // buyer 7 again: replaces its first
    buyers.Ask({607, 300, 1, NOW - 20, 7});  // another item: its own ask
    snapshot = Take(buyers);
    ItemEntry const* repeated = Item(snapshot, 606);
    Check(repeated && repeated->unmet.asks == 2 && repeated->unmet.units == 4 &&
              repeated->unmet.limits.front() == 450 && repeated->unmet.limits.back() == 500 && Item(snapshot, 607) &&
              Item(snapshot, 607)->unmet.asks == 1,
          "unmet: one buyer's repeated skips are one ask, with its newest limit, units and time");
    Book anonymous;
    anonymous.Ask({606, 400, 2, NOW - 40});
    anonymous.Ask({606, 450, 3, NOW - 20});
    snapshot = Take(anonymous);
    Check(Item(snapshot, 606) && Item(snapshot, 606)->unmet.asks == 2 && Item(snapshot, 606)->unmet.units == 5,
          "unmet control: asks without a buyer are each counted (the record before EC47, the fixture's asks)");
    buyers.Served(606, 9);  // a buyer without an ask
    buyers.Served(608, 7);  // an item without asks
    snapshot = Take(buyers);
    Check(Item(snapshot, 606) && Item(snapshot, 606)->unmet.asks == 2 && !Item(snapshot, 608),
          "unmet control: a purchase by a buyer without an ask, or of an item without asks, ends none");
    buyers.Served(606, 7);
    buyers.Served(606, 0);  // no buyer: ends none
    snapshot = Take(buyers);
    Check(Item(snapshot, 606) && Item(snapshot, 606)->unmet.asks == 1 &&
              Item(snapshot, 606)->unmet.limits.front() == 500 && Item(snapshot, 607) &&
              Item(snapshot, 607)->unmet.asks == 1,
          "unmet: a purchase removes its buyer's ask of the item; the other buyer's and its other item's stay");
    buyers.Served(606, 8);
    snapshot = Take(buyers);
    Check(!Item(snapshot, 606) || Item(snapshot, 606)->unmet.Empty(),
          "unmet: once every buyer bought the item, it has no ask left");
}

void TimePublish()
{
    constexpr std::uint32_t ITEMS = 4000;
    constexpr int ROUNDS = 15;
    Book book;
    std::mt19937 rng(26);
    std::uint32_t id = 0;
    for (std::uint32_t item = 1; item <= ITEMS; ++item)
    {
        for (std::size_t sale = 0; sale < SALES_MAX; ++sale)
        {
            std::uint32_t const unit = 100 + rng() % 900;
            AuctionFacts const facts = Bought(Auction(++id, item, 1 + rng() % 5, unit, unit), 1);
            book.Sale(facts, NOW - static_cast<std::int64_t>(rng() % WINDOW));
            book.Remove(facts.id);
        }
        for (int offer = 0; offer < 4; ++offer)
        {
            std::uint32_t const unit = 100 + rng() % 900;
            book.Add(Auction(++id, item, 1 + rng() % 5, unit, unit * 2), KindOf(7, 1, 0, item % 80));
        }
    }
    double best = 0.0;
    std::size_t published = 0;
    for (int round = 0; round < ROUNDS; ++round)
    {
        auto const start = std::chrono::steady_clock::now();
        Snapshot const snapshot = Take(book);
        double const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        published = snapshot.items.size();
        if (!round || ms < best)
            best = ms;
    }
    Check(published == ITEMS, "timer: every item of the timed book is published");
    std::cout << "auction-index: publish of " << ITEMS << " items with " << SALES_MAX << " sales each: best " << best
              << " ms of " << ROUNDS << "\n";
}
}  // namespace

int main()
{
    CheckRounding();
    CheckLifecycle();
    CheckBidAndVanish();
    CheckMedian();
    CheckDeterminism();
    CheckHistoryStore();
    CheckSeededStreams();
    CheckRecords();
    CheckRecordStore();
    CheckLotFrontier();
    CheckStanding();
    CheckSuffix();
    CheckMemories();
    CheckUnmetAsks();
    TimePublish();
    std::cout << "auction-index: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
