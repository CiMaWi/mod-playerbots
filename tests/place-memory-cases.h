/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// A greedy bot's memory of places (economy EC36a, src/Ai/World/Rpg/PlaceMemoryRules.h), run by gather-rules-selftest.
// Two seeded searches over inputs of any kind (bad ones too), each invariant with a control (a Fault of the rules)
// that the same checker must catch:
// - the memory against a ledger of every session and sale kept apart from it: a unit is credited once and never more
//   than its sale brought; the rate is the ledger's, sessions weighed by the newer minutes at the place; never more
//   than PLACES places and WAITING lots; the best place never gives way;
// - the choice: a bot without greed and a sick bot get today's options unchanged; no option in a stalled zone, above a
//   skill, off the map or past the travel bound; none that does not beat the bot's own rate; the same answer for any
//   order of the spots and within one draw's time.
// Then: a place that stopped paying is left within a computed time. `--places` prints the simulation of
// research/economy/reports/EC36-places.md in the hub.
#ifndef _PLAYERBOT_TESTS_PLACE_MEMORY_CASES_H
#define _PLAYERBOT_TESTS_PLACE_MEMORY_CASES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "PlaceMemoryRules.h"

namespace PlaceCases
{
using namespace GatherPlaces;
using GatherRate::Way;
using Planner::Goals::GatherNode;
using CheckFn = std::function<void(bool, std::string const&)>;

constexpr std::uint32_t SEED = 20261223;
constexpr std::uint16_t HERBS = 182;
constexpr std::uint16_t ORE = 186;
constexpr std::uint16_t HIDES = 393;
constexpr float RUN = 7.0f;

struct Dice
{
    std::mt19937 rng;
    std::uint32_t operator()(std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); }
    double Unit() { return static_cast<double>(rng()) / 4294967296.0; }
};

inline Key HerbsOf(std::uint32_t zone) { return {zone, Way::Herbalism, 0}; }

inline Key AnyKey(Dice& roll, std::uint32_t zones)
{
    Way const way = static_cast<Way>(roll(3));
    return {1 + roll(zones), way, way == Way::Creatures ? 500 + roll(2) : 0};
}

inline bool Near(double a, double b) { return std::abs(a - b) <= 1e-6 * std::max({1.0, std::abs(a), std::abs(b)}); }

// Every session as it was noted, with what each of its lots fetched: no sums, no weights
struct Ledger
{
    struct Lot
    {
        std::uint32_t session{0};
        std::uint32_t item{0};
        std::uint32_t taken{0};
        std::uint32_t open{0};
        double fetched{0.0};
        std::uint32_t at{0};
    };
    struct Visit
    {
        Key key;
        double minutes{0.0};
        double coins{0.0};
        bool held{true};
    };
    std::vector<Visit> visits;
    std::vector<Lot> lots;

    void Expire(std::uint32_t now)
    {
        for (Lot& lot : lots)
            if (now >= lot.at + 1440)
                lot.open = 0;
    }

    std::optional<double> Rate(Key const& key) const
    {
        double minutes = 0.0;
        double coins = 0.0;
        double fetched = 0.0;
        double taken = 0.0;
        double closed = 0.0;
        double newer = 0.0;
        for (std::size_t i = visits.size(); i-- > 0;)
        {
            Visit const& visit = visits[i];
            if (!visit.held || !(visit.key == key))
                continue;
            double const weight = std::pow(0.5, newer / 30.0);
            minutes += visit.minutes * weight;
            coins += visit.coins * weight;
            for (Lot const& lot : lots)
                if (lot.session == i)
                {
                    fetched += lot.fetched * weight;
                    taken += lot.taken * weight;
                    closed += (lot.taken - lot.open) * weight;
                }
            newer += visit.minutes;
        }
        if (minutes <= 0.0 || closed < taken * 0.5 * (1.0 - 1e-7))
            return std::nullopt;
        return (coins + (closed > 0.0 ? fetched * taken / closed : 0.0)) / minutes;
    }
};

struct MemoryFaults
{
    int credit{0};  // units or copper beyond the ledger's
    int rate{0};
    int bound{0};
    int best{0};
    int rated{0};    // the rates compared
    int gaveWay{0};  // the places that gave way
};

