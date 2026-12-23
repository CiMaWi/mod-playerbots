/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the pace in an engine's pass (src/Bot/Skill/PacePass.h): the loop of Engine::DoNextAction over a
// queue with the engine's own rules (QueueRules.h, the merge and the tick's end of SpecTable.h), without the server.
// Cases for each rule, then random passes against the exit of VS11a: the next row goes, no alternative stays queued,
// what a multiplier forbids never goes, and no pass of a free bot ends without a press while a held one was possible.
#include <cstdio>
#include <list>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "PacePass.h"
#include "QueueRules.h"
#include "SpecTable.h"

namespace
{
unsigned checks = 0;
unsigned failed = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;

    ++failed;
    std::printf("FAIL %s\n", what.c_str());
}

constexpr uint32 NOW = 0xFFFFFF00u;  // the clock wraps during the cases

struct Act
{
    std::string name;
    bool press = true;
    bool dated = false;
    bool allowed = true;  // every multiplier lets it through
    bool possible = true;
    bool runs = true;  // its Execute succeeds
    bool mayGrant = false;
    bool grants = false;
    bool ready = true;  // its own cooldown is over
    bool global = true;
    std::vector<uint32> needs{};
    std::vector<uint32> instead{};
};

struct Basket
{
    uint32 id = 0;
    float relevance = 0.0f;
    float kept = 0.0f;
    uint32 created = 0;
    bool skip = false;
    uint8 marks = 0;
};

struct Held
{
    uint32 id = 0;
    float rank = 0.0f;
    bool skip = false;
    uint8 marks = 0;
};

using TestPass = PacePass::Pass<Held>;

struct Bench
{
    std::map<uint32, Act> acts;
    std::list<Basket> queue;
    Pace::State state;
    Pace::Hesitation who;
    std::vector<uint32> ran;
    std::vector<uint32> stepped;  // held in this pass
    bool heldPossible = false;

    explicit Bench(float share)
    {
        who.Guid = 4711;
        who.HeldShare = share;
        who.HoldMu = std::log(1000.0f);
        Pace::BeginFight(state, NOW);
        state.Opening = false;
    }

    void Push(uint32 id, float relevance, bool skip, bool fresh, uint8 marks, uint32 now)
    {
        auto const same = QueueRules::FindSame(queue.begin(), queue.end(), id, [](Basket const& b) { return b.id; });
        if (same == queue.end())
        {
            queue.push_back({id, relevance, fresh ? 0.0f : relevance, now, skip, marks});
            return;
        }

        spec::BasketRelevance merged{same->relevance, same->kept};
        spec::Merge(merged, spec::PushOf(relevance, fresh));
        same->relevance = merged.relevance;
        same->kept = merged.kept;
        same->marks = PacePass::MergeMarks(same->marks, marks);
    }

    bool QueueHeld(TestPass& pass, float above, uint32 now)
    {
        std::optional<Held> const held = pass.Take();
        if (!held)
            return false;

        Push(held->id, std::max(held->rank, above + 0.001f), held->skip, true, held->marks, now);
        return true;
    }

    // Engine::DoNextAction from its first Peek to RemoveExpired
    bool Run(uint32 now, uint32 busyMs = 0)
    {
        ran.clear();
        stepped.clear();
        heldPossible = false;
        TestPass pass(state, who, 0, busyMs, true, true, now);
        bool moved = false;
        for (uint32 steps = 0;; ++steps)
        {
            if (steps > 500)
            {
                Check(false, "the pass does not end");
                break;
            }

            auto const top =
                QueueRules::FindHighest(queue.begin(), queue.end(), [](Basket const& b) { return b.relevance; });
            if (top == queue.end())
            {
                if (!QueueHeld(pass, 0.0f, now))
                    break;

                continue;
            }

            Basket const row = *top;
            queue.erase(top);
            Act const& act = acts.at(row.id);
            if (moved && !act.press)
                continue;

            if (!act.allowed)
            {
                PushAll(act.instead, row.relevance + 0.003f, 0, now);
                continue;
            }

            PacePass::Row const asked{row.id, row.relevance, row.marks, act.press, act.dated, act.global};
            if (!pass.Goes(asked, [] { return Pace::Load(); }, [&act] { return act.ready; }))
            {
                stepped.push_back(row.id);
                heldPossible |= act.possible && act.runs;
                if (pass.Keeps() && act.possible)
                    pass.Keep(row.id, {row.id, row.relevance, row.skip, row.marks});

                continue;
            }

            if (!act.possible)
            {
                PushAll(act.instead, row.relevance + 0.003f, 0, now);
                continue;
            }

            if (pass.GoesBefore(asked, act.mayGrant))
            {
                QueueHeld(pass, row.relevance, now);
                queue.push_back(row);
                continue;
            }

            if (!row.skip && !act.needs.empty())
            {
                PushAll(act.needs, row.relevance + 0.002f, PacePass::MARK_PREREQUISITE, now);
                Push(row.id, row.relevance + 0.001f, true, false, row.marks, now);
                continue;
            }

            if (!act.runs)
            {
                PushAll(act.instead, row.relevance + 0.003f, 0, now);
                continue;
            }

            ran.push_back(row.id);
            pass.Went(asked);
            if (act.grants)
            {
                moved = true;
                continue;
            }

            if (!act.press && QueueHeld(pass, 0.0f, now))
            {
                moved = true;
                continue;
            }

            break;
        }

        for (auto it = queue.begin(); it != queue.end();)
        {
            spec::BasketRelevance relevance{it->relevance, it->kept};
            bool const stays = spec::EndOfTick(relevance);
            it->relevance = relevance.relevance;
            it = stays ? std::next(it) : queue.erase(it);
        }

        return !ran.empty();
    }

