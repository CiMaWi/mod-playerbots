/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the wanted things' rules (src/Bot/Engine/WantedRules.h): the bands, when an entry asks for a
// look, when it is settled and when it counts as new; then a random world in which each thing that becomes wanted must
// ask, with the planted fault of a quest taken without a new sort. Exit code 1 on a failed check.
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>

#include "WantedRules.h"

namespace
{
using namespace WantedRules;

int failed = 0;
int checks = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

Reaches TestReaches()
{
    Reaches reaches;
    reaches[Giver] = {80.0f, 0.0f};
    reaches[Order] = {100.0f, 40.0f};
    reaches[Object] = {100.0f, 15.0f};
    reaches[Corpse] = {15.0f, 0.0f};
    reaches[Enemy] = {75.0f, 0.0f};
    return reaches;
}

// One thing at a distance (none: gone), and the judge's answer
struct Bench
{
    List list;
    std::optional<float> yards;
    bool wants = true;
    int judged = 0;

    std::uint8_t Step()
    {
        return list.Compare(
            TestReaches(), [this](std::uint64_t) { return yards; },
            [this](std::uint64_t, Kind)
            {
                ++judged;
                return wants;
            });
    }
};

void Bands()
{
    Reaches const reaches = TestReaches();
    Check(BandOf(reaches[Order], 101.0f) == 0 && BandOf(reaches[Order], 100.0f) == 1 &&
              BandOf(reaches[Order], 40.0f) == 2,
          "bands: far line, near line");
    Check(BandOf(reaches[Giver], 80.0f) == 1 && BandOf(reaches[Giver], 1.0f) == 1, "bands: a kind with no near line");
    Check(CompareMs(true) == 500 && CompareMs(false) == 1000, "compare: 0.5 s walking, 1 s standing");
}

void OneThing()
{
    Bench bench;
    bench.list.Put(7, Bit(Object), 1, true);
    bench.yards = 120.0f;
    Check(!bench.Step() && !bench.judged, "too far: no look and no judgement");
    bench.yards = 90.0f;
    Check(bench.Step() == Bit(Object), "inside the far line: it asks");
    Check(bench.Step() == Bit(Object) && bench.judged == 1, "no look yet: it asks again, judged once");
    bench.list.Looked();
    Check(!bench.Step(), "looked at: it asks no more");
    bench.yards = 10.0f;
    Check(bench.Step() == Bit(Object), "inside the near line: it asks again");
    bench.list.Looked();
    bench.yards = 50.0f;
    Check(!bench.Step(), "back over the near line: settled");
    bench.yards = 105.0f;
    bench.Step();
    bench.yards = 95.0f;
    Check(!bench.Step(), "a step over the far line and back: settled");
    bench.yards = 115.0f;
    bench.Step();
    bench.yards = 95.0f;
    Check(bench.Step() == Bit(Object), "far away and back: new");
    bench.yards = std::nullopt;
    Check(!bench.Step() && bench.list.Empty(), "gone or taken: it leaves");
}

void Refused()
{
    Bench bench;
    bench.wants = false;
    bench.yards = 20.0f;
    bench.list.Put(7, Bit(Giver), 1, true);
    Check(!bench.Step() && !bench.Step() && bench.judged == 1, "refused: judged once");
    bench.wants = true;
    bench.list.Put(7, Bit(Giver), 1, false);
    Check(!bench.Step(), "a change that says nothing about the use: still refused");
    bench.list.Put(7, Bit(Giver), 2, false);
    Check(bench.Step() == Bit(Giver), "its use changed: judged again");
    bench.list.Looked();
    bench.list.Put(7, Bit(Giver), 2, true);
    Check(bench.Step() == Bit(Giver), "it came into view again: new");
    bench.list.Looked();
    bench.list.Put(7, Bit(Giver) | Bit(Order), 2, false);
    Check(bench.Step() == (Bit(Giver) | Bit(Order)), "wanted as more than before: new");
    bench.list.Put(7, 0, 0, false);
    Check(bench.list.Empty(), "wanted no more: it leaves");
}

void TwoKinds()
{
    // An order's target that is also a giver: the farther line settles nothing for the nearer
    Bench bench;
    bench.list.Put(7, Bit(Giver) | Bit(Order), 1, true);
    bench.yards = 95.0f;
    Check(bench.Step() == Bit(Order), "two kinds: the farther one asks first");
    bench.list.Looked();
    bench.yards = 70.0f;
    Check(bench.Step() == Bit(Giver), "two kinds: the other one asks at its own line");
}

// The invariant (WantedRules.h) in a random world. A thing is a giver whose quest the bot may have or not, or a target
// of the bot's order. Quests 0 to 2: a quest not taken makes its giver wanted, a quest taken its targets
enum class Plant
{
    None,
    NoSort,  // a quest is taken without a new sort
    NoNote   // a giver is switched on without a note
};

struct Thing
{
    bool giver = false;
    int quest = 0;
    bool on = true;
    bool inView = false;
    float yards = 0.0f;
};

int Missed(Plant plant, unsigned seed)
{
    std::mt19937 random(seed);
    auto const draw = [&random](int below) { return static_cast<int>(random() % static_cast<unsigned>(below)); };
    std::map<std::uint64_t, Thing> things;
    for (std::uint64_t id = 1; id <= 12; ++id)
        things[id] = {id % 2 == 0, draw(3), draw(2) == 0, false, 0.0f};
    std::set<int> taken;
    List list;
    std::set<std::uint64_t> news;
    int missed = 0;

    auto const kindsOf = [&](Thing const& thing) -> std::uint8_t
    { return thing.giver ? (thing.on ? Bit(Giver) : 0) : (taken.contains(thing.quest) ? Bit(Order) : 0); };
    auto const wants = [&](Thing const& thing)
    { return thing.giver ? thing.on && !taken.contains(thing.quest) : taken.contains(thing.quest); };
    auto const put = [&](std::uint64_t id, bool seen)
    { list.Put(id, kindsOf(things[id]), things[id].on ? 1u : 0u, seen); };

    Reaches const reaches = TestReaches();
    for (int step = 0; step < 20000; ++step)
    {
        std::uint64_t const id = static_cast<std::uint64_t>(1 + draw(12));
        Thing& thing = things[id];
        switch (draw(5))
        {
            case 0:
                thing.inView = !thing.inView;
                thing.yards = static_cast<float>(draw(140));
                if (thing.inView)
                    put(id, true);
                break;
            case 1:
                thing.yards = static_cast<float>(draw(140));
                break;
            case 2:
                thing.on = !thing.on;
                if (thing.inView && plant != Plant::NoNote)
                    put(id, false);
                break;
            case 3:
            {
                int const quest = draw(3);
                if (!taken.insert(quest).second)
                    taken.erase(quest);
                if (plant == Plant::NoSort)
                    break;
                list.Clear();
                for (auto const& [other, seen] : things)
                    if (seen.inView)
                        put(other, true);
                break;
            }
            default:
                break;
        }

        std::set<std::uint64_t> judged;
        list.Compare(
            reaches, [&](std::uint64_t guid) -> std::optional<float>
            { return things[guid].inView ? std::optional<float>(things[guid].yards) : std::nullopt; },
            [&](std::uint64_t guid, Kind)
            {
                bool const yes = wants(things[guid]);
                if (yes)
                    judged.insert(guid);
                return yes;
            });
        list.Looked();

        // A thing that was out of view, unwanted or far away is news: it must ask once it is wanted and near
        for (auto const& [other, seen] : things)
        {
            Reach const& reach = reaches[seen.giver ? Giver : Order];
            bool const wanted = seen.inView && wants(seen);
            if (!wanted || seen.yards > reach.farYards * LEAVE_FACTOR)
                news.insert(other);
            else if (BandOf(reach, seen.yards) && news.erase(other) && !judged.contains(other))
                ++missed;
        }
    }
    return missed;
}

void World()
{
    for (unsigned seed = 1; seed <= 5; ++seed)
    {
        Check(Missed(Plant::None, seed) == 0,
              "world: each thing that becomes wanted asks, seed " + std::to_string(seed));
        Check(Missed(Plant::NoSort, seed) > 0, "world: the planted fault is found: a quest taken without a new sort");
        Check(Missed(Plant::NoNote, seed) > 0, "world: the planted fault is found: a giver switched on without a note");
    }
}
}  // namespace

int main()
{
    Bands();
    OneThing();
    Refused();
    TwoKinds();
    World();
    std::cout << "wanted selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
