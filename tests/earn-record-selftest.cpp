/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the income record's feed and store (economy EC4, EC.7; EarnRecord.h, ItemWorthRules.h AddIncome,
// EventLogFormat.h CountsAsIncome): which money counts, the auction mail's classification, the window's roll, the row's
// round trip through the store and a login, each with a negative control that must fail.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Bot/Debug
//   tests/earn-record-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "BotRowStore.h"
#include "EarnRecord.h"
#include "EventLogFormat.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", name.c_str());
    (condition ? passed : failed)++;
}

using WorldTravel::SlotBand;
using WorldTravel::SlotMeasure;
namespace Earn = WorldTravel::Earn;

constexpr uint32_t START_MS = 0xFFFF0000u;  // the clock wraps inside the first window
constexpr uint32_t HOUR_MS = WorldTravel::MEASURE_WINDOW_MS;

SlotBand const& Band() { return WorldTravel::DEFAULT_SLOT_BANDS[1]; }

// One money change as the hook feeds it: the source word (the loot window's, else the action's) and the copper
uint32_t Feed(SlotMeasure& measure, bool lootOpen, std::string_view scopeWord, uint32_t copper, uint32_t nowMs,
              bool* closed = nullptr)
{
    std::string_view const word = EventLog::MoneySourceWord(lootOpen, scopeWord);
    uint32_t const income = Earn::IncomeOf(measure, EventLog::CountsAsIncome(word), copper);
    bool const roll = WorldTravel::AddIncome(measure, Band(), nowMs, income);
    if (closed)
        *closed = roll;
    return income;
}

// Every copper received counts whole: loot (by the window, whatever the action), a vendor sale, a quest reward in a
// quest-named or any other action (the travel's hand-in), the junk mod-junk-to-gold sells at loot (no action scope:
// "other"). Money that only comes back or is given counts nothing: mail and auction money (a returned bid, a refund,
// plain mail from another character), a trade, a manager's grant. Controls: a list of named sources (loot, vendor,
// quest) misses the junk sale and the travel's reward; a rule that counts every mail counts the returned bid
void Sources()
{
    SlotMeasure measure;
    bool const loot = Feed(measure, true, "other", 100, START_MS) == 100;
    bool const lootInMail = Feed(measure, true, "mail", 7, START_MS) == 7;
    bool const vendor = Feed(measure, false, EventLog::SourceWordOf("sell item"), 55, START_MS) == 55;
    bool const quest = Feed(measure, false, EventLog::SourceWordOf("reward quest"), 900, START_MS) == 900;
    bool const junk = Feed(measure, false, EventLog::SourceWordOf(""), 185, START_MS) == 185;
    bool const travel = Feed(measure, false, EventLog::SourceWordOf("new rpg travel"), 650, START_MS) == 650;
    bool const errands = Feed(measure, false, EventLog::SourceWordOf("new rpg errands"), 40, START_MS) == 40;
    Check(loot && lootInMail && vendor && quest && junk && travel && errands,
          "feed: loot, vendor and quest money, the junk sold at loot and a quest reward inside any action count whole");
    bool none = true;
    for (std::string_view const scope : {"mail", "auction", "take mail", "trade status", "guild_bank", "mgr_revive",
                                         "mgr_level", "mgr_rpg", "mgr_upkeep"})
        none = none && Feed(measure, false, EventLog::SourceWordOf(scope), 300, START_MS) == 0;
    Check(none, "feed: mail, auction, trade and guild money and a manager's grant count nothing");

    auto const namedList = [](std::string_view word) { return word == "loot" || word == "vendor" || word == "quest"; };
    std::string_view const junkWord = EventLog::SourceWordOf("");
    std::string_view const travelWord = EventLog::SourceWordOf("new rpg travel");
    Check(!namedList(junkWord) && !namedList(travelWord) && EventLog::CountsAsIncome(junkWord) &&
              EventLog::CountsAsIncome(travelWord),
          "feed control: a list of named sources (loot, vendor, quest) misses the junk sale and the travel's reward");
    SlotMeasure control;
    bool const countsMail = !EventLog::CountsAsIncome("mail") && Earn::IncomeOf(control, true, 1000) == 1000;
    Check(countsMail, "feed control: a rule that counted mail money would count the returned bid");
}

// An hour with income and no money change after it ends closes at the rate's read (EarnFeed::OnRateRead: AddIncome
// with no copper) once an hour old, with the hour's copper. Control: a read one ms early leaves the hour open
void ReadClose()
{
    SlotMeasure measure;
    Feed(measure, false, "", 0, START_MS);  // the login starts the clock
    Feed(measure, true, "loot", 60 * 200, START_MS + 10);
    bool const early = WorldTravel::AddIncome(measure, Band(), START_MS + HOUR_MS - 1, 0);
    Check(!early && !measure.HasIncome, "read control: a read one ms short of the hour leaves the hour open");
    bool const read = WorldTravel::AddIncome(measure, Band(), START_MS + HOUR_MS, 0);
    float const e = WorldTravel::CurrentRates(measure, Band()).EarnCopperPerMinute;
    Check(read && measure.HasIncome && e == 200.0f,
          "read: an hour without a later money change closes at the read an hour after its start (e " +
              std::to_string(e) + ")");
}

