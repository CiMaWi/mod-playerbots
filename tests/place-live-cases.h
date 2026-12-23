/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The memory of places as the live code keeps it (economy EC36b), run by gather-rules-selftest beside
// place-memory-cases.h. Searched:
// - the row's text (PlaceMemoryText.h): any memory reads back as it was; a damaged text gives a memory within its
// bounds
//   whose places are valid and whose waiting units belong to a held place;
// - a gathering under way: no other place and no try, whatever the memory and the draw; control HoldIgnored;
// - a lap of mixed ways that gives only money stays exactly when no place is chosen; control MixedStays;
// - the credits of a sale name every unit it settled, each at the place it left.
#ifndef _PLAYERBOT_TESTS_PLACE_LIVE_CASES_H
#define _PLAYERBOT_TESTS_PLACE_LIVE_CASES_H

#include <algorithm>
#include <map>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "PlaceMemoryText.h"
#include "place-memory-cases.h"

namespace PlaceCases
{
constexpr std::uint32_t LIVE_SEED = 20261224;

inline bool Same(Memory const& a, Memory const& b)
{
    auto const place = [](Place const& x, Place const& y)
    {
        return x.key == y.key && std::tie(x.minutes, x.coins, x.copper, x.units, x.settled, x.foundAt, x.lastAt) ==
                                     std::tie(y.minutes, y.coins, y.copper, y.units, y.settled, y.foundAt, y.lastAt);
    };
    auto const waits = [](Waiting const& x, Waiting const& y)
    {
        return x.key == y.key && std::tie(x.item, x.units, x.weight, x.at) == std::tie(y.item, y.units, y.weight, y.at);
    };
    return std::equal(a.places.begin(), a.places.end(), b.places.begin(), b.places.end(), place) &&
           std::equal(a.waiting.begin(), a.waiting.end(), b.waiting.begin(), b.waiting.end(), waits);
}

// A memory as play makes it: sessions of odd lengths, sales in parts
inline Memory Played(Dice& roll, std::uint32_t& now)
{
    Memory memory;
    for (std::uint32_t steps = roll(40); steps > 0; --steps, now += roll(200))
        if (roll(2))
        {
            Session session{AnyKey(roll, 9), roll.Unit() * 45.0, roll(3) ? 0.0 : roll.Unit() * 900.0, {}};
            for (std::uint32_t kinds = roll(6); kinds > 0; --kinds)
                session.haul.push_back({1 + roll(12), roll(30)});
            NoteSession(memory, session, now);
        }
        else
            Settle(memory, 1 + roll(12), 1 + roll(30), roll.Unit() * 5000.0, now);
    return memory;
}

inline void TextCases(CheckFn const& check)
{
    Dice roll{std::mt19937(LIVE_SEED)};
    int changed = 0;
    int full = 0;
    int unbound = 0;
    int damaged = 0;
    for (int world = 0; world < 4000; ++world)
    {
        std::uint32_t now = 100;
        Memory const memory = Played(roll, now);
        std::string places = Text::OfPlaces(memory);
        std::string waiting = Text::OfWaiting(memory);
        changed += Same(Text::Read(places, waiting), memory) ? 0 : 1;
        full += memory.places.size() == PLACES && !memory.waiting.empty();
        for (std::string* text : {&places, &waiting})
            for (std::uint32_t hits = 1 + roll(4); hits > 0 && !text->empty(); --hits)
                (*text)[roll(static_cast<std::uint32_t>(text->size()))] = "0123456789:;.-exn"[roll(17)];
        if (roll(2))
            places += places;
        if (roll(2))
            waiting += waiting + waiting + waiting + waiting;
        Memory const read = Text::Read(places, waiting);
        damaged += !read.places.empty();
        bool bad = read.places.size() > PLACES || read.waiting.size() > WAITING;
        for (Place const& place : read.places)
            bad = bad || !Valid(place.key) || !std::isfinite(place.minutes + place.coins + place.copper) ||
                  std::count_if(read.places.begin(), read.places.end(),
                                [&place](Place const& other) { return other.key == place.key; }) != 1;
        for (Waiting const& entry : read.waiting)
            bad = bad || !entry.item || !entry.units || !Find(read, entry.key);
        unbound += bad;
    }
    auto const text = [](int count) { return " (" + std::to_string(count) + ")"; };
    check(full > 200, "EC36b row: full memories were reached" + text(full));
    check(!changed, "EC36b row: a memory reads back from its text as it was" + text(changed));
    check(damaged > 500 && !unbound, "EC36b row: a damaged text gives a memory within its rules" + text(unbound));
    check(Same(Text::Read("", ""), Memory{}), "EC36b row: an empty text is an empty memory");
}

struct LiveFaults
{
    int hold{0};
    int mixed{0};
    int held{0};
    int waited{0};
};

inline LiveFaults SearchLive(Fault fault, int worlds)
{
    LiveFaults found;
    Dice roll{std::mt19937(LIVE_SEED + 1)};
    for (int world = 0; world < worlds; ++world)
    {
        Memory memory;
        memory.fault = fault;
        std::uint32_t now = 600;
        for (std::uint32_t places = roll(9); places > 0; --places, now += 20)
            Remember(memory, AnyKey(roll, 5), roll(120), now);
        Input in;
        in.greed = 0.05f + static_cast<float>(roll.Unit());
        in.ownRate = roll(60);
        in.bot = 1 + roll(3000);
        in.now = (now / DRAW_MINUTES + 1 + roll(3)) * DRAW_MINUTES;
        in.skills = {{HERBS, 300, 300}, {ORE, 300, 300}, {HIDES, 300, 300}};
        in.runSpeed = RUN;
        for (std::uint32_t i = roll(20); i > 0; --i)
        {
            Key const key = AnyKey(roll, 5);
            PlaceSpot at;
            at.entry = key.entry;
            at.spot.skill = key.way == Way::Herbalism ? HERBS : key.way == Way::Mining ? ORE : HIDES;
            at.spot.required = 1;
            at.spot.zone = key.zone;
            at.spot.at = {static_cast<float>(roll(9000)), static_cast<float>(roll(9000)), 0.0f};
            in.spots.push_back(at);
        }
        in.option = [](PlaceSpot const& at)
        { return Lap(5000 + at.spot.zone, 45.0f * (at.spot.zone * 17 % 90), 0.0f, 0.0f, 45.0f); };
        std::vector<Today> today;
        std::uint32_t id = 0;
        for (std::uint32_t laps = roll(4); laps > 0; --laps)
            today.push_back({AnyKey(roll, 5), Lap(++id, static_cast<float>(1 + roll(2000)), roll(3) ? 0.0f : 200.0f,
                                                  roll(3) ? 0.0f : 2.0f, 15.0f)});
        std::uint32_t const lap = 100;
        bool const pays = !roll(3);
        today.push_back({{1 + roll(5), Way::None, 0}, Lap(lap, 5000.0f, 0.0f, pays ? 2.0f : 0.0f, 15.0f)});
        auto const names = [](Verdict const& verdict, std::uint32_t node)
        {
            return std::any_of(verdict.nodes.begin(), verdict.nodes.end(),
                               [node](GatherNode const& option) { return option.id == node; });
        };

        Verdict const free = Offer(memory, in, today);
        found.mixed += names(free, lap) != (pays || free.kind == Kind::None);
        found.waited += !names(free, lap);

        Key const goal = roll(6) ? AnyKey(roll, 5) : Key{1 + roll(5), Way::None, 0};
        in.underWay = goal;
        Verdict const held = Offer(memory, in, today);
        found.held += free.kind != Kind::None;
        bool wrong = held.kind != Kind::None;
        for (Today const& entry : today)
        {
            bool const money = entry.option.skillPoints <= 0.0f && entry.option.itemWorth <= 0.0f;
            wrong = wrong || names(held, entry.option.id) != (!money || entry.key == goal);
        }
        found.hold += wrong || held.nodes.size() > today.size();

        // a danger there ends the hold: the choice is free again
        in.stalled = {goal.zone};
        Verdict const stalled = Offer(memory, in, today);
        in.underWay.reset();
        found.hold += !Same(stalled, Offer(memory, in, today));
    }
    return found;
}

inline void CreditCases(CheckFn const& check)
{
    Dice roll{std::mt19937(LIVE_SEED + 2)};
    int wrong = 0;
    int several = 0;
    for (int world = 0; world < 3000; ++world)
    {
        std::uint32_t now = 100;
        Memory memory = Played(roll, now);
        Expire(memory, now);
        Memory const before = memory;
        std::uint32_t const item = 1 + roll(12);
        std::vector<Credit> credits;
        std::uint32_t const settled = Settle(memory, item, 1 + roll(60), 100.0, now, &credits);
        bool bad = (settled > 0) != !credits.empty() || (settled && !Waits(before, item));
        std::uint32_t named = 0;
        for (Credit const& credit : credits)
        {
            auto const waits = [&credit, item](Memory const& at)
            {
                std::uint32_t units = 0;
                for (Waiting const& entry : at.waiting)
                    units += entry.key == credit.key && entry.item == item ? entry.units : 0;
                return units;
            };
            bad = bad || waits(before) - waits(memory) != credit.units;
            named += credit.units;
        }
        wrong += bad || named != settled;
        several += credits.size() > 1;
    }
    check(several > 50 && !wrong, "EC36b: a sale names the units it settled per place (" + std::to_string(wrong) + ")");
}

inline void RunLive(CheckFn const& check)
{
    auto const text = [](int count) { return " (" + std::to_string(count) + ")"; };
    TextCases(check);
    CreditCases(check);
    LiveFaults const live = SearchLive(Fault::None, 20000);
    check(live.held > 2000 && live.waited > 2000,
          "EC36b search: choices under way and laps that wait were reached" + text(live.held) + text(live.waited));
    check(!live.hold, "EC36b search: a gathering under way is kept, but for a danger there" + text(live.hold));
    check(!live.mixed, "EC36b search: a money lap of mixed ways stays only beside no place" + text(live.mixed));
    check(SearchLive(Fault::HoldIgnored, 2000).hold > 0, "EC36b control: a trip weighed again on its way is caught");
    check(SearchLive(Fault::MixedStays, 2000).mixed > 0, "EC36b control: a mixed lap that stays is caught");
}
}  // namespace PlaceCases

#endif
