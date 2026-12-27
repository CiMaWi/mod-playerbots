/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of what an upgrade is worth (gear plan WG4, src/Ai/World/Rpg/GearWorthRules.h). The invariants
// hold for any input: 0 without a gain, an earn rate or hours and for any input that is not a finite number; the gain
// in [0, 1] and the hours in [0, the cap's horizon]; never above WORTH_PRICELESS - 1; monotone in the item's score,
// the earn rate, the hours per level and the item level. Cases: the plan's worked example (PLAN 3.2), the level cap,
// an outgrown item, an empty slot, an Outland item far above the bot, and the ceiling as the bag's shape with
// LineOwner::Gear. The economy reference package (docs/economy-reference/cases/gear_trade.json) has no gear-worth
// case: its 15 cases price owned items, repairs, enchants, restocks and trades, none what an upgrade is worth.
// Then the ladder (markdown): per level band and gain, the worth at the configured earn rate and at the night's
// income beside the night's asks (lab5-20261125-175728, buyout medians and lower quartiles), the ceiling for the
// band's median bot, and the exit's gate verdict. Scrolls (profession coverage WPC36, ScrollWorthRules.h): never
// over an equal or better enchant, never above the worth at the bot's share, a fresher piece and a bot nearer the cap
// pay more, a replaced piece gives way to another fitting one or the market; then the scroll worths by level and slot.
// The worth beyond time (economy 2 ED2a): over random bots a drawn line never passes the larger of the time worth's
// line and the share of the spendable gold, and a larger gain never pays less, each with its control; then the two
// terms for the level 25 wearers of the market simulation.
// The asks for what a crafter could make (economy EC55a, CraftedAsks.h): hand cases, then a search over random pieces
// and bots that counts the plan's invariants with a checker written from the facts; each control is an ask broken on
// purpose. Usage: gear-worth-selftest. Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "CraftedAsks.h"
#include "GearWorthRules.h"
#include "GoalModel.h"
#include "PlannerSnapshot.h"
#include "ScrollWorthRules.h"

using GearWorth::WorthInput;

namespace
{
constexpr float NOT_A_NUMBER = std::numeric_limits<float>::quiet_NaN();
constexpr float INFINITE = std::numeric_limits<float>::infinity();
constexpr float HUGE_VALUE = 1.0e30f;
constexpr float TINY_VALUE = 1.0e-30f;
constexpr double COPPER_PER_GOLD = 10000.0;
constexpr float SCORE_SUM = 1000.0f;
constexpr std::uint32_t LADDER_ITEM_LEVEL_AHEAD = 3;  // the night's newly worn items: item level 2 to 3 above the bot
constexpr std::size_t GATE_GAIN = 3;                  // index of the 5 % gain the exit's gate reads

int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

// A level-35 bot with an item that raises its gear strength by 3 % and is worn 6 levels of 5 hours
WorthInput Base()
{
    WorthInput in;
    in.itemScore = 40.0f;
    in.wornScore = 10.0f;
    in.summedScore = SCORE_SUM;
    in.level = 35;
    in.itemLevel = 38;
    in.earnCopperPerMinute = 100.0f;
    in.hoursPerLevel = 5.0f;
    return in;
}

void CheckZero()
{
    auto zero = [](WorthInput const& in, std::string const& name) { Check(GearWorth::Worth(in) == 0, name); };
    Check(GearWorth::Worth(Base()) > 0, "base case has a worth");

    WorthInput in = Base();
    in.itemScore = in.wornScore;
    zero(in, "no gain: the item scores as the worn one");
    in.itemScore = in.wornScore - 1.0f;
    zero(in, "no gain: the item scores below the worn one");
    in = Base();
    in.wornScore = -5.0f;
    in.itemScore = 0.0f;
    zero(in, "no gain: an item scoring 0 against a negative worn one");
    in.itemScore = -1.0f;
    zero(in, "no gain: a negative item against a negative worn one");
    for (float const summed : {0.0f, -1.0f})
    {
        in = Base();
        in.summedScore = summed;
        zero(in, "no summed score");
    }
    for (float const earn : {0.0f, -100.0f})
    {
        in = Base();
        in.earnCopperPerMinute = earn;
        zero(in, "no earn rate");
    }
    for (float const hours : {0.0f, -5.0f})
    {
        in = Base();
        in.hoursPerLevel = hours;
        zero(in, "no hours per level below the cap");
    }
    in = Base();
    in.itemLevel = in.level - static_cast<std::uint32_t>(GearWorth::OUTGROWN_LEVELS);
    zero(in, "outgrown: item level the gap below the bot's");
    in.itemLevel = 0;
    zero(in, "outgrown: item level 0");

    for (float const bad : {NOT_A_NUMBER, INFINITE, -INFINITE})
    {
        in = Base();
        in.itemScore = bad;
        zero(in, "non-finite item score");
        in = Base();
        in.wornScore = bad;
        zero(in, "non-finite worn score");
        in = Base();
        in.summedScore = bad;
        zero(in, "non-finite summed score");
        in = Base();
        in.earnCopperPerMinute = bad;
        zero(in, "non-finite earn rate");
        in = Base();
        in.hoursPerLevel = bad;
        zero(in, "non-finite hours per level");
        in.level = GearWorth::LEVEL_CAP;
        zero(in, "non-finite hours per level at the cap");
    }
}

// Every combination of open-ended inputs: bounded, the gain and hours in range, and monotone in the item's score,
// the earn rate, the hours per level and the item level (each step to the next larger finite value)
void CheckGrid()
{
    std::vector<float> const scores = {-HUGE_VALUE, -5.0f, 0.0f, TINY_VALUE, 0.5f, 10.0f, 400.0f, HUGE_VALUE};
    std::vector<float> const rates = {-1.0f, 0.0f, TINY_VALUE, 1.0f, 100.0f, 1000.0f, HUGE_VALUE};
    std::vector<std::uint32_t> const levels = {0, 1, 35, 79, 80, 255, std::numeric_limits<std::uint32_t>::max()};
    std::vector<std::uint32_t> const itemLevels = {0, 1, 30, 38, 142, 200, std::numeric_limits<std::uint32_t>::max()};
    std::vector<float> const specials = {NOT_A_NUMBER, INFINITE, -INFINITE};

    std::uint64_t bounded = 0;
    std::uint64_t gainRange = 0;
    std::uint64_t hoursRange = 0;
    std::uint64_t specialZero = 0;
    std::uint64_t monotone = 0;
    std::uint64_t combinations = 0;
    auto make = [&](std::size_t item, std::size_t worn, std::size_t summed, std::size_t level, std::size_t itemLevel,
                    std::size_t earn, std::size_t hours)
    {
        WorthInput in;
        in.itemScore = scores[item];
        in.wornScore = scores[worn];
        in.summedScore = scores[summed];
        in.level = levels[level];
        in.itemLevel = itemLevels[itemLevel];
        in.earnCopperPerMinute = rates[earn];
        in.hoursPerLevel = rates[hours];
        return in;
    };
    for (std::size_t item = 0; item < scores.size(); ++item)
        for (std::size_t worn = 0; worn < scores.size(); ++worn)
            for (std::size_t summed = 0; summed < scores.size(); ++summed)
                for (std::size_t level = 0; level < levels.size(); ++level)
                    for (std::size_t itemLevel = 0; itemLevel < itemLevels.size(); ++itemLevel)
                        for (std::size_t earn = 0; earn < rates.size(); ++earn)
                            for (std::size_t hours = 0; hours < rates.size(); ++hours)
                            {
                                ++combinations;
                                WorthInput const in = make(item, worn, summed, level, itemLevel, earn, hours);
                                std::uint32_t const worth = GearWorth::Worth(in);
                                double const gain = GearWorth::Gain(in);
                                double const wornHours = GearWorth::HoursWorn(in);
                                bounded += worth >= WorldTravel::WORTH_PRICELESS;
                                gainRange += !(gain >= 0.0 && gain <= 1.0);
                                hoursRange += !(wornHours >= 0.0 && wornHours <= GearWorth::CAP_HORIZON_HOURS);
                                if (item + 1 < scores.size())
                                    monotone += GearWorth::Worth(make(item + 1, worn, summed, level, itemLevel, earn,
                                                                      hours)) < worth;
                                if (itemLevel + 1 < itemLevels.size())
                                    monotone += GearWorth::Worth(make(item, worn, summed, level, itemLevel + 1, earn,
                                                                      hours)) < worth;
                                if (earn + 1 < rates.size())
                                    monotone += GearWorth::Worth(make(item, worn, summed, level, itemLevel, earn + 1,
                                                                      hours)) < worth;
                                if (hours + 1 < rates.size())
                                    monotone += GearWorth::Worth(make(item, worn, summed, level, itemLevel, earn,
                                                                      hours + 1)) < worth;
                                for (float const special : specials)
                                {
                                    WorthInput broken = in;
                                    broken.itemScore = special;
                                    specialZero += GearWorth::Worth(broken) != 0;
                                    broken = in;
                                    broken.summedScore = special;
                                    specialZero += GearWorth::Worth(broken) != 0;
                                    broken = in;
                                    broken.earnCopperPerMinute = special;
                                    specialZero += GearWorth::Worth(broken) != 0;
                                }
                            }
    Check(combinations > 0 && bounded == 0, "grid: never at or above WORTH_PRICELESS");
    Check(gainRange == 0, "grid: the gain in [0, 1]");
    Check(hoursRange == 0, "grid: the hours worn in [0, the cap's horizon]");
    Check(monotone == 0, "grid: monotone in the item's score, item level, earn rate and hours per level");
    Check(specialZero == 0, "grid: a non-finite input gives 0");

    WorthInput in = Base();
    in.itemScore = HUGE_VALUE;
    in.summedScore = TINY_VALUE;
    in.earnCopperPerMinute = HUGE_VALUE;
    in.level = GearWorth::LEVEL_CAP;
    Check(GearWorth::Worth(in) == WorldTravel::WORTH_PRICELESS - 1, "huge inputs stop just below WORTH_PRICELESS");
}

void CheckCases()
{
    // PLAN 3.2: 3 % gain, fights 60 % of the time, 2.45 g per hour, 30 hours: 0.03 x 0.6 x 2.45 g x 30 = 1.323 g
    WorthInput in = Base();
    in.earnCopperPerMinute = static_cast<float>(2.45 * COPPER_PER_GOLD / WorldTravel::MINUTES_PER_HOUR);
    Check(std::abs(GearWorth::Gain(in) - 0.03) < 1.0e-6, "worked example: gain 3 %");
    Check(std::abs(GearWorth::HoursWorn(in) - 30.0) < 1.0e-6, "worked example: 30 hours worn");
    Check(std::abs(static_cast<double>(GearWorth::Worth(in)) - 13230.0) <= 1.0, "worked example: 1.323 gold");

    in = Base();
    in.wornScore = -20.0f;
    WorthInput empty = Base();
    empty.wornScore = 0.0f;
    Check(GearWorth::Worth(in) == GearWorth::Worth(empty), "a worn item scoring below 0 counts as an empty slot");

    in = Base();
    in.level = GearWorth::LEVEL_CAP;
    in.itemLevel = 1;
    in.hoursPerLevel = 0.0f;
    WorthInput high = in;
    high.itemLevel = 264;
    Check(GearWorth::HoursWorn(in) == GearWorth::CAP_HORIZON_HOURS, "the level cap wears an item the cap's horizon");
    Check(GearWorth::Worth(in) == GearWorth::Worth(high) && GearWorth::Worth(in) > 0,
          "at the level cap the item level does not matter");

    // An Outland green of item level 142 at level 62 with the night's 11.86 hours per level: 83 levels, capped
    in = Base();
    in.level = 62;
    in.itemLevel = 142;
    in.hoursPerLevel = 11.86f;
    Check(GearWorth::HoursWorn(in) == GearWorth::CAP_HORIZON_HOURS, "an item far above the bot is capped");
    // The night's 353 hours per level at 70-79: one level more than the cap's horizon
    in.level = 75;
    in.itemLevel = 73;
    in.hoursPerLevel = 353.0f;
    Check(GearWorth::HoursWorn(in) == GearWorth::CAP_HORIZON_HOURS, "353 hours per level are capped");
    in.itemLevel = 71;
    Check(GearWorth::HoursWorn(in) == 0.0, "outgrown at 70-79 too");

    // One slot of sixteen improved by a third: about 2 %
    in = Base();
    in.wornScore = 60.0f;
    in.itemScore = 80.0f;
    in.summedScore = 15.0f * 60.0f + 80.0f;
    Check(std::abs(GearWorth::Gain(in) - 0.0204) < 0.001, "one slot of sixteen up by a third is about 2 %");
}

void CheckCeiling()
{
    AuctionRules::CopperWeight const unknown{0.0f, 0.0f};
    AuctionRules::CopperWeight const reserve{2.0f, 2.0f};
    AuctionRules::CopperWeight const flush{2.0f, 0.2f};
    AuctionRules::CopperWeight const broke{2.0f, 6.0f};
    constexpr std::uint32_t worth = 10000;
    Check(GearWorth::CeilingOf(worth, 0, unknown) == worth, "no plan yet: the ceiling is the worth");
    Check(GearWorth::CeilingOf(worth, 0, reserve) == worth, "at the reserve: the ceiling is the worth");
    std::uint32_t const flushCeiling = GearWorth::CeilingOf(worth, 0, flush);
    Check(flushCeiling >= 99999 && flushCeiling <= 100000, "a flush bot pays up to ten times the worth");
    Check(GearWorth::CeilingOf(worth, 0, broke) < worth, "a bot short of gold pays less than the worth");
    std::uint32_t const stocked = GearWorth::CeilingOf(worth, 500, flush);
    Check(stocked >= 499 && stocked <= 500, "a vendor-stocked item: at most the vendor's price");
    Check(GearWorth::CeilingOf(0, 500, flush) == 0, "no worth, no ceiling");
    Check(GearWorth::CeilingOf(WorldTravel::WORTH_PRICELESS - 1, 0, AuctionRules::CopperWeight{2.0f, 0.02f}) ==
              AuctionRules::MAX_LOT_PRICE,
          "a huge ceiling stops at the highest lot price");
    Check(GearWorth::GearLine(7, worth, 0, flush).owner == AuctionRules::LineOwner::Gear, "the line is gear's");
    std::uint64_t mismatch = 0;
    for (std::uint32_t const each : {0u, 1u, 999u, worth, 123456789u})
        for (std::uint32_t const vendor : {0u, 1u, 500u, 50000u})
            for (AuctionRules::CopperWeight const weight : {unknown, reserve, flush, broke})
                mismatch +=
                    GearWorth::CeilingOf(each, vendor, weight) != AuctionRules::BagCeiling(each, vendor, weight);
    Check(mismatch == 0, "the gear ceiling has the bag's shape (AH.5)");
}

// ---- the ladder ----

enum Kind : std::size_t
{
    GREEN_ARMOUR,
    GREEN_WEAPONS,
    RARE_ARMOUR,
    RARE_WEAPONS,
    KIND_COUNT
};
constexpr std::array<char const*, KIND_COUNT> KIND_WORDS = {"green armour", "green weapons", "rare armour",
                                                            "rare weapons"};
constexpr std::array<char const*, KIND_COUNT> KIND_SHORT = {"GA", "GW", "RA", "RW"};

struct Ask
{
    double median{0.0};  // gold, buyout
    double lowerQuartile{0.0};
    std::uint32_t listings{0};  // 0: none listed
};

// The night's listed gear by item level (gear NOTES Facts; nothing of it sold that night)
struct AskBand
{
    char const* itemLevels;
    std::array<Ask, KIND_COUNT> asks;
};

constexpr std::size_t ASK_BAND_COUNT = 7;
constexpr std::array<AskBand, ASK_BAND_COUNT> ASK_BANDS = {{
    {"1-19", {{{0.12, 0.07, 4948}, {0.20, 0.11, 1159}, {0.0, 0.0, 0}, {0.0, 0.0, 0}}}},
    {"20-29", {{{0.50, 0.32, 2058}, {1.48, 1.08, 336}, {0.86, 0.58, 50}, {2.25, 1.61, 47}}}},
    {"30-39", {{{1.87, 1.39, 1870}, {5.12, 3.72, 162}, {3.00, 2.14, 40}, {11.54, 7.59, 34}}}},
    {"40-49", {{{4.46, 3.31, 3112}, {12.38, 10.21, 172}, {7.96, 5.66, 88}, {24.14, 19.26, 72}}}},
    {"50-59", {{{9.95, 7.11, 3448}, {26.54, 20.99, 209}, {16.07, 12.02, 99}, {45.67, 41.14, 109}}}},
    {"60-99", {{{1.91, 0.64, 1001}, {43.25, 31.95, 37}, {24.84, 24.05, 10}, {76.38, 75.89, 2}}}},
    {"100+", {{{95.34, 70.16, 2890}, {261.01, 204.90, 1080}, {172.57, 148.86, 99}, {615.65, 551.32, 19}}}},
}};
constexpr std::size_t NO_ASK_BAND = ASK_BAND_COUNT;

// Night lab5-20261125-175728 by level band (report.txt "leveling" and "money"); the bot's level is the band's middle
struct LadderBand
{
    char const* levels;
    std::uint32_t level;
    float hoursPerLevel;   // 0: none (the cap)
    double incomePerHour;  // gold per bot hour
    std::array<std::size_t, 2> askBands;
    bool gated;  // in the exit's gate, bands 20-29 to 50-59
};

constexpr std::array<LadderBand, 8> LADDER_BANDS = {{
    {"10-19", 15, 1.44f, 0.58, {0, NO_ASK_BAND}, false},
    {"20-29", 25, 3.34f, 0.96, {1, NO_ASK_BAND}, true},
    {"30-39", 35, 4.30f, 2.45, {2, NO_ASK_BAND}, true},
    {"40-49", 45, 5.34f, 4.86, {3, NO_ASK_BAND}, true},
    {"50-59", 55, 6.97f, 9.40, {4, NO_ASK_BAND}, true},
    {"60-69", 65, 11.86f, 13.25, {5, 6}, false},
    {"70-79", 75, 353.0f, 18.13, {6, NO_ASK_BAND}, false},
    {"80", 80, 0.0f, 20.66, {6, NO_ASK_BAND}, false},
}};

constexpr std::array<double, 5> LADDER_GAINS = {0.01, 0.02, 0.03, 0.05, 0.10};

// The median bot's money and reserve in copper by slot band (tests/fixtures/auction-market-night.txt `carried` q2:
// money, and money less spendable)
constexpr std::array<double, WorldTravel::LEVEL_BAND_COUNT> MEDIAN_MONEY = {1834988, 6085113, 15131640, 20931725,
                                                                            25288912};
constexpr std::array<double, WorldTravel::LEVEL_BAND_COUNT> MEDIAN_RESERVE = {34493, 91330, 715424, 1511007, 1609608};

AuctionRules::CopperWeight MedianWeight(std::uint32_t level)
{
    std::uint32_t const band = WorldTravel::LevelBand(level);
    Planner::Snapshot bot;
    bot.level = static_cast<std::uint8_t>(level);
    bot.money = static_cast<std::uint64_t>(MEDIAN_MONEY[band]);
    Planner::Goals::Weights const weights{};
    Planner::Goals::Need const need =
        Planner::Goals::NeedFor(bot, weights, static_cast<std::uint64_t>(MEDIAN_RESERVE[band]),
                                Planner::Goals::BandEarnCopperPerMinute(bot.level));
    return {need.exchange, need.factor};
}

float ConfigEarn(std::uint32_t level)
{
    return static_cast<float>(WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)].EarnCopperPerMinute);
}

