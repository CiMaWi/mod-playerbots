/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the auction market simulation (auction house round 2 AH2, tests/AuctionMarketSim.h): model bots
// trade through the real pure headers in rounds. The model checks five invariants every round (copper and items
// conserved, no purchase above its ceiling, no listing below its floor, every listing ends or stands with its end in
// the future); here a hand market and a seeded search of small markets must keep them all and trade (sales, bids,
// expiries), the same seed must give the same run, and each negative control (a fault in the model's glue: a cut not
// paid, a ceiling ignored, an expiry skipped) must be caught by its own invariant. A preset runs one market under the
// invariants and prints it as markdown for the user. The default run also runs the preset night under the invariants
// and the path control (a fed sale makes a path line a bot buys), and checks in the hand market that the run feeds the
// sale chance's records and that lines taken up later buy nothing before their hour. The default run also runs the
// preset cold-start (the night's trade goods in an empty house, with assumed path buyers): with the standing time
// longer than the run no path line exists and no trade good sells; with the default standing time path lines are
// bought, and every kind with an item priced by its standing offers and asked for by a path is bought (AH.18: each
// kind's sales to the level bands 1 to 3 are printed, not required). The presets gear-no-buyer (the night, its gear per
// hour) and gear-buyers-arrive (the same, with assumed gear buyers from a later model hour on) run only when asked.
// The invented markets (AH21, tests/AuctionMarketStates.h: scarce, balanced and glut for flush and poor buyers,
// buyer-types, fresh-world, shock-buyout, shock-flood) run in the default run under the invariants, twice with the
// same seed, and by name; --rate, --visits and --buyers change their clock rate, visits per bot hour and assumed
// buyers. Their properties (a shortage raises the price, a glut lowers it to the floor and sends the rest to a vendor
// without a second deposit, steady trade shows no drift, every buyer type buys, standing lots differ, listings end
// within the run, the price returns after a shock) each have a hand-made input that must meet it and ones that must
// fail it, plus model controls (a buyer type shut out, an expiry skipped, a market against itself). A crafter calls
// profession coverage's sale crafts: it must craft where its product sells dear and not where it sells under the
// vendor. --preset queue runs the invented markets over the seeds under the invariants and prints, as markdown,
// each property's verdict on the queue rule (met on every seed, failed on none, else unstable, with its measure's
// spread; printed, not required) and each market's typical price per model hour. The scroll market (economy 2 ED2a,
// tests/AuctionMarketEnchant.h: greens, dust, scrolls and wearers) runs in the default run with the scrolls' inputs on
// offer, where no scroll may pass its bound and no equal or better enchant be replaced; --preset enchant prints it.
// --preset joint runs every price rule in one market (tests/AuctionMarketJoint.h), all, alone and none, and prints the
// stop condition; --rules prints one set of switches ("all,no-uses"); the default run checks
// short runs of it.
// Usage: auction-market-selftest <repo>
// [--preset NAME|queue|made-up|asked-crafter|short-goods|enchant|joint] [--hours H] [--seed S] [--print]
// [--rate R] [--visits V] [--buyers none|sponsor,bought-profession,resale]. Exit code 1 on a failed check. A preset's
// print: `<exe> <repo> --preset night --print` (server-tools.md, Market simulation).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "AuctionMarketEnchant.h"
#include "AuctionMarketJoint.h"
#include "AuctionMarketShort.h"
#include "AuctionMarketSim.h"
#include "AuctionMarketStates.h"
#include "AuctionMarketUses.h"
#include "AuctionRules.h"
#include "CraftedUses.h"
#include "GearWorthRules.h"
#include "ItemUseFacts.h"
#include "MarketRules.h"
#include "MaterialRules.h"
#include "PlannerSnapshot.h"
#include "ProfessionRules.h"
#include "RecipeIndex.h"
#include "SkillPathBridge.h"
#include "SkillPathRules.h"
#include "SkillPathTypes.h"

using namespace MarketSim;
using AuctionRules::LineOwner;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << '\n';
    }
}

// Every invariant held over a run
void CheckClean(Result const& result, std::string const& what)
{
    for (std::size_t invariant = 0; invariant < INVARIANT_COUNT; ++invariant)
        Check(!result.violations[invariant], what + ": invariant " + std::string(INVARIANT_WORDS[invariant]) +
                                                 " holds (" + std::to_string(result.violations[invariant]) +
                                                 " violations; first: " + result.first[invariant] + ")");
}

// The run's numbers folded into one value: the same seed must give the same one
std::uint64_t Digest(Result const& result)
{
    std::uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](std::uint64_t value)
    {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    for (auto const& [kind, tally] : result.ByKind())
    {
        mix(kind);
        for (std::uint64_t const value : {tally.posts, tally.relists, tally.sales, tally.expiries, tally.bids,
                                          tally.buyouts, tally.won, tally.vendored, tally.gold, tally.depositsLost})
            mix(value);
    }
    mix(result.moneyEnd);
    mix(result.visits);
    mix(result.lotsCome);
    return hash;
}

struct Dice
{
    std::mt19937& rng;
    bool Pick(int percent) { return static_cast<int>(rng() % 100) < percent; }
    std::uint32_t Range(std::uint32_t low, std::uint32_t high) { return low + rng() % (high - low + 1); }
    double Real(double low, double high) { return std::uniform_real_distribution<double>(low, high)(rng); }
};

// ---- the hand market ----
// Ten band-0 bots over 30 hours with a stream of five goods: a glut of cloth everyone lists in stacks of ten, which two
// bots buy out and two more and a path line want at less, so a lot behind the standing ones holds where its floor at
// that chance lies above its price (AH.36); a weapon nobody wants within its ask (a gear line under it); a
// grey item that is no stock; two bags, one under the bag lines' ceilings of bots with few free slots and one above
// them. Two band-1 bots with no stream: one carries a lone recipe, the other wants it (at seed 7 it buys none). Planted
// so the run sells, expires, holds, skips and vendors. Use lines hold their worth at the neutral exchange, which a
// flush buyer pays at most (AH.35 (b)); every hand buyer holds at least twice its reserve, and a vendor stocks both
// bags (their cap stands).
constexpr std::uint32_t HAND_BIG_BAG = 1001;
constexpr std::uint32_t HAND_SMALL_BAG = 1002;
constexpr std::uint32_t HAND_CLOTH = 1003;
// A path line's copper weight with the need factor equal to the exchange: its ceiling is the copper given
constexpr AuctionRules::CopperWeight AT_RESERVE{1.0f, 1.0f};
constexpr std::uint32_t HAND_WEAPON = 1004;
constexpr std::uint32_t HAND_GREY = 1005;
constexpr std::uint32_t HAND_RECIPE = 1006;

MarketSim::Market HandMarket(std::uint32_t seed)
{
    MarketSim::Market market;
    market.seed = seed;
    market.hours = 30.0;
    market.goods = {{HAND_BIG_BAG, 1, 1, 2500, 12000, 0, 15}, {HAND_SMALL_BAG, 1, 1, 625, 2000, 0, 10},
                    {HAND_CLOTH, 7, 1, 50, 150, 0, 10},       {HAND_WEAPON, 2, 2, 3000, 9000, 20, 25},
                    {HAND_GREY, 4, 0, 40, 40, 0, 5},          {HAND_RECIPE, 9, 2, 1000, 5000, 0, 20}};
    market.ladder = {{HAND_BIG_BAG, 10, 10000, true}, {HAND_SMALL_BAG, 8, 2500, true}};
    Band& band = market.bands[0];
    band.slots = WorldTravel::DEFAULT_SLOT_BANDS[0];
    band.visitsPerHour = 1.0;
    band.lotsPerHour = 0.6;
    band.mix = {{HAND_BIG_BAG, 1, 0.5},
                {HAND_SMALL_BAG, 1, 1.0},
                {HAND_CLOTH, 10, 12.0},
                {HAND_WEAPON, 1, 1.0},
                {HAND_GREY, 1, 1.0}};
    band.incomePerHour = 3000.0;
    band.spendPerHour = 2000.0;
    for (std::uint32_t index = 0; index < 10; ++index)
    {
        BotSetup bot;
        bot.money = 100000 + 10000 * index;
        bot.reserve = 20000;
        bot.freeSlots = index % 2 ? 4 : 12;
        bot.smallestBag = index < 8 ? 6 : 10;
        if (index < 2)
            bot.lines.push_back(AuctionRules::UseLine(HAND_CLOTH, 10, 160, 0, 50, {}));
        else if (index < 4)
            bot.lines.push_back(AuctionRules::UseLine(HAND_CLOTH, 10, 130, 0, 50, {}));
        else if (index == 4)
            bot.lines.push_back(AuctionRules::LineOf(LineOwner::Gear, HAND_WEAPON, 1, 4000.0, -1.0, 1.0f, 3000));
        else if (index == 5)
            bot.lines.push_back(AuctionRules::PathLine(HAND_CLOTH, 20, 140, 140, AT_RESERVE, 50, 0));
        market.bots.push_back(bot);
    }
    Band& lone = market.bands[1];
    lone.slots = WorldTravel::DEFAULT_SLOT_BANDS[1];
    lone.visitsPerHour = 2.0;
    BotSetup seller;
    seller.band = 1;
    seller.money = 50000;
    seller.stock.push_back({HAND_RECIPE, 1});
    market.bots.push_back(seller);
    BotSetup bidder;
    bidder.band = 1;
    bidder.money = 50000;
    bidder.reserve = 10000;
    bidder.smallestBag = 16;
    bidder.lines.push_back(AuctionRules::UseLine(HAND_RECIPE, 1, 5250, 0, 1000, {}));
    market.bots.push_back(bidder);
    return market;
}

// ---- the seeded search ----
// Small markets: one to three bags, three to eight goods of several kinds, four to sixteen bots over up to three
// bands with lines of every owner, the house's numbers and fees drawn; 26 to 60 hours so listings end and bids
// (which start two hours before an end) come
MarketSim::Market RandomMarket(std::uint32_t seed)
{
    std::mt19937 rng(seed);
    Dice dice{rng};
    MarketSim::Market market;
    market.seed = seed;
    market.hours = dice.Range(26, 60);
    std::uint32_t next = 2000;
    for (std::uint32_t rung = dice.Range(1, 3); rung; --rung)
    {
        std::uint32_t const item = next++;
        std::uint32_t const slots = 6 + 2 * dice.Range(0, 5);
        std::uint32_t const buy = dice.Range(500, 40000);
        market.ladder.push_back({item, slots, buy, item % 2 == 0});  // every other bag a vendor stocks
        market.goods.push_back(
            {item, 1, 1, buy / 4, static_cast<std::uint64_t>(buy * dice.Real(0.3, 2.0)), 0, dice.Range(1, 80)});
    }
    std::array<std::uint32_t, 6> const classes = {0, 2, 4, 7, 7, 15};
    for (std::uint32_t good = dice.Range(3, 8); good; --good)
    {
        std::uint32_t const sell = dice.Pick(10) ? 0 : dice.Range(1, 4000);
        std::uint64_t const reference = dice.Pick(10) ? 0 : sell + dice.Range(0, 6 * sell + 300);
        std::uint32_t const required = dice.Pick(30) ? 0 : dice.Range(1, 80);
        market.goods.push_back(
            {next++, classes[dice.Range(0, 5)], dice.Range(0, 4), sell, reference, required, dice.Range(1, 200)});
    }
    std::uint32_t const firstBand = dice.Range(0, 2);
    std::uint32_t const lastBand = firstBand + dice.Range(0, 2);
    for (std::uint32_t index = firstBand; index <= lastBand; ++index)
    {
        Band& band = market.bands[index];
        band.slots = WorldTravel::DEFAULT_SLOT_BANDS[index];
        band.visitsPerHour = dice.Real(0.3, 3.0);
        band.lotsPerHour = dice.Real(0.2, 2.5);
        for (Goods const& goods : market.goods)
            if (dice.Pick(80))
                band.mix.push_back({goods.item, goods.classId == 7 ? dice.Range(1, 20) : 1, dice.Real(0.1, 1.0)});
        band.incomePerHour = dice.Pick(20) ? 0.0 : dice.Real(0.0, 20000.0);
        band.spendPerHour = dice.Pick(20) ? 0.0 : dice.Real(0.0, 15000.0);
    }
    std::array<std::uint32_t, 4> const smallest = {0, 6, 8, 10};
    for (std::uint32_t count = dice.Range(4, 16); count; --count)
    {
        BotSetup bot;
        bot.band = static_cast<std::uint8_t>(dice.Range(firstBand, lastBand));
        bot.money = dice.Range(0, 300000);
        bot.reserve = dice.Pick(30) ? 0 : dice.Range(0, static_cast<std::uint32_t>(bot.money));
        bot.freeSlots = dice.Range(0, 30);
        bot.smallestBag = smallest[dice.Range(0, 3)];
        for (std::uint32_t line = dice.Range(0, 3); line; --line)
        {
            Goods const& goods = market.goods[dice.Range(0, static_cast<std::uint32_t>(market.goods.size() - 1))];
            double const worth = static_cast<double>(std::max<std::uint64_t>(goods.reference, 1)) * dice.Real(0.3, 2.5);
            std::uint32_t const units = dice.Range(1, 10);
            std::uint32_t const owner = dice.Range(0, 2);
            if (!owner)
                bot.lines.push_back(AuctionRules::UseLine(goods.item, units, static_cast<std::uint32_t>(worth),
                                                          dice.Pick(30) ? goods.sellPrice * 4 : 0, goods.sellPrice,
                                                          {}));
            else if (owner == 1)
                bot.lines.push_back(AuctionRules::PathLine(goods.item, units, static_cast<std::uint32_t>(worth),
                                                           static_cast<std::uint32_t>(worth), AT_RESERVE,
                                                           goods.sellPrice, 0));
            else
                bot.lines.push_back(AuctionRules::LineOf(LineOwner::Gear, goods.item, 1, worth,
                                                         dice.Pick(50) ? -1.0 : worth * dice.Real(0.5, 1.5),
                                                         static_cast<float>(dice.Real(0.5, 2.0)), goods.sellPrice));
        }
        market.bots.push_back(bot);
    }
    if (dice.Pick(60))
    {
        market.config.RelistStepPercent = dice.Range(1, 30);
        market.config.RelistLimit = dice.Range(0, 4);
        market.config.OpenBidsMax = dice.Range(0, 4);
        market.config.HistoryDays = dice.Range(1, 7);
    }
    std::array<std::uint32_t, 4> const publish = {60, 120, 300, 600};
    market.config.PublishSeconds = publish[dice.Range(0, 3)];
    if (dice.Pick(40))
    {
        market.fees.row.depositPercent = dice.Range(5, 15);
        market.fees.row.cutPercent = dice.Range(5, 15);
        market.fees.rates.deposit = static_cast<float>(dice.Real(0.5, 2.0));
        market.fees.rates.cut = static_cast<float>(dice.Real(0.5, 2.0));
        market.fees.rates.time = static_cast<float>(dice.Real(0.25, 1.0));
    }
    return market;
}

constexpr std::uint32_t SEARCH_MARKETS = 30;
constexpr std::uint32_t CONTROL_MARKETS = 8;

void CheckHand()
{
    MarketSim::Market const market = HandMarket(7);
    Result const result = Sim(market).Run();
    CheckClean(result, "hand market");
    KindTally const total = result.Total();
    std::uint64_t skips = 0;
    for (auto const& owner : total.skips)
        for (std::uint64_t const count : owner)
            skips += count;
    std::uint64_t holds = 0;
    for (std::uint64_t const count : total.holds)
        holds += count;
    Check(total.buyouts > 0 && total.expiries > 0,
          "hand market: buyouts " + std::to_string(total.buyouts) + ", bids " + std::to_string(total.bids) + ", won " +
              std::to_string(total.won) + ", expiries " + std::to_string(total.expiries) + ", relists " +
              std::to_string(total.relists));
    Check(total.vendored > 0 && holds > 0 && skips > 0, "hand market: vendored " + std::to_string(total.vendored) +
                                                            ", holds " + std::to_string(holds) + ", skips " +
                                                            std::to_string(skips));
    Check(Digest(Sim(market).Run()) == Digest(result), "hand market: the same seed gives the same run");
    Check(Digest(Sim(HandMarket(8)).Run()) != Digest(result), "hand market: another seed gives another run");
    Check(std::any_of(result.endRecords.begin(), result.endRecords.end(),
                      [](auto const& kind) { return kind.second.sales > 0.0 && kind.second.hours > 0.0; }),
          "hand market: a kind's record holds sales and listing hours");
    // The cloth's buyers take their lines up at hour 10: no cloth sells before it, some after; control: with the lines
    // from the start some sells before it
    static constexpr std::size_t LATER_HOUR = 10;
    MarketSim::Market later = market;
    for (BotSetup& bot : later.bots)
        if (std::any_of(bot.lines.begin(), bot.lines.end(),
                        [](AuctionRules::BuyLine const& line) { return line.item == HAND_CLOTH; }))
        {
            bot.laterLines = std::move(bot.lines);
            bot.lines.clear();
            bot.laterFromHours = static_cast<double>(LATER_HOUR);
        }
    Result const delayed = Sim(later).Run();
    CheckClean(delayed, "hand market, lines taken up later");
    auto const clothSales = [](Result const& ran, std::size_t from, std::size_t to)
    {
        std::uint64_t sales = 0;
        for (std::size_t hour = from; hour < std::min(to, ran.hours.size()); ++hour)
            if (auto const found = ran.hours[hour].sales.find(HAND_CLOTH); found != ran.hours[hour].sales.end())
                sales += found->second;
        return sales;
    };
    std::uint64_t const early = clothSales(delayed, 0, LATER_HOUR);
    std::uint64_t const after = clothSales(delayed, LATER_HOUR, delayed.hours.size());
    std::uint64_t const control = clothSales(result, 0, LATER_HOUR);
    Check(!early && after && control,
          "hand market: lines taken up at hour 10 buy " + std::to_string(early) + " lots of cloth before it, " +
              std::to_string(after) + " after; control: from the start " + std::to_string(control) + " before hour 10");
}

void Search()
{
    KindTally total;
    for (std::uint32_t seed = 1; seed <= SEARCH_MARKETS; ++seed)
    {
        Result const result = Sim(RandomMarket(seed)).Run();
        CheckClean(result, "search market " + std::to_string(seed));
        total.Add(result.Total());
    }
    std::cout << "search: " << SEARCH_MARKETS << " markets, " << total.posts + total.relists << " listings, "
              << total.sales << " sales (" << total.buyouts << " buyouts, " << total.won << " won bids), " << total.bids
              << " bids, " << total.expiries << " expiries, " << total.relists << " relists\n";
    Check(total.sales > 0 && total.bids > 0 && total.won > 0 && total.expiries > 0,
          "search: sales, bids, won bids and expiries all occurred");
}

// Each control's fault must break its own invariant in the hand market or the first search markets
void Controls()
{
    struct Control
    {
        Fault fault;
        Invariant invariant;
        std::string_view what;
    };
    std::array<Control, 4> const controls = {
        {{Fault::CutNotPaid, Invariant::Copper, "a cut not paid"},
         {Fault::CeilingIgnored, Invariant::Ceiling, "a ceiling ignored"},
         {Fault::ExpirySkipped, Invariant::Ends, "an expiry skipped"},
         {Fault::KeptIgnored, Invariant::Kept, "a purse that ignores what the market keeps"}}};
    for (Control const& control : controls)
    {
        std::uint64_t caught = 0;
        std::string first;
        auto note = [&](Result const& result)
        {
            caught += result.violations[Slot(control.invariant)];
            if (first.empty())
                first = result.first[Slot(control.invariant)];
        };
        MarketSim::Market const hand = HandMarket(7);
        note(Sim(hand, control.fault).Run());
        for (std::uint32_t seed = 1; seed <= CONTROL_MARKETS; ++seed)
        {
            MarketSim::Market const market = RandomMarket(seed);
            note(Sim(market, control.fault).Run());
        }
        Check(caught > 0, "control " + std::string(control.what) + " is caught by invariant " +
                              std::string(INVARIANT_WORDS[Slot(control.invariant)]));
        std::cout << "control " << control.what << ": " << caught << " " << INVARIANT_WORDS[Slot(control.invariant)]
                  << " violations; first: " << first << '\n';
    }
}

// ---- the race (AH19) ----
// Four buyers of one item, each with a path line for one unit under 4000 copper, at a house of five lots of it bought
// out at 3000 to 3600 and one at 4500; one round of the house's publish interval, every buyer visiting about once a
// second at that round's snapshot. Each loses the race for the cheaper lots the others took and buys the next lot
// under its ceiling in the same visit, so every buyer holds a lot and the one over the ceiling stands. The negative
// control drops a refused line for the visit: a buyer that lost the race finds the same gone lot at each visit. EC24:
// over RACE_SEEDS seeds, buyers who draw their buyout within the band lose fewer races than the control's, which takes
// the cheapest
constexpr std::uint32_t RACE_ITEM = 1101;
constexpr std::uint32_t RACE_CLASS = 7;  // trade goods
constexpr std::uint32_t RACE_BUYERS = 4;
constexpr std::uint32_t RACE_CEILING = 4000;
constexpr std::uint64_t RACE_SEEDS = 30;

MarketSim::Market RaceMarket()
{
    MarketSim::Market market;
    market.seed = 11;
    market.hours = static_cast<double>(market.config.PublishSeconds) / MarketSim::HOUR_SECONDS;
    market.goods = {{RACE_ITEM, RACE_CLASS, 1, 500, 3000, 0, 10}};
    Band& band = market.bands[0];
    band.slots = WorldTravel::DEFAULT_SLOT_BANDS[0];
    band.visitsPerHour = static_cast<double>(MarketSim::HOUR_SECONDS);
    BotSetup seller;
    seller.band = 1;
    market.bots.push_back(seller);
    for (std::uint32_t buyer = 0; buyer < RACE_BUYERS; ++buyer)
    {
        BotSetup bot;
        bot.money = 20000;
        bot.lines.push_back(AuctionRules::PathLine(RACE_ITEM, 1, RACE_CEILING, RACE_CEILING, AT_RESERVE, 0, 0));
        market.bots.push_back(bot);
    }
    for (std::uint32_t const buyout : {3000u, 3200u, 3400u, 3600u, 4500u})
        market.planted.push_back({0, {RACE_ITEM, 1}, buyout});
    return market;
}

void CheckRace()
{
    MarketSim::Market const market = RaceMarket();
    auto const run = [&market](Fault fault)
    {
        Result const result = Sim(market, fault).Run();
        auto const found = result.items.find(RACE_ITEM);
        std::uint64_t const sales = found == result.items.end() ? 0 : found->second.bandSales[0];
        return std::make_pair(result, sales);
    };
    auto const [result, sales] = run(Fault::None);
    CheckClean(result, "race");
    KindTally const total = result.Total();
    std::uint64_t others = 0;
    for (std::size_t refusal = 0; refusal < REFUSAL_COUNT; ++refusal)
        others += refusal == Slot(Refusal::Vanished) ? 0 : total.refused[refusal];
    std::uint64_t const vanished = total.refused[Slot(Refusal::Vanished)];
    auto const left = result.houseLots.find(RACE_CLASS);
    bool const overStands = left != result.houseLots.end() && left->second == 1;
    Check(result.rounds == 1 && sales == RACE_BUYERS && total.buyouts == RACE_BUYERS && overStands,
          "race: in one round every buyer holds a lot (" + std::to_string(sales) + " of " +
              std::to_string(RACE_BUYERS) + " bought, " + std::to_string(result.rounds) + " rounds), the lot over " +
              "the ceiling stands");
    Check(!others, "race: the lost races are refused as vanished (" + std::to_string(vanished) + " vanished, " +
                       std::to_string(others) + " other refusals)");
    std::uint64_t bandVanished = 0;
    std::uint64_t cheapestVanished = 0;
    bool served = true;
    for (std::uint64_t seed = market.seed; seed < market.seed + RACE_SEEDS; ++seed)
    {
        MarketSim::Market seeded = market;
        seeded.seed = seed;
        for (Fault const fault : {Fault::None, Fault::CheapestFirst})
        {
            Result const one = Sim(seeded, fault).Run();
            auto const item = one.items.find(RACE_ITEM);
            served = served && item != one.items.end() && item->second.bandSales[0] == RACE_BUYERS;
            (fault == Fault::None ? bandVanished : cheapestVanished) += one.Total().refused[Slot(Refusal::Vanished)];
        }
    }
    Check(served && bandVanished < cheapestVanished,
          "race: drawn within the band the buyers lose fewer races than with the cheapest first (EC24, " +
              std::to_string(RACE_SEEDS) + " seeds: " + std::to_string(bandVanished) + " against " +
              std::to_string(cheapestVanished) + " vanished, every buyer holds a lot: " + (served ? "yes" : "no") +
              ")");
    Check(Digest(Sim(market).Run()) == Digest(result), "race: the same seed gives the same run");
    auto const [dropped, droppedSales] = run(Fault::RefusedLineDropped);
    CheckClean(dropped, "race, a refused line dropped");
    Check(droppedSales < RACE_BUYERS,
          "control a refused line dropped for the visit is caught: " + std::to_string(droppedSales) + " of " +
              std::to_string(RACE_BUYERS) + " buyers hold a lot");
    std::cout << "race: " << sales << " of " << RACE_BUYERS << " buyers hold a lot after " << vanished
              << " vanished refusals (over " << RACE_SEEDS << " seeds " << bandVanished << ", with the cheapest first "
              << cheapestVanished << "); with the line dropped " << droppedSales << '\n';
}

// ---- the print ----
std::string_view KindWord(std::uint32_t classId)
{
    static std::array<std::string_view, 17> const words = {
        "consumable", "container", "weapon", "gem",   "armor", "reagent",   "projectile", "trade goods", "generic",
        "recipe",     "money",     "quiver", "quest", "key",   "permanent", "misc",       "glyph"};
    return classId < words.size() ? words[classId] : std::string_view("unknown");
}

std::string Reasons(std::array<std::uint64_t, AuctionWords::REASON_COUNT> const& counts)
{
    std::ostringstream text;
    for (std::size_t reason = 0; reason < counts.size(); ++reason)
        if (counts[reason])
            text << ((text.str().empty() ? "" : ", "))
                 << AuctionWords::ReasonWord(static_cast<AuctionWords::Reason>(reason)) << ' ' << counts[reason];
    return text.str().empty() ? "-" : text.str();
}

std::string Unbought(KindTally const& tally)
{
    std::ostringstream text;
    for (std::size_t owner = 0; owner < OWNER_COUNT; ++owner)
        for (std::size_t reason = 0; reason < AuctionWords::REASON_COUNT; ++reason)
            if (tally.skips[owner][reason])
                text << ((text.str().empty() ? "" : ", ")) << AuctionRules::LINE_OWNER_WORDS[owner] << ' '
                     << AuctionWords::ReasonWord(static_cast<AuctionWords::Reason>(reason)) << ' '
                     << tally.skips[owner][reason];
    for (std::size_t refusal = 0; refusal < REFUSAL_COUNT; ++refusal)
        if (tally.refused[refusal])
            text << ((text.str().empty() ? "" : ", ")) << "refused " << REFUSAL_WORDS[refusal] << ' '
                 << tally.refused[refusal];
    return text.str().empty() ? "-" : text.str();
}

std::string Gold(std::uint64_t copper)
{
    std::ostringstream text;
    text << copper / 10000 << "g " << copper / 100 % 100 << "s " << copper % 100 << 'c';
    return text.str();
}

// A kind of the sale chance in words, from its code (AuctionIndex::KindOf)
std::string LevelKindWord(std::uint32_t code)
{
    if (!code)
        return "unknown";
    std::uint32_t const low = (code & AuctionIndex::KIND_BAND_MAX) * AuctionIndex::KIND_BAND_LEVELS;
    std::ostringstream text;
    text << KindWord((code >> 16) & 0xFF) << " q" << ((code >> 8) & 0xFF)
         << (code & AuctionIndex::KIND_BY_ITEM_LEVEL ? " ilvl " : " req ") << low << '-'
         << low + AuctionIndex::KIND_BAND_LEVELS - 1;
    return text.str();
}

// A model hour's row label; the run's last hour may be a part of one
std::string HourWord(MarketSim::Market const& market, std::size_t hour)
{
    std::ostringstream text;
    text << hour;
    double const part = market.hours - static_cast<double>(hour);
    if (part < 0.999)
        text << " (" << std::fixed << std::setprecision(1) << part << " h)";
    return text.str();
}

void PrintLevelKinds(std::ostream& out, MarketSim::Market const& market, Result const& result)
{
    std::map<std::uint32_t, LevelKindTally> run;  // listings and sales over the run
    for (HourTally const& hour : result.hours)
        for (auto const& [kind, tally] : hour.levelKinds)
        {
            run[kind].listings += tally.listings;
            run[kind].sales += tally.sales;
        }
    auto const sold = std::count_if(run.begin(), run.end(), [](auto const& kind) { return kind.second.sales > 0; });
    out << "\n## Kinds of the sale chance (class, quality, level band) per model hour\n\n";
    out << run.size() << " kinds, " << sold << " with a sale in the run, " << run.size() - sold << " without.\n\n";
    out << "| hour | without a sale: listings | lots standing | vendored | with a sale: listings | sales | lots "
           "standing | vendored |\n|---|---|---|---|---|---|---|---|\n";
    for (std::size_t hour = 0; hour < result.hours.size(); ++hour)
    {
        std::array<LevelKindTally, 2> sums;  // without a sale, with one
        for (auto const& [kind, tally] : result.hours[hour].levelKinds)
        {
            LevelKindTally& sum = sums[run[kind].sales ? 1 : 0];
            sum.listings += tally.listings;
            sum.sales += tally.sales;
            sum.standing += tally.standing;
            sum.vendored += tally.vendored;
        }
        out << "| " << HourWord(market, hour) << " | " << sums[0].listings << " | " << sums[0].standing << " | "
            << sums[0].vendored << " | " << sums[1].listings << " | " << sums[1].sales << " | " << sums[1].standing
            << " | " << sums[1].vendored << " |\n";
    }
    out << "\n### Listings per model hour by kind (listings, or listings/sales in an hour with a sale)\n\n| kind |";
    for (std::size_t hour = 0; hour < result.hours.size(); ++hour)
        out << ' ' << hour << " |";
    out << " listings | sales |\n|---|";
    for (std::size_t column = 0; column < result.hours.size() + 2; ++column)
        out << "---|";
    out << '\n';
    for (auto const& [kind, total] : run)
    {
        if (!total.listings && !total.sales)
            continue;
        out << "| " << LevelKindWord(kind) << " |";
        for (HourTally const& hour : result.hours)
        {
            auto const found = hour.levelKinds.find(kind);
            LevelKindTally const tally = found == hour.levelKinds.end() ? LevelKindTally{} : found->second;
            out << ' ' << tally.listings;
            if (tally.sales)
                out << '/' << tally.sales;
            out << " |";
        }
        out << ' ' << total.listings << " | " << total.sales << " |\n";
    }
    out << "\n### Listed at the end, by kind and ask over vendor price\n\n"
           "Ask over vendor price: a standing lot's buyout / (the template's sell price x units). The record is the "
           "kind's in the last publication (the sale chance reads an item's own record only, AH.42).\n\n";
    out << "| kind | lots | lowest | q1 | median | q3 | highest | no vendor price | sales in the run | record: lots "
           "sold | record: lot hours |\n|---|---|---|---|---|---|---|---|---|---|---|\n";
    std::vector<std::pair<std::uint64_t, std::uint32_t>> standing;  // lots, kind
    for (auto const& [kind, total] : run)
    {
        auto const priced = result.endAsks.find(kind);
        auto const unpriced = result.endUnpriced.find(kind);
        std::uint64_t const lots = (priced == result.endAsks.end() ? 0 : priced->second.size()) +
                                   (unpriced == result.endUnpriced.end() ? 0 : unpriced->second);
        if (lots)
            standing.emplace_back(lots, kind);
    }
    std::sort(standing.rbegin(), standing.rend());
    for (auto const& [lots, kind] : standing)
    {
        auto const priced = result.endAsks.find(kind);
        std::vector<double> asks = priced == result.endAsks.end() ? std::vector<double>{} : priced->second;
        std::sort(asks.begin(), asks.end());
        out << "| " << LevelKindWord(kind) << " | " << lots << " |" << std::fixed << std::setprecision(2);
        for (std::size_t quarter = 0; quarter <= 4; ++quarter)
            if (asks.empty())
                out << " - |";
            else
                out << ' ' << asks[(asks.size() - 1) * quarter / 4] << " |";
        auto const unpriced = result.endUnpriced.find(kind);
        auto const found = result.endRecords.find(kind);
        AuctionIndex::Record const record = found == result.endRecords.end() ? AuctionIndex::Record{} : found->second;
        out << ' ' << (unpriced == result.endUnpriced.end() ? 0 : unpriced->second) << " | " << run[kind].sales << " | "
            << record.sales << " | " << std::setprecision(0) << record.hours << std::setprecision(4) << " |\n";
    }
    out.unsetf(std::ios::floatfield);
    out << std::setprecision(6);
}

void Print(std::ostream& out, std::string_view name, MarketSim::Market const& market, Result const& result, double ms)
{
    out << "\n<!-- market -->\n# Market simulation: preset " << name << "\n\n";
    out << "- Printed by tests/auction-market-selftest.cpp: " << market.bots.size() << " bots, " << market.hours
        << " model hours, seed " << market.seed << ", " << result.rounds << " rounds of "
        << market.config.PublishSeconds << " s, " << result.publishes << " publications, " << result.visits
        << " visits, " << result.lotsCome << " lots came by (" << result.unitsCome << " units); run in "
        << static_cast<long>(ms) << " ms.\n";
    out << "- Invariants:";
    for (std::size_t invariant = 0; invariant < INVARIANT_COUNT; ++invariant)
        out << (invariant ? "," : "") << ' ' << INVARIANT_WORDS[invariant] << ' ' << result.violations[invariant];
    out << " violations.\n";
    out << "- Copper: start " << Gold(result.moneyStart) << ", income " << Gold(result.injected) << ", spent "
        << Gold(result.spent) << ", vendors paid " << Gold(result.vendorIncome) << ", end " << Gold(result.moneyEnd)
        << ".\n\n";
    out << "## Per model hour and kind\n\n";
    out << "| hour | kind | posts | relists | standing | sales | expiries | buyouts | bids | deposits paid | deposits "
           "lost | vendored | holds | unbought |\n";
    out << "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (std::size_t hour = 0; hour < result.hours.size(); ++hour)
        for (auto const& [kind, tally] : result.hours[hour].kinds)
            out << "| " << hour << " | " << KindWord(kind) << " | " << tally.posts << " | " << tally.relists << " | "
                << tally.standing << " | " << tally.sales << " | " << tally.expiries << " | " << tally.buyouts << " | "
                << tally.bids << " | " << tally.depositsPaid << " | " << tally.depositsLost << " | " << tally.vendored
                << " | " << Reasons(tally.holds) << " | " << Unbought(tally) << " |\n";
    out << "\n## At the end, by kind\n\n";
    out << "| kind | listings | sales | won bids | expiries | sell-through | gold moved | cuts | standing at the end "
           "| vendored | holds | unbought |\n";
    out << "|---|---|---|---|---|---|---|---|---|---|---|---|\n";
    std::uint64_t moved = 0;
    for (auto const& [kind, tally] : result.ByKind())
    {
        std::uint64_t const ended = tally.sales + tally.expiries;
        auto const lots = result.houseLots.find(kind);
        out << "| " << KindWord(kind) << " | " << tally.posts + tally.relists << " | " << tally.sales << " | "
            << tally.won << " | " << tally.expiries << " | ";
        if (ended)
            out << std::fixed << std::setprecision(0)
                << 100.0 * static_cast<double>(tally.sales) / static_cast<double>(ended) << " %";
        else
            out << "-";
        out << " | " << Gold(tally.gold) << " | " << Gold(tally.cuts) << " | "
            << (lots == result.houseLots.end() ? 0 : lots->second) << " | " << tally.vendored << " | "
            << Reasons(tally.holds) << " | " << Unbought(tally) << " |\n";
        moved += tally.gold;
    }
    out << "\nGold moved through the house: " << Gold(moved) << ".\n";
    PrintLevelKinds(out, market, result);
}

