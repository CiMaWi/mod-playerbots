/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the wanted things' rules (src/Bot/Engine/WantedRules.h): the bands, when an entry asks for a
// look, when it is settled and when it counts as new; then a random world in which each thing that becomes wanted must
// ask, with the planted fault of a quest taken without a new sort. Exit code 1 on a failed check.
#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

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
    Moment now;

    std::uint8_t Step()
    {
        now.ms += SKIP_MS;  // the bench moves its thing at will: nothing is skipped
        return list.Compare(
            TestReaches(), now, [this](std::uint64_t) { return yards; },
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
    Check(BandOf(reaches[Giver], 0.0f) == 1, "bands: no near line where the two touch either");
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
    bench.list.Looked(bench.now.ms);
    Check(!bench.Step(), "looked at: it asks no more");
    bench.yards = 10.0f;
    Check(bench.Step() == Bit(Object), "inside the near line: it asks again");
    bench.list.Looked(bench.now.ms);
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
    bench.list.Looked(bench.now.ms);
    bench.list.Put(7, Bit(Giver), 2, true);
    Check(bench.Step() == Bit(Giver), "it came into view again: new");
    bench.list.Looked(bench.now.ms);
    bench.list.Put(7, Bit(Giver) | Bit(Order), 2, false);
    Check(bench.Step() == (Bit(Giver) | Bit(Order)), "wanted as more than before: new");
    bench.list.Put(7, 0, 0, false);
    Check(bench.list.Empty(), "wanted no more: it leaves");
}

// LI27k: a player in view who becomes an enemy only as the bot turns free-for-all is not on the list
void TurnedFree()
{
    Bench bench;
    bench.yards = 20.0f;
    bench.list.Put(7, 0, 0, true);
    bench.list.Renew(Bit(Enemy));
    Check(!bench.Step(), "free-for-all: a renewal alone does not reach a player who was no enemy");
    Check(SortsView(Bit(Enemy)) && SortsView(Bit(Order)) && !SortsView(Bit(Giver)) && !SortsView(0),
          "free-for-all: the whole view is sorted again");
    bench.list.Put(7, Bit(Enemy), 1, false);
    Check(bench.Step() == Bit(Enemy), "free-for-all: sorted again, he asks for a look");
    bench.list.Put(7, 0, 0, false);
    Check(bench.list.Empty(), "free-for-all ended: he leaves");
}

void Renewed()
{
    // A refused thing and a looked at one, then a change of the bot
    Bench refused;
    refused.wants = false;
    refused.yards = 20.0f;
    refused.list.Put(7, Bit(Object), 1, true);
    refused.Step();
    Check(refused.list.AnyRefused(), "refused: the list knows it");
    refused.list.Renew(0);
    Check(!refused.list.AnyRefused() && !refused.Step() && refused.judged == 2 && refused.list.AnyRefused(),
          "renewed and still not wanted: judged once more, no look");
    refused.wants = true;
    refused.list.Renew(0);
    Check(refused.Step() == Bit(Object), "renewed and wanted now: it asks");

    Bench looked;
    looked.yards = 20.0f;
    looked.list.Put(7, Bit(Giver), 1, true);
    looked.Step();
    looked.list.Looked(looked.now.ms);
    looked.list.Renew(0);
    Check(!looked.Step(), "looked at: a change that is not about its kind brings no second look");
    looked.list.Renew(Bit(Giver));
    Check(looked.Step() == Bit(Giver), "looked at: a change about its kind makes it new");
}

void Again()
{
    // An enemy player in sight: asked for again this long after the last look or refusal
    Reaches reaches = TestReaches();
    reaches[Enemy].againMs = 2000;
    List list;
    list.Put(7, Bit(Enemy), 1, true);
    bool wants = true;
    auto const step = [&](std::uint32_t ms)
    {
        return list.Compare(
            reaches, {ms, 0.0f, 0.0f, 0.0f}, [](std::uint64_t) { return std::optional<float>(30.0f); },
            [&wants](std::uint64_t, Kind) { return wants; });
    };
    Check(step(1000) == Bit(Enemy), "again: a new enemy asks");
    list.Looked(1000);
    Check(!step(2000) && step(3000) == Bit(Enemy), "again: 2 s after the look");
    list.Looked(3000);
    wants = false;
    Check(!step(5000) && !step(6000), "again: refused");
    wants = true;
    Check(step(7000) == Bit(Enemy), "again: 2 s after the refusal it is judged anew");
}

void TwoKinds()
{
    // An order's target that is also a giver: the farther line settles nothing for the nearer
    Bench bench;
    bench.list.Put(7, Bit(Giver) | Bit(Order), 1, true);
    bench.yards = 95.0f;
    Check(bench.Step() == Bit(Order), "two kinds: the farther one asks first");
    bench.list.Looked(bench.now.ms);
    bench.yards = 70.0f;
    Check(bench.Step() == Bit(Giver), "two kinds: the other one asks at its own line");
}

// The invariant (WantedRules.h) in a random world. A thing is a giver whose quest the bot may have or not, or a target
// of the bot's order. Quests 0 to 2: a quest not taken makes its giver wanted, a quest taken its targets
enum class Plant
{
    None,
    NoSort,   // a quest is taken without a new sort
    NoRenew,  // a quest is taken and the view sorted, but what was refused is not judged again
    NoNote    // a giver is switched on without a note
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
                if (plant != Plant::NoRenew)
                    list.Renew(Bit(Giver) | Bit(Order));
                for (auto const& [other, seen] : things)
                    if (seen.inView)
                        put(other, false);
                break;
            }
            default:
                break;
        }

        std::set<std::uint64_t> judged;
        Moment const now{static_cast<std::uint32_t>(step) * SKIP_MS};
        list.Compare(
            reaches, now, [&](std::uint64_t guid) -> std::optional<float>
            { return things[guid].inView ? std::optional<float>(things[guid].yards) : std::nullopt; },
            [&](std::uint64_t guid, Kind)
            {
                bool const yes = wants(things[guid]);
                if (yes)
                    judged.insert(guid);
                return yes;
            });
        list.Looked(now.ms);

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