float NightEarn(LadderBand const& band)
{
    return static_cast<float>(band.incomePerHour * COPPER_PER_GOLD / WorldTravel::MINUTES_PER_HOUR);
}

std::uint32_t LadderWorth(LadderBand const& band, double gain, float earn)
{
    WorthInput in;
    in.itemScore = static_cast<float>(gain * SCORE_SUM);
    in.wornScore = 0.0f;
    in.summedScore = SCORE_SUM;
    in.level = band.level;
    in.itemLevel = band.level + LADDER_ITEM_LEVEL_AHEAD;
    in.earnCopperPerMinute = earn;
    in.hoursPerLevel = band.hoursPerLevel;
    return GearWorth::Worth(in);
}

std::string Gold(double copper)
{
    std::ostringstream text;
    text << std::fixed << std::setprecision(2) << copper / COPPER_PER_GOLD;
    return text.str();
}

// The kinds listed under a value: "GA m" when the median ask is under it, "GA q" when only the lower quartile is
std::string Under(LadderBand const& band, double copper)
{
    std::string text;
    double const gold = copper / COPPER_PER_GOLD;
    for (std::size_t const askBand : band.askBands)
    {
        if (askBand == NO_ASK_BAND)
            continue;
        for (std::size_t kind = 0; kind < KIND_COUNT; ++kind)
        {
            Ask const& ask = ASK_BANDS[askBand].asks[kind];
            if (!ask.listings || ask.lowerQuartile >= gold)
                continue;
            text += (text.empty() ? "" : ", ") + std::string(KIND_SHORT[kind]) + (ask.median < gold ? " m" : " q");
            if (band.askBands[1] != NO_ASK_BAND)
                text += std::string(" (") + ASK_BANDS[askBand].itemLevels + ")";
        }
    }
    return text.empty() ? "-" : text;
}

// The gated bands whose 5 % worth (or ceiling) is above a listed kind's median or lower-quartile ask
std::string GateHits(bool night, bool ceiling, bool median)
{
    std::string text;
    for (LadderBand const& band : LADDER_BANDS)
    {
        if (!band.gated)
            continue;
        float const earn = night ? NightEarn(band) : ConfigEarn(band.level);
        std::uint32_t const worth = LadderWorth(band, LADDER_GAINS[GATE_GAIN], earn);
        double const value = ceiling ? GearWorth::CeilingOf(worth, 0, MedianWeight(band.level)) : worth;
        double const gold = value / COPPER_PER_GOLD;
        for (std::size_t kind = 0; kind < KIND_COUNT; ++kind)
        {
            Ask const& ask = ASK_BANDS[band.askBands[0]].asks[kind];
            if (ask.listings && (median ? ask.median : ask.lowerQuartile) < gold)
                text += (text.empty() ? "" : ", ") + std::string(band.levels) + " " + KIND_SHORT[kind];
        }
    }
    return text;
}

void PrintLadder()
{
    std::cout << "\n## The gear worth ladder (WG4)\n\n";
    std::cout << "worth = gain x fight share " << GearWorth::FIGHT_SHARE << " x earn rate x hours worn; hours worn = "
              << "(item level + " << GearWorth::OUTGROWN_LEVELS << " - level) x hours per level, at most "
              << GearWorth::CAP_HORIZON_HOURS << " h, and " << GearWorth::CAP_HORIZON_HOURS << " h at level "
              << GearWorth::LEVEL_CAP << ". Each band's bot at the band's middle level with an item "
              << LADDER_ITEM_LEVEL_AHEAD
              << " item levels above it. Config e: the slot band's EarnCopperPerMinute (the rule's input); night: "
                 "the night's income per bot hour. Ceiling: GearWorth::CeilingOf for the slot band's median bot "
                 "(money and reserve from the night's `carried` medians), neutral greed, no vendor. Gold.\n\n";
    std::cout << "| band | level / item level | config e g/h | night g/h | hours/level | hours worn | median bot share "
                 "|\n|---|---|---|---|---|---|---|\n";
    for (LadderBand const& band : LADDER_BANDS)
    {
        WorthInput in;
        in.level = band.level;
        in.itemLevel = band.level + LADDER_ITEM_LEVEL_AHEAD;
        in.hoursPerLevel = band.hoursPerLevel;
        std::cout << "| " << band.levels << " | " << band.level << " / " << in.itemLevel << " | "
                  << Gold(ConfigEarn(band.level) * WorldTravel::MINUTES_PER_HOUR) << " | " << std::fixed
                  << std::setprecision(2) << band.incomePerHour << " | "
                  << (band.hoursPerLevel > 0.0f ? Gold(band.hoursPerLevel * COPPER_PER_GOLD) : std::string("-"))
                  << " | " << std::setprecision(1) << GearWorth::HoursWorn(in) << " | " << std::setprecision(2)
                  << AuctionRules::ShareOf(MedianWeight(band.level)) << " |\n";
    }

    std::cout << "\nUnder: the kinds whose ask is below the value, `m` the median ask, `q` only the lower quartile "
                 "(GA green armour, GW green weapons, RA rare armour, RW rare weapons).\n\n";
    std::cout << "| band | gain | worth (config e) | ceiling | under worth | worth (night) | ceiling | under worth "
                 "|\n|---|---|---|---|---|---|---|---|\n";
    for (LadderBand const& band : LADDER_BANDS)
        for (double const gain : LADDER_GAINS)
        {
            AuctionRules::CopperWeight const weight = MedianWeight(band.level);
            std::uint32_t const config = LadderWorth(band, gain, ConfigEarn(band.level));
            std::uint32_t const night = LadderWorth(band, gain, NightEarn(band));
            std::cout << "| " << band.levels << " | " << std::setprecision(0) << gain * 100.0 << " % | " << Gold(config)
                      << " | " << Gold(GearWorth::CeilingOf(config, 0, weight)) << " | " << Under(band, config) << " | "
                      << Gold(night) << " | " << Gold(GearWorth::CeilingOf(night, 0, weight)) << " | "
                      << Under(band, night) << " |\n";
        }

    std::cout << "\nThe night's asks, buyout median / lower quartile in gold (listings), by item level. Level bands "
                 "to item levels: the same band up to 50-59; 60-69 beside both 60-99 and 100+; 70-79 and 80 beside "
                 "100+.\n\n| item level |"
              << std::setprecision(2);
    for (char const* word : KIND_WORDS)
        std::cout << " " << word << " |";
    std::cout << "\n|---|---|---|---|---|\n";
    for (AskBand const& band : ASK_BANDS)
    {
        std::cout << "| " << band.itemLevels << " |";
        for (Ask const& ask : band.asks)
            if (ask.listings)
                std::cout << " " << ask.median << " / " << ask.lowerQuartile << " (" << ask.listings << ") |";
            else
                std::cout << " none |";
        std::cout << "\n";
    }

    std::cout << "\n### The exit's gate: a listed kind under the worth of a 5 % gain, bands 20-29 to 50-59\n\n";
    for (bool const night : {false, true})
        for (bool const median : {true, false})
        {
            std::string const hits = GateHits(night, false, median);
            std::cout << "- " << (night ? "night income" : "config e (the rule's input)") << ", "
                      << (median ? "median asks" : "lower-quartile asks") << ": "
                      << (hits.empty() ? "FIRES (no kind under the worth)" : "passes: " + hits) << "\n";
        }
    std::cout << "\nFor comparison only (not the gate): the ceiling of the median bot against the asks\n\n";
    for (bool const night : {false, true})
        for (bool const median : {true, false})
        {
            std::string const hits = GateHits(night, true, median);
            std::cout << "- " << (night ? "night income" : "config e") << ", "
                      << (median ? "median asks" : "lower-quartile asks") << ": "
                      << (hits.empty() ? "none under the ceiling" : hits) << "\n";
        }
}
}  // namespace