// ---- the night (AH1's fixture tests/fixtures/auction-market-night.txt; PLAN 3.2, AH.3) ----
// Its inputs are observations of lab5's night; what the night cannot give is filled as the fixture's assumed sections
// say and marked so in the print. Nothing here is fitted to the night's outcome.
std::string ReadFile(std::string const& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::vector<std::string> Fields(std::string const& line)
{
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true)
    {
        std::size_t const tab = line.find('\t', start);
        fields.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
        if (tab == std::string::npos)
            return fields;
        start = tab + 1;
    }
}

double Number(std::vector<std::string> const& fields, std::size_t at)
{
    return at < fields.size() ? std::strtod(fields[at].c_str(), nullptr) : 0.0;
}

std::uint32_t Whole(double value) { return static_cast<std::uint32_t>(std::max<long long>(std::llround(value), 0)); }

double Unit(std::mt19937& rng) { return (static_cast<double>(rng()) + 0.5) / 4294967296.0; }

// A draw between the observed quartiles, linear between them; the tails stay at the outer quartiles (assumed: the
// fixture holds no more of the distribution)
double Quartile(double unit, std::array<double, 3> const& quartiles)
{
    if (unit <= 0.25)
        return quartiles[0];
    if (unit <= 0.5)
        return quartiles[0] + (quartiles[1] - quartiles[0]) * (unit - 0.25) / 0.25;
    if (unit <= 0.75)
        return quartiles[1] + (quartiles[2] - quartiles[1]) * (unit - 0.5) / 0.25;
    return quartiles[2];
}

struct NightUse
{
    std::uint32_t item{0};
    double rows{0.0};
    std::uint32_t ceilingCopper{0};
};

struct NightBand
{
    std::uint32_t levelLow{0};
    std::uint32_t levelHigh{0};
    double bots{0.0};
    double botHours{0.0};
    double visits{0.0};
    double posts{0.0};
    double relists{0.0};
    double holds{0.0};
    double buys{0.0};
    std::array<double, 3> money{};
    std::array<double, 3> spendable{};
    std::array<double, 3> freeSlots{};
    double incomeIn{0.0};                                     // copper, every source but the auction
    double incomeOut{0.0};                                    // copper, every sink but the auction
    std::vector<std::pair<std::uint32_t, double>> smallBags;  // slots, bots
    std::vector<Arrival> mix;
    std::vector<NightUse> uses;
};

struct NightKind
{
    std::uint64_t posts{0};
    std::uint64_t relists{0};
    std::uint64_t holds{0};
    std::uint64_t sales{0};
    std::uint64_t buys{0};
    std::uint64_t houseLots{0};
    std::map<std::string, std::uint64_t> skips;  // decision rows by reason
};

// One item's listings (`item`) and its bag lines' decision rows by choice and reason (`bagline`)
struct NightItem
{
    std::uint64_t listings{0};
    std::uint64_t buys{0};
    std::map<std::string, std::uint64_t> skips;
};

// A bag's buying rows in one band (`bagline`): the over_ceiling skips' median ask and ceiling, and the rows
struct NightBag
{
    double askQ2{0.0};
    double ceilingQ2{0.0};
    double overRows{0.0};
    double buyRows{0.0};
};

struct Night
{
    std::string header;
    double hours{0.0};
    std::map<std::string, double> values;
    std::array<NightBand, WorldTravel::LEVEL_BAND_COUNT> bands;
    std::map<std::uint32_t, NightKind> kinds;  // by item class
    std::vector<BagRung> ladder;
    std::map<std::uint32_t, NightItem> items;
    std::map<std::pair<std::uint32_t, std::uint32_t>, NightBag> bags;  // by band and item
};

template <typename ClassOf>
void ReadNight(std::string const& text, Night& night, ClassOf const& classOf)
{
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (night.header.empty() && line.rfind("# auction-market-night", 0) == 0)
        {
            night.header = line.substr(2);
            std::size_t const at = line.find(" hours ");
            night.hours = at == std::string::npos ? 0.0 : std::strtod(line.c_str() + at + 7, nullptr);
        }
        if (line.empty() || line[0] == '#')
            continue;
        std::vector<std::string> const row = Fields(line);
        std::string const& tag = row[0];
        std::size_t const band = Whole(Number(row, 1));
        NightBand* const at = band < WorldTravel::LEVEL_BAND_COUNT ? &night.bands[band] : nullptr;
        if (tag == "night" && row.size() > 2)
            night.values[row[1]] = Number(row, 2);
        else if (tag == "band" && at)
        {
            at->levelLow = Whole(Number(row, 2));
            at->levelHigh = Whole(Number(row, 3));
            at->bots = Number(row, 4);
            at->botHours = Number(row, 5);
            at->visits = Number(row, 6);
            at->posts = Number(row, 11);
            at->relists = Number(row, 12);
            at->holds = Number(row, 13);
            at->buys = Number(row, 14);
        }
        else if (tag == "item" && at)
        {
            // arrivals: the item's posts (relists and holds are the rules' outcomes); a lot's units: its units over
            // its listings (C7)
            double const posts = Number(row, 3);
            double const listings = posts + Number(row, 4);
            night.items[Whole(Number(row, 2))].listings += Whole(listings);
            if (posts > 0.0)
                at->mix.push_back(
                    {Whole(Number(row, 2)), std::max<std::uint32_t>(Whole(Number(row, 6) / listings), 1), posts});
        }
        else if (tag == "kind")
        {
            NightKind& kind = night.kinds[Whole(Number(row, 2))];
            kind.posts += Whole(Number(row, 4));
            kind.relists += Whole(Number(row, 5));
            kind.holds += Whole(Number(row, 6));
        }
        else if (tag == "house")
            night.kinds[Whole(Number(row, 1))].houseLots += Whole(Number(row, 3));
        else if (tag == "bagline" && row.size() > 5)
        {
            NightKind& kind = night.kinds[classOf(Whole(Number(row, 2)))];
            NightItem& item = night.items[Whole(Number(row, 2))];
            NightBag& bag = night.bags[{static_cast<std::uint32_t>(band), Whole(Number(row, 2))}];
            if (row[3] == "buy")
            {
                kind.buys += Whole(Number(row, 5));
                item.buys += Whole(Number(row, 5));
                bag.buyRows += Number(row, 5);
            }
            else
            {
                kind.skips[row[4]] += Whole(Number(row, 5));
                item.skips[row[4]] += Whole(Number(row, 5));
                if (row[4] == "over_ceiling")
                {
                    bag.overRows += Number(row, 5);
                    bag.askQ2 = Number(row, 7);
                    bag.ceilingQ2 = Number(row, 10);
                }
            }
        }
        else if (tag == "useline" && at)
        {
            at->uses.push_back({Whole(Number(row, 2)), Number(row, 3), Whole(Number(row, 4))});
            night.kinds[classOf(Whole(Number(row, 2)))].skips["no_offer"] += Whole(Number(row, 3));
        }
        else if (tag == "carried" && at)
            for (std::size_t quartile = 0; quartile < 3; ++quartile)
            {
                at->money[quartile] = Number(row, 3 + quartile);
                at->spendable[quartile] = Number(row, 6 + quartile);
                at->freeSlots[quartile] = Number(row, 9 + quartile);
            }
        else if (tag == "smallbag" && at)
            at->smallBags.push_back({Whole(Number(row, 2)), Number(row, 3)});
        else if (tag == "income" && at && row.size() > 5 && row[3] != "auction")
            (row[2] == "in" ? at->incomeIn : at->incomeOut) += Number(row, 5);
        else if (tag == "ladder")
            night.ladder.push_back({Whole(Number(row, 1)), Whole(Number(row, 2)), Whole(Number(row, 3)), false});
    }
    night.kinds[1].sales = Whole(night.values["sales_containers"]);
}

// ---- the night's skill paths (assumed: the night's build wrote no path lines) ----
// One typical bot per band and craft, weighed by the real SkillPath::Weigh over the dumped recipe index with a market
// view of the model's published snapshot; a bot of the band follows one of them (its pathSlot)
constexpr std::size_t PATH_BOTS = std::size(ProfessionRules::CRAFTS);
constexpr std::array<std::uint32_t, 6> RANK_CAPS = {75, 150, 225, 300, 375, 450};
constexpr std::uint32_t SKILL_PER_LEVEL = 5;  // assumed: a typical crafter's skill at its level

std::string_view CraftName(ProfessionRules::Skill which)
{
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
        if (info.Which == which)
            return info.Name;
    return "?";
}

class NightPaths : public PathSource
{
public:
    NightPaths(std::shared_ptr<Recipes::RecipeIndex const> index, std::unordered_map<std::uint32_t, std::uint32_t> sell,
               AuctionRules::Fees fees, AuctionConfig config, Night const& night)
        : _index(std::move(index)), _sell(std::move(sell)), _fees(fees), _config(config)
    {
        std::set<std::uint32_t> tools;
        std::set<std::uint32_t> categories;
        for (Recipes::Recipe const& recipe : _index->Recipes())
        {
            tools.insert(recipe.tools.begin(), recipe.tools.end());
            categories.insert(recipe.toolCategories.begin(), recipe.toolCategories.end());
        }
        for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        {
            NightBand const& row = night.bands[band];
            std::uint32_t const level = (row.levelLow + row.levelHigh) / 2;
            std::uint64_t const money = Whole(row.money[1]);
            std::uint64_t const reserve = row.money[1] > row.spendable[1] ? Whole(row.money[1] - row.spendable[1]) : 0;
            std::uint32_t const value = std::clamp<std::uint32_t>(level * SKILL_PER_LEVEL, 1, RANK_CAPS.back());
            auto const cap =
                std::find_if(RANK_CAPS.begin(), RANK_CAPS.end(), [value](std::uint32_t top) { return top > value; });
            std::uint32_t const top = cap == RANK_CAPS.end() ? RANK_CAPS.back() : *cap;
            for (std::size_t slot = 0; slot < PATH_BOTS; ++slot)
            {
                ProfessionRules::Craft const& craft = ProfessionRules::CRAFTS[slot];
                SkillPath::PathBot& bot = bots[band][slot];
                bot.level = level;
                for (std::uint8_t cls = 1; cls < 12 && !bot.cls; ++cls)
                    if (craft.Classes & ProfessionRules::ClassBit(cls))
                        bot.cls = cls;
                // SkillPathBridge.h BotOf: the money above the reserve and the rates of the bot's snapshot
                Planner::Snapshot snapshot;
                snapshot.level = static_cast<std::uint8_t>(level);
                snapshot.cls = bot.cls;
                snapshot.money = static_cast<std::uint32_t>(std::min<std::uint64_t>(money, UINT32_MAX));
                bot.money = money - reserve;
                bot.rates = SkillPathBridge::RatesOf(snapshot, reserve,
                                                     Planner::Goals::BandEarnCopperPerMinute(snapshot.level));
                bot.skills = {{static_cast<std::uint16_t>(craft.Which), value, top}};
                if (craft.Gatherer != ProfessionRules::Skill::None)
                    bot.skills.push_back({static_cast<std::uint16_t>(craft.Gatherer), value, top});
                bot.toolsHeld.assign(tools.begin(), tools.end());
                bot.categoriesHeld.assign(categories.begin(), categories.end());
            }
        }
    }

    std::uint32_t SellOf(std::uint32_t item) const
    {
        auto const found = _sell.find(item);
        return found == _sell.end() ? 0 : found->second;
    }

    ::Market::View ViewOf(AuctionIndex::Snapshot const& snapshot) const
    {
        return {std::make_shared<AuctionIndex::Snapshot const>(snapshot), _fees, _config, {}};
    }

    // PathWorld as the skill path selftest builds it (WorldOf): the vendors' sell prices, no lock, no skinnables or
    // waters, the market view, no observed gather rates (the static rule)
    SkillPath::PathWorld WorldOf(::Market::View const& market) const
    {
        return {*_index, {}, [this](std::uint32_t item) { return static_cast<double>(SellOf(item)); }, {}, {}, {},
                market,  {}};
    }

    // The path's lines at its bot's copper weight (PlannerUpkeep.cpp BuyListOf: the newest plan's need), at most a
    // stocking vendor's price (the index's vendor rows, as AuctionRules::Table's vendorStocked reads them)
    std::vector<AuctionRules::BuyLine> LinesOf(SkillPath::Path const& path, SkillPath::PathBot const& bot,
                                               std::function<std::uint32_t(std::uint32_t)> const& held) const
    {
        return AuctionRules::PathLines(
            path.materials, static_cast<std::uint8_t>(Materials::Kind::Auction), {bot.rates.exchange, bot.rates.factor},
            held, [this](std::uint32_t item) { return SellOf(item); },
            [this](std::uint32_t item)
            {
                Recipes::VendorRow const* vendor = _index->Vendor(item);
                return vendor && vendor->stocked ? vendor->buyCopper / std::max<std::uint32_t>(vendor->buyCount, 1)
                                                 : 0u;
            });
    }

    void Weigh(AuctionIndex::Snapshot const& snapshot) override
    {
        auto const start = std::chrono::steady_clock::now();
        view = ViewOf(snapshot);
        SkillPath::PathWorld const world = WorldOf(view);
        for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
            for (std::size_t slot = 0; slot < PATH_BOTS; ++slot)
            {
                paths[band][slot] = SkillPath::Weigh(bots[band][slot], world);
                linesSeen += LinesOf(paths[band][slot], bots[band][slot], [](std::uint32_t) { return 0u; }).size();
            }
        ++weighs;
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    std::vector<AuctionRules::BuyLine> Lines(std::uint8_t band, std::uint32_t slot,
                                             std::function<std::uint32_t(std::uint32_t)> const& held) const override
    {
        return LinesOf(paths[band][slot % PATH_BOTS], bots[band][slot % PATH_BOTS], held);
    }

    std::array<std::array<SkillPath::PathBot, PATH_BOTS>, WorldTravel::LEVEL_BAND_COUNT> bots;
    std::array<std::array<SkillPath::Path, PATH_BOTS>, WorldTravel::LEVEL_BAND_COUNT> paths;  // the last weigh's
    ::Market::View view;                                                                      // the last weigh's
    std::uint32_t weighs{0};
    std::uint64_t linesSeen{0};  // path lines at the full want, over all weighs
    double ms{0.0};

private:
    std::shared_ptr<Recipes::RecipeIndex const> _index;
    std::unordered_map<std::uint32_t, std::uint32_t> _sell;
    AuctionRules::Fees _fees;
    AuctionConfig _config;
};

// The control outside the preset: a material of a typical path (vendor, gathering or recipe its cheapest source) gets
// one fed sale at half that cost and one standing lot in a separate book; the path weighed over that book's snapshot
// must take it from the auction and make a line whose ceiling is its other-source cost, and the buy rule must take the
// standing lot
std::string PathControl(NightPaths const& night)
{
    SkillPath::PathWorld const bare = night.WorldOf(night.ViewOf(AuctionIndex::Snapshot{}));
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        for (std::size_t slot = 0; slot < PATH_BOTS; ++slot)
        {
            SkillPath::PathBot const& bot = night.bots[band][slot];
            SkillPath::Path const before = SkillPath::Weigh(bot, bare);
            auto const material =
                std::find_if(before.materials.begin(), before.materials.end(),
                             [](SkillPath::Material const& each)
                             {
                                 return each.wanted && each.copperEach > 1 &&
                                        each.source != static_cast<std::uint8_t>(Materials::Kind::Blocked);
                             });
            if (material == before.materials.end())
                continue;
            std::int64_t const now = 1000;
            std::uint32_t const fed = material->copperEach / 2;
            AuctionIndex::Book book;
            AuctionIndex::AuctionFacts sold;
            sold.id = 1;
            sold.item = material->item;
            sold.count = 1;
            sold.startBid = fed;
            sold.buyout = fed;
            sold.endTime = now + AuctionIndex::SECONDS_PER_DAY;
            sold.houseId = AuctionRules::HOUSE_NEUTRAL;
            book.Add(sold);
            sold.bid = fed;
            sold.bidder = 2;
            book.Sale(sold, now);
            book.Remove(sold.id);
            AuctionIndex::AuctionFacts standing = sold;
            standing.id = 2;
            standing.bid = 0;
            standing.bidder = 0;
            book.Add(standing);
            AuctionIndex::Snapshot snapshot;
            book.Fill(snapshot, now,
                      static_cast<std::int64_t>(AuctionConfig{}.HistoryDays) * AuctionIndex::SECONDS_PER_DAY);
            SkillPath::Path const after = SkillPath::Weigh(bot, night.WorldOf(night.ViewOf(snapshot)));
            auto const priced =
                std::find_if(after.materials.begin(), after.materials.end(),
                             [&material](SkillPath::Material const& each) { return each.item == material->item; });
            bool const auction = priced != after.materials.end() &&
                                 priced->source == static_cast<std::uint8_t>(Materials::Kind::Auction) &&
                                 priced->otherCopperEach;
            Check(auction, "path control: item " + std::to_string(material->item) + " fed at " + std::to_string(fed) +
                               " c is the path's auction material");
            if (!auction)
                return "path control: the fed material is not taken from the auction";
            std::vector<AuctionRules::BuyLine> const lines =
                night.LinesOf(after, bot, [](std::uint32_t) { return 0u; });
            auto const line = std::find_if(lines.begin(), lines.end(), [&material](AuctionRules::BuyLine const& each)
                                           { return each.item == material->item; });
            // the other-source cost over the bot's need factor against the exchange (AuctionBuyList.h PathLine)
            std::uint64_t const otherCeiling = AuctionRules::Ceiling(
                {static_cast<double>(priced->otherCopperEach), static_cast<double>(priced->otherCopperEach),
                 AuctionRules::ShareOf({bot.rates.exchange, bot.rates.factor})});
            bool const made = line != lines.end() && AuctionRules::CeilingOf(*line) == otherCeiling;
            Check(made, "path control: a path line with ceiling = otherCopperEach " +
                            std::to_string(priced->otherCopperEach) + " over the share, " +
                            std::to_string(otherCeiling));
            if (!made)
                return "path control: no path line at the other-source cost";
            AuctionRules::BuyInput buyer;
            buyer.spendable = bot.money;
            buyer.openBidsMax = AuctionConfig{}.OpenBidsMax;
            buyer.now = now;
            buyer.ownGuid = 3;
            AuctionIndex::ItemEntry const* entry = snapshot.Find(material->item);
            AuctionIndex::CurrentOffers const none;
            AuctionRules::BuyChoice const choice =
                AuctionRules::ChooseLine(entry ? entry->offers : none, *line, AuctionRules::HOUSE_NEUTRAL, {}, buyer);
            Check(choice.kind != AuctionRules::BuyKind::Skip, "path control: the bot buys the fed material");
            std::ostringstream text;
            text << "path control (band " << band << ", " << CraftName(ProfessionRules::CRAFTS[slot].Which)
                 << "): item " << material->item << ", cheapest " << material->copperEach << " c by "
                 << Materials::KindWord(static_cast<Materials::Kind>(material->source)) << "; one sale fed at " << fed
                 << " c makes it an auction material, its path line has " << line->units << " units at the ceiling "
                 << AuctionRules::CeilingOf(*line) << " c (otherCopperEach " << priced->otherCopperEach
                 << "), and the buy rule "
                 << (choice.kind == AuctionRules::BuyKind::Skip ? "skips it" : "buys the standing lot") << " at "
                 << choice.price << " c";
            return text.str();
        }
    Check(false, "path control: a typical path has a material with a source");
    return "path control: no typical path has a material with a source";
}

// ---- presets ----
// A preset is a row: its name, what it sets up and the market it builds from the repo's fixtures and the seed; after
// the run, its own checks and print (the night beside the model)
struct Built
{
    MarketSim::Market market;
    std::function<void(MarketSim::Market const&, Result const&, bool)> after;
};

struct Preset
{
    std::string_view name;
    std::string_view what;
    Built (*make)(std::string const& repo, std::uint32_t seed);
};

Built HandPreset(std::string const&, std::uint32_t seed) { return {HandMarket(seed), {}}; }

std::string Pair(double night, double model)
{
    std::ostringstream text;
    text << std::fixed << std::setprecision(0) << night << " / " << model;
    return text.str();
}

std::string NightSkips(std::map<std::string, std::uint64_t> const& skips)
{
    std::ostringstream text;
    for (auto const& [reason, rows] : skips)
        text << (text.str().empty() ? "" : ", ") << reason << ' ' << rows;
    return text.str().empty() ? "-" : text.str();
}

std::uint64_t Sum(std::array<std::uint64_t, AuctionWords::REASON_COUNT> const& counts)
{
    std::uint64_t total = 0;
    for (std::uint64_t const count : counts)
        total += count;
    return total;
}

double Value(Night const& night, std::string const& name)
{
    auto const found = night.values.find(name);
    return found == night.values.end() ? 0.0 : found->second;
}

// Bag lines by band (AH9's exit): the night's over_ceiling and buy rows on bags, the model's over_ceiling skips and
// bag sales by the buyer's band, and the bags the model sold there
void PrintBagBands(std::ostream& out, Night const& night, MarketSim::Market const& market, Result const& result)
{
    out << "\n### Bag lines by band (night / model)\n\n";
    out << "| band | over_ceiling | buys or sales | budget skips (model) | bags sold (model, item x sales) |\n"
           "|---|---|---|---|---|\n";
    for (std::uint32_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
    {
        double nightOver = 0.0;
        double nightBuys = 0.0;
        for (auto const& [key, bag] : night.bags)
            if (key.first == band)
            {
                nightOver += bag.overRows;
                nightBuys += bag.buyRows;
            }
        std::uint64_t over = 0;
        std::uint64_t sales = 0;
        std::uint64_t budget = 0;
        std::ostringstream sold;
        for (BagRung const& rung : market.ladder)
        {
            auto const found = result.items.find(rung.item);
            if (found == result.items.end())
                continue;
            over += found->second.bagSkips[band][Slot(AuctionWords::Reason::OverCeiling)];
            budget += found->second.bagSkips[band][Slot(AuctionWords::Reason::Budget)];
            if (std::uint64_t const count = found->second.bandSales[band])
            {
                sales += count;
                sold << (sold.str().empty() ? "" : ", ") << rung.item << " (" << rung.slots << ") x" << count;
            }
        }
        out << "| " << band << " | " << Pair(nightOver, static_cast<double>(over)) << " | "
            << Pair(nightBuys, static_cast<double>(sales)) << " | " << budget << " | "
            << (sold.str().empty() ? "-" : sold.str()) << " |\n";
    }
}

// The bot's copper weight at a purse against its reserve, neutral traits, a level of the band (AuctionMarketSim.h
// WeightOf)
AuctionRules::CopperWeight WeightAt(std::uint32_t band, double money, double reserve, float greed = 0.0f)
{
    Planner::Snapshot bot;
    bot.level = static_cast<std::uint8_t>(WorldTravel::LEVEL_BAND_TOP[band]);
    bot.money = Whole(money);
    Planner::Goals::Weights weights;
    weights.greed = greed;
    Planner::Goals::Need const need =
        Planner::Goals::NeedFor(bot, weights, Whole(reserve), Planner::Goals::BandEarnCopperPerMinute(bot.level));
    return {need.exchange, need.factor};
}

// The bag ladder per band (AH9's premise): each bag a band's bots met at the auctioneer (`bagline`), its time worth
// at the band's median free slots over its most worn smallest bag, the ceilings the rules give it there, and the
// night's over_ceiling rows (their median ceiling and ask). A comparison, no input
void PrintLadder(std::ostream& out, Night const& night, MarketSim::Market const& market)
{
    out << "\n### The bag ladder by band (AH9)\n\n";
    out << "Time worth: WorldTravel::BagWorth at the band's default rates, its median free slots (`carried` q2) and "
           "its "
           "most worn smallest bag (`smallbag`); vendor price only where a spawned vendor stocks the bag "
           "(ItemInput::vendorStocked). AH8: the old rule, min(time worth, template price). AH9 at the reserve (share "
           "1), for the band's median bot (`carried` q2 money against money less spendable; its share in brackets) "
           "and flush (twice the reserve), neutral greed. Flush multiple of the time worth by greed -1 / 0 / +1: ";
    for (float const greed : {-1.0f, 0.0f, 1.0f})
        out << (greed > -1.0f ? " / " : "") << std::fixed << std::setprecision(0)
            << 1.0f / AuctionRules::ShareOf(WeightAt(0, 2.0, 1.0, greed)) << "x";
    out << ". Night: the over_ceiling rows' median ceiling and ask (`bagline`, any free slots and bags). Copper.\n\n";
    out << "| band | bag | slots | vendor price | smallest / free | time worth | AH8 | at reserve | median bot | flush "
           "| night ceiling q2 | night ask q2 | over_ceiling rows | buy rows |\n"
           "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (std::uint32_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
    {
        NightBand const& row = night.bands[band];
        std::uint32_t smallest = 0;
        double most = -1.0;
        for (auto const& [slots, bots] : row.smallBags)
            if (bots > most)
            {
                most = bots;
                smallest = slots;
            }
        std::uint32_t const freeSlots = Whole(row.freeSlots[1]);
        AuctionRules::CopperWeight const median = WeightAt(band, row.money[1], row.money[1] - row.spendable[1]);
        AuctionRules::CopperWeight const atReserve = WeightAt(band, 1.0, 1.0);
        AuctionRules::CopperWeight const flush = WeightAt(band, 2.0, 1.0);
        WorldTravel::SlotBand const& slots = market.bands[band].slots;
        WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(WorldTravel::SlotMeasure{}, slots);
        std::vector<BagRung> rungs;
        for (BagRung const& rung : market.ladder)
            if (night.bags.count({band, rung.item}))
                rungs.push_back(rung);
        std::stable_sort(rungs.begin(), rungs.end(),
                         [](BagRung const& left, BagRung const& right) { return left.slots < right.slots; });
        for (BagRung const& rung : rungs)
        {
            NightBag const& seen = night.bags.at({band, rung.item});
            std::uint32_t const worth =
                WorldTravel::BagWorth(rates, freeSlots, rung.slots, smallest, slots.BagHorizonHours);
            std::uint32_t const vendor = rung.stocked ? rung.buyCopper : 0;
            auto const at = [&](AuctionRules::CopperWeight weight)
            { return AuctionRules::CeilingOf(AuctionRules::BagLine(rung.item, worth, vendor, weight)); };
            out << "| " << band << " | " << rung.item << " | " << rung.slots << " | "
                << (vendor ? std::to_string(vendor) : std::string("-")) << " | " << smallest << " / " << freeSlots
                << " | " << worth << " | " << std::min(worth, rung.buyCopper) << " | " << at(atReserve) << " | "
                << at(median) << " (" << std::setprecision(2) << AuctionRules::ShareOf(median) << ") | " << at(flush)
                << " | " << std::fixed << std::setprecision(0) << seen.ceilingQ2 << " | " << seen.askQ2 << " | "
                << seen.overRows << " | " << seen.buyRows << " |\n";
        }
    }
}

void PrintNight(std::ostream& out, Night const& night, NightPaths const& paths, MarketSim::Market const& market,
                Result const& result, std::string const& control)
{
    out.unsetf(std::ios::floatfield);
    out << std::setprecision(6) << "\n## The night beside the model\n\n";
    out << "- Night: `" << night.header << "`: " << Value(night, "bot_hours") << " bot hours, " << Value(night, "bots")
        << " bots. Model: " << market.bots.size() << " bots (a band's bot hours over " << night.hours << " h), "
        << market.hours << " model hours.\n";
    out << "- From the night: visits per bot hour (`band` visits / bot_hours), lots per bot hour (`band` posts / "
           "bot_hours) and their mix (`item` posts, units per lot = units / listings), income and spending per bot "
           "hour (`income` without source auction), purse and spendable (`carried` quartiles, one draw per bot), free "
           "slots (`carried` quartiles), the bag ladder (`ladder`), use lines (`useline`: a bot has one with the "
           "chance rows / band visits, one unit, worth = ceiling_copper_q2, built by AuctionRules::UseLine at the "
           "bot's weight at each visit as PlannerUpkeep.cpp BuyListOf).\n";
    out << "- Assumed (the fixture's assumed sections): reserve = money less spendable at the bot's draw; the smallest "
           "bag from `smallbag` (the night's end); the stream of lots above (only listed lots are seen: lots the bots "
           "held or sold to vendors do not come by); between the quartiles a linear draw, the tails at q1 and q3; "
           "path lines from SkillPath::Weigh of one typical bot per band and craft (below); the house starts empty "
           "and the bots carry no stock (U2).\n";
    out << "- Not inputs: the bag lines' ceilings (`bagline` ceilings are a comparison only: the model's bag lines "
           "are AuctionRules::BagLine of WorldTravel::BagWorth at the bot's weight at each visit: NeedFor with its "
           "reserve, neutral traits, as PlannerUpkeep.cpp BuyListOf).\n\n";
    out << "### By kind (night / model)\n\n";
    out << "| kind | listings | posts | relists | holds | sales | buys | unbought: night | unbought: model | in the "
           "house at the end |\n";
    out << "|---|---|---|---|---|---|---|---|---|---|\n";
    std::map<std::uint32_t, KindTally> const model = result.ByKind();
    std::set<std::uint32_t> kinds;
    for (auto const& [kind, tally] : night.kinds)
        kinds.insert(kind);
    for (auto const& [kind, tally] : model)
        kinds.insert(kind);
    for (std::uint32_t const kind : kinds)
    {
        auto const seen = night.kinds.find(kind);
        NightKind const empty;
        NightKind const& at = seen == night.kinds.end() ? empty : seen->second;
        auto const ran = model.find(kind);
        KindTally const none;
        KindTally const& tally = ran == model.end() ? none : ran->second;
        auto const lots = result.houseLots.find(kind);
        out << "| " << KindWord(kind) << " | "
            << Pair(static_cast<double>(at.posts + at.relists), static_cast<double>(tally.posts + tally.relists))
            << " | " << Pair(static_cast<double>(at.posts), static_cast<double>(tally.posts)) << " | "
            << Pair(static_cast<double>(at.relists), static_cast<double>(tally.relists)) << " | "
            << Pair(static_cast<double>(at.holds), static_cast<double>(Sum(tally.holds))) << " | "
            << Pair(static_cast<double>(at.sales), static_cast<double>(tally.sales)) << " | "
            << Pair(static_cast<double>(at.buys), static_cast<double>(tally.sales)) << " | " << NightSkips(at.skips)
            << " | " << Unbought(tally) << " | "
            << Pair(static_cast<double>(at.houseLots),
                    static_cast<double>(lots == result.houseLots.end() ? 0 : lots->second))
            << " |\n";
    }
    KindTally const total = result.Total();
    std::uint64_t modelOver = 0;
    std::uint64_t modelNone = 0;
    for (auto const& owner : total.skips)
    {
        modelOver += owner[Slot(AuctionWords::Reason::OverCeiling)];
        modelNone += owner[Slot(AuctionWords::Reason::NoOffer)];
    }
    out << "\nNight sales are AuctionSale events of online sellers only; night buys are the `bagline` buy rows "
           "(AuctionBuy events: "
        << Value(night, "buys") << "); a model sale is a buy. Totals (night / model): listings "
        << Pair(Value(night, "listings"), static_cast<double>(total.posts + total.relists)) << ", sales "
        << Pair(Value(night, "sales"), static_cast<double>(total.sales)) << ", holds "
        << Pair(Value(night, "holds"), static_cast<double>(Sum(total.holds))) << ", unbought over_ceiling "
        << Pair(Value(night, "skip_over_ceiling"), static_cast<double>(modelOver)) << ", no_offer "
        << Pair(Value(night, "skip_no_offer"), static_cast<double>(modelNone)) << ", expiries - / " << total.expiries
        << ", visits " << Pair(Value(night, "visits"), static_cast<double>(result.visits)) << ".\n\n";
    out << "### By band (night / model)\n\n";
    out << "| band | levels | bot hours | visits | listings | buys |\n|---|---|---|---|---|---|\n";
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
    {
        NightBand const& row = night.bands[band];
        out << "| " << band << " | " << row.levelLow << "-" << row.levelHigh << " | " << std::fixed
            << std::setprecision(0) << row.botHours << " | "
            << Pair(row.visits, static_cast<double>(result.bandVisits[band])) << " | "
            << Pair(row.posts + row.relists, static_cast<double>(result.bandListings[band])) << " | "
            << Pair(row.buys, static_cast<double>(result.bandBuys[band])) << " |\n";
    }
    out << "\n### Bags (night / model)\n\n";
    out << "The ladder's bags with a listing or a bag line in either. Unbought: decision rows (night) and skips "
           "(model) "
           "by reason. A bag is a candidate only above the bot's smallest bag (PlannerUpkeep.cpp:1042); the smallest "
           "bag is the night's end state (`smallbag`, after the night's purchases), by band in slots: bots:";
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
    {
        out << (band ? ";" : "") << " band " << band;
        for (auto const& [slots, bots] : night.bands[band].smallBags)
            out << ' ' << slots << ':' << std::fixed << std::setprecision(0) << bots;
    }
    out << ".\n\n| bag | slots | vendor price | listings | sales or buys | unbought: night | unbought: model |\n"
           "|---|---|---|---|---|---|---|\n";
    std::vector<BagRung> ladder = night.ladder;
    std::stable_sort(ladder.begin(), ladder.end(),
                     [](BagRung const& left, BagRung const& right) { return left.slots < right.slots; });
    for (BagRung const& rung : ladder)
    {
        auto const seen = night.items.find(rung.item);
        auto const ran = result.items.find(rung.item);
        if (seen == night.items.end() && ran == result.items.end())
            continue;
        NightItem const noNight;
        ItemTally const noModel;
        NightItem const& at = seen == night.items.end() ? noNight : seen->second;
        ItemTally const& tally = ran == result.items.end() ? noModel : ran->second;
        out << "| " << rung.item << " | " << rung.slots << " | " << rung.buyCopper << " | "
            << Pair(static_cast<double>(at.listings), static_cast<double>(tally.listings)) << " | "
            << Pair(static_cast<double>(at.buys), static_cast<double>(tally.sales)) << " | " << NightSkips(at.skips)
            << " | " << Reasons(tally.skips) << " |\n";
    }
    PrintBagBands(out, night, market, result);
    PrintLadder(out, night, market);
    out << "\n### Path lines (assumed input)\n\n";
    out << "Weighed " << paths.weighs << " times (the start and every model hour), " << static_cast<long>(paths.ms)
        << " ms in all; path lines at the full want over all weighs: " << paths.linesSeen
        << ". One typical bot per band and craft: the band's middle level, the craft and its gatherer at "
        << SKILL_PER_LEVEL
        << " points per level (assumed), the band's median purse above its reserve, rates by "
           "SkillPathBridge::RatesOf, every tool. Materials of the last weigh as `item xunits: copper each by "
           "source`; a path line needs the auction as the cheapest source, which needs a typical price "
           "(SkillPathRules.h:948-968, AuctionBuyList.h PathLines).\n\n";
    out << "| band | craft | level | skill | path | materials | with a typical price | from the auction | path lines "
           "| materials (cheapest source) |\n|---|---|---|---|---|---|---|---|---|---|\n";
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        for (std::size_t slot = 0; slot < PATH_BOTS; ++slot)
        {
            SkillPath::PathBot const& bot = paths.bots[band][slot];
            SkillPath::Path const& path = paths.paths[band][slot];
            std::size_t typical = 0;
            std::size_t auction = 0;
            std::ostringstream list;
            for (SkillPath::Material const& material : path.materials)
            {
                typical += paths.view.Typical(material.item).unitPrice ? 1 : 0;
                auction += material.source == static_cast<std::uint8_t>(Materials::Kind::Auction) ? 1 : 0;
                list << (list.str().empty() ? "" : ", ") << material.item << " x" << material.used << ": "
                     << material.copperEach << " c by "
                     << Materials::KindWord(static_cast<Materials::Kind>(material.source));
            }
            out << "| " << band << " | " << CraftName(ProfessionRules::CRAFTS[slot].Which) << " | " << bot.level
                << " | " << bot.skills[0].value << "/" << bot.skills[0].max << " | "
                << SkillPath::ReasonWord(path.reason) << " | " << path.materials.size() << " | " << typical << " | "
                << auction << " | " << paths.LinesOf(path, bot, [](std::uint32_t) { return 0u; }).size() << " | "
                << (list.str().empty() ? "-" : list.str()) << " |\n";
        }
    out << "\n" << control << ".\n";
}

// An item's row of the market from its template and its reference value
Goods GoodsRow(std::unordered_map<std::uint32_t, AuctionRules::ItemInput> const& templates,
               AuctionRules::Table const& table, std::uint32_t item)
{
    auto const found = templates.find(item);
    AuctionRules::ItemReference const* reference = table.Find(item);
    Goods goods;
    goods.item = item;
    goods.reference = reference ? reference->copper : 0;
    if (found == templates.end())
        return goods;
    goods.classId = found->second.classId;
    goods.quality = found->second.quality;
    goods.sellPrice = found->second.sellPrice;
    goods.requiredLevel = found->second.requiredLevel;
    goods.itemLevel = found->second.itemLevel;
    goods.inventoryType = found->second.inventoryType;
    return goods;
}

Built NightPreset(std::string const& repo, std::uint32_t seed)
{
    Built built;
    MarketSim::Market& market = built.market;
    market.seed = seed;
    auto const night = std::make_shared<Night>();
    std::string const text = ReadFile(repo + "/tests/fixtures/auction-market-night.txt");
    auto const index = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    bool const recipes =
        Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *index, error);
    Check(recipes, "night: the recipe index dump parses: " + error);
    std::vector<AuctionRules::ItemInput> inputs;
    std::string core;
    bool const parsed =
        AuctionRules::ParseInputs(ReadFile(repo + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error);
    Check(parsed, "night: the reference inputs parse: " + error);
    Check(!text.empty(), "night: the fixture reads");
    if (!recipes || !parsed || text.empty())
        return built;
    std::unordered_map<std::uint32_t, AuctionRules::ItemInput> templates;
    std::unordered_map<std::uint32_t, std::uint32_t> sell;
    for (AuctionRules::ItemInput const& input : inputs)
    {
        templates[input.id] = input;
        sell[input.id] = input.sellPrice;
    }
    auto const classOf = [&templates](std::uint32_t item)
    {
        auto const found = templates.find(item);
        return found == templates.end() ? UNKNOWN_CLASS : found->second.classId;
    };
    ReadNight(text, *night, classOf);
    Check(night->hours > 0.0 && night->values.count("bot_hours"), "night: the fixture's header and night rows read");
    if (!(night->hours > 0.0))
        return built;
    market.hours = night->hours;
    market.ladder = night->ladder;
    for (BagRung& rung : market.ladder)
    {
        auto const found = templates.find(rung.item);
        rung.stocked = found != templates.end() && found->second.vendorStocked;
    }
    // The reference value as AuctionRules::Tables builds it (auction-rules-selftest.cpp Tables)
    AuctionRules::Table const table = AuctionRules::Build(inputs, *index);
    std::set<std::uint32_t> items;
    for (BagRung const& rung : night->ladder)
        items.insert(rung.item);
    std::mt19937 rng(seed);
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
    {
        NightBand const& row = night->bands[band];
        Band& model = market.bands[band];
        model.slots = WorldTravel::DEFAULT_SLOT_BANDS[band];
        if (!(row.botHours > 0.0))
            continue;
        model.visitsPerHour = row.visits / row.botHours;
        model.lotsPerHour = row.posts / row.botHours;
        model.mix = row.mix;
        model.incomePerHour = row.incomeIn / row.botHours;
        model.spendPerHour = row.incomeOut / row.botHours;
        for (Arrival const& arrival : row.mix)
            items.insert(arrival.item);
        for (NightUse const& use : row.uses)
            items.insert(use.item);
        double bagBots = 0.0;
        for (auto const& [slots, bots] : row.smallBags)
            bagBots += bots;
        std::uint32_t const count = Whole(row.botHours / night->hours);
        for (std::uint32_t at = 0; at < count; ++at)
        {
            BotSetup bot;
            bot.band = static_cast<std::uint8_t>(band);
            double const unit = Unit(rng);
            double const money = Quartile(unit, row.money);
            double const spendable = Quartile(unit, row.spendable);
            bot.money = Whole(money);
            bot.reserve = money > spendable ? Whole(money - spendable) : 0;
            bot.freeSlots = Whole(Quartile(Unit(rng), row.freeSlots));
            double pick = Unit(rng) * bagBots;
            for (auto const& [slots, bots] : row.smallBags)
            {
                bot.smallestBag = slots;
                if ((pick -= bots) < 0.0)
                    break;
            }
            for (NightUse const& use : row.uses)
                if (Unit(rng) * row.visits < use.rows)
                {
                    // PlannerUpkeep.cpp BuyListOf: the price of one unit where a vendor stocks it, the template's
                    // sell price; priced at the bot's weight at each visit (AuctionMarketSim.h AtWeight)
                    auto const found = templates.find(use.item);
                    std::uint32_t const vendorEach =
                        found == templates.end() || !found->second.vendorStocked
                            ? 0
                            : found->second.buyPrice / std::max<std::uint32_t>(found->second.buyCount, 1);
                    bot.lines.push_back(AuctionRules::UseLine(use.item, 1, use.ceilingCopper, vendorEach,
                                                              found == templates.end() ? 0 : found->second.sellPrice,
                                                              {}));
                }
            bot.pathSlot = at % PATH_BOTS;
            market.bots.push_back(bot);
        }
    }
    for (std::uint32_t const item : items)
        market.goods.push_back(GoodsRow(templates, table, item));
    auto const paths = std::make_shared<NightPaths>(index, std::move(sell), market.fees, market.config, *night);
    market.paths = paths;
    built.after = [night, paths](MarketSim::Market const& ran, Result const& result, bool print)
    {
        std::string const control = PathControl(*paths);
        if (print)
            PrintNight(std::cout, *night, *paths, ran, result, control);
        else
            std::cout << "night paths: " << paths->weighs << " weighs in " << static_cast<long>(paths->ms)
                      << " ms, path lines over all weighs " << paths->linesSeen << "\n"
                      << control << '\n';
    };
    return built;
}

// ---- the gear presets (PLAN 3.2, AH5) ----
// gear-no-buyer is the night as it is: it has no gear line. gear-buyers-arrive adds gear buyers from a later model
// hour on; all of what they are is assumed, and the print says so. gear-buyers-worth (gear WG7) is the same draw with
// each line's worth from GearWorthRules.h (R3) instead of the item's reference value
constexpr std::uint32_t ITEM_CLASS_WEAPON = 2;
constexpr std::uint32_t ITEM_CLASS_ARMOR = 4;
constexpr std::size_t GEAR_LINES = 17;   // assumed: as many as the equipment slots; the draw ignores slots
constexpr double GEAR_FROM_HOUR = 7.0;   // assumed: the first full model hour after the night's 6.7
constexpr double GEAR_RUN_HOURS = 48.0;  // assumed: the longest listing duration, so the house turns over
// gear-buyers-worth: the share of the bot's gear strength a line adds, drawn per line (gear-worth-selftest's ladder
// gains); the summed score is any positive number, since the worth reads the share
constexpr std::array<double, 5> GEAR_GAINS = {0.01, 0.02, 0.03, 0.05, 0.10};
constexpr float GEAR_SCORE_SUM = 100.0f;

enum class GearBuyers : std::uint8_t
{
    None,         // gear-no-buyer
    ByReference,  // gear-buyers-arrive: worth = the item's reference value
    ByWorth       // gear-buyers-worth: worth = GearWorth::Worth
};

bool IsGear(std::uint32_t classId) { return classId == ITEM_CLASS_WEAPON || classId == ITEM_CLASS_ARMOR; }

// The sim's WeightOf (AuctionMarketSim.h) at the bot's starting purse and reserve
AuctionRules::CopperWeight SetupWeight(BotSetup const& bot)
{
    Planner::Snapshot snapshot;
    snapshot.level = static_cast<std::uint8_t>(WorldTravel::LEVEL_BAND_TOP[bot.band]);
    snapshot.money =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(bot.money, std::numeric_limits<std::uint32_t>::max()));
    Planner::Goals::Need const need = Planner::Goals::NeedFor(snapshot, Planner::Goals::Weights{}, bot.reserve,
                                                              Planner::Goals::BandEarnCopperPerMinute(snapshot.level));
    return {need.exchange, need.factor};
}

// A gear line worth what GearWorthRules.h gives a bot of the item's required level for the drawn gain into an empty
// slot: the band's configured earn rate (the user's open question on the earn rate changes this input only), the
// band's hours per level, the item's level; priced as the visit prices it (GearWorth::GearLine, vendor payout as the
// excess worth)
AuctionRules::BuyLine WorthLine(Goods const& goods, double gain, AuctionRules::CopperWeight weight)
{
    std::uint32_t const level = std::max<std::uint32_t>(1, goods.requiredLevel);
    GearWorth::WorthInput in;
    in.itemScore = static_cast<float>(gain) * GEAR_SCORE_SUM;
    in.wornScore = 0.0f;
    in.summedScore = GEAR_SCORE_SUM;
    in.level = level;
    in.itemLevel = goods.itemLevel;
    in.earnCopperPerMinute =
        static_cast<float>(WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)].EarnCopperPerMinute);
    in.hoursPerLevel = GearWorth::HoursPerLevel(level);
    AuctionRules::BuyLine line = GearWorth::GearLine(goods.item, GearWorth::Worth(in), 0, weight);
    line.excessUnitWorth = goods.sellPrice;
    return line;
}

