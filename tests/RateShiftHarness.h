/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RATESHIFTHARNESS_H
#define _PLAYERBOT_RATESHIFTHARNESS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "AuctionBuyList.h"
#include "ErrandHarness.h"
#include "GearWorthRules.h"
#include "GoalModel.h"
#include "ItemSpendRules.h"

// Economy EC3 (EC.2, EC.7): the earning rate e has one reader, CurrentRates. The checks prove its bounds, that an
// empty income record reads the band's value bit for bit, that the record weighs recent hours more and that no
// ceiling falls as e rises, each with a negative control that must fail; Print writes which decisions shift between the
// rates bots read before and after ED1. Shared by tests/rate-shift-selftest.cpp. Player-free
namespace WorldTravel
{
namespace RateShift
{
using ErrandHarness::Add;
using ErrandHarness::Check;

constexpr uint64_t DEFAULT_SEED = 20261219;
constexpr uint32_t SAMPLES = 20000;
constexpr uint32_t START_MS = 4294000000u;  // an hour from here wraps the millisecond clock
constexpr std::size_t SETTING_COUNT = 3;
constexpr std::array<uint32_t, LEVEL_BAND_COUNT> BAND_LEVELS = {10, 30, 50, 65, 75};
constexpr std::array<char const*, LEVEL_BAND_COUNT> BAND_WORDS = {"1-19", "20-39", "40-59", "60-69", "70-80"};
constexpr uint64_t RESERVE_PER_LEVEL_SQUARED = 15;  // GoalModelHarness ReserveAt
constexpr uint32_t BAG_SLOTS = 16;
constexpr std::array<uint32_t, 2> BAG_FREE = {0, 4};
constexpr std::array<uint32_t, 3> MATERIAL_COPPER = {5, 120, 900};
constexpr uint32_t MATERIAL_ITEM = 2589;
constexpr float UPGRADE_SCORE = 110.0f;
constexpr float WORN_SCORE = 100.0f;
constexpr float SUMMED_SCORE = 1000.0f;
constexpr float POTION_DEATH_SHARE = 0.1f;  // a potion that removes a tenth of a death and saves a minute
constexpr float POTION_MINUTES = 1.0f;
constexpr std::array<float, 3> LOST_COPPER_PER_HOUR = {0.0f, 500.0f, 2000.0f};  // d; nights: 110,901 destroyed rows
constexpr std::array<uint32_t, 4> GRID_LEVELS = {10, 25, 45, 75};
constexpr std::array<uint32_t, 3> GRID_FREE = {0, 2, 5};
constexpr std::array<uint32_t, 4> GRID_SELLABLE = {0, 1, 4, 12};
constexpr std::array<float, 4> GRID_YARDS = {50.0f, 400.0f, 1500.0f, 5000.0f};
constexpr std::array<float, 4> STOP_YARDS = {50.0f, 400.0f, 1500.0f, 4000.0f};  // all within the errand walk limit
constexpr std::array<float, 3> FIXED_WORTHS = {JOIN_WORTH, 500.0f, ErrandHarness::BANK_WORTH};
constexpr std::array<float, 7> JOIN_YARDS = {10.0f, 25.0f, 50.0f, 100.0f, 200.0f, 400.0f, 800.0f};
constexpr double SHARE_SLACK = 1e-6;  // a ceiling over the need share may lose a copper to the share's last bit

struct Setting
{
    char const* name;
    char const* source;
    std::array<uint32_t, LEVEL_BAND_COUNT> earn;
};

constexpr std::array<Setting, SETTING_COUNT> SETTINGS = {{
    {"S0", "w7's median rate before ED1 (60-80: no bot there, the band's value)", {88, 264, 500, 500, 1000}},
    {"S1", "the median after ED1: 40-59 follows its income", {88, 264, 2200, 1500, 1500}},
    {"S2", "the 90th percentile after ED1, w7's income at the rate's share of it", {170, 740, 5600, 1500, 1500}},
}};
// The bounds before ED1, for the print and the control
constexpr uint32_t OLD_CEILING_PERCENT = 200;
constexpr std::array<uint32_t, LEVEL_BAND_COUNT> OLD_BAND_EARN = {80, 260, 250, 500, 1000};

enum class Purse : uint8_t
{
    Empty,
    Reserve,
    Flush
};
constexpr std::array<Purse, 3> PURSES = {Purse::Empty, Purse::Reserve, Purse::Flush};
constexpr std::array<char const*, 3> PURSE_WORDS = {"empty", "reserve", "flush"};

inline uint64_t ReserveOf(uint32_t level) { return static_cast<uint64_t>(level) * level * RESERVE_PER_LEVEL_SQUARED; }

inline uint64_t MoneyOf(Purse purse, uint64_t reserve)
{
    if (purse == Purse::Empty)
        return 0;
    if (purse == Purse::Reserve)
        return reserve;
    return static_cast<uint64_t>(static_cast<double>(reserve) * Planner::Goals::FLUSH_RATIO);
}

inline SlotBand BandAt(Setting const& setting, uint32_t band)
{
    SlotBand copy = DEFAULT_SLOT_BANDS[band];
    copy.EarnCopperPerMinute = setting.earn[band];
    return copy;
}

// One closed hour at `earn` copper a minute as AddIncome records it: the copper as the clock starts, the hour's end
// closing the window (over the clock's wrap)
inline SlotMeasure RecordOf(SlotBand const& band, float earn)
{
    SlotMeasure measure;
    AddIncome(measure, band, START_MS, static_cast<uint32_t>(earn * MINUTES_PER_HOUR));
    AddIncome(measure, band, START_MS + MS_PER_HOUR, 0);
    return measure;
}

// The rates a bot of the setting reads: its record at the setting's e, the band's r and t, and d once it measured
inline SlotRates RatesAt(Setting const& setting, uint32_t band, float lostCopperPerHour)
{
    SlotBand const copy = BandAt(setting, band);
    SlotMeasure measure = RecordOf(copy, static_cast<float>(setting.earn[band]));
    if (lostCopperPerHour > 0.0f)
    {
        measure.HasOwn = true;
        measure.LootSlotsPerHour = static_cast<float>(copy.LootSlotsPerHour);
        measure.LostCopperPerHour = lostCopperPerHour;
    }
    return CurrentRates(measure, copy);
}

inline Planner::Goals::Need NeedAt(uint32_t level, uint64_t money, uint64_t reserve, float earn)
{
    Planner::Snapshot bot;
    bot.level = static_cast<uint8_t>(level);
    bot.money = static_cast<uint32_t>(std::min<uint64_t>(money, std::numeric_limits<uint32_t>::max()));
    return Planner::Goals::NeedFor(bot, Planner::Goals::Weights{}, reserve, earn);
}

inline AuctionRules::CopperWeight WeightOf(Planner::Goals::Need const& need) { return {need.exchange, need.factor}; }

// A material whose other way is gathering, priced at S0 by `copper` (minutes = copper / today's e): the path counts
// the minutes at the band's XP minute and turns them into copper at the neutral exchange
inline uint32_t GatheredCopper(uint32_t copper, uint32_t band, Planner::Goals::Need const& need)
{
    double const minutes = static_cast<double>(copper) / SETTINGS[0].earn[band];
    double const value = minutes * Planner::Goals::BAND_XP_PER_MINUTE[band] / need.exchange;
    return static_cast<uint32_t>(std::lround(value));
}

// The material's path line as PathLines builds it: gathering planned while it costs no more than the auction's price
// (its own cost both ways; 0 copper: a blocked material, no line), else the auction's price with gathering the other
// way
inline uint64_t GatheredCeiling(uint32_t copper, uint32_t band, Planner::Goals::Need const& need)
{
    uint32_t const gathered = GatheredCopper(copper, band, need);
    return AuctionRules::CeilingOf(
        AuctionRules::PathLine(MATERIAL_ITEM, 1, std::min(copper, gathered), gathered, WeightOf(need), 0, 0));
}

inline uint64_t UpgradeWorth(uint32_t level, float earn)
{
    GearWorth::WorthInput in;
    in.itemScore = UPGRADE_SCORE;
    in.wornScore = WORN_SCORE;
    in.summedScore = SUMMED_SCORE;
    in.level = level;
    in.itemLevel = level;
    in.earnCopperPerMinute = earn;
    in.hoursPerLevel = GearWorth::HoursPerLevel(level);
    return GearWorth::Worth(in);
}

inline uint32_t PotionWorth(float earn)
{
    double const death = ItemUse::DeathCopper(static_cast<uint32_t>(earn), 0);
    return static_cast<uint32_t>(POTION_DEATH_SHARE * death + POTION_MINUTES * earn);
}

// ---- checks ----

struct Dice
{
    ErrandHarness::Rng rng;
    explicit Dice(uint64_t seed) : rng(seed) {}
    float Range(float lo, float hi) { return rng.Range(lo, hi); }
    uint32_t Below(uint32_t n) { return rng.Below(n); }
};

// A random income record, the extremes among them: a huge sale, no online minutes, an hour of rest, a broken record
inline SlotMeasure RandomRecord(Dice& dice)
{
    SlotMeasure measure;
    measure.HasIncome = dice.Below(8) != 0;
    switch (dice.Below(6))
    {
        case 0:
            measure.IncomeCopper = 4.0e9f;
            measure.IncomeMinutes = MINUTES_PER_HOUR;
            break;
        case 1:
            measure.IncomeCopper = dice.Range(0.0f, 1.0e6f);
            measure.IncomeMinutes = 0.0f;
            break;
        case 2:
            measure.IncomeCopper = 0.0f;
            measure.IncomeMinutes = MINUTES_PER_HOUR;
            break;
        case 3:
            measure.IncomeCopper = std::numeric_limits<float>::quiet_NaN();
            measure.IncomeMinutes = MINUTES_PER_HOUR;
            break;
        default:
            measure.IncomeCopper = dice.Range(0.0f, 1.0e8f);
            measure.IncomeMinutes = dice.Range(1.0f, 1.0e5f);
            break;
    }
    return measure;
}

inline SlotBand RandomBand(Dice& dice)
{
    SlotBand band = DEFAULT_SLOT_BANDS[dice.Below(LEVEL_BAND_COUNT)];
    band.EarnCopperPerMinute = 1 + dice.Below(1000000);
    return band;
}

// e above 0 and within the band's bounds for any record; the negative control, the record's rate unbounded, must
// leave them
inline void Bounds(std::vector<Check>& checks, uint64_t seed)
{
    Dice dice(seed);
    uint32_t outside = 0;
    uint32_t controlOutside = 0;
    uint32_t recorded = 0;
    for (uint32_t sample = 0; sample < SAMPLES; ++sample)
    {
        SlotBand const band = RandomBand(dice);
        SlotMeasure const measure = RandomRecord(dice);
        float const e = CurrentRates(measure, band).EarnCopperPerMinute;
        float const bandEarn = static_cast<float>(band.EarnCopperPerMinute);
        float const lowest = bandEarn * static_cast<float>(band.EarnFloorPercent) / static_cast<float>(PERCENT);
        float const highest = bandEarn * static_cast<float>(band.EarnCeilingPercent) / static_cast<float>(PERCENT);
        bool const record = measure.HasIncome && measure.IncomeMinutes > 0.0f;
        recorded += record ? 1 : 0;
        bool const within = record ? e >= lowest && e <= highest : e == bandEarn;
        outside += std::isfinite(e) && e > 0.0f && within ? 0 : 1;
        float const unbounded = record ? measure.IncomeCopper / measure.IncomeMinutes : bandEarn;
        controlOutside += std::isfinite(unbounded) && unbounded >= lowest && unbounded <= highest ? 0 : 1;
    }
    Add(checks, "rate: e is above 0 and within the band's bounds for any record (huge sale, no minutes, rest, NaN)",
        !outside && recorded && controlOutside,
        std::to_string(SAMPLES) + " records, " + std::to_string(recorded) + " with a closed window, " +
            std::to_string(outside) + " outside; control (unbounded record) " + std::to_string(controlOutside) +
            " outside");
}

inline bool SameBits(float a, float b) { return std::memcmp(&a, &b, sizeof(float)) == 0; }

// Without a closed income window e is the band's value bit for bit, whatever else the bot measured; the control, a
// closed window at another rate, moves it
inline void EmptyRecord(std::vector<Check>& checks, uint64_t seed)
{
    Dice dice(seed + 1);
    uint32_t cases = 0;
    uint32_t differs = 0;
    uint32_t controlSame = 0;
    for (uint32_t sample = 0; sample < SAMPLES; ++sample)
    {
        SlotBand band = sample < LEVEL_BAND_COUNT ? DEFAULT_SLOT_BANDS[sample] : RandomBand(dice);
        float const bandEarn = static_cast<float>(band.EarnCopperPerMinute);
        SlotMeasure measure;
        if (sample % 2)
        {
            measure.HasOwn = true;
            measure.LootSlotsPerHour = dice.Range(0.0f, 60.0f);
            measure.LostCopperPerHour = dice.Range(0.0f, 5000.0f);
            measure.HasTrip = true;
            measure.TripMinutes = dice.Range(0.0f, 30.0f);
            AddIncome(measure, band, START_MS, dice.Below(1000000));  // an open window only
            AddIncome(measure, band, START_MS + MS_PER_HOUR - 1, dice.Below(1000000));
        }
        ++cases;
        differs += SameBits(CurrentRates(measure, band).EarnCopperPerMinute, bandEarn) ? 0 : 1;
        SlotMeasure const closed = RecordOf(band, bandEarn * 1.5f);
        controlSame += SameBits(CurrentRates(closed, band).EarnCopperPerMinute, bandEarn) ? 1 : 0;
    }
    Add(checks, "rate: a bot without a closed income window reads its band's e bit for bit", !differs && !controlSame,
        std::to_string(cases) + " cases (the 5 default bands, then configured values), " + std::to_string(differs) +
            " differ; control (a closed window at 1.5 x) kept the band's value " + std::to_string(controlSame) +
            " times");
}

// Two closed hours, one earning and one at rest: the record reads nearer the recent hour than their plain average,
// either way round; the control, a half-life too long to weigh anything down, reads the plain average
inline void RecentWeighsMore(std::vector<Check>& checks)
{
    constexpr uint32_t HOUR_COPPER = 6000;
    SlotBand const band = DEFAULT_SLOT_BANDS[1];
    SlotBand flat = band;
    flat.EarnHalfLifeHours = std::numeric_limits<uint32_t>::max();
    auto const read = [](SlotBand const& rule, uint32_t first, uint32_t second, bool* closedEarly)
    {
        SlotMeasure measure;
        AddIncome(measure, rule, START_MS, first);
        AddIncome(measure, rule, START_MS + MS_PER_HOUR - 1, 0);
        *closedEarly = measure.HasIncome;
        AddIncome(measure, rule, START_MS + MS_PER_HOUR, second);
        AddIncome(measure, rule, START_MS + 2 * MS_PER_HOUR, 0);
        return measure.IncomeCopper / measure.IncomeMinutes;
    };
    float const average = static_cast<float>(HOUR_COPPER) / (2.0f * MINUTES_PER_HOUR);
    std::array<bool, 4> early{};
    float const restLast = read(band, HOUR_COPPER, 0, &early[0]);
    float const earnLast = read(band, 0, HOUR_COPPER, &early[1]);
    float const flatRestLast = read(flat, HOUR_COPPER, 0, &early[2]);
    float const flatEarnLast = read(flat, 0, HOUR_COPPER, &early[3]);
    bool const weighs = restLast < average && earnLast > average;
    bool const controlWeighs = flatRestLast < average && flatEarnLast > average;
    bool const anyEarly = std::find(early.begin(), early.end(), true) != early.end();
    Add(checks, "rate: the income record weighs recent hours more, and no hour counts before it closes",
        weighs && !controlWeighs && !anyEarly,
        "average " + std::to_string(average) + "; earning then rest " + std::to_string(restLast) +
            ", rest then earning " + std::to_string(earnLast) + "; control (no decay) " + std::to_string(flatRestLast) +
            " and " + std::to_string(flatEarnLast));
}

// For e1 <= e2: a bag's worth and line ceiling, a gathered path material's ceiling, an upgrade's worth, the death
// cost and a use line's time term, a detour's cost and a due need's worth never fall. The control reads every pair the
// other way round (e falling): each formula must be seen to fall there
inline void NoCeilingFalls(std::vector<Check>& checks, uint64_t seed)
{
    constexpr std::array<char const*, 8> FORMULAS = {"bag worth",     "bag line ceiling", "gathered path ceiling",
                                                     "upgrade worth", "death cost",       "use line worth",
                                                     "detour cost",   "due worth"};
    Dice dice(seed + 2);
    uint32_t falls = 0;
    std::array<uint32_t, FORMULAS.size()> controlFalls{};
    std::string first;
    // shared: a ceiling over the need share may lose a copper to the share's last bit
    auto const note = [&](std::size_t formula, double low, double high, bool shared, float e1, float e2)
    {
        double const slack = shared ? 1.0 + std::max(low, high) * SHARE_SLACK : 0.0;
        if (low + slack < high)
            ++controlFalls[formula];
        if (!(high + slack < low))
            return;
        if (!falls)
            first = std::string(FORMULAS[formula]) + " at e " + std::to_string(e1) + " -> " + std::to_string(e2);
        ++falls;
    };
    for (uint32_t sample = 0; sample < SAMPLES; ++sample)
    {
        uint32_t const band = dice.Below(LEVEL_BAND_COUNT);
        uint32_t const level = BAND_LEVELS[band];
        SlotMeasure measure;
        measure.HasOwn = true;
        measure.LootSlotsPerHour = dice.Range(1.0f, 60.0f);
        measure.LostCopperPerHour = dice.Range(0.0f, 5000.0f);
        measure.HasTrip = true;
        measure.TripMinutes = dice.Range(0.5f, 30.0f);
        float const e1 = dice.Range(1.0f, 4000.0f);  // up to 16,000: past the highest rate a record can read
        float const e2 = e1 * dice.Range(1.0f, 4.0f);
        SlotRates low = CurrentRates(measure, DEFAULT_SLOT_BANDS[band]);
        SlotRates high = low;
        low.EarnCopperPerMinute = e1;
        high.EarnCopperPerMinute = e2;
        uint32_t const free = dice.Below(20);
        uint32_t const horizon = DEFAULT_SLOT_BANDS[band].BagHorizonHours;
        uint64_t const reserve = ReserveOf(level);
        uint64_t const money = MoneyOf(PURSES[dice.Below(3)], reserve);
        Planner::Goals::Need const needLow = NeedAt(level, money, reserve, e1);
        Planner::Goals::Need const needHigh = NeedAt(level, money, reserve, e2);

        uint32_t const bagLow = BagWorth(low, free, BAG_SLOTS, 0, horizon);
        uint32_t const bagHigh = BagWorth(high, free, BAG_SLOTS, 0, horizon);
        note(0, bagLow, bagHigh, false, e1, e2);
        note(1, AuctionRules::BagCeiling(bagLow, 0, WeightOf(needLow)),
             AuctionRules::BagCeiling(bagHigh, 0, WeightOf(needHigh)), true, e1, e2);
        uint32_t const copper = MATERIAL_COPPER[dice.Below(3)];
        note(2, static_cast<double>(GatheredCeiling(copper, band, needLow)),
             static_cast<double>(GatheredCeiling(copper, band, needHigh)), true, e1, e2);
        note(3, static_cast<double>(UpgradeWorth(level, e1)), static_cast<double>(UpgradeWorth(level, e2)), false, e1,
             e2);
        note(4, ItemUse::DeathCopper(static_cast<uint32_t>(e1), 0), ItemUse::DeathCopper(static_cast<uint32_t>(e2), 0),
             false, e1, e2);
        note(5, PotionWorth(e1), PotionWorth(e2), false, e1, e2);
        float const walk = dice.Range(0.0f, ERRAND_MAX_WALK_MINUTES);
        bool const opens = dice.Below(2) != 0;
        note(6, DetourCost(low, walk, opens), DetourCost(high, walk, opens), false, e1, e2);
        note(7, DueWorth(low), DueWorth(high), false, e1, e2);
    }
    std::string controls;
    bool controlled = true;
    for (std::size_t formula = 0; formula < FORMULAS.size(); ++formula)
    {
        controlled = controlled && controlFalls[formula];
        controls +=
            (formula ? ", " : "") + std::string(FORMULAS[formula]) + " " + std::to_string(controlFalls[formula]);
    }
    Add(checks, "monotone: no ceiling or cost falls as e rises (bag, path, upgrade, use, death, detour, due)",
        !falls && controlled,
        std::to_string(SAMPLES) + " pairs, " + std::to_string(falls) + " falls" + (first.empty() ? "" : ": " + first) +
            "; control (each pair read with e falling) fell: " + controls);
}

// The print's settings read their e through the one reader unclipped: the band copy carries the setting's e and the
// record its rate
inline void SettingsUnclipped(std::vector<Check>& checks)
{
    uint32_t clipped = 0;
    for (Setting const& setting : SETTINGS)
        for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
            clipped +=
                RatesAt(setting, band, 0.0f).EarnCopperPerMinute == static_cast<float>(setting.earn[band]) ? 0 : 1;
    Add(checks, "print: every setting's e comes through CurrentRates from a record, unclipped", !clipped,
        std::to_string(SETTING_COUNT * LEVEL_BAND_COUNT) + " settings x bands, " + std::to_string(clipped) +
            " clipped");
}

inline SlotBand OldBand(uint32_t band)
{
    SlotBand old = DEFAULT_SLOT_BANDS[band];
    old.EarnCopperPerMinute = OLD_BAND_EARN[band];
    old.EarnCeilingPercent = OLD_CEILING_PERCENT;
    return old;
}

// ED1: a bot of the live table reads its own income at the median and at the 90th percentile; the control, the bounds
// before ED1, holds some of them back
inline void MeasuredRatesFree(std::vector<Check>& checks)
{
    uint32_t held = 0;
    uint32_t controlHeld = 0;
    for (std::size_t setting = 1; setting < SETTING_COUNT; ++setting)
        for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
        {
            float const earn = static_cast<float>(SETTINGS[setting].earn[band]);
            auto const reads = [earn](SlotBand const& slots)
            { return CurrentRates(RecordOf(slots, earn), slots).EarnCopperPerMinute == earn; };
            held += reads(DEFAULT_SLOT_BANDS[band]) ? 0 : 1;
            controlHeld += reads(OldBand(band)) ? 0 : 1;
        }
    Add(checks, "rate: the live bounds hold no measured income back (w7's median and 90th percentile)",
        !held && controlHeld,
        std::to_string(held) + " held; control (the bounds before ED1) " + std::to_string(controlHeld) + " held");
}

struct GridCell
{
    uint32_t level{0};
    uint32_t free{0};
    uint32_t sellable{0};
    float yards{0.0f};
};

inline std::vector<GridCell> GridCells()
{
    std::vector<GridCell> cells;
    for (uint32_t const level : GRID_LEVELS)
        for (uint32_t const free : GRID_FREE)
            for (uint32_t const sellable : GRID_SELLABLE)
                for (float const yards : GRID_YARDS)
                    cells.push_back({level, free, sellable, yards});
    return cells;
}

struct SaleGrid
{
    std::vector<bool> opened;
    uint32_t trips{0};
    uint32_t mismatches{0};  // the planner against TripWorthIt
};

inline SaleGrid SaleGridAt(Setting const& setting, float lostCopperPerHour)
{
    SaleGrid grid;
    for (GridCell const& cell : GridCells())
    {
        ErrandSnapshot bot = ErrandHarness::Bot(cell.free, cell.sellable);
        bot.Level = cell.level;
        bot.Rates = RatesAt(setting, LevelBand(cell.level), lostCopperPerHour);
        bot.Stops = {{ErrandHarness::PLAIN_VENDOR, ErrandHarness::At(cell.yards, 0.0f), SERVICE_VENDOR}};
        bool const opened = !ErrandHarness::Plan(bot, ErrandHarness::Request(bot)).Stops.empty();
        TripInput in;
        in.Rates = bot.Rates;
        in.FreeSlots = cell.free;
        in.SellableSlots = cell.sellable;
        in.WalkMinutes = WalkMinutes(cell.yards, ErrandHarness::RUN_YARDS_PER_SECOND);
        in.MinutesToNextStop = bot.MinutesToNextStop;
        grid.opened.push_back(opened);
        grid.trips += opened ? 1 : 0;
        grid.mismatches += opened != TripWorthIt(in) ? 1 : 0;
    }
    return grid;
}

// The pressing or blocking needs: a broken piece (pressing repair) and full bags (no free slot, 12 sellable stacks)
inline bool NeedOpens(SlotRates const& rates, uint32_t level, float yards, bool repair)
{
    ErrandSnapshot bot = repair ? ErrandHarness::Bot(5, 0) : ErrandHarness::Bot(0, 12);
    bot.Level = level;
    bot.Rates = rates;
    if (repair)
    {
        bot.Repair = NeedLevel::Pressing;
        bot.Stops = {{ErrandHarness::REPAIR_HUB, ErrandHarness::At(yards, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR}};
    }
    else
        bot.Stops = {{ErrandHarness::PLAIN_VENDOR, ErrandHarness::At(yards, 0.0f), SERVICE_VENDOR}};
    for (TripStop const& stop : ErrandHarness::Plan(bot, ErrandHarness::Request(bot)).Stops)
        if (ErrandHarness::HasErrand(stop, repair ? ErrandKind::Repair : ErrandKind::Sell))
            return true;
    return false;
}

struct StopCase
{
    std::size_t setting{0};
    uint32_t band{0};
    float lost{0.0f};
    float yards{0.0f};
    bool repair{false};
};

inline std::vector<StopCase> ClosedNeeds()
{
    std::vector<StopCase> closed;
    for (std::size_t setting = 0; setting < SETTING_COUNT; ++setting)
        for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
            for (float const lost : LOST_COPPER_PER_HOUR)
                for (float const yards : STOP_YARDS)
                    for (bool const repair : {true, false})
                        if (!NeedOpens(RatesAt(SETTINGS[setting], band, lost), BAND_LEVELS[band], yards, repair))
                            closed.push_back({setting, band, lost, yards, repair});
    return closed;
}

inline std::string Describe(StopCase const& stop)
{
    return std::string(stop.repair ? "broken piece" : "full bags") + " " + SETTINGS[stop.setting].name + " " +
           BAND_WORDS[stop.band] + " d " + std::to_string(static_cast<int>(stop.lost)) + " " +
           std::to_string(static_cast<int>(stop.yards)) + " yd";
}

// The sale grid follows TripWorthIt at every setting and d, and the stop condition: every pressing or blocking need
// opens its trip at every setting, band, d and distance within the walk limit
inline void GridAndStops(std::vector<Check>& checks)
{
    uint32_t mismatches = 0;
    for (Setting const& setting : SETTINGS)
        for (float const lost : LOST_COPPER_PER_HOUR)
            mismatches += SaleGridAt(setting, lost).mismatches;
    Add(checks, "grid: a trip just for selling follows TripWorthIt at every setting and d", !mismatches,
        std::to_string(SETTING_COUNT * LOST_COPPER_PER_HOUR.size() * GridCells().size()) + " cells, " +
            std::to_string(mismatches) + " mismatches");
    std::vector<StopCase> const closed = ClosedNeeds();
    Add(checks, "stop condition: a broken piece and full bags open their trip at every setting, band, d and distance",
        closed.empty(),
        std::to_string(closed.size()) + " closed" + (closed.empty() ? "" : ", first: " + Describe(closed.front())));
}

// EC3 review (a), EC4: a floor percent or a band's e configured 0 leaves e above 0 (the goal model divides by it), for
// an empty record, a record of no income and a record of any income; the control, the bounds without the lowest e,
// reads 0 there
inline void PositiveFloor(std::vector<Check>& checks, uint64_t seed)
{
    Dice dice(seed + 2);
    uint32_t zero = 0;
    uint32_t controlZero = 0;
    uint32_t cases = 0;
    for (uint32_t sample = 0; sample < SAMPLES; ++sample)
    {
        SlotBand band = RandomBand(dice);
        if (sample % 2)
            band.EarnFloorPercent = 0;
        else
            band.EarnCopperPerMinute = 0;
        SlotMeasure measure;
        uint32_t const kind = sample % 3;  // 0: no record, 1: an hour of no income, 2: an hour of some income
        if (kind)
            measure = RecordOf(band, kind == 1 ? 0.0f : static_cast<float>(dice.Below(1000)));
        ++cases;
        float const e = CurrentRates(measure, band).EarnCopperPerMinute;
        zero += std::isfinite(e) && e >= MIN_EARN_COPPER_PER_MINUTE ? 0 : 1;
        float const bandEarn = static_cast<float>(band.EarnCopperPerMinute);
        float const lowest = bandEarn * static_cast<float>(band.EarnFloorPercent) / static_cast<float>(PERCENT);
        float const highest =
            std::max(bandEarn * static_cast<float>(band.EarnCeilingPercent) / static_cast<float>(PERCENT), lowest);
        float unguarded = bandEarn;
        if (measure.HasIncome && measure.IncomeMinutes > 0.0f)
        {
            float const own = measure.IncomeCopper / measure.IncomeMinutes;
            unguarded = own >= lowest ? std::min(own, highest) : lowest;
        }
        controlZero += unguarded > 0.0f ? 0 : 1;
    }
    Add(checks, "rate: a floor or a band's e configured 0 leaves e above 0", !zero && controlZero,
        std::to_string(cases) + " cases, " + std::to_string(zero) + " at or below 0; control (no lowest e) " +
            std::to_string(controlZero) + " at 0");
}

inline std::vector<Check> Checks(uint64_t seed = DEFAULT_SEED)
{
    std::vector<Check> checks;
    Bounds(checks, seed);
    PositiveFloor(checks, seed);
    EmptyRecord(checks, seed);
    RecentWeighsMore(checks);
    NoCeilingFalls(checks, seed);
    SettingsUnclipped(checks);
    MeasuredRatesFree(checks);
    GridAndStops(checks);
    return checks;
}

// ---- the print ----

inline std::string Number(double value, int digits = 0)
{
    char text[64];
    std::snprintf(text, sizeof(text), "%.*f", digits, value);
    return text;
}

struct Row
{
    std::string what;
    std::array<double, SETTING_COUNT> values{};
};

enum class Move : uint8_t
{
    Same,
    Rises,
    Falls
};

inline Move MoveOf(Row const& row)
{
    bool rises = false;
    bool falls = false;
    for (std::size_t setting = 1; setting < SETTING_COUNT; ++setting)
    {
        double const before = row.values[setting - 1];
        double const after = row.values[setting];
        double const slack = 1.0 + std::abs(before) * SHARE_SLACK;
        rises = rises || after > before + slack;
        falls = falls || after + slack < before;
        if (std::abs(before) < 1.0 && after < before)  // the exchange and the factor are fractions
            falls = true;
        if (std::abs(before) < 1.0 && after > before)
            rises = true;
    }
    return falls ? Move::Falls : rises ? Move::Rises : Move::Same;
}

inline std::string Ratio(double after, double before) { return before > 0.0 ? Number(after / before, 2) : "-"; }

inline void PrintRow(std::FILE* out, Row const& row, int digits = 0)
{
    Move const move = MoveOf(row);
    std::fprintf(out, "| %s | %s | %s | %s | %s | %s | %s |\n", row.what.c_str(), Number(row.values[0], digits).c_str(),
                 Number(row.values[1], digits).c_str(), Number(row.values[2], digits).c_str(),
                 Ratio(row.values[1], row.values[0]).c_str(), Ratio(row.values[2], row.values[0]).c_str(),
                 move == Move::Falls   ? "**falls**"
                 : move == Move::Rises ? "rises"
                                       : "same");
}

struct BandRows
{
    std::vector<Row> rows;
    std::vector<int> digits;
};

inline BandRows RowsOf(uint32_t band)
{
    BandRows out;
    uint32_t const level = BAND_LEVELS[band];
    uint64_t const reserve = ReserveOf(level);
    auto const add = [&out](std::string what, auto const& value, int digits = 0)
    {
        Row row;
        row.what = std::move(what);
        for (std::size_t setting = 0; setting < SETTING_COUNT; ++setting)
            row.values[setting] = value(setting);
        out.rows.push_back(row);
        out.digits.push_back(digits);
    };
    auto const earn = [band](std::size_t setting) { return static_cast<float>(SETTINGS[setting].earn[band]); };
    auto const rates = [band](std::size_t setting) { return RatesAt(SETTINGS[setting], band, 0.0f); };
    auto const need = [&](std::size_t setting, Purse purse)
    { return NeedAt(level, MoneyOf(purse, reserve), reserve, rates(setting).EarnCopperPerMinute); };

    add("e read (copper/min)", [&](std::size_t s) { return rates(s).EarnCopperPerMinute; });
    for (uint32_t const free : BAG_FREE)
        for (std::size_t purse = 0; purse < PURSES.size(); ++purse)
        {
            if (free && PURSES[purse] != Purse::Reserve)
                continue;
            add("bag line, 16-slot bag, " + std::to_string(free) + " free, purse " + PURSE_WORDS[purse],
                [&](std::size_t s)
                {
                    uint32_t const worth =
                        BagWorth(rates(s), free, BAG_SLOTS, 0, DEFAULT_SLOT_BANDS[band].BagHorizonHours);
                    return static_cast<double>(AuctionRules::BagCeiling(worth, 0, WeightOf(need(s, PURSES[purse]))));
                });
        }
    for (uint32_t const copper : MATERIAL_COPPER)
        add("path material " + std::to_string(copper) + " c at S0, gathered otherwise, purse reserve",
            [&](std::size_t s)
            {
                Planner::Goals::Need const at = need(s, Purse::Reserve);
                return static_cast<double>(GatheredCeiling(copper, band, at));
            });
    for (uint32_t const copper : MATERIAL_COPPER)
        add("path material " + std::to_string(copper) + " c, auction only / at a vendor, purse reserve",
            [&](std::size_t s)
            {
                Planner::Goals::Need const at = need(s, Purse::Reserve);
                uint64_t const auction =
                    AuctionRules::CeilingOf(AuctionRules::PathLine(MATERIAL_ITEM, 1, copper, 0, WeightOf(at), 0, 0));
                uint64_t const vendor = AuctionRules::CeilingOf(
                    AuctionRules::PathLine(MATERIAL_ITEM, 1, copper, 0, WeightOf(at), 0, copper));
                return static_cast<double>(std::max(auction, vendor));
            });
    add("upgrade worth (score 110 over 100 of 1000)", [&](std::size_t s) { return UpgradeWorth(level, earn(s)); });
    add("death cost (DeathCopper, no repair)",
        [&](std::size_t s) { return ItemUse::DeathCopper(static_cast<uint32_t>(earn(s)), 0); });
    add("use line, potion (0.1 death + 1 min), purse reserve",
        [&](std::size_t s)
        {
            return static_cast<double>(AuctionRules::CeilingOf(AuctionRules::UseLine(
                MATERIAL_ITEM, 1, PotionWorth(earn(s)), 0, 0, WeightOf(need(s, Purse::Reserve)))));
        });
    add("goal model exchange (XP per copper)", [&](std::size_t s) { return need(s, Purse::Reserve).exchange; }, 3);
    add("need factor, purse reserve", [&](std::size_t s) { return need(s, Purse::Reserve).factor; }, 3);
    add(
        "copper/min an option pays to match the band's XP minute, purse reserve",
        [&](std::size_t s) { return Planner::Goals::BAND_XP_PER_MINUTE[band] / need(s, Purse::Reserve).factor; }, 1);
    return out;
}

// The farthest of JOIN_YARDS a stop of fixed worth is joined at (worth above DetourCost of a stop that opens no trip)
inline float FarthestJoin(SlotRates const& rates, float worth)
{
    float farthest = 0.0f;
    for (float const yards : JOIN_YARDS)
        if (worth > DetourCost(rates, WalkMinutes(yards, ErrandHarness::RUN_YARDS_PER_SECOND), false))
            farthest = yards;
    return farthest;
}

inline void Print(std::FILE* out, uint64_t seed, std::string const& source)
{
    std::vector<Check> const checks = Checks(seed);
    uint32_t failed = 0;
    for (Check const& check : checks)
        failed += check.pass ? 0 : 1;
    std::fprintf(out, "# ED1 print: what moves with the earning rate e\n\n");
    std::fprintf(out,
                 "Produced by tests/rate-shift-selftest.cpp --print (RateShiftHarness.h), seed %llu, source %s. "
                 "Checks: %zu, failed %u.\n\n",
                 static_cast<unsigned long long>(seed), source.c_str(), checks.size(), failed);
    std::fprintf(out,
                 "## Settings\n\n| setting | 1-19 | 20-39 | 40-59 | 60-69 | 70-80 | source |\n|---|---|---|---|---|---|"
                 "---|\n");
    for (Setting const& setting : SETTINGS)
        std::fprintf(out, "| %s | %u | %u | %u | %u | %u | %s |\n", setting.name, setting.earn[0], setting.earn[1],
                     setting.earn[2], setting.earn[3], setting.earn[4], setting.source);
    std::fprintf(out,
                 "\nEach setting is a copy of the band table with the setting's e and an income record of one "
                 "closed hour at that e, read through CurrentRates (bounds %u-%u %% of the band's e, half-life "
                 "%u h): no setting is clipped. What a bot whose record holds S2 reads, through the bounds before "
                 "ED1 -> through today's:",
                 EARN_FLOOR_PERCENT, EARN_CEILING_PERCENT, EARN_HALF_LIFE_HOURS);
    for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
    {
        auto const read = [band](SlotBand const& slots)
        {
            float const earn = static_cast<float>(SETTINGS[2].earn[band]);
            return Number(CurrentRates(RecordOf(slots, earn), slots).EarnCopperPerMinute);
        };
        std::fprintf(out, "%s %s: %s -> %s", band ? "," : "", BAND_WORDS[band], read(OldBand(band)).c_str(),
                     read(DEFAULT_SLOT_BANDS[band]).c_str());
    }
    std::fprintf(out, ".\n\n");

    std::vector<std::string> bagLines;
    std::vector<std::string> pathLines;
    uint32_t rising = 0;
    uint32_t same = 0;
    uint32_t falling = 0;
    std::vector<std::string> fallingRows;
    std::fprintf(out,
                 "## Ceilings and weights per band (the band's level: 10, 30, 50, 65, 75; reserve = 15 x level^2)"
                 "\n\n");
    for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
    {
        BandRows const rows = RowsOf(band);
        std::fprintf(out, "### %s\n\n| row | S0 | S1 | S2 | S1/S0 | S2/S0 | moves |\n|---|---|---|---|---|---|---|\n",
                     BAND_WORDS[band]);
        for (std::size_t index = 0; index < rows.rows.size(); ++index)
        {
            Row const& row = rows.rows[index];
            PrintRow(out, row, rows.digits[index]);
            Move const move = MoveOf(row);
            // the exchange and the factor are weights (XP units a copper is worth): they fall as e rises by design
            bool const weight = row.what.rfind("goal model exchange", 0) == 0 || row.what.rfind("need factor", 0) == 0;
            rising += !weight && move == Move::Rises ? 1 : 0;
            same += !weight && move == Move::Same ? 1 : 0;
            falling += !weight && move == Move::Falls ? 1 : 0;
            if (!weight && move == Move::Falls)
                fallingRows.push_back(std::string(BAND_WORDS[band]) + " " + row.what);
            std::string const values = Number(row.values[0], rows.digits[index]) + " -> " +
                                       Number(row.values[1], rows.digits[index]) + " -> " +
                                       Number(row.values[2], rows.digits[index]);
            if (row.what.rfind("bag line, 16-slot bag, 0 free, purse reserve", 0) == 0)
                bagLines.push_back(std::string(BAND_WORDS[band]) + " " + values);
            std::string const pathWord = "path material ";
            if (row.what.rfind(pathWord, 0) == 0 && row.what.find("gathered") != std::string::npos)
                pathLines.push_back(std::string(BAND_WORDS[band]) + " " +
                                    row.what.substr(pathWord.size(), row.what.find(" c") - pathWord.size()) +
                                    " c: " + values);
        }
        std::fprintf(out, "\n");
    }

    std::fprintf(out,
                 "## Sell trips (the errand grid: levels 10/25/45/75 x free 0/2/5 x sellable 0/1/4/12 x "
                 "50/400/1500/5000 yd; d = what the bot loses for lack of room, copper/h)\n\n");
    std::fprintf(out, "| d | S0 trips | S1 trips | S2 trips | cells that change |\n|---|---|---|---|---|\n");
    std::vector<std::string> sellLines;
    std::vector<GridCell> const cells = GridCells();
    for (float const lost : LOST_COPPER_PER_HOUR)
    {
        std::array<SaleGrid, SETTING_COUNT> grids;
        for (std::size_t setting = 0; setting < SETTING_COUNT; ++setting)
            grids[setting] = SaleGridAt(SETTINGS[setting], lost);
        std::string changes;
        uint32_t changed = 0;
        for (std::size_t cell = 0; cell < cells.size(); ++cell)
        {
            if (grids[0].opened[cell] == grids[1].opened[cell] && grids[0].opened[cell] == grids[2].opened[cell])
                continue;
            ++changed;
            GridCell const& at = cells[cell];
            changes += (changes.empty() ? "" : "; ") + std::string("L") + std::to_string(at.level) + " free " +
                       std::to_string(at.free) + " sell " + std::to_string(at.sellable) + " " +
                       std::to_string(static_cast<int>(at.yards)) + " yd " + (grids[0].opened[cell] ? "open" : "shut") +
                       ">" + (grids[1].opened[cell] ? "open" : "shut") + ">" +
                       (grids[2].opened[cell] ? "open" : "shut");
        }
        std::string const line = "d " + std::to_string(static_cast<int>(lost)) + ": trips " +
                                 std::to_string(grids[0].trips) + " -> " + std::to_string(grids[1].trips) + " -> " +
                                 std::to_string(grids[2].trips) + " of " + std::to_string(cells.size()) + ", " +
                                 std::to_string(changed) + " cells change";
        sellLines.push_back(line);
        std::fprintf(out, "| %d | %u | %u | %u | %u: %s |\n", static_cast<int>(lost), grids[0].trips, grids[1].trips,
                     grids[2].trips, changed, changes.empty() ? "none" : changes.c_str());
    }

    std::fprintf(out,
                 "\n## Detours of fixed worth (the farthest of 10-800 yd a stop that opens no trip is joined "
                 "at)\n\n| worth (copper) | band | S0 | S1 | S2 |\n|---|---|---|---|---|\n");
    for (float const worth : FIXED_WORTHS)
        for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
        {
            std::fprintf(out, "| %s | %s |", Number(worth).c_str(), BAND_WORDS[band]);
            for (Setting const& setting : SETTINGS)
                std::fprintf(out, " %s |", Number(FarthestJoin(RatesAt(setting, band, 0.0f), worth)).c_str());
            std::fprintf(out, "\n");
        }

    std::vector<StopCase> const closed = ClosedNeeds();
    std::fprintf(out,
                 "\n## Stop condition\n\nA broken piece (pressing repair) and full bags (0 free, 12 sellable) "
                 "at every setting, band, d (0/500/2000) and distance (50/400/1500/4000 yd, within the walk "
                 "limit): %s.\n",
                 closed.empty() ? "every one opens its trip (PASS)" : "SOME DO NOT OPEN (FAIL)");
    for (StopCase const& stop : closed)
        std::fprintf(out, "- closed: %s\n", Describe(stop).c_str());

    std::fprintf(out, "\n## Summary for the batch report\n\n");
    std::fprintf(out, "- Bags (bag line ceiling, 16-slot bag, 0 free, at the reserve, S0 -> S1 -> S2):");
    for (std::string const& line : bagLines)
        std::fprintf(out, " %s;", line.c_str());
    std::fprintf(out,
                 "\n- Path materials (gathered otherwise, at the reserve; auction-only and vendor materials keep "
                 "their ceiling):");
    for (std::string const& line : pathLines)
        std::fprintf(out, " %s;", line.c_str());
    std::fprintf(out, "\n- Sell trips:");
    for (std::string const& line : sellLines)
        std::fprintf(out, " %s;", line.c_str());
    std::fprintf(out,
                 "\n- Ceilings, worths and costs: %u rise, %u stay, %u fall; the goal model's exchange and need "
                 "factor (XP units a copper is worth) fall with e in every band, the intended direction.",
                 rising, same, falling);
    for (std::string const& row : fallingRows)
        std::fprintf(out, " Falls: %s.", row.c_str());
    std::fprintf(out, "\n- Stop condition: %s.\n", closed.empty() ? "not fired" : "FIRED");
}
}  // namespace RateShift
}  // namespace WorldTravel

#endif