void CheckHoursPerLevel()
{
    constexpr std::array<std::array<std::uint32_t, 2>, 7> BANDS = {
        {{1, 19}, {20, 29}, {30, 39}, {40, 49}, {50, 59}, {60, 69}, {70, 79}}};
    for (std::size_t i = 0; i < BANDS.size(); ++i)
    {
        float const hours = LADDER_BANDS[i].hoursPerLevel;
        Check(GearWorth::HoursPerLevel(BANDS[i][0]) == hours, "hours: the band's bottom");
        Check(GearWorth::HoursPerLevel(BANDS[i][1]) == hours, "hours: the band's top");
    }
    Check(GearWorth::HoursPerLevel(80) == 0.0f, "hours: none at the cap");
    Check(GearWorth::HoursPerLevel(81) == 0.0f, "hours: none above the cap");
}

// Which vendor items the worth rule decides; a bot that does not keep its possessions buys as before
void CheckRoute()
{
    using GearWorth::Route;
    using GearWorth::RouteOf;

    for (unsigned bits = 0; bits < 32; ++bits)
    {
        GearWorth::RouteInput const in{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0,
                                       (bits & 16) != 0};
        Route const expected = !in.keeper || !in.gear || !in.equipUsage ? Route::Old
                               : in.upgrade && in.goldPrice             ? Route::ByWorth
                                                                        : Route::Never;
        Check(RouteOf(in) == expected, "route: " + std::to_string(bits));
    }
    Check(RouteOf({false, true, true, true, true}) == Route::Old, "route: not a keeper, an upgrade");
    Check(RouteOf({false, true, true, false, true}) == Route::Old, "route: not a keeper, no upgrade");
    Check(RouteOf({true, true, true, false, true}) == Route::Never, "route: a keeper never buys a non-upgrade");
}

// The group loot roll over generated items: the spec enters only through the scores, the bot's level and the band
void CheckRoll()
{
    using GearWorth::RollChoice;
    using GearWorth::RollOf;

    float const itemScores[] = {0.0f, 40.0f, 100.0f, 103.0f, 130.0f, 400.0f};
    float const wornScores[] = {0.0f, 40.0f, 100.0f, 130.0f};
    std::uint32_t const levels[] = {10, 35, 60, 80};
    int const itemLevelAheads[] = {-6, -3, -2, 0, 3};
    for (float const wornScore : wornScores)
        for (std::uint32_t const level : levels)
            for (int const ahead : itemLevelAheads)
            {
                bool neededBelow = false;
                for (float const itemScore : itemScores)
                {
                    WorthInput in = Base();
                    in.itemScore = itemScore;
                    in.wornScore = wornScore;
                    in.level = level;
                    in.itemLevel = static_cast<std::uint32_t>(static_cast<int>(level) + ahead);
                    in.hoursPerLevel = GearWorth::HoursPerLevel(level);
                    std::uint32_t const worth = GearWorth::Worth(in);
                    std::string const at = std::to_string(itemScore) + "/" + std::to_string(wornScore) + " level " +
                                           std::to_string(level) + " ahead " + std::to_string(ahead);

                    for (bool const hasUse : {false, true})
                    {
                        Check(RollOf({false, worth, hasUse}) == (hasUse ? RollChoice::Greed : RollChoice::Pass),
                              "roll: no upgrade is never needed " + at);
                        RollChoice const choice = RollOf({true, worth, hasUse});
                        Check(choice == (worth > 0 ? RollChoice::Need : RollChoice::Greed),
                              "roll: an upgrade is needed exactly when worth something " + at);
                    }

                    bool const needs = RollOf({true, worth, true}) == RollChoice::Need;
                    Check(!needs || itemScore > wornScore, "roll: no gain is never needed " + at);
                    Check(!needs || ahead > -3 || level >= GearWorth::LEVEL_CAP,
                          "roll: an outgrown item is never needed below the cap " + at);
                    Check(needs || !neededBelow, "roll: a higher item score keeps the need " + at);
                    neededBelow = neededBelow || needs;
                }
            }
    Check(RollOf({true, 1, false}) == RollChoice::Need, "roll: the smallest worth is needed");
}

// A set piece's token rolls as the pieces it buys (PvE development WPE42), over generated pieces: an upgrade worth
// something or not, and the units of the token it takes
void CheckTokenRoll()
{
    using GearWorth::RollChoice;
    using GearWorth::TokenRollOf;

    struct Piece
    {
        std::uint32_t units;
        bool upgrade;
    };
    auto const roll = [](std::vector<Piece> const& pieces, std::uint32_t held)
    {
        return TokenRollOf(pieces, held,
                           [](Piece const& piece) { return GearWorth::RollOf({piece.upgrade, piece.upgrade, true}); });
    };

    for (std::uint32_t const units : {1u, 2u, 35u})
        for (std::uint32_t const held : {0u, 1u, 2u, 34u, 35u, 40u})
            for (bool const upgrade : {false, true})
            {
                std::string const at = "units " + std::to_string(units) + " held " + std::to_string(held) +
                                       (upgrade ? " upgrade" : " no upgrade");
                Check(
                    roll({{units, upgrade}}, held) == (upgrade && held < units ? RollChoice::Need : RollChoice::Greed),
                    "token: needed exactly for an upgrade not yet paid for, " + at);
            }
    Check(roll({}, 0) == RollChoice::Greed, "token: a class it buys nothing for greeds");
    Check(roll({{1, false}, {1, true}}, 0) == RollChoice::Need, "token: any of several pieces needs it");
    Check(roll({{1, true}, {2, true}}, 1) == RollChoice::Need, "token: a dearer piece is not yet paid for");
    Check(roll({{1, true}, {2, false}}, 1) == RollChoice::Greed, "token: the paid piece is not needed again");
}

// An empty slot's piece is worn until a better one is likely (PV.3); a worn slot keeps the outgrown rule
void CheckEmptySlot()
{
    using GearWorth::BestBuy;
    using GearWorth::CeilingOf;
    using GearWorth::NO_OFFER;
    using GearWorth::Offer;
    using GearWorth::Worth;

    constexpr std::uint32_t PRICE = 300;
    for (std::uint32_t const level : {5u, 10u, 15u})
        for (std::uint32_t itemLevel = 5; itemLevel <= 10; ++itemLevel)
        {
            std::string const at = "level " + std::to_string(level) + " item level " + std::to_string(itemLevel);
            WorthInput in = Base();
            in.itemScore = 20.0f;
            in.wornScore = 0.0f;
            in.summedScore = 120.0f;
            in.level = level;
            in.itemLevel = itemLevel;
            in.earnCopperPerMinute = 30.0f;
            in.hoursPerLevel = GearWorth::HoursPerLevel(level);

            WorthInput worn = in;
            in.emptySlot = true;
            std::uint32_t const worth = Worth(in);
            std::vector<Offer> const offer = {
                {1, 15, 1u << 15, worth, PRICE, CeilingOf(worth, PRICE, AuctionRules::CopperWeight{})}};
            Check(BestBuy(offer, 0, PRICE) == 0, "empty: bought within the money, " + at);
            Check(BestBuy(offer, 0, PRICE - 1) == NO_OFFER, "empty: not beyond the money, " + at);

            bool const outgrown = itemLevel + 3 <= level;
            Check((Worth(worn) == 0) == outgrown, "empty: a worn slot keeps today's answer, " + at);
            Check(!outgrown || Worth(worn) == 0, "empty: a worn slot refuses an outgrown piece, " + at);
            Check(worth >= Worth(worn), "empty: the floor never lowers a worth, " + at);

            WorthInput fresh = in;
            fresh.emptySlot = false;
            fresh.itemLevel = level;
            Check(!outgrown || worth == Worth(fresh),
                  "empty: an outgrown piece counts as one at the bot's level, " + at);
        }
}

void CheckChoice()
{
    using GearWorth::BestBuy;
    using GearWorth::NO_OFFER;
    using GearWorth::Offer;
    using GearWorth::Refusals;

    constexpr std::uint8_t HEAD = 0;
    constexpr std::uint8_t MAIN = 15;
    constexpr std::uint8_t OFF = 16;
    auto const make = [](std::uint32_t item, std::uint8_t slot, std::uint32_t worth, std::uint32_t price,
                         std::uint32_t ceiling) { return Offer{item, slot, 1u << slot, worth, price, ceiling}; };

    std::vector<Offer> const one = {make(1, HEAD, 1000, 400, 1000)};
    Check(BestBuy(one, 0, 400) == 0, "choice: bought with exactly the price spendable");
    Check(BestBuy(one, 0, 399) == NO_OFFER, "choice: one copper short");
    Check(Refusals(one, 0, 0).size() == 1 && Refusals(one, 0, 0)[0].noGold, "choice: short of gold is no_gold");
    Check(BestBuy(one, 1u << HEAD, 400) == NO_OFFER, "choice: the slot is filled");
    Check(Refusals(one, 1u << HEAD, 0).empty(), "choice: a filled slot has no refusal");
    Check(Refusals(one, 0, 1u << HEAD).empty(), "choice: a slot is refused once");

    std::vector<Offer> const dear = {make(1, HEAD, 1000, 1001, 1000)};
    Check(BestBuy(dear, 0, 1000000) == NO_OFFER, "choice: above the ceiling");
    Check(Refusals(dear, 0, 0).size() == 1 && !Refusals(dear, 0, 0)[0].noGold, "choice: dearer is over_worth");

    std::vector<Offer> const flush = {make(1, HEAD, 1000, 1500, 2000)};
    Check(BestBuy(flush, 0, 1500) == 0, "choice: above the worth, within the ceiling");

    std::vector<Offer> const worthless = {make(1, HEAD, 0, 10, 0)};
    Check(BestBuy(worthless, 0, 1000) == NO_OFFER, "choice: worth 0 is not bought");
    Check(Refusals(worthless, 0, 0).size() == 1 && !Refusals(worthless, 0, 0)[0].noGold,
          "choice: worth 0 is over_worth");

    // The better surplus is unaffordable, the cheaper second is bought
    std::vector<Offer> const two = {make(1, HEAD, 5000, 2000, 5000), make(2, HEAD, 900, 500, 900)};
    Check(BestBuy(two, 0, 2000) == 0, "choice: the best surplus");
    Check(BestBuy(two, 0, 600) == 1, "choice: the cheaper second");

    // One refusal per slot: an offer within its ceiling before a dearer one of any surplus
    std::vector<Offer> const mixed = {make(1, HEAD, 3000, 3100, 3000), make(2, HEAD, 900, 800, 900),
                                      make(3, HEAD, 2000, 1000, 2000), make(4, MAIN, 10, 500, 10),
                                      make(5, MAIN, 400, 500, 400)};
    auto const refusals = Refusals(mixed, 0, 0);
    Check(refusals.size() == 2, "choice: one refusal per slot");
    Check(refusals.size() == 2 && refusals[0].offer == 2 && refusals[0].noGold, "choice: no_gold names the best");
    Check(refusals.size() == 2 && refusals[1].offer == 4 && !refusals[1].noGold, "choice: over_worth names the best");

    // A two-hander fills both hands: not bought once either is filled
    std::vector<Offer> const hands = {{7, MAIN, (1u << MAIN) | (1u << OFF), 1000, 100, 1000}};
    Check(BestBuy(hands, 1u << OFF, 1000) == NO_OFFER, "choice: a filled off hand blocks a two-hander");
    Check(BestBuy(hands, 1u << HEAD, 1000) == 0, "choice: another slot blocks nothing");

    Check(BestBuy({}, 0, 1000) == NO_OFFER && Refusals({}, 0, 0).empty(), "choice: nothing offered");
}