// Gear per model hour; with buyers, what they are and when sales and listings came back
void PrintGear(std::ostream& out, MarketSim::Market const& market, Result const& result, GearBuyers buyers)
{
    std::set<std::uint32_t> soldKinds;  // gear kinds with a sale in the run
    for (HourTally const& hour : result.hours)
        for (auto const& [kind, tally] : hour.levelKinds)
            if (tally.sales && IsGear((kind >> 16) & 0xFF))
                soldKinds.insert(kind);
    struct GearHour
    {
        std::uint64_t listings{0};
        std::uint64_t sales{0};
        std::uint64_t standing{0};
        std::uint64_t vendored{0};
        std::uint64_t soldKindListings{0};
    };
    std::vector<GearHour> rows(result.hours.size());
    for (std::size_t hour = 0; hour < result.hours.size(); ++hour)
    {
        for (auto const& [classId, tally] : result.hours[hour].kinds)
            if (IsGear(classId))
            {
                rows[hour].listings += tally.posts + tally.relists;
                rows[hour].sales += tally.sales;
                rows[hour].standing += tally.standing;
                rows[hour].vendored += tally.vendored;
            }
        for (auto const& [kind, tally] : result.hours[hour].levelKinds)
            if (soldKinds.count(kind))
                rows[hour].soldKindListings += tally.listings;
    }
    out << "\n## Gear (weapons and armor) per model hour\n\n";
    if (buyers == GearBuyers::None)
        out << "- No bot holds a gear line (the night as it is): units wanted " << result.gearUnitsWanted << ".\n";
    else
    {
        out << "- Assumed buyers: each of the " << market.bots.size() << " model bots takes up " << GEAR_LINES
            << " gear lines (a count; the draw ignores slots) at its first visit from model hour " << GEAR_FROM_HOUR
            << " on. A line is one unit of one item, drawn without replacement from the gear of its band's lot stream "
               "by the lots' weights (items with a reference value). ";
        if (buyers == GearBuyers::ByReference)
            out << "Worth = the item's reference value, no other way of getting it (AuctionRules::LineOf, owner "
                   "gear). ";
        else
            out << "Worth = GearWorth::Worth (GearWorthRules.h) of a bot at the item's required level (at least 1) "
                   "into an empty slot: the gain an assumed share of its gear strength drawn per line from 1, 2, 3, 5 "
                   "and 10 %, the band's configured earn rate (DEFAULT_SLOT_BANDS), the band's hours per level, the "
                   "item's level; the line as the visit builds it (GearWorth::GearLine at the bot's weight at its "
                   "starting purse and reserve, the vendor payout as excess worth). ";
        out << "A bought line goes, so the demand is finite; money, visits, lots and income stay the night's. Units "
               "wanted "
            << result.gearUnitsWanted << ", unbought at the end " << result.gearUnitsLeft << ".\n";
    }
    out << "- Gear kinds with a sale in the run: " << soldKinds.size() << ".\n\n";
    out << "| hour | listings | sales | lots standing | vendored | listings of the gear kinds with a sale |\n"
           "|---|---|---|---|---|---|\n";
    for (std::size_t hour = 0; hour < rows.size(); ++hour)
        out << "| " << HourWord(market, hour) << " | " << rows[hour].listings << " | " << rows[hour].sales << " | "
            << rows[hour].standing << " | " << rows[hour].vendored << " | " << rows[hour].soldKindListings << " |\n";
    constexpr std::size_t from = static_cast<std::size_t>(GEAR_FROM_HOUR);
    if (buyers == GearBuyers::None || rows.size() <= from)
        return;
    auto const first = [&rows](auto const& holds)
    {
        for (std::size_t hour = from; hour < rows.size(); ++hour)
            if (holds(rows[hour]))
                return "hour " + std::to_string(hour) + " (model hour " + std::to_string(hour - from + 1) +
                       " after the buyers arrive)";
        return std::string("no hour of the run");
    };
    GearHour const before = rows[from - 1];
    out << "\n- First hour with a gear sale: " << first([](GearHour const& row) { return row.sales > 0; }) << ".\n";
    out << "- First hour with more gear listings than hour " << from - 1 << " (" << before.listings
        << "): " << first([&before](GearHour const& row) { return row.listings > before.listings; }) << ".\n";
    out << "- First hour with more listings of the gear kinds with a sale than hour " << from - 1 << " ("
        << before.soldKindListings
        << "): " << first([&before](GearHour const& row) { return row.soldKindListings > before.soldKindListings; })
        << ".\n";
}

Built GearPreset(std::string const& repo, std::uint32_t seed, GearBuyers buyers)
{
    Built built = NightPreset(repo, seed);
    MarketSim::Market& market = built.market;
    if (buyers != GearBuyers::None)
    {
        market.hours = GEAR_RUN_HOURS;
        std::unordered_map<std::uint32_t, Goods> goods;
        for (Goods const& each : market.goods)
            goods[each.item] = each;
        // A generator of their own: the night's bots stay as they are; the gains another, so both presets draw the
        // same items
        std::mt19937 rng(seed ^ 0x9e3779b9u);
        std::mt19937 gains(seed ^ 0x51ed270bu);
        for (BotSetup& bot : market.bots)
        {
            AuctionRules::CopperWeight const weight = SetupWeight(bot);
            std::vector<std::pair<double, std::uint32_t>> drawn;  // key, item: the smallest keys are the draw
            for (Arrival const& arrival : market.bands[bot.band].mix)
            {
                Goods const& each = goods[arrival.item];
                if (IsGear(each.classId) && each.reference && arrival.weight > 0.0)
                    drawn.emplace_back(-std::log(Unit(rng)) / arrival.weight, arrival.item);
            }
            std::size_t const count = std::min(GEAR_LINES, drawn.size());
            std::partial_sort(drawn.begin(), drawn.begin() + count, drawn.end());
            for (std::size_t at = 0; at < count; ++at)
            {
                Goods const& each = goods[drawn[at].second];
                if (buyers == GearBuyers::ByWorth)
                    bot.laterLines.push_back(WorthLine(each, GEAR_GAINS[gains() % GEAR_GAINS.size()], weight));
                else
                    bot.laterLines.push_back(AuctionRules::LineOf(LineOwner::Gear, each.item, 1,
                                                                  static_cast<double>(each.reference), -1.0, 1.0f,
                                                                  each.sellPrice));
            }
            bot.laterFromHours = GEAR_FROM_HOUR;
        }
    }
    built.after = [buyers](MarketSim::Market const& ran, Result const& result, bool print)
    {
        if (buyers != GearBuyers::None && ran.hours > GEAR_FROM_HOUR)
            Check(result.gearUnitsWanted > 0, "gear buyers: the bots took up gear lines");
        if (print)
            PrintGear(std::cout, ran, result, buyers);
    };
    return built;
}

Built GearNoBuyerPreset(std::string const& repo, std::uint32_t seed)
{
    return GearPreset(repo, seed, GearBuyers::None);
}

Built GearBuyersPreset(std::string const& repo, std::uint32_t seed)
{
    return GearPreset(repo, seed, GearBuyers::ByReference);
}

Built GearWorthPreset(std::string const& repo, std::uint32_t seed)
{
    return GearPreset(repo, seed, GearBuyers::ByWorth);
}

// ---- the cold start (auction house round 2 AH8, PLAN 3.4) ----
// An empty history and house. The night's bots sell gathered surplus: every lot that comes by is one of the gathered
// goods of three kinds that their band's crafters need (assumed: the night listed no ore, bar or gathered herb); the
// same bots buy the lines of their skill path and nothing else. Two arms with the same seed:
// "before" sets the standing time longer than the run, so no offer ever prices an item (only a sale does, the rule
// before AH8); "after" keeps the default
constexpr std::uint32_t ITEM_CLASS_TRADE_GOODS = 7;
constexpr std::size_t TRADE_KIND_COUNT = 3;
constexpr std::array<std::uint32_t, TRADE_KIND_COUNT> TRADE_SUBCLASSES = {5, 7, 9};  // item_template's
constexpr std::array<std::string_view, TRADE_KIND_COUNT> TRADE_WORDS = {"cloth", "ore and bars", "herbs"};
constexpr double COLD_RUN_HOURS = 48.0;  // assumed: the longest listing duration, as the gear run's
constexpr std::size_t EXIT_BAND_FIRST = 1;
constexpr std::size_t EXIT_BAND_LAST = 3;
constexpr std::size_t PRICE_ITEMS = 2;  // per kind, the items whose price the print follows

struct TradeItem
{
    std::size_t kind{0};
    std::string name;
};

using TradeItems = std::map<std::uint32_t, TradeItem>;  // by item

struct ColdArm
{
    std::string_view name;
    std::uint32_t standingSeconds{0};
    Result const* result{nullptr};
    NightPaths const* paths{nullptr};
};

bool OfKind(TradeItems const& trade, std::uint32_t item, std::size_t kind)
{
    auto const found = trade.find(item);
    return found != trade.end() && found->second.kind == kind;
}

// A kind's sales to the buyers of the level bands first to last
std::uint64_t KindSales(TradeItems const& trade, Result const& result, std::size_t kind, std::size_t first,
                        std::size_t last)
{
    std::uint64_t total = 0;
    for (auto const& [item, tally] : result.items)
        if (OfKind(trade, item, kind))
            for (std::size_t band = first; band <= last; ++band)
                total += tally.bandSales[band];
    return total;
}

// A kind's path buyouts and bids, every band
std::uint64_t KindPlaced(TradeItems const& trade, Result const& result, std::size_t kind)
{
    std::uint64_t total = 0;
    for (auto const& [item, tally] : result.items)
        if (OfKind(trade, item, kind))
            for (std::uint64_t const count : tally.pathPlaced)
                total += count;
    return total;
}

// An item of the kind had a standing price (by offers) at some hour's end and a path line for it met an offer under its
// ceiling at the auctioneer (bought, refused, or skipped for a reason other than no offer or an offer over the ceiling:
// since WPC15 a line of a material the path gets otherwise asks at its own cost, and a market dearer than that is no
// fault)
bool KindStandingAsked(TradeItems const& trade, Result const& result, std::size_t kind)
{
    for (auto const& [item, tally] : result.items)
    {
        if (!OfKind(trade, item, kind))
            continue;
        std::uint64_t asked = 0;
        for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
            asked += tally.pathPlaced[band] + tally.pathRefused[band] + Sum(tally.pathSkips[band]) -
                     tally.pathSkips[band][MarketSim::Slot(AuctionWords::Reason::NoOffer)] -
                     tally.pathSkips[band][MarketSim::Slot(AuctionWords::Reason::OverCeiling)];
        bool const stood = std::any_of(result.hours.begin(), result.hours.end(),
                                       [item](MarketSim::HourTally const& hour)
                                       {
                                           auto const price = hour.prices.find(item);
                                           return price != hour.prices.end() &&
                                                  price->second.basis == AuctionIndex::PriceBasis::Offers;
                                       });
        if (asked && stood)
            return true;
    }
    return false;
}

std::uint64_t PathPlaced(Result const& result)
{
    std::uint64_t total = 0;
    for (auto const& [item, tally] : result.items)
        for (std::uint64_t const count : tally.pathPlaced)
            total += count;
    return total;
}

// A path's trade goods: units over the stretch, the cheapest source's cost and word
std::string TradeMaterials(TradeItems const& trade, NightPaths const& paths, SkillPath::Path const& path)
{
    std::ostringstream text;
    for (SkillPath::Material const& material : path.materials)
        if (auto const found = trade.find(material.item); found != trade.end())
            text << (text.str().empty() ? "" : ", ") << found->second.name << " x" << material.used << ": "
                 << material.copperEach << " c by "
                 << Materials::KindWord(static_cast<Materials::Kind>(material.source))
                 << (paths.view.Typical(material.item).unitPrice ? "" : " (no price)");
    return text.str().empty() ? "-" : text.str();
}

void PrintColdStart(std::ostream& out, MarketSim::Market const& market, TradeItems const& trade,
                    std::array<ColdArm, 2> const& arms)
{
    out.unsetf(std::ios::floatfield);
    out << std::setprecision(6) << "\n## The cold start: before and after\n\n";
    out << "- Arms (same bots, same seed, " << market.hours << " model hours, assumed): " << arms[0].name
        << " has the standing time " << arms[0].standingSeconds
        << " s, longer than the run, so only a sale prices an item; " << arms[1].name << " has the standing time "
        << arms[1].standingSeconds << " s (Playerbots.Auction.Market.StandingSeconds, the default). The sections above "
        << "this one are the " << arms[1].name << " arm.\n";
    out << "- From the night: the bots (count, purse, reserve, free slots), visits, income and lots per bot hour, and "
           "the units of a lot (the mean of its listings of the three kinds).\n";
    out << "- Assumed sellers (the night listed no ore, bar or herb a gatherer brings): every lot that comes by is "
           "gathered surplus of one of the three kinds (item class 7, subclass 5 cloth, 7 metal and stone, 9 herb), "
           "drawn evenly from the items of its band: what a recipe of one of the band's typical crafters needs "
           "(learnable by the rank's top, not grey at its skill, and what its made reagents are made of; the dumped "
           "recipe index), no vendor stocks, and either no recipe makes or a gatherer's does. By band:";
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        out << (band ? ";" : "") << " band " << band << ' ' << market.bands[band].mix.size() << " items";
    out << ". Items a vendor pays more for than a listing is worth go to the vendor, as the bags' plan says.\n";
    out << "- Assumed buyers (the night wrote no path lines): every bot follows one typical path bot of its band, "
           "which has its craft and no gathering skill (it buys what it does not gather) and climbs a stretch without "
           "asking what the climb brings (PathBot::anyStretch: the model prices no products, so a climb is worth "
           "nothing to it otherwise); level, skill at "
        << SKILL_PER_LEVEL << " points per level, purse and tools as the preset night's. No use or bag line.\n\n";

    out << "### Totals\n\n| arm | lots listed | sales | expiries | path lines over all weighs | path buyouts and bids "
           "| items priced at the end: by sales | by offers |\n|---|---|---|---|---|---|---|---|\n";
    for (ColdArm const& arm : arms)
    {
        KindTally const total = arm.result->Total();
        std::size_t bySales = 0;
        std::size_t byOffers = 0;
        for (auto const& [item, point] : arm.result->hours.back().prices)
            ++(point.basis == AuctionIndex::PriceBasis::Sales ? bySales : byOffers);
        out << "| " << arm.name << " | " << total.posts + total.relists << " | " << total.sales << " | "
            << total.expiries << " | " << arm.paths->linesSeen << " | " << PathPlaced(*arm.result) << " | " << bySales
            << " | " << byOffers << " |\n";
    }

    out << "\n### Sales per kind by the buyer's level band (before / after)\n\n| kind |";
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        out << " band " << band << " |";
    out << "\n|---|---|---|---|---|---|\n";
    for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
    {
        out << "| " << TRADE_WORDS[kind] << " |";
        for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
            out << ' ' << KindSales(trade, *arms[0].result, kind, band, band) << " / "
                << KindSales(trade, *arms[1].result, kind, band, band) << " |";
        out << '\n';
    }

    out << "\n### Unbought path lines by cause\n\n";
    out << "Counted per visit and line: the buy rule's skips by reason, and the buys the core refused (the lot was "
           "gone, the bot's own, outbid or beyond the purse). An arm without a row had no path line: the cause is then "
           "in the paths below.\n\n";
    out << "| arm | kind | band | bought or bid | unbought by cause |\n|---|---|---|---|---|\n";
    for (ColdArm const& arm : arms)
        for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
            for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
            {
                std::uint64_t placed = 0;
                std::uint64_t refused = 0;
                std::array<std::uint64_t, AuctionWords::REASON_COUNT> skips{};
                for (auto const& [item, tally] : arm.result->items)
                {
                    if (!OfKind(trade, item, kind))
                        continue;
                    placed += tally.pathPlaced[band];
                    refused += tally.pathRefused[band];
                    for (std::size_t reason = 0; reason < skips.size(); ++reason)
                        skips[reason] += tally.pathSkips[band][reason];
                }
                if (!placed && !refused && !Sum(skips))
                    continue;
                std::string causes = Sum(skips) ? Reasons(skips) : std::string();
                if (refused)
                    causes += (causes.empty() ? "refused " : ", refused ") + std::to_string(refused);
                out << "| " << arm.name << " | " << TRADE_WORDS[kind] << " | " << band << " | " << placed << " | "
                    << (causes.empty() ? "-" : causes) << " |\n";
            }

    out << "\nBy item (after), every trade good a path line asked for: its lots listed and sold, its price at the "
           "run's "
           "end (s: by sales, o: by offers), the path buys and the unbought lines by cause.\n\n";
    out << "| item | kind | listed | sold | price at the end | path buyouts and bids | unbought by cause |\n"
           "|---|---|---|---|---|---|---|\n";
    std::map<std::uint32_t, MarketSim::PricePoint> const& endPrices = arms[1].result->hours.back().prices;
    for (auto const& [item, tally] : arms[1].result->items)
    {
        std::uint64_t placed = 0;
        std::uint64_t refused = 0;
        std::array<std::uint64_t, AuctionWords::REASON_COUNT> skips{};
        for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        {
            placed += tally.pathPlaced[band];
            refused += tally.pathRefused[band];
            for (std::size_t reason = 0; reason < skips.size(); ++reason)
                skips[reason] += tally.pathSkips[band][reason];
        }
        auto const found = trade.find(item);
        if (found == trade.end() || (!placed && !refused && !Sum(skips)))
            continue;
        out << "| " << found->second.name << " | " << TRADE_WORDS[found->second.kind] << " | " << tally.listings
            << " | " << tally.sales << " | ";
        if (auto const price = endPrices.find(item); price == endPrices.end())
            out << '-';
        else
            out << price->second.unitPrice << (price->second.basis == AuctionIndex::PriceBasis::Sales ? " s" : " o");
        std::string causes = Sum(skips) ? Reasons(skips) : std::string();
        if (refused)
            causes += (causes.empty() ? "refused " : ", refused ") + std::to_string(refused);
        out << " | " << placed << " | " << (causes.empty() ? "-" : causes) << " |\n";
    }

    out << "\n### The paths' trade goods at the last weigh\n\n";
    out << "A path line needs the auction as the material's cheapest source, which needs a price. `item xunits: "
           "copper each by source`.\n\n";
    out << "| band | craft | before: path | before: trade goods | after: path | after: trade goods |\n"
           "|---|---|---|---|---|---|\n";
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        for (std::size_t slot = 0; slot < PATH_BOTS; ++slot)
        {
            out << "| " << band << " | " << CraftName(ProfessionRules::CRAFTS[slot].Which) << " |";
            for (ColdArm const& arm : arms)
            {
                SkillPath::Path const& path = arm.paths->paths[band][slot];
                out << ' ' << SkillPath::ReasonWord(path.reason) << " | " << TradeMaterials(trade, *arm.paths, path)
                    << " |";
            }
            out << '\n';
        }

    Result const& after = *arms[1].result;
    out << "\n### How the price moved (after)\n\n";
    out << "At each model hour's end: the trade goods with a price (by sales / by offers, the standing price), and the "
           "unit price in copper of each kind's "
        << PRICE_ITEMS << " most sold items (s: by sales, o: by offers, -: none).\n\n";
    std::vector<std::uint32_t> followed;
    for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
    {
        std::vector<std::pair<std::uint64_t, std::uint32_t>> sold;  // sales, item
        for (auto const& [item, tally] : after.items)
            if (OfKind(trade, item, kind) && tally.sales)
                sold.emplace_back(tally.sales, item);
        std::stable_sort(sold.begin(), sold.end(),
                         [](auto const& left, auto const& right) { return left.first > right.first; });
        for (std::size_t at = 0; at < std::min(PRICE_ITEMS, sold.size()); ++at)
            followed.push_back(sold[at].second);
    }
    out << "| hour |";
    for (std::string_view const word : TRADE_WORDS)
        out << ' ' << word << " priced |";
    for (std::uint32_t const item : followed)
        out << ' ' << trade.at(item).name << " |";
    out << "\n|---|";
    for (std::size_t column = 0; column < TRADE_KIND_COUNT + followed.size(); ++column)
        out << "---|";
    out << '\n';
    for (std::size_t hour = 0; hour < after.hours.size(); ++hour)
    {
        std::map<std::uint32_t, MarketSim::PricePoint> const& prices = after.hours[hour].prices;
        out << "| " << HourWord(market, hour) << " |";
        for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
        {
            std::size_t bySales = 0;
            std::size_t byOffers = 0;
            for (auto const& [item, point] : prices)
                if (OfKind(trade, item, kind))
                    ++(point.basis == AuctionIndex::PriceBasis::Sales ? bySales : byOffers);
            out << ' ' << bySales << " / " << byOffers << " |";
        }
        for (std::uint32_t const item : followed)
        {
            auto const found = prices.find(item);
            if (found == prices.end())
                out << " - |";
            else
                out << ' ' << found->second.unitPrice
                    << (found->second.basis == AuctionIndex::PriceBasis::Sales ? " s |" : " o |");
        }
        out << '\n';
    }
}

// The units of a lot: the mean over the night's listings of the three kinds
std::uint32_t TradeLotUnits(MarketSim::Market const& market, TradeItems const& trade)
{
    double lots = 0.0;
    double units = 0.0;
    for (MarketSim::Band const& band : market.bands)
        for (Arrival const& arrival : band.mix)
            if (trade.count(arrival.item))
            {
                lots += arrival.weight;
                units += arrival.weight * arrival.units;
            }
    return lots > 0.0 ? std::max<std::uint32_t>(Whole(units / lots), 1) : 1;
}

// The gathered goods of the three kinds a band's typical crafters need: the reagents of their recipes learnable by
// the rank's top and not grey at their skill, and the reagents behind a reagent that is itself made. Gathered: no
// vendor stocks it and either no recipe makes it or a gatherer's does (a miner's bar)
std::set<std::uint32_t> SurplusOf(Recipes::RecipeIndex const& index, TradeItems const& trade,
                                  std::unordered_map<std::uint32_t, AuctionRules::ItemInput> const& templates,
                                  std::array<SkillPath::PathBot, PATH_BOTS> const& bots)
{
    std::unordered_map<std::uint32_t, std::vector<Recipes::Recipe const*>> makers;
    for (Recipes::Recipe const& recipe : index.Recipes())
        if (recipe.product)
            makers[recipe.product].push_back(&recipe);
    std::vector<std::uint32_t> open;
    for (SkillPath::PathBot const& bot : bots)
        for (Recipes::Recipe const& recipe : index.Recipes())
        {
            SkillPath::SkillLevel const& craft = bot.skills.front();
            if (recipe.skill == craft.skill && recipe.minRank <= craft.max && recipe.grey > craft.value)
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                    open.push_back(reagent.item);
        }
    auto const gatherer = [](Recipes::Recipe const* recipe)
    {
        return std::any_of(std::begin(ProfessionRules::GATHERERS), std::end(ProfessionRules::GATHERERS),
                           [recipe](ProfessionRules::Skill skill)
                           { return recipe->skill == static_cast<std::uint16_t>(skill); });
    };
    std::set<std::uint32_t> seen;
    std::set<std::uint32_t> items;
    while (!open.empty())
    {
        std::uint32_t const item = open.back();
        open.pop_back();
        if (!seen.insert(item).second)
            continue;
        auto const made = makers.find(item);
        if (made != makers.end())
            for (Recipes::Recipe const* recipe : made->second)
                for (Recipes::ItemCount const& reagent : recipe->reagents)
                    open.push_back(reagent.item);
        bool const gathered = made == makers.end() || std::any_of(made->second.begin(), made->second.end(), gatherer);
        auto const known = templates.find(item);
        if (gathered && trade.count(item) && known != templates.end() && !known->second.vendorStocked)
            items.insert(item);
    }
    return items;
}

Built ColdStartPreset(std::string const& repo, std::uint32_t seed)
{
    Built built = NightPreset(repo, seed);
    MarketSim::Market& market = built.market;
    std::vector<AuctionRules::ItemInput> inputs;
    std::string core;
    std::string error;
    bool const parsed =
        AuctionRules::ParseInputs(ReadFile(repo + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error);
    Recipes::RecipeIndex index;
    bool const recipes =
        Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), index, error);
    Check(parsed && recipes && market.paths, "cold start: the night's market and the dumps: " + error);
    if (!parsed || !recipes || !market.paths)
        return built;
    std::unordered_map<std::uint32_t, AuctionRules::ItemInput> templates;
    auto const trade = std::make_shared<TradeItems>();
    for (AuctionRules::ItemInput const& input : inputs)
    {
        templates[input.id] = input;
        for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
            if (input.classId == ITEM_CLASS_TRADE_GOODS && input.subClass == TRADE_SUBCLASSES[kind])
                (*trade)[input.id] = {kind, input.name};
    }
    market.hours = COLD_RUN_HOURS;
    auto const paths = std::static_pointer_cast<NightPaths>(market.paths);
    for (auto& band : paths->bots)
        for (SkillPath::PathBot& bot : band)
        {
            bot.skills.resize(1);  // the craft without its gatherer
            bot.anyStretch = true;
        }
    AuctionRules::Table const table = AuctionRules::Build(inputs, index);
    std::uint32_t const units = TradeLotUnits(market, *trade);
    std::set<std::uint32_t> known;
    for (Goods const& goods : market.goods)
        known.insert(goods.item);
    for (std::size_t band = 0; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
    {
        market.bands[band].mix.clear();
        for (std::uint32_t const item : SurplusOf(index, *trade, templates, paths->bots[band]))
        {
            market.bands[band].mix.push_back({item, units, 1.0});
            if (known.insert(item).second)
                market.goods.push_back(GoodsRow(templates, table, item));
        }
    }
    for (BotSetup& bot : market.bots)
        bot.lines.clear();
    auto const unrun = std::make_shared<NightPaths>(*paths);
    built.after = [trade, paths, unrun](MarketSim::Market const& ran, Result const& result, bool print)
    {
        MarketSim::Market before = ran;
        before.config.StandingSeconds =
            static_cast<std::uint32_t>(std::llround(ran.hours * MarketSim::HOUR_SECONDS) + MarketSim::HOUR_SECONDS);
        auto const beforePaths = std::make_shared<NightPaths>(*unrun);
        before.paths = beforePaths;
        Result const locked = Sim(before).Run();
        CheckClean(locked, "preset cold-start, before");
        std::uint64_t lockedSales = 0;
        for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
            lockedSales += KindSales(*trade, locked, kind, 0, WorldTravel::LEVEL_BAND_COUNT - 1);
        // Before (WPC15): without a standing price no material is the auction's, but a stretch's lacking units still
        // have lines at what getting them otherwise costs, so the cold market moves on the lots under those costs; the
        // standing price (AH8) adds the paths that take the auction as their source: more buys after
        Check(beforePaths->linesSeen && PathPlaced(locked) && lockedSales && PathPlaced(result) > PathPlaced(locked),
              "cold start before: own-cost path lines buy the lots under their costs, fewer than after (" +
                  std::to_string(beforePaths->linesSeen) + " lines, " + std::to_string(PathPlaced(locked)) + " buys, " +
                  std::to_string(lockedSales) + " sales; after " + std::to_string(PathPlaced(result)) + " buys)");
        // After (AH.18): the rule guarantees path buys where an item stands priced and a path asks the auction for
        // it; each kind's sales to the bands 1 to 3 are printed, not required (they depend on the reference values
        // and the paths' own sources, which the fixture assumes)
        Check(PathPlaced(result) > 0,
              "cold start after: path lines are bought (" + std::to_string(PathPlaced(result)) + " buyouts and bids)");
        std::ostringstream sales;
        for (std::size_t kind = 0; kind < TRADE_KIND_COUNT; ++kind)
        {
            std::uint64_t const sold = KindSales(*trade, result, kind, EXIT_BAND_FIRST, EXIT_BAND_LAST);
            sales << ", " << TRADE_WORDS[kind] << ' ' << sold;
            if (KindStandingAsked(*trade, result, kind))
                Check(KindPlaced(*trade, result, kind) > 0,
                      "cold start after: " + std::string(TRADE_WORDS[kind]) +
                          " stood priced by its offers and a path asked the auction for it: it is bought");
        }
        if (print)
            PrintColdStart(std::cout, ran, *trade,
                           {{{"before", before.config.StandingSeconds, &locked, beforePaths.get()},
                             {"after", ran.config.StandingSeconds, &result, paths.get()}}});
        else
            std::cout << "cold start: before path lines " << beforePaths->linesSeen << ", trade sales " << lockedSales
                      << "; after path lines " << paths->linesSeen << ", sales to the bands 1 to 3" << sales.str()
                      << '\n';
    };
    return built;
}