inline MemoryFaults SearchMemory(Fault fault, int worlds)
{
    MemoryFaults found;
    Dice roll{std::mt19937(SEED)};
    double const nan = std::numeric_limits<double>::quiet_NaN();
    for (int world = 0; world < worlds; ++world)
    {
        Memory memory;
        memory.fault = fault;
        Ledger ledger;
        std::uint32_t const zones = 1 + roll(9);
        std::uint32_t const items = 1 + roll(5);
        std::uint32_t now = roll(3000);
        for (int step = 0; step < 90; ++step)
        {
            now += roll(12) ? roll(60) : roll(2000);
            ledger.Expire(now);
            if (roll(5) < 2)
            {
                Session session;
                session.key = AnyKey(roll, zones);
                session.minutes = 1.0 + roll(60) + roll.Unit();
                session.coins = roll(3) ? 0.0 : roll(5000);
                for (std::uint32_t lots = roll(roll(20) ? 6 : 90); lots > 0; --lots)
                    session.haul.push_back({1 + roll(items), 1 + roll(20)});
                bool bad = false;
                switch (roll(20))
                {
                    case 0:
                        session.minutes = roll(2) ? nan : -5.0;
                        bad = true;
                        break;
                    case 1:
                        session.key.way = Way::None;
                        bad = true;
                        break;
                    case 2:
                        session.haul.push_back({0, 5});
                        session.haul.push_back({1, 0});
                        break;
                    default:
                        break;
                }
                std::vector<Place> const before = memory.places;
                Expire(memory, now);
                std::optional<Key> best;
                double bestRate = -1.0;
                for (Place const& place : memory.places)
                    if (std::optional<double> const rate = RateOf(place); rate && *rate > bestRate)
                    {
                        best = place.key;
                        bestRate = *rate;
                    }
                NoteSession(memory, session, now);
                if (best && !Find(memory, *best))
                    ++found.best;
                for (Place const& place : before)
                    if (!Find(memory, place.key))
                    {
                        ++found.gaveWay;
                        for (std::size_t i = 0; i < ledger.visits.size(); ++i)
                            if (ledger.visits[i].key == place.key)
                            {
                                ledger.visits[i].held = false;
                                for (Ledger::Lot& lot : ledger.lots)
                                    if (lot.session == i)
                                        lot.open = 0;
                            }
                    }
                if (!bad)
                {
                    std::uint32_t const at = static_cast<std::uint32_t>(ledger.visits.size());
                    ledger.visits.push_back({session.key, session.minutes, session.coins});
                    for (Haul const& haul : session.haul)
                        if (haul.item && haul.units)
                            ledger.lots.push_back({at, haul.item, haul.units, haul.units, 0.0, now});
                    std::size_t open = 0;
                    for (std::size_t i = ledger.lots.size(); i-- > 0;)
                        if (ledger.lots[i].open && ++open > 64)
                            ledger.lots[i].open = 0;
                }
            }
            else
            {
                std::uint32_t const item = roll(items + 1);
                std::uint32_t const units = roll(40);
                double const copper = roll(30) ? roll(4) * units * 25.0 : nan;
                std::uint32_t left = item && std::isfinite(copper) ? units : 0;
                std::uint32_t due = 0;
                for (Ledger::Lot& lot : ledger.lots)
                    if (lot.item == item && lot.open && left)
                    {
                        std::uint32_t const taken = std::min(lot.open, left);
                        lot.open -= taken;
                        lot.fetched += copper / units * taken;
                        left -= taken;
                        due += taken;
                    }
                if (Settle(memory, item, units, copper, now) != due)
                    ++found.credit;
            }
            if (memory.places.size() > 8 || memory.waiting.size() > 64)
                ++found.bound;
            for (Place const& place : memory.places)
            {
                std::optional<double> const expected = ledger.Rate(place.key);
                std::optional<double> const rate = RateOf(place);
                found.rated += rate ? 1 : 0;
                if (expected.has_value() != rate.has_value() || (rate && !Near(*rate, *expected)) ||
                    place.settled > place.units * (1.0 + 1e-6))
                    ++found.rate;
            }
        }
    }
    return found;
}

inline GatherNode Lap(std::uint32_t id, float copper, float item, float points, float minutes)
{
    GatherNode node;
    node.id = id;
    node.gatherMinutes = minutes;
    node.copperWorth = copper;
    node.itemWorth = item;
    node.skillPoints = points;
    return node;
}