// Gear lines at the auctioneer (WG7): one pick per slot, the wear rule asked in the slot's order
void CheckPick()
{
    using GearWorth::Offer;
    using GearWorth::PickPerSlot;
    using Picks = std::vector<std::size_t>;

    constexpr std::uint8_t HEAD = 0;
    constexpr std::uint8_t LEGS = 6;
    auto const make = [](std::uint32_t item, std::uint8_t slot, std::uint32_t worth, std::uint32_t price,
                         std::uint32_t ceiling) { return Offer{item, slot, 1u << slot, worth, price, ceiling}; };
    auto const all = [](std::size_t) { return true; };

    std::vector<Offer> const same = {make(1, HEAD, 1000, 400, 1000), make(2, HEAD, 1200, 600, 1200),
                                     make(3, HEAD, 900, 100, 900)};
    Check(PickPerSlot(same, 100000, all) == Picks{2}, "pick: one per slot, the largest surplus");

    std::vector<Offer> const tie = {make(1, HEAD, 1500, 1000, 1500), make(2, HEAD, 1000, 500, 1000)};
    Check(PickPerSlot(tie, 100000, all) == Picks{1}, "pick: equal surplus goes to the cheaper");

    // A poor suffix cheap, a good suffix dearer: the larger worth above price wins
    std::vector<Offer> const suffix = {make(1, HEAD, 600, 200, 600), make(1, HEAD, 2000, 900, 2000)};
    Check(PickPerSlot(suffix, 100000, all) == Picks{1}, "pick: the good suffix when its surplus is larger");

    std::vector<Offer> const dear = {make(1, HEAD, 5000, 2000, 5000), make(2, HEAD, 900, 500, 900)};
    Check(PickPerSlot(dear, 600, all) == Picks{1}, "pick: an affordable offer before a larger unaffordable one");
    std::vector<Offer> const over = {make(1, HEAD, 5000, 1000, 800), make(2, HEAD, 900, 500, 900)};
    Check(PickPerSlot(over, 100000, all) == Picks{1}, "pick: within the ceiling before a larger over it");
    Check(PickPerSlot(dear, 100, all) == Picks{0}, "pick: none buyable keeps the slot's largest surplus");

    std::vector<std::size_t> asked;
    auto const refuseFirst = [&](std::size_t i)
    {
        asked.push_back(i);
        return i != 2;
    };
    Check(PickPerSlot(same, 100000, refuseFirst) == Picks{0}, "pick: a refusal falls to the next");
    Check(asked == Picks{2, 0}, "pick: not asked past the first yes");
    Check(PickPerSlot(same, 100000, [](std::size_t) { return false; }).empty(), "pick: every offer refused");

    std::vector<Offer> const slots = {make(1, HEAD, 1000, 900, 1000), make(2, LEGS, 3000, 1000, 3000),
                                      make(3, HEAD, 1100, 950, 1100)};
    Check(PickPerSlot(slots, 100000, all) == Picks{1, 2}, "pick: two slots by surplus");

    std::vector<Offer> const worthless = {make(1, HEAD, 0, 0, 0), make(2, LEGS, 500, 100, 500)};
    Check(PickPerSlot(worthless, 100000, all) == Picks{1}, "pick: worth 0 dropped");
    Check(PickPerSlot({}, 100000, all).empty(), "pick: nothing listed");
}

// The selection before EC65, one pick per replaced slot alone: the negative control of CheckPickHands
std::vector<std::size_t> PickByReplacedSlot(std::vector<GearWorth::Offer> const& offers, std::uint64_t spendable)
{
    auto const fits = [&](GearWorth::Offer const& offer)
    { return offer.price <= offer.ceiling && offer.price <= spendable; };

    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < offers.size(); ++i)
        if (offers[i].worth)
            order.push_back(i);
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b)
                     {
                         if (fits(offers[a]) != fits(offers[b]))
                             return fits(offers[a]);
                         if (GearWorth::Surplus(offers[a]) != GearWorth::Surplus(offers[b]))
                             return GearWorth::Surplus(offers[a]) > GearWorth::Surplus(offers[b]);
                         return offers[a].price < offers[b].price;
                     });

    std::vector<std::size_t> picks;
    std::uint32_t picked = 0;
    for (std::size_t const i : order)
        if (!(picked & (1u << offers[i].slot)))
        {
            picked |= 1u << offers[i].slot;
            picks.push_back(i);
        }
    return picks;
}

// One visit never buys two pieces that need the same slot (EC65): a two-hander fills both hands
void CheckPickHands()
{
    using GearWorth::Offer;
    using GearWorth::PickPerSlot;
    using Picks = std::vector<std::size_t>;

    constexpr std::uint8_t HEAD = 0;
    constexpr std::uint8_t MAIN_HAND = 15;
    constexpr std::uint8_t OFF_HAND = GearWorth::SLOT_OFF_HAND;
    constexpr std::uint32_t BOTH = (1u << MAIN_HAND) | (1u << OFF_HAND);
    auto const all = [](std::size_t) { return true; };
    Offer const twoHander{1, MAIN_HAND, BOTH, 3000, 1000, 3000};
    Offer const shield{2, OFF_HAND, 1u << OFF_HAND, 1500, 500, 1500};
    Offer const sword{3, MAIN_HAND, 1u << MAIN_HAND, 2000, 1000, 2000};

    Check(PickPerSlot({twoHander, shield}, 100000, all) == Picks{0}, "hands: the two-hander's surplus is larger");
    Check(PickPerSlot({shield, twoHander}, 100000, all) == Picks{1}, "hands: the two-hander's, listed last");
    Offer bigShield = shield;
    bigShield.worth = bigShield.ceiling = 9000;
    Check(PickPerSlot({twoHander, bigShield}, 100000, all) == Picks{1}, "hands: the shield's surplus is larger");
    Check(PickPerSlot({bigShield, twoHander}, 100000, all) == Picks{0}, "hands: the shield's, listed first");
    Check(PickPerSlot({sword, shield}, 100000, all) == Picks{1, 0}, "hands: a one-hander and a shield");
    Check(PickPerSlot({twoHander, shield}, 700, all) == Picks{1}, "hands: a two-hander beyond the gold");
    Check(PickPerSlot({twoHander, shield}, 100, all) == Picks{0, 1}, "hands: unpayable picks block nothing");

    std::vector<std::size_t> asked;
    PickPerSlot({twoHander, shield}, 100000,
                [&](std::size_t i)
                {
                    asked.push_back(i);
                    return true;
                });
    Check(asked == Picks{0}, "hands: a filled slot's offer is not asked about");
    Check(PickPerSlot({twoHander, shield}, 100000, [](std::size_t i) { return i != 0; }) == Picks{1},
          "hands: a refused two-hander fills nothing");

    // Random offers of a head and both hands: no two payable picks have a common slot
    constexpr std::uint32_t SEED = 6501;
    std::mt19937 rng(SEED);
    auto const draw = [&](std::uint32_t from, std::uint32_t to)
    { return std::uniform_int_distribution<std::uint32_t>(from, to)(rng); };
    std::array<Offer, 5> const kinds = {Offer{1, MAIN_HAND, BOTH}, Offer{2, OFF_HAND, 1u << OFF_HAND},
                                        Offer{3, MAIN_HAND, 1u << MAIN_HAND}, Offer{4, MAIN_HAND, 1u << OFF_HAND},
                                        Offer{5, HEAD, 1u << HEAD}};
    std::size_t clashes = 0;
    std::size_t oldClashes = 0;
    for (std::size_t round = 0; round < 20000; ++round)
    {
        std::vector<Offer> offers;
        for (std::uint32_t n = draw(1, 6); n; --n)
        {
            Offer offer = kinds[draw(0, kinds.size() - 1)];
            offer.worth = draw(1, 3000);
            offer.price = draw(1, 3000);
            offer.ceiling = draw(1, 3000);
            offers.push_back(offer);
        }
        std::uint64_t const spendable = draw(0, 3000);
        auto const clash = [&](Picks const& picks)
        {
            std::uint32_t filled = 0;
            for (std::size_t const i : picks)
            {
                if (offers[i].price > offers[i].ceiling || offers[i].price > spendable)
                    continue;
                if (offers[i].slots & filled)
                    return true;
                filled |= offers[i].slots;
            }
            return false;
        };
        clashes += clash(PickPerSlot(offers, spendable, all));
        oldClashes += clash(PickByReplacedSlot(offers, spendable));
    }
    std::cout << "pick: seed " << SEED << ", clashes " << clashes << ", old rule " << oldClashes << '\n';
    Check(!clashes, "hands: random offers never give two payable picks with a common slot");
    Check(oldClashes > 0, "hands: control, the old rule does");
}

void CheckNoOfferSlot()
{
    using GearWorth::NoOfferSlots;
    using GearWorth::WornSlot;
    using Slots = std::vector<std::uint8_t>;
    using Worn = std::array<WornSlot, GearWorth::EQUIPMENT_SLOTS>;

    Worn full;
    for (WornSlot& slot : full)
        slot = {true, 50};
    Check(NoOfferSlots(full, 0).empty(), "no_offer: all equal, none lags");
    Worn gap = full;
    gap[9] = {};
    gap[2].itemLevel = 10;
    Check(NoOfferSlots(gap, 0) == Slots{2, 9}, "no_offer: every empty and every lagging slot, in slot order");
    Worn low = full;
    low[7].itemLevel = 20;
    low[12].itemLevel = 20;
    Check(NoOfferSlots(low, 0) == Slots{7, 12}, "no_offer: all the lagging slots, not only the first");
    Check(NoOfferSlots(low, 1u << 7) == Slots{12}, "no_offer: a blocked slot is left out");

    Worn bare = full;
    bare[GearWorth::SLOT_SHIRT] = {};
    bare[GearWorth::SLOT_TABARD] = {};
    bare[GearWorth::SLOT_OFF_HAND] = {};
    bare[4].itemLevel = 30;
    Check(NoOfferSlots(bare, 1u << GearWorth::SLOT_OFF_HAND) == Slots{4},
          "no_offer: never shirt, tabard, blocked off hand");
    Check(NoOfferSlots(bare, 0) == Slots{4, GearWorth::SLOT_OFF_HAND}, "no_offer: an unblocked empty off hand");
    Check(NoOfferSlots(full, 0x7FFFFu).empty(), "no_offer: none fillable");

    Check(GearWorth::BuysNoGear(0), "gate: nothing spendable buys no gear");
    Check(!GearWorth::BuysNoGear(1), "gate: a copper is spendable, the listings are walked");
}

// ---- scrolls (profession coverage WPC36, ScrollWorthRules.h) ----