std::array<Preset, 6> const PRESETS = {
    {{"hand", "the selftest's hand market", &HandPreset},
     {"night", "lab5's night of 2026-11-25 (AH1's fixture)", &NightPreset},
     {"gear-no-buyer", "the night, its gear per hour", &GearNoBuyerPreset},
     {"gear-buyers-arrive", "the night, with assumed gear buyers from a later hour on", &GearBuyersPreset},
     {"gear-buyers-worth", "gear-buyers-arrive with each line's worth from GearWorthRules.h", &GearWorthPreset},
     {"cold-start", "gathered trade goods in an empty house, with assumed sellers and path buyers", &ColdStartPreset}}};

// [E] The default run's invented markets: the shock and two days after it. The invariants, the digest and the
// controls need no settled market; the verdicts' long runs are --preset queue's
constexpr double CHECK_HOURS = MarketStates::SHOCK_HOUR + 48.0;
// [E] The default run's cold start: its first 8 hours, where every kind of trade good sells. The house's work grows
// with the lots standing: the first day took most of the whole selftest. Lots that expire and relist are the invented
// markets' (CHECK_HOURS); --preset cold-start runs its two days
constexpr double COLD_CHECK_HOURS = COLD_RUN_HOURS / 6.0;

MarketSim::Market StateOf(std::string_view name, std::uint32_t seed)
{
    auto const state = std::find_if(MarketStates::STATE_PRESETS.begin(), MarketStates::STATE_PRESETS.end(),
                                    [name](MarketStates::StatePreset const& row) { return row.name == name; });
    MarketStates::Params params = state->params;
    params.hours = CHECK_HOURS;
    return MarketStates::StateMarket(params, seed);
}

// The invented markets (AH21) under the server's rule: each keeps the invariants and trades, the same seed gives the
// same run, and a shock takes place
void CheckProposal()
{
    using namespace MarketStates;
    for (StatePreset const& preset : STATE_PRESETS)
    {
        MarketSim::Market const market = StateOf(preset.name, 1);
        Result const first = Sim(market).Run();
        std::string const what = "proposal, preset " + std::string(preset.name);
        CheckClean(first, what);
        Check(first.Total().sales > 0, what + ": the market trades");
        Check(Digest(first) == Digest(Sim(market).Run()), what + ": the same seed gives the same run");
        if (preset.params.shock == ShockKind::ShelfBuy)
            Check(first.shelfLots > 0 && first.shelfRelisted > 0, what + ": the shelf is bought and listed again (" +
                                                                      std::to_string(first.shelfLots) + " bought, " +
                                                                      std::to_string(first.shelfRelisted) + " listed)");
        if (preset.params.shock == ShockKind::Flood)
            Check(first.floodUnits > 0, what + ": the flood comes");
        std::cout << what << ": " << market.bots.size() << " bots, " << first.visits << " visits, "
                  << first.Total().posts + first.Total().relists << " listings, " << first.Total().sales << " sales, "
                  << first.Total().bids << " bids, " << first.Total().won << " won, digest " << Digest(first) << '\n';
    }
}

// The way back (AH28): the run that stopped without it (AH10's balanced-flush, a listing's time a sixth, few visits,
// seed 3; the buyers' choice before EC24, CheapestFirst) lists the material again in its last four days
void CheckWayBack()
{
    using namespace MarketStates;
    static constexpr std::uint32_t TRADE_GOODS = 7;  // the item class of the market's material
    static constexpr std::size_t LAST_FROM = 408;    // AH10's window of a stopped run: hours 408 to 503
    static constexpr std::uint32_t STOPPED_SEED = 3;
    auto const state = std::find_if(STATE_PRESETS.begin(), STATE_PRESETS.end(),
                                    [](StatePreset const& row) { return row.name == "balanced-flush"; });
    Params params = state->params;
    params.clockRate = 0.1667;
    params.visitsPerHour = 0.1;
    Result const result = Sim(StateMarket(params, STOPPED_SEED), Fault::CheapestFirst).Run();
    CheckClean(result, "way back");
    std::uint64_t listings = 0;
    for (std::size_t hour = LAST_FROM; hour < result.hours.size(); ++hour)
        if (auto const kind = result.hours[hour].kinds.find(TRADE_GOODS); kind != result.hours[hour].kinds.end())
            listings += kind->second.posts + kind->second.relists;
    Check(listings > 0,
          "way back: the material is listed in hours 408-503 (" + std::to_string(listings) + " listings)");
}

// A seller stock check with its numbers in the output
void StockShown(bool ok, std::string const& what)
{
    std::cout << "seller stock: " << what << '\n';
    Check(ok, what);
}

// The seller's stock (AH28b)
// - the unsold reaction: lots are lowered, listed the same again, banked by holders and taken to a vendor
// - holders: in every seed of the four markets a holder's bank stays under its slots and no full bank refuses a lot,
//   lots are banked and taken out again; control: with the fill ignored (a fault) a bank fills (a full bank refuses a
//   lot only where a holder brings more than its free slots to one visit, which few seeds do)
// - lot sizes: the material is listed in several sizes and every unit is kept (invariant items)
// - the mark-up: a product is first listed above its materials' cost in every seed and, where another seller's lots
//   stand under that cost and buyers pay no more, never under it
void CheckSellerStock()
{
    using namespace MarketStates;
    using AuctionRules::UnsoldChoice;
    static constexpr std::array<std::string_view, 4> MARKETS = {"balanced-flush", "balanced-poor", "glut-flush",
                                                                "scarce-flush"};
    Result const reacted = Sim(StateOf("glut-flush", 1)).Run();
    CheckClean(reacted, "unsold and holders, glut-flush");
    auto const choices = [](Result const& result)
    {
        std::string words;
        for (UnsoldChoice const choice :
             {UnsoldChoice::Lower, UnsoldChoice::Same, UnsoldChoice::Bank, UnsoldChoice::Vendor})
            words += (words.empty() ? "" : ", ") + std::to_string(result.unsold[Slot(choice)]);
        return words + " lowered, the same, banked, vendored";
    };
    StockShown(std::all_of(reacted.unsold.begin(), reacted.unsold.end(), [](std::uint64_t count) { return count > 0; }),
               "unsold: every reaction is drawn (" + choices(reacted) + ")");
    std::uint64_t most = 0;
    std::uint64_t refused = 0;
    std::uint64_t banked = 0;
    std::uint64_t unbanked = 0;
    std::uint64_t faultMost = 0;
    std::uint64_t faultRefused = 0;
    for (std::string_view const state : MARKETS)
        for (std::uint32_t const seed : SEEDS)
        {
            Result const held = Sim(StateOf(state, seed)).Run();
            CheckClean(held, "holders, " + std::string(state) + " seed " + std::to_string(seed));
            most = std::max(most, held.bankMost);
            refused += held.bankRefused;
            banked += held.banked;
            unbanked += held.unbanked;
            Result const filled = Sim(StateOf(state, seed), MarketSim::Fault::BankFillIgnored).Run();
            faultMost = std::max(faultMost, filled.bankMost);
            faultRefused += filled.bankRefused;
        }
    StockShown(most < AuctionRules::BANK_SLOTS && refused == 0 && banked > 0 && unbanked > 0,
               "holders: a bank holds at most " + std::to_string(most) + " lots of " +
                   std::to_string(AuctionRules::BANK_SLOTS) + " in every seed of four markets, " +
                   std::to_string(refused) + " refused; " + std::to_string(banked) + " lots banked, " +
                   std::to_string(unbanked) + " taken out");
    StockShown(faultMost == AuctionRules::BANK_SLOTS, "holders: control: with the fill ignored a bank fills (" +
                                                          std::to_string(faultMost) + " lots, " +
                                                          std::to_string(faultRefused) + " refused)");
    auto const sizes = [](Result const& result)
    {
        auto const found = result.items.find(MATERIAL);
        return found == result.items.end() ? std::size_t{0} : found->second.sizes.size();
    };
    Result const varied = Sim(StateOf("balanced-flush", 1)).Run();
    CheckClean(varied, "lot sizes, balanced-flush");
    StockShown(sizes(varied) >= 3, "lot sizes: the material is listed in " + std::to_string(sizes(varied)) + " sizes");
    constexpr std::uint32_t CHEAP_WORTH = static_cast<std::uint32_t>(PRODUCT_COST * 3 / 4);  // [E] under the cost
    constexpr std::uint32_t CHEAP_UNIT = static_cast<std::uint32_t>(PRODUCT_COST * 5 / 8);   // [E] and the lots there
    std::uint32_t above = 0;
    std::uint32_t never = 0;
    std::map<std::uint64_t, std::uint32_t> firstAsks;
    for (std::uint32_t const seed : SEEDS)
    {
        Result const first = Sim(FirstProductMarket({}, seed)).Run();
        CheckClean(first, "mark-up, seed " + std::to_string(seed));
        auto const item = first.items.find(PRODUCT);
        if (item != first.items.end() && item->second.first && item->second.first->startBid > PRODUCT_COST &&
            item->second.first->ask > PRODUCT_COST)
        {
            ++above;
            ++firstAsks[item->second.first->ask];
        }
        Result const cheap = Sim(FirstProductMarket({}, seed, CHEAP_WORTH, CHEAP_UNIT)).Run();
        CheckClean(cheap, "mark-up, cheaper lots, seed " + std::to_string(seed));
        auto const lowest = cheap.items.find(PRODUCT);
        if (lowest == cheap.items.end() || lowest->second.lowestUnitAsk >= PRODUCT_COST)
            ++never;
    }
    StockShown(above == SEEDS.size() && firstAsks.size() > 1,
               "mark-up: a product is first listed above its materials' cost in " + std::to_string(above) + " of " +
                   std::to_string(SEEDS.size()) + " seeds, at " + std::to_string(firstAsks.size()) + " first asks");
    StockShown(never == SEEDS.size(),
               "mark-up: beside cheaper lots a product is never listed under its materials' cost (" +
                   std::to_string(never) + " of " + std::to_string(SEEDS.size()) + " seeds)");
}

// The buyer (AH29b, AH29), over the balanced-flush and buyer-types markets (use and gear lines in both, path lines in
// the second)
// - demand: lines that answer price buy and none pays more than its visit's price limit per unit, within the ceiling
//   and the reserve (CheckClean)
// - bidders: each kind of bidder places bids in balanced-flush
void CheckBuyer()
{
    static constexpr std::array<std::string_view, 2> MARKETS = {"balanced-flush", "buyer-types"};
    Result sum;
    for (std::string_view const state : MARKETS)
        for (std::uint32_t const seed : MarketStates::SEEDS)
        {
            Result const run = Sim(StateOf(state, seed)).Run();
            CheckClean(run, "buyer, " + std::string(state) + " seed " + std::to_string(seed));
            sum.demandPaid += run.demandPaid;
            sum.demandOver += run.demandOver;
            if (state == MARKETS.front())
                for (std::size_t kind = 0; kind < AuctionRules::BIDDER_KIND_COUNT; ++kind)
                    sum.bidsByKind[kind] += run.bidsByKind[kind];
        }
    std::cout << "buyer: demand: " << sum.demandPaid << " purchases and bids of lines that answer price, "
              << sum.demandOver << " over the visit's limit\n";
    Check(sum.demandPaid > 0 && sum.demandOver == 0, "demand: no line pays over its visit's price limit");
    std::cout << "buyer: bidders: bids by kind (least raise, worth, near the end) " << sum.bidsByKind[0] << ", "
              << sum.bidsByKind[1] << ", " << sum.bidsByKind[2] << "\n";
    Check(std::all_of(sum.bidsByKind.begin(), sum.bidsByKind.end(), [](std::uint64_t bids) { return bids > 0; }),
          "bidders: every kind of bidder bids");
}

// The flipper keeps its ceiling under demand (AH.35 point 1): in buyer-types the resale lines whose reference value
// lies under their ceiling keep it while the other lines are drawn under theirs; control: the glue draws them too.
// Beside it every buyer type's share per seed. Use lines at worth (AH.35 point 2): no use line pays over its worth
void CheckFlipper()
{
    using namespace MarketStates;
    Result on;
    Result drawn;
    std::array<std::size_t, 2> met{};
    std::array<std::uint64_t, 2> resaleUnits{};
    for (std::uint32_t const seed : SEEDS)
    {
        std::string const where = "buyer-types seed " + std::to_string(seed);
        std::array<Result, 2> const runs = {Sim(StateOf("buyer-types", seed)).Run(),
                                            Sim(StateOf("buyer-types", seed), Fault::ResaleDrawn).Run()};
        CheckClean(runs[0], "flipper, " + where);
        on.resaleKept += runs[0].resaleKept;
        on.resaleDrawn += runs[0].resaleDrawn;
        on.otherDrawn += runs[0].otherDrawn;
        drawn.resaleKept += runs[1].resaleKept;
        drawn.resaleDrawn += runs[1].resaleDrawn;
        for (std::size_t at = 0; at < runs.size(); ++at)
        {
            met[at] += Shares(runs[at]).met;
            resaleUnits[at] += runs[at].types[Slot(MarketSim::BuyerType::Resale)].unitsBought;
        }
    }
    std::cout << "buyer: flipper: demand: resale lines under their reference kept the ceiling " << on.resaleKept
              << ", drawn " << on.resaleDrawn << "; other lines drawn " << on.otherDrawn << "; control: drawn "
              << drawn.resaleDrawn << ", kept " << drawn.resaleKept << '\n';
    std::cout << "buyer: buyer-types, every buyer type buys its share (seeds met of " << SEEDS.size()
              << ", resale units bought): " << met[0] << ", " << resaleUnits[0] << "; control, resale drawn " << met[1]
              << ", " << resaleUnits[1] << '\n';
    Check(on.resaleKept > 0 && on.resaleDrawn == 0 && on.otherDrawn > 0 && drawn.resaleDrawn > 0,
          "flipper: under demand a resale line keeps its ceiling while other lines are drawn; control: drawn");
    Result capped;
    for (std::uint32_t const seed : SEEDS)
    {
        Result const run = Sim(StateOf("balanced-flush", seed)).Run();
        CheckClean(run, "use lines at worth, balanced-flush seed " + std::to_string(seed));
        capped.usePaid += run.usePaid;
        capped.useOverWorth += run.useOverWorth;
    }
    std::cout << "buyer: use lines at worth (AH.35 (b)): " << capped.useOverWorth << " of " << capped.usePaid
              << " use purchases and bids over the worth (the control, a bag line at a flush share, is "
                 "auction-rules-selftest's)\n";
    Check(capped.usePaid > 0 && !capped.useOverWorth, "use lines at worth: none pays over its worth in balanced-flush");
}

// The seller's builder (AH11c): fed a simulation bot's plain facts it gives the Seller the simulation reads, field by
// field; the facts are the bot's setup; control: other traits or another purse give another Seller
bool SameSeller(AuctionRules::Seller const& a, AuctionRules::Seller const& b)
{
    return a.bot == b.bot && a.listing == b.listing && a.patience == b.patience && a.thrift == b.thrift &&
           a.thoroughness == b.thoroughness && a.weight.exchange == b.weight.exchange &&
           a.weight.factor == b.weight.factor && a.longPrice == b.longPrice && a.shortPrice == b.shortPrice;
}

void CheckSellerBuilder()
{
    MarketSim::Market const market = MarketStates::StateMarket(MarketStates::STATE_PRESETS[2].params, 1);
    Sim const sim(market);
    std::uint32_t const item = market.goods.front().item;
    std::int64_t const now = 7200;
    std::size_t matched = 0;
    std::size_t setups = 0;
    std::size_t other = 0;
    std::size_t purse = 0;
    for (std::size_t bot = 0; bot < market.bots.size(); ++bot)
    {
        AuctionRules::SellerFacts const facts = sim.SellerFactsAt(bot);
        AuctionRules::Seller const built = AuctionRules::SellerOf(facts, sim.EvidenceAt(item), item, now);
        matched += SameSeller(built, sim.SellerAt(bot, item, now)) ? 1 : 0;
        BotSetup const& setup = market.bots[bot];
        setups += facts.greed == setup.greed && facts.patience == setup.patience && facts.thrift == setup.thrift &&
                          facts.thoroughness == setup.thoroughness &&
                          built.listing == AuctionRules::ChoiceKey(now, item, AuctionRules::DrawSide::Seller)
                      ? 1
                      : 0;
        AuctionRules::SellerFacts changed = facts;
        changed.patience = facts.patience > 0.0 ? -0.9 : 0.9;
        other += SameSeller(AuctionRules::SellerOf(changed, sim.EvidenceAt(item), item, now), built) ? 0 : 1;
        AuctionRules::SellerFacts poorer = facts;
        poorer.weight.factor = facts.weight.factor * 2.0f + 1.0f;
        purse += SameSeller(AuctionRules::SellerOf(poorer, sim.EvidenceAt(item), item, now), built) ? 0 : 1;
    }
    Check(!market.bots.empty() && matched == market.bots.size() && setups == market.bots.size() &&
              other == market.bots.size() && purse == market.bots.size(),
          "seller builder: fed each of " + std::to_string(market.bots.size()) +
              " simulation bots' facts, the simulation's Seller field by field (" + std::to_string(matched) +
              "), the facts the setup's traits and the listing's key (" + std::to_string(setups) +
              "); control: other patience (" + std::to_string(other) + ") or another need of gold (" +
              std::to_string(purse) + ") gives another");
}

// The short clock's terms (AH30): the deposit's rate lowers what listings pay, in the invented markets and the
// product's; the starting sale chance in nominal hours runs its even odds at 4 hours at rate 1/6
void CheckShortClock()
{
    using namespace MarketStates;
    auto const market = [](Overrides const& overrides)
    {
        Params params = STATE_PRESETS[2].params;
        params.hours = CHECK_HOURS;
        params.clockRate = 0.1667;
        return StateMarket(Applied(params, overrides), 1);
    };
    Overrides half;
    half.depositRate = 0.5;
    MarketSim::Market const nominal = market({});
    Result const full = Sim(nominal).Run();
    CheckClean(full, "nominal chance, balanced-flush");
    Result const lower = Sim(market(half)).Run();
    CheckClean(lower, "deposit rate 0.5, balanced-flush");
    Arm product;
    product.depositRate = 0.5;
    Check(lower.Total().depositsPaid < full.Total().depositsPaid &&
              FirstProductMarket(product, 1).fees.rates.deposit == 0.5f,
          "deposit rate: at 0.5 listings pay less (" + std::to_string(lower.Total().depositsPaid) + " against " +
              std::to_string(full.Total().depositsPaid) + "), the product's market too");
    Check(nominal.config.ChanceEvenHours == 4, "nominal chance: even odds at 4 running hours at rate 1/6");
}

// ---- the properties (AH21b) ----
Result Priced(std::vector<std::uint32_t> const& prices, std::uint64_t salesPerHour = MarketStates::MIN_SALES)
{
    Result result;
    result.hours.resize(prices.size());
    for (std::size_t hour = 0; hour < prices.size(); ++hour)
        if (prices[hour])
        {
            result.hours[hour].prices[MarketStates::MATERIAL] = {prices[hour], AuctionIndex::PriceBasis::Sales};
            result.hours[hour].sales[MarketStates::MATERIAL] = salesPerHour;
        }
    return result;
}

// Each property's hand-made inputs, written before any market was read: one must meet it, each other must fail it
void PropertyControls()
{
    using namespace MarketStates;
    auto const expect = [](Verdict const& verdict, bool met, std::string const& what)
    {
        Check(verdict.met == met,
              std::string(met ? "property meets " : "control fails ") + what + " (" + verdict.numbers + ")");
    };
    std::vector<std::uint32_t> const flat(8, 400);
    expect(Shortage(Priced(std::vector<std::uint32_t>(8, 500)), Priced(flat)), true, "a shortage dearer");
    expect(Shortage(Priced(flat), Priced(flat)), false, "a shortage at the same price");
    expect(Shortage(Priced(std::vector<std::uint32_t>(8, 350)), Priced(flat)), false, "a shortage cheaper");
    expect(Shortage(Result{}, Result{}), false, "a shortage with no price");
    expect(Shortage(Priced(std::vector<std::uint32_t>(8, 410)), Priced(flat)), false,
           "a shortage dearer by less than one undercut step");
    expect(Shortage(Priced(std::vector<std::uint32_t>(8, 500), 1), Priced(flat, 1)), false,
           "a shortage of an item that sold too seldom to decide");
    auto const glut = [](std::uint32_t price, bool atFloor, std::uint64_t vendored, std::uint64_t relisted)
    {
        Result result = Priced(std::vector<std::uint32_t>(8, price));
        result.hours[7].asks[MATERIAL] = {3, 1, price, price, atFloor ? 3u : 0u};
        result.unitsVendored = vendored;
        result.vendoredRelisted = relisted;
        return result;
    };
    expect(Glut(glut(150, true, 30, 0), Priced(flat)), true, "a glut at the floor, the rest vendored once listed");
    expect(Glut(glut(400, true, 30, 0), Priced(flat)), false, "a glut at the balanced price");
    expect(Glut(glut(150, false, 30, 0), Priced(flat)), false, "a glut with no lot at its floor");
    expect(Glut(glut(150, true, 0, 0), Priced(flat)), false, "a glut with nothing vendored");
    expect(Glut(glut(150, true, 30, 2), Priced(flat)), false, "a glut that vendors lots after a second deposit");
    // Three weeks of hourly prices from a price per model day
    auto const days = [](auto const& priceOn)
    {
        std::vector<std::uint32_t> prices(21 * 24);
        for (std::size_t hour = 0; hour < prices.size(); ++hour)
            prices[hour] = static_cast<std::uint32_t>(std::llround(priceOn(static_cast<double>(hour + 1) / 24.0)));
        return Priced(prices);
    };
    double const turn = 2.0 * std::acos(-1.0) / 3.0;
    expect(Drift(days([turn](double day) { return 400.0 * (1.0 + 0.25 * std::sin(turn * day)); })), true,
           "a swing of a quarter around a level");
    expect(Drift(days([](double) { return 400.0; })), true, "a level price");
    expect(Drift(days([](double day) { return 400.0 * std::pow(1.02, day); })), false, "a steady climb of 2 % a day");
    expect(Drift(days([](double day) { return 400.0 * std::pow(0.98, day); })), false, "a steady fall of 2 % a day");
    expect(
        Drift(days([turn](double day) { return 400.0 * std::pow(1.02, day) * (1.0 + 0.25 * std::sin(turn * day)); })),
        false, "a swing around a climb");
    expect(Drift(Result{}), false, "a market with no price");
    Result shares;
    shares.types[Slot(MarketSim::BuyerType::Plain)] = {10, 40, 50};
    shares.types[Slot(MarketSim::BuyerType::Sponsor)] = {2, 5, 8};
    expect(Shares(shares), true, "every buyer type buys");
    shares.types[Slot(MarketSim::BuyerType::Sponsor)] = {0, 0, 8};
    expect(Shares(shares), false, "a buyer type that wants and buys nothing");
    auto const spread = [](std::uint64_t distinct)
    {
        Result result;
        result.hours.resize(4);
        for (MarketSim::HourTally& hour : result.hours)
            hour.asks[MATERIAL] = {3, distinct, 300, distinct > 1 ? 330u : 300u, 0};
        return result;
    };
    expect(Spread(spread(3)), true, "standing lots at three prices");
    expect(Spread(spread(1)), false, "standing lots at one price");
    expect(Spread(Result{}), false, "no two standing lots");
    auto const ends = [](std::uint64_t overdue, std::uint64_t longestHours, std::uint64_t sales)
    {
        Result result;
        result.hours.resize(96);
        result.hours[10].kinds[7].sales = sales;
        result.hours[20].kinds[7].expiries = 2;
        result.overdueAtEnd = overdue;
        result.longestListing = longestHours * MarketSim::HOUR_SECONDS;
        return result;
    };
    expect(Ends(ends(0, 24, 5)), true, "listings that end");
    expect(Ends(ends(1, 24, 5)), false, "a listing standing past its end");
    expect(Ends(ends(0, 200, 5)), false, "a listing longer than the run");
    auto const shocked = [](std::vector<std::uint32_t> const& prices, std::uint64_t shelf, std::uint64_t flood)
    {
        Result result = Priced(prices);
        result.shelfLots = shelf;
        result.floodUnits = flood;
        return result;
    };
    double const at = 2.0;
    // The unshocked runs over the seeds: 360 to 440
    Result const low = Priced(std::vector<std::uint32_t>(8, 360));
    Result const high = Priced(std::vector<std::uint32_t>(8, 440));
    std::vector<Result const*> const bases = {&low, &high};
    expect(Returns(shocked({400, 400, 250, 280, 350, 400, 410, 400}, 0, 50), bases, MATERIAL, at), true,
           "a price back after a flood");
    expect(Returns(shocked({400, 400, 600, 550, 450, 400, 410, 400}, 5, 0), bases, MATERIAL, at), true,
           "a price back after a shelf buy");
    expect(Returns(shocked({400, 400, 250, 250, 250, 250, 250, 250}, 0, 50), bases, MATERIAL, at), false,
           "a price that stays down after a flood");
    expect(Returns(shocked({400, 400, 600, 700, 800, 800, 800, 800}, 5, 0), bases, MATERIAL, at), false,
           "a price that stays up after a shelf buy");
    expect(Returns(shocked(flat, 0, 50), bases, MATERIAL, at), false, "a flood that did not move the price");
    expect(Returns(shocked({400, 400, 300, 300, 400, 400, 400, 400}, 0, 50), bases, MATERIAL, at), false,
           "a flood that moved the price less than the width under the lowest unshocked seed");
    expect(Returns(shocked({400, 400, 600, 600, 600, 400, 400, 400}, 0, 50), bases, MATERIAL, at), false,
           "a flood that moved the price the other way");
    expect(Returns(shocked(flat, 0, 0), bases, MATERIAL, at), false, "a shock that never happened");
}

// The model's controls: the properties must catch a fault in the glue or a market compared with itself
void ModelControls()
{
    using namespace MarketStates;
    Result const shut = Sim(StateOf("buyer-types", 1), Fault::SponsorShutOut).Run();
    Verdict const shares = Shares(shut);
    Check(!shares.met, "control a buyer type shut out is caught by the share property (" + shares.numbers + ")");
    Result const skipped = Sim(StateOf("glut-flush", 1), Fault::ExpirySkipped).Run();
    Verdict const ends = Ends(skipped);
    Check(!ends.met, "control an expiry skipped is caught by the end property (" + ends.numbers + ")");
    Result const balanced = Sim(StateOf("balanced-flush", 1)).Run();
    Check(!Shortage(balanced, balanced).met, "control a market against itself is no shortage");
    Check(!Glut(balanced, balanced).met, "control a market against itself is no glut");
}

std::string Hundredths(double value)
{
    long long const hundredths = std::llround(std::abs(value) * 100.0);
    return std::string(value < 0.0 && hundredths ? "-" : "") + std::to_string(hundredths / 100) +
           (hundredths % 100 < 10 ? ".0" : ".") + std::to_string(hundredths % 100);
}

constexpr double WELL_UNDER = 0.8;  // [E] a purchase well under the typical price: under 0.8 times it
constexpr double WELL_OVER = 1.25;  // [E] well over: above 1.25 times it

// The share of a sorted list's values at or under a share of its length
double AtShare(std::vector<double> const& sorted, double share)
{
    if (sorted.empty())
        return 0.0;
    return sorted[std::min(sorted.size() - 1, static_cast<std::size_t>(share * static_cast<double>(sorted.size())))];
}

// The market's imperfection (AH.32, AH.33) over the seeds, printed, never judged: per market and item the standing
// asks' spread, the purchases well under and well over the typical price then, the trend and the swing around it;
// the dead runs; each balanced market's trend and swing per seed
void PrintImperfection(std::vector<std::map<std::string, Result, std::less<>>> const& bySeed,
                       std::vector<std::uint32_t> const& seeds)
{
    using namespace MarketStates;
    std::cout
        << "\n## The market's imperfection\n\nOver the seeds, every good: the standing asks' spread (at the "
        << "hours' ends with two lots or more, the highest unit buyout over the lowest: median and the value 9 in "
        << "10 lie under), the sales whose unit price lay under " << WELL_UNDER << " and above " << WELL_OVER
        << " times the typical price then (of the sales with one), the trend of the typical price from the run's "
        << "first third on (% a day, median over the seeds with " << TREND_POINTS << " daily prices or more) "
        << "and the swing around it (the residuals' spread, %, median).\n\n"
        << "| market | item | ask spread median | ask spread 9 in 10 | sales with a typical price | well under % | "
        << "well over % | trend % a day | swing % | seeds fitted |\n|---|---|---|---|---|---|---|---|---|---|\n";
    auto const percent = [](std::uint64_t part, std::uint64_t whole)
    { return whole ? Tenths(100.0 * static_cast<double>(part) / static_cast<double>(whole)) : std::string("-"); };
    for (StatePreset const& preset : STATE_PRESETS)
        for (Good const& good : GOODS)
        {
            std::vector<double> spreads;
            std::vector<double> trends;
            std::vector<double> swings;
            std::uint64_t priced = 0;
            std::uint64_t under = 0;
            std::uint64_t over = 0;
            for (auto const& runs : bySeed)
            {
                Result const& result = runs.at(std::string(preset.name));
                for (MarketSim::HourTally const& hour : result.hours)
                    if (auto const found = hour.asks.find(good.goods.item);
                        found != hour.asks.end() && found->second.lots > 1 && found->second.lowest)
                        spreads.push_back(static_cast<double>(found->second.highest) / found->second.lowest);
                if (auto const found = result.items.find(good.goods.item); found != result.items.end())
                    for (float const ratio : found->second.saleOverTypical)
                    {
                        ++priced;
                        under += ratio < WELL_UNDER;
                        over += ratio > WELL_OVER;
                    }
                if (Trend const trend = TrendOf(result, good.goods.item); trend.fitted)
                {
                    trends.push_back(trend.perDay);
                    swings.push_back(trend.scatter);
                }
            }
            std::sort(spreads.begin(), spreads.end());
            std::sort(trends.begin(), trends.end());
            std::sort(swings.begin(), swings.end());
            auto const median = [](std::vector<double> const& sorted, bool sign)
            { return sorted.empty() ? std::string("-") : Tenths(AtShare(sorted, 0.5), sign); };
            std::cout << "| " << preset.name << " | " << good.goods.item << " | "
                      << (spreads.empty() ? std::string("-") : Hundredths(AtShare(spreads, 0.5))) << " | "
                      << (spreads.empty() ? std::string("-") : Hundredths(AtShare(spreads, 0.9))) << " | " << priced
                      << " | " << percent(under, priced) << " | " << percent(over, priced) << " | "
                      << median(trends, true) << " | " << median(swings, false) << " | " << trends.size() << " of "
                      << bySeed.size() << " |\n";
        }
    std::vector<MarketSim::Goods> goods;
    for (Good const& good : GOODS)
        goods.push_back(good.goods);
    std::cout << "\n### Dead runs\n\nA run is dead where nobody listed the material or the consumable in its last "
              << DEAD_HOURS << " hours while lots of it went to a vendor there.\n\n";
    for (StatePreset const& preset : STATE_PRESETS)
    {
        std::string dead;
        std::size_t count = 0;
        for (std::size_t at = 0; at < bySeed.size(); ++at)
            if (Dead(bySeed[at].at(std::string(preset.name)), goods))
            {
                ++count;
                dead += (dead.empty() ? ": seeds " : ", ") + std::to_string(seeds[at]);
            }
        std::cout << "- " << preset.name << ": " << count << " of " << bySeed.size() << dead << ".\n";
    }
    std::cout << "\n### Trend and swing per seed\n\nEvery market, every good: % a day and %; - fewer than "
              << TREND_POINTS << " daily prices.\n\n| market | item | seed | trend % a day | swing % | daily prices | "
              << "sales from the first third |\n|---|---|---|---|---|---|---|\n";
    for (StatePreset const& preset : STATE_PRESETS)
        for (Good const& good : GOODS)
            for (std::size_t at = 0; at < bySeed.size(); ++at)
            {
                std::string const market(preset.name);
                Result const& result = bySeed[at].at(market);
                Trend const trend = TrendOf(result, good.goods.item);
                std::cout << "| " << market << " | " << good.goods.item << " | " << seeds[at] << " | "
                          << (trend.fitted ? Tenths(trend.perDay, true) : std::string("-")) << " | "
                          << (trend.fitted ? Tenths(trend.scatter) : std::string("-")) << " | " << trend.points << " | "
                          << SalesFrom(result, good.goods.item, (result.hours.size() + 2) / 3) << " |\n";
            }
}