inline bool Same(GatherNode const& a, GatherNode const& b)
{
    return a.id == b.id && a.skill == b.skill && a.zone == b.zone && a.copperWorth == b.copperWorth &&
           a.itemWorth == b.itemWorth && a.skillPoints == b.skillPoints && a.walkMinutes == b.walkMinutes &&
           a.gatherMinutes == b.gatherMinutes;
}

inline bool Same(Verdict const& a, Verdict const& b)
{
    return a.kind == b.kind && a.key == b.key && a.rate == b.rate &&
           std::equal(a.nodes.begin(), a.nodes.end(), b.nodes.begin(), b.nodes.end(),
                      [](GatherNode const& x, GatherNode const& y) { return Same(x, y); });
}

// A memory with one settled session per place
inline void Remember(Memory& memory, Key const& key, double rate, std::uint32_t at)
{
    NoteSession(memory, {key, 30.0, 0.0, {{900, 10}}}, at);
    Settle(memory, 900, 10, rate * 30.0, at);
}

struct ChoiceFaults
{
    int unread{0};  // a bot without greed or a sick one got another list
    int place{0};   // an option in a stalled zone, or off the map, or past the travel bound
    int skill{0};
    int rate{0};
    int money{0};
    int best{0};
    int order{0};
    int draw{0};
    int returned{0};
    int tried{0};
};