    void PushAll(std::vector<uint32> const& ids, float relevance, uint8 marks, uint32 now)
    {
        for (uint32 id : ids)
            Push(id, relevance, false, false, marks, now);
    }

    bool Queued(uint32 id) const
    {
        for (Basket const& basket : queue)
            if (basket.id == id)
                return true;

        return false;
    }

    // Pressed a moment ago, so it is familiar
    void Knows(uint32 id) { Pace::Press(state, id, 0.0f, NOW); }
};

enum Id : uint32
{
    NEW = 1,
    FILLER,
    OTHER,
    FORM,
    MOVE,
    MELEE,
    HEAL
};

Bench Make()
{
    Bench bench(1.0f);
    bench.acts[NEW] = {.name = "new", .instead = {OTHER}};
    bench.acts[FILLER] = {.name = "filler"};
    bench.acts[OTHER] = {.name = "other"};
    bench.acts[FORM] = {.name = "form"};
    bench.acts[MOVE] = {.name = "move", .press = false};
    bench.acts[MELEE] = {.name = "melee", .press = false};
    bench.acts[HEAL] = {.name = "heal", .dated = true};
    bench.Knows(FILLER);
    return bench;
}

void RunCases()
{
    using Ids = std::vector<uint32>;
    auto const rows = [](Bench& bench, uint32 now, std::vector<std::pair<uint32, float>> const& list)
    {
        for (auto const& [id, relevance] : list)
            bench.Push(id, relevance, false, true, 0, now);
    };

    // The next row goes, the held one queues no alternative and goes when it is due
    Bench bench = Make();
    rows(bench, NOW, {{NEW, 20.0f}, {FILLER, 10.0f}, {MELEE, 5.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{FILLER} && bench.stepped == Ids{NEW}, "a held button does not give way to the next row");
    Check(!bench.Queued(OTHER) && bench.queue.empty(), "a held button leaves something queued");
    uint32 const due = Pace::DueFor(bench.state, NEW, NOW);
    rows(bench, due, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(due);
    Check(bench.ran == Ids{NEW}, "a due button does not go");

    // Nothing familiar: it goes at the pass's end, before the auto attack, before a move
    for (uint32 end : {0u, uint32(MELEE), uint32(MOVE)})
    {
        bench = Make();
        rows(bench, NOW, {{NEW, 20.0f}, {OTHER, 19.0f}});
        if (end)
            bench.Push(end, 5.0f, false, false, 0, NOW - 2000);

        bench.Run(NOW);
        Check(bench.ran == Ids{NEW}, "nothing familiar: the first held one does not go");
        Check(!end || (bench.Queued(end) && bench.queue.front().created == NOW - 2000),
              "the row it went before is lost or young again");
    }

    // During the global cooldown and in the gap it does not
    for (uint32 busy : {500u, 0u})
    {
        bench = Make();
        if (!busy)
            Pace::NoteBusy(bench.state, 10, NOW - 10);

        rows(bench, NOW, {{NEW, 20.0f}, {MELEE, 5.0f}});
        bench.Run(NOW, busy);
        Check(bench.ran == Ids{MELEE}, "a held button goes while the bot is not free");
    }

    // In the gap nothing is pressed, what is dated or familiar neither (the reaction engine's pass)
    bench = Make();
    Pace::NoteBusy(bench.state, 10, NOW - 10);
    rows(bench, NOW, {{HEAL, 20.0f}, {FILLER, 10.0f}});
    Check(!bench.Run(NOW), "a press inside the gap");
    Pace::EndGap(bench.state, NOW);
    rows(bench, NOW, {{HEAL, 20.0f}, {FILLER, 10.0f}});
    Check(bench.Run(NOW) && bench.ran == Ids{HEAL}, "the answer the bot broke its cast off for waits");

    // Beside the global cooldown or an own cast an answer goes, if it is possible
    bench = Make();
    rows(bench, NOW, {{HEAL, 20.0f}});
    Check(bench.Run(NOW, 500), "an answer beside the global cooldown waits for the gap");

    // What went out is familiar in the next pass
    bench = Make();
    bench.acts[NEW].dated = true;
    rows(bench, NOW, {{NEW, 20.0f}});
    bench.Run(NOW);
    bench.acts[NEW].dated = false;
    rows(bench, NOW + 1550, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW + 1550);
    Check(bench.ran == Ids{NEW}, "the pace misses a press");

    // A permission runs, and the filler below it still comes before the held one
    bench = Make();
    bench.acts[MOVE].mayGrant = bench.acts[MOVE].grants = true;
    rows(bench, NOW, {{NEW, 20.0f}, {MOVE, 15.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{MOVE, FILLER}, "a permission ends the wait of a held button");
    bench = Make();
    bench.acts[MOVE].mayGrant = true;
    rows(bench, NOW, {{NEW, 20.0f}, {MOVE, 15.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{MOVE, NEW}, "the move was no permission: the pass ends with it alone");

    // A later multiplier forbids it: it is not held, not kept, does not go
    bench = Make();
    bench.acts[NEW].allowed = false;
    bench.acts[NEW].instead.clear();
    rows(bench, NOW, {{NEW, 20.0f}, {MELEE, 5.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{MELEE} && bench.stepped.empty(), "a forbidden button");

    // An answer to a dated event goes at once: a healer's heal, also with a new button above it. A heal without an
    // event (on a healthy friend) hesitates like any button and goes when the healer has nothing else
    bench = Make();
    rows(bench, NOW, {{NEW, 20.0f}, {HEAL, 19.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{HEAL}, "a dated heal hesitates");
    bench = Make();
    bench.acts[HEAL].dated = false;
    rows(bench, NOW, {{HEAL, 19.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{FILLER} && bench.stepped == Ids{HEAL}, "a heal in advance does not hesitate");
    rows(bench, NOW, {{HEAL, 19.0f}, {MELEE, 5.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{HEAL}, "a healer with nothing else to do stands idle");

    // Upkeep whose trigger is checked seldom is not asked
    bench = Make();
    bench.Push(NEW, 20.0f, false, false, PacePass::MARK_SELDOM, NOW);
    rows(bench, NOW, {{FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{NEW}, "seldom checked upkeep is held");
    Check(PacePass::MergeMarks(PacePass::MARK_SELDOM, 0) == 0 &&
              PacePass::MergeMarks(PacePass::MARK_PREREQUISITE, 0) == PacePass::MARK_PREREQUISITE,
          "merged marks");

    // A held button pushes no form. When it goes for want of another, the form goes first, unasked, and the button
    // follows in the next pass although a familiar one is there again
    bench = Make();
    bench.acts[NEW].needs = {FORM};
    rows(bench, NOW, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{FILLER} && !bench.Queued(FORM), "a held button pushes its form");
    rows(bench, NOW, {{NEW, 20.0f}, {MELEE, 5.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{FORM} && bench.stepped == Ids{NEW}, "the form of a button that goes after all");
    rows(bench, NOW + 1550, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW + 1550);
    Check(bench.ran == Ids{NEW}, "the button is held again after its form");

    // The first press of a fight is free. Its form is no press of its own, so it does not take that place
    bench = Make();
    bench.state.Opening = true;
    bench.acts[NEW].needs = {FORM};
    rows(bench, NOW, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{FORM}, "the opener's form");
    rows(bench, NOW + 1550, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW + 1550);
    Check(bench.ran == Ids{NEW}, "the opener is held after its form");
    rows(bench, NOW + 3100, {{OTHER, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW + 3100);
    Check(bench.ran == Ids{FILLER}, "the second press of a fight is free too");

    // A trinket before the opener leaves it free
    bench = Make();
    bench.state.Opening = true;
    bench.acts[OTHER].global = false;
    rows(bench, NOW, {{OTHER, 21.0f}, {NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{OTHER}, "a trinket before the opener");
    rows(bench, NOW, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{NEW} && !bench.state.Opening, "the opener is held after a trinket");

    // Full ability, and a pass the pace leaves alone
    bench = Make();
    bench.who.HeldShare = 0.0f;
    rows(bench, NOW, {{NEW, 20.0f}, {FILLER, 10.0f}});
    bench.Run(NOW);
    Check(bench.ran == Ids{NEW}, "skill 99 holds");
    TestPass off;
    Check(!off.On() && !off.Take() && !off.Keeps() &&
              off.Goes(
                  {NEW, 1.0f, 0, true, false}, [] { return Pace::Load(); }, [] { return true; }),
          "a pass without the pace");
}

// Random lists, each pass after the last one's global cooldown: against the same list without the pace
void RunRandom()
{
    std::mt19937 random(11);
    auto const chance = [&random](unsigned percent) { return random() % 100 < percent; };
    unsigned held = 0;
    unsigned kept = 0;
    unsigned bad = 0;
    for (uint32 n = 0; n < 40000; ++n)
    {
        Bench bench(0.8f);
        uint32 const count = 2 + random() % 7;
        for (uint32 id = 1; id <= count; ++id)
        {
            Act act;
            act.press = chance(70);
            act.dated = act.press && chance(15);
            act.allowed = chance(85);
            act.possible = chance(75);
            act.runs = chance(90);
            act.mayGrant = !act.press && chance(40);
            act.grants = act.mayGrant && chance(80);
            act.ready = chance(80);
            // an alternative and a form: rows of their own, never a loop
            if (chance(30))
                act.instead = {100 + id};

            if (act.press && chance(20))
                act.needs = {200 + id};

            bench.acts[id] = act;
            bench.acts[100 + id] = {.name = "instead", .press = chance(50), .possible = chance(50)};
            bench.acts[200 + id] = {.name = "form", .possible = chance(50)};
            if (act.press && chance(40))
                bench.Knows(id);
        }

        for (uint32 pass = 0; pass < 6; ++pass)
        {
            uint32 const now = NOW + pass * 1550;
            for (uint32 id = 1; id <= count; ++id)
                if (chance(80))
                    bench.Push(id, 1.0f + random() % 20, false, chance(70), 0, now);

            // An alternative left from before may be there; a new one comes only from a row that was refused
            std::vector<uint32> before;
            for (Basket const& basket : bench.queue)
                before.push_back(basket.id);

            bench.Run(now);
            held += !bench.stepped.empty();
            bool pressed = false;
            for (uint32 id : bench.ran)
            {
                pressed |= bench.acts[id].press;
                bad += !bench.acts[id].allowed || !bench.acts[id].possible;
            }

            if (bench.heldPossible && !pressed)
            {
                ++bad;
                std::printf("list %u pass %u: a held button was possible and nothing was pressed\n", n, pass);
            }

            for (uint32 id : bench.stepped)
            {
                bool const went = std::find(bench.ran.begin(), bench.ran.end(), id) != bench.ran.end();
                kept += went;
                bool const old = std::find(before.begin(), before.end(), 100 + id) != before.end();
                // One that went after all and failed is refused as any other
                bad += !went && bench.acts[id].runs && !old && bench.Queued(100 + id);
            }
        }
    }

    std::printf("random passes: %u with a held button, %u where it went for want of another\n", held, kept);
    Check(held > 10000 && kept > 1000, "the random passes hold too little");
    Check(bad == 0, std::to_string(bad) + " random passes break a rule");
}

// Idle hands (Overlook.h): free to press and nothing went out
void RunIdle()
{
    Pace::Hesitation const who;
    auto const idleAfter =
        [&who](uint32 busyMs, bool combatEngine, std::vector<PacePass::Row> const& went, bool asks = true)
    {
        Pace::State state;
        Pace::BeginFight(state, NOW);
        TestPass pass(state, who, 0, busyMs, asks, combatEngine, NOW);
        for (PacePass::Row const& row : went)
            pass.Went(row);
        return pass.Idle();
    };
    PacePass::Row move;
    PacePass::Row cast;
    cast.Press = true;
    cast.Id = 7;
    Check(idleAfter(0, true, {}) && idleAfter(0, true, {move}), "a free bot that pressed nothing is not idle");
    Check(idleAfter(0, true, {}, false) && !idleAfter(0, true, {cast}, false), "idle hands before the combat flag");
    Check(!idleAfter(0, true, {move, cast}), "a bot that pressed is idle");
    Check(!idleAfter(800, true, {}), "a busy bot is idle");
    for (uint32 since : {0u, 1499u, 1500u, 600000u})
    {
        Pace::State state;
        state.FreeSinceMs = NOW - since;
        TestPass pass(state, who, 0, 0, true, true, NOW);
        Check(pass.IdleFor(1500) == (since >= 1500),
              "idle for a while " + std::to_string(since) + " ms after the last press");
        pass.Went(cast);
        Check(!pass.IdleFor(1500), "a press ends the while");
    }
    Check(!TestPass().IdleFor(0), "no while without the pace");
    Check(!idleAfter(0, false, {}) && !TestPass().Idle(), "idle in the reaction engine, or without the pace");
}
}  // namespace

int main()
{
    RunCases();
    RunIdle();
    RunRandom();
    std::printf("pace-pass selftest: %u passed, %u failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