// The auction mail's subject: <item>:<random property>:<answer>:<auction>:<count>; a sale is answer 2 of an auction
// mail. A noted sale's copper counts once; a returned bid of another amount and a second take of it count nothing.
// Control: without the note the sale counts nothing either
void AuctionMail()
{
    bool const parse = Earn::AuctionAnswerOf("2589:0:2:120:5") == 2u && Earn::AuctionAnswerOf("2589:0:0:120:5") == 0u &&
                       Earn::AuctionAnswerOf("2589:-3:4:7:1") == 4u && !Earn::AuctionAnswerOf("hello") &&
                       !Earn::AuctionAnswerOf("1:2:") && !Earn::AuctionAnswerOf("1:2:x:4") &&
                       Earn::AuctionAnswerOf("1:2:2") == 2u;
    Check(parse, "mail: the subject's answer is its third token; a subject without one has none");
    bool const kinds = Earn::SaleMail(true, "2589:0:2:120:5") && !Earn::SaleMail(true, "2589:0:0:120:5") &&
                       !Earn::SaleMail(true, "2589:0:4:120:5") && !Earn::SaleMail(true, "2589:0:3:120:5") &&
                       !Earn::SaleMail(false, "2589:0:2:120:5");
    Check(kinds, "mail: only an auction mail answered successful is a sale (outbid, cancelled, expired, plain: none)");

    // Economy EC36b: 5 of item 2589 sold for a bid of 1000, cut 50, deposit 12: the mail holds 962
    auto const sold = Earn::SoldOf("2589:0:2:120:5", "              2a:1000:1200:12:50:0:0", 962);
    Check(sold && sold->item == 2589 && sold->units == 5 && sold->copper == 950,
          "mail: a sale names its item, its units and its money without the deposit");
    auto const bare = Earn::SoldOf("2589:0:2:120:5", "", 962);
    auto const small = Earn::SoldOf("2589:0:2:120:5", "a:1:1:900:0:0:0", 90);
    Check(bare && bare->copper == 962 && small && !small->copper,
          "mail: a body without a deposit takes none off; a deposit above the money leaves none");
    Check(!Earn::SoldOf("2589:0:0:120:5", "a:1:1:1:0:0:0", 9) && !Earn::SoldOf("2589:0:2:120", "a:1:1:1:0:0:0", 9) &&
              !Earn::SoldOf("2589:0:2:120:0", "", 9) && !Earn::SoldOf("0:0:2:120:4", "", 9) &&
              !Earn::SoldOf("2589:0:2:120:99999999999", "", 9) && !Earn::SoldOf("a bid returned", "", 9),
          "mail: another answer, or a subject without item or units, names no sale");

    SlotMeasure measure;
    WorldTravel::NoteSale(measure, 4321);
    bool const bid = Feed(measure, false, "mail", 1000, START_MS) == 0;  // the returned bid, taken first
    bool const sale = Feed(measure, false, "mail", 4321, START_MS) == 4321;
    bool const once = Feed(measure, false, "mail", 4321, START_MS) == 0;
    Check(bid && sale && once, "mail: a noted sale counts once at its amount; a returned bid counts nothing");

    SlotMeasure deposit;
    WorldTravel::NoteSale(deposit, 962, 12);
    Check(Feed(deposit, false, "mail", 962, START_MS) == 950, "mail: a noted sale's returned deposit is no income");

    SlotMeasure crowded;
    for (uint32_t copper = 1; copper <= SlotMeasure::SALE_NOTES + 1; ++copper)
        WorldTravel::NoteSale(crowded, copper * 10);
    bool const oldestGone = Feed(crowded, false, "auction", 10, START_MS) == 0;
    bool const newestKept = Feed(crowded, false, "auction", (SlotMeasure::SALE_NOTES + 1) * 10, START_MS) != 0;
    Check(oldestGone && newestKept, "mail: past SALE_NOTES waiting sales the oldest note gives way");

    SlotMeasure unnoted;
    Check(Feed(unnoted, false, "mail", 4321, START_MS) == 0, "mail control: without the note the sale counts nothing");
}