// What is skipped changes nothing: a bot walks among things that stand and things that walk, no faster than
// THING_YARDS_PER_SECOND; one list skips, the other measures all, and both ask alike.
// lies: the planted fault, things that walk are taken for fixed
void SkipsRight(bool lies, unsigned seed)
{
    struct Body
    {
        float x, y;
        bool fixed;
    };
    std::mt19937 random(seed);
    auto const draw = [&random](float limit)
    { return (static_cast<float>(random() % 20001) / 10000.0f - 1.0f) * limit; };
    std::vector<Body> bodies;
    List skips;
    List measures;
    for (std::uint64_t id = 0; id < 20; ++id)
    {
        bodies.push_back({draw(200.0f), draw(200.0f), id % 3 == 0});
        std::uint8_t const kinds = Bit(Kind(id % KINDS));
        skips.Put(id, kinds, 1, true, bodies.back().fixed || lies);
        measures.Put(id, kinds, 1, true, false);
    }
    Reaches const reaches = TestReaches();
    float x = 0.0f;
    float y = 0.0f;
    float aimX = 0.0f;
    float aimY = 0.0f;
    int measured = 0;
    int all = 0;
    int differ = 0;
    // The full list's clock runs SKIP_MS and more a step, so it skips nothing
    for (std::uint32_t step = 1; step <= 20000; ++step)
    {
        std::uint32_t const stepMs = WALK_MS;
        if (step % 40 == 0)
        {
            aimX = draw(150.0f);
            aimY = draw(150.0f);
        }
        float const far = std::hypot(aimX - x, aimY - y);
        float const go = std::min(far, 7.0f * static_cast<float>(stepMs) / 1000.0f);
        if (far > 0.0f && step % 7)
        {
            x += (aimX - x) / far * go;
            y += (aimY - y) / far * go;
        }
        for (Body& body : bodies)
            if (!body.fixed)
            {
                float const reach = THING_YARDS_PER_SECOND * static_cast<float>(stepMs) / 1000.0f / 1.5f;
                body.x = std::clamp(body.x + draw(reach), -200.0f, 200.0f);
                body.y = std::clamp(body.y + draw(reach), -200.0f, 200.0f);
            }
        auto const yards = [&](std::uint64_t id) { return std::hypot(bodies[id].x - x, bodies[id].y - y); };
        bool const wants = (step / 100) % 2 == 0;
        if (step % 100 == 0)
        {
            skips.Renew(step % 200 ? Bit(Giver) : 0);
            measures.Renew(step % 200 ? Bit(Giver) : 0);
        }
        std::uint8_t const one = skips.Compare(
            reaches, {step * stepMs, x, y, 0.0f},
            [&](std::uint64_t id)
            {
                ++measured;
                return std::optional<float>(yards(id));
            },
            [&](std::uint64_t, Kind) { return wants; });
        std::uint8_t const other = measures.Compare(
            reaches, {step * SKIP_MS, x, y, 0.0f},
            [&](std::uint64_t id)
            {
                ++all;
                return std::optional<float>(yards(id));
            },
            [&](std::uint64_t, Kind) { return wants; });
        differ += one != other;
        if (step % 3 == 0)
        {
            skips.Looked(step * stepMs);
            measures.Looked(step * SKIP_MS);
        }
    }
    std::string const name = ", seed " + std::to_string(seed);
    if (lies)
    {
        Check(differ > 0, "skip: the planted fault is found: things that walk are taken for fixed" + name);
        return;
    }
    Check(differ == 0, "skip: both lists ask alike, " + std::to_string(differ) + " differ" + name);
    Check(measured * 2 < all,
          "skip: fewer than half are measured, " + std::to_string(measured) + " of " + std::to_string(all) + name);
    if (seed == 1)
        std::cout << "measured " << measured << " of " << all << "\n";
}