inline ChoiceFaults SearchChoice(Fault fault, int worlds)
{
    ChoiceFaults found;
    Dice roll{std::mt19937(SEED + 1)};
    for (int world = 0; world < worlds; ++world)
    {
        Memory memory;
        memory.fault = fault;
        std::uint32_t const zones = 2 + roll(9);
        std::uint32_t now = 600;
        for (std::uint32_t places = roll(12); places > 0; --places, now += 20)
            Remember(memory, AnyKey(roll, zones), roll(120), now);
        Input in;
        in.greed = roll(3) ? static_cast<float>(roll.Unit()) : -static_cast<float>(roll.Unit());
        if (!roll(8))
            in.greed = 0.0f;
        in.ownRate = roll(60);
        in.bot = 1 + roll(3000);
        in.now = (now / DRAW_MINUTES + 1 + roll(3)) * DRAW_MINUTES;
        in.sick = !roll(6);
        for (std::uint32_t zone = 1; zone <= zones; ++zone)
            if (!roll(5))
                in.stalled.push_back(zone);
        for (std::uint16_t const skill : {HERBS, ORE, HIDES})
            if (roll(3))
                in.skills.push_back({skill, roll(301), 300});
        in.runSpeed = RUN;
        std::uint32_t const spots = roll(40);
        for (std::uint32_t i = 0; i < spots; ++i)
        {
            Key const key = AnyKey(roll, zones);
            PlaceSpot at;
            at.entry = key.entry;
            at.spot.skill = key.way == Way::Herbalism ? HERBS : key.way == Way::Mining ? ORE : roll(2) ? HIDES : 0;
            at.spot.required = 1 + roll(300);
            at.spot.zone = key.zone;
            at.spot.map = roll(6) ? 0 : 1;
            at.spot.at = {static_cast<float>(roll(18000)) - 9000.0f, static_cast<float>(roll(18000)) - 9000.0f, 0.0f};
            in.spots.push_back(at);
        }
        bool const routed = roll(2);
        auto const minutesOf = [&in, routed](CatchUp::Spot const& spot)
        {
            double const straight = CatchUp::StraightMinutes(in.here, spot.at, RUN);
            return !routed ? straight : spot.required % 11 ? straight * (1.0 + spot.required % 4 * 0.3) : -1.0;
        };
        if (routed)
            in.travel = minutesOf;
        // the id finds the spot again: every spot has its own required and point
        in.option = [&in](PlaceSpot const& at)
        {
            for (std::size_t i = 0; i < in.spots.size(); ++i)
                if (in.spots[i].spot.at.x == at.spot.at.x && in.spots[i].spot.at.y == at.spot.at.y)
                    return Lap(1000 + static_cast<std::uint32_t>(at.spot.at.x + 9000.0f),
                               45.0f * (at.spot.required % 90), at.spot.required % 3 ? 0.0f : 300.0f, 0.0f, 45.0f);
            return GatherNode{};
        };
        std::vector<Today> today;
        for (std::uint32_t laps = roll(3); laps > 0; --laps)
            today.push_back(
                {roll(4) ? AnyKey(roll, zones) : Key{},
                 Lap(laps, static_cast<float>(roll(900)), roll(2) ? 0.0f : 200.0f, roll(2) ? 0.0f : 2.0f, 15.0f)});

        Verdict const verdict = Offer(memory, in, today);
        bool const reads = in.greed > 0.0f && !in.sick;
        if (!reads)
        {
            bool same = verdict.nodes.size() == today.size() && verdict.kind == Kind::None;
            for (std::size_t i = 0; same && i < today.size(); ++i)
                same = Same(verdict.nodes[i], today[i].option);
            found.unread += same ? 0 : 1;
            continue;
        }
        found.returned += verdict.kind == Kind::Returned;
        found.tried += verdict.kind == Kind::Tried;
        if (verdict.kind != Kind::None && !(verdict.rate > in.ownRate))
            ++found.rate;
        std::size_t added = 0;
        for (GatherNode const& node : verdict.nodes)
        {
            if (node.id < 1000)
            {
                Today const& entry = *std::find_if(
                    today.begin(), today.end(), [&node](Today const& option) { return option.option.id == node.id; });
                std::optional<double> const measured = RateOf(memory, entry.key);
                double const money = node.copperWorth + node.itemWorth;
                // the measure, or the wanted units' worth when that is more; the estimate where nothing is measured
                if (measured ? !Near(money, std::max(*measured * node.gatherMinutes, double(entry.option.itemWorth)))
                             : !Same(node, entry.option))
                    ++found.money;
                if (measured && node.skillPoints <= 0.0f && node.itemWorth <= 0.0f && !(*measured > in.ownRate))
                    ++found.rate;
                continue;
            }
            ++added;
            PlaceSpot const* spot = nullptr;
            for (PlaceSpot const& at : in.spots)
                if (1000 + static_cast<std::uint32_t>(at.spot.at.x + 9000.0f) == node.id && KeyOf(at) == verdict.key &&
                    static_cast<float>(minutesOf(at.spot)) == node.walkMinutes)
                    spot = &at;
            if (!spot)
            {
                ++found.place;
                continue;
            }
            if (spot->spot.map != in.map || node.walkMinutes > 20.0f || node.walkMinutes < 0.0f ||
                std::count(in.stalled.begin(), in.stalled.end(), spot->spot.zone))
                ++found.place;
            if (spot->spot.skill &&
                std::none_of(
                    in.skills.begin(), in.skills.end(), [spot](auto const& skill)
                    { return skill.skill == spot->spot.skill && skill.value && skill.value >= spot->spot.required; }))
                ++found.skill;
            std::optional<double> const measured = RateOf(memory, verdict.key);
            if ((verdict.kind == Kind::Returned) != measured.has_value() ||
                (verdict.kind == Kind::Tried && Find(memory, verdict.key)))
                ++found.money;
            else if (measured && !Near(node.copperWorth + node.itemWorth,
                                       std::max(*measured * node.gatherMinutes, static_cast<double>(node.itemWorth))))
                ++found.money;
        }
        if (added > 1)
            ++found.money;

        // Without a try and over straight lines the choice is the best of every remembered place in reach
        if (verdict.kind != Kind::Tried && !routed)
        {
            double best = 0.0;
            for (Place const& place : memory.places)
            {
                std::optional<double> const rate = RateOf(place);
                double nearest = 1e9;
                auto const own = std::find_if(today.begin(), today.end(),
                                              [&place](Today const& entry) { return entry.key == place.key; });
                if (own != today.end())
                    nearest = 0.0;
                else
                    for (PlaceSpot const& at : in.spots)
                        if (KeyOf(at) == place.key && Detail::Usable(at, in, Fault::None))
                            nearest = std::min(nearest, minutesOf(at.spot));
                if (rate && nearest <= 20.0)
                    best = std::max(best, *rate * 45.0 / (45.0 + nearest));
            }
            if (best > in.ownRate ? verdict.kind != Kind::Returned || !Near(verdict.rate, best)
                                  : verdict.kind != Kind::None)
                ++found.best;
        }

        Input other = in;
        std::shuffle(other.spots.begin(), other.spots.end(), roll.rng);
        other.option = in.option;
        if (!Same(verdict, Offer(memory, other, today)))
            ++found.order;
        other = in;
        other.now += roll(DRAW_MINUTES);
        if (!Same(verdict, Offer(memory, other, today)))
            ++found.draw;
    }
    return found;
}

