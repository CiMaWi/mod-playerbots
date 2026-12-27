/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDHARNESS_H
#define _PLAYERBOT_ERRANDHARNESS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "ErrandRules.h"
#include "ErrandTasks.h"
#include "FailedAttemptRules.h"
#include "RuneRules.h"
#include "SessionRules.h"
#include "UnspentRules.h"
#include "UpkeepNeedRules.h"

// The trip planner's scenarios (travel plan WT15, the upkeep needs as providers WU12): synthetic bots and stops, one
// check per decision about which stops a trip makes and which errands it does or refuses there. Shared by
// tests/errand-trips-selftest.cpp. Player-free
namespace WorldTravel
{
namespace ErrandHarness
{
constexpr uint32_t MAP = 0;
constexpr float RUN_YARDS_PER_SECOND = 7.0f;
constexpr uint32_t BAND_LEVEL = 25;  // band 1: r 20, t 10, e 100 (CaseBand)
// The e the hand-made cases were written for: the band estimates before economy EC4 set the worlds' measure (80, 260)
// for the first two bands. The cases prove the errand rules at these rates; what the measured rates shift is
// RateShiftHarness.h's print
constexpr std::array<uint32_t, LEVEL_BAND_COUNT> CASE_EARN = {30, 100, 250, 500, 1000};

inline SlotBand CaseBand(uint32_t level)
{
    SlotBand band = DEFAULT_SLOT_BANDS[LevelBand(level)];
    band.EarnCopperPerMinute = CASE_EARN[LevelBand(level)];
    return band;
}
constexpr uint32_t REPAIR_HUB = 101;  // a vendor that repairs, in the hub
constexpr uint32_t PLAIN_VENDOR = 102;
constexpr uint32_t ROAD_VENDOR = 103;
constexpr uint32_t ENDER = 201;
constexpr uint32_t HUB_QUEST = 301;
constexpr uint32_t FAR_QUEST = 302;
constexpr uint32_t BAG_ITEM = 4496;
constexpr uint32_t BANKER = 501;
constexpr uint32_t TRAINER = 601;  // the bot's class trainer
constexpr uint32_t FAR_TRAINER = 602;
constexpr uint32_t RIDING_TRAINER = 603;
constexpr uint32_t MOUNT_VENDOR = 604;        // sells the mount of the bot's race
constexpr uint32_t OTHER_MOUNT_VENDOR = 605;  // sells another race's mount, cheaper
constexpr uint32_t PVP_VENDOR = 640;          // sells the bot's PvP pick (loadouts WLO6b)
constexpr uint32_t PVP_ITEM = 40810;
constexpr uint32_t CLASS_SPELL = 6673;
constexpr uint32_t WEAPON_MASTER = 606;
constexpr uint32_t PROFESSION_TRAINER = 607;
constexpr uint32_t PROFESSION_SPELL = 2018;  // Blacksmithing apprentice
constexpr uint32_t STATION = 608;            // an anvil's gameobject entry (WR14)
constexpr uint32_t CRAFT_SPELL = 2660;       // Rough Sharpening Stone
constexpr uint32_t CRAFT_FOCUS = 1;          // the anvil's spell focus
constexpr uint32_t WEAPON_SPELL = 198;       // One-Handed Maces
constexpr uint32_t BEAST = 299;              // a tameable beast's creature entry (WU21b)
constexpr uint32_t GUILD_MASTER = 9989;      // sells guild charters (guilds WGU1c)
constexpr uint32_t GUILD_VAULT = 9990;       // a guild vault (guilds WGU2b)
constexpr uint32_t STABLE_MASTER = 9988;     // a stable master's creature entry (WU21c)
constexpr uint8_t RACE_HUMAN = 1;
constexpr uint8_t RACE_ORC = 2;
constexpr uint32_t CHEAPEST_REPAIR = 200;  // copper, the cheapest worn item
constexpr uint32_t FLUSH = 100000;         // copper
// A later plan's errand and service, appended after the travel plan's (the bank, WB)
constexpr ErrandKind BANK_KIND = static_cast<ErrandKind>(ERRAND_KIND_COUNT);
constexpr uint32_t SERVICE_BANK = 1u << 31;  // above every real service and the stock kinds in use
constexpr float BANK_WORTH = 5000.0f;

struct Check
{
    std::string name;
    bool pass{false};
    std::string text;
};

inline void Add(std::vector<Check>& checks, std::string name, bool pass, std::string text)
{
    checks.push_back({std::move(name), pass, std::move(text)});
}

inline ErrandPlace At(float x, float y) { return {MAP, x, y, 0.0f}; }

inline ErrandSnapshot Bot(uint32_t freeSlots, uint32_t sellableSlots)
{
    ErrandSnapshot snapshot;
    snapshot.Level = BAND_LEVEL;
    snapshot.Money = FLUSH;
    snapshot.Rates = CurrentRates(SlotMeasure{}, CaseBand(BAND_LEVEL));
    snapshot.BagHorizonHours = DEFAULT_SLOT_BANDS[LevelBand(BAND_LEVEL)].BagHorizonHours;
    snapshot.FreeSlots = freeSlots;
    snapshot.SellableSlots = sellableSlots;
    snapshot.MinutesToNextStop = 30.0f;
    return snapshot;
}

inline TripRequest Request(ErrandSnapshot const& snapshot, std::vector<TripStop> route = {})
{
    TripRequest request;
    request.Start = At(0.0f, 0.0f);
    request.Route = std::move(route);
    request.YardsPerSecond = RUN_YARDS_PER_SECOND;
    request.Rates = snapshot.Rates;
    return request;
}

inline TripPlan Plan(ErrandSnapshot const& snapshot, TripRequest const& request,
                     std::vector<ProviderRow> const& rows = TravelProviders())
{
    return PlanTrip(request, snapshot.Stops, CollectOffers(snapshot, rows));
}

inline bool HasErrand(TripStop const& stop, ErrandKind kind)
{
    for (ErrandOffer const& errand : stop.Errands)
        if (errand.Kind == kind)
            return true;
    return false;
}

inline std::string Describe(TripPlan const& plan)
{
    std::string text = "stops:";
    for (TripStop const& stop : plan.Stops)
    {
        text += " [" + std::to_string(stop.Id) + (stop.OnRoute ? " route" : " detour") + " " +
                std::to_string(static_cast<int>(stop.DetourMinutes * 10.0f) / 10.0f).substr(0, 4) + " min:";
        for (ErrandOffer const& errand : stop.Errands)
            text += std::string(" ") + ErrandKindName(errand.Kind);
        text += "]";
    }
    text += " refused:";
    for (Refusal const& refusal : plan.Refused)
        text += std::string(" ") + ErrandKindName(refusal.Offer.Kind) + "/" + refusal.Reason;
    return text;
}

// A turn-in, a sale and a repair at one hub: one stop at the repair vendor takes all three, no second detour
inline void OneHub(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(0, 12);
    bot.Repair = NeedLevel::Pressing;
    bot.Stops = {{REPAIR_HUB, At(300.0f, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR},
                 {PLAIN_VENDOR, At(-200.0f, 0.0f), SERVICE_VENDOR}};
    bot.Completed = {{HUB_QUEST, ENDER, false, At(315.0f, 10.0f)}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const one = plan.Stops.size() == 1 && plan.Refused.empty();
    bool const all = one && plan.Stops[0].Id == REPAIR_HUB && HasErrand(plan.Stops[0], ErrandKind::TurnIn) &&
                     HasErrand(plan.Stops[0], ErrandKind::Sell) && HasErrand(plan.Stops[0], ErrandKind::Repair);
    Add(checks, "hub: a turn-in, a sale and a repair are done at one stop", all, Describe(plan));

    TripPlan const again = Plan(bot, Request(bot));
    Add(checks, "hub: the same snapshot plans the same trip", Describe(again) == Describe(plan), Describe(again));
}

// A bag sold by a vendor the route passes anyway: it joins that stop, no detour
inline void BagOnTheWay(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(2, 0);
    TripStop road;
    road.Place = At(600.0f, 0.0f);
    road.Services = SERVICE_VENDOR;
    road.Id = ROAD_VENDOR;
    bot.Stops = {{PLAIN_VENDOR, At(-500.0f, 0.0f), SERVICE_VENDOR}};
    bot.Bags = {{BAG_ITEM, ROAD_VENDOR, At(605.0f, 3.0f), 500, 10, 6}};
    std::vector<ErrandOffer> const offers = CollectOffers(bot, TravelProviders());
    TripPlan const plan = Plan(bot, Request(bot, {road}));
    bool const joined = !offers.empty() && plan.Stops.size() == 1 && plan.Stops[0].OnRoute &&
                        plan.Stops[0].DetourMinutes == 0.0f && HasErrand(plan.Stops[0], ErrandKind::BuyBag) &&
                        plan.Refused.empty();
    Add(checks, "on the way: a bag at a vendor on the route joins it at no detour", joined, Describe(plan));
}

// A flight node far off the route: refused when worth less than its detour (the route stays as it was), taken before
// the destination when worth more
inline void DetourWorth(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.FlightNodes = {{FAR_QUEST, ENDER, At(300.0f, 500.0f), 50.0f}};
    TripStop destination;
    destination.Place = At(600.0f, 0.0f);
    destination.Services = SERVICE_QUEST_ENDER;
    TripPlan const plan = Plan(bot, Request(bot, {destination}));
    bool const refused = plan.Refused.size() == 1 && std::string(plan.Refused[0].Reason) == "detour_not_worth" &&
                         plan.Refused[0].CostCopper > plan.Refused[0].Offer.WorthCopper;
    Add(checks, "detour: a flight node worth less than its detour is refused", refused, Describe(plan));
    bool const unchanged = plan.Stops.size() == 1 && plan.Stops[0].OnRoute && plan.Stops[0].Errands.empty();
    Add(checks, "detour: a refused detour leaves the route unchanged", unchanged, Describe(plan));

    ErrandSnapshot rich = bot;
    rich.FlightNodes[0].WorthCopper = 5000.0f;
    TripPlan const richPlan = Plan(rich, Request(rich, {destination}));
    bool const taken = richPlan.Stops.size() == 2 && !richPlan.Stops[0].OnRoute &&
                       HasErrand(richPlan.Stops[0], ErrandKind::LearnFlight) && richPlan.Refused.empty();
    Add(checks, "detour: the same flight node worth more than its detour gets one, before the destination", taken,
        Describe(richPlan));
}

// An ordered bag is bought only when the money left after its price covers the visit's reserve: above, at and below
inline void BagBuyReserve(std::vector<Check>& checks)
{
    constexpr uint64_t PRICE = 2000;
    constexpr uint64_t RESERVE = 5000;
    Add(checks, "bag: money above the price and the reserve buys the bag",
        BagBuyAllowed(PRICE + RESERVE + 1, PRICE, RESERVE), "money " + std::to_string(PRICE + RESERVE + 1));
    Add(checks, "bag: money exactly the price and the reserve buys the bag",
        BagBuyAllowed(PRICE + RESERVE, PRICE, RESERVE), "money " + std::to_string(PRICE + RESERVE));
    Add(checks, "bag: money one copper short of the price and the reserve is refused",
        !BagBuyAllowed(PRICE + RESERVE - 1, PRICE, RESERVE), "money " + std::to_string(PRICE + RESERVE - 1));
}

// NR13: a vendor stands by its route's seconds, not its straight distance. At a mounted 14 yd/s a repairer 5,300 yd
// away is within the walk limit by the straight line; its route is over it
inline void VendorRoute(std::vector<Check>& checks)
{
    constexpr float MOUNTED_YARDS_PER_SECOND = 14.0f;
    constexpr float LIMIT_SECONDS = ERRAND_MAX_WALK_MINUTES * 60.0f;
    ErrandSnapshot bot = Bot(0, 20);
    bot.Repair = NeedLevel::Pressing;
    TripRequest request = Request(bot);
    request.YardsPerSecond = MOUNTED_YARDS_PER_SECOND;
    std::size_t asked = 0;
    std::vector<DroppedVendor> dropped;
    auto const plan = [&](std::vector<ServiceStop> const& stops, auto const& seconds)
    {
        asked = 0;
        dropped.clear();
        VendorsByRoad roads(
            [&asked, &seconds](ErrandPlace const& place)
            {
                ++asked;
                return seconds(place);
            },
            stops, CollectOffers(bot, TravelProviders()));
        TripPlan const made = roads.Plan(request);
        dropped = roads.Dropped();
        return made;
    };
    auto const text = [&](TripPlan const& trip)
    {
        std::string out = Describe(trip) + " searches " + std::to_string(asked) + " dropped:";
        for (DroppedVendor const& vendor : dropped)
            out += std::string(" ") + std::to_string(vendor.Entry) + "/" + vendor.Reason;
        return out;
    };
    std::vector<ServiceStop> const farAndNear = {{PLAIN_VENDOR, At(600.0f, 0.0f), SERVICE_VENDOR},
                                                 {REPAIR_HUB, At(5300.0f, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR}};
    TripPlan const straight = PlanTrip(request, farAndNear, CollectOffers(bot, TravelProviders()));
    TripPlan const over =
        plan(farAndNear, [](ErrandPlace const& place) { return place.X > 5000.0f ? LIMIT_SECONDS + 100.0f : 60.0f; });
    bool const premise = std::any_of(straight.Stops.begin(), straight.Stops.end(),
                                     [](TripStop const& stop) { return stop.Id == REPAIR_HUB; });
    Add(checks, "vendor route: a vendor 5,300 yd straight with a route over the limit is dropped, the near one taken",
        premise && over.Stops.size() == 1 && over.Stops[0].Id == PLAIN_VENDOR && dropped.size() == 1 &&
            dropped[0].Entry == REPAIR_HUB && std::string(dropped[0].Reason) == VENDOR_ROUTE_TOO_FAR,
        Describe(straight) + " | " + text(over));

    bot.Repair = NeedLevel::None;
    std::vector<ServiceStop> const two = {{PLAIN_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR},
                                          {ROAD_VENDOR, At(450.0f, 0.0f), SERVICE_VENDOR}};
    TripPlan const none = plan(two, [](ErrandPlace const& place) { return place.X < 400.0f ? -1.0f : 60.0f; });
    Add(checks, "vendor route: a near vendor with no route gives the next in order",
        asked == 2 && none.Stops.size() == 1 && none.Stops[0].Id == ROAD_VENDOR && dropped.size() == 1 &&
            std::string(dropped[0].Reason) == VENDOR_NO_ROUTE,
        text(none));

    TripPlan const fits = plan(two, [](ErrandPlace const&) { return LIMIT_SECONDS; });
    Add(checks, "vendor route: a vendor whose route is at the limit is taken after one search",
        asked == 1 && fits.Stops.size() == 1 && fits.Stops[0].Id == PLAIN_VENDOR && dropped.empty(), text(fits));

    std::vector<ServiceStop> many;
    for (uint32_t i = 0; i < VENDOR_ROUTE_SEARCHES + 2; ++i)
        many.push_back({PLAIN_VENDOR + i, At(100.0f + 100.0f * i, 0.0f), SERVICE_VENDOR});
    TripPlan const capped = plan(many, [](ErrandPlace const&) { return -1.0f; });
    Add(checks, "vendor route: one trip asks at most 8 routes, and no vendor past them is visited (CN.96)",
        asked == VENDOR_ROUTE_SEARCHES && dropped.size() == VENDOR_ROUTE_SEARCHES + 2 && capped.Stops.empty() &&
            std::string(dropped.back().Reason) == VENDOR_UNCHECKED,
        text(capped));
}

// Two errands each worth less than the detour, worth more together: one stop does both (a sale and a flight node at
// the vendor, worth the detour less half the sale)
inline void TwoAtOneStop(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(6, 3);
    bot.Level = 45;  // band 2: r 25, t 8, e 250
    bot.Rates = CurrentRates(SlotMeasure{}, CaseBand(bot.Level));
    bot.Stops = {{REPAIR_HUB, At(150.0f, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR}};
    std::vector<ErrandOffer> const sale = CollectOffers(bot, TravelProviders());
    float const saleWorth = sale.empty() ? 0.0f : sale[0].WorthCopper;
    float const cost = DetourCost(bot.Rates, WalkMinutes(150.0f, RUN_YARDS_PER_SECOND), true);
    bot.FlightNodes = {{HUB_QUEST, ENDER, At(150.0f, 0.0f), cost - saleWorth / 2.0f}};
    ErrandSnapshot sellOnly = bot;
    sellOnly.FlightNodes.clear();
    ErrandSnapshot nodeOnly = bot;
    nodeOnly.SellableSlots = 0;
    bool const aloneRefused = saleWorth > 0.0f && Plan(sellOnly, Request(sellOnly)).Stops.empty() &&
                              Plan(nodeOnly, Request(nodeOnly)).Stops.empty();
    TripPlan const plan = Plan(bot, Request(bot));
    bool const both =
        aloneRefused && plan.Stops.size() == 1 && plan.Stops[0].Errands.size() == 2 && plan.Refused.empty();
    Add(checks, "stop: two errands not worth a detour alone share one stop", both,
        std::string(aloneRefused ? "alone refused; " : "alone taken; ") + Describe(plan));
}

// NQ8: a vendor 10 yd from a stop the trip makes anyway (a route's hand-in) is priced by its walk and visit, not by a
// usual trip: a sale worth between the two prices joins and opens no trip, one worth less is refused at the walk's
// price; the same vendor 200 yd from the bot and every stop opens a trip and pays its minutes
inline void NearStopPricedByWalk(std::vector<Check>& checks)
{
    TripStop ender;
    ender.Place = At(200.0f, 0.0f);
    ender.Services = SERVICE_QUEST_ENDER;
    ender.Id = ENDER;
    // The sale's worth is set by the minutes to the next stop it frees the slots for (SaleWorth is linear in them)
    auto const plan = [&ender](bool route, float worth)
    {
        ErrandSnapshot bot = Bot(6, 5);
        bot.MinutesToNextStop =
            worth * MINUTES_PER_HOUR / SlotsWorthPerHour(bot.Rates, bot.FreeSlots, bot.SellableSlots);
        bot.Stops = {{PLAIN_VENDOR, At(200.0f, 10.0f), SERVICE_VENDOR}};
        return Plan(bot, Request(bot, route ? std::vector<TripStop>{ender} : std::vector<TripStop>{}));
    };
    auto const sold = [](TripPlan const& trip)
    {
        for (TripStop const& stop : trip.Stops)
            if (stop.Id == PLAIN_VENDOR && HasErrand(stop, ErrandKind::Sell))
                return &stop;
        return static_cast<TripStop const*>(nullptr);
    };
    auto const refusedAt = [](TripPlan const& trip)
    {
        for (Refusal const& refusal : trip.Refused)
            if (refusal.Offer.Kind == ErrandKind::Sell && std::string(refusal.Reason) == "detour_not_worth")
                return refusal.CostCopper;
        return -1.0f;
    };
    SlotRates const rates = Bot(6, 5).Rates;
    float const nearWalk = WalkMinutes(10.0f, RUN_YARDS_PER_SECOND);
    float const farWalk = WalkMinutes(Yards(At(0.0f, 0.0f), At(200.0f, 10.0f)), RUN_YARDS_PER_SECOND);
    float const walkPrice = DetourCost(rates, nearWalk, false);
    float const tripPrice = DetourCost(rates, nearWalk, true);
    TripPlan const taken = plan(true, (walkPrice + tripPrice) / 2.0f);
    TripPlan const cheap = plan(true, walkPrice * 0.9f);
    TripPlan const far = plan(false, (DetourCost(rates, farWalk, false) + DetourCost(rates, farWalk, true)) / 2.0f);
    TripStop const* const joined = sold(taken);
    bool const near = joined && !joined->OpensTrip && !sold(cheap) && std::abs(refusedAt(cheap) - walkPrice) < 0.01f;
    bool const opens = !sold(far) && std::abs(refusedAt(far) - DetourCost(rates, farWalk, true)) < 0.01f;
    Add(checks,
        "stop (NQ8): a vendor 10 yd from a route stop is priced by its walk and visit, one 200 yd away opens a trip",
        near && opens,
        "walk price " + std::to_string(walkPrice) + " trip price " + std::to_string(tripPrice) +
            "; taken: " + Describe(taken) + "; cheap refused at " + std::to_string(refusedAt(cheap)) +
            "; far refused at " + std::to_string(refusedAt(far)));
}

// WT3's sale rule is unchanged: a trip just for selling opens exactly when TripWorthIt says so
inline void SaleRuleKept(std::vector<Check>& checks)
{
    uint32_t cases = 0;
    uint32_t mismatches = 0;
    uint32_t trips = 0;
    for (uint32_t const level : {10u, 25u, 45u, 75u})
        for (uint32_t const free : {0u, 2u, 5u})
            for (uint32_t const sellable : {0u, 1u, 4u, 12u})
                for (float const yards : {50.0f, 400.0f, 1500.0f, 5000.0f})
                {
                    ErrandSnapshot bot = Bot(free, sellable);
                    bot.Level = level;
                    bot.Rates = CurrentRates(SlotMeasure{}, CaseBand(level));
                    bot.Stops = {{PLAIN_VENDOR, At(yards, 0.0f), SERVICE_VENDOR}};
                    TripInput in;
                    in.Rates = bot.Rates;
                    in.FreeSlots = free;
                    in.SellableSlots = sellable;
                    in.WalkMinutes = WalkMinutes(yards, RUN_YARDS_PER_SECOND);
                    in.MinutesToNextStop = bot.MinutesToNextStop;
                    bool const opened = !Plan(bot, Request(bot)).Stops.empty();
                    ++cases;
                    trips += opened ? 1 : 0;
                    mismatches += opened != TripWorthIt(in) ? 1 : 0;
                }
    Add(checks, "sale: a trip just for selling follows TripWorthIt", !mismatches && trips && trips < cases,
        std::to_string(cases) + " cases, " + std::to_string(trips) + " trips, " + std::to_string(mismatches) +
            " mismatches");
}

// Greys are no stock (upkeep WU31): a bag whose sellable stacks are all grey counts no sellable stack, so no trip opens
// for it at any distance, while the same bag with one white stack opens one exactly where TripWorthIt says so
inline void GreyOnlyNoTrip(std::vector<Check>& checks)
{
    constexpr uint32_t STACKS = 12;
    uint32_t greyOnly = 0;
    uint32_t oneWhite = 0;
    for (uint32_t stack = 0; stack < STACKS; ++stack)
    {
        greyOnly += CountsAsSellable(true, true) ? 1 : 0;
        oneWhite += CountsAsSellable(stack == 0 ? false : true, true) ? 1 : 0;
    }

    uint32_t greyTrips = 0;
    uint32_t whiteTrips = 0;
    uint32_t whiteMismatches = 0;
    for (uint32_t const level : {10u, 25u, 45u})
        for (uint32_t const free : {0u, 2u})
            for (float const yards : {50.0f, 400.0f, 1500.0f})
            {
                ErrandSnapshot grey = Bot(free, greyOnly);
                grey.Level = level;
                grey.Rates = CurrentRates(SlotMeasure{}, CaseBand(level));
                grey.Stops = {{PLAIN_VENDOR, At(yards, 0.0f), SERVICE_VENDOR}};
                greyTrips += Plan(grey, Request(grey)).Stops.empty() ? 0 : 1;

                ErrandSnapshot white = grey;
                white.SellableSlots = oneWhite;
                TripInput in;
                in.Rates = white.Rates;
                in.FreeSlots = free;
                in.SellableSlots = oneWhite;
                in.WalkMinutes = WalkMinutes(yards, RUN_YARDS_PER_SECOND);
                in.MinutesToNextStop = white.MinutesToNextStop;
                bool const opened = !Plan(white, Request(white)).Stops.empty();
                whiteTrips += opened ? 1 : 0;
                whiteMismatches += opened != TripWorthIt(in) ? 1 : 0;
            }
    Add(checks, "grey: a bag of greys alone opens no trip at any distance, one white stack follows TripWorthIt",
        greyOnly == 0 && oneWhite == 1 && !greyTrips && !whiteMismatches,
        std::to_string(greyOnly) + " grey-only sellable, " + std::to_string(greyTrips) + " trips; white " +
            std::to_string(oneWhite) + " sellable, " + std::to_string(whiteTrips) + " trips, " +
            std::to_string(whiteMismatches) + " mismatches");
}

// An errand trip's end (the status core's errand clean-up): only a healthy trip with a visited stop that opened a trip
// adds its minutes
inline void ErrandEnds(std::vector<Check>& checks)
{
    SlotMeasure aborted;
    ErrandEndRow const abortRow = ErrandEnd(aborted, 7.0f, false, true, false, false);
    Add(checks, "end: a trip without a visited stop records errand_abort and adds no minutes",
        abortRow == ErrandEndRow::Abort && !aborted.HasTrip, ErrandEndWord(abortRow));
    SlotMeasure cut;
    ErrandEndRow const cutRow = ErrandEnd(cut, 7.0f, false, true, false, true);
    Add(checks, "end: a trip cut from outside before any stop records errand_cut and adds no minutes",
        cutRow == ErrandEndRow::Cut && !cut.HasTrip, ErrandEndWord(cutRow));
    SlotMeasure cutLate;
    ErrandEndRow const cutLateRow = ErrandEnd(cutLate, 7.0f, true, true, false, true);
    ErrandEndRow const cutSickRow = ErrandEnd(cutLate, 9.0f, false, true, true, true);
    Add(checks, "end: cut after a visited stop records errand_run; a sick end stays errand_sick",
        cutLateRow == ErrandEndRow::Run && cutLate.TripMinutes == 7.0f && cutSickRow == ErrandEndRow::Sick,
        std::string(ErrandEndWord(cutLateRow)) + ", " + ErrandEndWord(cutSickRow));
    SlotMeasure run;
    ErrandEndRow const runRow = ErrandEnd(run, 7.0f, true, true, false, false);
    Add(checks, "end: a trip with a visited stop records errand_run and adds its minutes",
        runRow == ErrandEndRow::Run && run.HasTrip && run.TripMinutes == 7.0f, ErrandEndWord(runRow));
    SlotMeasure sick;
    ErrandEndRow const sickRow = ErrandEnd(sick, 7.0f, true, true, true, false);
    Add(checks, "end: a sick end after a visited stop records errand_sick and adds no minutes",
        sickRow == ErrandEndRow::Sick && !sick.HasTrip, ErrandEndWord(sickRow));
    // CS14d: a stuck walk is a not-sick end, now cleaned up (the status core runs this for Outcome::Stuck)
    SlotMeasure stuckEarly;
    ErrandEndRow const stuckEarlyRow = ErrandEnd(stuckEarly, 5.0f, false, true, false, false);
    Add(checks, "end: stuck before any stop records errand_abort and adds no minutes",
        stuckEarlyRow == ErrandEndRow::Abort && !stuckEarly.HasTrip, ErrandEndWord(stuckEarlyRow));
    SlotMeasure stuckLate;
    ErrandEndRow const stuckLateRow = ErrandEnd(stuckLate, 5.0f, true, true, false, false);
    Add(checks, "end: stuck after a visited stop records errand_run and adds its minutes",
        stuckLateRow == ErrandEndRow::Run && stuckLate.HasTrip && stuckLate.TripMinutes == 5.0f,
        ErrandEndWord(stuckLateRow));
    // NQ8 review: a sale at hand opened no trip; it records errand_run but its 6.4 s (the live run) do not become t.
    // With full bags the bot then still sells at 20 yd (its walk and visit) and at 300 yd (a trip of its own)
    SlotBand const band = CaseBand(BAND_LEVEL);
    ErrandSnapshot handIn = Bot(6, 5);
    handIn.Stops = {{PLAIN_VENDOR, At(10.0f, 0.0f), SERVICE_VENDOR}};
    TripPlan const atHand = Plan(handIn, Request(handIn));
    SlotMeasure quick;
    ErrandEndRow const quickRow = ErrandEnd(quick, 0.107f, true, TripOpened(atHand), false, false);
    bool fullSells = !atHand.Stops.empty() && quickRow == ErrandEndRow::Run;
    std::string text = "at hand: " + Describe(atHand) + ", " + ErrandEndWord(quickRow) + ", t " +
                       std::to_string(CurrentRates(quick, band).TripMinutes);
    for (float const yards : {20.0f, 300.0f})
    {
        ErrandSnapshot full = Bot(0, 15);
        full.Rates = CurrentRates(quick, band);
        full.Stops = {{PLAIN_VENDOR, At(yards, 0.0f), SERVICE_VENDOR}};
        TripPlan const trip = Plan(full, Request(full));
        fullSells = fullSells && std::any_of(trip.Stops.begin(), trip.Stops.end(), [](TripStop const& stop)
                                             { return stop.Id == PLAIN_VENDOR && HasErrand(stop, ErrandKind::Sell); });
        text += "; full bags at " + std::to_string(static_cast<int>(yards)) + " yd: " + Describe(trip);
    }
    Add(checks,
        "end (NQ8): a sale at hand records errand_run but not its minutes as t; with full bags the bot still sells at "
        "20 and 300 yd",
        fullSells, text);
    // NQ8 review 2: a trip of its own can still record a t below a visit (a far stop opened it and the status ended
    // after a stop at hand; a vendor just past the join distance). Freed slots priced by that t were worth less than
    // the visit a sale costs; read t is floored at a visit (CurrentRates), so a full bot sells at 20 and 300 yd and a
    // bot with 3 free slots at 20 yd, while the recorded t stays the measured one
    SlotMeasure brief;
    ErrandEndRow const briefRow = ErrandEnd(brief, 0.107f, true, true, false, false);
    bool briefSells = briefRow == ErrandEndRow::Run && brief.HasTrip && brief.TripMinutes == 0.107f;
    std::string briefText = std::string(ErrandEndWord(briefRow)) + ", recorded t " + std::to_string(brief.TripMinutes) +
                            ", read t " + std::to_string(CurrentRates(brief, band).TripMinutes);
    for (auto const& [free, yards] : {std::pair{0u, 20.0f}, std::pair{0u, 300.0f}, std::pair{3u, 20.0f}})
    {
        ErrandSnapshot bot = Bot(free, 15);
        bot.Rates = CurrentRates(brief, band);
        bot.Stops = {{PLAIN_VENDOR, At(yards, 0.0f), SERVICE_VENDOR}};
        TripPlan const trip = Plan(bot, Request(bot));
        briefSells =
            briefSells && std::any_of(trip.Stops.begin(), trip.Stops.end(), [](TripStop const& stop)
                                      { return stop.Id == PLAIN_VENDOR && HasErrand(stop, ErrandKind::Sell); });
        briefText += "; " + std::to_string(free) + " free at " + std::to_string(static_cast<int>(yards)) +
                     " yd: " + Describe(trip);
    }
    Add(checks,
        "end (NQ8): a recorded t below a visit is read as a visit; full bags sell at 20 and 300 yd, 3 free at 20 yd",
        briefSells, briefText);
}

// NQ29 (plan 3.7 rule 2): the trigger's crossings (LevelRose as InventoryPressureTrigger calls it). Over a walk of
// the bags from empty to full and back, a level speaks once per rise and never at an unchanged level; a fall is taken
// silently, so the next rise speaks again; a released hold forgets the spoken levels. The look (LookDue) computes the
// gear and the needs once per LOOK_MS, across the clock wrap too
inline void LevelCrossings(std::vector<Check>& checks)
{
    SlotMeasure measure;
    std::vector<std::string> asks;
    std::uint32_t const walk[] = {0, 50, 70, 79, 80, 85, 90, 99, 100, 100, 95, 85, 60, 82, 100};
    for (std::uint32_t used : walk)
        if (LevelRose(measure.BagsSpoken, BagsLevel(used, ERRAND_PRESSURE_PERCENT)))
            asks.push_back(std::to_string(used));
    std::string said;
    for (std::string const& ask : asks)
        said += (said.empty() ? "" : " ") + ask;
    Add(checks, "crossing: the bags speak at 80 (wanted) and 100 (pressing), after a fall to 60 at 82 and 100 again",
        said == "80 100 82 100", "asks at " + said);

    SlotMeasure held;
    LevelRose(held.BagsSpoken, NeedLevel::Pressing);
    LevelRose(held.RepairSpoken, NeedLevel::Wanted);
    bool const quiet = !LevelRose(held.BagsSpoken, NeedLevel::Pressing);
    ForgetSpokenLevels(held);
    Add(checks, "crossing: a released hold forgets the spoken levels, the next look speaks at once",
        quiet && LevelRose(held.BagsSpoken, NeedLevel::Pressing) && LevelRose(held.RepairSpoken, NeedLevel::Wanted),
        "");

    std::uint32_t looks = 0;
    SlotMeasure look;
    for (std::uint32_t at = 0; at < LOOK_MS * 3; at += 5000)
        looks += LookDue(look, 1000 + at) ? 1 : 0;
    std::uint32_t wrapLooks = 0;
    SlotMeasure wrap;
    std::uint32_t const late = std::numeric_limits<std::uint32_t>::max() - LOOK_MS;
    for (std::uint32_t at = 0; at < LOOK_MS * 3; at += 5000)
        wrapLooks += LookDue(wrap, late + at) ? 1 : 0;
    Add(checks, "crossing: the look runs once per LOOK_MS, across the clock wrap too", looks == 3 && wrapLooks == 3,
        std::to_string(looks) + " looks, " + std::to_string(wrapLooks) + " across the wrap");
}

inline bool SameNeeds(UpkeepNeeds::NeedList const& a, UpkeepNeeds::NeedList const& b)
{
    if (a.needs.size() != b.needs.size() || a.money != b.money || a.reserve != b.reserve ||
        a.shortfall != b.shortfall || a.ranks.size() != b.ranks.size())
        return false;
    for (std::size_t i = 0; i < a.needs.size(); ++i)
    {
        UpkeepNeeds::Need const& x = a.needs[i];
        UpkeepNeeds::Need const& y = b.needs[i];
        if (x.kind != y.kind || x.stock != y.stock || x.copper != y.copper || x.funded != y.funded || x.due != y.due ||
            x.units != y.units || x.item != y.item || x.target != y.target || x.swap != y.swap)
            return false;
    }
    return true;
}

// The trip's needs list (WU27, VisitNeedsFor as ErrandNeeds calls it): the start and the steps (vendor, mount,
// trainer, weapon master, stable) read one list; a step that changed the state (gold paid, a free pet swap, a rate
// sample) makes the next read compute once. Invariant: every read equals a fresh ComputeNeeds on the same state
inline void VisitOnce(std::vector<Check>& checks)
{
    std::shared_ptr<Planner::UpkeepIndex const> const index = std::make_shared<Planner::UpkeepIndex>();
    Planner::Snapshot state;
    state.level = 30;
    state.money = 50000;
    state.repairCost = 2000;
    state.durabilityPercent = 40;
    state.lowestDurabilityPercent = 15;
    state.hasPet = true;
    uint32_t spells = 100;
    uint32_t pet = 7;
    SlotMeasure measure;
    auto const rates = [&measure]
    {
        UpkeepNeeds::NeedRates out;
        UpkeepNeeds::FillTravel(out, measure);
        UpkeepNeeds::FillUse(out, measure);
        return out;
    };
    auto const keyOf = [&]
    {
        UpkeepNeeds::VisitKey key;
        key.money = state.money;
        key.level = state.level;
        key.spells = spells;
        key.pet = pet;
        UpkeepNeeds::KeyRates(key, measure);
        key.index = index.get();
        return key;
    };
    uint32_t computations = 0;
    auto const fill = [&](UpkeepNeeds::VisitNeeds& fresh)
    {
        ++computations;
        fresh.index = index;
        fresh.snapshot = state;
        fresh.needs = UpkeepNeeds::ComputeNeeds(fresh.snapshot, *index, rates());
    };
    std::shared_ptr<UpkeepNeeds::VisitNeeds const> cache;
    uint32_t mismatches = 0;
    uint32_t reads = 0;
    auto const read = [&]
    {
        std::shared_ptr<UpkeepNeeds::VisitNeeds const> const list = UpkeepNeeds::VisitNeedsFor(cache, keyOf(), fill);
        ++reads;
        mismatches += SameNeeds(list->needs, UpkeepNeeds::ComputeNeeds(state, *index, rates())) ? 0 : 1;
        return list;
    };

    std::size_t const listed = read()->needs.needs.size();
    for (uint32_t step = 0; step < 5; ++step)
        read();
    bool const unchanged = computations == 1 && !mismatches && listed;
    Add(checks, "visit: one computation per visit unless state changed (start, vendor, mount, trainer, weapon, stable)",
        unchanged, std::to_string(computations) + " computations, " + std::to_string(listed) + " needs");

    cache.reset();
    computations = 0;
    read();  // the start
    read();  // the vendor: it pays the repair
    state.money -= 1500;
    state.repairCost = 0;
    for (uint32_t step = 0; step < 4; ++step)  // the mount, trainer, weapon master and stable read after it
        read();
    bool const paid = computations == 2;
    state.money -= 300;  // the trainer teaches
    read();
    read();
    bool const taught = computations == 3;
    pet = 0;  // the stable stores the pet in a free slot: no gold
    state.hasPet = false;
    read();
    spells += 1;  // a mount learned from the bags: no gold
    read();
    measure.UsePerHour[0] = 3.0f;  // the vendor's use sample
    read();
    read();
    Add(checks, "visit: a state change makes the next read compute once, not each later step (gold, pet, spell, rate)",
        paid && taught && computations == 6 && !mismatches,
        std::to_string(computations) + " computations, " + std::to_string(mismatches) + " mismatches");
    Add(checks, "visit: every cached list equals a fresh ComputeNeeds on the same state", !mismatches,
        std::to_string(reads) + " reads, " + std::to_string(mismatches) + " mismatches");

    // Wear (and stock) change on a walk without the key: the kept list would be stale, so the trip forgets it there
    state.lowestDurabilityPercent = 5;
    state.repairCost = 4000;
    UpkeepNeeds::VisitNeeds const* stale = UpkeepNeeds::VisitNeedsKept(cache, keyOf());
    bool const keyBlind = stale && !SameNeeds(stale->needs, UpkeepNeeds::ComputeNeeds(state, *index, rates()));
    cache.reset();  // NewRpgErrandsAction's walk to a stop
    uint32_t const beforeWalk = mismatches;
    read();
    Add(checks, "visit: a walk forgets the list, so wear the key does not hold is read after it",
        keyBlind && mismatches == beforeWalk && computations == 7,
        std::string(keyBlind ? "kept list stale before the walk" : "kept list not stale") + ", " +
            std::to_string(computations) + " computations");
}

// Nothing near offers the service: refused as no_stop, nothing else changes
inline void NoStop(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Repair = NeedLevel::Pressing;
    bot.Stops = {{PLAIN_VENDOR, At(100.0f, 0.0f), SERVICE_VENDOR}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const refused = plan.Stops.empty() && plan.Refused.size() == 1 &&
                         plan.Refused[0].Offer.Kind == ErrandKind::Repair &&
                         std::string(plan.Refused[0].Reason) == "no_stop";
    Add(checks, "stop: a repair with no repairing vendor near is refused as no_stop", refused, Describe(plan));
}

inline void ProvideFakeBank(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    for (ServiceStop const& stop : snapshot.Stops)
        if (stop.Services & SERVICE_BANK)
        {
            ErrandOffer offer;
            offer.Kind = BANK_KIND;
            offer.Service = SERVICE_BANK;
            offer.WorthCopper = BANK_WORTH;
            offers.push_back(offer);
            return;
        }
}

// A later plan's provider row (here a bank) is planned by the same PlanTrip, next to the travel plan's errands
inline void LaterProvider(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(0, 12);
    bot.Stops = {{REPAIR_HUB, At(300.0f, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR},
                 {BANKER, At(320.0f, 30.0f), SERVICE_BANK}};
    std::vector<ProviderRow> rows = TravelProviders();
    rows.push_back({BANK_KIND, "bank", &ProvideFakeBank});
    TripPlan const plan = Plan(bot, Request(bot), rows);
    bool banked = false;
    bool sold = false;
    for (TripStop const& stop : plan.Stops)
    {
        banked = banked || (stop.Id == BANKER && HasErrand(stop, BANK_KIND));
        sold = sold || HasErrand(stop, ErrandKind::Sell);
    }
    Add(checks, "provider: a later plan's bank row is planned without changing PlanTrip",
        banked && sold && plan.Refused.empty() && std::string(ErrandKindName(BANK_KIND)) == "other", Describe(plan));
}

// ---- Mail and the bank as providers (WB8) ----

constexpr uint32_t MAILBOX_ID = 601;
constexpr uint32_t BANKER_ID = 602;
constexpr uint32_t HUB_VENDOR = 103;

inline ErrandSnapshot GovernedBot(uint32_t freeSlots, uint32_t sellableSlots)
{
    ErrandSnapshot bot = Bot(freeSlots, sellableSlots);
    bot.Governed = true;
    return bot;
}

inline bool PlanHasKind(TripPlan const& plan, ErrandKind kind)
{
    for (TripStop const& stop : plan.Stops)
        if (HasErrand(stop, kind))
            return true;
    return false;
}

inline std::size_t DetourStops(TripPlan const& plan)
{
    std::size_t count = 0;
    for (TripStop const& stop : plan.Stops)
        count += stop.OnRoute ? 0 : 1;
    return count;
}

// The snapshot's stops as WB8b builds them: vendors, then mailbox and banker places merged on by position
inline void WithServices(ErrandSnapshot& bot, std::vector<ServiceStop> const& vendors,
                         std::vector<ServiceStop> const& extras)
{
    bot.Stops = vendors;
    MergeServiceStops(bot.Stops, extras);
}

// Unopened mail joins a stop that has a mailbox and earns no detour; seen or expected worth earns one
inline void MailScenarios(std::vector<Check>& checks)
{
    std::vector<ServiceStop> const vendor = {{HUB_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}};

    // A mailbox 30 yd from the vendor is merged onto its stop: the sale and the mail share it
    ErrandSnapshot near = GovernedBot(0, 12);
    near.MailWaiting = 5;
    WithServices(near, vendor, {{MAILBOX_ID, At(330.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const nearPlan = Plan(near, Request(near), TripProviders());
    bool const joined = nearPlan.Stops.size() == 1 && near.Stops.size() == 1 && nearPlan.Refused.empty() &&
                        HasErrand(nearPlan.Stops[0], ErrandKind::Sell) &&
                        HasErrand(nearPlan.Stops[0], ErrandKind::Mail);
    Add(checks, "mail: unopened mail joins the vendor stop with a mailbox 30 yd away (merged by position)", joined,
        Describe(nearPlan));

    // 80 yd away it is a stop of its own: unopened mail alone does not open it
    ErrandSnapshot far = near;
    WithServices(far, vendor, {{MAILBOX_ID, At(380.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const farPlan = Plan(far, Request(far), TripProviders());
    bool refusedMail = farPlan.Refused.size() == 1 && farPlan.Refused[0].Offer.Kind == ErrandKind::Mail &&
                       std::string(farPlan.Refused[0].Reason) == "detour_not_worth";
    Add(checks, "mail: a mailbox 80 yd from the vendor is its own stop, and unopened mail does not open it",
        far.Stops.size() == 2 && refusedMail && DetourStops(farPlan) == 1 && !PlanHasKind(farPlan, ErrandKind::Mail),
        Describe(farPlan));

    // The unopened worth alone never reaches a trip's cost, however many mails wait
    ErrandSnapshot flood = GovernedBot(10, 0);
    flood.MailWaiting = 50;
    WithServices(flood, {}, {{MAILBOX_ID, At(400.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const floodPlan = Plan(flood, Request(flood), TripProviders());
    Add(checks, "mail: 50 unopened mails (the whole inbox) alone still earn no detour",
        floodPlan.Stops.empty() && floodPlan.Refused.size() == 1, Describe(floodPlan));

    // What the bot saw and left earns the detour when it beats the cost: 1500 c against about 1100 c at band 1
    ErrandSnapshot seen = GovernedBot(10, 0);
    seen.MailWaiting = 1;
    seen.MailSeenCopper = 1500;
    WithServices(seen, {}, {{MAILBOX_ID, At(400.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const seenPlan = Plan(seen, Request(seen), TripProviders());
    Add(checks, "mail: 1500 c of seen mail beats the detour and opens the mailbox stop",
        seenPlan.Stops.size() == 1 && !seenPlan.Stops[0].OnRoute && HasErrand(seenPlan.Stops[0], ErrandKind::Mail) &&
            seenPlan.Refused.empty(),
        Describe(seenPlan));

    ErrandSnapshot cheap = seen;
    cheap.MailSeenCopper = 200;
    TripPlan const cheapPlan = Plan(cheap, Request(cheap), TripProviders());
    Add(checks, "mail: 200 c of seen mail is refused as detour_not_worth",
        cheapPlan.Stops.empty() && cheapPlan.Refused.size() == 1 &&
            std::string(cheapPlan.Refused[0].Reason) == "detour_not_worth",
        Describe(cheapPlan));

    ErrandSnapshot expected = GovernedBot(10, 0);
    expected.MailExpectedCopper = 40000;
    WithServices(expected, {}, {{MAILBOX_ID, At(400.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const expectedPlan = Plan(expected, Request(expected), TripProviders());
    Add(checks, "mail: 4 gold the bot expects from its sales opens the mailbox stop",
        expectedPlan.Stops.size() == 1 && HasErrand(expectedPlan.Stops[0], ErrandKind::Mail), Describe(expectedPlan));
}

// Orderliness: one weight on the mail and the withdrawal. A tidy bot goes where a messy one does not
inline void OrderlinessScenarios(std::vector<Check>& checks)
{
    float const tidy = BankMail::OrderlinessWeight(1.0f);
    float const messy = BankMail::OrderlinessWeight(-1.0f);
    float const nan = BankMail::OrderlinessWeight(std::nanf(""));
    bool const mapping = tidy == 1.5f && messy == 0.5f && BankMail::OrderlinessWeight(0.0f) == 1.0f && nan == 1.0f &&
                         BankMail::OrderlinessWeight(7.0f) == 1.5f && BankMail::OrderlinessWeight(-7.0f) == 0.5f;
    Add(checks, "orderliness: the trait 1 + 0.5 x unit gives 0.5 (messy) .. 1.5 (tidy), neutral and NaN 1.0", mapping,
        "tidy " + std::to_string(tidy) + " messy " + std::to_string(messy));

    auto const goes = [](float unit, uint32_t seen)
    {
        ErrandSnapshot bot = GovernedBot(10, 0);
        bot.Orderliness = unit;
        bot.MailSeenCopper = seen;
        WithServices(bot, {}, {{MAILBOX_ID, At(400.0f, 0.0f), SERVICE_MAILBOX}});
        return PlanHasKind(Plan(bot, Request(bot), TripProviders()), ErrandKind::Mail);
    };
    Add(checks, "orderliness: 1000 c seen: the tidy bot fetches it, the messy one does not",
        goes(1.0f, 1000) && !goes(-1.0f, 1000), "tidy yes, messy no");
    Add(checks, "orderliness: a messy bot still fetches mail when it is worth enough (weight is never 0)",
        goes(-1.0f, 4000) && BankMail::OrderlinessWeight(-1.0f) > 0.0f, "messy yes at 4000 c");

    ErrandSnapshot bot = GovernedBot(10, 0);
    bot.BankDueCount = 1;
    bot.BankDueWorth = 1500;
    WithServices(bot, {}, {{BANKER_ID, At(400.0f, 0.0f), SERVICE_BANKER}});
    ErrandSnapshot messyBot = bot;
    messyBot.Orderliness = -1.0f;
    ErrandSnapshot tidyBot = bot;
    tidyBot.Orderliness = 1.0f;
    Add(checks, "orderliness: a 1500 c withdrawal is fetched by the tidy bot, not by the messy one",
        PlanHasKind(Plan(tidyBot, Request(tidyBot), TripProviders()), ErrandKind::BankWithdraw) &&
            !PlanHasKind(Plan(messyBot, Request(messyBot), TripProviders()), ErrandKind::BankWithdraw),
        "weights 1.5 / 0.5");
}

// A deposit is priced by kept stacks (a stack of 20 is one slot) and after the trip's sale (PT6)
inline std::string DepositPrices(ErrandSnapshot const& bot, float bankYards)
{
    float worth = 0.0f;
    for (ErrandOffer const& offer : CollectOffers(bot, TripProviders()))
        if (offer.Kind == ErrandKind::BankDeposit)
            worth = offer.WorthCopper;
    float const walk = bankYards / RUN_YARDS_PER_SECOND / 60.0f;
    return " deposit worth " + std::to_string(static_cast<int>(worth)) + " c, round trip " +
           std::to_string(static_cast<int>(RoundTripCost(bot.Rates, walk))) + " c, detour " +
           std::to_string(static_cast<int>(DetourCost(bot.Rates, walk, true))) + " c";
}

inline void DepositByStacks(std::vector<Check>& checks)
{
    std::vector<BankMail::KeptEntry> kept(3);
    kept[0].count = 20;
    kept[0].dueLevel = 20;
    kept[1].count = 5;
    kept[1].dueLevel = 20;
    kept[1].blocked = true;
    kept[2].count = 9;
    kept[2].dueLevel = 5;
    uint32_t const stacks = BankMail::DepositStacks(kept, 10);
    Add(checks, "deposit: a stack of 20 is one slot (a blocked and a not yet due stack are none)", stacks == 1,
        "stacks " + std::to_string(stacks));

    float const FAR_BANK = 1500.0f;
    ErrandSnapshot full = GovernedBot(0, 8);
    full.BankDepositSlots = 3;
    WithServices(full, {{HUB_VENDOR, At(150.0f, 0.0f), SERVICE_VENDOR}},
                 {{BANKER_ID, At(FAR_BANK, 0.0f), SERVICE_BANKER}});
    TripPlan const fullPlan = Plan(full, Request(full), TripProviders());
    Add(checks, "deposit: a full bot with a sale near by and a bank far off sells and opens no bank stop",
        PlanHasKind(fullPlan, ErrandKind::Sell) && !PlanHasKind(fullPlan, ErrandKind::BankDeposit),
        Describe(fullPlan) + DepositPrices(full, FAR_BANK));

    ErrandSnapshot nothing = GovernedBot(0, 0);
    nothing.BankDepositSlots = 12;
    WithServices(nothing, {}, {{BANKER_ID, At(FAR_BANK, 0.0f), SERVICE_BANKER}});
    TripPlan const nothingPlan = Plan(nothing, Request(nothing), TripProviders());
    bool opened = false;
    for (TripStop const& stop : nothingPlan.Stops)
        opened = opened || (!stop.OnRoute && HasErrand(stop, ErrandKind::BankDeposit));
    Add(checks, "deposit: nothing to sell and many kept stacks still opens a bank stop", opened,
        Describe(nothingPlan) + DepositPrices(nothing, FAR_BANK));

    ErrandSnapshot beside = GovernedBot(0, 8);
    beside.BankDepositSlots = 3;
    WithServices(beside, {{HUB_VENDOR, At(380.0f, 0.0f), SERVICE_VENDOR}},
                 {{BANKER_ID, At(400.0f, 0.0f), SERVICE_BANKER}});
    TripStop city;
    city.Place = beside.Stops[0].Place;
    city.Services = beside.Stops[0].Services;
    city.Id = HUB_VENDOR;
    TripPlan const besidePlan = Plan(beside, Request(beside, {city}), TripProviders());
    Add(checks, "deposit: a bank beside the stop a full bot makes anyway still takes the deposit",
        besidePlan.Stops.size() == 1 && besidePlan.Stops[0].OnRoute &&
            HasErrand(besidePlan.Stops[0], ErrandKind::BankDeposit) && besidePlan.Refused.empty(),
        Describe(besidePlan));
}

// A due upgrade earns a trip to a banker when it beats the trip; a deposit joins a city stop and earns none
inline void BankScenarios(std::vector<Check>& checks)
{
    ErrandSnapshot due = GovernedBot(10, 0);
    due.BankDueCount = 1;
    due.BankDueWorth = 5000;
    WithServices(due, {}, {{BANKER_ID, At(300.0f, 0.0f), SERVICE_BANKER}});
    TripPlan const duePlan = Plan(due, Request(due), TripProviders());
    Add(checks, "bank: a due upgrade worth 5000 c earns a trip to the banker",
        duePlan.Stops.size() == 1 && !duePlan.Stops[0].OnRoute && HasErrand(duePlan.Stops[0], ErrandKind::BankWithdraw),
        Describe(duePlan));

    ErrandSnapshot small = due;
    small.BankDueWorth = 400;
    TripPlan const smallPlan = Plan(small, Request(small), TripProviders());
    Add(checks, "bank: a due item worth 400 c is refused as detour_not_worth",
        smallPlan.Stops.empty() && smallPlan.Refused.size() == 1 &&
            smallPlan.Refused[0].Offer.Kind == ErrandKind::BankWithdraw &&
            std::string(smallPlan.Refused[0].Reason) == "detour_not_worth",
        Describe(smallPlan));

    ErrandSnapshot deposit = GovernedBot(10, 0);
    deposit.BankDepositSlots = 3;
    WithServices(deposit, {}, {{BANKER_ID, At(400.0f, 0.0f), SERVICE_BANKER}});
    TripPlan const depositAlone = Plan(deposit, Request(deposit), TripProviders());
    Add(checks, "bank: a deposit alone earns no trip to a banker",
        depositAlone.Stops.empty() && depositAlone.Refused.size() == 1 &&
            depositAlone.Refused[0].Offer.Kind == ErrandKind::BankDeposit,
        Describe(depositAlone));

    ErrandSnapshot inTown = deposit;
    WithServices(inTown, {{HUB_VENDOR, At(380.0f, 0.0f), SERVICE_VENDOR}},
                 {{BANKER_ID, At(400.0f, 0.0f), SERVICE_BANKER}});
    // the route's stop is the merged one: vendor and banker on one stop
    TripStop city;
    city.Place = inTown.Stops[0].Place;
    city.Services = inTown.Stops[0].Services;
    city.Id = HUB_VENDOR;
    TripPlan const townPlan = Plan(inTown, Request(inTown, {city}), TripProviders());
    Add(checks, "bank: the same deposit joins the city stop the bot makes anyway (banker 20 yd from the vendor)",
        townPlan.Stops.size() == 1 && townPlan.Stops[0].OnRoute &&
            HasErrand(townPlan.Stops[0], ErrandKind::BankDeposit) && townPlan.Refused.empty(),
        Describe(townPlan));

    ErrandSnapshot ungoverned = deposit;
    ungoverned.Governed = false;
    ungoverned.BankDueCount = 1;
    ungoverned.BankDueWorth = 99999;
    ungoverned.MailWaiting = 9;
    ungoverned.MailSeenCopper = 99999;
    std::vector<ErrandOffer> const offers = CollectOffers(ungoverned, TripProviders());
    bool none = true;
    for (ErrandOffer const& offer : offers)
        none = none && offer.Kind != ErrandKind::Mail && offer.Kind != ErrandKind::BankWithdraw &&
               offer.Kind != ErrandKind::BankDeposit;
    Add(checks, "bank: a bot the bank rule does not govern gets no bank or mail errand", none,
        std::to_string(offers.size()) + " offers");
}

inline int RankOf(ErrandKind kind)
{
    switch (kind)
    {
        case ErrandKind::BankWithdraw:
            return 0;
        case ErrandKind::GuildBank:
            return 1;
        case ErrandKind::Sell:
            return 2;
        case ErrandKind::Auction:
            return 3;
        case ErrandKind::Mail:
            return 4;
        case ErrandKind::Craft:
            return 5;
        case ErrandKind::BankDeposit:
            return 6;
        default:
            return -1;
    }
}

// The order at a stop that has them all (economy EC15a, the town run's: the tip had the deposit before the mailbox):
// banker withdrawal, guild bank, sale, auction, mailbox, craft, deposit
inline bool OrderHolds(TripPlan const& plan)
{
    for (TripStop const& stop : plan.Stops)
    {
        int last = -1;
        for (ErrandOffer const& errand : stop.Errands)
        {
            int const rank = RankOf(errand.Kind);
            if (rank < 0)
                continue;
            if (rank < last)
                return false;
            last = rank;
        }
    }
    return true;
}

inline void OrderScenario(std::vector<Check>& checks)
{
    ErrandSnapshot bot = GovernedBot(0, 12);
    bot.MailWaiting = 3;
    bot.BankDueCount = 1;
    bot.BankDueWorth = 5000;
    WithServices(bot, {{HUB_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}},
                 {{MAILBOX_ID, At(320.0f, 10.0f), SERVICE_MAILBOX}, {BANKER_ID, At(280.0f, -10.0f), SERVICE_BANKER}});
    TripPlan const plan = Plan(bot, Request(bot), TripProviders());
    bool all = plan.Stops.size() == 1 && bot.Stops.size() == 1 && plan.Refused.empty();
    std::string order;
    if (all)
        for (ErrandOffer const& errand : plan.Stops[0].Errands)
            order += std::string(order.empty() ? "" : ", ") + ErrandKindName(errand.Kind);
    all = all && order.find("bank_withdraw") < order.find("sell") && order.find("sell") < order.find("mail");
    Add(checks, "order: at one stop the banker's withdrawal comes before the sale, the sale before the mailbox",
        all && OrderHolds(plan), order);
}

// ---- Auction stock as a provider (auction house WA3b) ----

constexpr uint32_t AUCTIONEER_ID = 603;

// Planner PW12: a visit that left its worth unspent is not offered again until something changes. The errand start
// reads the record as AddBankMail does (BankMail::CountedOffer) and the plan then offers, or does not, the stop
inline BankMail::UnspentNow UnspentNowOf(uint32_t freeSlots, uint32_t waiting, uint32_t stockGain, uint32_t wantedWorth,
                                         uint64_t spendable, uint8_t level = 20, uint32_t bankDue = 0,
                                         uint32_t bankDeposit = 0)
{
    BankMail::UnspentNow now;
    now.level = level;
    now.freeSlots = freeSlots;
    now.waiting = waiting;
    now.stockGain = stockGain;
    now.wantedWorth = wantedWorth;
    now.spendable = spendable;
    now.bankDue = bankDue;
    now.bankDeposit = bankDeposit;
    return now;
}

inline TripPlan UnspentPlan(BankMail::UnspentRecord& record, BankMail::UnspentNow const& now, uint32_t seen,
                            uint32_t stock, uint32_t wanted)
{
    BankMail::UnspentOffer const counts = BankMail::CountedOffer(record, now, {seen, stock, wanted});
    ErrandSnapshot bot = GovernedBot(10, 0);
    bot.MailWaiting = now.waiting;
    bot.MailSeenCopper = counts.seenCopper;
    bot.AuctionStockWorth = counts.stockGain;
    bot.AuctionWantedWorth = counts.wantedWorth;
    bot.BankDueCount = counts.bankHeld ? 0 : now.bankDue;
    bot.BankDueWorth = counts.bankHeld ? 0 : now.bankDue * 5000;
    WithServices(bot, {},
                 {{MAILBOX_ID, At(400.0f, 0.0f), SERVICE_MAILBOX},
                  {AUCTIONEER_ID, At(300.0f, 100.0f), SERVICE_AUCTIONEER},
                  {BANKER_ID, At(200.0f, 0.0f), SERVICE_BANKER}});
    return Plan(bot, Request(bot), TripProviders());
}

inline bool PlanOffers(TripPlan const& plan, ErrandKind kind)
{
    for (TripStop const& stop : plan.Stops)
        if (HasErrand(stop, kind))
            return true;
    return false;
}

inline void UnspentScenarios(std::vector<Check>& checks)
{
    // Mail left for want of room (1500 c against a detour of about 1100 c at band 1: offered while the record is not
    // there)
    BankMail::UnspentRecord none;
    TripPlan const without = UnspentPlan(none, UnspentNowOf(0, 1, 0, 0, 0), 1500, 0, 0);
    Add(checks, "unspent mail: with no record 1500 c of seen mail opens the mailbox stop",
        PlanOffers(without, ErrandKind::Mail), Describe(without));

    BankMail::UnspentRecord mail;
    mail.mail = BankMail::MailLeft(true, 0, 1, 0);
    TripPlan const same = UnspentPlan(mail, UnspentNowOf(0, 1, 0, 0, 0), 1500, 0, 0);
    Add(checks, "unspent mail: after a no_space leave at the same free slots there is no mail offer",
        !PlanOffers(same, ErrandKind::Mail), Describe(same));

    TripPlan const freed = UnspentPlan(mail, UnspentNowOf(1, 1, 0, 0, 0), 1500, 0, 0);
    Add(checks, "unspent mail: one slot freed, the mail offer returns", PlanOffers(freed, ErrandKind::Mail),
        Describe(freed));

    BankMail::UnspentRecord arrived;
    arrived.mail = BankMail::MailLeft(true, 0, 1, 0);
    TripPlan const mailed = UnspentPlan(arrived, UnspentNowOf(0, 2, 0, 0, 0), 1500, 0, 0);
    Add(checks, "unspent mail: a new mail at the same slots, the mail offer returns",
        PlanOffers(mailed, ErrandKind::Mail), Describe(mailed));

    // Held lots: 5000 c of stock beside an auctioneer
    BankMail::UnspentRecord held;
    held.auction = BankMail::AuctionLeft(20, true, false);
    TripPlan const heldSame = UnspentPlan(held, UnspentNowOf(5, 0, 5000, 0, 0), 0, 5000, 0);
    Add(checks, "unspent auction: a held lot at the same level and gain makes no auction offer",
        !PlanOffers(heldSame, ErrandKind::Auction), Describe(heldSame));
    TripPlan const heldAgain = UnspentPlan(held, UnspentNowOf(5, 0, 5000, 0, 0), 0, 5000, 0);
    Add(checks, "unspent auction: and at a later check as well", !PlanOffers(heldAgain, ErrandKind::Auction),
        Describe(heldAgain));
    BankMail::UnspentRecord heldLevel = held;
    TripPlan const levelUp = UnspentPlan(heldLevel, UnspentNowOf(5, 0, 5000, 0, 0, 21), 0, 5000, 0);
    Add(checks, "unspent auction: another level, the auction offer returns", PlanOffers(levelUp, ErrandKind::Auction),
        Describe(levelUp));
    BankMail::UnspentRecord heldGain = held;
    UnspentPlan(heldGain, UnspentNowOf(5, 0, 5000, 0, 0), 0, 5000, 0);
    TripPlan const gainUp = UnspentPlan(heldGain, UnspentNowOf(5, 0, 6500, 0, 0), 0, 6500, 0);
    Add(checks, "unspent auction: more gain (a new stack, a better price), the auction offer returns",
        PlanOffers(gainUp, ErrandKind::Auction), Describe(gainUp));

    // EC29a: a stack its holder keeps adds no gain to the bag stock (KeptInBags), so no auction stop is offered for
    // it; control: the same 5000 c of stock a holder does not keep opens the stop
    BankMail::UnspentRecord keeper;
    TripPlan const keeps = UnspentPlan(keeper, UnspentNowOf(5, 0, 0, 0, 0), 0, 0, 0);
    Add(checks, "unspent auction: a stack a holder keeps counts no gain and makes no auction offer",
        !PlanOffers(keeps, ErrandKind::Auction), Describe(keeps));
    BankMail::UnspentRecord sold;
    TripPlan const listed = UnspentPlan(sold, UnspentNowOf(5, 0, 5000, 0, 0), 0, 5000, 0);
    Add(checks, "unspent auction: control: the same stack a holder does not keep makes the auction offer",
        PlanOffers(listed, ErrandKind::Auction), Describe(listed));

    // EC43: a bank visit that moved nothing (a due withdrawal that cannot fit) is not offered again at the same room
    // and due list; a freed slot or one more due item offers it again; a visit that moved something stores no record
    BankMail::UnspentRecord bank;
    bank.bank = BankMail::BankLeft(true, 0, 1, 0);
    TripPlan const bankSame = UnspentPlan(bank, UnspentNowOf(0, 0, 0, 0, 0, 20, 1), 0, 0, 0);
    Add(checks, "unspent bank: a visit that moved nothing, offered again at the same room and due: no bank stop",
        !PlanOffers(bankSame, ErrandKind::BankWithdraw), Describe(bankSame));
    TripPlan const bankAgain = UnspentPlan(bank, UnspentNowOf(0, 0, 0, 0, 0, 20, 1), 0, 0, 0);
    Add(checks, "unspent bank: and at a later check as well", !PlanOffers(bankAgain, ErrandKind::BankWithdraw),
        Describe(bankAgain));
    BankMail::UnspentRecord bankFreed = bank;
    TripPlan const bankSlot = UnspentPlan(bankFreed, UnspentNowOf(1, 0, 0, 0, 0, 20, 1), 0, 0, 0);
    Add(checks, "unspent bank: one slot freed, the bank offer returns and the record ends",
        PlanOffers(bankSlot, ErrandKind::BankWithdraw) && !bankFreed.bank.on, Describe(bankSlot));
    BankMail::UnspentRecord bankDue = bank;
    TripPlan const bankMore = UnspentPlan(bankDue, UnspentNowOf(0, 0, 0, 0, 0, 20, 2), 0, 0, 0);
    Add(checks, "unspent bank: one more item due, the bank offer returns",
        PlanOffers(bankMore, ErrandKind::BankWithdraw), Describe(bankMore));
    // The visit had nothing to deposit; kept stock looted since gives the deposit leg a slot: offered again. The
    // control, the same record at no more deposit slots, stays quiet
    BankMail::UnspentRecord bankLooted = bank;
    BankMail::UnspentOffer const lootedRead =
        BankMail::CountedOffer(bankLooted, UnspentNowOf(0, 0, 0, 0, 0, 20, 1, 1), {0, 0, 0});
    Add(checks, "unspent bank: deposit slots rose since the visit, the record ends and the bank is offered again",
        !lootedRead.bankHeld && !bankLooted.bank.on, "held=" + std::to_string(lootedRead.bankHeld));
    BankMail::UnspentRecord bankQuiet = bank;
    BankMail::UnspentOffer const quietRead =
        BankMail::CountedOffer(bankQuiet, UnspentNowOf(0, 0, 0, 0, 0, 20, 1, 0), {0, 0, 0});
    Add(checks, "unspent bank: control: the same deposit slots keep the record",
        quietRead.bankHeld && bankQuiet.bank.on, "held=" + std::to_string(quietRead.bankHeld));
    BankMail::UnspentRecord bankMoved;
    bankMoved.bank = BankMail::BankLeft(false, 0, 1, 0);
    TripPlan const bankNone = UnspentPlan(bankMoved, UnspentNowOf(0, 0, 0, 0, 0, 20, 1), 0, 0, 0);
    Add(checks, "unspent bank: control: a visit that moved something stores no record, the bank offer stands",
        PlanOffers(bankNone, ErrandKind::BankWithdraw), Describe(bankNone));

    // Wanted lines no live lot satisfied
    BankMail::UnspentRecord wanted;
    wanted.auction = BankMail::AuctionLeft(20, false, true);
    TripPlan const wantedSame = UnspentPlan(wanted, UnspentNowOf(5, 0, 0, 5000, 4000), 0, 0, 5000);
    Add(checks, "unspent auction: wanted lines the visit could not buy make no offer at the same money",
        !PlanOffers(wantedSame, ErrandKind::Auction), Describe(wantedSame));
    TripPlan const wantedRicher = UnspentPlan(wanted, UnspentNowOf(5, 0, 0, 5000, 4500), 0, 0, 5000);
    Add(checks, "unspent auction: more money to spend, the wanted offer returns",
        PlanOffers(wantedRicher, ErrandKind::Auction), Describe(wantedRicher));
}

// Stock worth more listed than sold earns a trip to an auctioneer when the gain beats the detour; little stock far
// away is refused and the plan goes on; no stock or an ungoverned bot makes no auction offer
inline void AuctionScenarios(std::vector<Check>& checks)
{
    ErrandSnapshot stock = GovernedBot(10, 0);
    stock.AuctionStockWorth = 5000;
    WithServices(stock, {}, {{AUCTIONEER_ID, At(300.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const stockPlan = Plan(stock, Request(stock), TripProviders());
    Add(checks, "auction: stock 5000 c above the vendor's payout earns a trip to the auctioneer",
        stockPlan.Stops.size() == 1 && !stockPlan.Stops[0].OnRoute &&
            HasErrand(stockPlan.Stops[0], ErrandKind::Auction) && stockPlan.Refused.empty(),
        Describe(stockPlan));

    ErrandSnapshot little = stock;
    little.AuctionStockWorth = 400;
    TripPlan const littlePlan = Plan(little, Request(little), TripProviders());
    Add(checks, "auction: little stock (400 c) far from an auctioneer is refused as detour_not_worth",
        littlePlan.Stops.empty() && littlePlan.Refused.size() == 1 &&
            littlePlan.Refused[0].Offer.Kind == ErrandKind::Auction &&
            std::string(littlePlan.Refused[0].Reason) == "detour_not_worth",
        Describe(littlePlan));

    ErrandSnapshot none = stock;
    none.AuctionStockWorth = 0;
    ErrandSnapshot ungoverned = stock;
    ungoverned.Governed = false;
    bool offered = false;
    for (ErrandSnapshot const* bot : {&none, &ungoverned})
        for (ErrandOffer const& offer : CollectOffers(*bot, TripProviders()))
            offered = offered || offer.Kind == ErrandKind::Auction;
    Add(checks, "auction: no stock, or a bot the bank rule does not govern, makes no auction offer", !offered,
        offered ? "an auction offer" : "none");

    // noauction (AH20): the same stock and auctioneer, the auction offers dropped as the errand start does for a bot
    // carrying the constraint: no stop with an auction; without it the stop is there
    std::vector<ErrandOffer> held = CollectOffers(stock, TripProviders());
    DropAuctionOffers(held);
    TripPlan const heldPlan = PlanTrip(Request(stock), stock.Stops, held);
    bool heldAuction = false;
    for (TripStop const& stop : heldPlan.Stops)
        heldAuction = heldAuction || HasErrand(stop, ErrandKind::Auction);
    Add(checks, "auction: a bot with noauction plans no auctioneer stop where one is otherwise planned",
        !heldAuction && heldPlan.Stops.empty() && heldPlan.Refused.empty() &&
            HasErrand(stockPlan.Stops[0], ErrandKind::Auction),
        Describe(heldPlan));

    // Buying (WA4b): wanted lines alone earn the trip, and a stop's worth is what it sells and buys together
    ErrandSnapshot wanted = stock;
    wanted.AuctionStockWorth = 0;
    wanted.AuctionWantedWorth = 5000;
    TripPlan const wantedPlan = Plan(wanted, Request(wanted), TripProviders());
    Add(checks, "auction: wanted lines worth 5000 c and no stock earn a trip to the auctioneer",
        wantedPlan.Stops.size() == 1 && HasErrand(wantedPlan.Stops[0], ErrandKind::Auction) &&
            wantedPlan.Refused.empty(),
        Describe(wantedPlan));

    ErrandSnapshot both = stock;
    both.AuctionStockWorth = 400;
    both.AuctionWantedWorth = 4600;
    float sumWorth = 0.0f;
    for (ErrandOffer const& offer : CollectOffers(both, TripProviders()))
        if (offer.Kind == ErrandKind::Auction)
            sumWorth += offer.WorthCopper;
    TripPlan const bothPlan = Plan(both, Request(both), TripProviders());
    Add(checks, "auction: stock 400 c and wanted lines 4600 c make one offer worth 5000 c, a trip",
        sumWorth == 5000.0f && bothPlan.Stops.size() == 1 && HasErrand(bothPlan.Stops[0], ErrandKind::Auction),
        std::to_string(sumWorth) + "; " + Describe(bothPlan));

    ErrandSnapshot wantedUngoverned = wanted;
    wantedUngoverned.Governed = false;
    bool wantedOffered = false;
    for (ErrandOffer const& offer : CollectOffers(wantedUngoverned, TripProviders()))
        wantedOffered = wantedOffered || offer.Kind == ErrandKind::Auction;
    Add(checks, "auction: wanted lines of a bot the bank rule does not govern make no auction offer", !wantedOffered,
        wantedOffered ? "an auction offer" : "none");

    // A vendor stop with an auctioneer, a banker and a mailbox within the join distance: listing comes after the sale
    // and before the mailbox and the deposit (which would bank the stock); the mailbox before the deposit since economy
    // EC15a (the town run's order: a purchase is taken from the mail before the craft, the craft before the deposit)
    ErrandSnapshot town = GovernedBot(0, 12);
    town.AuctionStockWorth = 400;
    town.BankDepositSlots = 2;
    town.MailWaiting = 2;
    WithServices(town, {{HUB_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}},
                 {{AUCTIONEER_ID, At(310.0f, 10.0f), SERVICE_AUCTIONEER},
                  {BANKER_ID, At(290.0f, -10.0f), SERVICE_BANKER},
                  {MAILBOX_ID, At(320.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const townPlan = Plan(town, Request(town), TripProviders());
    std::string order;
    for (TripStop const& stop : townPlan.Stops)
        for (ErrandOffer const& errand : stop.Errands)
            order += std::string(order.empty() ? "" : ", ") + ErrandKindName(errand.Kind);
    bool const ordered = townPlan.Stops.size() == 1 && order.find("sell") < order.find("auction") &&
                         order.find("auction") < order.find("mail") &&
                         order.find("mail") < order.find("bank_deposit") &&
                         order.find("bank_deposit") != std::string::npos;
    Add(checks, "auction: little stock joins the town stop; sale, listing, mailbox, deposit in that order",
        ordered && OrderHolds(townPlan), order);

    // NR12b: banked sale stock is one errand of a banker and an auctioneer after it, 100 yd apart as in Stormwind and
    // Orgrimmar, weighed against the detour of both; never a banker after the auction, never one stop without the other
    auto const stockStops = [](TripPlan const& plan, std::size_t& bankAt, std::size_t& auctionAt)
    {
        bankAt = auctionAt = plan.Stops.size();
        for (std::size_t s = 0; s < plan.Stops.size(); ++s)
            for (ErrandOffer const& errand : plan.Stops[s].Errands)
            {
                if (errand.Kind == ErrandKind::BankWithdraw && errand.Id == STOCK_WITHDRAW_ID)
                    bankAt = s;
                if (errand.Kind == ErrandKind::Auction && auctionAt == plan.Stops.size())
                    auctionAt = s;
            }
    };
    ErrandSnapshot banked = GovernedBot(10, 0);
    banked.BankStockWorth = 5000;
    WithServices(
        banked, {},
        {{BANKER_ID, At(300.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const bankedPlan = Plan(banked, Request(banked), TripProviders());
    std::size_t bankAt = 0;
    std::size_t auctionAt = 0;
    stockStops(bankedPlan, bankAt, auctionAt);
    Add(checks, "NR12b: banked stock 5000 c alone draws the auctioneer, and the banker before it fetches the stock",
        bankedPlan.Stops.size() == 2 && bankAt == 0 && auctionAt == 1 && bankedPlan.Refused.empty() &&
            OrderHolds(bankedPlan),
        Describe(bankedPlan));

    ErrandSnapshot beyond = banked;
    WithServices(
        beyond, {},
        {{BANKER_ID, At(500.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const beyondPlan = Plan(beyond, Request(beyond), TripProviders());
    stockStops(beyondPlan, bankAt, auctionAt);
    Add(checks, "NR12b: a banker beyond the auctioneer is walked to first: no bank stop after the auction fetches it",
        beyondPlan.Stops.size() == 2 && bankAt == 0 && auctionAt == 1, Describe(beyondPlan));

    ErrandSnapshot together = banked;
    WithServices(
        together, {},
        {{BANKER_ID, At(300.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(320.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const togetherPlan = Plan(together, Request(together), TripProviders());
    stockStops(togetherPlan, bankAt, auctionAt);
    Add(checks, "NR12b: a banker beside the auctioneer: one stop, the withdrawal before the listing",
        togetherPlan.Stops.size() == 1 && bankAt == 0 && auctionAt == 0 && OrderHolds(togetherPlan),
        Describe(togetherPlan));

    ErrandSnapshot noAuctioneer = banked;
    WithServices(noAuctioneer, {}, {{BANKER_ID, At(300.0f, 0.0f), SERVICE_BANKER}});
    TripPlan const noAuctioneerPlan = Plan(noAuctioneer, Request(noAuctioneer), TripProviders());
    ErrandSnapshot littleBanked = banked;
    littleBanked.BankStockWorth = 400;
    TripPlan const littlePlanBanked = Plan(littleBanked, Request(littleBanked), TripProviders());
    bool fetchedAlone = PlanHasKind(noAuctioneerPlan, ErrandKind::BankWithdraw) ||
                        PlanHasKind(littlePlanBanked, ErrandKind::BankWithdraw);
    for (TripPlan const* plan : {&noAuctioneerPlan, &littlePlanBanked})
        for (Refusal const& refusal : plan->Refused)
            fetchedAlone = fetchedAlone || refusal.Offer.Kind == ErrandKind::BankWithdraw;
    Add(checks,
        "NR12b: no auctioneer, or little stock whose auction does not pay its detour: no withdrawal, and no row of "
        "one (the auction's refusal says why)",
        !fetchedAlone && noAuctioneerPlan.Stops.empty() && littlePlanBanked.Stops.empty(),
        Describe(noAuctioneerPlan) + "; " + Describe(littlePlanBanked));

    // The review's probes: an auctioneer with no banker in reach, or one beyond the walk limit, makes no trip; the
    // refusal is the auction's, worth the stock's gain
    auto const refusedAs = [](TripPlan const& plan, char const* reason)
    {
        return plan.Stops.empty() && plan.Refused.size() == 1 && plan.Refused[0].Offer.Kind == ErrandKind::Auction &&
               std::string(plan.Refused[0].Reason) == reason && plan.Refused[0].Offer.WorthCopper == 5000.0f;
    };
    ErrandSnapshot noBanker = banked;
    WithServices(noBanker, {}, {{AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const noBankerPlan = Plan(noBanker, Request(noBanker), TripProviders());
    Add(checks, "NR12b: banked stock, an auctioneer and no banker: no trip, the auction refused no_stop",
        refusedAs(noBankerPlan, "no_stop"), Describe(noBankerPlan));

    ErrandSnapshot farBanker = banked;
    WithServices(
        farBanker, {},
        {{BANKER_ID, At(-3500.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const farBankerPlan = Plan(farBanker, Request(farBanker), TripProviders());
    Add(checks, "NR12b: the banker 3500 yd behind, beyond the walk limit: no trip, the auction refused too_far",
        refusedAs(farBankerPlan, "too_far"), Describe(farBankerPlan));

    // The banker's detour counts: 1200 c banked with the banker 2000 yd behind is refused as 1200 c in the bags is at
    // 2000 yd. A gain of the auction's detour and half a visit pays with the banker beside the auctioneer (one stop),
    // not with it 100 yd away (a stop of its own, priced by its walk and visit since NQ8); 2500 c do
    ErrandSnapshot behind = banked;
    behind.BankStockWorth = 1200;
    WithServices(
        behind, {},
        {{BANKER_ID, At(-2000.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const behindPlan = Plan(behind, Request(behind), TripProviders());
    ErrandSnapshot bagsFar = GovernedBot(10, 0);
    bagsFar.AuctionStockWorth = 1200;
    WithServices(bagsFar, {}, {{AUCTIONEER_ID, At(2000.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const bagsFarPlan = Plan(bagsFar, Request(bagsFar), TripProviders());
    SlotRates const& rates = behind.Rates;
    float const halfVisit = 0.5f * STOP_VISIT_MINUTES * rates.EarnCopperPerMinute;
    uint32_t const betweenStops =
        static_cast<uint32_t>(DetourCost(rates, WalkMinutes(400.0f, RUN_YARDS_PER_SECOND), true) + halfVisit);
    ErrandSnapshot beside = behind;
    beside.BankStockWorth = betweenStops;
    WithServices(
        beside, {},
        {{BANKER_ID, At(390.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const besidePlan = Plan(beside, Request(beside), TripProviders());
    ErrandSnapshot onWay = beside;
    WithServices(
        onWay, {},
        {{BANKER_ID, At(300.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const onWayLittle = Plan(onWay, Request(onWay), TripProviders());
    onWay.BankStockWorth = 2500;
    TripPlan const onWayPlan = Plan(onWay, Request(onWay), TripProviders());
    stockStops(onWayPlan, bankAt, auctionAt);
    Add(checks,
        "NR12b: 1200 c banked pays no 9.5 min bank detour (refused detour_not_worth, as 1200 c in the bags far away); "
        "the auction's detour and half a visit pay at a banker beside the auctioneer, not at one 100 yd before it; "
        "2500 c do",
        behindPlan.Stops.empty() && behindPlan.Refused.size() == 1 &&
            std::string(behindPlan.Refused[0].Reason) == "detour_not_worth" &&
            behindPlan.Refused[0].CostCopper > behindPlan.Refused[0].Offer.WorthCopper && bagsFarPlan.Stops.empty() &&
            besidePlan.Stops.size() == 1 && PlanHasKind(besidePlan, ErrandKind::BankWithdraw) &&
            onWayLittle.Stops.empty() && onWayPlan.Stops.size() == 2 && bankAt == 0 && auctionAt == 1,
        Describe(behindPlan) + "; " + Describe(bagsFarPlan) + "; " + Describe(besidePlan) + "; " +
            Describe(onWayLittle) + "; " + Describe(onWayPlan));

    // An auction stop the bags' stock earns: the banker 2000 yd behind joins in front of it, priced by its walk and
    // visit (NQ8): a banked gain half a visit below that stays out
    ErrandSnapshot bagsAndBank = behind;
    bagsAndBank.AuctionStockWorth = 5000;
    bagsAndBank.BankStockWorth =
        static_cast<uint32_t>(DetourCost(rates, WalkMinutes(4000.0f, RUN_YARDS_PER_SECOND), false) - halfVisit);
    TripPlan const bagsOnlyPlan = Plan(bagsAndBank, Request(bagsAndBank), TripProviders());
    stockStops(bagsOnlyPlan, bankAt, auctionAt);
    bool const bagsOnly = bagsOnlyPlan.Stops.size() == 1 && auctionAt == 0 && bankAt == 1 &&
                          bagsOnlyPlan.Refused.size() == 1 &&
                          bagsOnlyPlan.Refused[0].Offer.Kind == ErrandKind::BankWithdraw;
    bagsAndBank.BankStockWorth = 20000;
    TripPlan const bagsBankPlan = Plan(bagsAndBank, Request(bagsAndBank), TripProviders());
    stockStops(bagsBankPlan, bankAt, auctionAt);
    Add(checks,
        "NR12b: with 5000 c in the bags the auction stop opens alone; the banker 2000 yd behind joins in front of it "
        "for 20000 c banked, not for half a visit less than its walk and visit",
        bagsOnly && bagsBankPlan.Stops.size() == 2 && bankAt == 0 && auctionAt == 1 && bagsBankPlan.Refused.empty(),
        Describe(bagsOnlyPlan) + "; " + Describe(bagsBankPlan));

    // The pair is a detour like any other (PW13): two flight nodes worth more open two detours and the banker and
    // the auctioneer behind them two more
    ErrandSnapshot pairBot = banked;
    pairBot.BankStockWorth = 20000;
    pairBot.FlightNodes = {{HUB_QUEST, ENDER, At(0.0f, 600.0f), 50000.0f},
                           {FAR_QUEST, ENDER, At(0.0f, -600.0f), 50000.0f}};
    WithServices(
        pairBot, {},
        {{BANKER_ID, At(600.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(700.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const pairPlan = Plan(pairBot, Request(pairBot), TripProviders());
    stockStops(pairPlan, bankAt, auctionAt);
    Add(checks, "NR12b: the banker is a detour like any other: the pair is taken beside two flight nodes",
        DetourStops(pairPlan) >= 4 && PlanHasKind(pairPlan, ErrandKind::BankWithdraw) &&
            PlanHasKind(pairPlan, ErrandKind::Auction) && bankAt < auctionAt && auctionAt < pairPlan.Stops.size() &&
            pairPlan.Refused.empty(),
        Describe(pairPlan));

    // A bank beside an auction house beyond the walk limit is no pair's banker for a plain auctioneer short of it: the
    // auction would join the bank's stop and leave the auctioneer's stop empty (the review's fuzz case)
    ErrandSnapshot bankHouse = banked;
    bankHouse.BankStockWorth = 20000;
    WithServices(bankHouse, {},
                 {{AUCTIONEER_ID, At(3800.0f, 0.0f), SERVICE_AUCTIONEER},
                  {BANKER_ID, At(4300.0f, 0.0f), SERVICE_BANKER},
                  {AUCTIONEER_ID, At(4320.0f, 0.0f), SERVICE_AUCTIONEER}});
    TripPlan const bankHousePlan = Plan(bankHouse, Request(bankHouse), TripProviders());
    Add(checks, "NR12b: a bank and auction house beyond the walk limit pairs with no auctioneer short of it: no trip",
        bankHouse.Stops.size() == 2 && bankHousePlan.Stops.empty() && bankHousePlan.Refused.size() == 1 &&
            bankHousePlan.Refused[0].Offer.Kind == ErrandKind::Auction &&
            std::string(bankHousePlan.Refused[0].Reason) == "too_far",
        Describe(bankHousePlan));

    // The running trip's flags: the bank visit finds the stock due for an auction ahead, not for one that ran
    struct ListStop
    {
        std::vector<ErrandTask> tasks;
    };
    ListStop const other = {{{.Step = ErrandStep::Vendor}}};
    ListStop const toDo = {{{.Step = ErrandStep::Auction, .Kind = ErrandKind::Auction}}};
    ListStop const done = {{{.Step = ErrandStep::Auction, .Kind = ErrandKind::Auction, .State = TaskState::Done}}};
    std::vector<ListStop> const ahead = {other, toDo};
    std::vector<ListStop> const here = {toDo};
    std::vector<ListStop> const ran = {done, other};
    std::vector<ListStop> const earlier = {toDo, other};
    Add(checks, "NR12b: due for an auction stop after the bank stop or at it, not when it precedes the bank stop",
        AuctionAhead(ahead, 0) && AuctionAhead(here, 0) && !AuctionAhead(ran, 1) && !AuctionAhead(earlier, 1) &&
            !AuctionAhead(ahead, 2) && !AuctionAhead(ran, 0),
        "");
}

// PN5: a trip takes a ready hand-in on its way: at a stop it makes anyway (within STOP_JOIN_YARDS of its ender) or as
// its own stop within HAND_IN_DETOUR_MINUTES off its legs (420 yd at 7 yd/s). One farther stays the route's, without a
// refusal, named as passed within twice the bound. It never makes a trip of its own
inline void HandInOnTheWay(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(0, 12);
    bot.Stops = {{PLAIN_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}};
    auto const handIn = [](ErrandSnapshot snapshot, float x, float y)
    {
        snapshot.Completed = {{HUB_QUEST, ENDER, false, At(x, y)}};
        return Plan(snapshot, Request(snapshot));
    };
    TripPlan const near = handIn(bot, 300.0f, 30.0f);
    Add(checks, "hand-in: an ender 30 yd from the vendor stop joins it",
        near.Stops.size() == 1 && HasErrand(near.Stops[0], ErrandKind::TurnIn) && near.Refused.empty() &&
            near.Passed.empty(),
        Describe(near));
    TripPlan const onWay = handIn(bot, 150.0f, 50.0f);
    Add(checks, "hand-in: an ender on the way is its own stop before the vendor",
        onWay.Stops.size() == 2 && HasErrand(onWay.Stops[0], ErrandKind::TurnIn) && onWay.Stops[1].Id == PLAIN_VENDOR &&
            !onWay.Stops[0].OpensTrip && onWay.Refused.empty() && onWay.Passed.empty(),
        Describe(onWay));
    TripPlan const passed = handIn(bot, 300.0f, 600.0f);
    Add(checks, "hand-in: an ender 600 yd off the way is no stop and is named as passed",
        passed.Stops.size() == 1 && !HasErrand(passed.Stops[0], ErrandKind::TurnIn) && passed.Refused.empty() &&
            passed.Passed.size() == 1 && passed.Passed[0].Offer.Id == HUB_QUEST &&
            passed.Passed[0].DetourMinutes > HAND_IN_DETOUR_MINUTES,
        Describe(passed));
    TripPlan const far = handIn(bot, 150.0f, 1000.0f);
    Add(checks, "hand-in: an ender 1000 yd off the way is neither a stop nor passed",
        far.Stops.size() == 1 && !HasErrand(far.Stops[0], ErrandKind::TurnIn) && far.Refused.empty() &&
            far.Passed.empty(),
        Describe(far));
    ErrandSnapshot idle = bot;
    idle.FreeSlots = 10;
    idle.SellableSlots = 0;
    TripPlan const none = handIn(idle, 150.0f, 0.0f);
    Add(checks, "hand-in: with no other stop there is no trip",
        none.Stops.empty() && none.Refused.empty() && none.Passed.empty(), Describe(none));

    // With an order the detour is measured on the trip as walked: the ordered vendor first, its stop the start's to add
    auto const orderedHandIn = [](ErrandSnapshot snapshot, float x, float y)
    {
        snapshot.Completed = {{HUB_QUEST, ENDER, false, At(x, y)}};
        TripRequest request = Request(snapshot);
        request.OrderedEntry = PLAIN_VENDOR;
        request.OrderedPlace = At(300.0f, 0.0f);
        return Plan(snapshot, request);
    };
    TripPlan const ordered = orderedHandIn(bot, 150.0f, 50.0f);
    Add(checks, "hand-in: with an ordered vendor an ender on the way stays ahead of it",
        ordered.Stops.size() == 2 && HasErrand(ordered.Stops[0], ErrandKind::TurnIn) &&
            ordered.Stops[1].Id == PLAIN_VENDOR && ordered.BeforeOrdered == 1,
        Describe(ordered));
    TripPlan const onlyOrdered = orderedHandIn(idle, 150.0f, 50.0f);
    Add(checks, "hand-in: a trip whose only stop is the ordered one takes the ender on the way",
        onlyOrdered.Stops.size() == 1 && HasErrand(onlyOrdered.Stops[0], ErrandKind::TurnIn) &&
            onlyOrdered.BeforeOrdered == 1 && onlyOrdered.Passed.empty(),
        Describe(onlyOrdered));
    TripPlan const orderedPast = orderedHandIn(idle, 300.0f, 600.0f);
    Add(checks, "hand-in: a trip whose only stop is the ordered one names the passed ender",
        orderedPast.Stops.empty() && orderedPast.Passed.size() == 1 && orderedPast.BeforeOrdered == 0,
        Describe(orderedPast));

    // The withdrawal and the listing keep their order around a hand-in's stop between them
    ErrandSnapshot banked = GovernedBot(10, 0);
    banked.BankStockWorth = 5000;
    WithServices(
        banked, {},
        {{BANKER_ID, At(100.0f, 0.0f), SERVICE_BANKER}, {AUCTIONEER_ID, At(400.0f, 0.0f), SERVICE_AUCTIONEER}});
    banked.Completed = {{HUB_QUEST, ENDER, false, At(250.0f, 20.0f)}};
    TripPlan const pair = Plan(banked, Request(banked), TripProviders());
    Add(checks, "hand-in: between a bank stop and its auction stop the auction stays ahead of the bank",
        pair.Stops.size() == 3 && HasErrand(pair.Stops[0], ErrandKind::BankWithdraw) &&
            HasErrand(pair.Stops[1], ErrandKind::TurnIn) && HasErrand(pair.Stops[2], ErrandKind::Auction),
        Describe(pair));

    // A craft without a station is done wherever the trip stops: the ender's place is no stop for it either
    ErrandOffer craft;
    craft.Kind = ErrandKind::Craft;
    craft.WorthCopper = 50000.0f;
    ErrandSnapshot quest = idle;
    quest.Completed = {{HUB_QUEST, ENDER, false, At(300.0f, 0.0f)}};
    std::vector<ErrandOffer> offers = CollectOffers(quest, TravelProviders());
    offers.push_back(craft);
    TripPlan const crafted = PlanTrip(Request(quest), {}, offers);
    Add(checks, "hand-in: a craft without a station opens no stop at an ender", crafted.Stops.empty(),
        Describe(crafted));
}

// ---- The invariant search (WB8) ----

// A small deterministic generator (xorshift64*): the seed is printed, the failing case is replayable
struct Rng
{
    uint64_t State;
    explicit Rng(uint64_t seed) : State(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    uint64_t Next()
    {
        State ^= State >> 12;
        State ^= State << 25;
        State ^= State >> 27;
        return State * 0x2545F4914F6CDD1Dull;
    }
    uint32_t Below(uint32_t n) { return n ? static_cast<uint32_t>(Next() % n) : 0; }
    float Range(float lo, float hi) { return lo + static_cast<float>(Next() % 100001) / 100000.0f * (hi - lo); }
    bool Chance(uint32_t percent) { return Below(100) < percent; }
};

inline SlotRates RandomRates(Rng& rng)
{
    SlotRates rates;
    if (rng.Chance(50))
        return CurrentRates(SlotMeasure{}, DEFAULT_SLOT_BANDS[rng.Below(LEVEL_BAND_COUNT)]);

    SlotMeasure measured;  // t is read through CurrentRates, as every live price reads it (at least a visit)
    measured.HasTrip = true;
    measured.TripMinutes = rng.Chance(10) ? 0.0f : rng.Range(0.1f, 20.0f);
    rates.LootSlotsPerHour = rng.Range(0.0f, 60.0f);
    rates.TripMinutes = CurrentRates(measured, DEFAULT_SLOT_BANDS[0]).TripMinutes;
    rates.LostCopperPerHour = rng.Range(0.0f, 2000.0f);
    rates.EarnCopperPerMinute = rng.Chance(10) ? 0.0f : rng.Range(1.0f, 3000.0f);
    return rates;
}

inline float RandomUnit(Rng& rng)
{
    switch (rng.Below(8))
    {
        case 0:
            return std::nanf("");
        case 1:
            return rng.Range(-9.0f, 9.0f);  // outside -1..1: the mapping clamps
        default:
            return rng.Range(-1.0f, 1.0f);
    }
}

inline ErrandPlace RandomPlace(Rng& rng) { return At(rng.Range(-900.0f, 900.0f), rng.Range(-900.0f, 900.0f)); }

inline ErrandSnapshot RandomSnapshot(Rng& rng, bool withMail, bool withBank)
{
    ErrandSnapshot bot = Bot(rng.Below(30), rng.Below(30));
    bot.Level = 1 + rng.Below(80);
    bot.Rates = RandomRates(rng);
    bot.MinutesToNextStop = rng.Range(0.0f, 60.0f);
    bot.Governed = rng.Chance(80);
    bot.Orderliness = RandomUnit(rng);
    bot.MailDefaultWorth = rng.Chance(50) ? 100 : rng.Below(1000);
    if (withMail)
    {
        bot.MailWaiting = rng.Chance(20) ? 65535 : rng.Below(60);
        if (rng.Chance(30))
            bot.MailSeenCopper = rng.Chance(10) ? 0xFFFFFFFFu : rng.Below(20000);
        if (rng.Chance(30))
            bot.MailExpectedCopper = rng.Chance(10) ? 0xFFFFFFFFu : rng.Below(50000);
    }
    if (withBank)
    {
        bot.BankDueCount = rng.Below(4);
        bot.BankDueWorth = bot.BankDueCount ? (rng.Chance(10) ? 0xFFFFFFFFu : rng.Below(20000)) : 0;
        bot.BankDepositSlots = rng.Below(6);
    }
    std::vector<ServiceStop> vendors;
    for (uint32_t i = rng.Below(3); i > 0; --i)
        vendors.push_back(
            {HUB_VENDOR + i, RandomPlace(rng), rng.Chance(30) ? SERVICE_VENDOR | SERVICE_REPAIR : SERVICE_VENDOR});
    std::vector<ServiceStop> extras;
    for (uint32_t i = rng.Below(3); i > 0; --i)
        extras.push_back({MAILBOX_ID + i, RandomPlace(rng), SERVICE_MAILBOX});
    for (uint32_t i = rng.Below(3); i > 0; --i)
        extras.push_back({BANKER_ID + i, RandomPlace(rng), SERVICE_BANKER});
    if (rng.Chance(30))
    {
        bot.Profession = {PROFESSION_SPELL, rng.Chance(50)};
        extras.push_back({PROFESSION_TRAINER, RandomPlace(rng), SERVICE_PROFESSION_TRAINER});
    }
    if (rng.Chance(30))
    {
        bool const station = rng.Chance(70);
        float const worth = rng.Chance(10) ? std::nanf("") : rng.Chance(10) ? -5.0f : rng.Range(0.0f, 50000.0f);
        bot.Craft = {CRAFT_SPELL, station ? CRAFT_FOCUS : 0, worth};
        if (station)
            extras.push_back({STATION, RandomPlace(rng), SERVICE_STATION});
    }
    WithServices(bot, vendors, extras);
    return bot;
}

inline std::vector<TripStop> RandomRoute(Rng& rng, ErrandSnapshot const& bot)
{
    std::vector<TripStop> route;
    if (!bot.Stops.empty() && rng.Chance(40))
    {
        ServiceStop const& pick = bot.Stops[rng.Below(static_cast<uint32_t>(bot.Stops.size()))];
        route.push_back({pick.Place, pick.Services, pick.Id, 0, false, 0.0f, {}});
    }
    return route;
}

inline std::string Replay(uint64_t seed, uint32_t iteration, TripPlan const& plan)
{
    return "seed " + std::to_string(seed) + " iteration " + std::to_string(iteration) + ": " + Describe(plan);
}

// A bot with many paying errands: flight nodes, auction and bank stock, an auctioneer and the random bank and mail
// needs, so its trips open more than a stop or two (the detour search and the stops-per-trip print)
inline ErrandSnapshot CrowdedSnapshot(Rng& rng)
{
    ErrandSnapshot bot = RandomSnapshot(rng, true, true);
    bot.Governed = true;
    for (uint32_t i = rng.Below(7); i > 0; --i)
        bot.FlightNodes.push_back({FAR_QUEST + 100 + i, ENDER, RandomPlace(rng), rng.Range(300.0f, 15000.0f)});
    bot.AuctionStockWorth = rng.Chance(50) ? rng.Below(12000) : 0;
    bot.BankStockWorth = rng.Chance(30) ? rng.Below(20000) : 0;
    std::vector<ServiceStop> auctioneers;
    for (uint32_t i = rng.Below(3); i > 0; --i)
        auctioneers.push_back({AUCTIONEER_ID + i, RandomPlace(rng), SERVICE_AUCTIONEER});
    MergeServiceStops(bot.Stops, auctioneers);
    return bot;
}

inline bool HandInStop(TripStop const& stop)
{
    return std::all_of(stop.Errands.begin(), stop.Errands.end(),
                       [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::TurnIn; });
}

inline std::string PlanShape(TripPlan const& plan)
{
    std::string text = Describe(plan);
    for (TripStop const& stop : plan.Stops)
        text += " @" + std::to_string(static_cast<int>(stop.Place.X)) + "," +
                std::to_string(static_cast<int>(stop.Place.Y));
    return text;
}

// 7. Every detour a trip takes is within the walk limit and the trip's detours are worth more than they cost (the
// banker and its auction stop priced as one pair, hand-in stops by their own bound); the same input plans the same
// trip. Prints the stops and minutes a trip takes (the walk its detours add) as the trips of the same bots come out
struct TripStats
{
    uint32_t Trips = 0;
    uint32_t Stops = 0;
    uint32_t MostStops = 0;
    float Minutes = 0.0f;
    float MostMinutes = 0.0f;
};

inline void DetourSearch(std::vector<Check>& checks, uint64_t seed, uint32_t iterations, TripStats* stats = nullptr)
{
    Rng rng(seed ^ 0xD37A11ull);
    std::string far;
    std::string unpaid;
    std::string unstable;
    uint32_t longTrips = 0;
    for (uint32_t i = 0; i < iterations; ++i)
    {
        ErrandSnapshot bot = CrowdedSnapshot(rng);
        bot.Completed = {{FAR_QUEST, ENDER, false, RandomPlace(rng)}};
        TripRequest const request = Request(bot, RandomRoute(rng, bot));
        TripPlan const plan = Plan(bot, request, TripProviders());
        if (PlanShape(Plan(bot, request, TripProviders())) != PlanShape(plan) && unstable.empty())
            unstable = Replay(seed, i, plan);

        uint32_t detours = 0;
        float minutes = 0.0f;
        float worth = 0.0f;
        float cost = 0.0f;
        for (TripStop const& stop : plan.Stops)
        {
            if (stop.OnRoute)
            {
                // The banked stock's withdrawal on a stop the trip makes anyway is part of the auction detour's worth
                for (ErrandOffer const& errand : stop.Errands)
                    if (errand.Kind == ErrandKind::BankWithdraw && errand.Id == STOCK_WITHDRAW_ID)
                        worth += errand.WorthCopper;
                continue;
            }

            ++detours;
            minutes += stop.DetourMinutes;
            if (!(stop.DetourMinutes <= ERRAND_MAX_WALK_MINUTES) && far.empty())
                far = Replay(seed, i, plan);
            if (HandInStop(stop))
                continue;

            for (ErrandOffer const& errand : stop.Errands)
                worth += errand.WorthCopper;
            cost += DetourCost(bot.Rates, stop.CostMinutes, stop.OpensTrip);
        }
        if (worth > 0.0f && !(worth > cost) && unpaid.empty())
            unpaid = Replay(seed, i, plan) + " worth " + std::to_string(worth) + " cost " + std::to_string(cost);
        longTrips += detours > 3 ? 1 : 0;
        if (stats && detours)
        {
            ++stats->Trips;
            stats->Stops += detours;
            stats->MostStops = std::max(stats->MostStops, detours);
            stats->Minutes += minutes;
            stats->MostMinutes = std::max(stats->MostMinutes, minutes);
        }
    }
    std::string const text = std::to_string(iterations) + " crowded bots, seed " + std::to_string(seed);
    Add(checks, "search: every detour is within the walk limit", far.empty(), text + "; " + far);
    Add(checks, "search: the detours of a trip are worth more than they cost", unpaid.empty(), text + "; " + unpaid);
    Add(checks, "search: the same input plans the same trip, stops and refusals", unstable.empty(),
        text + ", " + std::to_string(longTrips) + " trips with more than three detours; " + unstable);
}

// The stops and minutes a trip takes over the crowded bots of a seed, one line for the step's before and after
inline std::string TripStatsLine(uint64_t seed, uint32_t bots)
{
    TripStats stats;
    std::vector<Check> unused;
    DetourSearch(unused, seed, bots, &stats);
    char line[256];
    float const trips = stats.Trips ? static_cast<float>(stats.Trips) : 1.0f;
    std::snprintf(line, sizeof(line),
                  "trips of %u crowded bots (seed %llu): %u with detours, stops per trip %.2f (most %u), detour walk "
                  "minutes per trip %.2f (longest %.2f)",
                  bots, static_cast<unsigned long long>(seed), stats.Trips, stats.Stops / trips, stats.MostStops,
                  stats.Minutes / trips, stats.MostMinutes);
    return line;
}

// Invariants over seeded random snapshots (band and free rates, any orderliness, huge counts):
//  1. unopened mail alone never earns a detour (WB.4)
//  2. no bank or mail errand for a bot the bank rule does not govern
//  3. at a shared stop: banker withdrawal before the sale, the sale before the mailbox
//  4. every provider's worth is finite and not negative
//  5. a craft is done only at a stop with its station, a craft without one only at a stop the trip makes anyway
//  6. hand-ins add only stops of hand-ins within HAND_IN_DETOUR_MINUTES: every other stop and refusal is as without
//     them, and none is refused (PN5)
//  7. DetourSearch: every detour is within the walk limit, the detours of a trip pay, the plan is the same for the
//     same input
inline void InvariantSearch(std::vector<Check>& checks, uint64_t seed, uint32_t iterations)
{
    Rng rng(seed);
    std::string unopened;
    std::string ungoverned;
    std::string order;
    std::string worth;
    std::string craft;
    std::string handIn;
    uint32_t handIns = 0;
    uint32_t handInStops = 0;
    uint32_t crafts = 0;
    uint32_t mailJoined = 0;
    uint32_t detoured = 0;
    uint32_t withBankMail = 0;
    for (uint32_t i = 0; i < iterations; ++i)
    {
        // 1: mail only
        ErrandSnapshot mail = RandomSnapshot(rng, true, false);
        mail.Governed = true;
        mail.MailSeenCopper = 0;
        mail.MailExpectedCopper = 0;
        mail.SellableSlots = 0;
        mail.Completed.clear();
        mail.Profession = {};  // the mail is the only errand of this case
        mail.Craft = {};
        TripPlan const mailPlan = Plan(mail, Request(mail, RandomRoute(rng, mail)), TripProviders());
        mailJoined += PlanHasKind(mailPlan, ErrandKind::Mail) ? 1 : 0;
        for (TripStop const& stop : mailPlan.Stops)
            if (!stop.OnRoute && unopened.empty())
                unopened = Replay(seed, i, mailPlan);

        // 2, 3, 4: everything
        ErrandSnapshot all = RandomSnapshot(rng, true, true);
        all.Completed = {{FAR_QUEST, ENDER, false, RandomPlace(rng)}};
        if (!all.Stops.empty())
            all.Completed.push_back({HUB_QUEST, ENDER, false, all.Stops.front().Place});
        std::vector<ErrandOffer> const offers = CollectOffers(all, TripProviders());
        TripRequest const request = Request(all, RandomRoute(rng, all));
        TripPlan const plan = Plan(all, request, TripProviders());
        ErrandSnapshot noQuest = all;
        noQuest.Completed.clear();
        TripPlan const bare = Plan(noQuest, request, TripProviders());
        bool same = bare.Refused.size() == plan.Refused.size();
        std::size_t kept = 0;
        for (TripStop const& stop : plan.Stops)
        {
            bool const handInsOnly =
                !stop.OnRoute && std::all_of(stop.Errands.begin(), stop.Errands.end(), [](ErrandOffer const& errand)
                                             { return errand.Kind == ErrandKind::TurnIn; });
            if (handInsOnly)
            {
                ++handInStops;
                same = same && stop.DetourMinutes <= HAND_IN_DETOUR_MINUTES;
                continue;
            }
            same = same && kept < bare.Stops.size() && bare.Stops[kept].Id == stop.Id &&
                   Yards(bare.Stops[kept].Place, stop.Place) == 0.0f;
            ++kept;
        }
        same = same && kept == bare.Stops.size();
        for (std::size_t r = 0; same && r < plan.Refused.size(); ++r)
            same = plan.Refused[r].Offer.Kind != ErrandKind::TurnIn &&
                   plan.Refused[r].Offer.Kind == bare.Refused[r].Offer.Kind;
        handIns += PlanHasKind(plan, ErrandKind::TurnIn) ? 1 : 0;
        if (!same && handIn.empty())
            handIn = Replay(seed, i, plan);
        detoured += DetourStops(plan) ? 1 : 0;
        for (ErrandOffer const& offer : offers)
        {
            bool const bankMail = offer.Kind == ErrandKind::Mail || offer.Kind == ErrandKind::BankWithdraw ||
                                  offer.Kind == ErrandKind::BankDeposit;
            withBankMail += bankMail ? 1 : 0;
            if (bankMail && !all.Governed && ungoverned.empty())
                ungoverned = Replay(seed, i, plan);
            if ((!std::isfinite(offer.WorthCopper) || offer.WorthCopper < 0.0f) && worth.empty())
                worth = Replay(seed, i, plan) + " worth " + std::to_string(offer.WorthCopper);
        }
        if (!OrderHolds(plan) && order.empty())
            order = Replay(seed, i, plan);
        for (TripStop const& stop : plan.Stops)
            for (ErrandOffer const& errand : stop.Errands)
            {
                if (errand.Kind != ErrandKind::Craft)
                    continue;
                ++crafts;
                bool const atStation = errand.Service == SERVICE_STATION && (stop.Services & SERVICE_STATION);
                bool const joined = !errand.Service && (stop.OnRoute || stop.Errands.size() > 1);
                if (!atStation && !joined && craft.empty())
                    craft = Replay(seed, i, plan);
            }
    }
    std::string const stats = std::to_string(iterations) + " snapshots, seed " + std::to_string(seed);
    Add(checks, "search: unopened mail alone never earns a detour", unopened.empty() && mailJoined > iterations / 20,
        stats + ", mail joined a stop in " + std::to_string(mailJoined) + "; " + unopened);
    Add(checks, "search: no bank or mail errand for an ungoverned bot", ungoverned.empty() && withBankMail > 0,
        stats + ", " + std::to_string(withBankMail) + " bank/mail offers; " + ungoverned);
    Add(checks, "search: bank withdrawal before sale before mailbox at every stop", order.empty() && detoured > 0,
        stats + ", " + std::to_string(detoured) + " plans with detours; " + order);
    Add(checks, "search: every provider's worth is finite and not negative", worth.empty(), stats + "; " + worth);
    Add(checks, "search: a craft only at its station, one without a station only at a stop made anyway",
        craft.empty() && crafts > 0, stats + ", " + std::to_string(crafts) + " crafts on stops; " + craft);
    Add(checks, "search: hand-ins add only their own stops within the bound and are never refused",
        handIn.empty() && handIns > 0 && handInStops > 0,
        stats + ", " + std::to_string(handIns) + " plans with a hand-in, " + std::to_string(handInStops) +
            " stops of hand-ins; " + handIn);
    DetourSearch(checks, seed, iterations / 10);
}

// The repair need's level is WU5's and NQ29's (UpkeepNeeds::RepairLevel): pressing below 30 % while the gold pays an
// item makes a stop of its own; wanted below 50 % only joins a trip made anyway
inline void RepairByNeed(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Stops = {{REPAIR_HUB, At(300.0f, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR}};
    bot.Repair = UpkeepNeeds::RepairLevel(0, 25, CHEAPEST_REPAIR, bot.Money);
    TripPlan const plan = Plan(bot, Request(bot));
    bool const taken = plan.Stops.size() == 1 && plan.Stops[0].Id == REPAIR_HUB &&
                       HasErrand(plan.Stops[0], ErrandKind::Repair) && plan.Refused.empty();
    Add(checks, "repair: gear at 25 % is due and gets its own stop at a repairer", taken, Describe(plan));

    ErrandSnapshot worn = bot;
    worn.Repair = UpkeepNeeds::RepairLevel(0, 30, CHEAPEST_REPAIR, bot.Money);
    ErrandSnapshot poor = bot;
    poor.Money = CHEAPEST_REPAIR - 1;
    poor.Repair = UpkeepNeeds::RepairLevel(1, 0, CHEAPEST_REPAIR, poor.Money);
    TripPlan const wornPlan = Plan(worn, Request(worn));
    TripPlan const poorPlan = Plan(poor, Request(poor));
    // NQ29: the wanted repair is a join offer; with no trip made anyway its detour is refused
    bool const joinOnly = wornPlan.Stops.empty() && wornPlan.Refused.size() == 1 &&
                          wornPlan.Refused[0].Offer.Kind == ErrandKind::Repair &&
                          std::string(wornPlan.Refused[0].Reason) == "detour_not_worth";
    bool const none = joinOnly && poorPlan.Stops.empty() && poorPlan.Refused.empty();
    Add(checks,
        "repair: at 30 % (wanted) no stop of its own (its join offer finds no trip), none when the gold pays no item",
        none, Describe(wornPlan) + "; " + Describe(poorPlan));
}

// The shopping need: one stop at the vendor covering the most due kinds; a kind not due never opens a detour
inline void ShopByCover(std::vector<Check>& checks)
{
    Planner::StockMask const food = Planner::StockBit(Planner::UpkeepStock::Food);
    Planner::StockMask const water = Planner::StockBit(Planner::UpkeepStock::Water);
    ErrandSnapshot bot = Bot(10, 0);
    bot.DueStock = food | water;
    bot.Stops = {{PLAIN_VENDOR, At(200.0f, 0.0f), VendorServices(bot, PLAIN_VENDOR, false, food)},
                 {ROAD_VENDOR, At(900.0f, 0.0f), VendorServices(bot, ROAD_VENDOR, false, food | water)}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const covering = plan.Stops.size() == 1 && plan.Stops[0].Id == ROAD_VENDOR &&
                          plan.Stops[0].Errands.size() == 2 && HasErrand(plan.Stops[0], ErrandKind::Shop) &&
                          plan.Refused.empty();
    Add(checks, "shop: of two vendors the one covering more due kinds is the stop", covering, Describe(plan));

    ErrandSnapshot low = bot;
    low.DueStock = 0;
    low.OtherStock = food;
    TripPlan const lowPlan = Plan(low, Request(low));
    bool const refused = lowPlan.Stops.empty() && lowPlan.Refused.size() == 1 &&
                         lowPlan.Refused[0].Offer.Kind == ErrandKind::Shop &&
                         std::string(lowPlan.Refused[0].Reason) == "detour_not_worth";
    Add(checks, "shop: a stock below target but not due opens no detour", refused, Describe(lowPlan));
}

// Training not yet due joins a trip that passes the class trainer anyway, at no detour
inline void TrainingJoins(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Training = {1, 1, false, CLASS_SPELL};
    TripStop trainer;
    trainer.Place = At(800.0f, 0.0f);
    trainer.Services = SERVICE_TRAINER;
    trainer.Id = TRAINER;
    TripPlan const plan = Plan(bot, Request(bot, {trainer}));
    bool const joined = plan.Stops.size() == 1 && plan.Stops[0].OnRoute && plan.Stops[0].DetourMinutes == 0.0f &&
                        HasErrand(plan.Stops[0], ErrandKind::Train) && plan.Refused.empty();
    Add(checks, "train: training not due joins a trip that passes a trainer", joined, Describe(plan));
}

// NQ32 (NQ.18): a wanted need's errand at hand stops at a repairing vendor the order ended beside; that stop takes
// every wanted offer its services serve (JOIN_WORTH): the repair, the sale, the stock below target and the hand-in 20
// yd away, with no detour of its own and nothing refused
inline void WantedJoinAtStop(std::vector<Check>& checks)
{
    Planner::StockMask const food = Planner::StockBit(Planner::UpkeepStock::Food);
    ErrandSnapshot bot = Bot(10, 5);
    bot.Repair = UpkeepNeeds::RepairLevel(0, 45, CHEAPEST_REPAIR, bot.Money);
    bot.OtherStock = food;
    bot.Completed = {{HUB_QUEST, ENDER, false, At(320.0f, 0.0f)}};
    TripStop vendor;
    vendor.Place = At(300.0f, 0.0f);
    vendor.Services = VendorServices(bot, REPAIR_HUB, true, food);
    vendor.Id = REPAIR_HUB;
    TripPlan const plan = Plan(bot, Request(bot, {vendor}));
    bool const joined = bot.Repair == NeedLevel::Wanted && plan.Stops.size() == 1 && plan.Stops[0].Id == REPAIR_HUB &&
                        plan.Stops[0].OnRoute && HasErrand(plan.Stops[0], ErrandKind::Repair) &&
                        HasErrand(plan.Stops[0], ErrandKind::Sell) && HasErrand(plan.Stops[0], ErrandKind::Shop) &&
                        HasErrand(plan.Stops[0], ErrandKind::TurnIn) && plan.Refused.empty();
    Add(checks,
        "wanted at a stop (NQ32): the repairing vendor's stop takes the wanted repair, sale, stock and the hand-in "
        "beside it, nothing refused",
        joined, Describe(plan));
}

// A vendor stop with the class trainer within STOP_JOIN_YARDS takes training too (WU12 NOTE 3): the stop keeps its own
// entry and carries the trainer's. A vendor farther from the trainer does not, and a trainer's own stop is not retagged
inline void TrainingAtVendor(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Training = {1, 1, false, CLASS_SPELL};
    std::vector<ServiceStop> const trainers = {{TRAINER, At(800.0f, 0.0f), SERVICE_TRAINER}};
    std::vector<ServiceStop> stops = {{PLAIN_VENDOR, At(830.0f, 0.0f), SERVICE_VENDOR},
                                      {ROAD_VENDOR, At(900.0f, 0.0f), SERVICE_VENDOR},
                                      {REPAIR_HUB, At(840.0f, 0.0f), SERVICE_VENDOR | SERVICE_REPAIR},
                                      {TRAINER, At(800.0f, 0.0f), SERVICE_TRAINER}};
    JoinTrainers(stops, trainers, SERVICE_TRAINER);
    bool const tagged = (stops[0].Services & SERVICE_TRAINER) && stops[0].Trainer == TRAINER &&
                        stops[0].Id == PLAIN_VENDOR && (stops[0].Services & SERVICE_VENDOR);
    bool const edge = (stops[2].Services & SERVICE_TRAINER) && stops[2].Trainer == TRAINER;  // 40 yd exactly
    bool const apart = !(stops[1].Services & SERVICE_TRAINER) && stops[1].Trainer == 0;      // 100 yd
    bool const own = stops[3].Trainer == 0 && stops[3].Services == SERVICE_TRAINER;
    Add(checks, "train: a vendor within 40 yd of the trainer carries its service and entry", tagged && edge,
        "stop 0 trainer " + std::to_string(stops[0].Trainer) + ", stop 2 trainer " + std::to_string(stops[2].Trainer));
    Add(checks, "train: a vendor 100 yd from the trainer does not, the trainer's own stop is untouched", apart && own,
        "stop 1 trainer " + std::to_string(stops[1].Trainer));

    auto const asRoute = [](ServiceStop const& stop)
    {
        TripStop route;
        route.Place = stop.Place;
        route.Services = stop.Services;
        route.Id = stop.Id;
        route.Trainer = stop.Trainer;
        return route;
    };
    bot.Stops = stops;
    TripPlan const joined = Plan(bot, Request(bot, {asRoute(stops[0])}));
    bool const joins = joined.Stops.size() == 1 && joined.Stops[0].OnRoute && joined.Stops[0].Id == PLAIN_VENDOR &&
                       joined.Stops[0].Trainer == TRAINER && HasErrand(joined.Stops[0], ErrandKind::Train) &&
                       joined.Refused.empty();
    Add(checks, "train: training not due joins a route vendor stop that carries the trainer", joins, Describe(joined));

    TripPlan const apartPlan = Plan(bot, Request(bot, {asRoute(stops[1])}));
    bool const refused = apartPlan.Stops.size() == 1 && apartPlan.Stops[0].Trainer == 0 &&
                         !HasErrand(apartPlan.Stops[0], ErrandKind::Train) && apartPlan.Refused.size() == 1 &&
                         apartPlan.Refused[0].Offer.Kind == ErrandKind::Train;
    Add(checks, "train: a route vendor 100 yd from the trainer takes no training", refused, Describe(apartPlan));
}

// Due (pressing) training is a trip of its own, to one trainer: the nearer of two
inline void TrainingTrip(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Training = {3, 2, true, CLASS_SPELL};
    bot.Stops = {{FAR_TRAINER, At(-2500.0f, 0.0f), SERVICE_TRAINER}, {TRAINER, At(1500.0f, 0.0f), SERVICE_TRAINER}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const own = plan.Stops.size() == 1 && !plan.Stops[0].OnRoute && plan.Stops[0].Id == TRAINER &&
                     HasErrand(plan.Stops[0], ErrandKind::Train) && plan.Refused.empty();
    Add(checks, "train: a trip of its own once enough levels wait, to the nearer trainer only", own, Describe(plan));
}

// NQ25: the trainer the planner ordered is the trip's first stop whatever its distance (30 minutes at 7 yd/s: 12600
// yd), an unordered one is not; a trip stop of the same trainer is moved, not doubled; a refused spawn adds none.
// NQL4a: one class trainer a trip (goal-train60-A: Stormwind's 914 trained, then the trip's own stop at 5480 beside it
// skipped train_short): another stop's class trainer is no second visit, the stop's other parts stay
inline void OrderedTrainerTrip(std::vector<Check>& checks)
{
    struct Stop
    {
        float x{0.0f};
        std::vector<ErrandTask> tasks;
    };
    auto const trainer = [](float x, uint32_t entry, ErrandKind kind = ErrandKind::Train)
    { return Stop{x, {{.Step = ErrandStep::Trainer, .Kind = kind, .Entry = entry}}}; };
    ErrandTask const sale{.Step = ErrandStep::Vendor, .Kind = ErrandKind::Sell, .Entry = PLAIN_VENDOR};
    auto const put = [](std::vector<Stop>& stops, uint32_t entry, Stop const* ordered)
    { return PutOrderedTrainerFirst(stops, entry, ordered); };
    auto const entryOf = [](Stop const& stop, ErrandStep step)
    {
        ErrandTask const* const task = FindTask(stop.tasks, step);
        return task ? task->Entry : 0;
    };
    auto const trains = [&entryOf](Stop const& stop) { return entryOf(stop, ErrandStep::Trainer); };
    auto const sells = [&entryOf](Stop const& stop) { return entryOf(stop, ErrandStep::Vendor); };
    auto const classVisits = [](std::vector<Stop> const& stops)
    {
        return std::count_if(stops.begin(), stops.end(),
                             [](Stop const& stop)
                             {
                                 ErrandTask const* const task = FindTask(stop.tasks, ErrandStep::Trainer);
                                 return task && task->Kind == ErrandKind::Train;
                             });
    };
    constexpr uint32_t FAR = 700;
    constexpr uint32_t BESIDE = 701;  // another class trainer that teaches the spell, beside the ordered one
    constexpr uint32_t WEAPONS = 702;
    ErrandSnapshot bot = Bot(10, 0);
    bot.Training = {3, 2, true, CLASS_SPELL};
    bot.Stops = {{FAR, At(12600.0f, 0.0f), SERVICE_TRAINER}};
    TripPlan const plan = Plan(bot, Request(bot));
    std::vector<Stop> own;
    for (TripStop const& stop : plan.Stops)
        own.push_back({stop.Place.X, TasksOf(stop, {})});
    // Unordered: the planned trip does not hold the far trainer (the walk limit stands), and no entry adds none
    Stop const far = trainer(12600.0f, FAR);
    std::vector<Stop> unordered = own;
    bool const left = !put(unordered, 0, &far) && unordered.size() == own.size();
    Add(checks, "train: a trainer 30 minutes away that the planner did not order is no stop of the trip",
        plan.Stops.empty() && left, Describe(plan));
    // Ordered: it is the first stop, ahead of the trip's own (a vendor stop, which keeps its sale)
    std::vector<Stop> ordered = {{1500.0f, {sale}}};
    bool const first = put(ordered, FAR, &far) && ordered.size() == 2 && trains(ordered[0]) == FAR &&
                       sells(ordered[1]) == PLAIN_VENDOR;
    Add(checks, "train: a trainer 30 minutes away that the planner ordered is the trip's first stop", first,
        "stops " + std::to_string(ordered.size()));
    // A trip stop of the same trainer is moved to the front, not doubled; a class trainer's own stop beside it goes, a
    // riding trainer's stays
    std::vector<Stop> held = {trainer(12610.0f, BESIDE), trainer(1600.0f, RIDING_TRAINER, ErrandKind::Ride),
                              trainer(12600.0f, FAR)};
    bool const moved = put(held, FAR, &far) && held.size() == 2 && trains(held[0]) == FAR &&
                       trains(held[1]) == RIDING_TRAINER && classVisits(held) == 1;
    Add(checks, "train: the ordered trainer already on the trip is moved to the front, not doubled", moved,
        "stops " + std::to_string(held.size()) + ", class visits " + std::to_string(classVisits(held)));
    // NQL4a: the ordered trainer is added beside the trip's own class trainer stop (another entry) and a vendor stop
    // that carries a class trainer: one class visit, the ordered one; the vendor keeps its sale, the weapon master and
    // the riding trainer their stops
    std::vector<Stop> beside = {trainer(12610.0f, BESIDE), trainer(1500.0f, TRAINER),
                                trainer(1600.0f, RIDING_TRAINER, ErrandKind::Ride),
                                trainer(1700.0f, WEAPONS, ErrandKind::Weapon)};
    PutTask(beside[1].tasks, sale);
    bool const once = put(beside, FAR, &far) && classVisits(beside) == 1 && beside.size() == 4 &&
                      trains(beside[0]) == FAR && sells(beside[1]) == PLAIN_VENDOR && !trains(beside[1]) &&
                      trains(beside[2]) == RIDING_TRAINER && trains(beside[3]) == WEAPONS;
    Add(checks, "train: a trip stop of another class trainer is no second class visit beside the ordered one", once,
        "stops " + std::to_string(beside.size()) + ", class visits " + std::to_string(classVisits(beside)));
    // A spawn the record refuses is not added (no stop to give), a stop already on the trip still is moved
    std::vector<Stop> refused = {trainer(1500.0f, TRAINER)};
    bool const none = !put(refused, FAR, static_cast<Stop const*>(nullptr)) && refused.size() == 1;
    Add(checks, "train: an ordered trainer with no placeable spawn adds no stop", none,
        "stops " + std::to_string(refused.size()));
    // PN5: a hand-in's stop on the way stays ahead of the ordered trainer
    std::vector<Stop> handIn = {{100.0f, {{.Step = ErrandStep::TurnIn, .Kind = ErrandKind::TurnIn}}},
                                trainer(1500.0f, BESIDE)};
    bool const behind = PutOrderedTrainerFirst(handIn, FAR, &far, 1) && handIn.size() == 2 && !trains(handIn[0]) &&
                        trains(handIn[1]) == FAR;
    Add(checks, "train: the ordered trainer comes behind the hand-in on the way", behind,
        "stops " + std::to_string(handIn.size()));
}

// Class combat 2 KD4b: a runeforge's stop joins the trip beside it, behind the class trainer that may teach the rune;
// the planner's own forge comes first behind the hand-ins, and a trip that passes none has no such stop
inline void RuneForgeStop(std::vector<Check>& checks)
{
    struct Stop
    {
        char const* what;
        float x;
    };
    Stop const forge{"forge", 50.0f};
    auto const beside = [&forge](Stop const& stop) { return std::abs(stop.x - forge.x) <= RuneRules::JOIN_YARDS; };
    auto const order = [&](std::vector<Stop> stops, bool ordered, std::size_t lead)
    {
        bool const placed = RuneRules::PlaceForge(stops, forge, ordered, lead, beside);
        std::string text = placed ? "" : "none:";
        for (Stop const& stop : stops)
            text += std::string(text.empty() ? "" : " ") + stop.what;
        return text;
    };
    std::string const trained = order({{"trainer", 0.0f}, {"vendor", 5000.0f}}, false, 0);
    std::string const passed = order({{"vendor", 5000.0f}}, false, 0);
    std::string const alone = order({}, true, 0);
    std::string const handIn = order({{"hand_in", 3000.0f}, {"vendor", 5000.0f}}, true, 1);
    std::string const taught = order({{"hand_in", 3000.0f}, {"trainer", 0.0f}, {"vendor", 5000.0f}}, true, 1);
    Add(checks, "rune: the training trip takes the forge beside its trainer, behind it; a trip elsewhere takes none",
        trained == "trainer forge vendor" && passed == "none: vendor", trained + " / " + passed);
    Add(checks, "rune: the ordered forge is a trip alone, comes behind the hand-ins, and behind a trainer beside it",
        alone == "forge" && handIn == "hand_in forge vendor" && taught == "hand_in trainer forge vendor",
        alone + " / " + handIn + " / " + taught);
}

// Training not due with the trainer off the route: the detour is refused, the route stays
inline void TrainingRefused(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Training = {1, 1, false, CLASS_SPELL};
    bot.Stops = {{TRAINER, At(600.0f, 300.0f), SERVICE_TRAINER}};
    TripStop destination;
    destination.Place = At(1200.0f, 0.0f);
    destination.Services = SERVICE_QUEST_ENDER;
    TripPlan const plan = Plan(bot, Request(bot, {destination}));
    bool const refused = plan.Stops.size() == 1 && plan.Stops[0].OnRoute && plan.Refused.size() == 1 &&
                         plan.Refused[0].Offer.Kind == ErrandKind::Train &&
                         std::string(plan.Refused[0].Reason) == "detour_not_worth";
    Add(checks, "train: a detour for training not due is refused", refused, Describe(plan));

    ErrandSnapshot due = bot;
    due.Training.Due = true;
    TripPlan const duePlan = Plan(due, Request(due, {destination}));
    bool const taken =
        duePlan.Stops.size() == 2 && HasErrand(duePlan.Stops[0], ErrandKind::Train) && duePlan.Refused.empty();
    Add(checks, "train: the same trainer is a detour once training is due", taken, Describe(duePlan));
}

// A riding rank bought: one trip to the riding trainer and the mount vendor of the bot's race (PriceMount's choice
// of two vendors 200 yd apart, the other race's mount is cheaper)
inline void RidingTrip(std::vector<Check>& checks)
{
    UpkeepNeeds::RidingRank const& rank = UpkeepNeeds::RIDING_RANKS[0];
    Planner::VendorOffer human;
    human.vendorEntry = MOUNT_VENDOR;
    human.item = 2411;
    human.buyPrice = 80000;
    human.raceMask = UpkeepNeeds::RaceBit(RACE_HUMAN);
    human.requiredSkillRank = rank.skill;
    Planner::VendorOffer orc = human;
    orc.vendorEntry = OTHER_MOUNT_VENDOR;
    orc.item = 1132;
    orc.buyPrice = 70000;
    orc.raceMask = UpkeepNeeds::RaceBit(RACE_ORC);
    Planner::UpkeepIndex index;
    index.offers[static_cast<std::size_t>(Planner::UpkeepStock::Mount)] = {orc, human};
    Planner::Snapshot snapshot;
    snapshot.race = RACE_HUMAN;
    UpkeepNeeds::RankValue value;
    value.rank = rank;
    UpkeepNeeds::PriceMount(index, snapshot, value);

    ErrandSnapshot bot = Bot(10, 0);
    bot.Riding = {rank.spellId, value.mountVendor};
    bot.Stops = {{RIDING_TRAINER, At(1000.0f, 0.0f), SERVICE_RIDING_TRAINER},
                 {OTHER_MOUNT_VENDOR, At(1000.0f, -200.0f), VendorServices(bot, OTHER_MOUNT_VENDOR, false, 0)},
                 {MOUNT_VENDOR, At(1000.0f, 200.0f), VendorServices(bot, MOUNT_VENDOR, false, 0)}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool trainer = false;
    bool vendor = false;
    bool other = false;
    for (TripStop const& stop : plan.Stops)
    {
        trainer = trainer || (stop.Id == RIDING_TRAINER && HasErrand(stop, ErrandKind::Ride));
        vendor = vendor || (stop.Id == MOUNT_VENDOR && HasErrand(stop, ErrandKind::Ride));
        other = other || stop.Id == OTHER_MOUNT_VENDOR;
    }
    bool const both = value.mountVendor == MOUNT_VENDOR && plan.Stops.size() == 2 && trainer && vendor && !other &&
                      plan.Refused.empty();
    Add(checks, "ride: a riding trip visits the riding trainer and the mount vendor of the bot's race", both,
        "mount vendor " + std::to_string(value.mountVendor) + "; " + Describe(plan));

    // A bot standing at the mount vendor (WU26c): the vendor is the nearer stop, yet the rank is learnt first, as the
    // vendor sells the mount only to a bot that knows it: one trip buys both
    TripRequest atVendor = Request(bot);
    atVendor.Start = At(1000.0f, 195.0f);
    TripPlan const rankFirst = Plan(bot, atVendor);
    bool const ordered = rankFirst.Stops.size() == 2 && rankFirst.Stops[0].Id == RIDING_TRAINER &&
                         HasErrand(rankFirst.Stops[0], ErrandKind::Ride) && rankFirst.Stops[1].Id == MOUNT_VENDOR &&
                         HasErrand(rankFirst.Stops[1], ErrandKind::Ride) && rankFirst.Refused.empty();
    Add(checks, "ride: the riding trainer comes before the mount vendor, also from beside the vendor", ordered,
        Describe(rankFirst));

    // A known rank whose mount is missing (WU14): the mount vendor alone, the trainer is no stop
    ErrandSnapshot mountOnly = bot;
    mountOnly.Riding.Learn = false;
    TripPlan const mountPlan = Plan(mountOnly, Request(mountOnly));
    bool const vendorAlone = mountPlan.Stops.size() == 1 && mountPlan.Stops[0].Id == MOUNT_VENDOR &&
                             HasErrand(mountPlan.Stops[0], ErrandKind::Ride) && mountPlan.Refused.empty();
    Add(checks, "ride: a known rank without its mount goes to the mount vendor only", vendorAlone, Describe(mountPlan));
}

// A map with no vendor that trades with the bot (WU12 NOTE 4): the riding rank still plans its trainer stop, the mount
// waits (no stop sells it); without a trainer need the errand check is skipped. An unfunded rank is no need: no trip
inline void RidingWithoutVendor(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Riding = {UpkeepNeeds::RIDING_RANKS[0].spellId, MOUNT_VENDOR};
    bot.Stops = {{RIDING_TRAINER, At(1000.0f, 0.0f), SERVICE_RIDING_TRAINER}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const trainerOnly = ErrandCheckPlans(false, true) && !ErrandCheckPlans(false, false) &&
                             plan.Stops.size() == 1 && plan.Stops[0].Id == RIDING_TRAINER &&
                             HasErrand(plan.Stops[0], ErrandKind::Ride) && plan.Refused.size() == 1 &&
                             plan.Refused[0].Offer.Service == SERVICE_MOUNT_VENDOR;
    Add(checks, "ride: on a map without vendors the riding trainer is still a trip", trainerOnly, Describe(plan));

    // The errand check takes the riding need into the snapshot only when its funded gold pays it whole
    // (RidingErrandDue); a rank that shows BUY against the thrift-scaled reserve but is funded short plans no trip
    UpkeepNeeds::Need need;
    need.kind = UpkeepKind::Riding;
    need.due = true;
    need.copper = 80000;
    need.item = UpkeepNeeds::RIDING_RANKS[0].spellId;
    need.vendor = MOUNT_VENDOR;
    need.funded = need.copper - 1;
    ErrandSnapshot unfunded = bot;
    unfunded.Riding = {};
    if (UpkeepNeeds::RidingErrandDue(need))
        unfunded.Riding = {need.item, need.vendor};
    TripPlan const none = Plan(unfunded, Request(unfunded));
    need.funded = need.copper;
    ErrandSnapshot paid = bot;
    paid.Riding = {};
    if (UpkeepNeeds::RidingErrandDue(need))
        paid.Riding = {need.item, need.vendor};
    TripPlan const some = Plan(paid, Request(paid));
    Add(checks, "ride: a rank the funded gold does not pay plans no trip, one it pays does",
        none.Stops.empty() && none.Refused.empty() && !some.Stops.empty(), Describe(none) + " / " + Describe(some));
}

// A rank and its mount are one errand (WUL11): stops with two due errands each, a little farther off, do not crowd
// the riding trainer and the mount vendor out of the trip's detours; the mount vendor rides along with the rank
inline void RidingCrowded(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Riding = {UpkeepNeeds::RIDING_RANKS[0].spellId, MOUNT_VENDOR};
    bot.Stops = {{RIDING_TRAINER, At(20.0f, 0.0f), SERVICE_RIDING_TRAINER},
                 {MOUNT_VENDOR, At(20.0f, 150.0f), VendorServices(bot, MOUNT_VENDOR, false, 0)}};
    std::vector<ErrandOffer> const riding = CollectOffers(bot, TravelProviders());
    auto const crowded = [&bot, &riding](std::vector<ErrandPlace> const& places)
    {
        std::vector<ErrandOffer> offers = riding;
        uint32_t quest = HUB_QUEST;
        for (ErrandPlace const& place : places)
            for (int pair = 0; pair < 2; ++pair)
            {
                ErrandOffer offer;
                offer.Kind = ErrandKind::LearnFlight;
                offer.Placed = true;
                offer.Place = place;
                offer.WorthCopper = DueWorth(bot.Rates);
                offer.Id = quest++;
                offer.Target = ENDER;
                offer.Due = true;
                offers.push_back(offer);
            }
        return PlanTrip(Request(bot), bot.Stops, offers);
    };
    auto const bothFirst = [](TripPlan const& plan)
    {
        std::size_t const trainer = RideStop(plan.Stops, SERVICE_RIDING_TRAINER);
        std::size_t const vendor = RideStop(plan.Stops, SERVICE_MOUNT_VENDOR);
        bool refused = false;
        for (Refusal const& refusal : plan.Refused)
            refused = refused || refusal.Offer.Kind == ErrandKind::Ride;
        return trainer < vendor && vendor < plan.Stops.size() && !refused;
    };
    TripPlan const three = crowded({At(0.0f, 1200.0f), At(-1200.0f, 0.0f), At(0.0f, -1200.0f)});
    Add(checks, "ride: three two-errand stops do not crowd out the riding trainer and its mount vendor",
        bothFirst(three), Describe(three));
    TripPlan const two = crowded({At(0.0f, 1200.0f), At(-1200.0f, 0.0f)});
    Add(checks, "ride: the mount vendor rides along with the rank, not as a detour of its own", bothFirst(two),
        Describe(two));
}

// The tame after a pet swap (WUL11): the beast joins the rest of the trip where it adds the fewest yards, not always
// as the next stop; a trip with nothing left, or a place on another map, keeps it next
inline void TameOrder(std::vector<Check>& checks)
{
    ErrandPlace const here = At(0.0f, 0.0f);
    ErrandPlace const beast = At(1500.0f, 0.0f);
    std::vector<TripStop> nearby(1);
    nearby[0].Place = At(100.0f, 0.0f);
    std::vector<TripStop> past(1);
    past[0].Place = At(3000.0f, 0.0f);
    std::vector<TripStop> away(1);
    away[0].Place = {MAP + 1, 100.0f, 0.0f, 0.0f};
    std::size_t const later = TameInsertAt(here, nearby, beast);
    std::size_t const alone = TameInsertAt(here, {}, beast);
    std::size_t const first = TameInsertAt(here, past, beast);
    std::size_t const other = TameInsertAt(here, away, beast);
    Add(checks, "tame: after a pet swap the beast goes where it adds the fewest yards to the rest of the trip",
        later == 1 && alone == 0 && first == 0 && other == 0,
        "after a near stop " + std::to_string(later) + ", alone " + std::to_string(alone) + ", before a stop past it " +
            std::to_string(first) + ", other map " + std::to_string(other));
}

// A weapon skill the gold pays (WU15a): a trip of its own to the weapon master, not to the class trainer nearer by
inline void WeaponTrip(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Weapon = {WEAPON_SPELL};
    bot.Stops = {{TRAINER, At(600.0f, 0.0f), SERVICE_TRAINER},
                 {WEAPON_MASTER, At(1500.0f, 0.0f), SERVICE_WEAPON_MASTER}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const own = plan.Stops.size() == 1 && !plan.Stops[0].OnRoute && plan.Stops[0].Id == WEAPON_MASTER &&
                     HasErrand(plan.Stops[0], ErrandKind::Weapon) && plan.Refused.empty();
    Add(checks, "weapon: a trip of its own to the weapon master, one stop", own, Describe(plan));
}

// A hunter without a pet (WU21b): a trip of its own to the beast's spawn, a stop with no service; a spawn beyond the
// walk limit is refused too_far, and the bot plays on
inline void TameTrip(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Pet = {BEAST, At(700.0f, 0.0f)};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const own = plan.Stops.size() == 1 && plan.Stops[0].Id == BEAST && !plan.Stops[0].Services &&
                     plan.Stops[0].Errands.size() == 1 && HasErrand(plan.Stops[0], ErrandKind::Tame) &&
                     plan.Stops[0].Errands[0].Due && plan.Refused.empty();
    Add(checks, "tame: a trip of its own to the beast's spawn", own, Describe(plan));

    ErrandSnapshot far = Bot(10, 0);
    far.Pet = {BEAST, At(100000.0f, 0.0f)};
    TripPlan const refused = Plan(far, Request(far));
    bool const tooFar = refused.Stops.empty() && refused.Refused.size() == 1 &&
                        refused.Refused[0].Offer.Kind == ErrandKind::Tame &&
                        std::string(refused.Refused[0].Reason) == "too_far";
    Add(checks, "tame: a spawn beyond the walk limit is refused too_far", tooFar, Describe(refused));

    ErrandSnapshot none = Bot(10, 0);
    Add(checks, "tame: no beast, no tame offer",
        std::none_of(CollectOffers(none, TravelProviders()).begin(), CollectOffers(none, TravelProviders()).end(),
                     [](ErrandOffer const& offer) { return offer.Kind == ErrandKind::Tame; }),
        "");
}

// A hunter with an unwanted pet (WU21c): a trip of its own to the stable master (the visit puts the tame after it);
// without a stable master among the stops the swap is refused and the hunter keeps its pet; a beast beyond the tame's
// walk limit is refused too_far with a stable master near (WU21d: the pet is never stored for a beast out of reach)
inline void StableTrip(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Stable = {BEAST, At(700.0f, 0.0f)};
    bot.Stops = {{STABLE_MASTER, At(400.0f, 0.0f), SERVICE_STABLE_MASTER}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const own = plan.Stops.size() == 1 && plan.Stops[0].Id == STABLE_MASTER &&
                     HasErrand(plan.Stops[0], ErrandKind::Stable) && plan.Stops[0].Errands[0].Due &&
                     !HasErrand(plan.Stops[0], ErrandKind::Tame) && plan.Refused.empty();
    Add(checks, "stable: a trip of its own to the stable master, no tame offer beside it", own, Describe(plan));

    ErrandSnapshot none = Bot(10, 0);
    none.Stable = {BEAST, At(700.0f, 0.0f)};
    TripPlan const refused = Plan(none, Request(none));
    bool const keeps =
        refused.Stops.empty() && refused.Refused.size() == 1 && refused.Refused[0].Offer.Kind == ErrandKind::Stable;
    Add(checks, "stable: no stable master on the map, the swap refused (the hunter keeps its pet)", keeps,
        Describe(refused));

    ErrandSnapshot far = Bot(10, 0);
    far.Stable = {BEAST, At(100000.0f, 0.0f)};
    far.Stops = {{STABLE_MASTER, At(400.0f, 0.0f), SERVICE_STABLE_MASTER}};
    TripPlan const distant = Plan(far, Request(far));
    bool const tooFar = distant.Stops.empty() && distant.Refused.size() == 1 &&
                        distant.Refused[0].Offer.Kind == ErrandKind::Stable &&
                        std::string(distant.Refused[0].Reason) == "too_far";
    Add(checks, "stable: a beast beyond the tame's walk limit, the swap refused too_far (the pet stays out)", tooFar,
        Describe(distant));
    Add(checks, "stable: the service bits stay distinct", ServiceBitsDistinct(), "");
    // The professions plan's kinds and services (WR1): appended, named, the profession trainer a trainer of its own
    Add(checks, "professions: the errand kinds are named profession and craft, the bits distinct",
        std::string(ErrandKindName(ErrandKind::Profession)) == "profession" &&
            std::string(ErrandKindName(ErrandKind::Craft)) == "craft" && ServiceBitsDistinct() &&
            (TRAINER_SERVICES & SERVICE_PROFESSION_TRAINER) && !(TRAINER_SERVICES & SERVICE_STATION),
        "");
    // The auction plan's kind and service (WA1a): appended last, named, the auctioneer a bit of its own, no trainer
    Add(checks, "auction: the errand kind is named auction and appended, the auctioneer's bit distinct",
        std::string(ErrandKindName(ErrandKind::Auction)) == "auction" &&
            static_cast<uint8_t>(ErrandKind::Auction) == 17 && ServiceBitsDistinct() &&
            !(TRAINER_SERVICES & SERVICE_AUCTIONEER),
        "");
    // The loadouts plan's kind and service (WLO6b): appended, named, the PvP vendor a bit of its own, no trainer
    Add(checks, "pvp gear: the errand kind is named pvp_gear and appended, the PvP vendor's bit distinct",
        std::string(ErrandKindName(ErrandKind::PvpGear)) == "pvp_gear" &&
            static_cast<uint8_t>(ErrandKind::PvpGear) == 18 && ServiceBitsDistinct() &&
            SERVICE_PVP_VENDOR < (1u << SERVICE_STOCK_SHIFT) && !(TRAINER_SERVICES & SERVICE_PVP_VENDOR),
        "");
}

// Guilds WGU1c: what the bot has to do at a guild master is a trip of its own there, past a nearer vendor; without a
// task none is offered, and without a guild master in reach it is refused
inline void GuildMasterTrip(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.MasterTask = 1;
    bot.Stops = {{PLAIN_VENDOR, At(60.0f, 0.0f), SERVICE_VENDOR},
                 {GUILD_MASTER, At(600.0f, 0.0f), SERVICE_GUILD_MASTER}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool const own = plan.Stops.size() == 1 && plan.Stops[0].Id == GUILD_MASTER &&
                     HasErrand(plan.Stops[0], ErrandKind::Charter) && plan.Stops[0].Errands[0].Due &&
                     plan.Refused.empty();
    Add(checks, "guild master: a trip of its own to buy or turn in the charter", own, Describe(plan));

    ErrandSnapshot idle = bot;
    idle.MasterTask = 0;
    TripPlan const none = Plan(idle, Request(idle));
    ErrandSnapshot away = bot;
    away.Stops.pop_back();
    TripPlan const refused = Plan(away, Request(away));
    Add(checks, "guild master: nothing to do there, no trip; none in reach, the errand refused",
        none.Stops.empty() && none.Refused.empty() && refused.Stops.empty() && refused.Refused.size() == 1 &&
            refused.Refused[0].Offer.Kind == ErrandKind::Charter,
        Describe(none) + " / " + Describe(refused));

    Add(checks, "guild master: the errand kind is named charter and appended, its service bit distinct",
        std::string(ErrandKindName(ErrandKind::Charter)) == "charter" &&
            static_cast<uint8_t>(ErrandKind::Charter) == 19 && ServiceBitsDistinct() &&
            SERVICE_GUILD_MASTER < (1u << SERVICE_STOCK_SHIFT) && !(TRAINER_SERVICES & SERVICE_GUILD_MASTER),
        "");
}

// Guilds WGU2b: the guild's bank joins a stop with a vault beside it, before the vendor; alone it makes no trip, and a
// closed bank (no tab, nothing to do there) or a bot outside the trip rules is offered none. When it is worth it the
// bot goes there for its own sake, if it is near (WGU4e)
inline void GuildBankJoins(std::vector<Check>& checks)
{
    ErrandSnapshot bot = GovernedBot(0, 12);
    bot.GuildBankOpen = true;
    WithServices(bot, {{HUB_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}},
                 {{GUILD_VAULT, At(310.0f, 10.0f), SERVICE_GUILD_BANK}});
    TripPlan const plan = Plan(bot, Request(bot), TripProviders());
    bool const joined = plan.Stops.size() == 1 && HasErrand(plan.Stops[0], ErrandKind::GuildBank) &&
                        HasErrand(plan.Stops[0], ErrandKind::Sell) && OrderHolds(plan);
    Add(checks, "guild bank: joins the stop at the vendor, before the sale", joined, Describe(plan));

    ErrandSnapshot closed = bot;
    closed.GuildBankOpen = false;
    TripPlan const none = Plan(closed, Request(closed), TripProviders());
    ErrandSnapshot content = GovernedBot(20, 0);
    content.GuildBankOpen = true;
    WithServices(content, {}, {{GUILD_VAULT, At(310.0f, 10.0f), SERVICE_GUILD_BANK}});
    TripPlan const again = Plan(content, Request(content), TripProviders());
    content.GuildBankTrip = true;
    TripPlan const alone = Plan(content, Request(content), TripProviders());
    WithServices(content, {}, {{GUILD_VAULT, At(3000.0f, 0.0f), SERVICE_GUILD_BANK}});
    TripPlan const far = Plan(content, Request(content), TripProviders());
    Add(checks,
        "guild bank: closed to the bot, no errand; only to join, no trip; worth one, to a near vault, not a far one",
        !PlanHasKind(none, ErrandKind::GuildBank) && again.Stops.empty() && PlanHasKind(alone, ErrandKind::GuildBank) &&
            far.Stops.empty() && far.Refused.size() == 1,
        Describe(none) + " / " + Describe(again) + " / " + Describe(alone) + " / " + Describe(far));

    // Guilds WGU4c: a guildmate waits for a mail
    ErrandSnapshot owing = GovernedBot(20, 0);
    WithServices(owing, {}, {{MAILBOX_ID, At(310.0f, 10.0f), SERVICE_MAILBOX}});
    TripPlan const idle = Plan(owing, Request(owing), TripProviders());
    owing.OrderMail = true;
    TripPlan const near = Plan(owing, Request(owing), TripProviders());
    WithServices(owing, {}, {{MAILBOX_ID, At(3000.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const distant = Plan(owing, Request(owing), TripProviders());
    Add(checks, "guild order: a mail owed makes a trip to a near mailbox, none to a far one",
        !PlanHasKind(idle, ErrandKind::Mail) && PlanHasKind(near, ErrandKind::Mail) && distant.Stops.empty() &&
            distant.Refused.size() == 1,
        Describe(near) + " / " + Describe(distant));

    Add(checks, "guild bank: the errand kind is named guild_bank and appended last, its service bit distinct",
        std::string(ErrandKindName(ErrandKind::GuildBank)) == "guild_bank" && ERRAND_KIND_COUNT == 21 &&
            ServiceBitsDistinct() && SERVICE_GUILD_BANK < (1u << SERVICE_STOCK_SHIFT) &&
            !(TRAINER_SERVICES & SERVICE_GUILD_BANK),
        "");
}

// Loadouts WLO6b: a due PvP item (PvpErrandDue) is a trip of its own to the vendor that sells it, past a nearer
// vendor that does not; another vendor of the map is no PvP stop; without the item (not due: no vendor, the gold short)
// no PvP stop is offered
inline void PvpGearTrip(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Pvp = {PVP_ITEM, PVP_VENDOR};
    bot.Stops = {{REPAIR_HUB, At(60.0f, 0.0f), VendorServices(bot, REPAIR_HUB, true, 0)},
                 {PVP_VENDOR, At(600.0f, 0.0f), VendorServices(bot, PVP_VENDOR, false, 0)}};
    TripPlan const plan = Plan(bot, Request(bot));
    bool pvpStop = false;
    bool elsewhere = false;
    for (TripStop const& stop : plan.Stops)
    {
        pvpStop = pvpStop || (stop.Id == PVP_VENDOR && HasErrand(stop, ErrandKind::PvpGear));
        elsewhere = elsewhere || (stop.Id != PVP_VENDOR && HasErrand(stop, ErrandKind::PvpGear));
    }
    bool const services = (VendorServices(bot, PVP_VENDOR, false, 0) & SERVICE_PVP_VENDOR) &&
                          !(VendorServices(bot, REPAIR_HUB, true, 0) & SERVICE_PVP_VENDOR);
    Add(checks, "pvp gear: a due PvP item is a trip to the vendor that sells it, at no other stop",
        pvpStop && !elsewhere && services && plan.Refused.empty(), Describe(plan));

    // The errand check's gate (UpkeepNeeds::PvpErrandDue): no vendor or gold funded short is no PvP item in the
    // snapshot, so no PvP offer
    UpkeepNeeds::Need need;
    need.order = UpkeepNeeds::NeedOrder::PvpGear;
    need.kind = UpkeepKind::Gold;
    need.item = PVP_ITEM;
    need.copper = 5000;
    need.funded = need.copper - 1;
    need.vendor = PVP_VENDOR;
    need.due = true;
    ErrandSnapshot shortGold = bot;
    shortGold.Pvp = {};
    if (UpkeepNeeds::PvpErrandDue(need))
        shortGold.Pvp = {need.item, need.vendor};
    std::vector<ErrandOffer> const none = CollectOffers(shortGold, TravelProviders());
    need.funded = need.copper;
    bool const paid = UpkeepNeeds::PvpErrandDue(need);
    need.vendor = 0;
    need.due = false;
    bool const noVendor = UpkeepNeeds::PvpErrandDue(need);
    Add(checks, "pvp gear: funded short or without a vendor the PvP item offers no stop; funded with one it does",
        std::none_of(none.begin(), none.end(), [](ErrandOffer const& o) { return o.Kind == ErrandKind::PvpGear; }) &&
            paid && !noVendor,
        std::to_string(none.size()) + " offers");
}

// A vendor within STOP_JOIN_YARDS of the weapon master takes the weapon skill on a route that passes it; a class
// trainer's own stop beside the master keeps its trainer
inline void WeaponAtVendor(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Weapon = {WEAPON_SPELL};
    std::vector<ServiceStop> const masters = {{WEAPON_MASTER, At(800.0f, 0.0f), SERVICE_WEAPON_MASTER}};
    std::vector<ServiceStop> stops = {{PLAIN_VENDOR, At(830.0f, 0.0f), SERVICE_VENDOR},
                                      {TRAINER, At(810.0f, 0.0f), SERVICE_TRAINER}};
    JoinTrainers(stops, masters, SERVICE_WEAPON_MASTER);
    bool const tagged = (stops[0].Services & SERVICE_WEAPON_MASTER) && stops[0].Trainer == WEAPON_MASTER;
    bool const kept = stops[1].Trainer == 0 && stops[1].Services == SERVICE_TRAINER;
    Add(checks, "weapon: a vendor within 40 yd of the master carries it, a class trainer's stop keeps its own",
        tagged && kept, "vendor trainer " + std::to_string(stops[0].Trainer));

    TripStop route;
    route.Place = stops[0].Place;
    route.Services = stops[0].Services;
    route.Id = stops[0].Id;
    route.Trainer = stops[0].Trainer;
    bot.Stops = {stops[0]};
    TripPlan const plan = Plan(bot, Request(bot, {route}));
    bool const joins = plan.Stops.size() == 1 && plan.Stops[0].OnRoute && plan.Stops[0].Trainer == WEAPON_MASTER &&
                       HasErrand(plan.Stops[0], ErrandKind::Weapon) && plan.Refused.empty();
    Add(checks, "weapon: the skill joins the route's vendor stop that carries the master", joins, Describe(plan));
}

// A profession learn or rank (WR4b): not due, it joins a route stop that has the trainer and starts no trip; due, it
// opens a detour trip of its own to the trainer; a vendor within 40 yd of the trainer carries it on a route. A tool
// (WR5b) is a stock kind: due, the vendor that sells it is a trip of its own, and every stock kind keeps a service bit
inline void ProfessionTrips(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Profession = {PROFESSION_SPELL, false};
    TripStop trainer;
    trainer.Place = At(800.0f, 0.0f);
    trainer.Services = SERVICE_PROFESSION_TRAINER;
    trainer.Id = PROFESSION_TRAINER;
    TripPlan const joined = Plan(bot, Request(bot, {trainer}));
    bool const joins = joined.Stops.size() == 1 && joined.Stops[0].OnRoute && joined.Stops[0].DetourMinutes == 0.0f &&
                       HasErrand(joined.Stops[0], ErrandKind::Profession) && joined.Refused.empty();
    Add(checks, "profession: the offer joins a stop that has the trainer", joins, Describe(joined));

    bot.Profession = {PROFESSION_SPELL, true};
    bot.Stops = {{TRAINER, At(600.0f, 0.0f), SERVICE_TRAINER},
                 {PROFESSION_TRAINER, At(1500.0f, 0.0f), SERVICE_PROFESSION_TRAINER}};
    TripPlan const detour = Plan(bot, Request(bot));
    bool const own = detour.Stops.size() == 1 && !detour.Stops[0].OnRoute && detour.Stops[0].Id == PROFESSION_TRAINER &&
                     HasErrand(detour.Stops[0], ErrandKind::Profession) && detour.Refused.empty();
    Add(checks, "profession: a due one opens a detour trip of its own to the trainer", own, Describe(detour));

    std::vector<ServiceStop> const teachers = {{PROFESSION_TRAINER, At(800.0f, 0.0f), SERVICE_PROFESSION_TRAINER}};
    std::vector<ServiceStop> stops = {{PLAIN_VENDOR, At(830.0f, 0.0f), SERVICE_VENDOR},
                                      {TRAINER, At(810.0f, 0.0f), SERVICE_TRAINER}};
    JoinTrainers(stops, teachers, SERVICE_PROFESSION_TRAINER);
    Add(checks, "profession: a vendor within 40 yd of the trainer carries it, a class trainer's stop keeps its own",
        (stops[0].Services & SERVICE_PROFESSION_TRAINER) && stops[0].Trainer == PROFESSION_TRAINER &&
            stops[1].Trainer == 0 && stops[1].Services == SERVICE_TRAINER,
        "vendor trainer " + std::to_string(stops[0].Trainer));

    uint32_t serviceBits = 0;
    for (uint32_t const bit : SERVICE_BITS)
        serviceBits |= bit;
    uint32_t stockServices = 0;
    bool distinct = true;
    for (std::size_t kind = 0; kind < Planner::UPKEEP_STOCK_COUNT; ++kind)
    {
        uint32_t const service = StockServices(Planner::StockBit(static_cast<Planner::UpkeepStock>(kind)));
        distinct = distinct && service && !(service & (serviceBits | stockServices));
        stockServices |= service;
    }
    Add(checks, "tool: every stock kind, the tool too, has a service bit of its own", distinct,
        "stock services " + std::to_string(stockServices));

    Planner::StockMask const tool = Planner::StockBit(Planner::UpkeepStock::Tool);
    ErrandSnapshot miner = Bot(10, 0);
    miner.DueStock = tool;
    miner.Stops = {{PLAIN_VENDOR, At(300.0f, 0.0f), VendorServices(miner, PLAIN_VENDOR, false, 0)},
                   {ROAD_VENDOR, At(900.0f, 0.0f), VendorServices(miner, ROAD_VENDOR, false, tool)}};
    TripPlan const toolPlan = Plan(miner, Request(miner));
    bool const toolTrip = toolPlan.Stops.size() == 1 && toolPlan.Stops[0].Id == ROAD_VENDOR &&
                          HasErrand(toolPlan.Stops[0], ErrandKind::Shop) && toolPlan.Refused.empty();
    Add(checks, "tool: a due tool goes to the vendor that sells it, past a nearer one that does not", toolTrip,
        Describe(toolPlan));
}

// The craft errand (WR14): a queue worth more than the walk opens a trip of its own to the station, one worth less
// none; a craft without a station joins the route's stop and opens no trip; the craft comes before the deposit
inline void CraftTrips(std::vector<Check>& checks)
{
    ErrandSnapshot bot = Bot(10, 0);
    bot.Craft = {CRAFT_SPELL, CRAFT_FOCUS, 50000.0f};
    bot.Stops = {{PLAIN_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}, {STATION, At(600.0f, 0.0f), SERVICE_STATION}};
    TripPlan const worth = Plan(bot, Request(bot), TripProviders());
    bool const own = worth.Stops.size() == 1 && worth.Stops[0].Id == STATION && !worth.Stops[0].OnRoute &&
                     HasErrand(worth.Stops[0], ErrandKind::Craft) && worth.Refused.empty();
    Add(checks, "craft: a queue worth the walk opens a trip of its own to the station", own, Describe(worth));

    bot.Craft.WorthCopper = 0.0f;
    TripPlan const cheap = Plan(bot, Request(bot), TripProviders());
    Add(checks, "craft: a queue worth nothing opens no trip", cheap.Stops.empty() && cheap.Refused.size() == 1,
        Describe(cheap));

    ErrandSnapshot plain = Bot(10, 0);
    plain.Craft = {CRAFT_SPELL, 0, 50000.0f};
    plain.Stops = {{PLAIN_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}};
    TripPlan const alone = Plan(plain, Request(plain), TripProviders());
    TripStop route;
    route.Place = At(300.0f, 0.0f);
    route.Services = SERVICE_VENDOR;
    route.Id = PLAIN_VENDOR;
    TripPlan const joined = Plan(plain, Request(plain, {route}), TripProviders());
    bool const joins = joined.Stops.size() == 1 && joined.Stops[0].OnRoute &&
                       HasErrand(joined.Stops[0], ErrandKind::Craft) && joined.Refused.empty();
    Add(checks, "craft: one without a station joins the route's stop and opens no trip of its own",
        alone.Stops.empty() && joins, Describe(alone) + "; " + Describe(joined));

    // WR15: a station the bot lights itself (a cook's campfire) is carried: the route's stop without one takes it
    ErrandSnapshot carried = Bot(10, 0);
    carried.Craft = {CRAFT_SPELL, CRAFT_FOCUS, 0.0f, true};
    carried.Stops = {{PLAIN_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}, {STATION, At(600.0f, 0.0f), SERVICE_STATION}};
    TripPlan const lit = Plan(carried, Request(carried, {route}), TripProviders());
    bool const litJoins = lit.Stops.size() == 1 && lit.Stops[0].OnRoute && lit.Stops[0].Id == PLAIN_VENDOR &&
                          HasErrand(lit.Stops[0], ErrandKind::Craft) && lit.Refused.empty();
    Add(checks, "craft: a cook that lights its own fire cooks at the route's stop without a fire", litJoins,
        Describe(lit));

    ErrandSnapshot banked = GovernedBot(10, 0);
    banked.Craft = {CRAFT_SPELL, CRAFT_FOCUS, 50000.0f};
    banked.BankDepositSlots = 4;
    WithServices(banked, {},
                 {{STATION, At(400.0f, 0.0f), SERVICE_STATION}, {BANKER_ID, At(420.0f, 0.0f), SERVICE_BANKER}});
    TripPlan const both = Plan(banked, Request(banked), TripProviders());
    bool ordered = false;
    for (TripStop const& stop : both.Stops)
        for (std::size_t e = 0; e + 1 < stop.Errands.size(); ++e)
            ordered = ordered || (stop.Errands[e].Kind == ErrandKind::Craft &&
                                  stop.Errands[e + 1].Kind == ErrandKind::BankDeposit);
    Add(checks, "craft: at a station beside a banker the craft comes before the deposit", ordered && OrderHolds(both),
        Describe(both));
}

// NR22: with full bags the sale comes first: the craft's stop (or the errand alone) after the vendor stop, a
// withdrawal for the sale before it, and no craft whose product finds no room even after the sale
inline void CraftAfterSale(std::vector<Check>& checks)
{
    auto const at = [](TripPlan const& plan, ErrandKind kind)
    {
        for (std::size_t i = 0; i < plan.Stops.size(); ++i)
            if (HasErrand(plan.Stops[i], kind))
                return i;
        return plan.Stops.size();
    };

    ErrandSnapshot full = Bot(0, 6);
    full.Craft = {CRAFT_SPELL, CRAFT_FOCUS, 50000.0f, false, 1};
    full.Stops = {{STATION, At(300.0f, 0.0f), SERVICE_STATION}, {PLAIN_VENDOR, At(600.0f, 0.0f), SERVICE_VENDOR}};
    TripPlan const sold = Plan(full, Request(full), TripProviders());
    Add(checks, "craft: 0 free and 6 sellable: the station's stop after the vendor's",
        sold.Stops.size() == 2 && at(sold, ErrandKind::Sell) == 0 && at(sold, ErrandKind::Craft) == 1, Describe(sold));

    ErrandSnapshot none = full;
    none.SellableSlots = 0;
    TripPlan const left = Plan(none, Request(none), TripProviders());
    none.Craft.Slots = 0;
    TripPlan const fits = Plan(none, Request(none), TripProviders());
    Add(checks, "craft: 0 free and 0 sellable: no offer, unless the product finds room",
        left.Stops.empty() && left.Refused.empty() && at(fits, ErrandKind::Craft) == 0,
        Describe(left) + "; " + Describe(fits));

    // EC18: the one room rule the town line, the queued craft and the errand trigger share
    Add(checks,
        "craft room: a product fits the free slots and the sale's; none fits 0; a no-slot product always finds room",
        CraftFindsRoom(1, 1, 0) && CraftFindsRoom(1, 0, 1) && CraftFindsRoom(0, 0, 0) && !CraftFindsRoom(1, 0, 0) &&
            !CraftFindsRoom(3, 1, 1) && !CraftFindsRoom(UINT64_MAX, 0xFFFFFFFFu, 1),
        "");

    ErrandSnapshot own = full;
    own.Craft = {CRAFT_SPELL, 0, 50000.0f, false, 1};
    TripStop route;
    route.Place = At(100.0f, 0.0f);
    TripPlan const moved = Plan(own, Request(own, {route}), TripProviders());
    Add(checks, "craft: one without a station leaves an earlier stop for the vendor's",
        moved.Stops.size() == 2 && at(moved, ErrandKind::Sell) == 1 && at(moved, ErrandKind::Craft) == 1,
        Describe(moved));

    ErrandSnapshot due = GovernedBot(0, 6);
    due.BankDueCount = 1;
    due.BankDueWorth = 50000;
    WithServices(due, {{PLAIN_VENDOR, At(300.0f, 0.0f), SERVICE_VENDOR}},
                 {{BANKER_ID, At(600.0f, 0.0f), SERVICE_BANKER}});
    TripPlan const withdrawn = Plan(due, Request(due), TripProviders());
    Add(checks, "bank: a withdrawal comes before the vendor stop",
        withdrawn.Stops.size() == 2 && at(withdrawn, ErrandKind::BankWithdraw) == 0 &&
            at(withdrawn, ErrandKind::Sell) == 1,
        Describe(withdrawn));
}

// ---- One town visit (economy EC15a, EC.12): buy at the house, take the mail, buy the vendor's reagents, craft, post
// --

constexpr uint32_t TOWN_VENDOR = 104;    // general goods on the town square, beside the auctioneer, mailbox and banker
constexpr uint32_t SUPPLY_VENDOR = 105;  // trade supplies, 70 yd off the square
constexpr uint32_t TOWN_ROUTE_VENDOR = 106;  // a vendor on the bot's route, 50 yd out, far from the town
constexpr uint32_t TOWN_POINTS_SMALL = 5;
constexpr uint32_t TOWN_POINTS_LARGE = 40;
constexpr uint32_t TOWN_HELD_CASTS = 2;        // the bags hold the reagents of this many casts
constexpr uint32_t TOWN_STEP_HOUSE_CASTS = 6;  // the step check's house: this many casts' units
constexpr uint32_t TOWN_HOUSE_CASTS = 50;      // the house lists this many casts' units within the buy lines' ceilings

// A crafter of the print: its line's next craft (harness values: orange, a point a cast), the station it needs and its
// reagents: units a cast, a house unit's price within the ceiling, a vendor's (0: no vendor sells it), units banked
struct TownReagent
{
    uint32_t Item;
    uint32_t PerCast;
    uint32_t HouseCopper;
    uint32_t VendorCopper;
    uint32_t Bank;
};

struct TownCrafter
{
    char const* Name;
    uint32_t Recipe;
    uint32_t Focus;
    std::vector<TownReagent> Reagents;
};

inline std::vector<TownCrafter> const& TownCrafters()
{
    static std::vector<TownCrafter> const crafters = {
        {"tailor", 2385, 0, {{2996, 1, 30, 0, 3}, {2320, 1, 0, 10, 0}}},  // Brown Linen Vest: a bolt, a thread
        {"blacksmith", 2662, CRAFT_FOCUS, {{2840, 4, 15, 0, 0}}},         // Copper Chain Pants: bars, at an anvil
        {"alchemist", 2330, 0, {{2447, 1, 10, 0, 0}, {765, 1, 10, 0, 0}, {3371, 1, 0, 4, 0}}},  // Minor Healing Potion
        {"enchanter", 7418, 0, {{10940, 1, 40, 0, 0}}},  // Enchant Bracer - Minor Health: a dust
    };
    return crafters;
}

// The town: a general vendor with an auctioneer, a mailbox and a banker within STOP_JOIN_YARDS (one stop), a trade
// supplies vendor 70 yd off it and an anvil halfway there; the bot governed, 10 free and 2 sellable slots
inline ErrandSnapshot TownBot(uint32_t supplyServices)
{
    ErrandSnapshot bot = GovernedBot(10, 2);
    WithServices(bot,
                 {{TOWN_VENDOR, At(310.0f, 10.0f), SERVICE_VENDOR},
                  {SUPPLY_VENDOR, At(300.0f, 80.0f), supplyServices},
                  {STATION, At(150.0f, 0.0f), SERVICE_STATION}},
                 {{AUCTIONEER_ID, At(300.0f, 0.0f), SERVICE_AUCTIONEER},
                  {MAILBOX_ID, At(320.0f, 0.0f), SERVICE_MAILBOX},
                  {BANKER_ID, At(330.0f, -20.0f), SERVICE_BANKER}});
    return bot;
}

// The tip's provider order (31ad76a5c): the craft before the auction, the deposit before the mail. The before rows
// and the order's negative control plan with it
inline std::vector<ProviderRow> const& TipTripProviders()
{
    static std::vector<ProviderRow> const rows = []
    {
        std::vector<ProviderRow> all = {{ErrandKind::BankWithdraw, "bank_withdraw", &ProvideBankWithdraw}};
        all.insert(all.end(), TravelProviders().begin(), TravelProviders().end());
        all.push_back({ErrandKind::Craft, "craft", &ProvideCraft});
        all.push_back({ErrandKind::Auction, "auction", &ProvideAuction});
        all.push_back({ErrandKind::BankDeposit, "bank_deposit", &ProvideBankDeposit});
        all.push_back({ErrandKind::Mail, "mail", &ProvideMail});
        return all;
    }();
    return rows;
}

// The town run's steps as the trip does them: a stop's errands in order (the supply vendor's shop as "vendor", the
// post after a craft at a stop with an auctioneer), the stops apart by " | "
inline std::string TownSteps(TripPlan const& plan)
{
    std::string text;
    for (TripStop const& stop : plan.Stops)
    {
        text += text.empty() ? "" : " |";
        for (ErrandOffer const& errand : stop.Errands)
        {
            bool const vendor = errand.Kind == ErrandKind::Shop && errand.Id == CRAFT_SUPPLY_ID;
            text += std::string(" ") + (vendor ? "vendor" : ErrandKindName(errand.Kind));
            if (errand.Kind == ErrandKind::Craft && PostsAfterCraft(stop))
                text += " post";
        }
    }
    return text.empty() ? " none" : text;
}

inline float CraftOfferWorth(ErrandSnapshot const& bot, std::vector<ProviderRow> const& rows)
{
    for (ErrandOffer const& offer : CollectOffers(bot, rows))
        if (offer.Kind == ErrandKind::Craft)
            return offer.WorthCopper;
    return 0.0f;
}

inline std::string TownRow(ErrandSnapshot const& bot, std::vector<ProviderRow> const& rows, TripPlan const& plan,
                           std::string const& cause)
{
    return std::string("opened ") + (TripOpened(plan) ? "1" : "0") + "; order:" + TownSteps(plan) + "; worth " +
           std::to_string(static_cast<long long>(CraftOfferWorth(bot, rows))) + " c; cause " + cause + "; " +
           Describe(plan);
}

// Today's view of the crafter (the tip, 31ad76a5c): the queued craft the bags allow (TOWN_HELD_CASTS casts) worth its
// queue's share for those casts, a point each at a minute of play; the lag, the bank and the house are not seen, so
// both lags plan alike
inline ErrandSnapshot TownBefore(TownCrafter const& crafter)
{
    ErrandSnapshot bot = TownBot(SERVICE_VENDOR);
    bot.Craft = {crafter.Recipe, crafter.Focus, TOWN_HELD_CASTS * bot.Rates.EarnCopperPerMinute};
    return bot;
}

// The print's before rows (EC15-runs.md): a lagging crafter whose reagents the bags hold for two casts opens no trip
inline void TownVisitBefore(std::vector<Check>& checks)
{
    for (TownCrafter const& crafter : TownCrafters())
        for (uint32_t const lag : {TOWN_POINTS_SMALL, TOWN_POINTS_LARGE})
        {
            ErrandSnapshot const bot = TownBefore(crafter);
            TripPlan const plan = Plan(bot, Request(bot), TipTripProviders());
            Add(checks, std::string("town print: ") + crafter.Name + " lag " + std::to_string(lag) + ": before",
                !TripOpened(plan), TownRow(bot, TipTripProviders(), plan, "-"));
        }
}

constexpr float TOWN_POINT_MINUTES = 1.0f;  // Planner::Goals::SKILLUP_MINUTES: a point is worth a minute of play

// The crafter after EC15a: the line lags `lag` points at a point a cast; the bags hold the reagents of TOWN_HELD_CASTS
// casts (today's queued craft stays as AddCraft fills it), the bank its banked units, the house TOWN_HOUSE_CASTS
// casts' units within the ceilings, the supply vendor sells the vendor reagents; the run may spend the purse
inline ErrandSnapshot TownAfter(TownCrafter const& crafter, uint32_t lag)
{
    ErrandSnapshot bot = TownBot(SERVICE_VENDOR | SERVICE_SUPPLY_VENDOR);
    bot.Craft = {crafter.Recipe, crafter.Focus, TOWN_HELD_CASTS * bot.Rates.EarnCopperPerMinute};
    CraftLine& line = bot.Craft.Line;
    line.Recipe = crafter.Recipe;
    line.Known = true;
    line.Focus = crafter.Focus;
    line.LagPoints = lag;
    line.PointsPerCast = 1.0f;
    line.PointMinutes = TOWN_POINT_MINUTES;
    line.SpendCopper = bot.Money;
    for (TownReagent const& reagent : crafter.Reagents)
        line.Reagents.push_back({reagent.Item, reagent.PerCast, TOWN_HELD_CASTS * reagent.PerCast, reagent.Bank, 0,
                                 reagent.HouseCopper ? TOWN_HOUSE_CASTS * reagent.PerCast : 0, reagent.HouseCopper,
                                 reagent.VendorCopper});
    return bot;
}

// The cause a row names: the town run's, else the craft's refusal in the plan, else "-"
inline std::string TownCause(ErrandSnapshot const& bot, TripPlan const& plan)
{
    CraftCause const cause = CraftTownOf(bot).Cause;
    if (cause != CraftCause::None)
        return CraftCauseWord(cause);
    for (Refusal const& refusal : plan.Refused)
        if (refusal.Offer.Kind == ErrandKind::Craft)
            return refusal.Reason;
    return "-";
}

// The position of the trip's first errand `is` takes, its errands counted in order over the stops; npos if none
template <typename Is>
inline std::size_t StepOf(TripPlan const& plan, Is const& is)
{
    std::size_t step = 0;
    for (TripStop const& stop : plan.Stops)
        for (ErrandOffer const& errand : stop.Errands)
        {
            if (is(errand))
                return step;
            ++step;
        }
    return std::string::npos;
}

inline std::size_t StepOfKind(TripPlan const& plan, ErrandKind kind)
{
    return StepOf(plan, [kind](ErrandOffer const& errand) { return errand.Kind == kind; });
}

// The craft is on the trip and no supply errand comes after it
inline bool CraftAfterItsSupply(TripPlan const& plan)
{
    std::size_t const craft = StepOfKind(plan, ErrandKind::Craft);
    if (craft == std::string::npos)
        return false;
    std::size_t step = 0;
    for (TripStop const& stop : plan.Stops)
        for (ErrandOffer const& errand : stop.Errands)
        {
            if (errand.Supply && step > craft)
                return false;
            ++step;
        }
    return true;
}

inline bool HasSupply(TripPlan const& plan)
{
    return StepOf(plan, [](ErrandOffer const& errand) { return errand.Supply; }) != std::string::npos;
}

// The same stops (entries in order) with the same errands (in any order) and the same refusals
inline bool SameTrip(TripPlan const& a, TripPlan const& b)
{
    auto const kinds = [](std::vector<ErrandOffer> const& errands)
    {
        std::vector<int> out;
        for (ErrandOffer const& errand : errands)
            out.push_back(static_cast<int>(errand.Kind));
        std::sort(out.begin(), out.end());
        return out;
    };
    auto const refused = [](TripPlan const& plan)
    {
        std::vector<std::string> out;
        for (Refusal const& refusal : plan.Refused)
            out.push_back(std::string(ErrandKindName(refusal.Offer.Kind)) + "/" + refusal.Reason);
        std::sort(out.begin(), out.end());
        return out;
    };
    if (a.Stops.size() != b.Stops.size() || refused(a) != refused(b))
        return false;
    for (std::size_t i = 0; i < a.Stops.size(); ++i)
        if (a.Stops[i].Id != b.Stops[i].Id || kinds(a.Stops[i].Errands) != kinds(b.Stops[i].Errands))
            return false;
    return true;
}

// The print's after rows: a large lag opens the town run with its craft after its supply; a small one is refused by
// the detour rule with no supply errand on the trip or in the refusals
inline void TownVisitAfter(std::vector<Check>& checks)
{
    for (TownCrafter const& crafter : TownCrafters())
        for (uint32_t const lag : {TOWN_POINTS_SMALL, TOWN_POINTS_LARGE})
        {
            ErrandSnapshot const bot = TownAfter(crafter, lag);
            TripPlan const plan = Plan(bot, Request(bot), TripProviders());
            bool const quiet =
                !HasSupply(plan) && std::none_of(plan.Refused.begin(), plan.Refused.end(),
                                                 [](Refusal const& refusal) { return refusal.Offer.Supply; });
            bool const pass = lag == TOWN_POINTS_LARGE
                                  ? TripOpened(plan) && CraftAfterItsSupply(plan)
                                  : !TripOpened(plan) && TownCause(bot, plan) == "detour_not_worth" && quiet;
            Add(checks, std::string("town print: ") + crafter.Name + " lag " + std::to_string(lag) + ": after", pass,
                TownRow(bot, TripProviders(), plan, TownCause(bot, plan)));
        }
}

// Economy EC61: a town run that made nothing is not planned again from the same line
inline void TownTried(std::vector<Check>& checks)
{
    TownCrafter const& tailor = TownCrafters()[0];
    // Bot 36: the materials are in the bags and the craft is refused
    ErrandSnapshot held = TownAfter(tailor, TOWN_POINTS_LARGE);
    for (CraftReagent& reagent : held.Craft.Line.Reagents)
        reagent.Bags = TOWN_POINTS_LARGE * reagent.PerCast;
    held.Craft.Line.Skill = 100;
    auto const refused = [](ErrandSnapshot snapshot, bool made, bool bagsFull, bool interrupted)
    {
        CraftTried record = snapshot.Tried;
        NoteRunEnd(record, CraftTriedOf(snapshot), made, bagsFull, interrupted);
        snapshot.Tried = record;
        return snapshot;
    };
    ErrandSnapshot const tried = refused(held, false, false, false);
    CraftTown const first = CraftTownOf(held);
    CraftTown const second = CraftTownOf(tried);
    TripPlan const secondTrip = Plan(tried, Request(tried), TripProviders());
    Add(checks, "town (EC61): a run that made nothing is planned once from its line, then tried",
        first.Casts > 0 && second.Cause == CraftCause::Tried && !second.Casts &&
            !PlanHasKind(secondTrip, ErrandKind::Craft),
        std::string("first: ") + std::to_string(first.Casts) + " casts; second: " + CraftCauseWord(second.Cause));

    std::string kept;
    auto const lifts = [&kept](char const* name, ErrandSnapshot const& changed)
    {
        bool const lifted = CraftTownOf(changed).Cause != CraftCause::Tried;
        if (!lifted)
            kept += std::string(" ") + name;
        return lifted;
    };
    ErrandSnapshot skill = tried;
    ++skill.Craft.Line.Skill;
    ErrandSnapshot unit = tried;
    ++unit.Craft.Line.Reagents[0].Bags;
    ErrandSnapshot bank = tried;
    ++bank.Craft.Line.Reagents[0].Bank;
    ErrandSnapshot lot = tried;
    ++lot.Craft.Line.Reagents[0].Mail;
    ErrandSnapshot offer = tried;
    ++offer.Craft.Line.Reagents[0].HouseUnits;
    ErrandSnapshot seller = tried;
    seller.Craft.Line.Reagents[0].VendorCopper = seller.Craft.Line.Reagents[0].VendorCopper ? 0 : 1;
    ErrandSnapshot station = tried;
    station.Craft.Line.Carried = !station.Craft.Line.Carried;
    ErrandSnapshot rank = tried;  // the trainer of the next rank is on the trip, or it is learned (economy ED11a)
    rank.Craft.Line.RankBy = 3101;
    bool const all = lifts("skill", skill) && lifts("unit", unit) && lifts("bank", bank) && lifts("lot", lot) &&
                     lifts("offer", offer) && lifts("vendor", seller) && lifts("station", station) &&
                     lifts("rank", rank);
    ErrandSnapshot clock = tried;
    ++clock.Craft.Line.LagPoints;
    clock.Craft.Line.SpendCopper += 100;
    clock.FreeSlots += 1;
    Add(checks,
        "town (EC61): a skill point, a new unit, a delivered lot, a changed offer, a station and a rank each lift it "
        "(control: a grown lag, more gold and, without bags_full, more room do not)",
        all && CraftTownOf(clock).Cause == CraftCause::Tried, "kept:" + kept);

    ErrandSnapshot const full = refused(held, false, true, false);
    ErrandSnapshot room = full;
    ++room.FreeSlots;
    Add(checks, "town (EC61): a bags_full end is lifted by room (control: the same room keeps it)",
        CraftTownOf(full).Cause == CraftCause::Tried && CraftTownOf(room).Cause != CraftCause::Tried,
        std::string("same: ") + CraftCauseWord(CraftTownOf(full).Cause));

    ErrandSnapshot const cut = refused(held, false, false, true);
    ErrandSnapshot again = tried;
    ++again.Craft.Line.Skill;
    ErrandSnapshot back = refused(again, true, false, false);
    back.Craft.Line.Skill = held.Craft.Line.Skill;
    Add(checks, "town (EC61): an interrupted run leaves nothing and a run that made something clears the record",
        CraftTownOf(cut).Casts > 0 && CraftTownOf(back).Casts > 0,
        std::string("cut: ") + CraftCauseWord(CraftTownOf(cut).Cause) +
            "; after made: " + CraftCauseWord(CraftTownOf(back).Cause));

    // Random walk over lines: the invariant is that two runs in a row that make nothing never start from the same line,
    // and a run is refused only from the line of the last run that made nothing, with no run that made something since
    std::mt19937 random(61);
    ErrandSnapshot bot = held;
    int lastNothing = -1;
    int runs = 0;
    int refusals = 0;
    int bad = 0;
    auto const key = [](ErrandSnapshot const& snapshot)
    {
        CraftLine const& line = snapshot.Craft.Line;
        return static_cast<int>(line.Skill * 100 + line.Reagents[0].Bags * 10 + line.Reagents[0].Mail * 2 +
                                (line.Carried ? 1 : 0));
    };
    for (int step = 0; step < 4000; ++step)
    {
        CraftLine& line = bot.Craft.Line;
        line.Skill = 100 + random() % 2;
        line.Reagents[0].Bags = TOWN_POINTS_LARGE * line.Reagents[0].PerCast + random() % 2;
        line.Reagents[0].Mail = random() % 2;
        line.Carried = random() % 2;
        CraftTown const town = CraftTownOf(bot);
        if (town.Cause == CraftCause::Tried)
        {
            ++refusals;
            bad += lastNothing != key(bot);
            continue;
        }
        if (!town.Casts)
            continue;
        ++runs;
        std::uint32_t const outcome = random() % 3;  // nothing, made, interrupted
        bad += outcome == 0 && lastNothing == key(bot);
        bot = refused(bot, outcome == 1, false, outcome == 2);
        if (outcome == 0)
            lastNothing = key(bot);
        else if (outcome == 1)
            lastNothing = -1;
    }
    Add(checks, "town (EC61): a random walk over lines finds no counterexample of the invariant",
        !bad && runs > 100 && refusals > 100,
        std::to_string(bad) + " bad, " + std::to_string(runs) + " runs, " + std::to_string(refusals) + " refusals");
}

// The town run's rules (economy EC15a, PLAN 4 point 5), each with its control
// Economy-2 ED4: a green bought at the stop's auction visit is taken from the mail and disenchanted there
inline void TownPurchases(std::vector<Check>& checks)
{
    // The stop: the mail and the crafts still to do, whether the crafts' products are listed after them; then the
    // auction visit that ran, or the post of the crafts, has bought
    struct Stop
    {
        bool mail;
        bool craft;
        bool posts;
    };
    auto const after = [](Stop const& stop, ErrandStep visit, bool saleCrafts, bool greens, bool& anew)
    {
        std::vector<ErrandTask> tasks;
        PutTask(tasks, {.Step = visit, .Kind = ErrandKind::Auction, .State = TaskState::Running, .Greens = greens});
        if (stop.mail)
            PutTask(tasks, {.Step = ErrandStep::Mail, .Kind = ErrandKind::Mail});
        if (stop.craft)
            PutTask(tasks, {.Step = ErrandStep::Craft, .Kind = ErrandKind::Craft, .Posts = stop.posts});
        if (visit == ErrandStep::Post)
            PutTask(tasks, {.Step = ErrandStep::Craft, .Kind = ErrandKind::Craft, .State = TaskState::Done});
        anew = Settle(tasks, [saleCrafts] { return saleCrafts; });
        return tasks;
    };
    auto const check = [&](char const* name, Stop const& stop, ErrandStep visit, bool saleCrafts, bool greens,
                           Stop const& want, bool wantAnew)
    {
        bool anew = false;
        std::vector<ErrandTask> tasks = after(stop, visit, saleCrafts, greens, anew);
        ErrandTask const* const craft = TaskToDo(tasks, ErrandStep::Craft);
        Stop const got{TaskToDo(tasks, ErrandStep::Mail) != nullptr, craft != nullptr, craft && craft->Posts};
        AddAfterCraft(tasks, false);
        bool const listed = TaskToDo(tasks, ErrandStep::Post) != nullptr;
        Add(checks, name,
            got.mail == want.mail && got.craft == want.craft && got.posts == want.posts && listed == want.posts &&
                anew == wantAnew,
            "mail " + std::to_string(got.mail) + " craft " + std::to_string(got.craft) + " post " +
                std::to_string(got.posts) + " anew " + std::to_string(anew));
    };

    check("town: a green bought at a stop with mail and no craft crafts there", {true, false, false},
          ErrandStep::Auction, false, true, {true, true, false}, true);
    check("town: a green bought at a stop with neither mail nor craft takes both", {false, false, false},
          ErrandStep::Auction, false, true, {true, true, false}, true);
    check("town: a green bought at the post visit takes the mail and crafts again, and posts no more",
          {false, false, false}, ErrandStep::Post, false, true, {true, true, false}, true);
    check("town: a green bought before the crafts keeps their post", {false, true, true}, ErrandStep::Auction, false,
          true, {true, true, true}, true);
    check("town: nothing bought leaves the stop as planned", {false, true, false}, ErrandStep::Auction, false, false,
          {false, true, false}, false);
    check("town: sale inputs take the mail, the crafts and the post", {false, false, false}, ErrandStep::Auction, true,
          false, {true, true, true}, true);
}

inline void TownVisit(std::vector<Check>& checks)
{
    TownCrafter const& tailor = TownCrafters()[0];
    TownCrafter const& smith = TownCrafters()[1];
    TownCrafter const& enchanter = TownCrafters()[3];
    std::size_t const none = std::string::npos;

    // A purchase and the craft that uses it at one stop: the mailbox between. Control: the tip's order crafts first
    ErrandSnapshot const buys = TownAfter(enchanter, TOWN_POINTS_LARGE);
    TripPlan const town = Plan(buys, Request(buys), TripProviders());
    TripPlan const tip = Plan(buys, Request(buys), TipTripProviders());
    auto const between = [](TripPlan const& plan)
    {
        std::size_t const craft = StepOfKind(plan, ErrandKind::Craft);
        return craft != std::string::npos &&
               StepOfKind(plan, ErrandKind::Auction) < StepOfKind(plan, ErrandKind::Mail) &&
               StepOfKind(plan, ErrandKind::Mail) < craft;
    };
    Add(checks,
        "town: a run that buys a path material takes the mail between the purchase and the craft (control: the "
        "tip's order crafts first)",
        between(town) && !between(tip), "order:" + TownSteps(town) + "; tip's order:" + TownSteps(tip));

    // EC21: the cheaper seller. The house lists the dust below the supply vendor's price: the run buys it there and
    // takes the mail before the craft, nothing at the vendor. Controls: a vendor cheaper than the house sells all 38
    // lacking units; with 10 cheaper listed units the vendor sells the other 28
    uint32_t const houseEach = enchanter.Reagents[0].HouseCopper;
    ErrandSnapshot dear = buys;
    dear.Craft.Line.Reagents[0].VendorCopper = houseEach * 20;
    CraftTown const dearTown = CraftTownOf(dear);
    TripPlan const dearTrip = Plan(dear, Request(dear), TripProviders());
    ErrandSnapshot cheap = buys;
    cheap.Craft.Line.Reagents[0].VendorCopper = houseEach / 2;
    CraftTown const cheapTown = CraftTownOf(cheap);
    ErrandSnapshot part = dear;
    part.Craft.Line.Reagents[0].HouseUnits = 10;
    CraftTown const partTown = CraftTownOf(part);
    uint32_t const lacking = TOWN_POINTS_LARGE - TOWN_HELD_CASTS;
    auto const vendorUnits = [](CraftTown const& run)
    { return run.VendorUnits.size() == 1 ? run.VendorUnits[0].second : 0u; };
    Add(checks,
        "town: the house's units listed below the supply vendor's price are bought there, the mail before the craft "
        "(controls: a cheaper vendor sells all 38; 10 cheaper listed units, the vendor the other 28)",
        dearTown.Casts == TOWN_POINTS_LARGE && dearTown.Auction && dearTown.Mail && !dearTown.Vendor &&
            dearTown.VendorUnits.empty() && between(dearTrip) && cheapTown.Vendor && !cheapTown.Auction &&
            vendorUnits(cheapTown) == lacking && partTown.Auction && partTown.Vendor &&
            vendorUnits(partTown) == lacking - 10,
        "dear vendor: order:" + TownSteps(dearTrip) + ", vendor units " + std::to_string(vendorUnits(dearTown)) +
            "; cheap vendor: house " + std::to_string(cheapTown.Auction) + ", vendor units " +
            std::to_string(vendorUnits(cheapTown)) + "; 10 listed: vendor units " +
            std::to_string(vendorUnits(partTown)));

    // A craft never before its purchase: with nothing to sell (the sale's own rule stays out), the anvil lies on the
    // way to the town and its stop still comes after the town's. Control: holding the bars with mail waiting, nothing
    // is bought and the stops keep the way's order, the anvil first
    ErrandSnapshot smithBuys = TownAfter(smith, TOWN_POINTS_LARGE);
    smithBuys.SellableSlots = 0;
    TripPlan const smithTrip = Plan(smithBuys, Request(smithBuys), TripProviders());
    ErrandSnapshot smithHolds = smithBuys;
    smithHolds.Craft.Line.Reagents[0].Bags = TOWN_POINTS_LARGE * smith.Reagents[0].PerCast;
    smithHolds.MailSeenCopper = 5000;
    TripPlan const holdsTrip = Plan(smithHolds, Request(smithHolds), TripProviders());
    bool const townFirst = smithTrip.Stops.size() == 2 && smithTrip.Stops[0].Id == TOWN_VENDOR &&
                           smithTrip.Stops[1].Id == STATION && CraftAfterItsSupply(smithTrip) &&
                           StepOfKind(smithTrip, ErrandKind::Auction) < StepOfKind(smithTrip, ErrandKind::Craft);
    bool const anvilFirst = holdsTrip.Stops.size() == 2 && holdsTrip.Stops[0].Id == STATION &&
                            holdsTrip.Stops[1].Id == TOWN_VENDOR && StepOfKind(holdsTrip, ErrandKind::Auction) == none;
    Add(checks,
        "town: a craft never comes before its purchase: the town's stop before the anvil's on its way "
        "(control: holding the bars, the way's order, the anvil first)",
        townFirst && anvilFirst, Describe(smithTrip) + "; holding: " + Describe(holdsTrip));

    // A run without a purchase: mail seen, stock to list, a sale and a queued craft plan the same stops, errands and
    // refusals as in the tip's order, with no supply errand. Control: the same bot with a lagging line that buys
    ErrandSnapshot plain = TownBot(SERVICE_VENDOR | SERVICE_SUPPLY_VENDOR);
    plain.MailSeenCopper = 5000;
    plain.AuctionStockWorth = 5000;
    plain.Craft = {enchanter.Recipe, 0, 200.0f};
    TripPlan const now = Plan(plain, Request(plain), TripProviders());
    TripPlan const before = Plan(plain, Request(plain), TipTripProviders());
    ErrandSnapshot lagging = plain;
    lagging.Craft.Line = buys.Craft.Line;
    TripPlan const withLine = Plan(lagging, Request(lagging), TripProviders());
    Add(checks,
        "town: a run without a purchase plans the same stops, errands and refusals as the tip's order "
        "(control: a lagging line that buys adds its supply)",
        SameTrip(now, before) && !HasSupply(now) && HasSupply(withLine),
        Describe(now) + "; tip's order: " + Describe(before) + "; lagging: " + Describe(withLine));

    // A lagging craft with buyable materials opens a trip, without a station too (was WPC38). Control: nothing
    // buyable and nothing held (no queued craft either) opens none
    ErrandSnapshot bare = buys;
    bare.Craft.Spell = 0;
    bare.Craft.Line.Reagents[0].Bags = 0;
    bare.Craft.Line.Reagents[0].HouseUnits = 0;
    TripPlan const bareTrip = Plan(bare, Request(bare), TripProviders());
    Add(checks,
        "town: a lagging craft with buyable materials opens a trip, also without a station (control: nothing "
        "buyable and nothing held opens none)",
        TripOpened(town) && PlanHasKind(town, ErrandKind::Craft) && !TripOpened(bareTrip) &&
            !PlanHasKind(bareTrip, ErrandKind::Craft),
        Describe(town) + "; nothing: " + Describe(bareTrip));

    // ED5a: a cast gives the server's skill-up step. The bags and the house hold the bars of a few casts at a smith at
    // skill 50 (yellow 70): at a step of 1 their points do not pay the run, at 2 they do
    auto const stepped = [&smith](std::uint32_t step)
    {
        ErrandSnapshot bot = TownAfter(smith, TOWN_POINTS_LARGE);
        bot.Craft.Line.PointsPerCast = SessionRules::CraftPoints(50, 150, 70, 90, 1, step);
        bot.Craft.Line.Reagents[0].HouseUnits = TOWN_STEP_HOUSE_CASTS * smith.Reagents[0].PerCast;
        return bot;
    };
    ErrandSnapshot const one = stepped(1);
    ErrandSnapshot const two = stepped(2);
    TripPlan const oneTrip = Plan(one, Request(one), TripProviders());
    TripPlan const twoTrip = Plan(two, Request(two), TripProviders());
    Add(checks, "town: a skill-up step of 2 makes a run pay that a step of 1 refuses (ED5a)",
        !TripOpened(oneTrip) && TownCause(one, oneTrip) == "detour_not_worth" && TripOpened(twoTrip) &&
            CraftAfterItsSupply(twoTrip),
        "step 1: " + TownRow(one, TripProviders(), oneTrip, TownCause(one, oneTrip)) +
            "; step 2: " + TownRow(two, TripProviders(), twoTrip, TownCause(two, twoTrip)));

    // ED5c: the run buys for all its casts, not for the path's short stretch: a smith at 50 of 75 (2662 takes 4 bars,
    // yellow 50, grey 90, a step of 2), 60 bars listed in lots of 20, a path line of 16
    AuctionRules::BuyLine const stretch = AuctionRules::PathLine(2840, 16, 10, 0, {1.0f, 1.0f}, 0, 0);
    auto const smithRun = [&buys, &stretch](std::uint32_t lag, std::uint32_t yellow, std::uint64_t gold,
                                            std::vector<std::uint32_t> const& lotCopper)
    {
        ErrandSnapshot bot = buys;
        CraftLine& line = bot.Craft.Line;
        line.Recipe = 2662;
        line.Skill = 50;
        line.Cap = 75;
        line.LagPoints = lag;
        line.SpendCopper = gold;
        SetPoints(line, yellow, yellow + 40, 2);
        line.Reagents = {{2840, 4}};
        AuctionIndex::CurrentOffers offers;
        for (std::uint32_t const copper : lotCopper)
        {
            AuctionIndex::OfferLine& lot = offers.cheapest.emplace_back();
            lot.count = 20;
            lot.buyout = copper;
            lot.houseId = 2;
        }
        FillHouse(line, line.Reagents[0], stretch, offers, 2);
        return CraftTownOf(bot);
    };
    auto const runText = [](CraftTown const& run)
    {
        return std::to_string(run.Casts) + " casts, " + std::to_string(run.BuyCopper) + " c, " +
               std::to_string(run.Points) + " points";
    };
    std::vector<std::uint32_t> const threeLots = {100, 100, 100};
    CraftTown const allCasts = smithRun(25, 50, 100000, threeLots);
    Add(checks, "town (ED5c): 60 bars listed and a stretch's want of 16 give the run's 13 casts, 52 bars at 5 c",
        allCasts.Casts == 13 && allCasts.BuyCopper == 52 * 5, runText(allCasts));
    CraftTown const orange = smithRun(25, 80, 100000, threeLots);
    Add(checks, "town (ED5c): the run's points fade with the colour (control: an orange recipe gives 2 a cast)",
        std::abs(allCasts.Points - 19.5f) < 0.3f && orange.Casts == 13 && orange.Points == 25.0f &&
            smithRun(24, 80, 100000, {100, 100}).Points == 20.0f,
        runText(allCasts) + "; orange " + runText(orange));
    CraftTown const poorRun = smithRun(25, 50, 100, threeLots);
    CraftTown const dearRun = smithRun(25, 50, 100000, {100, 100, 300});
    CraftTown const smallRun = smithRun(3, 50, 100000, threeLots);
    Add(checks,
        "town (ED5c): gold for 20 bars gives 5 casts, a lot over the ceiling is not counted (10 casts), 3 "
        "points of lag give 2 casts",
        poorRun.Casts == 5 && dearRun.Casts == 10 && smallRun.Casts == 2 && smallRun.BuyCopper == 8 * 5,
        runText(poorRun) + "; " + runText(dearRun) + "; " + runText(smallRun));

    // ED5a: the next craft lacks a part the bot makes itself (a jeweller at skill 1: the ring takes 2 wires, a wire 2
    // bars, 8 bars at the house, 2 rings on the path): the run makes the part. Controls: a part that gives no point and
    // one whose material nobody sells leave the ring its cause; wires in the bags, or at the house, keep the ring
    constexpr uint32_t RING = 25493;
    constexpr uint32_t WIRE_CRAFT = 25255;
    constexpr uint32_t WIRE = 20816;
    constexpr uint32_t BAR = 2840;
    constexpr uint32_t RING_CASTS = 2;
    CraftLine ring = buys.Craft.Line;
    ring.Recipe = RING;
    ring.LagPoints = 29;
    ring.PointsPerCast = 2.0f;
    ring.Reagents = {{WIRE, 2}};
    CraftLine wire = ring;
    wire.Recipe = WIRE_CRAFT;
    wire.Part.Item = WIRE;
    wire.Reagents = {{BAR, 2, 0, 0, 0, 8, 5}};
    auto const runs = [&buys](CraftLine const& line)
    {
        ErrandSnapshot bot = buys;
        bot.Craft.Line = line;
        return CraftTownOf(bot);
    };
    CraftLine const chosen = RunCraftOf(ring, RING_CASTS, {wire});
    CraftTown const wireRun = runs(chosen);
    CraftLine grey = wire;
    grey.PointsPerCast = 0.0f;
    CraftLine unsold = wire;
    unsold.Reagents[0].HouseUnits = 0;
    CraftLine ringHeld = ring;
    ringHeld.Reagents[0].Bags = 2;
    CraftLine ringListed = ring;
    ringListed.Reagents[0].HouseUnits = 2;
    CraftLine ringStone = ringHeld;  // the wire is there, another reagent is not: more wire brings no ring
    ringStone.Reagents.push_back({2835, 1});
    CraftLine const greyLine = RunCraftOf(ring, RING_CASTS, {grey});
    CraftLine const unsoldLine = RunCraftOf(ring, RING_CASTS, {unsold});
    auto const refusedRing = [&runs](CraftLine const& line)
    { return line.Recipe == RING && !line.Part.For && runs(line).Cause == CraftCause::NothingBuyable; };
    Add(checks, "town (ED5a): a run makes the part the next craft lacks and the bot makes itself",
        runs(ring).Cause == CraftCause::NothingBuyable && chosen.Recipe == WIRE_CRAFT && wireRun.Casts == 4 &&
            wireRun.Auction && RunCraftOf(ring, RING_CASTS, {grey, wire}).Recipe == WIRE_CRAFT,
        "craft " + std::to_string(chosen.Recipe) + ", " + CraftCauseWord(wireRun.Cause) + ", " +
            std::to_string(wireRun.Casts) + " casts");
    Add(checks,
        "town (ED5a): the next craft stays the run's: a part without a point, or whose material nobody sells "
        "(nothing_buyable); the part held or listed; the part held and another reagent lacking",
        refusedRing(greyLine) && refusedRing(unsoldLine) && RunCraftOf(ringHeld, RING_CASTS, {wire}).Recipe == RING &&
            RunCraftOf(ringListed, RING_CASTS, {wire}).Recipe == RING &&
            refusedRing(RunCraftOf(ringStone, RING_CASTS, {wire})),
        std::string("no point: ") + CraftCauseWord(runs(greyLine).Cause) +
            "; unsold: " + CraftCauseWord(runs(unsoldLine).Cause));

    // ED5d: a pigment nobody offers is wanted as its herbs: Moonglow Ink takes 2 pigments, 5 herbs give 6, 35 points of
    // lag at 2 a cast
    constexpr uint32_t INK = 52843;
    constexpr uint32_t PIGMENT = 39151;
    constexpr uint32_t HERB = 2449;
    CraftLine ink = ring;
    ink.Recipe = INK;
    ink.LagPoints = 35;
    ink.Reagents = {{PIGMENT, 2}};
    auto const herbs = [&ink](uint32_t bags, uint32_t listed)
    {
        CraftLine line = ink;
        line.Reagents = {{HERB, 2, bags, 0, 0, listed, 5, 0, PIGMENT, 5, 6.0}};
        return line;
    };
    auto const inkOf = [](CraftLine const& next, std::vector<CraftLine> const& milled)
    {
        std::size_t const at = MilledCraftOf(next, milled);
        return at < milled.size() ? milled[at] : next;
    };
    auto const inkText = [&runText](CraftTown const& run) { return runText(run) + " " + CraftCauseWord(run.Cause); };
    CraftLine const chosenInk = inkOf(ink, {herbs(0, 0), herbs(0, 40)});
    CraftReagent const& herb = chosenInk.Reagents[0];
    CraftTown const inkRun = runs(chosenInk);
    Add(checks, "town (ED5d): an ink without a pigment and its herb are one run: 18 casts, 6 mills, 30 herbs at 5 c",
        inkRun.Casts == 18 && inkRun.BuyCopper == 150 && inkRun.Auction && herb.Takes && MillCasts(herb, 18) == 6 &&
            RunUnits(18, herb) == 30,
        inkText(inkRun));
    CraftTown const fewHerbs = runs(inkOf(ink, {herbs(0, 20)}));
    CraftTown const heldHerbs = runs(inkOf(ink, {herbs(30, 0)}));
    Add(checks, "town (ED5d): 20 listed herbs give 12 casts; 30 held ones give 18 and nothing is bought",
        fewHerbs.Casts == 12 && fewHerbs.BuyCopper == 100 && heldHerbs.Casts == 18 && !heldHerbs.BuyCopper &&
            !heldHerbs.Auction,
        inkText(fewHerbs) + "; held " + inkText(heldHerbs));
    CraftLine inkHeld = ink;
    inkHeld.Reagents[0].Bags = 2;
    CraftLine inkListed = ink;
    inkListed.Reagents[0].HouseUnits = 2;
    CraftLine inkVial = ink;  // another reagent lacks too: the herb brings no ink
    inkVial.Reagents.push_back({3371, 1});
    CraftLine vialHerbs = herbs(0, 40);
    vialHerbs.Reagents.push_back({3371, 1});
    Add(checks,
        "town (ED5d): no herb, fewer than a cast mills or another reagent lacking: nothing_buyable; a pigment held or "
        "listed: the ink's own run, no mill",
        runs(inkOf(ink, {herbs(0, 0)})).Cause == CraftCause::NothingBuyable &&
            runs(inkOf(ink, {herbs(4, 0)})).Cause == CraftCause::NothingBuyable &&
            runs(inkOf(inkVial, {vialHerbs})).Cause == CraftCause::NothingBuyable &&
            !inkOf(inkHeld, {herbs(0, 40)}).Reagents[0].Takes && !inkOf(inkListed, {herbs(0, 40)}).Reagents[0].Takes,
        std::string("no herb: ") + CraftCauseWord(runs(inkOf(ink, {herbs(0, 0)})).Cause));
    CraftLine dearHerbs = herbs(0, 60);
    dearHerbs.Reagents[0].HouseCopper = 50;
    dearHerbs.SpendCopper = 300;
    CraftLine cheapHerbs = herbs(0, 20);
    cheapHerbs.SpendCopper = 300;
    CraftTown const mostCasts = runs(inkOf(ink, {herbs(5, 0), herbs(0, 60)}));
    CraftTown const goldBound = runs(inkOf(ink, {dearHerbs, cheapHerbs}));
    CraftTown const heldFirst = runs(inkOf(ink, {herbs(0, 60), herbs(30, 0)}));
    Add(checks,
        "town (ED5d): of two herbs the one with the most casts the gold allows is milled, at equal casts the cheaper: "
        "60 listed before 5 held, 20 cheap before 60 dear, 30 held before 60 listed",
        mostCasts.Casts == 18 && goldBound.Casts == 12 && heldFirst.Casts == 18 && !heldFirst.BuyCopper,
        inkText(mostCasts) + "; " + inkText(goldBound) + "; " + inkText(heldFirst));
    // The visit and the claim. The house has no pigment, so a line for it would cut the run's casts to none
    CraftReagent const milled = herbs(0, 40).Reagents[0];
    Add(checks,
        "town (ED5d): the run claims 30 herbs and 36 pigments, the herbs until the mill, and buys herbs alone; 20 "
        "herbs "
        "held leave 12 casts",
        RunKeeps(18, HERB, 2, milled, false) == 30 && RunKeeps(18, PIGMENT, 2, milled, false) == 36 &&
            RunKeeps(18, HERB, 2, milled, true) == 0 && RunKeeps(18, PIGMENT, 2, milled, true) == 36 &&
            RunBuys(18, HERB, 2, milled, false) == 30 && RunBuys(18, PIGMENT, 2, milled, false) == 0 &&
            RunBuys(18, PIGMENT, 2, {}, false) == 36 && MillGives(milled, 20) / 2 == 12 && MillGives(milled, 4) == 0,
        std::to_string(RunKeeps(18, HERB, 2, milled, false)) + " herbs kept, " +
            std::to_string(RunBuys(18, PIGMENT, 2, milled, false)) + " pigments bought, " +
            std::to_string(MillGives(milled, 20)) + " pigments of 20 herbs");

    // ED5a: the parts stay claimed from the sale for the path's next craft: by the planned run, and after it while that
    // craft is still the next (a trip without a run, a further part run refused); its own run claims them itself
    CraftPart const made = KeptPart({}, chosen, true);
    CraftLine other = ring;
    other.Recipe = 26925;
    auto const claims = [](CraftPart const& part)
    { return part.For == RING && part.Item == WIRE && part.Units == 2 * RING_CASTS; };
    Add(checks, "town (ED5a): a part is claimed for the next craft until that craft runs or is no longer the next",
        claims(made) && claims(KeptPart(made, ring, false)) && claims(KeptPart(made, chosen, false)) &&
            !KeptPart(made, ring, true).Item && !KeptPart(made, other, false).Item && !KeptPart(made, {}, false).Item &&
            !KeptPart({}, chosen, false).Item,
        std::to_string(made.Units) + " units of " + std::to_string(made.Item) + " for " + std::to_string(made.For));

    // The refusal's cause. Control: the full run has none and makes the lag's 40 casts; a station craft without a town
    // makes what its bags hold
    ErrandSnapshot unknown = buys;
    unknown.Craft.Line.Known = false;
    ErrandSnapshot poor = bare;
    poor.Craft.Line.Reagents[0].HouseUnits = TOWN_HOUSE_CASTS;
    poor.Craft.Line.SpendCopper = enchanter.Reagents[0].HouseCopper - 1;
    ErrandSnapshot remote = buys;
    for (ServiceStop& stop : remote.Stops)
        stop.Services &= ~SERVICE_MAILBOX;
    ErrandSnapshot smithRemote = smithBuys;
    smithRemote.Stops = remote.Stops;
    CraftTown const full = CraftTownOf(buys);
    std::string words;
    for (ErrandSnapshot const* bot : {&unknown, &bare, &poor, &remote})
        words += std::string(words.empty() ? "" : ", ") + CraftCauseWord(CraftTownOf(*bot).Cause);
    bool const causes =
        CraftTownOf(unknown).Cause == CraftCause::NoRecipe && CraftTownOf(bare).Cause == CraftCause::NothingBuyable &&
        CraftTownOf(poor).Cause == CraftCause::NoGold && CraftTownOf(remote).Cause == CraftCause::NoTown;
    Add(checks,
        "town: a refused run names its cause: no_recipe, nothing_buyable, no_gold, no_town (control: the full "
        "run has none and 40 casts; an anvil craft without a town makes its 2 held casts)",
        causes && full.Cause == CraftCause::None && full.Casts == TOWN_POINTS_LARGE &&
            CraftTownOf(smithRemote).Casts == TOWN_HELD_CASTS,
        words + "; full " + CraftCauseWord(full.Cause) + " " + std::to_string(full.Casts) + " casts; anvil, no town " +
            std::to_string(CraftTownOf(smithRemote).Casts) + " casts");

    // Units in the bank: the withdrawal before the craft. Control: the same units in the bags plan no withdrawal
    ErrandSnapshot const banked = TownAfter(tailor, TOWN_POINTS_LARGE);
    TripPlan const bankTrip = Plan(banked, Request(banked), TripProviders());
    ErrandSnapshot carried = banked;
    carried.Craft.Line.Reagents[0].Bags += carried.Craft.Line.Reagents[0].Bank;
    carried.Craft.Line.Reagents[0].Bank = 0;
    TripPlan const carriedTrip = Plan(carried, Request(carried), TripProviders());
    std::size_t const craftStep = StepOfKind(bankTrip, ErrandKind::Craft);
    Add(checks,
        "town: units in the bank are withdrawn before the craft (control: the same units in the bags plan no "
        "withdrawal)",
        craftStep != none && StepOfKind(bankTrip, ErrandKind::BankWithdraw) < craftStep &&
            StepOfKind(carriedTrip, ErrandKind::BankWithdraw) == none && PlanHasKind(carriedTrip, ErrandKind::Craft),
        "order:" + TownSteps(bankTrip) + "; in the bags:" + TownSteps(carriedTrip));

    // The worth: the points the supply makes, a minute of play each, at most the lag; the house's units and the gold
    // bound it (2 held casts + 10 listed; 2 held + 5 bought)
    ErrandSnapshot few = buys;
    few.Craft.Line.Reagents[0].HouseUnits = 10;
    ErrandSnapshot tight = buys;
    tight.Craft.Line.SpendCopper = 5 * enchanter.Reagents[0].HouseCopper;
    float const point = TOWN_POINT_MINUTES * buys.Rates.EarnCopperPerMinute;
    auto const alike = [](float a, float b) { return std::abs(a - b) < 0.5f; };
    Add(checks,
        "town: the craft's worth is the points it can make at a minute of play each: the lag's 40, 12 for 10 "
        "listed units, 7 for the gold of 5",
        alike(full.WorthCopper, 40.0f * point) && alike(CraftTownOf(few).WorthCopper, 12.0f * point) &&
            alike(CraftTownOf(tight).WorthCopper, 7.0f * point),
        std::to_string(static_cast<long long>(full.WorthCopper)) + " / " +
            std::to_string(static_cast<long long>(CraftTownOf(few).WorthCopper)) + " / " +
            std::to_string(static_cast<long long>(CraftTownOf(tight).WorthCopper)) + " c");

    // The post: a craft at the town's stop posts what it made after it. Control: one at the anvil's stop does not
    auto const posts = [](TripPlan const& plan)
    {
        return std::any_of(plan.Stops.begin(), plan.Stops.end(),
                           [](TripStop const& stop) { return PostsAfterCraft(stop); });
    };
    Add(checks,
        "town: a craft at a stop with an auctioneer posts what it made after it (control: one at the anvil does "
        "not)",
        posts(town) && !posts(smithTrip), "order:" + TownSteps(town) + "; anvil:" + TownSteps(smithTrip));

    // The run's fallback (PLAN 4 point 2's last sentence): at the small lag the run does not pay its walk, and the
    // casts the bags allow still join a stop the trip makes anyway, as without the line: a tailor's at a vendor on the
    // route, a cook's by its own fire. Control: holding no reagents, the route's stop gets no craft and the run is
    // refused; at the large lag the trip plans one craft, the run's, at the town
    ErrandPlace const roadside = At(50.0f, 0.0f);
    auto const onRoute = [&roadside](ErrandSnapshot bot)
    {
        bot.Stops.push_back({TOWN_ROUTE_VENDOR, roadside, SERVICE_VENDOR});
        return Plan(bot, Request(bot, {{roadside, SERVICE_VENDOR, TOWN_ROUTE_VENDOR, 0, false, 0.0f, {}}}),
                    TripProviders());
    };
    auto const crafts = [](TripPlan const& plan)
    {
        std::size_t count = 0;
        for (TripStop const& stop : plan.Stops)
            count += std::count_if(stop.Errands.begin(), stop.Errands.end(),
                                   [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::Craft; });
        return count;
    };
    auto const craftAtRoute = [&crafts](TripPlan const& plan)
    {
        return crafts(plan) == 1 && plan.Stops.size() == 1 && plan.Stops[0].Id == TOWN_ROUTE_VENDOR &&
               std::none_of(plan.Refused.begin(), plan.Refused.end(),
                            [](Refusal const& refusal) { return refusal.Offer.Kind == ErrandKind::Craft; });
    };
    auto const runRefused = [](TripPlan const& plan)
    {
        return std::any_of(plan.Refused.begin(), plan.Refused.end(),
                           [](Refusal const& refusal) { return refusal.Offer.Kind == ErrandKind::Craft; });
    };
    ErrandSnapshot const tailorSmall = TownAfter(tailor, TOWN_POINTS_SMALL);
    ErrandSnapshot cookSmall = tailorSmall;
    cookSmall.Craft.Focus = CRAFT_FOCUS;
    cookSmall.Craft.Carried = true;
    cookSmall.Craft.Line.Focus = CRAFT_FOCUS;
    cookSmall.Craft.Line.Carried = true;
    auto const empty = [](ErrandSnapshot bot)
    {
        bot.Craft.Spell = 0;
        for (CraftReagent& reagent : bot.Craft.Line.Reagents)
            reagent.Bags = 0;
        return bot;
    };
    TripPlan const tailorRoute = onRoute(tailorSmall);
    TripPlan const cookRoute = onRoute(cookSmall);
    TripPlan const tailorEmpty = onRoute(empty(tailorSmall));
    TripPlan const cookEmpty = onRoute(empty(cookSmall));
    TripPlan const tailorLarge = onRoute(TownAfter(tailor, TOWN_POINTS_LARGE));
    bool const townCraft =
        crafts(tailorLarge) == 1 && TripOpened(tailorLarge) &&
        std::none_of(tailorLarge.Stops.begin(), tailorLarge.Stops.end(),
                     [](TripStop const& stop)
                     {
                         return stop.Id == TOWN_ROUTE_VENDOR &&
                                std::any_of(stop.Errands.begin(), stop.Errands.end(),
                                            [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::Craft; });
                     });
    Add(checks,
        "town: a run that does not pay leaves the held casts to join a stop the trip makes anyway: a tailor's at a "
        "route vendor, a cook's by its own fire (control: no reagents held, no craft and the run refused; a large "
        "lag plans one craft, at the town)",
        craftAtRoute(tailorRoute) && craftAtRoute(cookRoute) && crafts(tailorEmpty) == 0 && runRefused(tailorEmpty) &&
            crafts(cookEmpty) == 0 && runRefused(cookEmpty) && townCraft,
        "tailor: " + Describe(tailorRoute) + "; cook: " + Describe(cookRoute) +
            "; tailor, none held: " + Describe(tailorEmpty) + "; cook, none held: " + Describe(cookEmpty) +
            "; tailor, lag 40:" + TownSteps(tailorLarge));

    // Economy EC60: while the bot's own fire cools, the run is not planned and the cause says so; no station stop takes
    // its place. Control: the ready fire plans the run
    ErrandSnapshot cookLarge = TownAfter(tailor, TOWN_POINTS_LARGE);
    cookLarge.Craft.Spell = 0;
    cookLarge.Craft.Line.Focus = CRAFT_FOCUS;
    cookLarge.Craft.Line.Carried = true;
    ErrandSnapshot cooling = cookLarge;
    cooling.Craft.Line.Cooling = true;
    CraftTown const cooled = CraftTownOf(cooling);
    TripPlan const coolingTrip = Plan(cooling, Request(cooling), TripProviders());
    Add(checks, "town: a cook whose fire cools plans no run and names fire_cooling (control: the ready fire plans it)",
        cooled.Cause == CraftCause::FireCooling && !cooled.Casts && !PlanHasKind(coolingTrip, ErrandKind::Craft) &&
            CraftTownOf(cookLarge).Casts > 0,
        std::string("cooling: ") + CraftCauseWord(cooled.Cause) + ", " + std::to_string(cooled.Casts) +
            " casts; ready: " + std::to_string(CraftTownOf(cookLarge).Casts) + " casts");

    // A bot the bank rule does not govern takes nothing at the town: a craft without a station plans no run and names
    // no cause (no_town would be false with the town in reach); its queued craft stays as without the line. Control:
    // the governed bot plans the run
    ErrandSnapshot ungoverned = TownAfter(tailor, TOWN_POINTS_LARGE);
    ungoverned.Governed = false;
    CraftTown const loose = CraftTownOf(ungoverned);
    std::vector<ErrandOffer> const looseOffers = CollectOffers(ungoverned, TripProviders());
    bool const queuedOnly =
        std::count_if(looseOffers.begin(), looseOffers.end(), [](ErrandOffer const& offer)
                      { return offer.Kind == ErrandKind::Craft && !offer.Held && !offer.Service; }) == 1 &&
        std::none_of(looseOffers.begin(), looseOffers.end(), [](ErrandOffer const& offer) { return offer.Supply; });
    CraftTown const governedRun = CraftTownOf(TownAfter(tailor, TOWN_POINTS_LARGE));
    Add(checks,
        "town: a bot the bank rule does not govern plans no run for a craft without a station and names no cause "
        "(control: the governed bot plans it)",
        loose.Cause == CraftCause::None && !loose.Casts && queuedOnly && governedRun.Casts > 0,
        std::string("ungoverned: cause ") + CraftCauseWord(loose.Cause) + ", " + std::to_string(loose.Casts) +
            " casts; governed: " + std::to_string(governedRun.Casts) + " casts");

    // EC45: the path's next recipe is unknown and the trip's profession learn teaches it, at a trainer past the town:
    // the run counts it known and crafts after the trainer's stop. Controls: no learn on the trip, or a learn of
    // another spell, names no_recipe and plans no craft; with no trainer in reach the craft stays off the trip
    ErrandSnapshot taught = TownAfter(tailor, TOWN_POINTS_LARGE);
    taught.Craft.Spell = 0;
    taught.Craft.Line.Known = false;
    taught.Craft.Line.TaughtBy = tailor.Recipe;
    taught.Profession = {tailor.Recipe, true};
    ErrandSnapshot unreached = taught;
    taught.Stops.push_back({PROFESSION_TRAINER, At(450.0f, 0.0f), SERVICE_PROFESSION_TRAINER});
    ErrandSnapshot noLearn = taught;
    noLearn.Profession = {};
    ErrandSnapshot otherLearn = taught;
    otherLearn.Profession = {tailor.Recipe + 1, true};
    TripPlan const taughtTrip = Plan(taught, Request(taught), TripProviders());
    TripPlan const noLearnTrip = Plan(noLearn, Request(noLearn), TripProviders());
    TripPlan const otherTrip = Plan(otherLearn, Request(otherLearn), TripProviders());
    TripPlan const unreachedTrip = Plan(unreached, Request(unreached), TripProviders());
    std::size_t const learnAt = StepOfKind(taughtTrip, ErrandKind::Profession);
    std::size_t const craftAt = StepOfKind(taughtTrip, ErrandKind::Craft);
    Add(checks,
        "town: a recipe the trip's trainer teaches counts as known: the run crafts after the trainer's stop "
        "(controls: no learn or another spell's names no_recipe and plans no craft; no trainer in reach, no craft)",
        CraftTownOf(taught).Casts > 0 && learnAt != none && craftAt != none && learnAt < craftAt &&
            CraftAfterItsSupply(taughtTrip) && CraftTownOf(noLearn).Cause == CraftCause::NoRecipe &&
            !PlanHasKind(noLearnTrip, ErrandKind::Craft) && CraftTownOf(otherLearn).Cause == CraftCause::NoRecipe &&
            !PlanHasKind(otherTrip, ErrandKind::Craft) && !PlanHasKind(unreachedTrip, ErrandKind::Craft),
        "taught:" + TownSteps(taughtTrip) + "; no learn: " + CraftCauseWord(CraftTownOf(noLearn).Cause) +
            TownSteps(noLearnTrip) + "; other learn:" + TownSteps(otherTrip) +
            "; no trainer:" + TownSteps(unreachedTrip));

    // ED11a: a smith whose craft gives 2 points a cast, reference 100, bars for more than 25 casts at the house: the
    // run makes no cast past the skill cap, the bot's own or that of the rank the trip learns first
    constexpr uint32_t RANK = 2020;
    constexpr uint32_t REFERENCE = 100;
    auto const smithAt = [](uint32_t skill, uint32_t max, uint32_t rankCap)
    {
        ErrandSnapshot bot = TownAfter(TownCrafters()[1], SessionRules::Lag(REFERENCE, skill));
        bot.Craft.Spell = 0;
        CraftLine& line = bot.Craft.Line;
        line.Skill = skill;
        LimitToCap(line, max, rankCap ? TripRank{RANK, rankCap} : TripRank{});
        line.PointsPerCast = SessionRules::CraftPoints(skill, line.Cap, 90, 130, 1, 2);
        if (rankCap)
            bot.Profession = {RANK, true};
        return bot;
    };
    auto const withTrainer = [](ErrandSnapshot bot)
    {
        bot.Stops.push_back({PROFESSION_TRAINER, At(450.0f, 0.0f), SERVICE_PROFESSION_TRAINER});
        return bot;
    };
    auto const ranksFirst = [](TripPlan const& plan)
    {
        std::size_t const rank = StepOfKind(plan, ErrandKind::Profession);
        std::size_t const craft = StepOfKind(plan, ErrandKind::Craft);
        return rank != none && craft != none && rank < craft;
    };
    ErrandSnapshot const ownCap = smithAt(50, 75, 0);
    ErrandSnapshot const ranked = withTrainer(smithAt(50, 75, 150));
    ErrandSnapshot const capped = withTrainer(smithAt(75, 75, 150));
    ErrandSnapshot const farRank = smithAt(75, 75, 150);
    CraftTown const plainRun = CraftTownOf(ownCap);
    Add(checks, "town (ED11a): a smith at 50 of 75 makes the 13 casts that give a point, not the lag's 25",
        plainRun.Casts == 13 && plainRun.Points == 25.0f && !ownCap.Craft.Line.RankBy,
        std::to_string(plainRun.Casts) + " casts, " + std::to_string(plainRun.Points) + " points");
    TripPlan const rankedTrip = Plan(ranked, Request(ranked), TripProviders());
    Add(checks, "town (ED11a): with the next rank on the trip it makes 25, after the trainer",
        CraftTownOf(ranked).Casts == 25 && ranksFirst(rankedTrip),
        std::to_string(CraftTownOf(ranked).Casts) + " casts;" + TownSteps(rankedTrip));
    TripPlan const cappedTrip = Plan(capped, Request(capped), TripProviders());
    TripPlan const farTrip = Plan(farRank, Request(farRank), TripProviders());
    Add(checks,
        "town (ED11a): at 75 of 75 the trip's rank opens the run, after the trainer (controls: no trainer in reach, no "
        "craft; no rank, no_recipe with its lag)",
        CraftTownOf(capped).Casts == 13 && ranksFirst(cappedTrip) && !PlanHasKind(farTrip, ErrandKind::Craft) &&
            CraftTownOf(smithAt(75, 75, 0)).Cause == CraftCause::NoRecipe &&
            smithAt(75, 75, 0).Craft.Line.LagPoints == 25,
        std::to_string(CraftTownOf(capped).Casts) + " casts, " + CraftCauseWord(CraftTownOf(capped).Cause) + ";" +
            TownSteps(cappedTrip) + "; no trainer:" + TownSteps(farTrip));
}

// ---- The record of failed attempts at the trip start (NR9; NR8: stops planned where a trip had just died) ----

constexpr uint32_t RECORD_NOW_MS = 1000000;
constexpr uint32_t RECORD_BASE_MS = 10 * 60 * 1000;

inline std::string DescribeRefused(std::vector<Refusal> const& refused)
{
    std::string text = "record refused:";
    for (Refusal const& refusal : refused)
        text += std::string(" ") + ErrandKindName(refusal.Offer.Kind) + "/" + refusal.Reason;
    return text;
}

inline bool PlanStopsAt(TripPlan const& plan, ErrandPlace const& place)
{
    for (TripStop const& stop : plan.Stops)
        if (Yards(stop.Place, place) <= STOP_JOIN_YARDS)
            return true;
    return false;
}

// I1: a place a live trip_deaths entry refuses is never a planned stop, the next stop that serves is; what only the
// refused place took is refused with its own word, and the place is planned again once the entry has expired
inline void RecordRefusedStops(std::vector<Check>& checks)
{
    ErrandPlace const deaths = At(300.0f, 0.0f);
    FailedAttempts::Record record;
    FailedAttempts::Failure death;
    death.goal = {deaths.MapId, deaths.X, deaths.Y, deaths.Z};
    bool const noted =
        FailedAttempts::NoteFailure(record, "trip_deaths", death, RECORD_NOW_MS, RECORD_BASE_MS).has_value();
    auto const refusedAt = [&record](uint32_t nowMs)
    {
        return [&record, nowMs](ErrandPlace const& place)
        {
            return !FailedAttempts::IsPlaceRefused(record, SightPoint{place.MapId, place.X, place.Y, place.Z}, nowMs)
                        .empty();
        };
    };
    auto const filtered = [&refusedAt](ErrandSnapshot const& bot, uint32_t nowMs, std::vector<Refusal>& refused)
    {
        std::vector<ServiceStop> stops = bot.Stops;
        std::vector<ErrandOffer> offers = CollectOffers(bot, TripProviders());
        refused = KeepUnrefusedErrands(stops, offers, refusedAt(nowMs));
        return PlanTrip(Request(bot), stops, offers);
    };

    // Seen mail worth both detours: the nearer mailbox wins unless the record refuses it
    ErrandSnapshot two = GovernedBot(10, 0);
    two.MailWaiting = 1;
    two.MailSeenCopper = 5000;
    WithServices(two, {}, {{MAILBOX_ID, deaths, SERVICE_MAILBOX}, {MAILBOX_ID + 1, At(450.0f, 0.0f), SERVICE_MAILBOX}});
    TripPlan const unfiltered = Plan(two, Request(two), TripProviders());
    std::vector<Refusal> refused;
    TripPlan const next = filtered(two, RECORD_NOW_MS, refused);
    bool const premise =
        noted && two.Stops.size() == 2 && unfiltered.Stops.size() == 1 && unfiltered.Stops[0].Id == MAILBOX_ID;
    bool const moved = next.Stops.size() == 1 && next.Stops[0].Id == MAILBOX_ID + 1 &&
                       HasErrand(next.Stops[0], ErrandKind::Mail) && refused.empty() && !PlanStopsAt(next, deaths);
    Add(checks, "record: a mailbox a live trip_deaths entry refuses is no stop, the next mailbox is (I1)",
        premise && moved, Describe(unfiltered) + " | " + Describe(next) + " " + DescribeRefused(refused));

    // The only mailbox refused, and a turn-in placed at that place: both are left out, the mail with place_refused (not
    // no_stop), the turn-in without a row
    ErrandSnapshot one = two;
    WithServices(one, {}, {{MAILBOX_ID, deaths, SERVICE_MAILBOX}});
    one.Completed = {{FAR_QUEST, ENDER, false, At(300.0f, 5.0f)}};
    TripPlan const none = filtered(one, RECORD_NOW_MS, refused);
    bool const words = refused.size() == 1 && std::string(refused[0].Reason) == PLACE_REFUSED &&
                       refused[0].Offer.Kind == ErrandKind::Mail;
    bool noStop = false;
    for (Refusal const& refusal : none.Refused)
        noStop = noStop || std::string(refusal.Reason) == "no_stop";
    Add(checks, "record: the only mailbox at a refused place is refused place_refused, a turn-in there silently (I1)",
        words && none.Stops.empty() && !noStop, Describe(none) + " " + DescribeRefused(refused));

    // Past the entry's live time the place is planned again
    uint32_t const later = RECORD_NOW_MS + 100 * RECORD_BASE_MS;
    TripPlan const again = filtered(two, later, refused);
    Add(checks, "record: an expired entry refuses nothing, the nearer mailbox is planned again",
        refused.empty() && again.Stops.size() == 1 && again.Stops[0].Id == MAILBOX_ID,
        Describe(again) + " " + DescribeRefused(refused));
}

// A stop's vendor part passed without a sale writes the word of what stopped it (NR9): not found (near the stop or by
// its spawn) and found but gone or dead are two causes with two words; a serving vendor writes none
inline void VendorPassedWords(std::vector<Check>& checks)
{
    char const* const missing = VendorPassedWord(false, false);
    char const* const gone = VendorPassedWord(true, false);
    bool const words = missing && gone && std::string(missing) == "no_vendor" && std::string(gone) == "vendor_gone" &&
                       !VendorPassedWord(true, true);
    Add(checks, "vendor: a stop whose vendor is not found writes no_vendor, one gone or dead vendor_gone", words,
        std::string(missing ? missing : "-") + " / " + (gone ? gone : "-"));
}

// Questing-2's round 3 (QS5): a level 3 rogue in Northshire Valley with training due, 2 sellable and 11 free slots,
// food below its target and 10 unopened mails (worth 107 then, the cap of half a usual trip; MailWorth's cap of half a
// visit since NQ8). The valley has its class trainer and vendors, Goldshire's inn a vendor with the class trainer
// beside it, the First Aid trainer and a mailbox. Places are the world's spawns
constexpr uint32_t VALLEY_TRAINER = 915;
constexpr uint32_t VALLEY_VENDOR = 152;
constexpr uint32_t GOLDSHIRE_INN = 295;
constexpr uint32_t GOLDSHIRE_TRAINER = 917;
constexpr uint32_t FIRST_AID_TRAINER = 2329;
constexpr uint32_t GOLDSHIRE_MAILBOX = 142075;
constexpr uint32_t ROGUE_SPELL = 1784;
constexpr uint32_t FIRST_AID_SPELL = 3273;

inline ErrandPlace RoundThreeStart() { return At(-8949.1f, -132.2f); }
inline ErrandPlace RoundThreeWork() { return At(-9044.6f, -46.0f); }  // the route's next stop at 04:42:47
inline ErrandPlace ValleyWork() { return At(-8950.0f, -150.0f); }     // reading 1's first route stop (QS5)

inline ErrandSnapshot RoundThreeBot(bool profession)
{
    ErrandSnapshot bot = Bot(11, 2);
    bot.Level = 3;
    bot.Rates = CurrentRates(SlotMeasure{}, CaseBand(bot.Level));
    bot.BagHorizonHours = DEFAULT_SLOT_BANDS[LevelBand(bot.Level)].BagHorizonHours;
    bot.Training = {1, 1, true, ROGUE_SPELL};
    if (profession)
        bot.Profession = {FIRST_AID_SPELL, true};
    bot.Governed = true;
    bot.MailWaiting = 10;
    Planner::StockMask const food = Planner::StockBit(Planner::UpkeepStock::Food);
    bot.OtherStock = food;
    uint32_t const sells = SERVICE_VENDOR | StockServices(food);
    bot.Stops = {{VALLEY_VENDOR, At(-8901.6f, -112.7f), sells},
                 {78, At(-8909.5f, -104.2f), SERVICE_VENDOR | SERVICE_REPAIR},
                 {VALLEY_TRAINER, At(-8863.5f, -210.9f), SERVICE_TRAINER},
                 {GOLDSHIRE_INN, At(-9462.7f, 16.2f), sells | SERVICE_INNKEEPER | SERVICE_TRAINER, GOLDSHIRE_TRAINER},
                 {151, At(-9465.3f, 9.6f), sells},
                 {GOLDSHIRE_TRAINER, At(-9465.8f, 12.6f), SERVICE_TRAINER},
                 {FIRST_AID_TRAINER, At(-9456.8f, 29.4f), SERVICE_PROFESSION_TRAINER},
                 {2046, At(-9462.3f, 87.8f), SERVICE_VENDOR | SERVICE_REPAIR}};
    // As the live start adds it (AddBankMail): the mailbox's service joins the stops beside it
    MergeServiceStops(bot.Stops, {{0, At(-9456.0f, 45.8f), SERVICE_MAILBOX}});
    return bot;
}

// work: the bot's route stop the trip goes back to; none prices one-way (the price before QS5)
inline TripPlan RoundThreePlan(bool mail, bool profession, std::optional<ErrandPlace> work = RoundThreeWork())
{
    ErrandSnapshot const bot = RoundThreeBot(profession);
    TripRequest request = Request(bot);
    request.Start = RoundThreeStart();
    if (work)
    {
        request.HasWork = true;
        request.Work = *work;
    }
    std::vector<ErrandOffer> offers = CollectOffers(bot, TripProviders());
    for (auto offer = offers.begin(); offer != offers.end();)
    {
        if (offer->Kind != ErrandKind::Mail)
        {
            ++offer;
            continue;
        }
        if (!mail)
        {
            offer = offers.erase(offer);
            continue;
        }
        ++offer;
    }
    return PlanTrip(request, bot.Stops, offers);
}

inline bool OnlyStopAt(TripPlan const& plan, uint32_t id)
{
    return plan.Stops.size() == 1 && plan.Stops[0].Id == id && HasErrand(plan.Stops[0], ErrandKind::Train);
}

inline bool HasStopAt(TripPlan const& plan, uint32_t id)
{
    return std::any_of(plan.Stops.begin(), plan.Stops.end(), [id](TripStop const& stop) { return stop.Id == id; });
}

// QS5: round 3's errand trip. Reading 2 (one-way price): the sale and food joining Goldshire inn's vendor stop pull
// the training there by about 5 c, the mail tips nothing. Priced there and back to the route's next stop, the 0.9 min
// more walk to the inn costs its way back too, and the valley's trainer wins (by about 10 c at 30 c a minute); a due
// First Aid is a need of its own and still opens Goldshire's First Aid stop, the training goes along to the inn
inline void RoundThree(std::vector<Check>& checks)
{
    TripPlan const oneWay = RoundThreePlan(true, false, std::nullopt);
    Add(checks, "round 3 priced one-way (before QS5): the inn's vendor stop takes the training",
        HasStopAt(oneWay, GOLDSHIRE_INN) && !HasStopAt(oneWay, VALLEY_TRAINER), Describe(oneWay));

    TripPlan const plan = RoundThreePlan(true, false);
    Add(checks, "round 3: training due and mail in Goldshire: the bot trains at the valley's trainer",
        OnlyStopAt(plan, VALLEY_TRAINER), Describe(plan));
    TripPlan const valley = RoundThreePlan(true, false, ValleyWork());
    Add(checks, "round 3 with the work at the valley's quest stop: the bot trains at the valley's trainer",
        OnlyStopAt(valley, VALLEY_TRAINER), Describe(valley));
    TripPlan const noMail = RoundThreePlan(false, false);
    Add(checks, "round 3 without the mail: the bot trains at the valley's trainer", OnlyStopAt(noMail, VALLEY_TRAINER),
        Describe(noMail));

    TripPlan const firstAid = RoundThreePlan(true, true);
    bool const aidTrip = HasStopAt(firstAid, FIRST_AID_TRAINER) &&
                         std::any_of(firstAid.Stops.begin(), firstAid.Stops.end(),
                                     [](TripStop const& stop) { return HasErrand(stop, ErrandKind::Profession); });
    Add(checks, "round 3 with First Aid due: the due need opens Goldshire's First Aid stop", aidTrip,
        Describe(firstAid));
}

// No cap holds a trip's detours (PW13): three flight nodes beyond the destination take three detours and a fourth
// that pays is taken too, a far one worth less than its detour is refused by its own cost; a tool shop and an
// auction beside them, a deposit that pays beside them, are taken; a mount waiting for its rank is refused by the
// rank gate
inline void DetourNoCap(std::vector<Check>& checks)
{
    constexpr uint32_t FIRST_FAR = 311;
    constexpr uint32_t SECOND_FAR = 312;
    constexpr uint32_t THIRD_FAR = 313;
    constexpr uint32_t FOURTH_FAR = 314;
    TripStop destination;
    destination.Place = At(600.0f, 0.0f);
    destination.Services = SERVICE_QUEST_ENDER;
    ErrandSnapshot bot = Bot(10, 0);
    bot.FlightNodes = {{FIRST_FAR, ENDER, At(900.0f, 0.0f), 5000.0f},
                       {SECOND_FAR, ENDER, At(900.0f, -300.0f), 5000.0f},
                       {THIRD_FAR, ENDER, At(900.0f, 300.0f), 5000.0f},
                       {FOURTH_FAR, ENDER, At(300.0f, 500.0f), 5000.0f}};
    TripPlan const four = Plan(bot, Request(bot, {destination}));
    Add(checks, "no cap: a fourth flight node worth above its detour, with three detours taken, is taken too",
        DetourStops(four) == 4 && four.Refused.empty(), Describe(four));

    ErrandSnapshot cheap = bot;
    cheap.FlightNodes[3].WorthCopper = 50.0f;
    TripPlan const cheapPlan = Plan(cheap, Request(cheap, {destination}));
    Add(checks, "no cap: a fourth flight node worth below its detour, with three detours taken, is detour_not_worth",
        cheapPlan.Refused.size() == 1 && std::string(cheapPlan.Refused[0].Reason) == "detour_not_worth" &&
            DetourStops(cheapPlan) == 3,
        Describe(cheapPlan));

    // PW13: the sheet's stub row: a tool shop worth 3,001 refused beside an auction detour worth 6,664, three
    // detours taken. Both are taken
    Planner::StockMask const tool = Planner::StockBit(Planner::UpkeepStock::Tool);
    ErrandSnapshot miner = bot;
    miner.FlightNodes.pop_back();
    miner.Governed = true;
    miner.DueStock = tool;
    miner.AuctionStockWorth = 6664;
    WithServices(miner,
                 {{PLAIN_VENDOR, At(300.0f, 0.0f), VendorServices(miner, PLAIN_VENDOR, false, 0)},
                  {ROAD_VENDOR, At(1000.0f, 400.0f), VendorServices(miner, ROAD_VENDOR, false, tool)}},
                 {{AUCTIONEER_ID, At(1000.0f, -400.0f), SERVICE_AUCTIONEER}});
    TripPlan const toolPlan = Plan(miner, Request(miner, {destination}), TripProviders());
    bool const toolShop = std::any_of(toolPlan.Stops.begin(), toolPlan.Stops.end(), [](TripStop const& stop)
                                      { return !stop.OnRoute && HasErrand(stop, ErrandKind::Shop); });
    bool const auction = std::any_of(toolPlan.Stops.begin(), toolPlan.Stops.end(), [](TripStop const& stop)
                                     { return !stop.OnRoute && HasErrand(stop, ErrandKind::Auction); });
    Add(checks, "no cap: a tool shop beside an auction detour and three other detours: both are taken",
        toolShop && auction && DetourStops(toolPlan) == 5 && toolPlan.Refused.empty(), Describe(toolPlan));

    // A deposit that pays beside three detours: taken
    ErrandSnapshot banked = GovernedBot(0, 0);
    banked.BankDepositSlots = 12;
    banked.FlightNodes.assign(bot.FlightNodes.begin(), bot.FlightNodes.begin() + 3);
    WithServices(banked, {}, {{BANKER_ID, At(1000.0f, 100.0f), SERVICE_BANKER}});
    TripPlan const depositPlan = Plan(banked, Request(banked, {destination}), TripProviders());
    Add(checks, "no cap: a deposit that pays beside three detours is taken",
        PlanHasKind(depositPlan, ErrandKind::BankDeposit) && DetourStops(depositPlan) >= 4 &&
            depositPlan.Refused.empty(),
        Describe(depositPlan));

    // A mount no trainer on the trip makes buyable is worth more than its detour with every slot free: refused by the
    // rank gate, not taken
    ErrandOffer rank;
    rank.Kind = ErrandKind::Ride;
    rank.Service = SERVICE_RIDING_TRAINER;
    rank.WorthCopper = 5000.0f;
    ErrandOffer mount = rank;
    mount.Service = SERVICE_MOUNT_VENDOR;
    TripPlan const gated =
        PlanTrip(Request(bot), {{MOUNT_VENDOR, At(300.0f, 0.0f), SERVICE_MOUNT_VENDOR}}, {rank, mount});
    bool const gate = gated.Stops.empty() && gated.Refused.size() == 2 &&
                      std::string(gated.Refused[1].Reason) == "detour_not_worth" &&
                      gated.Refused[1].Offer.WorthCopper > gated.Refused[1].CostCopper;
    Add(checks, "no cap: a paying mount waiting for its rank is refused by the rank gate", gate, Describe(gated));
}

// QS5: the price of a detour there and back to the bot's work (CostMinutes). A stop on the way costs about no walk,
// one behind the start up to twice its walk; between stops, without work and with work on another map the walk counts
// once. The walk limit keeps the walk there
inline void RoundTripPrice(std::vector<Check>& checks)
{
    ErrandSnapshot const bot = Bot(10, 0);
    TripRequest request = Request(bot);
    float const yards = 600.0f;
    float const walk = WalkMinutes(yards, request.YardsPerSecond);
    ErrandPlace const stop = At(yards, 0.0f);
    float const none = CostMinutes(request, {}, stop, 0, walk);
    request.HasWork = true;
    request.Work = At(2.0f * yards, 0.0f);
    float const onTheWay = CostMinutes(request, {}, stop, 0, walk);
    request.Work = At(-yards, 0.0f);
    float const behind = CostMinutes(request, {}, stop, 0, walk);
    TripStop later;
    later.Place = At(0.0f, 2.0f * yards);
    float const between = CostMinutes(request, {later}, stop, 0, walk);
    request.Work.MapId = MAP + 1;
    float const otherMap = CostMinutes(request, {}, stop, 0, walk);
    bool const priced = std::fabs(none - walk) < 0.01f && onTheWay < 0.01f && std::fabs(behind - 2.0f * walk) < 0.01f &&
                        std::fabs(between - walk) < 0.01f && std::fabs(otherMap - walk) < 0.01f;
    Add(checks,
        "round trip: a stop on the way to the work costs no walk, one behind the start twice its walk; between stops, "
        "without work or with work on another map its walk",
        priced,
        "walk " + std::to_string(walk) + ": none " + std::to_string(none) + ", on the way " + std::to_string(onTheWay) +
            ", behind " + std::to_string(behind) + ", between " + std::to_string(between) + ", other map " +
            std::to_string(otherMap));

    // A due need is worth a trip of its own still: a trainer at 9.5 min with the work as far behind the start
    ErrandSnapshot due = Bot(10, 0);
    due.Training = {1, 1, true, CLASS_SPELL};
    float const far = 9.5f * SECONDS_PER_MINUTE * RUN_YARDS_PER_SECOND;
    due.Stops = {{TRAINER, At(far, 0.0f), SERVICE_TRAINER}};
    TripRequest away = Request(due);
    away.HasWork = true;
    away.Work = At(-far, 0.0f);
    TripPlan const trip = Plan(due, away);
    bool const opens =
        trip.Stops.size() == 1 && trip.Stops[0].Id == TRAINER && HasErrand(trip.Stops[0], ErrandKind::Train);
    Add(checks, "round trip: a due trainer at 9.5 min with the work behind the start still opens a trip", opens,
        Describe(trip) + ", cost minutes " + std::to_string(trip.Stops.empty() ? 0.0f : trip.Stops[0].CostMinutes));
}

constexpr uint64_t DEFAULT_SEED = 20261113;
constexpr uint32_t SEARCH_ITERATIONS = 20000;

inline std::vector<Check> SyntheticChecks(uint64_t seed = DEFAULT_SEED)
{
    std::vector<Check> checks;
    MailScenarios(checks);
    OrderlinessScenarios(checks);
    BankScenarios(checks);
    DepositByStacks(checks);
    OrderScenario(checks);
    AuctionScenarios(checks);
    UnspentScenarios(checks);
    InvariantSearch(checks, seed, SEARCH_ITERATIONS);
    OneHub(checks);
    BagOnTheWay(checks);
    VendorRoute(checks);
    HandInOnTheWay(checks);
    DetourWorth(checks);
    DetourNoCap(checks);
    BagBuyReserve(checks);
    TwoAtOneStop(checks);
    SaleRuleKept(checks);
    NearStopPricedByWalk(checks);
    GreyOnlyNoTrip(checks);
    NoStop(checks);
    ErrandEnds(checks);
    LevelCrossings(checks);
    VisitOnce(checks);
    LaterProvider(checks);
    RepairByNeed(checks);
    ShopByCover(checks);
    TrainingJoins(checks);
    WantedJoinAtStop(checks);
    TrainingAtVendor(checks);
    TrainingTrip(checks);
    OrderedTrainerTrip(checks);
    RuneForgeStop(checks);
    TrainingRefused(checks);
    RidingTrip(checks);
    RidingWithoutVendor(checks);
    RidingCrowded(checks);
    PvpGearTrip(checks);
    GuildMasterTrip(checks);
    GuildBankJoins(checks);
    WeaponTrip(checks);
    WeaponAtVendor(checks);
    ProfessionTrips(checks);
    CraftTrips(checks);
    CraftAfterSale(checks);
    TownVisitBefore(checks);
    TownVisitAfter(checks);
    TownVisit(checks);
    TownPurchases(checks);
    TownTried(checks);
    TameTrip(checks);
    StableTrip(checks);
    TameOrder(checks);
    RecordRefusedStops(checks);
    VendorPassedWords(checks);
    RoundThree(checks);
    RoundTripPrice(checks);
    return checks;
}
}  // namespace ErrandHarness
}  // namespace WorldTravel

#endif