void World()
{
    for (unsigned seed = 1; seed <= 5; ++seed)
    {
        SkipsRight(false, seed);
        SkipsRight(true, seed);
        Check(Missed(Plant::None, seed) == 0,
              "world: each thing that becomes wanted asks, seed " + std::to_string(seed));
        Check(Missed(Plant::NoSort, seed) > 0, "world: the planted fault is found: a quest taken without a new sort");
        Check(Missed(Plant::NoRenew, seed) > 0, "world: the planted fault is found: the refused not judged again");
        Check(Missed(Plant::NoNote, seed) > 0, "world: the planted fault is found: a giver switched on without a note");
    }
}
// A long flight, fight or death: the notes stay bounded, and past the bound the whole view is due
void NotesBound()
{
    Notes<std::uint64_t> notes;
    std::vector<std::uint64_t> taken{1, 2};
    Check(notes.Empty() && !notes.Take(taken) && taken.empty(), "notes: nothing noted, nothing due");
    for (std::uint64_t id = 0; id < NOTES_MAX; ++id)
        notes.Add(id);
    Check(!notes.Take(taken) && taken.size() == NOTES_MAX && notes.Empty(), "notes: up to the bound each is kept");
    for (std::uint64_t id = 0; id < 100 * NOTES_MAX; ++id)
        notes.Add(id);
    Check(notes.kept.size() <= NOTES_MAX && !notes.Empty(), "notes: past the bound they stay bounded");
    Check(notes.Take(taken) && taken.empty(), "notes: past the bound the view is due, no note is left");
    notes.Add(7);
    Check(!notes.Take(taken) && taken.size() == 1, "notes: after the view they are kept again");
}
}  // namespace

int main()
{
    Bands();
    OneThing();
    Refused();
    Renewed();
    TurnedFree();
    Again();
    TwoKinds();
    NotesBound();
    World();
    std::cout << "wanted selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