// The queue rule over the invented markets (AH10), as markdown: each property's verdict per
// seed, printed, not required (met on every seed, failed on none, else unstable, with the spread of its measure over
// the seeds); the runs keep the invariants (required). Then each market's late price and trade over the seeds, a
// product nobody listed (AH.17), and each market's typical price per model hour; with `imperfection` the market's
// imperfection (AH.32) and the dead runs before it. Seeds 1 to seedCount
void RulesReport(MarketStates::Overrides const& overrides, std::uint32_t seedCount, bool imperfection)
{
    using namespace MarketStates;
    auto const paramsOf = [&](StatePreset const& preset) { return Applied(preset.params, overrides); };
    Params const shown = paramsOf(STATE_PRESETS[2]);
    std::cout << "# Rule: " << ArmWords(shown.arm) << "\n\nClock rate " << shown.clockRate << ", "
              << shown.visitsPerHour << " visits per bot hour, " << shown.hours << " model hours, resale buyers "
              << (overrides.flippers ? std::to_string(*overrides.flippers) + " in every market"
                                     : std::to_string(ASSUMED_EACH) + " in buyer-types")
              << ", seeds 1 to " << seedCount << ".\n\n";
    std::vector<std::uint32_t> seeds(seedCount);
    std::iota(seeds.begin(), seeds.end(), 1u);
    struct Row
    {
        std::string property;
        std::string market;
        std::string measure;
        std::vector<Verdict> seeds;
    };
    std::vector<Row> rows;
    auto const add = [&rows](std::string const& property, std::string const& market, std::string const& measure,
                             Verdict const& verdict)
    {
        auto row = std::find_if(rows.begin(), rows.end(),
                                [&](Row const& at) { return at.property == property && at.market == market; });
        if (row == rows.end())
            row = rows.insert(rows.end(), Row{property, market, measure, {}});
        row->seeds.push_back(verdict);
    };
    std::string const drift = "constant supply and demand show no drift";
    std::string const differ = "standing lots differ in price";
    std::string const ends = "a listing ends within the run";
    std::string const back = "the price returns after a shock";
    std::vector<std::map<std::string, Result, std::less<>>> bySeed;
    for (std::uint32_t const seed : seeds)
    {
        std::map<std::string, Result, std::less<>> runs;
        for (StatePreset const& preset : STATE_PRESETS)
        {
            Result const result = Sim(StateMarket(paramsOf(preset), seed)).Run();
            CheckClean(result, "rule, preset " + std::string(preset.name) + " seed " + std::to_string(seed));
            runs.emplace(std::string(preset.name), result);
        }
        for (std::string const wealth : {"flush", "poor"})
        {
            Result const& balanced = runs.at("balanced-" + wealth);
            Result const& glut = runs.at("glut-" + wealth);
            add("a shortage raises the price", "scarce-" + wealth + " against balanced-" + wealth,
                "scarce over balanced, the item least above", Shortage(runs.at("scarce-" + wealth), balanced));
            add("a glut lowers it to the floor, the rest to a vendor with no second deposit",
                "glut-" + wealth + " against balanced-" + wealth, "glut over balanced, the item least below",
                Glut(glut, balanced));
            add(drift, "balanced-" + wealth, "steepest trend, % a day", Drift(balanced));
            add(differ, "balanced-" + wealth, "share of the item-hours", Spread(balanced));
            add(differ, "glut-" + wealth, "share of the item-hours", Spread(glut));
            add(ends, "balanced-" + wealth, "longest listing, h", Ends(balanced));
            add(ends, "glut-" + wealth, "longest listing, h", Ends(glut));
        }
        add("every buyer type buys its share", "buyer-types", "lowest units bought over wanted",
            Shares(runs.at("buyer-types")));
        add(differ, "fresh-world", "share of the item-hours", Spread(runs.at("fresh-world")));
        add(ends, "fresh-world", "longest listing, h", Ends(runs.at("fresh-world")));
        bySeed.push_back(std::move(runs));
    }
    // The shocks against the unshocked market over every seed (AH21c)
    std::vector<Result const*> unshocked;
    for (auto const& runs : bySeed)
        unshocked.push_back(&runs.at("balanced-flush"));
    for (auto const& runs : bySeed)
    {
        add(back, "shock-buyout against balanced-flush", "late price over the unshocked median",
            Returns(runs.at("shock-buyout"), unshocked, MATERIAL, SHOCK_HOUR));
        add(back, "shock-flood against balanced-flush", "late price over the unshocked median",
            Returns(runs.at("shock-flood"), unshocked, MATERIAL, SHOCK_HOUR));
    }
    std::cout << "| property | market | verdict | seeds met of decided | measure | lowest | highest |\n"
              << "|---|---|---|---|---|---|---|\n";
    for (Row const& row : rows)
    {
        std::vector<Verdict> decided;
        std::copy_if(row.seeds.begin(), row.seeds.end(), std::back_inserter(decided),
                     [](Verdict const& verdict) { return verdict.decided; });
        std::vector<Verdict> const& spread = decided.empty() ? row.seeds : decided;
        auto const met = static_cast<std::size_t>(
            std::count_if(decided.begin(), decided.end(), [](Verdict const& verdict) { return verdict.met; }));
        auto const [low, high] =
            std::minmax_element(spread.begin(), spread.end(),
                                [](Verdict const& left, Verdict const& right) { return left.measure < right.measure; });
        std::string const word =
            decided.empty() ? "undecided" : (met == decided.size() ? "met" : (met ? "unstable" : "failed"));
        std::cout << "| " << row.property << " | " << row.market << " | " << word << " | " << met << " of "
                  << decided.size() << " | " << row.measure << " | " << Hundredths(low->measure) << " | "
                  << Hundredths(high->measure) << " |\n";
    }
    for (Row const& row : rows)
    {
        std::cout << "\n### " << row.property << ", " << row.market << "\n\n";
        for (std::size_t at = 0; at < row.seeds.size(); ++at)
            std::cout << "- seed " << seeds[at] << ", "
                      << (row.seeds[at].met ? "met" : (row.seeds[at].decided ? "failed" : "undecided")) << ": "
                      << row.seeds[at].numbers << '\n';
    }
    // AH21c: today's late price differs between seeds by a factor of about 3, so rules are compared by these ranges
    std::cout << "\n## Late typical price over the seeds\n\nCopper per unit, the mean over the run's last quarter, "
              << "lowest, median and highest over the seeds that priced the item.\n\n"
              << "| market | item | seeds | lowest | median | highest | highest over lowest |\n"
              << "|---|---|---|---|---|---|---|\n";
    for (StatePreset const& preset : STATE_PRESETS)
        for (Good const& good : GOODS)
        {
            std::vector<double> late;
            for (auto const& runs : bySeed)
                if (double const price = LatePrice(runs.at(std::string(preset.name)), good.goods.item))
                    late.push_back(price);
            SeedRange const range = RangeOf(late);
            std::cout << "| " << preset.name << " | " << good.goods.item << " | " << late.size() << " | "
                      << Whole(range.lowest) << " | " << Whole(range.median) << " | " << Whole(range.highest) << " | "
                      << (range.lowest ? Hundredths(range.highest / range.lowest) : std::string("-")) << " |\n";
        }
    std::cout
        << "\n## Trade over the seeds\n\nSums over the seeds, every good: listings (by the state the ask read), "
        << "sales, bids placed and auctions won by a bid, expiries, lots vendored, deposits lost and the sales' "
        << "copper, each buyer type's units bought of units wanted.\n\n"
        << "| market | listings | scarce / plenty / slow | sales | bids | won | expiries | vendored | "
        << "deposits lost | sales copper | units bought of wanted |\n|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (StatePreset const& preset : STATE_PRESETS)
    {
        MarketSim::KindTally total;
        std::array<std::uint64_t, MarketSim::LISTING_STATE_COUNT> states{};
        std::array<MarketSim::TypeTally, MarketSim::BUYER_TYPE_COUNT> types{};
        for (auto const& runs : bySeed)
        {
            Result const& result = runs.at(std::string(preset.name));
            total.Add(result.Total());
            for (auto const& [item, tally] : result.items)
                for (std::size_t state = 0; state < states.size(); ++state)
                    states[state] += tally.states[state];
            for (std::size_t type = 0; type < types.size(); ++type)
            {
                types[type].unitsBought += result.types[type].unitsBought;
                types[type].unitsWanted += result.types[type].unitsWanted;
            }
        }
        std::string bought;
        for (std::size_t type = 0; type < types.size(); ++type)
            if (types[type].unitsWanted)
                bought += (bought.empty() ? "" : ", ") + std::string(MarketSim::BUYER_TYPE_WORDS[type]) + " " +
                          std::to_string(types[type].unitsBought) + " of " + std::to_string(types[type].unitsWanted);
        std::cout << "| " << preset.name << " | " << total.posts + total.relists << " | " << states[1] << " / "
                  << states[2] << " / " << states[3] << " | " << total.sales << " | " << total.bids << " | "
                  << total.won << " | " << total.expiries << " | " << total.vendored << " | " << total.depositsLost
                  << " | " << total.gold << " | " << bought << " |\n";
    }
    // AH.17: the maker's first lots of a product with no price and no reference
    Result const made = Sim(FirstProductMarket(shown.arm, seeds[0])).Run();
    CheckClean(made, "rule, a product nobody listed");
    std::cout << "\n## A product nobody listed (AH.17)\n\nA maker holds " << PRODUCT_LOTS
              << " lots of one unit made at " << PRODUCT_COST << " copper each; no reference value, no sale; "
              << BUYERS / 2 << " flush buyers worth " << PRODUCT_WORTH << " a unit; " << PRODUCT_HOURS
              << " model hours, seed " << seeds[0] << ".\n\n";
    auto const product = made.items.find(PRODUCT);
    if (product == made.items.end() || !product->second.first)
        std::cout << "- Never listed; lots vendored " << made.unitsVendored << ".\n";
    else
    {
        AuctionRules::AskResult const& first = *product->second.first;
        std::cout << "- First listing: start bid " << first.startBid << ", buyout " << first.ask << ", floor "
                  << first.floor << ", " << first.hours << " h nominal, state "
                  << MarketSim::LISTING_STATE_WORDS[MarketSim::Slot(first.state)] << ".\n- Listings "
                  << product->second.listings << ", sales " << product->second.sales << " (bids " << made.Total().bids
                  << ", won " << made.Total().won << "), vendored " << made.unitsVendored << ", late typical price "
                  << Whole(LatePrice(made, PRODUCT)) << ".\n";
    }
    if (imperfection)
        PrintImperfection(bySeed, seeds);
    std::cout
        << "\n## Typical price per model hour\n\nAt every 24th model hour, copper per unit: the material on every "
        << "seed, the consumable and the gear piece on seed " << seeds[0] << "; - no price.\n";
    for (StatePreset const& preset : STATE_PRESETS)
    {
        std::size_t const hours = bySeed[0].at(std::string(preset.name)).hours.size();
        std::cout << "\n### " << preset.name << "\n\n| item | seed |";
        for (std::size_t hour = 24; hour <= hours; hour += 24)
            std::cout << ' ' << hour << " |";
        std::cout << "\n|---|---|";
        for (std::size_t hour = 24; hour <= hours; hour += 24)
            std::cout << "---|";
        std::cout << '\n';
        auto const series = [&](std::uint32_t item, std::size_t at)
        {
            Result const& result = bySeed[at].at(std::string(preset.name));
            std::cout << "| " << item << " | " << seeds[at] << " |";
            for (std::size_t hour = 24; hour <= result.hours.size(); hour += 24)
            {
                auto const found = result.hours[hour - 1].prices.find(item);
                if (found == result.hours[hour - 1].prices.end() || !found->second.unitPrice)
                    std::cout << " - |";
                else
                    std::cout << ' ' << found->second.unitPrice << " |";
            }
            std::cout << '\n';
        };
        for (std::size_t at = 0; at < seeds.size(); ++at)
            series(MATERIAL, at);
        series(USE_ITEM, 0);
        series(GEAR_ITEM, 0);
    }
}

// AH14b's cold starts: the material's sellers read these shares of the goods' reference value, demand keeps its
// anchor; the first is the paired run
constexpr std::array<double, 3> COLD_SHARES = {1.0, 4.0, 0.25};  // [E] Do 4's arms: 4 times and a quarter

// An item's band: its lowest and highest typical price over the run's second half; none 0 and 0
std::pair<double, double> BandOf(Result const& result, std::uint32_t item)
{
    std::vector<double> const prices = MarketStates::PricesFrom(result, item, result.hours.size() / 2);
    if (prices.empty())
        return {0.0, 0.0};
    auto const [low, high] = std::minmax_element(prices.begin(), prices.end());
    return {*low, *high};
}

bool Inside(Result const& result, std::size_t hour, std::uint32_t item, std::pair<double, double> const& band)
{
    auto const found = result.hours[hour].prices.find(item);
    return found != result.hours[hour].prices.end() && found->second.unitPrice &&
           found->second.unitPrice >= band.first && found->second.unitPrice <= band.second;
}

// The first model hour, 1 on, whose typical price lies in the band; 0 none
std::size_t ReachOf(Result const& result, std::uint32_t item, std::pair<double, double> const& band)
{
    for (std::size_t hour = 0; hour < result.hours.size(); ++hour)
        if (Inside(result, hour, item, band))
            return hour + 1;
    return 0;
}

// An item's first typical price and its model hour; - none
std::string FirstPrice(Result const& result, std::uint32_t item)
{
    for (std::size_t hour = 0; hour < result.hours.size(); ++hour)
        if (auto const found = result.hours[hour].prices.find(item);
            found != result.hours[hour].prices.end() && found->second.unitPrice)
            return std::to_string(found->second.unitPrice) + " (" + std::to_string(hour + 1) + ")";
    return "-";
}

// A class's expiries and lots vendored over the run's first hours
std::pair<std::uint64_t, std::uint64_t> UnsoldOf(Result const& result, std::uint32_t classId, std::size_t hours)
{
    std::pair<std::uint64_t, std::uint64_t> unsold{};
    for (std::size_t hour = 0; hour < std::min(hours, result.hours.size()); ++hour)
        if (auto const found = result.hours[hour].kinds.find(classId); found != result.hours[hour].kinds.end())
        {
            unsold.first += found->second.expiries;
            unsold.second += found->second.vendored;
        }
    return unsold;
}

// A class's sales over the run's second half: a cold run that sells none there is locked (AH.44)
std::uint64_t LateSalesOf(Result const& result, std::uint32_t classId)
{
    std::uint64_t sales = 0;
    for (std::size_t hour = result.hours.size() / 2; hour < result.hours.size(); ++hour)
        if (auto const found = result.hours[hour].kinds.find(classId); found != result.hours[hour].kinds.end())
            sales += found->second.sales;
    return sales;
}

// AH14b's cold starts (Do 4), printed, never judged: the material starts without a price in an empty house and its
// sellers read COLD_SHARES of its reference value, each seed paired with the same seed at 1. Per balanced market and
// share, each seed's first model hour whose typical price lies in the paired run's band, the material's expiries and
// vendored lots up to it, the trend from then on beside the paired run's from the same hour, and a summary
void MadeUpReport(MarketStates::Overrides const& overrides, std::uint32_t seedCount)
{
    using namespace MarketStates;
    std::array<std::string_view, 2> const markets = {"balanced-flush", "balanced-poor"};
    auto const paramsOf = [&](std::string_view market, double share)
    {
        auto const preset = std::find_if(STATE_PRESETS.begin(), STATE_PRESETS.end(),
                                         [market](StatePreset const& row) { return row.name == market; });
        Params params = Applied(preset->params, overrides);
        params.arm.sellerReference = share;
        return params;
    };
    Good const& material = GOODS[0];
    Params const shown = paramsOf(markets[0], COLD_SHARES[0]);
    std::size_t const third = (static_cast<std::size_t>(shown.hours) + 2) / 3;
    std::cout
        << "# Made-up price: cold starts (AH14b)\n\nRule: " << ArmWords(shown.arm) << ". Clock rate " << shown.clockRate
        << ", " << shown.visitsPerHour << " visits per bot hour, " << shown.hours << " model hours, seeds 1 to "
        << seedCount << ".\n\nThe material (" << material.goods.item << ", reference value " << material.goods.reference
        << ", sell price " << material.goods.sellPrice
        << ") starts without a price in an empty house; its sellers read the share times the reference value "
        << "demand anchors on, and each seed is paired with the same seed at share 1. Band: the paired run's "
        << "lowest to highest typical price over its second half. Reached: the first model hour whose typical "
        << "price lies in it; inside after: the share of the hours from then on that do. Expiries and vendored: "
        << "the material's lots up to that hour (the whole run when not reached), the paired run's over the "
        << "same hours in brackets. Trend: AH.33's fit from the later of that hour and the first third (hour " << third
        << "), % a day, beside the paired run's from the same hour; - fewer than " << TREND_POINTS
        << " daily prices. Late price: the mean typical price over the last quarter. Late sales: the material's "
        << "sales over the run's second half; a run with none is locked. First price: the first typical price and "
        << "its hour.\n";
    std::vector<std::vector<std::vector<Result>>> runs(markets.size(),
                                                       std::vector<std::vector<Result>>(COLD_SHARES.size()));
    for (std::uint32_t seed = 1; seed <= seedCount; ++seed)
        for (std::size_t market = 0; market < markets.size(); ++market)
            for (std::size_t share = 0; share < COLD_SHARES.size(); ++share)
            {
                Result result = Sim(StateMarket(paramsOf(markets[market], COLD_SHARES[share]), seed)).Run();
                CheckClean(result, "made-up, " + std::string(markets[market]) + " share " +
                                       Hundredths(COLD_SHARES[share]) + " seed " + std::to_string(seed));
                runs[market][share].push_back(std::move(result));
            }
    auto const median = [](std::vector<double> const& values, bool sign)
    { return values.empty() ? std::string("-") : Tenths(RangeOf(values).median, sign); };
    for (std::size_t market = 0; market < markets.size(); ++market)
    {
        std::cout << "\n## " << markets[market] << "\n\n| share | seed | first price (h) | band | reached, h | "
                  << "inside after % | expiries | vendored | late price | late sales | trend from, h | trend % a day | "
                  << "paired | difference |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";
        std::string summary;
        for (std::size_t share = 0; share < COLD_SHARES.size(); ++share)
        {
            std::vector<double> reaches;
            std::vector<double> insides;
            std::vector<double> expiries;
            std::vector<double> vendored;
            std::vector<double> lates;
            std::vector<double> differences;
            std::size_t higher = 0;
            std::size_t locked = 0;
            for (std::size_t at = 0; at < seedCount; ++at)
            {
                Result const& paired = runs[market][0][at];
                Result const& result = runs[market][share][at];
                std::pair<double, double> const band = BandOf(paired, material.goods.item);
                std::size_t const reach = ReachOf(result, material.goods.item, band);
                std::size_t inside = 0;
                for (std::size_t hour = reach ? reach - 1 : result.hours.size(); hour < result.hours.size(); ++hour)
                    inside += Inside(result, hour, material.goods.item, band) ? 1 : 0;
                double const insideShare =
                    reach ? 100.0 * static_cast<double>(inside) / static_cast<double>(result.hours.size() - reach + 1)
                          : 0.0;
                std::size_t const until = reach ? reach : result.hours.size();
                auto const unsold = UnsoldOf(result, material.goods.classId, until);
                auto const pairedUnsold = UnsoldOf(paired, material.goods.classId, until);
                double const late = LatePrice(result, material.goods.item);
                std::uint64_t const lateSales = LateSalesOf(result, material.goods.classId);
                locked += lateSales ? 0 : 1;
                std::size_t const from = std::max(reach, third);
                Trend const trend = TrendFrom(result, material.goods.item, from);
                Trend const pairedTrend = TrendFrom(paired, material.goods.item, from);
                auto const beside = [share](std::string const& own, std::string const& other)
                { return share ? own + " (" + other + ")" : own; };
                std::string difference = "-";
                if (share && trend.fitted && pairedTrend.fitted)
                {
                    differences.push_back(trend.perDay - pairedTrend.perDay);
                    difference = Tenths(differences.back(), true);
                    higher += differences.back() > 0.0 ? 1 : 0;
                }
                if (reach)
                {
                    reaches.push_back(static_cast<double>(reach));
                    insides.push_back(insideShare);
                }
                expiries.push_back(static_cast<double>(unsold.first));
                vendored.push_back(static_cast<double>(unsold.second));
                if (late)
                    lates.push_back(late);
                std::cout << "| " << Hundredths(COLD_SHARES[share]) << " | " << at + 1 << " | "
                          << FirstPrice(result, material.goods.item) << " | " << MarketStates::Whole(band.first)
                          << " to " << MarketStates::Whole(band.second) << " | "
                          << (reach ? std::to_string(reach) : "not reached") << " | "
                          << (reach ? Tenths(insideShare) : "-") << " | "
                          << beside(std::to_string(unsold.first), std::to_string(pairedUnsold.first)) << " | "
                          << beside(std::to_string(unsold.second), std::to_string(pairedUnsold.second)) << " | "
                          << beside(MarketStates::Whole(late),
                                    MarketStates::Whole(LatePrice(paired, material.goods.item)))
                          << " | "
                          << beside(std::to_string(lateSales),
                                    std::to_string(LateSalesOf(paired, material.goods.classId)))
                          << " | " << from << " | " << (trend.fitted ? Tenths(trend.perDay, true) : "-") << " | "
                          << (share ? (pairedTrend.fitted ? Tenths(pairedTrend.perDay, true) : "-") : "-") << " | "
                          << difference << " |\n";
            }
            std::sort(reaches.begin(), reaches.end());
            summary += "| " + Hundredths(COLD_SHARES[share]) + " | " + std::to_string(reaches.size()) + " of " +
                       std::to_string(seedCount) + " | " + median(reaches, false) + " | " +
                       (reaches.empty() ? std::string("-") : MarketStates::Whole(reaches.back())) + " | " +
                       median(insides, false) + " | " + median(expiries, false) + " | " + median(vendored, false) +
                       " | " + median(lates, false) + " | " + std::to_string(locked) + " | " +
                       (share ? median(differences, true) + " | " + std::to_string(higher) + " of " +
                                    std::to_string(differences.size())
                              : std::string("- | -")) +
                       " |\n";
        }
        std::cout << "\n### Summary, " << markets[market] << "\n\nMedians over the seeds (reach and inside after over "
                  << "the seeds that reached); seeds higher: the seeds whose trend lies above the paired run's.\n\n"
                  << "| share | seeds reached | median reach, h | latest reach, h | inside after % | expiries | "
                  << "vendored | late price | locked | trend difference % a day | seeds higher |\n"
                  << "|---|---|---|---|---|---|---|---|---|---|---|\n"
                  << summary;
    }
}

// The crafter: profession coverage's sale crafts make bolts where they sell dear and none where they sell under the
// vendor
void CheckCrafter(std::string const& repo)
{
    auto const index = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *index, error),
          "crafter: the recipe index dump parses: " + error);
    // dear; cheap and never running out; cheap and sold out (economy EC19: the buyers' asks left open bring supply)
    struct Variant
    {
        char const* name;
        bool dear;
        std::uint32_t planted;
    };
    std::array<Variant, 3> const variants = {{{"dear", true, MarketStates::PLANTED_BOLTS},
                                              {"cheap", false, MarketStates::PLENTY_BOLTS},
                                              {"cheap, sold out", false, MarketStates::PLANTED_BOLTS}}};
    std::array<std::uint64_t, 3> crafted{};
    for (std::size_t at = 0; at < variants.size(); ++at)
    {
        Variant const& variant = variants[at];
        Result const result = Sim(MarketStates::CrafterMarket(index, variant.dear, 1, variant.planted)).Run();
        std::string const what = std::string("crafter, bolts ") + variant.name;
        CheckClean(result, what);
        crafted[at] = result.unitsCrafted;
        auto const found = result.items.find(MarketStates::BOLT);
        std::cout << what << ": " << result.unitsCrafted << " bolts crafted from " << result.reagentsUsed << " linen, "
                  << (found == result.items.end() ? 0 : found->second.sales) << " bolt sales\n";
    }
    Check(crafted[0] > 0 && !crafted[1], "crafter: supply answers the price (" + std::to_string(crafted[0]) +
                                             " bolts crafted dear, " + std::to_string(crafted[1]) + " cheap)");
    Check(crafted[2] > 0, "crafter (EC19): cheap bolts sold out leave asks open, and they bring supply (" +
                              std::to_string(crafted[2]) + " bolts crafted)");
}

// Economy EC19: bags asked for and not offered are made in lots of the units asked and the asks fall as they sell;
// the pants nobody asks for are never made
void CheckAskedCrafter(std::string const& repo)
{
    auto const index = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *index, error),
          "asked crafter: the recipe index dump parses: " + error);
    auto const unitsOf = [](Result const& result, std::uint32_t item)
    {
        auto const found = result.items.find(item);
        return found == result.items.end() ? MarketSim::ItemTally{} : found->second;
    };
    auto const listed = [](Result const& result, std::uint32_t item)
    {
        auto const found = result.items.find(item);
        return found == result.items.end() ? 0ull : static_cast<unsigned long long>(found->second.crafted);
    };
    Result const result = Sim(MarketStates::AskedBagMarket(index, 1)).Run();
    std::string const what = "asked crafter (EC19)";
    CheckClean(result, what);
    MarketSim::ItemTally const bag = unitsOf(result, MarketStates::LINEN_BAG);
    std::cout << what << ": " << result.unitsCrafted << " units crafted; bags listed " << bag.listings << ", sold "
              << bag.sales << ", asks by quarter " << bag.asks[0] << "/" << bag.asks[1] << "/" << bag.asks[2] << "/"
              << bag.asks[3] << "; bags crafted " << bag.crafted << ", pants crafted "
              << listed(result, MarketStates::LINEN_PANTS) << "\n";
    Check(bag.sales > 0 && bag.asks[0] > 0 && bag.asks[3] < bag.asks[0] && !bag.asks[3],
          what + ": the bags asked for are made and sell, the asks fall to none in the last quarter");
    Check(!listed(result, MarketStates::LINEN_PANTS), what + ": the pants nobody asks for are never made");
}

// Rate.Auction.Time and Rate.Auction.Deposit on our servers (config/worldserver.overrides.conf)
constexpr double LIVE_RATE = 1.0 / 6.0;

// Economy EC40a: the rule a crafter buys inputs by (SaleInputRules.h), its invariants over a seeded sweep of inputs
// (a cast's inputs two reagents, two of the first and one of the second): no purchase without asks, never more than the
// share at the inputs' limit prices, the margin kept at those prices; the crafter's own lots, held units and sales
// answer the asks once each; no offer, a share too small for a cast, a lot at most
void CheckSaleInputRule()
{
    using SaleInputs::Choice;
    using SaleInputs::Input;
    using SaleInputs::Reason;
    std::mt19937 rng(40);
    std::uint64_t withoutAsks = 0;
    std::uint64_t overShare = 0;
    std::uint64_t underMargin = 0;
    std::uint64_t overLot = 0;
    std::uint64_t bought = 0;
    for (std::uint32_t at = 0; at < 20000; ++at)
    {
        std::uint32_t const first = 5 + rng() % 2000;
        std::uint32_t const second = 1 + rng() % 500;
        Input in;
        in.askedUnits = rng() % 4 ? rng() % 40 : 0;
        in.openUnits = in.askedUnits ? rng() % (in.askedUnits + 1) : 0;
        in.productsPerCast = 1 + rng() % 3;
        in.inputsPerCast = 2.0 * first + second;
        in.proceedsPerCast = in.inputsPerCast * (0.5 + static_cast<double>(rng() % 1000) / 100.0);
        in.spendable = rng() % 400000;
        in.committed = rng() % 3 ? 0 : rng() % 40000;
        double const budget = std::floor(SaleInputs::SHARE * static_cast<double>(in.spendable));
        double const left = std::max(budget - static_cast<double>(in.committed), 0.0);
        auto const atLimits = [first, second](Choice const& choice)
        {
            return static_cast<double>(choice.casts) *
                   (2.0 * SaleInputs::LimitEach(first, choice) + SaleInputs::LimitEach(second, choice));
        };
        Choice const choice = SaleInputs::Decide(in);
        bought += choice.casts ? 1 : 0;
        if (!in.askedUnits)
            withoutAsks += choice.casts ? 1 : 0;
        overShare += atLimits(choice) > left || choice.spendCap > left ? 1 : 0;
        double const cost = choice.casts ? atLimits(choice) / choice.casts : 0.0;
        underMargin += choice.casts && cost * (1.0 + SaleInputs::MARGIN) > in.proceedsPerCast + 1e-6 ? 1 : 0;
        std::uint32_t const each = std::max<std::uint32_t>(in.productsPerCast, 1);
        overLot +=
            choice.casts > (::Market::MAX_LOT + each - 1) / each || choice.casts > (in.openUnits + each - 1) / each ? 1
                                                                                                                    : 0;
    }
    std::cout << "sale inputs rule (EC40a): 20000 inputs, " << bought << " buy; without asks " << withoutAsks
              << ", past the share " << overShare << ", under the margin " << underMargin
              << ", past the lot or the asks " << overLot << "\n";
    Check(bought > 0, "sale inputs rule: the sweep buys");
    Check(!withoutAsks, "sale inputs rule: no purchase without asks");
    Check(!overShare, "sale inputs rule: the casts' inputs at their limit prices never pass the share");
    Check(!underMargin, "sale inputs rule: at their limit prices the inputs keep the margin");
    Check(!overLot, "sale inputs rule: never more casts than the asks' units or a lot");
    // the reasons
    Input in;
    in.askedUnits = 10;
    in.openUnits = 10;
    in.inputsPerCast = 100.0;
    in.proceedsPerCast = 105.0;
    in.spendable = 100000;
    Check(SaleInputs::Decide(in).reason == Reason::Margin, "sale inputs rule: 5 % over the inputs is under the margin");
    in.proceedsPerCast = 1000.0;
    in.inputsPerCast = 0.0;
    Check(SaleInputs::Decide(in).reason == Reason::NoOffer, "sale inputs rule: an input offered nowhere buys nothing");
    in.inputsPerCast = 100.0;
    in.spendable = 1000;
    Check(SaleInputs::Decide(in).reason == Reason::Share, "sale inputs rule: a share under one cast buys nothing");
    in.spendable = 100000;
    in.openUnits = 0;
    Check(SaleInputs::Decide(in).reason == Reason::Answered, "sale inputs rule: asks answered buy nothing");
    in.askedUnits = 0;
    Check(SaleInputs::Decide(in).reason == Reason::NoAsks, "sale inputs rule: no asks buy nothing");
    in.askedUnits = 10;
    in.openUnits = 10;
    in.lists = false;
    Check(SaleInputs::Decide(in).reason == Reason::GivenUp,
          "sale inputs rule: a product the crafter lists no more (its relist limit passed) buys nothing");
    // EC40b: one product's order by its reagents (a bag of three bolts and three threads, asked for four times)
    {
        using SaleInputs::HeldCasts;
        using SaleInputs::Plan;
        using SaleInputs::Reagent;
        Input asked;
        asked.askedUnits = asked.openUnits = 4;
        asked.spendable = 1000000;
        auto const planOf = [&asked](std::vector<Reagent> const& reagents, double proceeds)
        { return SaleInputs::PlanOrder(reagents, asked, [proceeds](double) { return proceeds; }); };
        Plan const both = planOf({{1, 3, 0, 100, 0}, {2, 3, 0, 10, 0}}, 1000.0);
        Check(both.choice.casts == 4 && both.inputsPerCast == 330.0 && both.order.inputs.size() == 2 &&
                  SaleInputs::UnitsLeft(both.order.inputs[0], 4) == 12 &&
                  SaleInputs::UnitsLeft(both.order.inputs[1], 4) == 12,
              "sale order: both inputs are bought for the four bags asked for");
        // the thread the house lacks comes from the bags and bounds the casts, its cost against the margin
        Plan const held = planOf({{1, 3, 0, 100, 0}, {2, 3, 7, 0, 10}}, 1000.0);
        Check(held.choice.casts == 2 && held.inputsPerCast == 300.0 && !SaleInputs::UnitsLeft(held.order.inputs[1], 2),
              "sale order: an input only the bags hold bounds the casts and is not bought");
        Check(planOf({{1, 3, 0, 100, 0}, {2, 3, 2, 0, 10}}, 1000.0).choice.reason == Reason::NoOffer,
              "sale order: an input neither house nor bags have for one cast buys nothing");
        Check(planOf({{1, 3, 0, 100, 0}, {2, 3, 12, 0, 0}}, 340.0).choice.casts == 4 &&
                  planOf({{1, 3, 0, 100, 0}, {2, 3, 12, 0, 10}}, 340.0).choice.reason == Reason::Margin,
              "sale order: the held inputs count against the margin");
        // one herb wanted, a lot of 19 at 2739 (EC59b's Horde alchemist, run scenario-1797958355860): the whole lot is
        // its price; control: by the lot's unit price it chooses a product whose input it can then not buy
        asked.askedUnits = asked.openUnits = 1;
        std::vector<Reagent> herb = {{1, 1, 0, 145, 0}, {2, 1, 20, 0, 0}, {3, 1, 0, 15, 0}};
        std::uint32_t const wanted =
            SaleInputs::UnitsToBuy(herb[0], HeldCasts(herb), SaleInputs::WantedCasts(herb, asked.openUnits, 1));
        Plan const byUnit = planOf(herb, 477.0);
        herb[0].price = static_cast<std::uint32_t>(SaleInputs::LotPriceEach(2739, 19, wanted));
        Check(wanted == 1 && herb[0].price == 2739 && planOf(herb, 477.0).choice.reason == Reason::Margin &&
                  byUnit.choice.casts == 1 && byUnit.order.inputs[0].limitEach < 2739 &&
                  SaleInputs::LotPriceEach(2739, 19, 0) == 145 && SaleInputs::LotPriceEach(300, 3, 12) == 100,
              "sale order: a lot bigger than the need is weighed whole; control by its unit price buys (caught)");
        asked.askedUnits = asked.openUnits = 4;
        double const limits = 3.0 * held.order.inputs[0].limitEach + 3.0 * 10.0;
        Check(held.order.inputs[0].limitEach > 100 && limits * (1.0 + SaleInputs::MARGIN) <= 1000.0,
              "sale order: at the bought input's limit the cast keeps the margin over both");
        // the bags' whole casts are the path's sale crafts: the order takes only the units left beside them
        std::vector<Reagent> const some = {{1, 3, 4, 100, 0}, {2, 3, 9, 10, 0}};
        Plan const beside = planOf(some, 1000.0);
        Check(HeldCasts(some) == 1 && beside.order.inputs[0].spare == 1 && beside.order.inputs[1].spare == 6 &&
                  SaleInputs::UnitsLeft(beside.order.inputs[0], 4) == 11 &&
                  SaleInputs::UnitsLeft(beside.order.inputs[1], 4) == 6,
              "sale order: spare units beyond the casts they make alone come off the purchase");
        // the purchases, their casts and what a product cost
        SaleInputs::Run run;
        run.orders.push_back(held.order);
        SaleInputs::Order& order = run.orders.front();
        Check(!SaleInputs::HasCrafts(run) && !SaleInputs::CastsOf(order), "sale order: nothing bought crafts nothing");
        // before the purchase the visit's listings leave the held inputs of the casts, none more
        SaleInputs::Run placed = run;
        placed.placed = true;
        Check(
            SaleInputs::HeldUnits(run, 2) == 6 && !SaleInputs::HeldUnits(run, 1) && !SaleInputs::HeldUnits(run, 3) &&
                !SaleInputs::HeldUnits(placed, 2),
            "sale order: six of the seven held threads stay unlisted for its two casts, none once the stop placed it");
        order.inputs[0].bought = 5;
        order.inputs[0].paid = 600;
        Check(SaleInputs::HasCrafts(run) && SaleInputs::CastsOf(order) == 1 &&
                  SaleInputs::UnitsLeft(order.inputs[0], 2) == 1 && SaleInputs::MadeCopperEach(order, 1) == 390,
              "sale order: five bolts at 120 make one bag that cost 390 with its held thread, one bolt left to buy");
        order.crafted = true;
        Check(!SaleInputs::HasCrafts(run), "sale order: a crafted order is not made again");
        order.productsPerCast = 4;
        Check(SaleInputs::MadeCopperEach(order, 1) == 98, "sale order: the cost is shared by a cast's products");
        // the line: apart from the bot's own line of the item, no bid, no draw on its worth
        AuctionRules::BuyLine const line =
            AuctionRules::LineOf(LineOwner::SaleInput, 1, 6, held.order.inputs[0].limitEach, -1.0, 1.0f, 0);
        AuctionRules::BuyLine const use = AuctionRules::LineOf(LineOwner::Use, 1, 6, 100.0, -1.0, 1.0f, 0);
        Check(AuctionRules::DecidedKey(line) != AuctionRules::DecidedKey(use) &&
                  AuctionRules::CeilingOf(AuctionRules::DrawnLine(line, 1.5)) == held.order.inputs[0].limitEach &&
                  AuctionRules::CeilingOf(AuctionRules::DrawnLine(use, 1.5)) == 150 &&
                  !AuctionRules::AnswersPrice(line, 1, 1.0) &&
                  !AuctionRules::LinePatienceSeconds(LineOwner::SaleInput, {}, {}) &&
                  AuctionRules::OwnerWord(LineOwner::SaleInput) == "sale_input",
              "sale order: its line keeps its limit undrawn, waits for no bid and is decided apart from a use line");
        // Economy EC59b: a buff's line is a use line in all but its place, after every other line of the list
        AuctionRules::BuyLine buff = use;
        buff.item = 2;
        buff.owner = LineOwner::Buff;
        std::vector<AuctionRules::BuyLine> const list =
            AuctionRules::BuyList({buff, AuctionRules::LineOf(LineOwner::Gear, 3, 1, 100.0, -1.0, 1.0f, 0),
                                   AuctionRules::LineOf(LineOwner::Path, 4, 1, 100.0, -1.0, 1.0f, 0), use});
        Check(list.size() == 4 && list.front().owner == LineOwner::Use && list.back().owner == LineOwner::Buff &&
                  AuctionRules::CeilingOf(AuctionRules::DrawnLine(buff, 1.5)) == 150 &&
                  AuctionRules::AnswersPrice(buff, 1, 1.0) &&
                  AuctionRules::LinePatienceSeconds(LineOwner::Buff, {}, {}) ==
                      AuctionRules::LinePatienceSeconds(LineOwner::Use, {}, {}) &&
                  AuctionRules::OwnerWord(LineOwner::Buff) == "buff",
              "buff line: last in the list, its worth drawn and its price answered as a use line's");
    }
    // the crafter's own answer (EC19's overcount): 16 asks of a unit at 5000 each
    AuctionIndex::ItemEntry entry;
    entry.unmet.asks = 16;
    entry.unmet.units = 16;
    entry.unmet.topLimit = 5000;
    entry.unmet.limits.assign(16, 5000);
    using SaleInputs::OpenUnits;
    Check(OpenUnits(entry, {}) == 16, "sale inputs own: nothing of its own leaves the 16 units open");
    Check(OpenUnits(entry, {6, 4}) == 6 && OpenUnits(entry, {10, 6}) == 0 && OpenUnits(entry, {0, 4}) == 12,
          "sale inputs own: its lots and its held units answer the asks (its sales ended theirs, EC47)");
    entry.offers.units = 8;
    entry.offers.cheapestUnitBuyout = 4000;
    Check(OpenUnits(entry, {6, 0}) == 8 && ::Market::OpenAskedUnits(entry) == 8,
          "sale inputs own: its lots among the cheap offers count once");
    entry.offers.cheapestUnitBuyout = 6000;
    Check(OpenUnits(entry, {6, 0}) == 10 && ::Market::OpenAskedUnits(entry) == 16,
          "sale inputs own: its lots dearer than the asks count too, other dear offers do not");
    Check(!OpenUnits(AuctionIndex::ItemEntry{}, {}), "sale inputs own: no asks, nothing open");
}