// A place that paid `paid` for `sessions` laps of 30 minutes and then nothing: the laps until it no longer beats the
// own rate, -1 past the time the fade allows
inline int LapsUntilLeft(Fault fault, double paid, double own, int sessions)
{
    Memory memory;
    memory.fault = fault;
    Key const key = HerbsOf(7);
    std::uint32_t now = 600;
    for (int i = 0; i < sessions; ++i, now += 90)
        Remember(memory, key, paid, now);
    Input in;
    in.greed = 1.0f;
    in.ownRate = own;
    in.skills = {{HERBS, 300, 300}};
    in.runSpeed = RUN;
    in.spots = {{{HERBS, 1, 7, 0, {0.0f, 0.0f, 0.0f}}}};
    in.option = [](PlaceSpot const&) { return Lap(1, 9000.0f, 0.0f, 0.0f, 45.0f); };
    int const allowed = static_cast<int>(std::ceil(std::log2(std::max(paid / own, 1.0)))) + 1;
    for (int laps = 0; laps <= allowed; ++laps, now += 90)
    {
        in.now = now;
        if (Offer(memory, in, {}).kind != Kind::Returned)
            return laps;
        Remember(memory, key, 0.0, now);
    }
    return -1;
}

inline void HandCases(CheckFn const& check)
{
    Memory memory;
    Key const vale = HerbsOf(3);
    NoteSession(memory, {vale, 30.0, 0.0, {{11, 10}}}, 100);
    check(!RateOf(memory, vale), "EC36a: a place with nothing sold has no rate");
    Settle(memory, 11, 4, 400.0, 110);
    check(!RateOf(memory, vale), "EC36a: less than half sold is no rate yet");
    Settle(memory, 11, 1, 100.0, 120);
    check(RateOf(memory, vale) && Near(*RateOf(memory, vale), 1000.0 / 30.0),
          "EC36a: with half the haul sold the rest counts at the same price");
    check(Settle(memory, 11, 50, 5000.0, 130) == 5 && Near(*RateOf(memory, vale), 1000.0 / 30.0),
          "EC36a: a sale credits only the units that wait");
    check(Settle(memory, 11, 5, 500.0, 140) == 0, "EC36a: a sale of goods from elsewhere credits no place");

    NoteSession(memory, {vale, 30.0, 0.0, {{11, 10}}}, 200);
    check(!RateOf(memory, vale), "EC36a: a new haul as large as all before it waits to be sold first");
    Expire(memory, 200 + UNSOLD_MINUTES - 1);
    check(!RateOf(memory, vale), "EC36a: a minute before the bound the haul still waits");
    Expire(memory, 200 + UNSOLD_MINUTES);
    check(RateOf(memory, vale) && Near(*RateOf(memory, vale), 500.0 / 45.0),
          "EC36a: a haul unsold for 24 online hours fetched nothing");

    Memory oldest;
    NoteSession(oldest, {HerbsOf(1), 30.0, 0.0, {{11, 10}}}, 100);
    NoteSession(oldest, {HerbsOf(2), 30.0, 0.0, {{11, 10}}}, 200);
    Settle(oldest, 11, 10, 300.0, 210);
    check(RateOf(oldest, HerbsOf(1)) && Near(*RateOf(oldest, HerbsOf(1)), 10.0) && !RateOf(oldest, HerbsOf(2)),
          "EC36a: a sale credits the oldest units waiting");

    Memory camp;
    Key const wolves{4, Way::Creatures, 299};
    NoteSession(camp, {wolves, 30.0, 600.0, {{21, 4}}}, 10);
    Settle(camp, 21, 4, 0.0, 20);  // used
    check(RateOf(camp, wolves) && Near(*RateOf(camp, wolves), 20.0),
          "EC36a: the kills' coins count at once, units the bot used fetch nothing");
    NoteSession(camp, {{4, Way::Creatures, 0}, 30.0, 0.0, {}}, 30);
    NoteSession(camp, {{4, Way::Mining, 299}, 30.0, 0.0, {}}, 30);
    check(camp.places.size() == 1, "EC36a: a creature place without its creature is no place");

    Memory full;
    for (std::uint32_t zone = 1; zone <= 8; ++zone)
        Remember(full, HerbsOf(zone), zone == 5 ? 1.0 : 10.0 * zone, 100 * zone);
    Remember(full, HerbsOf(9), 30.0, 1000);
    check(full.places.size() == 8 && !Find(full, HerbsOf(5)) && Find(full, HerbsOf(9)),
          "EC36a: the ninth place takes the poorest place's room");

    // A lap whose herbs the bot's own path wants: they are used and fetch nothing, their worth to the path stays
    Memory used;
    Remember(used, vale, 0.0, 100);
    Input in;
    in.greed = 0.5f;
    in.ownRate = 10.0;
    in.now = 6000;
    Verdict const own = Offer(used, in, {{vale, Lap(5, 100.0f, 400.0f, 0.0f, 15.0f)}});
    check(own.kind == Kind::None && own.nodes.size() == 1 && own.nodes[0].copperWorth == 0.0f &&
              own.nodes[0].itemWorth == 400.0f,
          "EC36a: a place whose haul the bot uses itself keeps the worth its path gives it");
    check(Offer(used, in, {{vale, Lap(5, 900.0f, 0.0f, 0.0f, 15.0f)}}).nodes.empty(),
          "EC36a: today's lap at a place known to pay nothing is left, whatever its estimate");
    check(Offer(used, in, {{HerbsOf(8), Lap(5, 30.0f, 0.0f, 0.0f, 15.0f)}}).nodes.size() == 1,
          "EC36a: today's lap at a place not known stays at its estimate");
}