namespace
{
constexpr std::uint8_t SLOT_CHEST = 4;
constexpr std::uint8_t SLOT_WRISTS = 8;
constexpr std::uint8_t SLOT_MAIN_HAND = 15;
// The table's gear score model [E]: everything worn scores as stat points, 14 pieces of the bot's level at 0.45 stat
// points per item level (a classic green's budget), and an enchant scores its stat points. Live bots read gear's
// StatsWeightCalculator scores instead; the model only places the printed worths
constexpr float WORN_PIECES = 14.0f;
constexpr float STAT_PER_ITEM_LEVEL = 0.45f;
constexpr std::uint32_t FRESH_AHEAD = 2;     // a piece just put on: item level 2 above the bot (gear NOTES Facts)
constexpr std::uint32_t OLD_BEHIND = 2;      // a piece about to be outgrown: 2 below the bot
constexpr std::uint32_t SCROLL_ASK = 300;    // copper: the lab's scroll asks after WPC35d (245 to 300)
constexpr std::uint32_t ENCHANT_ID = 41;     // Minor Health, as a stand-in id
constexpr std::uint32_t OTHER_ENCHANT = 66;  // another enchant on the piece

ScrollWorth::Bot ScrollBot(std::uint32_t level)
{
    ScrollWorth::Bot bot;
    bot.summedScore = WORN_PIECES * STAT_PER_ITEM_LEVEL * static_cast<float>(level);
    bot.level = level;
    bot.earnCopperPerMinute = ConfigEarn(level);
    bot.hoursPerLevel = GearWorth::HoursPerLevel(level);
    return bot;
}

ScrollWorth::Piece ScrollPiece(std::uint8_t slot, std::uint32_t itemLevel, float score, std::uint32_t present = 0,
                               float presentScore = 0.0f)
{
    ScrollWorth::Piece piece;
    piece.piece.slot = slot;
    piece.piece.fits = true;
    piece.piece.level = itemLevel;
    piece.piece.present = present;
    piece.piece.presentScore = presentScore;
    piece.piece.score = score;
    piece.itemLevel = itemLevel;
    return piece;
}

void CheckScroll()
{
    using ScrollWorth::WorthOn;
    EnchantRules::Enchant const enchant{ENCHANT_ID, 0, false};
    ScrollWorth::Bot const bot = ScrollBot(30);
    ScrollWorth::Piece const bare = ScrollPiece(SLOT_WRISTS, 32, 5.0f);
    std::uint32_t const fresh = WorthOn(bare, enchant, bot);
    Check(fresh > 0, "scroll: an enchant on a bare piece worn for a while has a worth");

    // Never over a better enchant, an equal one or the same one
    ScrollWorth::Piece const better = ScrollPiece(SLOT_WRISTS, 32, 5.0f, OTHER_ENCHANT, 6.0f);
    Check(WorthOn(better, enchant, bot) == 0, "scroll: over a better enchant, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 32, 5.0f, OTHER_ENCHANT, 5.0f), enchant, bot) == 0,
          "scroll: over an equal enchant, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 32, 5.0f, ENCHANT_ID, 0.0f), enchant, bot) == 0,
          "scroll: over the same enchant, 0");
    // Negative control: gear's rule alone, reading the enchanted piece as bare, pays for the worse enchant
    GearWorth::WorthInput naive = ScrollWorth::InputOf(better, bot);
    naive.wornScore = 0.0f;
    Check(GearWorth::Worth(naive) > 0, "control: without the present enchant the worse enchant has a worth");
    std::uint32_t const weaker = WorthOn(ScrollPiece(SLOT_WRISTS, 32, 5.0f, OTHER_ENCHANT, 2.0f), enchant, bot);
    Check(weaker > 0 && weaker < fresh, "scroll: over a weaker enchant, only the difference");

    // The piece's horizon: outgrown pays nothing below the cap, a fresher piece more
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 27, 5.0f), enchant, bot) == 0, "scroll: an outgrown piece, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 29, 5.0f), enchant, bot) < fresh, "scroll: an older piece pays less");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 27, 5.0f), enchant, ScrollBot(80)) > 0,
          "scroll: at the cap even an old piece is worn the cap's horizon");

    // The enchant rule's gates
    Check(WorthOn(bare, {ENCHANT_ID, 35, false}, bot) == 0, "scroll: a piece below the spell's level, 0");
    Check(WorthOn(bare, {ENCHANT_ID, 35, true}, bot) == fresh, "scroll: any level, the same worth");
    ScrollWorth::Piece unfit = bare;
    unfit.piece.fits = false;
    Check(WorthOn(unfit, enchant, bot) == 0, "scroll: a piece the spell does not fit, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 32, 0.0f), enchant, bot) == 0, "scroll: a score of 0, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 32, -3.0f), enchant, bot) == 0, "scroll: a negative score, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 32, NOT_A_NUMBER), enchant, bot) == 0, "scroll: a score not a number, 0");
    Check(WorthOn(ScrollPiece(SLOT_WRISTS, 32, INFINITE), enchant, bot) == 0, "scroll: an infinite score, 0");

    // A bot near the cap pays more than a levelling bot for the same share of its gear
    std::uint32_t previous = 0;
    std::uint32_t falls = 0;
    for (LadderBand const& band : LADDER_BANDS)
    {
        ScrollWorth::Bot const at = ScrollBot(band.level);
        std::uint32_t const worth =
            WorthOn(ScrollPiece(SLOT_CHEST, band.level + FRESH_AHEAD, 0.02f * at.summedScore), enchant, at);
        falls += worth < previous ? 1 : 0;
        previous = worth;
    }
    std::uint32_t const levelling =
        WorthOn(ScrollPiece(SLOT_CHEST, 15 + FRESH_AHEAD, 0.02f * ScrollBot(15).summedScore), enchant, ScrollBot(15));
    Check(falls == 0 && previous > levelling, "scroll: the worth of a 2 % gain rises with the band to the cap");

    // The piece: the one worth most; another fitting piece when the first was replaced; none back to the market
    std::vector<ScrollWorth::Piece> hands = {ScrollPiece(SLOT_MAIN_HAND, 29, 5.0f),
                                             ScrollPiece(SLOT_MAIN_HAND + 1, 32, 5.0f)};
    ScrollWorth::Target const both = ScrollWorth::Best(hands, enchant, bot);
    Check(both.piece == 1 && both.worth == WorthOn(hands[1], enchant, bot), "scroll: the fresher of two pieces");
    std::optional<std::size_t> const first = EnchantRules::PieceFor({hands[0].piece, hands[1].piece}, enchant);
    Check(first && *first == 0, "control: the cast's rule takes the first bare piece, the older one");
    hands[1] = ScrollPiece(SLOT_MAIN_HAND + 1, 33, 5.0f, OTHER_ENCHANT, 7.0f);
    Check(ScrollWorth::Best(hands, enchant, bot).piece == 0, "scroll: its piece replaced, another fitting piece");
    hands[0] = ScrollPiece(SLOT_MAIN_HAND, 33, 5.0f, OTHER_ENCHANT, 8.0f);
    ScrollWorth::Target const none = ScrollWorth::Best(hands, enchant, bot);
    Check(none.piece == ScrollWorth::NO_PIECE && none.worth == 0, "scroll: no piece takes it, worth 0");
    Check(ScrollWorth::Best({}, enchant, bot).piece == ScrollWorth::NO_PIECE, "scroll: nothing worn, no piece");

    // Never above its worth in the bot's own value: the ceiling at the bot's share is the worth, and a dearer lot is
    // never picked
    std::uint64_t over = 0;
    for (AuctionRules::CopperWeight const weight :
         {AuctionRules::CopperWeight{0.0f, 0.0f}, AuctionRules::CopperWeight{2.0f, 2.0f},
          AuctionRules::CopperWeight{2.0f, 0.2f}, AuctionRules::CopperWeight{2.0f, 6.0f}})
        for (std::uint32_t const worth : {1u, 99u, 300u, 12345u, 999999u})
        {
            double const valued = static_cast<double>(GearWorth::CeilingOf(worth, 0, weight)) *
                                  static_cast<double>(AuctionRules::PriceShare(weight));
            over += valued > static_cast<double>(worth) + 1.0 ? 1 : 0;
        }
    Check(over == 0, "scroll: the ceiling at the bot's share never above the worth");

    AuctionRules::CopperWeight const reserve{2.0f, 2.0f};
    std::vector<GearWorth::Offer> const offers = {ScrollWorth::OfferOf(1, SLOT_WRISTS, 1000, 400, reserve),
                                                  ScrollWorth::OfferOf(2, SLOT_CHEST, 9000, 9100, reserve),
                                                  ScrollWorth::OfferOf(3, SLOT_CHEST, 2000, 1000, reserve)};
    Check(ScrollWorth::Pick(offers, 100000) == 2, "scroll pick: the most worth above its price");
    Check(ScrollWorth::Pick(offers, 900) == 0, "scroll pick: within the spendable gold");
    Check(ScrollWorth::Pick(offers, 300) == GearWorth::NO_OFFER, "scroll pick: none affordable");
    Check(ScrollWorth::Pick({offers[1]}, 100000) == GearWorth::NO_OFFER, "scroll pick: never above its ceiling");

    // The visit's line (WPC36b): Pick's offer; without one the offer of the most worth, whose line the buy step skips
    // with its reason (the ceiling, the gold) and so writes the row a scroll worth something leaves; never one
    // without offers
    Check(ScrollWorth::Choose(offers, 100000) == 2, "scroll line: the pick when there is one");
    Check(ScrollWorth::Choose(offers, 300) == 1, "scroll line: none affordable, the offer of the most worth");
    Check(ScrollWorth::Choose({offers[1]}, 100000) == 0, "scroll line: over its ceiling, still the line to skip");
    Check(ScrollWorth::Pick({offers[1]}, 100000) == GearWorth::NO_OFFER,
          "control: Pick alone leaves an over-ceiling scroll without a line, so without a row");
    Check(ScrollWorth::Choose({}, 100000) == GearWorth::NO_OFFER, "scroll line: no offers, no line");
    Check(AuctionRules::CeilingOf(GearWorth::GearLine(2, 9000, 0, reserve)) == offers[1].ceiling,
          "scroll line: the line's ceiling is the offer's, so the buy step refuses what Pick refused");

    // VL22: a stored PvP set's offers after the worn pieces'
    std::vector<GearWorth::Offer> const setOffers = {ScrollWorth::OfferOf(4, SLOT_CHEST, 5000, 200, reserve),
                                                     ScrollWorth::OfferOf(5, SLOT_CHEST, 8000, 100, reserve)};
    auto const is = [](ScrollWorth::Ordered const& got, bool stored, std::size_t offer)
    { return got.offer == offer && (offer == GearWorth::NO_OFFER || got.stored == stored); };
    Check(is(ScrollWorth::PickInOrder(offers, setOffers, 100000), false, 2),
          "order: a worn piece's upgrade first, though a set piece's is worth more above its price");
    Check(is(ScrollWorth::PickInOrder({offers[1]}, setOffers, 100000), true, 1),
          "order: no worn piece's upgrade worth its price, the set's");
    Check(is(ScrollWorth::PickInOrder({}, setOffers, 100000), true, 1), "order: nothing for a worn piece, the set's");
    Check(is(ScrollWorth::PickInOrder(offers, setOffers, 300), true, GearWorth::NO_OFFER),
          "order: gold short for a worn piece's upgrade, the set's waits");
    Check(is(ScrollWorth::PickInOrder({}, setOffers, 300), true, 1), "control: that gold buys the set's");
    Check(is(ScrollWorth::ChooseInOrder(offers, setOffers, 300), false, 1),
          "order: the line that is not bought is the worn piece's");
    for (std::uint64_t const gold : {0u, 300u, 900u, 100000u})
        Check(ScrollWorth::ChooseInOrder(offers, {}, gold).offer == ScrollWorth::Choose(offers, gold) &&
                  ScrollWorth::PickInOrder(offers, {}, gold).offer == ScrollWorth::Pick(offers, gold),
              "order: a bot without a set buys as before, gold " + std::to_string(gold));

    // Put on or kept: against what the market pays
    Check(!ScrollWorth::Applies(0, 0, reserve), "apply: no worth, kept");
    Check(ScrollWorth::Applies(10, 0, reserve), "apply: no market price, any worth");
    Check(ScrollWorth::Applies(300, 300, reserve), "apply: worth the market price");
    Check(!ScrollWorth::Applies(299, 300, reserve), "apply: worth less than it sells for, kept as stock");
}

// ---- a scroll's worth beyond time (economy 2 ED2a, ScrollWorth::ValueOf) ----
AuctionRules::BuyLine ScrollLine(ScrollWorth::Value const& value, AuctionRules::CopperWeight weight)
{
    return GearWorth::GearLine(1, value.worth, value.bound, weight);
}

// The share of the spendable gold as the plan words it, written apart from the rule
double ShareOfPurse(double gain, std::uint64_t spendable)
{
    return ScrollWorth::SPEND_SHARE * static_cast<double>(spendable) * std::min(gain / ScrollWorth::FULL_GAIN, 1.0);
}

// The night's median level 20 to 39 bot has this much above its reserve
constexpr std::uint64_t MEDIAN_SPENDABLE = static_cast<std::uint64_t>(MEDIAN_MONEY[1] - MEDIAN_RESERVE[1]);

struct Purse
{
    std::uint64_t spendable;
    AuctionRules::CopperWeight weight;
};

// A bot with this much above its band's median reserve
Purse PurseOf(std::uint32_t level, std::uint64_t spendable)
{
    std::uint32_t const band = WorldTravel::LevelBand(level);
    std::uint64_t const reserve = static_cast<std::uint64_t>(MEDIAN_RESERVE[band]);
    Planner::Snapshot bot;
    bot.level = static_cast<std::uint8_t>(level);
    bot.money = reserve + spendable;
    Planner::Goals::Need const need = Planner::Goals::NeedFor(bot, Planner::Goals::Weights{}, reserve,
                                                              Planner::Goals::BandEarnCopperPerMinute(bot.level));
    return {spendable, {need.exchange, need.factor}};
}

ScrollWorth::Bot WithPurse(ScrollWorth::Bot bot, Purse const& purse)
{
    bot.spendable = purse.spendable;
    bot.priceShare = AuctionRules::PriceShare(purse.weight);
    return bot;
}