// Economy EC40a in the simulation: the asked bag market with a tailor who holds nothing and buys bolts and thread
// (48 h); off (no purchase) and the rule; then an invented market with the product (glut-flush), twice on one seed
// Economy EC47: an item's published asks left unbought over a run, read at the hours' ends: the most at once and at
// the end, the most by which they passed the buyers still asking then; the last hour with one standing and the last
// hour a crafter bought an input (-1: none); the units of it the crafters had at the end (standing and carried) and
// took to a vendor
struct AskPath
{
    std::uint32_t peak{0};
    std::uint32_t end{0};
    std::int64_t over{0};
    int lastAsk{-1};
    int lastBuy{-1};
    std::uint32_t ownEnd{0};
    std::uint64_t vendored{0};
};

AskPath AskPathOf(Result const& run, std::uint32_t item)
{
    AskPath path;
    for (std::size_t hour = 0; hour < run.hours.size(); ++hour)
    {
        auto const found = run.hours[hour].unmet.find(item);
        std::uint32_t const asks = found == run.hours[hour].unmet.end() ? 0 : found->second;
        path.peak = std::max(path.peak, asks);
        auto const asking = run.hours[hour].asking.find(item);
        path.over = std::max<std::int64_t>(
            path.over, static_cast<std::int64_t>(asks) -
                           (asking == run.hours[hour].asking.end() ? 0 : static_cast<std::int64_t>(asking->second)));
        path.lastAsk = asks ? static_cast<int>(hour) : path.lastAsk;
        path.lastBuy = run.hours[hour].inputPurchases ? static_cast<int>(hour) : path.lastBuy;
    }
    if (!run.hours.empty())
    {
        auto const found = run.hours.back().unmet.find(item);
        path.end = found == run.hours.back().unmet.end() ? 0 : found->second;
        auto const own = run.hours.back().own.find(item);
        path.ownEnd = own == run.hours.back().own.end() ? 0 : own->second;
    }
    if (auto const found = run.items.find(item); found != run.items.end())
        path.vendored = found->second.crafterVendored;
    return path;
}

// Input buying ends with the asks (EC47b): nothing the crafters made was made for nobody. Every product made was
// bought, or at the run's end stands or is carried for an ask still open; none went to a vendor. Read at the end, so
// no publication lag enters it. Ended: the crafters' own units answer every ask left (none left: all served); Open:
// buyers still ask for more than the crafters have (a need the market does not meet, not buying past it); Runs: a
// product went to a vendor, or the crafters hold more than the asks left
enum class Ending : std::uint8_t
{
    Ended,
    Open,
    Runs
};

Ending EndingOf(AskPath const& path)
{
    if (path.vendored || path.ownEnd > path.end)
        return Ending::Runs;
    return path.ownEnd == path.end ? Ending::Ended : Ending::Open;
}

bool BuyingEnds(AskPath const& path) { return EndingOf(path) != Ending::Runs; }

// The Linen Bag's inputs as the tailor paid for them (the recipe dump: 3 bolts and 3 thread), copper
constexpr std::uint64_t BAG_INPUTS = 3 * MarketStates::INPUT_BOLT + 3 * MarketStates::INPUT_THREAD;

void CheckSaleInputs(std::string const& repo)
{
    auto const index = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *index, error),
          "sale inputs: the recipe index dump parses: " + error);
    struct Arm
    {
        char const* name;
        bool inputs;
    };
    std::array<Arm, 2> const arms = {{{"off", false}, {"rule", true}}};
    std::array<Result, 2> runs;
    auto const tally = [](Result const& result, std::uint32_t item)
    {
        auto const found = result.items.find(item);
        return found == result.items.end() ? ItemTally{} : found->second;
    };
    for (std::size_t at = 0; at < arms.size(); ++at)
    {
        runs[at] = Sim(MarketStates::AskedBagMarket(index, 1, arms[at].inputs)).Run();
        Result const& run = runs[at];
        std::string const what = std::string("sale inputs, bag market, ") + arms[at].name;
        CheckClean(run, what);
        ItemTally const bag = tally(run, MarketStates::LINEN_BAG);
        std::cout << what << ": " << run.inputPurchases << " input purchases (" << run.inputUnits << " units, "
                  << run.inputCopper << " copper), without asks " << run.inputsWithoutAsks << ", past the share "
                  << run.inputsOverShare << "; bags crafted " << bag.crafted << ", sold " << bag.sales
                  << ", pants crafted " << tally(run, MarketStates::LINEN_PANTS).crafted << "; tailor's purse "
                  << run.crafterMoneyStart << " -> " << run.crafterMoneyEnd << "\n";
    }
    ItemTally const ruled = tally(runs[1], MarketStates::LINEN_BAG);
    // off is EC19's market: the tailor's own 60 bolts make its bags, it buys none
    Check(!runs[0].inputPurchases, "sale inputs, bag market, off: no input bought");
    Check(runs[1].inputPurchases > 0 && ruled.crafted > 0 && ruled.sales > 0,
          "sale inputs, bag market, rule: the tailor buys bolts and thread, makes bags and sells them");
    Check(!runs[1].inputsWithoutAsks && !runs[1].inputsOverShare && !tally(runs[1], MarketStates::LINEN_PANTS).crafted,
          "sale inputs, bag market, rule: no purchase without asks or past the share, no pants");
    // The tailor's purse is printed above, not checked: what it gets is the print's finding (EC40a, EC47), not the
    // rule's invariant
    // EC47: the record the crafters read holds one ask a buyer and a purchase ends it; a bag never lists under what
    // its tailor paid for its inputs; the tailor's input buying ends once the asks are served. Controls: the asks
    // carry no buyer, a purchase leaves its ask
    AskPath const ruledAsks = AskPathOf(runs[1], MarketStates::LINEN_BAG);
    Result const noBuyer = Sim(MarketStates::AskedBagMarket(index, 1, true), MarketSim::Fault::AskWithoutBuyer).Run();
    Result const kept = Sim(MarketStates::AskedBagMarket(index, 1, true), MarketSim::Fault::ServedKept).Run();
    AskPath const noBuyerAsks = AskPathOf(noBuyer, MarketStates::LINEN_BAG);
    AskPath const keptAsks = AskPathOf(kept, MarketStates::LINEN_BAG);
    std::uint64_t const keptSales = tally(kept, MarketStates::LINEN_BAG).sales;
    std::cout << "sale inputs, bag market (EC47): published bag asks at most " << ruledAsks.peak << ", at the end "
              << ruledAsks.end << " (" << ruled.sales << " of " << MarketStates::BAG_BUYERS << " buyers served), last "
              << "ask hour " << ruledAsks.lastAsk << ", last input purchase hour " << ruledAsks.lastBuy
              << "; lowest bag listed " << ruled.lowestUnitAsk << " against inputs of " << BAG_INPUTS
              << "; controls: without a buyer at most " << noBuyerAsks.peak << ", kept after a purchase at the end "
              << keptAsks.end << " (" << keptSales << " served)\n";
    // the bag's askers: its use lines' buyers and every bot whose bag line asks for it; still asking: their last word
    // on it was an ask, not a purchase
    auto const askers = [](ItemTally const& item, bool stillAsking)
    {
        return static_cast<std::uint32_t>(std::count_if(item.asked.begin(), item.asked.end(),
                                                        [stillAsking](auto const& buyer)
                                                        { return !stillAsking || buyer.second; }));
    };
    ItemTally const noBuyerBag = tally(noBuyer, MarketStates::LINEN_BAG);
    ItemTally const keptBag = tally(kept, MarketStates::LINEN_BAG);
    std::cout << "sale inputs, bag market (EC47): askers " << askers(ruled, false) << ", still asking at the end "
              << askers(ruled, true) << "; controls: without a buyer askers " << askers(noBuyerBag, false)
              << ", kept still asking " << askers(keptBag, true) << "\n";
    Check(ruledAsks.peak > 0 && ruledAsks.peak <= askers(ruled, false),
          "sale inputs, bag market (EC47): one buyer's repeated skips are one ask (the published asks never pass the "
          "buyers that asked)");
    Check(noBuyerAsks.peak > askers(noBuyerBag, false),
          "sale inputs, bag market (EC47): control, asks without a buyer pass the buyers that asked (caught)");
    Check(ruled.sales > 0 && ruledAsks.over <= 0,
          "sale inputs, bag market (EC47): a purchase removes its ask (at no hour more asks than the buyers still "
          "asking)");
    Check(keptSales > 0 && keptAsks.over > 0,
          "sale inputs, bag market (EC47): control, a purchase that leaves its ask is caught (" +
              std::to_string(keptAsks.over) + " asks over the buyers still asking)");
    Check(ruled.crafted > 0 && ruled.lowestUnitAsk >= BAG_INPUTS,
          "sale inputs, bag market (EC47): a made-for-sale bag never lists under its paid inputs");
    Check(BuyingEnds(ruledAsks),
          "sale inputs, bag market (EC47): input buying ends by itself once the asks are served");
    // EC47b: seed 14 lists its first bags over the buyers' limits, they expire past the relist limit and the tailor
    // would vendor every bag it makes after; it buys no input for them (given up)
    Result const givenUp = Sim(MarketStates::AskedBagMarket(index, 14, true)).Run();
    CheckClean(givenUp, "sale inputs, bag market seed 14");
    std::uint64_t const refusals = givenUp.inputReasons[Slot(SaleInputs::Reason::GivenUp)];
    std::cout << "sale inputs, bag market seed 14 (EC47b): given up " << refusals << ", input units "
              << givenUp.inputUnits << ", bags made " << tally(givenUp, MarketStates::LINEN_BAG).crafted << ", sold "
              << tally(givenUp, MarketStates::LINEN_BAG).sales << ", to a vendor "
              << AskPathOf(givenUp, MarketStates::LINEN_BAG).vendored << "\n";
    Check(refusals > 0, "sale inputs, bag market seed 14 (EC47b): the tailor buys no input for bags it lists no more");
    // an invented market with the product, at the live clock and deposit, twice on one seed
    auto const product = std::make_shared<Recipes::RecipeIndex>();
    Check(Recipes::RecipeIndex::Parse(
              MarketStates::ProductDump(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt")), *product, error),
          "sale inputs: the dump with the product's recipe parses: " + error);
    MarketStates::Params params = MarketStates::STATE_PRESETS[4].params;  // glut-flush: the material on offer
    params.hours = CHECK_HOURS;
    params.clockRate = LIVE_RATE;
    params.arm.depositRate = LIVE_RATE;
    Result const once = Sim(MarketStates::SaleInputMarket(params, product, 1, true)).Run();
    Result const twice = Sim(MarketStates::SaleInputMarket(params, product, 1, true)).Run();
    CheckClean(once, "sale inputs, glut-flush");
    Check(Digest(once) == Digest(twice), "sale inputs, glut-flush: the same seed gives the same run");
    // Whether the crafters buy here is the print's (EC40a): in the invented states the material is seldom on offer at
    // their visits and dear when it is (AH.35), so a check that they buy failed twice for that reason and was cut
    std::cout << "sale inputs, glut-flush seed 1: " << once.inputPurchases << " input purchases, " << once.unitsCrafted
              << " made; decisions";
    for (std::size_t reason = 0; reason < SaleInputs::REASON_COUNT; ++reason)
        std::cout << " " << SaleInputs::REASON_WORDS[reason] << " " << once.inputReasons[reason];
    std::cout << "; inputs read on offer nowhere " << once.inputsUnoffered << " (another seller's lot stood in the "
              << "snapshot's house at " << once.unofferedInSnapshotHouse << ", was listed since at "
              << once.unofferedListedSince << ")\n";
    Check(!once.inputsWithoutAsks && !once.inputsOverShare,
          "sale inputs, glut-flush: never a purchase without asks or past the share");
    Check(
        !once.unofferedInSnapshotHouse,
        "sale inputs, glut-flush: an input read on offer nowhere stood in the house at the snapshot (the sim's fault)");
}

// The stop conditions read a price from this hour on
constexpr double STOP_FROM_HOURS = MarketStates::SHOCK_HOUR;

double MedianOf(std::vector<double> values)
{
    if (values.empty())
        return -1.0;
    std::sort(values.begin(), values.end());
    return values[(values.size() - 1) / 2];
}

std::string CopperOrDash(double value) { return value < 0.0 ? std::string("-") : MarketStates::Whole(value); }

// Economy EC59a (EC.26): buyers who want what a player can craft (AuctionMarketUses.h), and the order their gold goes
// in: healing and the other fight items, bags, path materials, gear, then buffs and coatings, then a crafter's inputs
struct UseFixtures
{
    std::shared_ptr<Recipes::RecipeIndex> index{std::make_shared<Recipes::RecipeIndex>()};
    std::vector<MarketStates::UseGood> uses;
    std::vector<Goods> goods;
    MarketStates::GlyphMarket glyphs;  // EC62a
};

UseFixtures LoadUseFixtures(std::string const& repo)
{
    UseFixtures fixtures;
    std::string error;
    std::string core;
    std::vector<AuctionRules::ItemInput> inputs;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *fixtures.index, error),
          "crafted use: the recipe index dump parses: " + error);
    Check(
        AuctionRules::ParseInputs(ReadFile(repo + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error),
        "crafted use: the reference inputs parse: " + error);
    AuctionRules::Table const table = AuctionRules::Build(inputs, *fixtures.index);
    std::unordered_map<std::uint32_t, AuctionRules::ItemInput> templates;
    for (AuctionRules::ItemInput const& input : table.inputs)
        templates.emplace(input.id, input);
    std::map<std::uint32_t, std::uint32_t> crafted;
    std::set<std::uint32_t> rows;
    for (CraftedUses::Good const& good : CraftedUses::Goods(CraftedUses::Rows(*fixtures.index, &table)))
    {
        crafted.emplace(good.item, good.copper);
        rows.insert(good.item);
    }
    for (Recipes::Recipe const& recipe : fixtures.index->Recipes())
        if (std::find(MarketStates::USE_ITEMS.begin(), MarketStates::USE_ITEMS.end(), recipe.product) !=
            MarketStates::USE_ITEMS.end())
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                rows.insert(reagent.item);
    for (std::uint32_t const item : rows)
        fixtures.goods.push_back(GoodsRow(templates, table, item));
    fixtures.glyphs.data = GlyphFixtures::Load(repo);
    std::set<std::uint32_t> glyphRows;
    for (GlyphFixtures::Spec const& spec : {MarketStates::GLYPH_MAIN, MarketStates::GLYPH_PVP})
        for (std::uint32_t const item : fixtures.glyphs.data.lists.at(spec))
            glyphRows.insert(item);
    for (Recipes::Recipe const& recipe : fixtures.index->Recipes())
        if (recipe.skill == MarketStates::INSCRIPTION && fixtures.glyphs.data.items.count(recipe.product) &&
            glyphRows.count(recipe.product))
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                glyphRows.insert(reagent.item);
    for (std::uint32_t const item : glyphRows)
        if (!rows.count(item))
            fixtures.glyphs.goods.push_back(GoodsRow(templates, table, item));
    std::istringstream dump(ReadFile(repo + "/tests/fixtures/item-use-dump.txt"));
    std::string line;
    while (std::getline(dump, line))
        if (std::optional<ItemUse::DumpRow> const row = ItemUse::ParseDumpLine(line))
            if (row->record.source == ItemUse::Source::ItemSpell && row->record.consumed)
                if (auto const good = crafted.find(row->record.itemEntry); good != crafted.end())
                {
                    AuctionRules::ItemInput const& item = templates[good->first];
                    fixtures.uses.push_back({row->record, good->second,
                                             item.vendorStocked ? item.buyPrice / std::max(item.buyCount, 1u) : 0,
                                             item.sellPrice, item.requiredLevel});
                }
    Check(fixtures.uses.size() > 200, "crafted use: the item-use dump has the crafted goods' records");
    return fixtures;
}

std::pair<std::uint64_t, std::uint64_t> SoldOf(Result const& result, std::uint32_t item)
{
    std::pair<std::uint64_t, std::uint64_t> sold;  // units, copper
    for (HourTally const& hour : result.hours)
        if (auto const units = hour.saleUnits.find(item); units != hour.saleUnits.end())
        {
            sold.first += units->second;
            sold.second += hour.saleCopper.at(item);
        }
    return sold;
}

std::uint64_t CraftedOf(Result const& result, std::uint32_t item)
{
    auto const found = result.items.find(item);
    return found == result.items.end() ? 0 : found->second.crafted;
}

bool AskedOf(Result const& result, std::uint32_t item)
{
    auto const found = result.items.find(item);
    return found != result.items.end() && !found->second.asked.empty();
}

void CheckCraftedUseRun(Result const& off, Result const& on, std::string const& what)
{
    using namespace MarketStates;
    CheckClean(off, what + ", rule off");
    CheckClean(on, what + ", rule on");
    std::uint64_t before = 0;
    for (std::uint32_t const item : USE_ITEMS)
        before += SoldOf(off, item).first + CraftedOf(off, item) + (AskedOf(off, item) ? 1 : 0);
    Check(!before, what + ", rule off: nobody asks for, makes or buys what only a player makes");
    std::uint64_t low = 0;
    std::uint64_t high = 0;
    for (std::uint32_t const item : {LOW_BATTLE_ELIXIR, LOW_GUARDIAN_ELIXIR, HIGH_GUARDIAN_ELIXIR})
    {
        Check(AskedOf(on, item) && CraftedOf(on, item) > 0,
              what + ", rule on: elixir " + std::to_string(item) + " is asked for and made");
        low += on.items.at(item).bandSales[LOW_BUYER_BAND];
        high += on.items.at(item).bandSales[HIGH_BUYER_BAND];
    }
    Check(low > 0 && high > 0, what + ", rule on: buyers of both level bands buy elixirs (" + std::to_string(low) +
                                   " and " + std::to_string(high) + " lots)");
    Check(SoldOf(on, LOOTED_POTION).first > 0, what + ", rule on: the looted potion sells");
    Check(!SoldOf(on, DEAR_FLASK).first && !CraftedOf(on, DEAR_FLASK) && !AskedOf(on, DEAR_FLASK),
          what + ", rule on: a flask dearer than its use is neither bought, asked for nor made");
    Check(!on.outOfOrder && !on.useOverWorth, what + ", rule on: funded in order, none above its worth");
}

// EC62a: the glyphs of a crafted-use market, and the slots of its buyers. A purchase is a lot, which may hold more
// units than the one wanted
struct GlyphRead
{
    std::uint32_t kinds{0};  // glyphs of the buyers' lists
    std::uint32_t asked{0};
    std::uint32_t made{0};
    std::uint32_t soldKinds{0};
    std::uint64_t sold{0};
    std::uint64_t low{0};  // lots to the buyers of the low band
    std::uint64_t high{0};
    std::uint64_t slots{0};
    std::uint64_t most{0};  // lots of one glyph to the buyers of one band, of whom each needs one
};

GlyphRead ReadGlyphs(UseFixtures const& fixtures, Result const& run)
{
    using namespace MarketStates;
    GlyphRead read;
    for (Goods const& goods : fixtures.glyphs.goods)
    {
        if (!fixtures.glyphs.data.items.count(goods.item))
            continue;
        std::uint64_t const sold = SoldOf(run, goods.item).first;
        ++read.kinds;
        read.asked += AskedOf(run, goods.item);
        read.made += CraftedOf(run, goods.item) > 0;
        read.soldKinds += sold > 0;
        read.sold += sold;
        if (auto const tally = run.items.find(goods.item); tally != run.items.end())
        {
            read.low += tally->second.bandSales[LOW_BUYER_BAND];
            read.high += tally->second.bandSales[HIGH_BUYER_BAND];
            read.most = std::max<std::uint64_t>(
                {read.most, tally->second.bandSales[LOW_BUYER_BAND], tally->second.bandSales[HIGH_BUYER_BAND]});
        }
    }
    // A slot is a unit: three at level 39, six in each of two groups at 80
    for (std::uint32_t const slots : {3u, 2u * static_cast<std::uint32_t>(GlyphRules::SLOT_COUNT)})
        read.slots += std::uint64_t(slots) * USE_BUYERS_EACH;
    return read;
}

void CheckGlyphRun(UseFixtures const& fixtures, Result const& off, Result const& on, std::string const& what)
{
    using MarketStates::USE_BUYERS_EACH;
    GlyphRead const before = ReadGlyphs(fixtures, off);
    GlyphRead const after = ReadGlyphs(fixtures, on);
    Check(!before.asked && !before.made && !before.sold, what + ", rule off: nobody asks for, makes or buys a glyph");
    Check(after.asked == after.kinds && after.made == after.kinds && after.soldKinds == after.kinds,
          what + ", rule on: every glyph of the lists is asked for, made and sold (" + std::to_string(after.asked) +
              ", " + std::to_string(after.made) + " and " + std::to_string(after.soldKinds) + " of " +
              std::to_string(after.kinds) + ")");
    Check(after.low + after.high <= after.slots,
          what + ", rule on: no more lots of glyphs bought than there are slots (" +
              std::to_string(after.low + after.high) + " of " + std::to_string(after.slots) + ")");
    Check(after.most <= USE_BUYERS_EACH, what + ", rule on: no buyer buys a glyph twice (at most " +
                                             std::to_string(after.most) + " lots of one to " +
                                             std::to_string(USE_BUYERS_EACH) + " buyers)");
    Check(after.low > 0 && after.high > 0, what + ", rule on: buyers of both level bands buy glyphs (" +
                                               std::to_string(after.low) + " and " + std::to_string(after.high) + ")");
}

void CheckFundingOrder(std::string const& repo)
{
    using namespace MarketStates;
    auto const sold = [](Result const& result)
    {
        return std::array<bool, 3>{SoldOf(result, ORDER_POTION).first > 0, SoldOf(result, GEAR_ITEM).first > 0,
                                   SoldOf(result, ORDER_ELIXIR).first > 0};
    };
    std::uint32_t right = 0;
    std::uint32_t wrong = 0;
    for (std::uint32_t seed = 1; seed <= 8; ++seed)
    {
        Result const rule = Sim(FundingMarket(seed)).Run();
        Result const broken = Sim(FundingMarket(seed), Fault::BuffsFirst).Run();
        CheckClean(rule, "funding order seed " + std::to_string(seed));
        right += sold(rule) == std::array<bool, 3>{true, true, false} && !rule.outOfOrder ? 1 : 0;
        wrong += sold(broken) == std::array<bool, 3>{true, false, true} ? 1 : 0;
    }
    Check(right == 8, "funding order (EC59a): a purse for two of three buys the potion and the gear, not the elixir (" +
                          std::to_string(right) + " of 8 seeds)");
    Check(wrong == 8,
          "funding order (EC59a): control, a buff funded with the potions takes the gear's gold (caught in " +
              std::to_string(wrong) + " of 8 seeds)");

    auto const index = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *index, error),
          "funding order: the recipe index dump parses: " + error);
    Result const rule = Sim(FundedCrafterMarket(index, 1)).Run();
    Result const broken = Sim(FundedCrafterMarket(index, 1), Fault::InputsFirst).Run();
    CheckClean(rule, "funding order, a crafter");
    Check(rule.inputPurchases > 0 && SoldOf(rule, ORDER_ELIXIR).first > 0 && !rule.outOfOrder,
          "funding order (EC59a): a crafter pays for its own elixirs before its products' inputs (" +
              std::to_string(rule.inputPurchases) + " inputs, " + std::to_string(SoldOf(rule, ORDER_ELIXIR).first) +
              " elixirs)");
    Check(broken.outOfOrder > 0, "funding order (EC59a): control, inputs bought first are caught (" +
                                     std::to_string(broken.outOfOrder) + " purchases)");
}

void CheckCraftedUse(std::string const& repo)
{
    using namespace MarketStates;
    UseFixtures const fixtures = LoadUseFixtures(repo);
    auto const run = [&fixtures](bool crafted, bool cheap, bool forgets = false)
    {
        return Sim(CraftedUseMarket(fixtures.uses, fixtures.goods, fixtures.index, LIVE_RATE, 1, crafted, cheap,
                                    {&fixtures.glyphs, forgets}))
            .Run();
    };
    Result const on = run(true, false);
    Result const off = run(false, false);
    CheckCraftedUseRun(off, on, "crafted use");
    CheckGlyphRun(fixtures, off, on, "crafted use");
    Check(Digest(on) == Digest(run(true, false)), "crafted use: the same seed gives the same run");
    Result const control = run(true, true, true);
    GlyphRead const forgets = ReadGlyphs(fixtures, control);
    Check(forgets.most > USE_BUYERS_EACH, "crafted use: control, buyers who forget their glyphs buy one twice (" +
                                              std::to_string(forgets.most) + " lots of one to " +
                                              std::to_string(USE_BUYERS_EACH) + " buyers)");
    std::uint64_t const cheap = SoldOf(control, DEAR_FLASK).first;
    Check(cheap > 0,
          "crafted use: control, the same flasks under their use are bought (" + std::to_string(cheap) + ")");
    CheckFundingOrder(repo);
}