inline void Run(CheckFn const& check)
{
    HandCases(check);

    auto const text = [](int count) { return " (" + std::to_string(count) + ")"; };
    constexpr int WORLDS = 400;
    MemoryFaults const memory = SearchMemory(Fault::None, WORLDS);
    check(memory.rated > 1000 && memory.gaveWay > 100,
          "EC36a search: rates and places that gave way were reached" + text(memory.rated) + text(memory.gaveWay));
    check(!memory.credit, "EC36a search: each unit is credited once" + text(memory.credit));
    check(!memory.rate, "EC36a search: the rate is the ledger's" + text(memory.rate));
    check(!memory.bound, "EC36a search: the memory stays within its bound" + text(memory.bound));
    check(!memory.best, "EC36a search: the best place never gives way" + text(memory.best));
    check(SearchMemory(Fault::CreditTwice, 40).credit > 0, "EC36a control: a haul credited twice is caught");
    check(SearchMemory(Fault::NoFade, 40).rate > 0, "EC36a control: sessions that never fade are caught");
    check(SearchMemory(Fault::NoBound, 40).bound > 0, "EC36a control: a memory without a bound is caught");

    constexpr int CHOICES = 20000;
    ChoiceFaults const choice = SearchChoice(Fault::None, CHOICES);
    check(choice.returned > 500 && choice.tried > 200,
          "EC36a search: returns and tries were reached" + text(choice.returned) + text(choice.tried));
    check(!choice.unread, "EC36a search: without greed, or sick, the options are today's" + text(choice.unread));
    check(!choice.place, "EC36a search: no option in a stalled zone, off the map or too far" + text(choice.place));
    check(!choice.skill, "EC36a search: no option above the bot's skill" + text(choice.skill));
    check(!choice.rate, "EC36a search: every choice beats the own rate" + text(choice.rate));
    check(!choice.money, "EC36a search: one haul's money counts once" + text(choice.money));
    check(!choice.best, "EC36a search: the best remembered place in reach is taken" + text(choice.best));
    check(!choice.order, "EC36a search: the order of the spots changes nothing" + text(choice.order));
    check(!choice.draw, "EC36a search: the answer holds within a draw's time" + text(choice.draw));
    check(SearchChoice(Fault::GreedIgnored, 2000).unread > 0, "EC36a control: a memory read without greed is caught");
    check(SearchChoice(Fault::SickIgnored, 2000).unread > 0, "EC36a control: a sick bot's choice is caught");
    check(SearchChoice(Fault::StallIgnored, 4000).place > 0, "EC36a control: a stalled zone's option is caught");
    check(SearchChoice(Fault::SkillIgnored, 4000).skill > 0, "EC36a control: an option above the skill is caught");
    check(SearchChoice(Fault::RateIgnored, 2000).rate > 0, "EC36a control: a place below the own rate is caught");

    int stayed = 0;
    int stayedNoFade = 0;
    Dice roll{std::mt19937(SEED + 2)};
    for (int i = 0; i < 300; ++i)
    {
        double const own = 5.0 + roll(40);
        double const paid = own * (1.1 + roll.Unit() * 12.0);
        int const sessions = 1 + static_cast<int>(roll(20));
        stayed += LapsUntilLeft(Fault::None, paid, own, sessions) < 1;
        stayedNoFade += LapsUntilLeft(Fault::NoFade, paid, own, sessions) < 0;
    }
    check(!stayed, "EC36a: a place that stopped paying is left within the fade's laps" + text(stayed));
    check(stayedNoFade > 0, "EC36a control: without the fade a bot stays" + text(stayedNoFade));
}