void CheckScrollShare()
{
    using AuctionRules::CeilingOf;
    using AuctionRules::DrawnLine;
    EnchantRules::Enchant const enchant{ENCHANT_ID, 0, false};

    // The median level 25 bot of the night pays beyond time; without gold to spend, as before
    Purse const rich = PurseOf(25, MEDIAN_SPENDABLE);
    ScrollWorth::Piece const fresh = ScrollPiece(SLOT_WRISTS, 25 + FRESH_AHEAD, 3.0f);
    ScrollWorth::Value const before = ScrollWorth::ValueOn(fresh, enchant, ScrollBot(25));
    ScrollWorth::Value const beyond = ScrollWorth::ValueOn(fresh, enchant, WithPurse(ScrollBot(25), rich));
    Check(CeilingOf(ScrollLine(beyond, rich.weight)) > CeilingOf(ScrollLine(before, rich.weight)) && beyond.bound,
          "share: a level 25 bot with the median purse pays more than the time a scroll saves");
    Check(before.worth && !before.bound && before.worth == GearWorth::Worth(ScrollWorth::InputOf(fresh, ScrollBot(25))),
          "share: nothing spendable, the time worth");

    // What gives nothing gives nothing at any purse
    std::uint32_t paid = 0;
    for (std::uint64_t const spendable : {std::uint64_t{0}, std::uint64_t{5000}, std::uint64_t{100000000}})
    {
        ScrollWorth::Bot const bot = WithPurse(ScrollBot(25), PurseOf(25, spendable));
        for (ScrollWorth::Piece const& piece :
             {ScrollPiece(SLOT_WRISTS, 22, 3.0f), ScrollPiece(SLOT_WRISTS, 10, 3.0f),
              ScrollPiece(SLOT_WRISTS, 27, 3.0f, OTHER_ENCHANT, 3.0f),
              ScrollPiece(SLOT_WRISTS, 27, 3.0f, OTHER_ENCHANT, 9.0f), ScrollPiece(SLOT_WRISTS, 27, 3.0f, ENCHANT_ID),
              ScrollPiece(SLOT_WRISTS, 27, 0.0f), ScrollPiece(SLOT_WRISTS, 27, NOT_A_NUMBER),
              ScrollPiece(SLOT_WRISTS, 27, INFINITE)})
            paid += ScrollWorth::ValueOn(piece, enchant, bot).worth ? 1 : 0;
    }
    Check(paid == 0, "share: an outgrown piece, an equal or better enchant and no gain stay worth 0 (" +
                         std::to_string(paid) + " paid)");
    ScrollWorth::Bot broken = WithPurse(ScrollBot(25), rich);
    broken.priceShare = NOT_A_NUMBER;
    Check(ScrollWorth::ValueOn(fresh, enchant, broken).worth == before.worth,
          "share: a price share that is no number leaves the time worth");

    // Two pieces at one share: the piece worn longer
    std::vector<ScrollWorth::Piece> const hands = {ScrollPiece(SLOT_MAIN_HAND, 24, 3.0f),
                                                   ScrollPiece(SLOT_MAIN_HAND + 1, 27, 3.0f)};
    ScrollWorth::Target const target =
        ScrollWorth::Best(hands, enchant, WithPurse(ScrollBot(25), PurseOf(25, 9000000)));
    Check(target.piece == 1 && target.bound, "share: of two pieces at the same share, the one worn longer");
    GearWorth::Offer const offer = ScrollWorth::OfferOf(1, SLOT_WRISTS, beyond.worth, 1, rich.weight, beyond.bound);
    Check(offer.ceiling == CeilingOf(ScrollLine(beyond, rich.weight)) && offer.bound == beyond.bound,
          "share: a listed scroll's ceiling is its line's");

    // Random bots: rising gains on one piece and purse
    constexpr int BOTS = 20000;
    constexpr int GAINS = 12;
    // a time worth is cut to whole copper, and its price is that over the share
    auto const rounding = [](AuctionRules::CopperWeight weight)
    { return static_cast<std::uint64_t>(std::ceil(1.0 / AuctionRules::PriceShare(weight))) + 1; };
    std::mt19937 rng(2);
    auto const real = [&rng](double low, double high)
    { return std::uniform_real_distribution<double>(low, high)(rng); };
    std::uint64_t over = 0;
    std::uint64_t overUnbound = 0;
    std::uint64_t falls = 0;
    std::uint64_t fallsCut = 0;
    std::uint64_t underUnlifted = 0;
    std::uint64_t beyondTime = 0;
    std::uint64_t changed = 0;
    for (int i = 0; i < BOTS; ++i)
    {
        std::uint32_t const level = 1 + rng() % 80;
        ScrollWorth::Bot const plain = ScrollBot(level);
        // short of gold to flush: the need factor over the neutral exchange from 0.05 to 20
        Purse const purse{static_cast<std::uint64_t>(std::pow(10.0, real(0.0, 8.0))),
                          {2.0f, static_cast<float>(2.0 * std::pow(20.0, real(-1.0, 1.0)))}};
        ScrollWorth::Bot const bot = WithPurse(plain, purse);
        std::uint32_t const itemLevel = level + rng() % 12;
        std::uint64_t last = 0;
        std::uint64_t lastCut = 0;
        double gain = 0.0;
        for (int step = 0; step < GAINS; ++step)
        {
            gain += real(0.0, 0.015);
            float const points = static_cast<float>(gain / (1.0 - gain) * plain.summedScore);
            ScrollWorth::Piece const piece = ScrollPiece(SLOT_CHEST, itemLevel, points);
            ScrollWorth::Value const value = ScrollWorth::ValueOn(piece, enchant, bot);
            ScrollWorth::Value const today = ScrollWorth::ValueOn(piece, enchant, plain);
            double const share = ShareOfPurse(GearWorth::Gain(ScrollWorth::InputOf(piece, bot)), purse.spendable);
            double const draw = real(0.5, 2.0);
            double const most = std::max(
                static_cast<double>(CeilingOf(DrawnLine(ScrollLine(today, purse.weight), draw))), std::floor(share));
            over += static_cast<double>(CeilingOf(DrawnLine(ScrollLine(value, purse.weight), draw))) > most ? 1 : 0;
            ScrollWorth::Value unbound = value;
            unbound.bound = 0;
            overUnbound +=
                static_cast<double>(CeilingOf(DrawnLine(ScrollLine(unbound, purse.weight), draw))) > most + 1.0 ? 1 : 0;

            std::uint64_t const ceiling = CeilingOf(ScrollLine(value, purse.weight));
            falls += ceiling + rounding(purse.weight) < last ? 1 : 0;
            last = ceiling;
            std::uint64_t const time = CeilingOf(ScrollLine(today, purse.weight));
            beyondTime += ceiling > time ? 1 : 0;
            changed += ceiling < time ? 1 : 0;
            // the controls: the share as a top-up of the gains under the full one alone; the plain larger of the two
            // copper sums, one a worth and one a price
            std::uint64_t const cut = share < ShareOfPurse(1.0, purse.spendable) ? ceiling : time;
            fallsCut += cut < lastCut ? 1 : 0;
            lastCut = cut;
            ScrollWorth::Value unlifted = today;
            if (share > today.worth)
                unlifted = {static_cast<std::uint32_t>(share), static_cast<std::uint32_t>(share), today.time};
            underUnlifted += CeilingOf(ScrollLine(unlifted, purse.weight)) < time ? 1 : 0;
        }
    }
    std::string const lines = std::to_string(BOTS * GAINS) + " drawn scroll lines";
    Check(over == 0, "share: of " + lines + " " + std::to_string(over) + " pass the larger of time and the share");
    Check(overUnbound > 0, "share control: without the bound " + std::to_string(overUnbound) + " pass it");
    Check(falls == 0 && changed == 0, "share: a larger gain never pays less (" + std::to_string(falls) +
                                          " falls), nor any scroll less than its time (" + std::to_string(changed) +
                                          ")");
    Check(fallsCut > 0,
          "share control: a share for the gains under the full one alone falls " + std::to_string(fallsCut) + " times");
    Check(underUnlifted > 0, "share control: the share unlifted by the bot's price share pays under the time worth " +
                                 std::to_string(underUnlifted) + " times");
    Check(beyondTime > 0, "share: " + std::to_string(beyondTime) + " lines pay beyond time");
    std::cout << "scroll share: " << lines << ", " << beyondTime << " beyond time, " << over
              << " over the bound (control " << overUnbound << "), " << falls << " falls (control " << fallsCut << "), "
              << changed << " under the time worth (control " << underUnlifted << ")\n";

    // Where the two terms meet, a generous draw pays more than the bound or the bound: which of them decides must not
    // turn as the gain rises. Purses whose share is the time worth's price but for a few copper in a hundred thousand
    std::uint64_t drawnFalls = 0;
    std::uint64_t drawnLines = 0;
    for (int i = 0; i < BOTS / 4; ++i)
    {
        std::uint32_t const level = 1 + rng() % 79;
        ScrollWorth::Bot const plain = ScrollBot(level);
        AuctionRules::CopperWeight const weight{2.0f, static_cast<float>(2.0 * std::pow(20.0, real(-1.0, 0.0)))};
        std::uint32_t const itemLevel = level + rng() % 12;
        auto const pieceOf = [&](double gain)
        { return ScrollPiece(SLOT_CHEST, itemLevel, static_cast<float>(gain / (1.0 - gain) * plain.summedScore)); };
        double const full = ScrollWorth::ValueOn(pieceOf(ScrollWorth::FULL_GAIN), enchant, plain).worth /
                            static_cast<double>(AuctionRules::PriceShare(weight));
        ScrollWorth::Bot const bot = WithPurse(
            plain, {static_cast<std::uint64_t>(full / ScrollWorth::SPEND_SHARE * (1.0 + real(-3e-5, 3e-5))), weight});
        double const draw = real(1.0, 2.0);
        std::uint64_t last = 0;
        for (double gain = 0.002; gain < 0.07; gain += real(0.0005, 0.005))
        {
            std::uint64_t const pays =
                CeilingOf(DrawnLine(ScrollLine(ScrollWorth::ValueOn(pieceOf(gain), enchant, bot), weight), draw));
            drawnFalls += pays + 2 * rounding(weight) < last ? 1 : 0;
            ++drawnLines;
            last = pays;
        }
    }
    Check(drawnFalls == 0, "share: with one draw a larger gain never pays less (" + std::to_string(drawnFalls) +
                               " falls of " + std::to_string(drawnLines) + ")");

    // A scroll bought at most at its ceiling, on a market whose typical price is that price or less, weighed again with
    // the purse it was paid from: smaller, so stock; the typical price added back, worn
    std::uint64_t stock = 0;
    std::uint64_t stockPaidBack = 0;
    std::uint64_t bought = 0;
    for (int i = 0; i < BOTS; ++i)
    {
        std::uint64_t const spendable = static_cast<std::uint64_t>(std::pow(10.0, real(3.0, 7.0)));
        ScrollWorth::Piece const piece = ScrollPiece(SLOT_CHEST, 27, static_cast<float>(real(0.5, 12.0)));
        auto const valueAt = [&](std::uint64_t gold)
        { return ScrollWorth::ValueOn(piece, enchant, WithPurse(ScrollBot(25), {gold, rich.weight})); };
        ScrollWorth::Value const value = valueAt(spendable);
        if (!value.bound)
            continue;
        std::uint32_t const price = static_cast<std::uint32_t>(CeilingOf(ScrollLine(value, rich.weight)));
        std::uint32_t const typical = static_cast<std::uint32_t>(price * (i % 2 ? 1.0 : real(0.5, 1.0)));
        if (!typical)
            continue;
        ++bought;
        std::uint64_t const left = spendable - price;
        stock += !ScrollWorth::Applies(valueAt(left).worth, typical, rich.weight) ? 1 : 0;
        stockPaidBack += !ScrollWorth::Applies(valueAt(left + typical).worth, typical, rich.weight) ? 1 : 0;
    }
    Check(bought && stock > 0 && stockPaidBack == 0,
          "share: of " + std::to_string(bought) + " scrolls bought at their ceiling " + std::to_string(stock) +
              " are stock again at the purse left, " + std::to_string(stockPaidBack) +
              " with the typical price added back");
    std::cout << "scroll share, worn after the purchase: " << bought << " bought at their ceiling, " << stock
              << " stock again at the purse left, " << stockPaidBack << " with their typical price added to it\n";
}

// The printed worths by level and slot: one modelled bot a row
struct ScrollRow
{
    std::uint32_t level;
    char const* slot;
    std::uint8_t slotId;
    char const* enchant;
    float points;
    bool fresh;  // the piece 2 item levels above the bot, else 2 below
};