// ---- economy EC53 (EC.21): every seller sees what buyers asked for and did not get (AuctionMarketShort.h) ----
MarketStates::ShortSources LoadShortSources(std::string const& repo)
{
    UseFixtures const fixtures = LoadUseFixtures(repo);
    auto const product = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    Check(Recipes::RecipeIndex::Parse(
              MarketStates::ProductDump(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt")), *product, error),
          "short goods: the dump with the product's recipe parses: " + error);
    return {fixtures.uses, fixtures.goods, fixtures.index, product};
}

// One good of one run, read for the print and the stop condition
struct GoodRead
{
    std::array<double, 4> path{-1, -1, -1, -1};  // the typical price at the end of day 1, 7, 14 and the last
    double late{0.0};                            // the last quarter's mean typical price; 0 none
    std::uint64_t sold{0};
    std::uint64_t listings{0};
    std::uint64_t raised{0};
    std::uint64_t vendored{0};
    double beside{0.0};   // percent of the last quarter's hours the asks count as open beside enough dearer units
    double without{0.0};  // buyers whose last word on the good is an ask, mean over the last quarter
};

GoodRead ReadGood(Result const& run, std::uint32_t item)
{
    GoodRead read;
    std::size_t const days = run.hours.size() / 24;
    std::array<std::size_t, 4> const at = {1, 7, 14, days};
    for (std::size_t i = 0; i < at.size(); ++i)
        if (at[i] && at[i] <= days)
            if (auto const price = run.hours[at[i] * 24 - 1].prices.find(item);
                price != run.hours[at[i] * 24 - 1].prices.end())
                read.path[i] = price->second.unitPrice;
    read.late = MarketStates::LatePrice(run, item);
    read.sold = SoldOf(run, item).first;
    if (auto const tally = run.items.find(item); tally != run.items.end())
    {
        read.listings = tally->second.listings;
        read.raised = tally->second.raised;
        read.vendored = tally->second.vendored;
    }
    std::size_t const from = MarketStates::LateFrom(run);
    for (std::size_t hour = from; hour < run.hours.size(); ++hour)
    {
        double const share = 1.0 / static_cast<double>(run.hours.size() - from);
        if (auto const asking = run.hours[hour].asking.find(item); asking != run.hours[hour].asking.end())
            read.without += static_cast<double>(asking->second) * share;
        read.beside += run.hours[hour].openBesideStock.count(item) ? 100.0 * share : 0.0;
    }
    return read;
}

// The stop condition's price (PLAN EC53) against the paired run: it ends over the rule off's and fewer units are sold,
// by however little
bool DearerWithFewerSales(GoodRead const& off, GoodRead const& on) { return on.late > off.late && on.sold < off.sold; }

void CheckShortGoods(std::string const& repo)
{
    using MarketStates::ShortKind;
    MarketStates::ShortSources const sources = LoadShortSources(repo);
    constexpr double HOURS = 240.0;  // the flood comes at 168
    auto const run = [&sources](ShortKind kind, bool on, Fault fault = Fault::None, std::uint32_t seed = 1)
    {
        return Sim(MarketStates::ShortGoodsMarket(kind, sources, LIVE_RATE, seed, on ? AskRule::On : AskRule::Off,
                                                  HOURS),
                   fault)
            .Run();
    };
    Result const on = run(ShortKind::ShortFlush, true);
    CheckClean(on, "short goods, short");
    std::uint64_t const raised = ReadGood(on, MarketStates::MATERIAL).raised;
    Check(raised > 0 && !on.raisedOverAsks, "short goods (EC53): the asks raise " + std::to_string(raised) +
                                                " of the material's listings, none over their median limit");
    std::uint64_t const top = run(ShortKind::ShortFlush, true, Fault::AsksTopLimit).raisedOverAsks;
    Check(top > 0, "short goods (EC53): control, sellers who follow the highest limit pass the median (caught in " +
                       std::to_string(top) + " listings)");

    std::uint64_t const unasked = Digest(run(ShortKind::Unasked, true));
    Check(unasked == Digest(run(ShortKind::Unasked, false)),
          "short goods (EC53): goods nobody asks for are priced and sold as before the rule");
    Check(Digest(on) != Digest(run(ShortKind::ShortFlush, false)),
          "short goods (EC53): control, goods asked for are not");
}

void ShortGoodsReport(std::string const& repo, std::uint32_t seedCount)
{
    using MarketStates::ShortKind;
    using MarketStates::Tenths;
    using MarketStates::Whole;
    MarketStates::ShortSources const sources = LoadShortSources(repo);
    static std::map<std::uint32_t, std::string> const names = {
        {MarketStates::MATERIAL, "material"},
        {MarketStates::USE_ITEM, "consumable"},
        {MarketStates::GEAR_ITEM, "gear"},
        {MarketStates::SALE_PRODUCT, "finished product"},
        {MarketStates::LOW_BATTLE_ELIXIR, "Elixir of Minor Accuracy"},
        {MarketStates::LOW_GUARDIAN_ELIXIR, "Elixir of Fortitude"},
        {MarketStates::HIGH_GUARDIAN_ELIXIR, "Elixir of Superior Defense"}};
    std::string path =
        "| market | good | rule | typical price at day 1 / 7 / 14 / end | units sold | listings (raised) | units to a "
        "vendor | buyers left without | asks open beside stock |\n|---|---|---|---|---|---|---|---|---|\n";
    std::string gold = "| market | rule | sellers' gold | buyers' gold | crafters' gold |\n|---|---|---|---|---|\n";
    std::string stops =
        "| market | good | seed by seed: late price off > on, units sold off > on | dearer with fewer "
        "units sold | day 7 to the end's trend: climbs without more sales |\n|---|---|---|---|---|\n";
    std::string verdicts;
    bool fired = false;
    for (MarketStates::ShortMarket const& market : MarketStates::ShortMarkets())
    {
        std::array<std::vector<Result>, 2> runs;
        for (std::uint32_t seed = 1; seed <= seedCount; ++seed)
            for (std::size_t arm = 0; arm < 2; ++arm)
            {
                Result run = Sim(MarketStates::ShortGoodsMarket(market.kind, sources, LIVE_RATE, seed,
                                                                arm ? AskRule::On : AskRule::Off))
                                 .Run();
                CheckClean(run, "short goods print, " + market.name + " seed " + std::to_string(seed));
                Check(!run.raisedOverAsks, "short goods print, " + market.name + " seed " + std::to_string(seed) +
                                               ": no raised ask over the asks' median limit");
                runs[arm].push_back(std::move(run));
            }
        for (std::uint32_t const item : market.goods)
        {
            std::array<std::vector<GoodRead>, 2> reads;
            for (std::size_t arm = 0; arm < 2; ++arm)
            {
                for (Result const& run : runs[arm])
                    reads[arm].push_back(ReadGood(run, item));
                auto const median = [&reads, arm](auto const& of)
                {
                    std::vector<double> values;
                    for (GoodRead const& read : reads[arm])
                        if (double const value = static_cast<double>(of(read)); value >= 0.0)
                            values.push_back(value);
                    return CopperOrDash(MedianOf(values));
                };
                path += "| " + market.name + " | " + names.at(item) + " | " + (arm ? "on" : "off") + " | ";
                for (std::size_t at = 0; at < 4; ++at)
                    path += (at ? " / " : "") + median([at](GoodRead const& read) { return read.path[at]; });
                path += " | " + median([](GoodRead const& read) { return read.sold; }) + " | " +
                        median([](GoodRead const& read) { return read.listings; }) + " (" +
                        median([](GoodRead const& read) { return read.raised; }) + ") | " +
                        median([](GoodRead const& read) { return read.vendored; }) + " | " +
                        median([](GoodRead const& read) { return read.without; }) + " | " +
                        median([](GoodRead const& read) { return read.beside; }) + " % |\n";
            }
            std::uint32_t climbs = 0;
            std::uint32_t trends = 0;
            std::uint32_t dearer = 0;
            std::uint32_t fewer = 0;
            std::uint64_t soldOff = 0;
            std::uint64_t soldOn = 0;
            std::string seeds;
            for (std::size_t seed = 0; seed < reads[0].size(); ++seed)
            {
                GoodRead const& off = reads[0][seed];
                GoodRead const& on = reads[1][seed];
                bool const climb = DearerWithFewerSales(off, on);
                climbs += climb ? 1 : 0;
                dearer += on.late > off.late ? 1 : 0;
                fewer += on.sold < off.sold ? 1 : 0;
                soldOff += off.sold;
                soldOn += on.sold;
                auto const from = static_cast<std::size_t>(STOP_FROM_HOURS);
                MarketStates::Trend const offTrend = MarketStates::TrendFrom(runs[0][seed], item, from);
                MarketStates::Trend const onTrend = MarketStates::TrendFrom(runs[1][seed], item, from);
                trends += onTrend.fitted && onTrend.perDay > MarketStates::DRIFT_LIMIT &&
                                  (!offTrend.fitted || onTrend.perDay - offTrend.perDay > MarketStates::DRIFT_LIMIT) &&
                                  MarketStates::SalesFrom(runs[1][seed], item, from) <=
                                      MarketStates::SalesFrom(runs[0][seed], item, from)
                              ? 1
                              : 0;
                seeds += (seed ? "; " : "") + Whole(off.late) + " > " + Whole(on.late) + ", " +
                         std::to_string(off.sold) + " > " + std::to_string(on.sold) + (climb ? " (!)" : "");
            }
            std::string const of = " of " + std::to_string(seedCount);
            stops += "| " + market.name + " | " + names.at(item) + " | " + seeds + " | " + std::to_string(climbs) + of +
                     " | " + std::to_string(trends) + of + " |\n";
            bool const finished = item == MarketStates::SALE_PRODUCT;
            bool const fires = climbs * 2 >= seedCount || trends * 2 >= seedCount || (finished && soldOn < soldOff);
            fired = fired || fires;
            verdicts += "- " + market.name + ", " + names.at(item) + ": dearer in " + std::to_string(dearer) + of +
                        " seeds, fewer units sold in " + std::to_string(fewer) + ", both in the same seed in " +
                        std::to_string(climbs) + "; units sold over all seeds " + std::to_string(soldOff) + " > " +
                        std::to_string(soldOn) + ": " + (fires ? "FIRES" : "does not fire") + ".\n";
        }
        for (std::size_t arm = 0; arm < 2; ++arm)
        {
            std::array<std::vector<double>, 3> change;
            for (Result const& run : runs[arm])
            {
                double buyers = static_cast<double>(run.bandGold[market.buyerBand]);
                if (market.kind == ShortKind::Elixirs)
                    buyers += static_cast<double>(run.bandGold[MarketStates::HIGH_BUYER_BAND]);
                change[0].push_back(static_cast<double>(run.bandGold[MarketStates::SELLER_BAND]));
                change[1].push_back(buyers);
                change[2].push_back(static_cast<double>(run.bandGold[MarketStates::RESALE_BAND]));
            }
            bool const crafters = market.kind == ShortKind::Path || market.kind == ShortKind::Elixirs;
            gold += "| " + market.name + " | " + (arm ? "on" : "off") + " | " + Whole(MedianOf(change[0])) + " | " +
                    Whole(MedianOf(change[1])) + " | " + (crafters ? Whole(MedianOf(change[2])) : "-") + " |\n";
        }
    }
    std::cout << "# EC53 print: every seller sees what buyers asked for and did not get\n\n"
              << "Produced by `tests/auction-market-selftest.cpp --preset short-goods` (AuctionMarketShort.h), seeds 1 "
              << "to " << seedCount << ", each market with the rule off and on. Prices are copper a unit; a table's "
              << "number is the median seed's.\n\n"
              << "- Off: a seller believes past sales; only a lot made for sale reads the asks, and only for a product "
              << "without a sale. On: while asks stand that no offer answers, every seller believes at least their "
              << "median limit.\n"
              << "- Sellers as on the server (its habits, clock and deposit). " << MarketStates::RUN_HOURS
              << " model hours, " << MarketStates::VISITS_PER_HOUR << " auction visits a bot hour.\n"
              << "- The invented goods (reference value / vendor's price / a buyer's worth, copper): material 400 / "
              << "100 / 600, consumable 100 / 25 / 150, gear 6000 / 1500 / 9000, finished product 1200 / 300 / 1800. "
              << "The material's sellers start at " << Tenths(MarketStates::SHORT_SELLER_REFERENCE * 100.0)
              << " % of its reference value, a little over the vendor's price.\n";
    for (MarketStates::ShortMarket const& market : MarketStates::ShortMarkets())
        std::cout << "- " << market.name << ": " << market.what << ".\n";
    std::cout
        << "\n## Prices, units, buyers left without\n\n"
        << "Buyers left without: the bots whose last word on the good is an ask left unbought, mean over the "
        << "last quarter. Asks open beside stock: the share of the last quarter's hours in which "
        << "the asks count as open though as many units as they want stand, each dearer than their median limit.\n\n"
        << path << "\n## Gold (copper, change over the run, income and spending outside included)\n\n"
        << gold << "\n## Stop condition (PLAN EC53): " << (fired ? "FIRED" : "NOT FIRED") << "\n\n"
        << "Against the paired run with the rule off: a market fires where in half its seeds the price ends higher and "
        << "fewer units are sold, by however little; also where the trend from day 7 climbs over "
        << MarketStates::DRIFT_LIMIT << " % a day and over the rule off's without more sales (EC47's reading); "
        << "the path material where its crafters sell fewer finished products over all seeds.\n\n"
        << verdicts << "\n"
        << stops;
}

// Economy 2 ED2a (EC.19): the chain green, dust, scroll, wearer (AuctionMarketEnchant.h)
MarketStates::ChainParts LoadChainParts(std::string const& repo)
{
    MarketStates::ChainParts parts;
    auto index = std::make_shared<Recipes::RecipeIndex>();
    std::string error;
    std::string core;
    std::vector<AuctionRules::ItemInput> inputs;
    Check(Recipes::RecipeIndex::Parse(ReadFile(repo + "/tests/fixtures/recipe-index-dump.txt"), *index, error),
          "enchant: the recipe index dump parses: " + error);
    Check(
        AuctionRules::ParseInputs(ReadFile(repo + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error),
        "enchant: the reference inputs parse: " + error);
    AuctionRules::Table const table = AuctionRules::Build(inputs, *index);
    std::unordered_map<std::uint32_t, AuctionRules::ItemInput> templates;
    for (AuctionRules::ItemInput const& input : table.inputs)
        templates.emplace(input.id, input);
    std::vector<std::uint32_t> items(MarketStates::CHAIN_MATERIALS.begin(), MarketStates::CHAIN_MATERIALS.end());
    items.push_back(MarketStates::WAND);
    for (Recipes::Recipe const& recipe : index->Recipes())
        if (recipe.spell == MarketStates::VELLUM_SPELL)
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                items.push_back(reagent.item);
    for (CraftedUses::Upgrade const& upgrade : CraftedUses::Upgrades(*index, &table))
        for (MarketStates::ScrollKind const& scroll : MarketStates::SCROLLS)
            if (upgrade.item == scroll.item)
            {
                parts.scrolls.push_back(upgrade);
                items.push_back(upgrade.item);
            }
    for (std::uint32_t const item : items)
        parts.goods.push_back(GoodsRow(templates, table, item));
    Check(parts.scrolls.size() == MarketStates::SCROLLS.size() && table.Find(MarketStates::DUST) &&
              table.Find(MarketStates::VELLUM) && index->DisenchantOf(MarketStates::GREEN_GROUP),
          "enchant: the scrolls, dust and vellum have reference values and the green a disenchant");
    parts.index = index;
    return parts;
}

// The skill casts of the levelling enchanters that made one of the market's scrolls
std::uint64_t ScrollsForSkill(Result const& run)
{
    std::uint64_t made = 0;
    for (MarketStates::ScrollKind const& scroll : MarketStates::SCROLLS)
        if (auto const found = run.skillCasts.find(scroll.item); found != run.skillCasts.end())
            made += found->second;
    return made;
}

std::uint64_t ScrollsOverTime(Result const& run)
{
    return static_cast<std::uint64_t>(std::count_if(run.scrollSales.begin(), run.scrollSales.end(),
                                                    [](ScrollSale const& sale) { return sale.price > sale.timePays; }));
}

// What an enchanter's path makes of the bracer enchant at skill 1 (LevellingEnchanter::OptionsNow, the server's
// CraftOptionAt): a skill point by the enchant on its own gear and by its scroll, value units. The dust is held, the
// vellum at 60 copper; the scroll is asked for by `askers` at `limit` and has a typical price of `typical`, 0 none,
// sold or only listed
struct PathChoice
{
    double gear{0.0};
    double scroll{0.0};
};

PathChoice ChoiceOf(MarketStates::ChainParts const& parts, std::uint32_t askers, std::uint32_t limit,
                    std::uint32_t typical = 0)
{
    using namespace MarketStates;
    AuctionIndex::Snapshot snapshot;
    auto const priced = [&snapshot](std::uint32_t item, std::uint32_t price)
    {
        AuctionIndex::ItemEntry& entry = snapshot.items[item];
        entry.typical.unitPrice = price;
        entry.typical.sample = 10;
        entry.typical.weight = 10.0;
        entry.record = {10.0, 24.0};
    };
    priced(DUST, 200);
    priced(VELLUM, 60);
    ScrollKind const& scroll = SCROLLS[0];
    if (typical)
        priced(scroll.item, typical);
    if (askers)
    {
        AuctionIndex::UnmetAsks& unmet = snapshot.items[scroll.item].unmet;
        unmet.asks = unmet.units = askers;
        unmet.topLimit = limit;
        unmet.limits.assign(askers, limit);
    }
    auto const enchanter = LevellerOf(parts, LEVELLERS[0], {}, {});
    std::map<std::uint32_t, std::uint32_t> const held = {{DUST, 20}};
    MarketSim::PathTurn turn;
    turn.own.reagents = &held;
    turn.own.stepsOf = [](std::uint32_t) { return 0u; };
    turn.money = 100000;
    turn.weight = {1.0f, 1.0f};
    enchanter->Begin(snapshot, turn);
    PathChoice choice;
    for (SkillPath::Option const& option : enchanter->OptionsNow(snapshot, held))
        if (option.id == scroll.spell)
            choice.gear = option.value;
        else if (option.id == Recipes::ScrollKey(scroll.spell))
            choice.scroll = option.value;
    return choice;
}

void CheckLevelling(MarketStates::ChainParts const& parts)
{
    auto const told = [](PathChoice const& one)
    { return std::to_string(one.gear) + " on its gear, " + std::to_string(one.scroll) + " as a scroll"; };
    PathChoice const fresh = ChoiceOf(parts, 0, 0);
    // a path without either option leaves its 0
    Check(fresh.scroll != 0.0 && fresh.gear != 0.0 && fresh.scroll < fresh.gear,
          "levelling: a scroll nobody sold or asked for counts as a first lot and costs less "
          "a point than the enchant on gear: " +
              told(fresh));
    PathChoice const worthless = ChoiceOf(parts, 0, 0, 1);
    Check(worthless.scroll > worthless.gear,
          "levelling: control, a scroll worth a copper does not: " + told(worthless));
    PathChoice const low = ChoiceOf(parts, 5, 300);
    PathChoice const high = ChoiceOf(parts, 5, 3000);
    Check(high.scroll < low.scroll && high.gear == low.gear,
          "levelling: higher asks make the unsold scroll cheaper a point: " + told(low) + "; " + told(high));
    PathChoice const priced = ChoiceOf(parts, 0, 0, 100);
    PathChoice const asked = ChoiceOf(parts, 5, 15000, 100);
    Check(priced.scroll != 0.0 && priced.scroll == asked.scroll && priced.scroll != worthless.scroll,
          "levelling: once the scroll has a typical price it counts, and the asks no more: " + told(priced) + "; " +
              told(asked));
}

// One seed over 240 hours, with the scrolls' inputs on offer: the greens and the seeded asks alone bring too few
// scrolls to judge a wearer by (EnchantReport shows which link stops)
void CheckEnchant(std::string const& repo)
{
    using namespace MarketStates;
    constexpr double HOURS = 240.0;
    constexpr double FAULT_HOURS = 48.0;  // a few greens broken down
    ChainParts const parts = LoadChainParts(repo);
    auto const run = [&parts](ChainRules const& rules)
    { return Sim(EnchantMarket(parts, rules, LIVE_RATE, 1, HOURS)).Run(); };
    Result on = run(CHAIN_SUPPLIED);
    CheckClean(on, "enchant");
    std::uint64_t made = 0;
    for (ScrollKind const& scroll : SCROLLS)
        made += on.items[scroll.item].crafted;
    Check(on.items[GREEN].disenchanted > 0 && SoldOf(on, DUST).first > 0 && made > 0 && on.scrollsWorn > 0,
          "enchant: the chain runs: " + std::to_string(on.items[GREEN].disenchanted) + " greens disenchanted, " +
              std::to_string(SoldOf(on, DUST).first) + " dust sold, " + std::to_string(made) + " scrolls made, " +
              std::to_string(on.scrollsWorn) + " put on");
    Check(!on.scrollSales.empty() && !on.scrollsOverBound && !on.equalReplaced,
          "enchant: no scroll over the larger of its time worth and its share of the purse (" +
              std::to_string(on.scrollsOverBound) + " of " + std::to_string(on.scrollSales.size()) +
              "), no equal or better enchant replaced (" + std::to_string(on.equalReplaced) + ")");
    Check(ScrollsOverTime(on) > 0,
          "enchant: scrolls sell for more than the time they save (" + std::to_string(ScrollsOverTime(on)) + ")");
    ChainRules noShare = CHAIN_SUPPLIED;
    noShare.share = false;
    Result const timeOnly = run(noShare);
    Check(!timeOnly.scrollSales.empty() && !ScrollsOverTime(timeOnly),
          "enchant: control, none does without the share (" + std::to_string(timeOnly.scrollSales.size()) + " sold)");

    Result chain = run(CHAIN_ON);
    CheckClean(chain, "enchant, nothing looted but greens");

    std::uint64_t const forSkill = ScrollsForSkill(chain);
    auto const onGear = chain.skillCasts.find(0);
    std::uint64_t listed = 0;
    for (ScrollKind const& scroll : SCROLLS)
        listed += chain.items[scroll.item].listings;
    Check(chain.skills.size() == LEVELLERS.size() && onGear != chain.skillCasts.end() && forSkill > 0 && listed > 0,
          "enchant: levelling enchanters climb by enchants on their gear and by scrolls (" + std::to_string(forSkill) +
              "), and list these (" + std::to_string(listed) + " listings)");
    CheckLevelling(parts);

    // The same on a shelf of dear and cheap scrolls, where each fault shows
    auto const shelf = [&parts](Fault fault) { return Sim(ScrollShelfMarket(parts, 1), fault).Run(); };
    Result const shown = shelf(Fault::None);
    CheckClean(shown, "enchant, shelf");
    Check(!shown.scrollsOverBound && !shown.equalReplaced && shown.weakerReplaced > 0,
          "enchant: a weaker enchant is replaced (" + std::to_string(shown.weakerReplaced) +
              "), no equal or better one (" + std::to_string(shown.equalReplaced) + "), none over the bound (" +
              std::to_string(shown.scrollsOverBound) + ")");
    std::uint64_t const unbounded = shelf(Fault::ShareIgnored).scrollsOverBound;
    Check(unbounded > 0, "enchant: control, a line without the share as its upper price passes it (" +
                             std::to_string(unbounded) + ")");
    std::uint64_t const forgotten = shelf(Fault::PresentIgnored).equalReplaced;
    Check(forgotten > 0, "enchant: control, a wearer that forgets its enchant replaces an equal or better one (" +
                             std::to_string(forgotten) + ")");
    Check(shelf(Fault::KeptIgnored).violations[Slot(Invariant::Kept)] > 0,
          "enchant: control, a purse that ignores the reserve is caught");
    Check(Sim(EnchantMarket(parts, CHAIN_SUPPLIED, LIVE_RATE, 1, FAULT_HOURS), Fault::PartDropped)
                  .Run()
                  .violations[Slot(Invariant::Items)] > 0,
          "enchant: control, a disenchant whose carried part is not counted is caught");
}

// The stop condition's reading of one seed (PLAN ED2b's definition): the typical price climbs from day 7 on, by itself
// and over the paired run's trend, while the third week sells no more units than the second
struct StopRead
{
    bool thin{false};  // under MIN_SALES sales or TREND_POINTS daily prices: no verdict
    double perDay{0.0};
    std::uint64_t second{0};  // units sold on days 8 to 14
    std::uint64_t third{0};   // and on days 15 to 21
    bool climbs{false};
};

StopRead StopOf(Result const& off, Result const& on, std::uint32_t item)
{
    auto const units = [&on, item](std::size_t from, std::size_t to)
    {
        std::uint64_t sold = 0;
        for (std::size_t hour = from; hour < std::min(to, on.hours.size()); ++hour)
            if (auto const found = on.hours[hour].saleUnits.find(item); found != on.hours[hour].saleUnits.end())
                sold += found->second;
        return sold;
    };
    auto const from = static_cast<std::size_t>(STOP_FROM_HOURS);
    MarketStates::Trend const offTrend = MarketStates::TrendFrom(off, item, from);
    MarketStates::Trend const onTrend = MarketStates::TrendFrom(on, item, from);
    StopRead read;
    read.thin = !onTrend.fitted || MarketStates::SalesFrom(on, item, from) < MarketStates::MIN_SALES;
    read.perDay = onTrend.perDay;
    read.second = units(from, 2 * from);
    read.third = units(2 * from, 3 * from);
    read.climbs = !read.thin && onTrend.perDay > MarketStates::DRIFT_LIMIT &&
                  (!offTrend.fitted || onTrend.perDay - offTrend.perDay > MarketStates::DRIFT_LIMIT) &&
                  read.third <= read.second;
    return read;
}

void EnchantReport(std::string const& repo, std::uint32_t seedCount)
{
    using namespace MarketStates;
    using MarketStates::Whole;
    static std::map<std::uint32_t, std::string> const names = {
        {GREEN, "green (Brown Linen Pants)"}, {DUST, "Strange Dust"},
        {ESSENCE, "Lesser Magic Essence"},    {VELLUM, "Armor Vellum"},
        {38679, "scroll: bracer health"},     {38771, "scroll: bracer stamina"},
        {38773, "scroll: chest health"}};
    ChainParts const parts = LoadChainParts(repo);
    struct ArmRow
    {
        std::string name;
        ChainRules rules;
    };
    std::vector<ArmRow> const arms = {{"off: the server today", CHAIN_OFF},
                                      {"on, without the share", {false, true, 1.0}},
                                      {"on: share 5 %", CHAIN_ON},
                                      {"half the share, 2.5 %", {true, true, 0.5}},
                                      {"double the share, 10 %", {true, true, 2.0}},
                                      {"5 %, vellum on offer", {true, true, 1.0, true}},
                                      {"inputs on offer, without the share", {false, true, 1.0, false, true}},
                                      {"inputs on offer, share 5 %", CHAIN_SUPPLIED},
                                      {"inputs on offer, 2.5 %", {true, true, 0.5, false, true}},
                                      {"inputs on offer, 10 %", {true, true, 2.0, false, true}}};
    constexpr std::size_t ON = 2;
    constexpr std::size_t VELLUM_ONLY = 5;
    constexpr std::size_t SUPPLIED = 7;
    constexpr std::array<std::size_t, 4> READ = {0, ON, VELLUM_ONLY, SUPPLIED};
    std::vector<std::vector<Result>> runs(arms.size());
    for (std::size_t arm = 0; arm < arms.size(); ++arm)
        for (std::uint32_t seed = 1; seed <= seedCount; ++seed)
        {
            runs[arm].push_back(Sim(EnchantMarket(parts, arms[arm].rules, LIVE_RATE, seed)).Run());
            CheckClean(runs[arm].back(), "enchant print, " + arms[arm].name + " seed " + std::to_string(seed));
            Check(!runs[arm].back().scrollsOverBound && !runs[arm].back().equalReplaced,
                  "enchant print, " + arms[arm].name + " seed " + std::to_string(seed) +
                      ": no scroll over its bound, no equal or better enchant replaced");
        }
    auto const median = [&runs](std::size_t arm, auto const& of)
    {
        std::vector<double> values;
        for (Result& run : runs[arm])
            if (double const value = static_cast<double>(of(run)); value >= 0.0)
                values.push_back(value);
        return CopperOrDash(MedianOf(values));
    };
    auto const signedMedian = [&runs](std::size_t arm, auto const& of)
    {
        std::vector<double> values;
        for (Result& run : runs[arm])
            values.push_back(of(run));
        return Whole(MedianOf(values));
    };
    auto const quantile = [](std::vector<double> values, double at)
    {
        if (values.empty())
            return std::string("-");
        std::sort(values.begin(), values.end());
        return Tenths(values[static_cast<std::size_t>(at * static_cast<double>(values.size() - 1))]);
    };

    std::cout
        << "## Scroll sales, all seeds together\n\n"
        << "| arm | scrolls sold a seed | put on | price paid, median | of the purse: median / 90 % / highest | "
        << "the share decided | the time worth decided | over the time worth |\n|---|---|---|---|---|---|---|---|\n";
    for (std::size_t arm = 0; arm < arms.size(); ++arm)
    {
        std::vector<double> parts100;
        std::vector<double> prices;
        std::uint64_t byShare = 0;
        std::uint64_t over = 0;
        for (Result const& run : runs[arm])
        {
            over += ScrollsOverTime(run);
            for (ScrollSale const& sale : run.scrollSales)
            {
                parts100.push_back(100.0 * static_cast<double>(sale.price) /
                                   static_cast<double>(std::max<std::uint64_t>(sale.spendable, 1)));
                prices.push_back(static_cast<double>(sale.price));
                byShare += sale.byShare ? 1 : 0;
            }
        }
        std::cout << "| " << arms[arm].name << " | "
                  << median(arm, [](Result const& run) { return run.scrollSales.size(); }) << " | "
                  << median(arm, [](Result const& run) { return run.scrollsWorn; }) << " | "
                  << CopperOrDash(MedianOf(prices)) << " | " << quantile(parts100, 0.5) << " % / "
                  << quantile(parts100, 0.9) << " % / " << quantile(parts100, 1.0) << " % | " << byShare << " | "
                  << parts100.size() - byShare << " | " << over << " |\n";
    }

    std::cout
        << "\n## The wearers who bought: inputs on offer, share 5 %, all seeds\n\n"
        << "| spendable at the visit (copper) | scrolls | price, median | time worth pays, median | share, median | "
        << "of the purse, highest |\n|---|---|---|---|---|---|\n";
    std::array<double, 6> const steps = {0.0, 50000.0, 500000.0, 1500000.0, 6000000.0, 1e18};
    std::array<std::string, 5> const words = {"under 50,000", "50,000 to 500,000", "500,000 to 1.5 million",
                                              "1.5 to 6 million", "over 6 million"};
    for (std::size_t step = 0; step + 1 < steps.size(); ++step)
    {
        std::vector<double> prices;
        std::vector<double> times;
        std::vector<double> shares;
        std::vector<double> purse;
        for (Result const& run : runs[SUPPLIED])
            for (ScrollSale const& sale : run.scrollSales)
                if (static_cast<double>(sale.spendable) >= steps[step] &&
                    static_cast<double>(sale.spendable) < steps[step + 1])
                {
                    prices.push_back(static_cast<double>(sale.price));
                    times.push_back(static_cast<double>(sale.timePays));
                    shares.push_back(sale.share);
                    purse.push_back(100.0 * static_cast<double>(sale.price) / static_cast<double>(sale.spendable));
                }
        std::cout << "| " << words[step] << " | " << prices.size() << " | " << CopperOrDash(MedianOf(prices)) << " | "
                  << CopperOrDash(MedianOf(times)) << " | " << CopperOrDash(MedianOf(shares)) << " | "
                  << quantile(purse, 1.0) << " % |\n";
    }

    std::cout
        << "\n## Prices and units, the median seed\n\n"
        << "| good (reference value) | rules | typical price at day 1 / 7 / 14 / 21 | come by or made | sold | to a "
        << "vendor | buyers left asking |\n|---|---|---|---|---|---|---|\n";
    for (Goods const& goods : parts.goods)
    {
        auto const name = names.find(goods.item);
        if (name == names.end())
            continue;
        for (std::size_t const arm : READ)
        {
            std::uint32_t const item = goods.item;
            std::cout << "| " << name->second << " (" << goods.reference << ") | " << arms[arm].name << " | ";
            for (std::size_t at = 0; at < 4; ++at)
                std::cout << (at ? " / " : "")
                          << median(arm, [item, at](Result const& run) { return ReadGood(run, item).path[at]; });
            std::cout << " | "
                      << median(arm, [item](Result& run) { return run.items[item].come + run.items[item].crafted; })
                      << " | " << median(arm, [item](Result const& run) { return ReadGood(run, item).sold; }) << " | "
                      << median(arm, [item](Result const& run) { return ReadGood(run, item).vendored; }) << " | "
                      << median(arm, [item](Result const& run) { return ReadGood(run, item).without; }) << " |\n";
        }
    }
    for (std::size_t const arm : READ)
        std::cout << "\nGreens, " << arms[arm].name << ": "
                  << median(arm, [](Result& run) { return run.items[GREEN].disenchanted; }) << " disenchanted, "
                  << median(arm, [](Result& run) { return run.items[GREEN].vendored; }) << " to a vendor, "
                  << median(
                         arm, [](Result& run)
                         { return run.items[GREEN].come - run.items[GREEN].disenchanted - run.items[GREEN].vendored; })
                  << " still held or listed.\n";

    std::cout
        << "\n## The enchanters' path, the median seed\n\n"
        << "| rules | casts for skill on own gear / wands / scrolls | scrolls made for sale | scrolls listed | own "
        << "greens broken down / bought | skill at the end, lowest / median / highest |\n|---|---|---|---|---|---|\n";
    for (std::size_t arm = 0; arm < arms.size(); ++arm)
    {
        auto const cast = [](Result& run, std::uint32_t item)
        {
            auto const found = run.skillCasts.find(item);
            return found == run.skillCasts.end() ? std::uint64_t{0} : found->second;
        };
        auto const scrolls = [](Result& run, auto const& of)
        {
            std::uint64_t sum = 0;
            for (ScrollKind const& scroll : SCROLLS)
                sum += of(run.items[scroll.item]);
            return sum;
        };
        auto const skill = [](Result& run, std::size_t part)
        {
            std::sort(run.skills.begin(), run.skills.end());
            return run.skills[part * (run.skills.size() - 1) / 2];
        };
        std::cout << "| " << arms[arm].name << " | " << median(arm, [&](Result& run) { return cast(run, 0); }) << " / "
                  << median(arm, [&](Result& run) { return cast(run, WAND); }) << " / "
                  << median(arm, [](Result& run) { return ScrollsForSkill(run); }) << " | "
                  << median(arm,
                            [&](Result& run)
                            {
                                return scrolls(run, [](ItemTally const& item) { return item.crafted; }) -
                                       ScrollsForSkill(run);
                            })
                  << " | "
                  << median(arm, [&](Result& run)
                            { return scrolls(run, [](ItemTally const& item) { return item.listings; }); })
                  << " | " << median(arm, [](Result& run) { return run.items[GREEN].disenchanted; }) << " / "
                  << median(arm, [](Result& run) { return run.items[GREEN].sales; }) << " | "
                  << median(arm, [&](Result& run) { return skill(run, 0); }) << " / "
                  << median(arm, [&](Result& run) { return skill(run, 1); }) << " / "
                  << median(arm, [&](Result& run) { return skill(run, 2); }) << " |\n";
    }

    std::cout << "\n## Gold (copper a bot, change over the run, the median seed)\n\n"
              << "| rules | sellers | rich wearers | poor wearers | enchanters | scribes |\n"
              << "|---|---|---|---|---|---|\n";
    for (std::size_t arm = 0; arm < arms.size(); ++arm)
    {
        std::cout << "| " << arms[arm].name;
        for (std::uint32_t group = CHAIN_SELLERS; group <= CHAIN_SCRIBES; ++group)
            std::cout << " | "
                      << signedMedian(arm,
                                      [group](Result& run)
                                      {
                                          GroupGold const& gold = run.groupGold[group];
                                          return (static_cast<double>(gold.end) - static_cast<double>(gold.start)) /
                                                 static_cast<double>(std::max(gold.bots, 1u));
                                      });
        std::cout << " |\n";
    }

    constexpr std::array<std::size_t, 3> DECIDED = {ON, VELLUM_ONLY, SUPPLIED};
    std::cout << "\n## The enchanters' input decisions, all seeds (one a visit and product)\n\n| arm | product";
    for (char const* const word : SaleInputs::REASON_WORDS)
        std::cout << " | " << word;
    std::cout << " |\n|---|---|---|---|---|---|---|---|---|\n";
    for (std::size_t const arm : DECIDED)
        for (std::uint32_t const item : {SCROLLS[0].item, SCROLLS[1].item, SCROLLS[2].item})
        {
            std::cout << "| " << arms[arm].name << " | " << names.at(item);
            for (std::size_t reason = 0; reason < SaleInputs::REASON_COUNT; ++reason)
            {
                std::uint64_t count = 0;
                for (Result& run : runs[arm])
                    count += run.items[item].inputReasons[reason];
                std::cout << " | " << count;
            }
            std::cout << " |\n";
        }
    for (std::size_t const arm : DECIDED)
    {
        std::cout << "\nOn offer nowhere, times, " << arms[arm].name << ":";
        for (std::uint32_t const item : {DUST, ESSENCE, VELLUM})
        {
            std::uint64_t count = 0;
            for (Result& run : runs[arm])
                count += run.items[item].unoffered;
            std::cout << (item == DUST ? " " : ", ") << names.at(item) << " " << count;
        }
        std::cout << ".\n";
    }

    bool fired = false;
    std::uint32_t thinOnes = 0;
    std::string rows;
    std::string const of = " of " + std::to_string(seedCount);
    for (std::size_t const arm : DECIDED)
    {
        for (std::uint32_t const item : CHAIN_MATERIALS)
        {
            std::uint32_t climbs = 0;
            std::uint32_t thin = 0;
            std::vector<double> trends;
            std::vector<double> second;
            std::vector<double> third;
            for (std::size_t seed = 0; seed < runs[arm].size(); ++seed)
            {
                StopRead const read = StopOf(runs[0][seed], runs[arm][seed], item);
                climbs += read.climbs ? 1 : 0;
                thin += read.thin ? 1 : 0;
                if (!read.thin)
                    trends.push_back(read.perDay);
                second.push_back(static_cast<double>(read.second));
                third.push_back(static_cast<double>(read.third));
            }
            bool const fires = climbs * 2 >= seedCount;
            fired = fired || (fires && arm == ON);
            thinOnes += arm == ON && thin * 2 >= seedCount ? 1 : 0;
            rows += "| " + arms[arm].name + " | " + names.at(item) + " | " + std::to_string(climbs) + of + " | " +
                    (trends.empty() ? "-" : Tenths(MedianOf(trends), true)) + " | " + Whole(MedianOf(second)) + " > " +
                    Whole(MedianOf(third)) + " | " +
                    (fires                   ? "FIRES"
                     : thin * 2 >= seedCount ? "thin"
                                             : "does not fire") +
                    " |\n";
        }
        std::uint32_t loses = 0;
        for (Result& run : runs[arm])
            loses += run.groupGold[CHAIN_ENCHANTERS].end < run.groupGold[CHAIN_ENCHANTERS].start ? 1 : 0;
        bool const fires = loses * 2 >= seedCount;
        fired = fired || (fires && arm == ON);
        rows += "| " + arms[arm].name + " | the enchanters' gold falls | " + std::to_string(loses) + of +
                " | - | - | " + (fires ? "FIRES" : "does not fire") + " |\n";
    }
    std::cout
        << "\n## Stop condition (EC48a, read as PLAN ED2b defines it): " << (fired ? "FIRED" : "NOT FIRED")
        << "\n\nThe verdict is the 5 % share's; the other rows are for comparison. " << thinOnes << " of its "
        << CHAIN_MATERIALS.size() << " materials traded too little to judge (thin).\n\n"
        << "| arm | what | seeds in which it holds | trend from day 7, % a day | units sold, week 2 > week 3 | |\n"
        << "|---|---|---|---|---|---|\n"
        << rows;
}

// ---- economy 2 ED2b (EC.20): every price rule in one market (AuctionMarketJoint.h) ----
MarketStates::JointSources LoadJointSources(std::string const& repo)
{
    UseFixtures const fixtures = LoadUseFixtures(repo);
    MarketStates::JointSources sources;
    sources.chain = LoadChainParts(repo);
    sources.uses = fixtures.uses;
    sources.useGoods = fixtures.goods;
    sources.glyphs = fixtures.glyphs;
    std::string error;
    std::string core;
    std::vector<AuctionRules::ItemInput> inputs;
    AuctionRules::ParseInputs(ReadFile(repo + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error);
    AuctionRules::Table const table = AuctionRules::Build(inputs, *sources.chain.index);
    std::unordered_map<std::uint32_t, AuctionRules::ItemInput> templates;
    for (AuctionRules::ItemInput const& input : table.inputs)
        templates.emplace(input.id, input);
    std::vector<std::uint32_t> items(MarketStates::RICH_GEAR.begin(), MarketStates::RICH_GEAR.end());
    items.insert(items.end(), {MarketStates::LINEN_BAG, MarketStates::BOLT, MarketStates::THREAD});
    for (std::uint32_t const item : items)
    {
        sources.pieceGoods.push_back(GoodsRow(templates, table, item));
        Check(sources.pieceGoods.back().sellPrice > 0, "joint: item " + std::to_string(item) + " is known");
    }
    for (CraftedUses::Piece const& piece : CraftedUses::Pieces(*sources.chain.index, &table))
        if (piece.item == MarketStates::LINEN_BAG || piece.item == MarketStates::LINEN_PANTS)
            sources.pieces.push_back(piece);
    Check(sources.pieces.size() == 2, "joint: a player can make the bag and the trousers");
    return sources;
}

struct JointArm
{
    std::string name;
    MarketStates::JointRules rules;
    Fault fault{Fault::None};
};

// The switches by their words, for --rules: "all" or a list, "no-" before a word takes it out
MarketStates::JointRules RulesFrom(std::string const& list)
{
    using MarketStates::JointRules;
    static std::vector<std::pair<std::string, bool JointRules::*>> const words = {
        {"inputs", &JointRules::inputs},
        {"last-listing", &JointRules::lastListing},
        {"asked-pieces", &JointRules::askedPieces},
        {"uses", &JointRules::uses},
        {"scroll-worth", &JointRules::scrollWorth},
        {"rate-ceiling", &JointRules::rateCeiling},
        {"vellum", &JointRules::vellum}};
    JointRules rules = MarketStates::JOINT_OFF;
    std::stringstream in(list);
    for (std::string word; std::getline(in, word, ',');)
    {
        bool const takes = word.rfind("no-", 0) != 0;
        if (!takes)
            word = word.substr(3);
        auto const found =
            std::find_if(words.begin(), words.end(), [&word](auto const& row) { return row.first == word; });
        if (word == "all")
            rules = MarketStates::JOINT_ON;
        else if (word == "asks-on")
            rules.asks = AskRule::On;
        else if (word == "asks-stepped")
            rules.asks = AskRule::Stepped;
        else if (word == "asks-empty-shelf")
            rules.asks = AskRule::EmptyShelf;
        else if (found != words.end())
            rules.*(found->second) = takes;
        else
            Check(false, "--rules: unknown rule " + word);
    }
    return rules;
}

// What buyers and makers of one item had over a run (ED.2's question)
struct AskRead
{
    double paidEach{-1.0};  // copper a unit of the units sold from day 7 on; -1 none
    std::uint64_t sold{0};
    std::uint64_t vendored{0};
    double waited{-1.0};    // hours a want waited after it first found nothing it would pay; -1 none waited
    double unserved{-1.0};  // percent of these wants still open at the end
};

AskRead AskReadOf(Result const& run, std::uint32_t item)
{
    AskRead read;
    std::uint64_t units = 0;
    std::uint64_t copper = 0;
    for (std::size_t hour = 0; hour < run.hours.size(); ++hour)
        if (auto const found = run.hours[hour].saleUnits.find(item); found != run.hours[hour].saleUnits.end())
        {
            read.sold += found->second;
            if (hour < static_cast<std::size_t>(STOP_FROM_HOURS))
                continue;
            units += found->second;
            copper += run.hours[hour].saleCopper.at(item);
        }
    if (units)
        read.paidEach = static_cast<double>(copper) / static_cast<double>(units);
    if (auto const found = run.items.find(item); found != run.items.end())
    {
        read.vendored = found->second.vendored;
        if (found->second.waits)
        {
            read.waited = found->second.waited / static_cast<double>(found->second.waits);
            read.unserved =
                100.0 * static_cast<double>(found->second.unserved) / static_cast<double>(found->second.waits);
        }
    }
    return read;
}

template <typename Of>
double MedianSeed(std::vector<Result> const& runs, Of const& of)
{
    std::vector<double> values;
    for (Result const& run : runs)
        values.push_back(static_cast<double>(of(run)));
    std::sort(values.begin(), values.end());
    return values.empty() ? 0.0 : values[(values.size() - 1) / 2];
}

double GoldEach(Result const& run, std::uint32_t group)
{
    GroupGold const& gold = run.groupGold.at(group);
    return (static_cast<double>(gold.end) - static_cast<double>(gold.start)) / std::max(gold.bots, 1u);
}

std::string AskCells(std::vector<Result> const& runs, std::uint32_t item)
{
    auto const median = [&runs, item](auto AskRead::* field)
    { return MedianSeed(runs, [item, field](Result const& run) { return AskReadOf(run, item).*field; }); };
    double const unserved = median(&AskRead::unserved);
    double const waited = median(&AskRead::waited);
    return CopperOrDash(median(&AskRead::paidEach)) + " | " + MarketStates::Whole(median(&AskRead::sold)) + " | " +
           MarketStates::Whole(median(&AskRead::vendored)) + " | " +
           (waited < 0.0 ? std::string("-") : MarketStates::Whole(waited)) + " | " +
           (unserved < 0.0 ? std::string("-") : MarketStates::Whole(unserved) + " %");
}

constexpr std::array<std::pair<std::uint32_t, std::string_view>, 12> JOINT_GROUPS = {
    {{MarketStates::CHAIN_SELLERS, "looters of greens"},
     {MarketStates::JOINT_LOOTERS, "looters of cloth and potions"},
     {MarketStates::CHAIN_ENCHANTERS, "enchanters"},
     {MarketStates::JOINT_TAILORS, "tailors"},
     {MarketStates::CHAIN_SCRIBES, "vellum scribes"},
     {MarketStates::JOINT_MAKERS, "alchemists, glyph scribes"},
     {MarketStates::JOINT_BEGINNERS, "level 8"},
     {MarketStates::CHAIN_RICH, "level 25, rich"},
     {MarketStates::CHAIN_POOR, "level 25, poor"},
     {MarketStates::JOINT_USERS, "elixir and glyph buyers"},
     {MarketStates::JOINT_NEWCOMERS, "level 41"},
     {MarketStates::JOINT_SETTLED, "level 44"}}};
// The kinds of crafter that pay for their inputs, whose loss of gold fires the stop condition
constexpr std::array<std::uint32_t, 2> PAYING_CRAFTERS = {MarketStates::CHAIN_ENCHANTERS, MarketStates::JOINT_TAILORS};
constexpr std::array<std::uint32_t, 12> JUDGED_GOODS = {
    MarketStates::GREEN,        MarketStates::DUST,         MarketStates::ESSENCE,      MarketStates::VELLUM,
    MarketStates::BOLT,         MarketStates::THREAD,       MarketStates::RICH_GEAR[0], MarketStates::RICH_GEAR[1],
    MarketStates::RICH_GEAR[2], MarketStates::RICH_GEAR[3], MarketStates::RICH_GEAR[4], MarketStates::RICH_GEAR[5]};
constexpr std::array<std::uint32_t, 7> FINISHED_GOODS = {
    MarketStates::LINEN_BAG,           MarketStates::LOW_BATTLE_ELIXIR,
    MarketStates::LOW_GUARDIAN_ELIXIR, MarketStates::HIGH_GUARDIAN_ELIXIR,
    MarketStates::SCROLLS[0].item,     MarketStates::SCROLLS[1].item,
    MarketStates::SCROLLS[2].item};

std::string JointName(std::uint32_t item)
{
    static std::map<std::uint32_t, std::string> const names = {
        {MarketStates::GREEN, "green trousers"},
        {MarketStates::DUST, "Strange Dust"},
        {MarketStates::ESSENCE, "Lesser Magic Essence"},
        {MarketStates::VELLUM, "Armor Vellum"},
        {MarketStates::BOLT, "Bolt of Linen Cloth"},
        {MarketStates::THREAD, "Coarse Thread"},
        {MarketStates::RICH_GEAR[0], "level 40 shoulders"},
        {MarketStates::RICH_GEAR[1], "level 41 chest"},
        {MarketStates::RICH_GEAR[2], "level 41 belt"},
        {MarketStates::RICH_GEAR[3], "level 40 leggings"},
        {MarketStates::RICH_GEAR[4], "level 41 bracers"},
        {MarketStates::RICH_GEAR[5], "level 40 sword"},
        {MarketStates::LINEN_BAG, "Linen Bag"},
        {MarketStates::LOW_BATTLE_ELIXIR, "Elixir of Minor Accuracy"},
        {MarketStates::LOW_GUARDIAN_ELIXIR, "Elixir of Fortitude"},
        {MarketStates::HIGH_GUARDIAN_ELIXIR, "Elixir of Superior Defense"},
        {MarketStates::SCROLLS[0].item, "scroll: bracer health"},
        {MarketStates::SCROLLS[1].item, "scroll: bracer stamina"},
        {MarketStates::SCROLLS[2].item, "scroll: chest health"}};
    return names.at(item);
}

// One good of an arm against the runs with every rule off (StopOf per seed)
struct StopRow
{
    std::uint32_t climbs{0};
    std::uint32_t thin{0};
    double perDay{0.0};
    bool fitted{false};
    double second{0.0};
    double third{0.0};
    std::string word;
};

StopRow StopRowOf(std::vector<Result> const& off, std::vector<Result> const& on, std::uint32_t item)
{
    StopRow row;
    std::vector<double> trends;
    std::vector<double> second;
    std::vector<double> third;
    for (std::size_t seed = 0; seed < on.size(); ++seed)
    {
        StopRead const read = StopOf(off[seed], on[seed], item);
        row.climbs += read.climbs ? 1 : 0;
        row.thin += read.thin ? 1 : 0;
        if (!read.thin)
            trends.push_back(read.perDay);
        second.push_back(static_cast<double>(read.second));
        third.push_back(static_cast<double>(read.third));
    }
    row.fitted = !trends.empty();
    if (row.fitted)
    {
        std::sort(trends.begin(), trends.end());
        row.perDay = trends[(trends.size() - 1) / 2];
    }
    row.second = MedianOf(second);
    row.third = MedianOf(third);
    row.word = row.climbs * 2 >= on.size() ? "FIRES" : row.thin * 2 >= on.size() ? "thin" : "does not fire";
    return row;
}

std::uint32_t SeedsLosing(std::vector<Result> const& runs, std::uint32_t group)
{
    return static_cast<std::uint32_t>(
        std::count_if(runs.begin(), runs.end(), [group](Result const& run) { return GoldEach(run, group) < 0.0; }));
}

void CheckJointRun(Result const& run, std::string const& what)
{
    CheckClean(run, what);
    Check(
        !run.scrollsOverBound && !run.equalReplaced && !run.outOfOrder && !run.raisedOverAsks &&
            !run.inputsWithoutAsks && !run.inputsOverShare,
        what +
            ": no scroll over its bound, no equal enchant replaced, funded in order, no input without asks or past the "
            "share");
}

void JointReport(std::string const& repo, std::uint32_t seedCount, std::string const& only)
{
    using namespace MarketStates;
    using MarketStates::Whole;
    JointSources const sources = LoadJointSources(repo);
    std::vector<JointArm> arms = {{"all off", JOINT_OFF}};
    auto const add = [&arms](std::string const& name, std::string const& rules)
    { arms.push_back({name, RulesFrom(rules)}); };
    if (!only.empty())
        add(only, only);
    else
    {
        add("all on", "all");
        add("inputs alone", "inputs");
        add("last listing alone", "last-listing");
        add("asked bags and gear alone", "asked-pieces");
        add("elixirs and glyphs alone", "uses");
        add("scroll worth alone", "scroll-worth");
        add("rate ceiling alone", "rate-ceiling");
        add("all on but the rate ceiling", "all,no-rate-ceiling");
        add("all on but inputs", "all,no-inputs");
        add("all on but last listing", "all,no-last-listing");
        add("all on but asked bags and gear", "all,no-asked-pieces");
        add("all on but elixirs and glyphs", "all,no-uses");
        add("all on but scroll worth", "all,no-scroll-worth");
        add("all on, vellum scarce", "all,no-vellum");
        add("all on, asks as built", "all,asks-on");
        add("all on, asks (b) stepped", "all,asks-stepped");
        add("all on, asks (c) empty shelf", "all,asks-empty-shelf");
        for (double const standFor : {1.0, 10.0})
        {
            add("all on, a rich bot's sale counts " + Whole(standFor) + (standFor > 1.0 ? " times" : " time"), "all");
            arms.back().rules.salesStandFor = standFor;
        }
        add("control: all on, every seller asks a fifth more", "all");
        arms.back().fault = Fault::AsksOverBelief;
    }
    constexpr std::size_t OFF = 0;
    constexpr std::size_t ON = 1;
    constexpr std::size_t RATE_ALONE = 7;
    constexpr std::size_t NO_RATE = 8;
    constexpr std::size_t NO_SCROLL_WORTH = 13;
    constexpr std::size_t SCARCE = 14;
    constexpr std::size_t FIRST_ASKS = 15;
    constexpr std::size_t COUNTS_ONCE = 18;
    constexpr std::size_t COUNTS_TEN = 19;
    constexpr std::size_t CONTROL = 20;
    std::vector<std::vector<Result>> runs(arms.size());
    for (std::size_t arm = 0; arm < arms.size(); ++arm)
        for (std::uint32_t seed = 1; seed <= seedCount; ++seed)
        {
            runs[arm].push_back(Sim(JointMarket(arms[arm].rules, sources, LIVE_RATE, seed), arms[arm].fault).Run());
            CheckJointRun(runs[arm].back(), "joint print, " + arms[arm].name + " seed " + std::to_string(seed));
        }

    std::string const of = " of " + std::to_string(seedCount);
    std::string verdict;
    std::vector<bool> fires(arms.size(), false);
    for (std::size_t arm = 1; arm < arms.size(); ++arm)
    {
        std::string fired;
        std::string thin;
        std::string near;
        for (std::uint32_t const item : JUDGED_GOODS)
        {
            StopRow const row = StopRowOf(runs[OFF], runs[arm], item);
            std::string const words = JointName(item) + " (" + std::to_string(row.climbs) + of + ", " +
                                      Tenths(row.perDay, true) + " % a day)";
            std::string& list = row.word == "FIRES" ? fired : row.word == "thin" ? thin : near;
            if (row.word != "does not fire" || row.climbs)
                list += (list.empty() ? "" : "; ") + (row.word == "thin" ? JointName(item) : words);
        }
        std::string gold;
        for (std::uint32_t const group : PAYING_CRAFTERS)
        {
            std::uint32_t const loses = SeedsLosing(runs[arm], group);
            std::string const name = group == CHAIN_ENCHANTERS ? "enchanters" : "tailors";
            gold += (gold.empty() ? "" : ", ") + name + " " + std::to_string(loses) + of;
            if (loses * 2 >= seedCount)
                fired += (fired.empty() ? "" : "; ") + name + " lose gold";
        }
        fires[arm] = !fired.empty();
        bool const same = std::equal(runs[arm].begin(), runs[arm].end(), runs[OFF].begin(),
                                     [](Result const& a, Result const& b) { return Digest(a) == Digest(b); });
        verdict += "| " + arms[arm].name + " | " +
                   (same            ? "no effect alone, the same runs"
                    : fired.empty() ? "does not fire"
                                    : "FIRES: " + fired) +
                   " | " + (near.empty() ? "-" : near) + " | " + (thin.empty() ? "-" : thin) + " | " + gold + " |\n";
    }
    if (only.empty())
        Check(fires[CONTROL], "joint print: the stop condition fires on prices that do run away (the control)");
    std::cout
        << "# Every price rule in one market (PLAN ED2b): the tables\n\n"
        << "Seeds 1 to " << seedCount << ", " << RUN_HOURS << " model hours, copper; a number is the median seed's.\n\n"
        << "## Stop condition (PLAN ED2b), all on: " << (fires[ON] ? "FIRED" : "NOT FIRED") << "\n\n"
        << "| arm | verdict | climbed in some seeds, not enough to fire | too few sales to judge | seeds in which "
           "crafters lose gold |\n|---|---|---|---|---|\n"
        << verdict;

    auto const priceAt = [](std::size_t day, std::uint32_t item)
    {
        return [day, item](Result const& run) -> double
        {
            if (run.hours.size() < day * 24)
                return -1.0;
            auto const& prices = run.hours[day * 24 - 1].prices;
            auto const found = prices.find(item);
            return found == prices.end() ? -1.0 : static_cast<double>(found->second.unitPrice);
        };
    };
    std::vector<std::size_t> const shown = only.empty()
                                               ? std::vector<std::size_t>{OFF, ON, NO_RATE, NO_SCROLL_WORTH, SCARCE}
                                               : std::vector<std::size_t>{OFF, ON};
    std::cout
        << "\n## Prices and units\n\n| good | rules | typical price at day 1 / 7 / 14 / 21 | sold | to a vendor | "
           "units sold, week 2 > week 3 | trend, % a day | stop condition |\n|---|---|---|---|---|---|---|---|\n";
    std::vector<std::uint32_t> goods(JUDGED_GOODS.begin(), JUDGED_GOODS.end());
    goods.insert(goods.end(), FINISHED_GOODS.begin(), FINISHED_GOODS.end());
    for (std::uint32_t const item : goods)
        for (std::size_t const arm : shown)
        {
            StopRow const row = StopRowOf(runs[OFF], runs[arm], item);
            bool const judged = std::find(JUDGED_GOODS.begin(), JUDGED_GOODS.end(), item) != JUDGED_GOODS.end();
            std::cout << "| " << JointName(item) << " | " << arms[arm].name << " | ";
            for (std::size_t const day : {1, 7, 14, 21})
                std::cout << (day == 1 ? "" : " / ") << CopperOrDash(MedianSeed(runs[arm], priceAt(day, item)));
            std::cout << " | "
                      << Whole(MedianSeed(runs[arm], [item](Result const& run) { return AskReadOf(run, item).sold; }))
                      << " | "
                      << Whole(
                             MedianSeed(runs[arm], [item](Result const& run) { return AskReadOf(run, item).vendored; }))
                      << " | " << Whole(row.second) << " > " << Whole(row.third) << " | "
                      << (row.fitted ? Tenths(row.perDay, true) : std::string("-")) << " | "
                      << (arm == OFF ? std::string("-")
                                     : (judged ? "" : "not judged, ") + row.word + " (" + std::to_string(row.climbs) +
                                           of + ")")
                      << " |\n";
        }

    std::cout << "\n## Gold, change over the run, copper a bot (outside income and spending cancel)\n\n| rules";
    for (auto const& [group, name] : JOINT_GROUPS)
        std::cout << " | " << name;
    std::cout << " |\n|---";
    for (std::size_t at = 0; at < JOINT_GROUPS.size(); ++at)
        std::cout << "|---";
    std::cout << "|\n";
    for (std::size_t arm = 0; arm < arms.size(); ++arm)
    {
        std::cout << "| " << arms[arm].name;
        for (auto const& [group, name] : JOINT_GROUPS)
            std::cout << " | "
                      << Whole(MedianSeed(runs[arm],
                                          [group = group](Result const& run) { return GoldEach(run, group); }));
        std::cout << " |\n";
    }
    std::cout << "\nThe unsold goods and inputs of the enchanters / tailors at the end cost them, a bot:";
    for (std::size_t const arm : shown)
    {
        std::cout << (arm == OFF ? " " : "; ") << arms[arm].name;
        for (std::uint32_t const group : PAYING_CRAFTERS)
            std::cout << (group == PAYING_CRAFTERS[0] ? " " : " / ")
                      << Whole(MedianSeed(runs[arm],
                                          [group](Result const& run)
                                          {
                                              return static_cast<double>(run.groupGold.at(group).stockCost) /
                                                     std::max(run.groupGold.at(group).bots, 1u);
                                          }));
    }
    std::cout << ".\n";
    if (!only.empty())
        return;

    std::cout << "\n## The rate (ED1): what a minute is worth to the group's median bot, copper\n\n"
              << "| group | rules | day 1 / 7 / 14 / 21 | income a minute | of it sales |\n|---|---|---|---|---|\n";
    for (auto const& [group, name] : JOINT_GROUPS)
        for (std::size_t const arm : {OFF, RATE_ALONE, NO_RATE, ON})
        {
            std::cout << "| " << name << " | " << arms[arm].name << " | ";
            for (std::size_t const day : {1, 7, 14, 21})
                std::cout << (day == 1 ? "" : " / ")
                          << Whole(MedianSeed(runs[arm], [day, group = group](Result const& run)
                                              { return run.dayRates.at(day - 1).at(group); }));
            std::cout << " | "
                      << Whole(MedianSeed(runs[arm],
                                          [group = group](Result const& run)
                                          {
                                              GroupGold const& gold = run.groupGold.at(group);
                                              return static_cast<double>(gold.earned) / std::max(gold.bots, 1u) /
                                                     (static_cast<double>(run.hours.size()) * 60.0);
                                          }))
                      << " | "
                      << Whole(MedianSeed(runs[arm],
                                          [group = group](Result const& run)
                                          {
                                              GroupGold const& gold = run.groupGold.at(group);
                                              return 100.0 * static_cast<double>(gold.sales) /
                                                     static_cast<double>(std::max<std::uint64_t>(gold.earned, 1));
                                          }))
                      << " % |\n";
        }

    std::cout << "\n## Gear a level 41 and a level 44 bot buys over the run\n\n"
              << "| bots | rules | pieces a bot | copper a piece |\n|---|---|---|---|\n";
    // the rich bots are the market's last, in RICH_BOTS' order
    auto const gearOf = [](Result const& run, std::size_t from, std::size_t to)
    {
        std::size_t bots = 0;
        for (auto const& [group, gold] : run.groupGold)
            bots += gold.bots;
        std::pair<double, double> sum;
        for (std::size_t at = from; at < to; ++at)
            if (auto const found = run.piecesOf.find(static_cast<std::uint32_t>(bots - RICH_BOTS.size() + at));
                found != run.piecesOf.end())
            {
                sum.first += static_cast<double>(found->second.first);
                sum.second += static_cast<double>(found->second.second);
            }
        return std::pair{sum.first / static_cast<double>(to - from), sum.second / std::max(sum.first, 1.0)};
    };
    constexpr std::size_t NEW = 5;  // of RICH_BOTS, those of level 41
    for (auto const& [name, from, to] : {std::tuple<std::string_view, std::size_t, std::size_t>{"level 41", 0, NEW},
                                         {"the poorest of level 41", 0, 1},
                                         {"level 44", NEW, RICH_BOTS.size()}})
        for (std::size_t const arm : {NO_RATE, ON, COUNTS_ONCE, COUNTS_TEN})
            std::cout << "| " << name << " | " << arms[arm].name << " | "
                      << Whole(MedianSeed(runs[arm], [&, from = from, to = to](Result const& run)
                                          { return gearOf(run, from, to).first; }))
                      << " | "
                      << Whole(MedianSeed(runs[arm], [&, from = from, to = to](Result const& run)
                                          { return gearOf(run, from, to).second; }))
                      << " |\n";

    // Twice the time: whether the scrolls' climb ends, and whether ED2c's worth makes it
    constexpr std::size_t WEEKS = 6;
    std::cout << "\n## Scrolls over " << WEEKS << " weeks\n\n"
              << "| good | rules | typical price at the end of week 1 to " << WEEKS << " | units sold in each week |\n"
              << "|---|---|---|---|\n";
    std::array<std::vector<Result>, 2> longRuns;
    std::array<std::size_t, 2> const longArms = {ON, NO_SCROLL_WORTH};
    for (std::size_t at = 0; at < longArms.size(); ++at)
        for (std::uint32_t seed = 1; seed <= seedCount; ++seed)
        {
            longRuns[at].push_back(
                Sim(JointMarket(arms[longArms[at]].rules, sources, LIVE_RATE, seed, WEEKS * 168.0)).Run());
            CheckJointRun(longRuns[at].back(), "joint print, " + arms[longArms[at]].name + ", " +
                                                   std::to_string(WEEKS) + " weeks, seed " + std::to_string(seed));
        }
    for (std::uint32_t const item : {SCROLLS[0].item, SCROLLS[1].item, SCROLLS[2].item, DUST, VELLUM})
        for (std::size_t at = 0; at < longArms.size(); ++at)
        {
            std::string prices;
            std::string units;
            for (std::size_t week = 0; week < WEEKS; ++week)
            {
                std::string const cut = week ? " / " : "";
                prices += cut + CopperOrDash(MedianSeed(longRuns[at], priceAt((week + 1) * 7, item)));
                units += cut + Whole(MedianSeed(longRuns[at],
                                                [week, item](Result const& run)
                                                {
                                                    std::uint64_t sold = 0;
                                                    for (std::size_t hour = week * 168; hour < (week + 1) * 168; ++hour)
                                                        if (auto const found = run.hours[hour].saleUnits.find(item);
                                                            found != run.hours[hour].saleUnits.end())
                                                            sold += found->second;
                                                    return sold;
                                                }));
            }
            std::cout << "| " << JointName(item) << " | " << arms[longArms[at]].name << " | " << prices << " | "
                      << units << " |\n";
        }

    std::cout
        << "\n## ED.2's rule, on top of all on\n\n"
        << "Paid: copper a unit from day 7 on. Waits: the hours a want is open after it first found nothing it would "
           "pay, the open ones counted to the end. Unserved: such wants still open at the end.\n\n"
        << "| good | asks | paid a unit | units to buyers | units to a vendor | hours a want waits | unserved |\n"
        << "|---|---|---|---|---|---|---|\n";
    constexpr std::array<std::string_view, 4> POSITIONS = {"off", "as built", "(b) stepped", "(c) empty shelf"};
    auto const armOf = [](std::size_t position) { return position ? FIRST_ASKS + position - 1 : ON; };
    for (std::uint32_t const item : goods)
        for (std::size_t position = 0; position < POSITIONS.size(); ++position)
            std::cout << "| " << JointName(item) << " | " << POSITIONS[position] << " | "
                      << AskCells(runs[armOf(position)], item) << " |\n";

    // The markets EC53's rule was asked about (AuctionMarketShort.h), where one invented material is short or ample
    ShortSources const shorts = LoadShortSources(repo);
    std::string prices;
    std::string gold;
    for (ShortMarket const& market : ShortMarkets())
    {
        if (market.kind == ShortKind::Unasked || market.kind == ShortKind::Elixirs)
            continue;
        for (std::size_t position = 0; position < POSITIONS.size(); ++position)
        {
            std::vector<Result> of4;
            for (std::uint32_t seed = 1; seed <= seedCount; ++seed)
            {
                of4.push_back(
                    Sim(ShortGoodsMarket(market.kind, shorts, LIVE_RATE, seed, static_cast<AskRule>(position))).Run());
                CheckClean(of4.back(), "joint print, " + market.name + " seed " + std::to_string(seed));
            }
            std::string const head = "| " + market.name + " | " + std::string(POSITIONS[position]) + " | ";
            prices += head + AskCells(of4, MATERIAL) + " |\n";
            auto const change = [&of4](std::uint8_t band)
            { return Whole(MedianSeed(of4, [band](Result const& run) { return run.bandGold[band]; })); };
            gold += head + change(SELLER_BAND) + " | " + (market.kind == ShortKind::Path ? change(RESALE_BAND) : "-") +
                    " |\n";
        }
    }
    std::cout
        << "\n## ED.2's rule where an invented material is short (reference value 400 copper, vendor 100, a "
           "buyer's worth 600)\n\n"
        << "| market | asks | paid a unit | units to buyers | units to a vendor | hours a want waits | unserved |\n"
        << "|---|---|---|---|---|---|---|\n"
        << prices << "\n| market | asks | sellers' gold | crafters' gold |\n|---|---|---|---|\n"
        << gold;
}

// A run whose item stands at `start` copper and moves `perDay` percent a day, with `sales` one-unit sales a day in the
// second week and `sales` + `more` in the third
Result PricedRun(std::uint32_t item, double start, double perDay, std::uint64_t sales, std::uint64_t more)
{
    Result run;
    run.hours.resize(504);
    for (std::size_t hour = 0; hour < run.hours.size(); ++hour)
    {
        double const days = static_cast<double>(hour) / 24.0;
        run.hours[hour].prices[item] = {
            static_cast<std::uint32_t>(std::llround(start * std::pow(1.0 + perDay / 100.0, days))),
            AuctionIndex::PriceBasis::None};
        if (hour % 24 == 0)
        {
            std::uint64_t const day = sales + (days >= 14.0 ? more : 0);
            run.hours[hour].sales[item] = day;
            run.hours[hour].saleUnits[item] = day;
        }
    }
    return run;
}

void CheckJoint(std::string const& repo)
{
    using namespace MarketStates;
    using MarketStates::Whole;
    constexpr std::uint32_t ITEM = DUST;
    Result const level = PricedRun(ITEM, 1000.0, 0.0, 5, 0);
    Check(StopOf(level, PricedRun(ITEM, 1000.0, 2.0, 5, 0), ITEM).climbs,
          "joint: the stop reading fires on 2 % a day with level sales");
    Check(!StopOf(level, PricedRun(ITEM, 1000.0, 2.0, 5, 3), ITEM).climbs,
          "joint: it does not while sales grow with the price");
    Check(!StopOf(level, level, ITEM).climbs, "joint: it does not on a level price");
    Check(!StopOf(PricedRun(ITEM, 1000.0, 2.0, 5, 0), PricedRun(ITEM, 1000.0, 2.0, 5, 0), ITEM).climbs,
          "joint: it does not where the price climbs as much without the rules");
    StopRead const few = StopOf(level, PricedRun(ITEM, 1000.0, 2.0, 1, 0), ITEM);
    Check(few.thin && !few.climbs, "joint: too few sales are thin, no verdict");

    // ED.2's positions: what a seller with three unsold listings reads of asks at 480 copper
    AuctionConfig const config;
    AuctionRules::AskInput unsold;
    unsold.expiredSteps = 3;
    unsold.itemRecord.sales = 50;
    unsold.itemRecord.hours = 500.0;
    auto const each = [&config, &unsold](AskRule rule, bool shelf)
    { return Sim::AskedEachBy(rule, 480, shelf, unsold, config); };
    Check(!each(AskRule::Off, false) && each(AskRule::On, true) == 480,
          "joint: off reads no asks, as built their full price");
    Check(each(AskRule::Stepped, true) < 480 && each(AskRule::Stepped, true) > 0,
          "joint: (b) three unsold listings lower it (" + std::to_string(each(AskRule::Stepped, true)) + ")");
    Check(!each(AskRule::EmptyShelf, true) && each(AskRule::EmptyShelf, false) == 480,
          "joint: (c) a standing lot takes the asks out of the price, an empty shelf keeps them");
    JointSources const sources = LoadJointSources(repo);
    ShortSources const shorts = LoadShortSources(repo);
    std::set<std::uint64_t> digests;
    for (AskRule const rule : {AskRule::Off, AskRule::On, AskRule::Stepped, AskRule::EmptyShelf})
        digests.insert(Digest(Sim(ShortGoodsMarket(ShortKind::ShortFlush, shorts, LIVE_RATE, 1, rule, 120.0)).Run()));
    Check(digests.size() == 4,
          "joint: each position of ED.2 moves a short market (" + std::to_string(digests.size()) + " different runs)");

    constexpr double HOURS = 240.0;
    auto const run = [&sources](JointRules const& rules)
    { return Sim(JointMarket(rules, sources, LIVE_RATE, 1, HOURS)).Run(); };
    Result const off = run(JOINT_OFF);
    Result const on = run(JOINT_ON);
    CheckJointRun(off, "joint, all off");
    CheckJointRun(on, "joint, all on");
    double const today = off.dayRates.back().at(JOINT_SETTLED);
    double const raised = on.dayRates.back().at(JOINT_SETTLED);
    Check(today <= 500.0 && raised > 500.0,
          "joint: a rich bot's minute passes today's ceiling of 500 only with ED1 on (" + Whole(today) + " > " +
              Whole(raised) + ")");
    GroupGold const& rich = on.groupGold.at(JOINT_SETTLED);
    double const share = 100.0 * static_cast<double>(rich.sales) / static_cast<double>(rich.earned);
    Check(share > 25.0, "joint: the loop is closed, " + Whole(share) + " % of the rich bots' income is sales");
    Check(AskedOf(on, LINEN_BAG) && CraftedOf(on, LINEN_BAG) > 0 && SoldOf(on, LINEN_BAG).first > 0,
          "joint: a bag nobody listed is asked for, made and bought");
    Check(!AskedOf(off, LINEN_BAG) && !CraftedOf(off, LINEN_BAG),
          "joint: control, nobody asks for or makes one without");
    for (bool JointRules::* one : {&JointRules::inputs, &JointRules::lastListing, &JointRules::askedPieces,
                                   &JointRules::uses, &JointRules::scrollWorth, &JointRules::rateCeiling})
    {
        JointRules rules = JOINT_ON;
        rules.*one = false;
        Check(Digest(run(rules)) != Digest(on), "joint: with one rule taken out the market moves");
    }

    // The stop condition can fire in this market: where every seller asks a fifth over its belief, prices run away
    Result const calm = Sim(JointMarket(JOINT_OFF, sources, LIVE_RATE, 1)).Run();
    Result const planted = Sim(JointMarket(JOINT_ON, sources, LIVE_RATE, 1), Fault::AsksOverBelief).Run();
    auto const climbing = std::count_if(RICH_GEAR.begin(), RICH_GEAR.end(),
                                        [&](std::uint32_t item) { return StopOf(calm, planted, item).climbs; });
    Check(climbing >= 3, "joint: control, a planted runaway fires the stop reading (" + std::to_string(climbing) +
                             " of 6 pieces of gear)");
}

void RunPreset(std::string const& repo, std::string const& name, double hours, std::uint32_t seed, bool print,
               MarketStates::Overrides const& overrides = {}, std::int64_t traceHour = -1)
{
    auto const preset =
        std::find_if(PRESETS.begin(), PRESETS.end(), [&name](Preset const& row) { return row.name == name; });
    auto const state = std::find_if(MarketStates::STATE_PRESETS.begin(), MarketStates::STATE_PRESETS.end(),
                                    [&name](MarketStates::StatePreset const& row) { return row.name == name; });
    bool const known = preset != PRESETS.end();
    Check(known || state != MarketStates::STATE_PRESETS.end(), "the preset " + name + " exists");
    if (!known && state == MarketStates::STATE_PRESETS.end())
        return;
    if (known && overrides.Any())
        Check(false, "--rate, --visits, --buyers and the flags of its terms apply to the invented markets only");
    auto const setup = std::chrono::steady_clock::now();
    Built built;
    if (known)
        built = preset->make(repo, seed);
    else
    {
        MarketStates::Params params = MarketStates::Applied(state->params, overrides);
        if (hours > 0.0)
            params.hours = hours;
        built.market = MarketStates::StateMarket(params, seed);
        built.after = [params](MarketSim::Market const&, Result const& result, bool shown)
        {
            if (shown)
                MarketStates::PrintState(std::cout, params, result);
        };
    }
    std::string_view const presetName = known ? preset->name : state->name;
    MarketSim::Market& market = built.market;
    if (hours > 0.0)
        market.hours = hours;
    if (traceHour >= 0)
    {
        market.traceHour = traceHour;
        market.trace = [](std::string const& line) { std::cout << line << '\n'; };
    }
    auto const start = std::chrono::steady_clock::now();
    Result const result = Sim(market).Run();
    double const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    double const setupMs = std::chrono::duration<double, std::milli>(start - setup).count();
    CheckClean(result, "preset " + name);
    if (print)
        Print(std::cout, presetName, market, result, ms);
    else
        std::cout << "preset " << name << ": " << market.bots.size() << " bots, " << result.visits << " visits, "
                  << result.Total().posts + result.Total().relists << " listings, " << result.Total().sales
                  << " sales, setup " << static_cast<long>(setupMs) << " ms, run " << static_cast<long>(ms)
                  << " ms, digest " << Digest(result) << '\n';
    if (built.after)
        built.after(market, result, print);
}
}  // namespace

int main(int argc, char** argv)
{
    std::string repo = ".";
    std::string preset;
    double hours = 0.0;
    std::uint32_t seed = 1;
    bool print = false;
    std::int64_t traceHour = -1;
    std::uint32_t seedCount = static_cast<std::uint32_t>(MarketStates::SEEDS.size());
    bool imperfection = false;
    std::string rules;  // --preset joint: one arm of these switches against all off
    MarketStates::Overrides overrides;
    for (int index = 1; index < argc; ++index)
    {
        std::string const arg = argv[index];
        bool const valued = index + 1 < argc;
        if (arg == "--preset" && valued)
            preset = argv[++index];
        else if (arg == "--hours" && valued)
            hours = std::stod(argv[++index]);
        else if (arg == "--seed" && valued)
            seed = static_cast<std::uint32_t>(std::stoul(argv[++index]));
        else if (arg == "--trace-hour" && valued)
            traceHour = std::stoll(argv[++index]);
        else if (arg == "--print")
            print = true;
        else if (arg == "--rate" && valued)
            overrides.clockRate = std::stod(argv[++index]);
        else if (arg == "--visits" && valued)
            overrides.visitsPerHour = std::stod(argv[++index]);
        else if (arg == "--buyers" && valued)
        {
            std::uint32_t buyers = 0;
            std::stringstream words(argv[++index]);
            for (std::string word; std::getline(words, word, ',');)
            {
                auto const bit = std::find_if(MarketStates::BUYER_BITS.begin(), MarketStates::BUYER_BITS.end(),
                                              [&word](auto const& row) { return row.first == word; });
                if (bit != MarketStates::BUYER_BITS.end())
                    buyers |= bit->second;
                else if (word != "none")
                    Check(false, "unknown buyer " + word);
            }
            overrides.buyers = buyers;
        }
        else if (arg == "--running" && valued)
        {
            // running hours of a 12, 24 and 48 h listing, e.g. 2,4,8
            std::array<std::uint32_t, 3> seconds{};
            std::stringstream words(argv[++index]);
            std::size_t at = 0;
            for (std::string word; std::getline(words, word, ',') && at < seconds.size(); ++at)
                seconds[at] = static_cast<std::uint32_t>(std::llround(std::stod(word) * 3600.0));
            Check(at == seconds.size(), "--running takes three running hours");
            overrides.runningSeconds = seconds;
        }
        else if (arg == "--flippers" && valued)
            overrides.flippers = static_cast<std::uint32_t>(std::stoul(argv[++index]));
        else if (arg == "--anchor" && valued)
            overrides.demandAnchor = std::stod(argv[++index]);
        else if (arg == "--seller-reference" && valued)
            overrides.sellerReference = std::stod(argv[++index]);
        else if (arg == "--seeds" && valued)
        {
            seedCount = static_cast<std::uint32_t>(std::stoul(argv[++index]));
            Check(seedCount > 0, "--seeds takes one seed or more");
            seedCount = std::max<std::uint32_t>(seedCount, 1);
        }
        else if (arg == "--deposit" && valued)
            overrides.depositRate = std::stod(argv[++index]);
        else if (arg == "--rules" && valued)
            rules = argv[++index];
        else if (arg == "--imperfection")
            imperfection = true;
        else if (index == 1 && arg.rfind("--", 0) != 0)
            repo = arg;
        else
            Check(false, "unknown argument " + arg);
    }
    auto const start = std::chrono::steady_clock::now();
    if (preset.empty())
    {
        CheckHand();
        Search();
        Controls();
        CheckRace();
        RunPreset(repo, "night", 0.0, 1, false);
        RunPreset(repo, "cold-start", COLD_CHECK_HOURS, 1, false);
        CheckProposal();
        CheckWayBack();
        CheckSellerStock();
        CheckBuyer();
        CheckFlipper();
        CheckShortClock();
        CheckSellerBuilder();
        PropertyControls();
        ModelControls();
        CheckCrafter(repo);
        CheckAskedCrafter(repo);
        CheckSaleInputRule();
        CheckSaleInputs(repo);
        CheckCraftedUse(repo);
        CheckShortGoods(repo);
        CheckEnchant(repo);
        CheckJoint(repo);
    }
    else if (preset == "joint")
    {
        JointReport(repo, seedCount, rules);
        std::cout << "\n## Checks\n\n";
        CheckJoint(repo);
    }
    else if (preset == "enchant")
    {
        EnchantReport(repo, seedCount);
        std::cout << "\n## Checks\n\n";
        CheckEnchant(repo);
    }
    else if (preset == "short-goods")
    {
        ShortGoodsReport(repo, seedCount);
        std::cout << "\n## Checks\n\n";
        CheckShortGoods(repo);
    }
    else if (preset == "queue")
    {
        PropertyControls();
        ModelControls();
        RulesReport(overrides, seedCount, imperfection);
    }
    else if (preset == "asked-crafter")
        CheckAskedCrafter(repo);
    else if (preset == "made-up")
        MadeUpReport(overrides, seedCount);
    else
        RunPreset(repo, preset, hours, seed, print, overrides, traceHour);
    double const ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "time: " << static_cast<long>(ms) << " ms\n";
    std::cout << "auction-market: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