// The print: bots over 50 sessions on one map of 12 zones, each with herbs and ore that pay differently. All bots see
// the same estimate of a place, which is off by a factor. The place that pays best stops paying at session 30
struct Sim
{
    static constexpr int ZONES = 12;
    static constexpr int SESSIONS = 50;
    static constexpr int STOPS_AT = 30;
    static constexpr double OWN = 20.0;
    static constexpr double WORK = 30.0;
    static constexpr std::uint32_t BETWEEN = 60;  // minutes of other play between two sessions
    static constexpr std::array<double, 24> PAY{6,  11, 14, 32, 18, 9,  24, 41, 13, 16, 28, 8,
                                                52, 19, 12, 22, 7,  35, 15, 26, 10, 17, 46, 21};
    std::array<double, 24> guess{};
    std::array<Planner::QuestPlan::Point, 24> at{};

    Sim()
    {
        Dice roll{std::mt19937(SEED + 3)};
        for (std::size_t i = 0; i < PAY.size(); ++i)
        {
            guess[i] = PAY[i] * std::exp2(roll.Unit() * 3.0 - 1.5);
            at[i] = {static_cast<float>(roll(8000)), static_cast<float>(roll(5000)), 0.0f};
        }
    }

    static Key KeyAt(std::size_t place)
    {
        return {static_cast<std::uint32_t>(place / 2 + 1), place % 2 ? Way::Mining : Way::Herbalism, 0};
    }
};

struct SimRun
{
    std::array<int, 3> kinds{};  // by block below
    double paid{0.0};
    double minutes{0.0};
};