// The window closes at the first change an hour after its start (a spend or unclassified money too), not before; the
// rate is then the hour's income per minute, within the band's bounds. Control: the hour's change one ms early
void Roll()
{
    SlotMeasure measure;
    bool closed = true;
    Feed(measure, false, "quest", 0, START_MS, &closed);
    bool const startOpen = !closed && measure.IncomeStarted;
    Feed(measure, true, "loot", 60 * 300, START_MS + 10, &closed);
    bool early = closed;
    Feed(measure, false, "trade", 999, START_MS + HOUR_MS - 1, &early);
    bool const beforeHour = !early && !measure.HasIncome;
    Feed(measure, false, "trade", 999, START_MS + HOUR_MS, &closed);
    float const e = WorldTravel::CurrentRates(measure, Band()).EarnCopperPerMinute;
    Check(startOpen && beforeHour && closed && measure.HasIncome && e == 300.0f,
          "roll: the hour closes at the first change an hour after its start; e = the hour's copper per minute (" +
              std::to_string(e) + ")");
    SlotMeasure open;
    Feed(open, true, "loot", 60 * 300, START_MS);
    Feed(open, false, "trade", 999, START_MS + HOUR_MS - 1, &early);
    float const openE = WorldTravel::CurrentRates(open, Band()).EarnCopperPerMinute;
    Check(!early && openE == static_cast<float>(Band().EarnCopperPerMinute) && openE != e,
          "roll control: the same income one ms short of the hour leaves the band's e");
}

struct SavedRows
{
    std::vector<std::pair<uint32_t, Earn::Row>> saves;
};
SavedRows saved;

struct FakePolicy
{
    static char const* Name() { return "earning test"; }
    static void Save(uint32_t guid, Earn::Row const& row) { saved.saves.push_back({guid, row}); }
};

bool SameRow(Earn::Row const& a, Earn::Row const& b)
{
    return a.recordCopper == b.recordCopper && a.recordMinutes == b.recordMinutes && a.windowCopper == b.windowCopper &&
           a.windowMs == b.windowMs;
}

// A bot earns for a while, logs out (the row into the store, saved), logs in later at another clock: e is the same, and
// the next hour closes where it would have without the logout, with the same record. Control: a login that drops the
// open window (the row's record only) closes a different record
void RoundTrip()
{
    using Store = BotRowStore<Earn::Row, FakePolicy>;
    Store& store = Store::Instance();
    constexpr uint32_t GUID = 77;

    SlotMeasure before;
    Feed(before, true, "loot", 12000, START_MS);
    Feed(before, false, "vendor", 3000, START_MS + HOUR_MS + 5);  // closes the first hour
    Feed(before, false, "quest", 2500, START_MS + HOUR_MS + 20 * 60000);
    uint32_t const logoutMs = START_MS + HOUR_MS + 40 * 60000;
    Earn::Row const row = Earn::RowOf(before, logoutMs);
    store.Replace(GUID, [&row](Earn::Row const*) { return row; });
    std::optional<Earn::Row> const found = store.Find(GUID);
    bool const savedOnce =
        saved.saves.size() == 1 && saved.saves[0].first == GUID && SameRow(saved.saves[0].second, row);
    Check(found && SameRow(*found, row) && savedOnce, "store: the logout's row is found and saved as written");

    uint32_t const loginMs = 12345;  // another server start: another clock
    SlotMeasure after;
    Earn::Restore(after, *found, loginMs);
    float const eBefore = WorldTravel::CurrentRates(before, Band()).EarnCopperPerMinute;
    float const eAfter = WorldTravel::CurrentRates(after, Band()).EarnCopperPerMinute;
    uint32_t const leftMs = HOUR_MS - row.windowMs;  // the open window's rest
    bool closedBefore = false;
    bool closedAfter = false;
    Feed(before, false, "loot", 700, logoutMs + leftMs, &closedBefore);
    Feed(after, false, "loot", 700, loginMs + leftMs, &closedAfter);
    bool const sameRecord = before.IncomeCopper == after.IncomeCopper && before.IncomeMinutes == after.IncomeMinutes;
    Check(eBefore == eAfter && after.HasIncome && closedBefore && closedAfter && sameRecord,
          "store: a login goes on from the stored record (e " + std::to_string(eBefore) + " = " +
              std::to_string(eAfter) + "; the next hour closes at the same point with the same record)");

    SlotMeasure dropped;
    Earn::Row recordOnly = *found;
    recordOnly.windowCopper = 0.0f;
    recordOnly.windowMs = 0;
    Earn::Restore(dropped, recordOnly, loginMs);
    bool closedDropped = false;
    Feed(dropped, false, "loot", 700, loginMs + leftMs, &closedDropped);
    Check(!closedDropped, "store control: a login without the open window does not close the hour at that point");

    SlotMeasure fresh;
    Earn::Restore(fresh, Earn::Row{}, loginMs);
    Check(!fresh.HasIncome && WorldTravel::CurrentRates(fresh, Band()).EarnCopperPerMinute ==
                                  static_cast<float>(Band().EarnCopperPerMinute),
          "store: an empty row reads the band's e");
}
}  // namespace

int main()
{
    Sources();
    ReadClose();
    AuctionMail();
    Roll();
    RoundTrip();
    std::printf("earn-record: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