constexpr std::array<ScrollRow, 24> SCROLL_ROWS = {{
    {15, "wrists", SLOT_WRISTS, "Minor Stamina +1", 1.0f, true},
    {15, "wrists", SLOT_WRISTS, "Minor Stamina +1", 1.0f, false},
    {15, "chest", SLOT_CHEST, "Minor Stats +1 x5", 5.0f, true},
    {15, "two-hand", SLOT_MAIN_HAND, "Lesser Intellect +3", 3.0f, true},
    {25, "wrists", SLOT_WRISTS, "Lesser Stamina +3", 3.0f, true},
    {25, "wrists", SLOT_WRISTS, "Lesser Stamina +3", 3.0f, false},
    {25, "chest", SLOT_CHEST, "Lesser Stats +2 x5", 10.0f, true},
    {25, "two-hand", SLOT_MAIN_HAND, "Lesser Spirit +5", 5.0f, true},
    {35, "wrists", SLOT_WRISTS, "Stamina +5", 5.0f, true},
    {35, "wrists", SLOT_WRISTS, "Stamina +5", 5.0f, false},
    {35, "chest", SLOT_CHEST, "Stats +3 x5", 15.0f, true},
    {35, "two-hand", SLOT_MAIN_HAND, "Intellect +9", 9.0f, true},
    {45, "wrists", SLOT_WRISTS, "Greater Strength +7", 7.0f, true},
    {45, "wrists", SLOT_WRISTS, "Greater Strength +7", 7.0f, false},
    {45, "chest", SLOT_CHEST, "Stats +3 x5", 15.0f, true},
    {45, "two-hand", SLOT_MAIN_HAND, "Greater Impact (15 points)", 15.0f, true},
    {55, "wrists", SLOT_WRISTS, "Superior Strength +9", 9.0f, true},
    {55, "wrists", SLOT_WRISTS, "Superior Strength +9", 9.0f, false},
    {55, "chest", SLOT_CHEST, "Greater Stats +4 x5", 20.0f, true},
    {55, "two-hand", SLOT_MAIN_HAND, "Agility +25", 25.0f, true},
    {60, "chest", SLOT_CHEST, "Greater Stats +4 x5", 20.0f, true},
    {65, "chest", SLOT_CHEST, "Greater Stats +4 x5", 20.0f, true},
    {75, "chest", SLOT_CHEST, "Greater Stats +4 x5", 20.0f, true},
    {80, "chest", SLOT_CHEST, "Greater Stats +4 x5", 20.0f, true},
}};

void PrintScrollTable()
{
    std::cout << "\n## Scroll worths by level and slot (WPC36)\n\n";
    std::cout << "worth = gear's worth of the enchant's score on the piece: gain = points / (summed + points), hours "
                 "worn = the piece's (item level + "
              << GearWorth::OUTGROWN_LEVELS
              << " - level) x hours per level, at most the cap's horizon. Model [E]: summed = " << WORN_PIECES
              << " pieces x " << STAT_PER_ITEM_LEVEL
              << " stat points per item level at the bot's level, an enchant its stat points (live bots: gear's "
                 "scores). Fresh piece: item level "
              << FRESH_AHEAD << " above the bot; old: " << OLD_BEHIND
              << " below. Config e; ceiling for the band's median bot (GearWorth::CeilingOf). Copper. Buys: the "
                 "ceiling reaches the lab's "
              << SCROLL_ASK << " c scroll ask.\n\n";
    std::cout << "| level | slot | enchant | piece ilvl | gain % | hours worn | worth c | ceiling c | buys at "
              << SCROLL_ASK << " c |\n|---|---|---|---|---|---|---|---|---|\n";
    for (ScrollRow const& row : SCROLL_ROWS)
    {
        ScrollWorth::Bot const bot = ScrollBot(row.level);
        std::uint32_t const itemLevel = row.fresh ? row.level + FRESH_AHEAD : row.level - OLD_BEHIND;
        ScrollWorth::Piece const piece = ScrollPiece(row.slotId, itemLevel, row.points);
        GearWorth::WorthInput const in = ScrollWorth::InputOf(piece, bot);
        std::uint32_t const worth = ScrollWorth::WorthOn(piece, {ENCHANT_ID, 0, false}, bot);
        std::uint32_t const ceiling = GearWorth::CeilingOf(worth, 0, MedianWeight(row.level));
        std::cout << "| " << row.level << " | " << row.slot << " | " << row.enchant << " | " << itemLevel << " | "
                  << std::fixed << std::setprecision(2) << GearWorth::Gain(in) * 100.0 << " | " << std::setprecision(1)
                  << GearWorth::HoursWorn(in) << " | " << worth << " | " << ceiling << " | "
                  << (ceiling >= SCROLL_ASK ? "yes" : "no") << " |\n";
    }
}

// The two terms for the wearers the market simulation has: level 25, one bracer and one chest piece
void PrintScrollShare()
{
    struct Enchant
    {
        char const* name;
        std::uint8_t slot;
        float points;
    };
    std::cout
        << "\n## A scroll's worth beyond time (economy 2 ED2a)\n\nLevel 25, a piece " << FRESH_AHEAD
        << " item levels above the bot, the score model above [E]; the last purse of each is the night's median. Share "
        << std::fixed << std::setprecision(2) << ScrollWorth::SPEND_SHARE << " [E] of the spendable gold at a gain of "
        << ScrollWorth::FULL_GAIN << " [E]. Copper; a price is the worth over the price share (below 1: rich).\n\n"
        << "| scroll | points [E] | gain % | spendable | price share | time worth T | T as a price | "
           "share S as a price | worth | pays at most |\n|---|---|---|---|---|---|---|---|---|---|\n";
    for (Enchant const& one :
         {Enchant{"38679 bracer, health +5", SLOT_WRISTS, 0.5f}, Enchant{"38771 bracer, stamina +1", SLOT_WRISTS, 1.0f},
          Enchant{"38773 chest, health +15", SLOT_CHEST, 1.5f}, Enchant{"chest, all stats +2", SLOT_CHEST, 10.0f}})
        for (std::uint64_t const spendable : {std::uint64_t{5000}, std::uint64_t{50000}, std::uint64_t{180000},
                                              std::uint64_t{1000000}, MEDIAN_SPENDABLE})
        {
            Purse const purse = PurseOf(25, spendable);
            ScrollWorth::Bot const bot = WithPurse(ScrollBot(25), purse);
            ScrollWorth::Piece const piece = ScrollPiece(one.slot, 25 + FRESH_AHEAD, one.points);
            double const gain = GearWorth::Gain(ScrollWorth::InputOf(piece, bot));
            ScrollWorth::Value const value = ScrollWorth::ValueOn(piece, {ENCHANT_ID, 0, false}, bot);
            std::cout << "| " << one.name << " | " << std::fixed << std::setprecision(1) << one.points << " | "
                      << std::setprecision(2) << gain * 100.0 << " | " << spendable << " | " << bot.priceShare << " | "
                      << value.time << " | " << GearWorth::CeilingOf(value.time, 0, purse.weight) << " | "
                      << ScrollWorth::SpendBound(gain, spendable) << " | " << value.worth << " | "
                      << AuctionRules::CeilingOf(ScrollLine(value, purse.weight)) << " |\n";
        }
}

// ---- the asks for what a crafter could make (economy EC55a) ----
struct AskCase
{
    std::vector<CraftedUses::Piece> pieces;
    std::map<std::uint32_t, CraftedAsks::Read> reads;  // by item
    std::set<std::uint32_t> unworn;                    // the upgrade check says no
    CraftedAsks::Buyer buyer;
    std::array<float, GearWorth::EQUIPMENT_SLOTS> lags{};
    std::uint32_t offeredSlots{0};
    bool offeredBag{false};

    void Add(CraftedUses::Piece const& piece, CraftedAsks::Read const& read)
    {
        pieces.push_back(piece);
        reads[piece.item] = read;
    }
    [[nodiscard]] std::optional<CraftedAsks::Ask> Bag() const
    {
        return CraftedAsks::BagAsk(pieces, buyer, offeredBag,
                                   [this](CraftedUses::Piece const& piece) { return reads.at(piece.item); });
    }
    [[nodiscard]] std::optional<CraftedAsks::Ask> Gear() const
    {
        return CraftedAsks::GearAsk(
            pieces, buyer, lags, offeredSlots, [this](CraftedUses::Piece const& piece) { return reads.at(piece.item); },
            [this](CraftedUses::Piece const& piece) { return !unworn.count(piece.item); });
    }
};

constexpr std::size_t ASK_RULES = 6;
constexpr std::array<char const*, ASK_RULES> ASK_RULE_WORDS = {
    "asks for a piece the bot cannot use or has as good as",
    "asks for a piece it could buy within its ceiling, or beside an offer it takes",
    "limits under the reference value, or above what its line pays",
    "asks for a piece not worth its reference value, or that it cannot pay",
    "gear asks for a slot that is not behind, or while one further behind had a piece to ask for",
    "asks for a piece less worth above its reference value than another of the slot"};

// The rules an ask breaks, from the case's facts alone
std::array<int, ASK_RULES> AskBreaks(AskCase const& at, CraftedAsks::Ask const& ask, bool bag)
{
    std::array<int, ASK_RULES> broken{};
    auto const piece = std::find_if(at.pieces.begin(), at.pieces.end(),
                                    [&ask](CraftedUses::Piece const& one) { return one.item == ask.item; });
    if (piece == at.pieces.end() || piece->bag != bag)
    {
        broken.fill(1);
        return broken;
    }
    double const share = AuctionRules::PriceShare(at.buyer.weight);
    auto const paid = [share](std::uint32_t worth) { return std::floor(static_cast<double>(worth) / share); };
    auto const usable = [&](CraftedUses::Piece const& one)
    { return one.requiredLevel <= at.buyer.level && at.reads.at(one.item).worth && !at.unworn.count(one.item); };
    auto const sameKind = [&](CraftedUses::Piece const& one, std::uint8_t slot)
    { return one.bag == bag && (bag || ((one.slots >> slot & 1u) && at.reads.at(one.item).slot == slot)); };
    auto const buyable = [&](CraftedUses::Piece const& one)
    {
        CraftedAsks::Read const& read = at.reads.at(one.item);
        return read.offerCopper && static_cast<double>(read.offerCopper) <= paid(read.worth);
    };
    auto const askable = [&](CraftedUses::Piece const& one)
    {
        std::uint32_t const worth = at.reads.at(one.item).worth;
        return usable(one) && !buyable(one) && worth > one.copper && paid(worth) >= one.copper &&
               at.buyer.spendable >= one.copper;
    };
    auto const taken = [&](std::uint8_t slot)
    {
        return (bag ? at.offeredBag : (at.offeredSlots >> slot & 1u) != 0) ||
               std::any_of(at.pieces.begin(), at.pieces.end(), [&](CraftedUses::Piece const& one)
                           { return sameKind(one, slot) && usable(one) && buyable(one); });
    };
    std::uint32_t const worth = at.reads.at(ask.item).worth;
    broken[0] = !usable(*piece);
    broken[1] = buyable(*piece) || taken(ask.slot);
    broken[2] = ask.limit < piece->copper || static_cast<double>(ask.limit) > paid(worth);
    broken[3] = worth <= piece->copper || at.buyer.spendable < piece->copper;
    if (!bag)
    {
        broken[4] =
            ask.slot >= GearWorth::EQUIPMENT_SLOTS || !sameKind(*piece, ask.slot) || !(at.lags[ask.slot] > 0.0f);
        for (std::uint8_t slot = 0; !broken[4] && slot < GearWorth::EQUIPMENT_SLOTS; ++slot)
            broken[4] = at.lags[slot] > at.lags[ask.slot] && !taken(slot) &&
                        std::any_of(at.pieces.begin(), at.pieces.end(),
                                    [&](CraftedUses::Piece const& one) { return sameKind(one, slot) && askable(one); });
    }
    for (CraftedUses::Piece const& one : at.pieces)
        broken[5] = broken[5] || (sameKind(one, ask.slot) && askable(one) &&
                                  static_cast<std::int64_t>(at.reads.at(one.item).worth) - one.copper >
                                      static_cast<std::int64_t>(worth) - piece->copper);
    return broken;
}

constexpr std::uint32_t SCROLL_RECIPE = Recipes::ScrollKey(102);