inline void Print()
{
    Sim const sim;
    std::printf("Places (copper per online minute; the bots' own rate is %.0f):\n\n", Sim::OWN);
    std::printf("| place | pays | all bots' estimate |\n|---|---|---|\n");
    std::vector<std::size_t> order(Sim::PAY.size());
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [](std::size_t a, std::size_t b) { return Sim::PAY[a] > Sim::PAY[b]; });
    std::size_t const top = order.front();
    for (std::size_t const i : order)
        std::printf("| zone %zu %s | %.0f%s | %.0f |\n", i / 2 + 1, i % 2 ? "ore" : "herbs", Sim::PAY[i],
                    i == top ? " (0 from session 31)" : "", sim.guess[i]);

    constexpr int BOTS = 400;
    std::string timeline;
    std::printf(
        "\n| greed | sessions | usual play | tried a place | went back | copper per minute, travel included | "
        "at the best place |\n|---|---|---|---|---|---|---|\n");
    for (float const greed : {-0.5f, 0.0f, 0.25f, 0.5f, 1.0f})
    {
        std::array<SimRun, 5> blocks{};
        std::array<int, 5> atTop{};
        std::map<std::size_t, int> favourites;
        int placesTried = 0;
        double laps = 0.0;
        int knewTop = 0;
        for (int bot = 0; bot < BOTS; ++bot)
        {
            Dice roll{std::mt19937(SEED + 100 + static_cast<std::uint32_t>(bot))};
            Memory memory;
            std::array<int, 24> visits{};
            struct Sale
            {
                std::uint32_t at;
                std::uint32_t item;
                double copper;
            };
            std::vector<Sale> sales;
            Input in;
            in.greed = greed;
            in.ownRate = Sim::OWN;
            in.bot = static_cast<std::uint32_t>(bot + 1);
            in.skills = {{HERBS, 300, 300}, {ORE, 300, 300}};
            in.runSpeed = RUN;
            in.here = {static_cast<float>(roll(8000)), static_cast<float>(roll(5000)), 0.0f};
            for (std::size_t i = 0; i < Sim::PAY.size(); ++i)
            {
                Key const key = Sim::KeyAt(i);
                in.spots.push_back({{i % 2 ? ORE : HERBS, 1, key.zone, 0, sim.at[i]}, 0});
            }
            auto const placeOf = [](Key const& key)
            { return static_cast<std::size_t>((key.zone - 1) * 2 + (key.way == Way::Mining)); };
            in.option = [&](PlaceSpot const& spot)
            {
                std::size_t const place = placeOf(KeyOf(spot));
                return Lap(static_cast<std::uint32_t>(place + 1), static_cast<float>(sim.guess[place] * Sim::WORK),
                           0.0f, 0.0f, static_cast<float>(Sim::WORK));
            };
            std::uint32_t now = 600;
            for (int session = 0; session < Sim::SESSIONS; ++session)
            {
                now += Sim::BETWEEN;
                std::erase_if(sales,
                              [&](Sale const& sale)
                              {
                                  if (sale.at > now)
                                      return false;
                                  Settle(memory, sale.item, 1, sale.copper, now);
                                  return true;
                              });
                Expire(memory, now);
                in.now = now;
                Verdict const verdict = Offer(memory, in, {});
                SimRun& block = blocks[static_cast<std::size_t>(session / 10)];
                ++block.kinds[static_cast<std::size_t>(verdict.kind)];
                bool const trace = greed == 0.5f && bot == 0;
                if (verdict.kind == Kind::None)
                {
                    block.paid += Sim::OWN * Sim::WORK;
                    block.minutes += Sim::WORK;
                    now += static_cast<std::uint32_t>(Sim::WORK);
                    if (trace)
                        timeline += " .";
                    continue;
                }
                std::size_t const place = placeOf(verdict.key);
                double const pays = place == top && session >= Sim::STOPS_AT ? 0.0 : Sim::PAY[place];
                double const walk = verdict.nodes.back().walkMinutes;
                double earned = 0.0;
                now += static_cast<std::uint32_t>(walk + Sim::WORK);
                Session const note{verdict.key, Sim::WORK, 0.0, {{static_cast<std::uint32_t>(place + 1), 30}}};
                std::uint32_t const item = static_cast<std::uint32_t>(place + 1);
                for (int unit = 0; unit < 30; ++unit)
                {
                    std::uint32_t const way = roll(10);
                    if (!way)
                        continue;  // never sold: used, banked or left
                    double const copper = pays / 0.9 * (0.5 + roll.Unit());
                    earned += copper;
                    sales.push_back({way < 6 ? now + 30 : now + 120 + roll(600), item, copper});
                }
                NoteSession(memory, note, now);
                block.paid += earned;
                block.minutes += Sim::WORK + walk;
                atTop[static_cast<std::size_t>(session / 10)] += place == top;
                placesTried += verdict.kind == Kind::Tried;
                ++visits[place];
                if (trace)
                    timeline += (verdict.kind == Kind::Tried ? " try:" : " ") + std::to_string(place / 2 + 1) +
                                (place % 2 ? "o" : "h");
            }
            std::size_t const favourite =
                static_cast<std::size_t>(std::max_element(visits.begin(), visits.end()) - visits.begin());
            if (visits[favourite])
                ++favourites[favourite];
            for (int const count : visits)
                laps += count;
            knewTop += visits[top] > 0;
        }
        for (std::size_t b = 0; b < blocks.size(); ++b)
        {
            SimRun const& run = blocks[b];
            double const all = BOTS * 10.0 / 100.0;
            std::printf("| %.2f | %zu-%zu | %.0f %% | %.0f %% | %.0f %% | %.1f | %.0f %% |\n", greed, b * 10 + 1,
                        b * 10 + 10, run.kinds[0] / all, run.kinds[2] / all, run.kinds[1] / all,
                        run.paid / std::max(run.minutes, 1.0), atTop[b] / all);
        }
        if (laps > 0.0)
        {
            int most = 0;
            for (auto const& [place, count] : favourites)
                most = std::max(most, count);
            std::printf(
                "| %.2f | all | places tried per bot %.1f | bots that found the best place %.0f %% | different "
                "favourite places %zu | bots sharing the commonest favourite %.0f %% | |\n",
                greed, static_cast<double>(placesTried) / BOTS, 100.0 * knewTop / BOTS, favourites.size(),
                100.0 * most / BOTS);
        }
    }
    std::printf(
        "\nOne bot of greed 0.5, session by session (. usual play, 7h zone 7's herbs, 4o zone 4's ore):\n\n%s\n",
        timeline.c_str());
}
}  // namespace PlaceCases

#endif