// Profession coverage WPC48: the gem or scroll nobody lists. 1: most above its value; 2: less above it; 3: worth its
// value only
void CheckUpgradeAsks()
{
    std::vector<CraftedUses::Upgrade> const upgrades = {{1, 101, 755, 500}, {2, 102, 333, 800}, {3, 103, 755, 900}};
    std::map<std::uint32_t, CraftedAsks::Read> const unlisted = {
        {1, {2000, 4, 0}}, {2, {1500, 8, 0}}, {3, {900, 4, 0}}};
    CraftedAsks::Buyer const buyer{30, 100000, {}};
    auto const ask = [&upgrades](CraftedAsks::Buyer const& who, std::map<std::uint32_t, CraftedAsks::Read> const& reads,
                                 bool offered)
    {
        return CraftedAsks::UpgradeAsk(upgrades, who, offered,
                                       [&reads](CraftedUses::Upgrade const& one) { return reads.at(one.item); });
    };
    std::optional<CraftedAsks::Ask> const best = ask(buyer, unlisted, false);
    Check(best && best->item == 1 && best->reference == 500 && best->limit == 2000,
          "upgrade ask: the unlisted one most worth above its value, one a visit, at its line's ceiling");
    Check(!ask(buyer, unlisted, true), "upgrade ask: none where the visit's upgrade line has an offer");
    // the control: the best one listed is the upgrade line's, never asked for
    auto listed = unlisted;
    listed[1].offerCopper = 700;
    std::optional<CraftedAsks::Ask> const other = ask(buyer, listed, false);
    Check(other && other->item == 2, "upgrade ask: a listed one is not asked for");
    auto worthless = unlisted;
    worthless[1].worth = worthless[2].worth = 0;
    Check(!ask(buyer, worthless, false), "upgrade ask: none for a bot nothing fits, nor one worth just its value");
    std::optional<CraftedAsks::Ask> const poor = ask({30, 499, {}}, unlisted, false);
    Check(!poor, "upgrade ask: none it could not pay");
    std::optional<CraftedAsks::Ask> const short_ = ask({30, 700, {}}, unlisted, false);
    Check(short_ && short_->item == 1, "upgrade ask: only what the purse covers is weighed");
    // Economy 2 ED2c: a flush bot's price is a multiple of its worth, so for a scroll the price passes a value the
    // worth does not. A gem is asked for by its worth
    std::vector<CraftedUses::Upgrade> const mixed = {{1, 101, 755, 500}, {2, SCROLL_RECIPE, 333, 800}};
    auto const askMixed =
        [&mixed](CraftedAsks::Buyer const& who, CraftedAsks::Read const& gem, CraftedAsks::Read const& scroll)
    {
        return CraftedAsks::UpgradeAsk(mixed, who, false,
                                       [&](CraftedUses::Upgrade const& one) { return one.item == 1 ? gem : scroll; });
    };
    CraftedAsks::Read const none{};
    CraftedAsks::Read const share{401, 4, 0, 4000};
    CraftedAsks::Buyer const flush{30, 100000, {10.0f, 1.0f}};
    std::optional<CraftedAsks::Ask> const priced = askMixed(flush, none, share);
    Check(priced && priced->item == 2 && priced->limit == 4000,
          "upgrade ask: a scroll by price, what the bot would pay passes the reference value");
    CraftedAsks::Buyer byWorth = flush;
    byWorth.asksByPrice = false;
    Check(!askMixed(byWorth, none, share), "upgrade ask: control, by worth the same scroll is not asked for");
    Check(!askMixed({30, 100000, {}}, none, {401, 4, 0, 0}),
          "upgrade ask: a bot at its reserve pays the worth, so it asks for no scroll above it");
    Check(!askMixed(flush, {401, 4, 0, 0}, none), "upgrade ask: a gem is asked for by its worth, not its price");
    std::optional<CraftedAsks::Ask> const gem = askMixed(flush, {600, 4, 0, 0}, none);
    Check(gem && gem->item == 1, "upgrade ask: control, a gem worth more than its value is");
    std::optional<CraftedAsks::Ask> const both = askMixed(flush, {600, 4, 0, 0}, share);
    Check(both && both->item == 1, "upgrade ask: a gem and a scroll meet in the same unit, what the bot would pay");
    auto const drawn = [](CraftedAsks::Ask const& one, std::uint32_t bound, AuctionRules::CopperWeight weight)
    {
        return AuctionRules::CeilingOf(
            AuctionRules::DrawnLine(GearWorth::GearLine(one.item, one.worth, bound, weight), 1.5));
    };
    Check(priced && drawn(*priced, priced->bound, flush.weight) == 4000,
          "upgrade ask: a drawn ask never passes the share of the purse");
    Check(priced && drawn(*priced, 0, flush.weight) > 4000, "upgrade ask: control, without the bound a draw passes it");
    Check(!ask({30, 100000, {1.0f, 8.0f}}, unlisted, false),
          "upgrade ask: none whose limit, at a short bot's need factor, lies under the reference value");
}

bool SameAsk(std::optional<CraftedAsks::Ask> const& a, std::optional<CraftedAsks::Ask> const& b)
{
    return a.has_value() == b.has_value() && (!a || (a->item == b->item && a->slot == b->slot && a->limit == b->limit));
}

void CheckAsks()
{
    constexpr std::uint32_t CHEST = 1u << 4;
    constexpr std::uint32_t HANDS = 1u << 9;
    AskCase base;
    base.buyer = {30, 100000, {}};
    base.lags[4] = 10.0f;
    base.lags[9] = 20.0f;
    base.Add({1, 101, 197, true, 0, 0, 500}, {900, 0, 0});
    base.Add({2, 102, 197, true, 0, 0, 800}, {2000, 0, 0});
    base.Add({3, 103, 164, false, CHEST, 25, 1000}, {5000, 4, 0});
    base.Add({4, 104, 165, false, HANDS, 25, 1000}, {3000, 9, 0});
    base.Add({5, 105, 165, false, HANDS, 40, 1000}, {9000, 9, 0});
    std::optional<CraftedAsks::Ask> const bag = base.Bag();
    std::optional<CraftedAsks::Ask> const gear = base.Gear();
    Check(bag && bag->item == 2 && bag->limit == 2000 && bag->reference == 800,
          "ask: the bag most worth above its reference value, at its line's ceiling");
    Check(gear && gear->item == 4 && gear->slot == 9 && gear->limit == 3000,
          "ask: the gear of the slot that lags most, not one above the bot's level nor one for a slot less behind");
    auto const with = [&base](auto const& change)
    {
        AskCase at = base;
        change(at);
        return at;
    };
    Check(!with([](AskCase& at) { at.reads[1].offerCopper = 850; }).Bag(),
          "ask: a bag offered within its ceiling is "
          "bought, no other is asked for");
    std::optional<CraftedAsks::Ask> const dear = with([](AskCase& at) { at.reads[2].offerCopper = 2001; }).Bag();
    Check(dear && dear->item == 2, "ask: a bag offered above its ceiling is asked for");
    std::optional<CraftedAsks::Ask> const next = with([](AskCase& at) { at.offeredSlots = 1u << 9; }).Gear();
    Check(next && next->item == 3 && next->slot == 4, "ask: a slot with an offer gives way to the next that lags");
    std::optional<CraftedAsks::Ask> const refused = with([](AskCase& at) { at.unworn = {4}; }).Gear();
    Check(refused && refused->item == 3, "ask: a piece the upgrade check refuses is not asked for");
    Check(!with([](AskCase& at) { at.lags = {}; }).Gear(), "ask: no gear without a slot behind");
    Check(!with([](AskCase& at) { at.reads[2].worth = 800, at.reads[1].worth = 500; }).Bag(),
          "ask: none worth just its reference value");
    Check(!with([](AskCase& at) { at.buyer.weight = {1.0f, 4.0f}; }).Bag(),
          "ask: none whose limit, at a short bot's need factor, lies under the reference value");
    std::optional<CraftedAsks::Ask> const poor = with([](AskCase& at) { at.buyer.spendable = 700; }).Bag();
    Check(poor && poor->item == 1, "ask: only what the bot can pay the reference value of");
    Check(!with([](AskCase& at) { at.buyer.spendable = 0; }).Bag(), "ask: none without gold");

    constexpr int TRIALS = 20000;
    std::mt19937 rng(5522);
    auto const pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    std::array<int, ASK_RULES> violations{};
    std::array<int, ASK_RULES> caught{};
    int order = 0;
    int asks[2] = {0, 0};
    int silent = 0;
    for (int trial = 0; trial < TRIALS; ++trial)
    {
        AskCase at;
        at.buyer = {static_cast<std::uint32_t>(pick(1, 80)),
                    static_cast<std::uint64_t>(pick(0, 3) ? 1000000 : 1000),
                    {1.0f, static_cast<float>(pick(1, 12)) / 4.0f}};
        at.offeredBag = pick(0, 5) == 0;
        at.offeredSlots = pick(0, 1) ? 0 : 1u << pick(0, 18);
        for (std::uint8_t const slot : {4, 9, 10, 11, 15, 16})
            at.lags[slot] = static_cast<float>(pick(0, 4) * 5);
        int const count = pick(0, 14);
        for (int i = 0; i < count; ++i)
        {
            CraftedUses::Piece piece;
            piece.item = static_cast<std::uint32_t>(100 + i);
            piece.spell = piece.item + 1000;
            piece.bag = pick(0, 2) == 0;
            constexpr std::array<std::uint32_t, 5> TYPES = {5, 10, 11, 13, 14};  // chest, hands, finger, weapon, shield
            piece.slots = piece.bag ? 0 : CraftedUses::SlotsOf(TYPES[pick(0, 4)]);
            piece.requiredLevel = static_cast<std::uint32_t>(pick(0, 90));
            piece.copper = static_cast<std::uint32_t>(pick(1, 40) * 100);
            CraftedAsks::Read read;
            read.worth = pick(0, 4) ? static_cast<std::uint32_t>(pick(1, 80) * 100) : 0;
            while (!piece.bag && !(piece.slots >> read.slot & 1u))
                ++read.slot;
            if (!piece.bag && pick(0, 1) && (piece.slots >> (read.slot + 1) & 1u))
                ++read.slot;
            read.offerCopper = pick(0, 5) ? 0 : static_cast<std::uint64_t>(pick(1, 90) * 100 + 50);
            if (pick(0, 6) == 0)
                at.unworn.insert(piece.bag ? 0 : piece.item);
            at.Add(piece, read);
        }
        AskCase shuffled = at;
        std::shuffle(shuffled.pieces.begin(), shuffled.pieces.end(), rng);
        order += !SameAsk(at.Bag(), shuffled.Bag()) || !SameAsk(at.Gear(), shuffled.Gear());
        for (bool const bagKind : {true, false})
        {
            std::optional<CraftedAsks::Ask> const ask = bagKind ? at.Bag() : at.Gear();
            if (!ask)
            {
                ++silent;
                continue;
            }
            ++asks[bagKind];
            std::array<int, ASK_RULES> const broken = AskBreaks(at, *ask, bagKind);
            for (std::size_t r = 0; r < ASK_RULES; ++r)
                violations[r] += broken[r];

            // The controls: the facts turned against the same ask, one rule at a time
            auto const breaks = [&](std::size_t rule, auto const& change)
            {
                AskCase bad = at;
                CraftedAsks::Ask badAsk = *ask;
                change(bad, badAsk);
                caught[rule] += AskBreaks(bad, badAsk, bagKind)[rule];
            };
            auto const pieceOf = [](AskCase& bad, std::uint32_t item) -> CraftedUses::Piece&
            {
                return *std::find_if(bad.pieces.begin(), bad.pieces.end(),
                                     [item](auto const& one) { return one.item == item; });
            };
            breaks(0, [&](AskCase& bad, CraftedAsks::Ask& one) { pieceOf(bad, one.item).requiredLevel = 100; });
            breaks(1, [](AskCase& bad, CraftedAsks::Ask& one) { bad.reads[one.item].offerCopper = 1; });
            breaks(2, [](AskCase&, CraftedAsks::Ask& one) { one.limit = one.reference - 1; });
            breaks(3, [&](AskCase& bad, CraftedAsks::Ask& one) { bad.reads[one.item].worth = one.reference; });
            breaks(4,
                   [](AskCase& bad, CraftedAsks::Ask& one)
                   {
                       if (one.slot < 19)
                           bad.lags[one.slot] = 0.0f;
                   });
            breaks(5,
                   [&](AskCase& bad, CraftedAsks::Ask& one)
                   {
                       CraftedUses::Piece better = pieceOf(bad, one.item);
                       CraftedAsks::Read read = bad.reads[one.item];
                       better.item = 999;
                       read.worth += 500;
                       read.offerCopper = 0;
                       bad.Add(better, read);
                   });
        }
    }
    for (std::size_t r = 0; r < ASK_RULES; ++r)
        Check(violations[r] == 0 && caught[r] > asks[0] / 2, std::string("ask search: ") + ASK_RULE_WORDS[r] + " = " +
                                                                 std::to_string(violations[r]) + " (control caught " +
                                                                 std::to_string(caught[r]) + ")");
    Check(order == 0, "ask search: the same asks whatever the pieces' order (" + std::to_string(order) + " apart)");
    Check(asks[0] > 2000 && asks[1] > 2000 && silent > 2000, "ask search: not empty (gear " + std::to_string(asks[0]) +
                                                                 ", bags " + std::to_string(asks[1]) + ", none " +
                                                                 std::to_string(silent) + ")");
    std::cout << "ask search: " << TRIALS << " bots, " << asks[1] << " bag asks, " << asks[0] << " gear asks, "
              << silent << " without\n";
}
}  // namespace

int main()
{
    CheckZero();
    CheckGrid();
    CheckCases();
    CheckCeiling();
    CheckHoursPerLevel();
    CheckRoute();
    CheckRoll();
    CheckTokenRoll();
    CheckChoice();
    CheckEmptySlot();
    CheckPick();
    CheckPickHands();
    CheckNoOfferSlot();
    CheckScroll();
    CheckScrollShare();
    CheckAsks();
    CheckUpgradeAsks();
    PrintLadder();
    PrintScrollTable();
    PrintScrollShare();

    std::cout << "\ngear-worth: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
