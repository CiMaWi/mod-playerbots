/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the one delay (src/Bot/Skill/Reaction.h): what counts as the same event, the draw and its curve,
// the second look at a missed one, the additions, the bar that ends early, the ring and the timer. Everything that
// reads the clock runs at three times, one of them just before getMSTime() wraps.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "Reaction.h"

namespace
{
namespace SR = SkillReaction;

unsigned checks = 0;
unsigned failed = 0;
uint32 base = 0;  // the time every case starts at

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;

    ++failed;
    std::printf("FAIL (clock %u) %s\n", base, what.c_str());
}

ReactionParams const PARAMS;
uint32 const TRANSIT = PARAMS.PingMs + PARAMS.DisplayMs;
uint32 const SOONEST = PARAMS.MinMs + TRANSIT;

constexpr uint64 CASTER = 501;
constexpr uint64 FRIEND = 601;
constexpr uint32 BOLT = 116;
constexpr uint32 SHEEP = 118;

SR::Bot MakeBot(uint8 skill, uint64 guid = 4711, uint32 missPercent = 0)
{
    ReactionTypeInputs inputs;
    inputs.Speed = inputs.Wisdom = inputs.Focus = inputs.Dexterity = inputs.Foresight = skill;
    SR::Bot bot;
    bot.Guid = guid;
    bot.State = ComputeReactionState(PARAMS, skill, 1.0f);
    bot.Types = ComputeReactionTypeState(PARAMS, inputs, 1.0f);
    bot.MissPercent = missPercent;
    bot.Speed = skill;
    return bot;
}

SR::Key Cast(uint32 startMs, uint32 spell = BOLT, uint64 unit = CASTER)
{
    return {SR::Kind::Cast, unit, spell, startMs};
}

SR::Event& Look(SR::Ring& ring, SR::Bot const& bot, SR::Key const& key, uint32 nowMs)
{
    return SR::Open(ring, bot, PARAMS, key, nowMs);
}

uint32 UsedSlots(SR::Ring const& ring)
{
    uint32 used = 0;
    for (SR::Event const& event : ring.Events)
        used += event.Used;

    return used;
}

double Median(std::vector<double> values)
{
    std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
    return values[values.size() / 2];
}

double LogSpread(std::vector<double> const& values)
{
    double sum = 0.0;
    double squares = 0.0;
    for (double const value : values)
    {
        sum += std::log(value);
        squares += std::log(value) * std::log(value);
    }

    double const mean = sum / values.size();
    return std::sqrt(squares / values.size() - mean * mean);
}

bool Within(double value, double expected, double share) { return std::fabs(value - expected) <= share * expected; }

// Medians and spread of the due times against the curve; the minimum is off, it would cut the short draws
void RunCurve()
{
    struct Row
    {
        uint8 skill;
        double median;
        double sigma;
        double stop;
    };

    ReactionParams free;
    free.MinMs = 0;
    for (Row const& row : {Row{1, 1000.0, 0.45, 250.0}, Row{50, 610.0, 0.35, 200.0}, Row{99, 220.0, 0.25, 150.0}})
    {
        SR::Bot const bot = MakeBot(row.skill);
        std::vector<double> draws;
        std::vector<double> stops;
        for (uint32 n = 0; n < 10000; ++n)
        {
            SR::Ring ring;
            uint32 const start = base + n * 37;
            SR::Event& event = SR::Open(ring, bot, free, Cast(start), start);
            draws.push_back(event.DueMs - start - TRANSIT);
            SR::Ended(event, bot, free, start + 100, start + 2000);
            stops.push_back(event.LagMs - TRANSIT);
        }

        std::string const skill = "skill " + std::to_string(row.skill);
        double const median = Median(draws);
        double const sigma = LogSpread(draws);
        double const stop = Median(stops);
        std::printf("%s: reaction %.0f ms (%.0f), spread %.3f (%.2f), stop %.0f ms (%.0f)\n", skill.c_str(), median,
                    row.median, sigma, row.sigma, stop, row.stop);
        Check(Within(median, row.median, 0.03), skill + ": median " + std::to_string(median));
        Check(Within(sigma, row.sigma, 0.03), skill + ": spread " + std::to_string(sigma));
        Check(Within(stop, row.stop, 0.03), skill + ": stopping median " + std::to_string(stop));
        Check(Within(LogSpread(stops), 0.25, 0.03), skill + ": stopping spread");
    }

    // Full ability (skill 0) reacts and stops as skill 99
    SR::Ring ring;
    SR::Event& event = Look(ring, MakeBot(99), Cast(base), base);
    SR::Ring fullRing;
    SR::Event& full = Look(fullRing, MakeBot(0), Cast(base), base);
    SR::Ended(event, MakeBot(99), PARAMS, base + 100, base + 2000);
    SR::Ended(full, MakeBot(0), PARAMS, base + 100, base + 2000);
    Check(full.DueMs == event.DueMs && full.LagMs == event.LagMs, "full ability is not skill 99");
}

// One event, one draw: asking again changes nothing, another bot or another cast draws anew
void RunDraws()
{
    SR::Bot const bot = MakeBot(50);
    SR::Additions additions;
    additions.Category = 3;
    additions.Options = 4;
    additions.Behind = true;

    SR::Ring ring;
    SR::Event& first = Look(ring, bot, Cast(base), base + 40);
    SR::Add(ring, first, bot, PARAMS, additions, base + 40);
    uint32 const due = first.DueMs;
    uint32 const at = first.AtMs;
    unsigned changed = 0;
    for (uint32 n = 1; n <= 1000; ++n)
    {
        // The start is worked out from the time left, so it wavers with the server tick
        uint32 const now = base + 40 + n;
        SR::Event& again = Look(ring, bot, Cast(base + n % 60), now);
        SR::Add(ring, again, bot, PARAMS, additions, now);
        bool const passes = SR::Passes(ring, again, now);
        changed += &again != &first || again.DueMs != due || again.AtMs != at || passes != !SR::Before(now, due);
    }

    Check(changed == 0 && UsedSlots(ring) == 1, "asked 1000 times: changed " + std::to_string(changed));
    Check(at == base, "dated from the bar's start");

    unsigned otherBotSame = 0;
    unsigned otherCastSame = 0;
    unsigned sameDiffers = 0;
    for (uint32 n = 0; n < 1000; ++n)
    {
        SR::Key const key = Cast(base + n * 11);
        uint32 const draw = SR::DrawMs(bot, PARAMS, key);
        SR::Ring one;
        SR::Ring two;
        uint32 const now = key.StartMs + 10;
        sameDiffers += Look(one, bot, key, now).DueMs != Look(two, bot, key, now + 5).DueMs;
        otherBotSame += SR::DrawMs(MakeBot(50, 4712 + n), PARAMS, key) == draw;
        otherCastSame += SR::DrawMs(bot, PARAMS, Cast(key.StartMs + 1)) == draw;
    }

    Check(sameDiffers == 0, "one bot draws one event differently");
    Check(otherBotSame < 20, "two bots draw the same: " + std::to_string(otherBotSame));
    Check(otherCastSame < 20, "two casts draw the same: " + std::to_string(otherCastSame));
    Check(SR::DrawMs(bot, PARAMS, {SR::Kind::Cast, 5, 7, base}) !=
                  SR::DrawMs(bot, PARAMS, {SR::Kind::Aura, 5, 7, base}) ||
              SR::DrawMs(bot, PARAMS, {SR::Kind::Cast, 5, 7, base + 9}) !=
                  SR::DrawMs(bot, PARAMS, {SR::Kind::Aura, 5, 7, base + 9}),
          "the kind is not in the draw");
}

// A cast begins, ends early and begins again: the second is another event with its own draw, dated from its own start
void RunRestart()
{
    unsigned casts = 0;
    unsigned wrong = 0;
    unsigned sameDraw = 0;
    for (uint32 brokenAfter = 1; brokenAfter <= 2400; brokenAfter += 100)
        for (uint32 pause : {1u, 50u, 100u, 300u, 700u, 1500u})
        {
            SR::Bot const bot = MakeBot(50, 1000 + casts);
            ++casts;
            uint32 const gone = base + brokenAfter;
            uint32 const again = gone + pause;
            SR::Ring ring;
            SR::Event& first = Look(ring, bot, Cast(base), base);
            uint32 const firstDraw = first.DrawMs;
            SR::Ended(first, bot, PARAMS, gone, base + 2500);
            SR::Event& second = Look(ring, bot, Cast(again), again + 20);
            wrong += &second == &first || second.AtMs != again || second.Answered || second.BarGone ||
                     second.DueMs != again + TRANSIT + second.DrawMs ||
                     second.DrawMs != SR::DrawMs(bot, PARAMS, Cast(again)) ||
                     SR::Latest(ring, SR::Kind::Cast, CASTER) != &second;
            sameDraw += second.DrawMs == firstDraw;
        }

    Check(wrong == 0, "a cast begun again within 2.5 s is not its own event: " + std::to_string(wrong));
    Check(sameDraw < casts / 20, "the second cast keeps the draw: " + std::to_string(sameDraw));

    // The same when nobody told the bot of the break and it looked every 100 ms: beyond a pushback's reach a new event,
    // within it no answer before the human minimum after the new start, even if the first had its answer
    for (uint8 skill : {uint8(1), uint8(99)})
        for (uint32 brokenAfter = 100; brokenAfter <= 2400; brokenAfter += 100)
            for (uint32 pause : {100u, 300u, 700u})
            {
                SR::Bot const bot = MakeBot(skill, 1000 + brokenAfter);
                SR::Ring ring;
                for (uint32 now = base; now != base + brokenAfter; now += 100)
                    SR::Passes(ring, Look(ring, bot, Cast(base), now), now);

                // Sooner than anyone could: taken for the server tick's wavering
                uint32 const again = base + brokenAfter + pause;
                if (again - base <= SR::SameStartMs)
                    continue;

                SR::Event& second = Look(ring, bot, Cast(again), again + 10);
                bool const fresh = second.AtMs == again;
                Check(fresh == (again - base > SR::PushbackReachMs),
                      "an unseen break after " + std::to_string(brokenAfter) + " and " + std::to_string(pause));
                Check(!SR::Before(second.DueMs, again + SOONEST), "answered before the second bar could be seen");
                Check(!SR::Passes(ring, second, again + SOONEST - 1), "passes before the human minimum");
                Check(!fresh || SR::OpenEvents(ring, again + 10) == 1, "the bar it replaces still counts");
            }

    // The end of the first bar told late does not end the second
    SR::Bot const bot = MakeBot(50);
    SR::Ring ring;
    Look(ring, bot, Cast(base), base);
    SR::Event& second = Look(ring, bot, Cast(base + 1500), base + 1510);
    SR::Ended(second, bot, PARAMS, base + 1200, base + 2500);
    Check(!second.BarGone, "an older bar's end closes the running one");
}

// Bars one after the other that nobody told the bot about. The next is dated up to a tick before the last look at the
// one before it, and answered as a bar of its own all the same
void RunBackToBack()
{
    unsigned wrong = 0;
    for (uint8 skill : {uint8(1), uint8(99)})
        for (uint32 length : {600u, 1000u, 1500u, 2500u})
            for (uint32 early = 0; early <= SR::SameStartMs; early += 20)
                for (uint64 guid = 1; guid <= 20; ++guid)
                {
                    SR::Bot const bot = MakeBot(skill, guid);
                    SR::Ring ring;
                    for (uint32 age = 0; age <= length; age += 100)
                        SR::Passes(ring, Look(ring, bot, Cast(base), base + age), base + age);

                    uint32 const next = base + length - early;
                    SR::Event& second = Look(ring, bot, Cast(next), base + length + 50);
                    wrong += SR::Before(second.DueMs, next + SOONEST);
                    wrong += next - base > SR::PushbackReachMs && (second.AtMs != next || second.Answered);
                }

    Check(wrong == 0, "a bar right after another takes over its answer: " + std::to_string(wrong));

    // Broken off and begun again all the time: no answer sooner than the minimum after a bar at most SameStartMs older
    // than the one in view, and not one event for good
    for (uint32 step : {50u, 100u, 150u, 200u, 250u})
    {
        SR::Bot const bot = MakeBot(99);
        SR::Ring ring;
        unsigned early = 0;
        for (uint32 now = base; now != base + 6000; now += 50)
        {
            uint32 const start = now - (now - base) % step;
            SR::Event& event = Look(ring, bot, Cast(start), now);
            early += SR::Passes(ring, event, now) && SR::Before(now, start - SR::SameStartMs + SOONEST);
        }

        Check(early == 0 && UsedSlots(ring) > 1, "begun again every " + std::to_string(step) + " ms");
    }

    // Lost from view and seen again: the bar in view is the one that ends
    SR::Bot const bot = MakeBot(99);
    SR::Ring ring;
    SR::Event& lost = Look(ring, bot, Cast(base), base);
    uint32 const due = lost.DueMs;
    SR::Ended(lost, bot, PARAMS, base + 100, base + 2500);
    SR::Event& again = Look(ring, bot, Cast(base), base + 200);
    Check(&again != &lost && again.DueMs == due && SR::Latest(ring, SR::Kind::Cast, CASTER) == &again,
          "a bar seen again");

    // Picked, ended unseen, and long after it the unit breaks off a cast the bot never looked at
    SR::Pick(again, base + 2500);
    SR::Ended(again, bot, PARAMS, base + 60000, base + 61000);
    Check(SR::LatePick(ring, base + 60000) == nullptr, "a press for a bar of long ago");
}

// Damage moves the start of a running bar: still the same event with its draw
void RunPushback()
{
    struct Row
    {
        char const* name;
        uint32 lastLook;
        uint32 moved;  // the start seen next, from the first
        uint32 nextLook;
        bool sameDue;
    };

    // A cast's start moves later: by the whole step on a bar in view for longer, to the hit on a young one; two hits
    // between two looks; a channel's moves earlier (moved wraps below 0)
    for (Row const& row :
         {Row{"one hit", 1100, 500, 1200, true}, Row{"two hits", 1300, 1000, 1400, true},
          Row{"two hits, to just before the look", 1100, 1000, 1200, false},
          Row{"a young bar to its start", 100, 180, 200, true}, Row{"a young bar", 0, 400, 500, false},
          Row{"two hits unseen", 20, 1000, 1500, false}, Row{"a channel", 900, static_cast<uint32>(-1250), 1000, true},
          Row{"a channel twice", 900, static_cast<uint32>(-2500), 1000, true}})
        for (uint64 guid = 1; guid <= 50; ++guid)
        {
            SR::Bot const bot = MakeBot(99, guid);
            SR::Ring ring;
            SR::Event& first = Look(ring, bot, Cast(base), base);
            uint32 const due = first.DueMs;
            Look(ring, bot, Cast(base), base + row.lastLook);
            uint32 const now = base + row.nextLook;
            SR::Event& next = Look(ring, bot, Cast(base + row.moved), now);
            bool const same = &next == &first && next.AtMs == base && UsedSlots(ring) == 1;
            uint32 const expected = row.sameDue ? due : SR::Later(due, base + row.moved + SOONEST);
            Check(same && next.DueMs == expected, std::string("pushback: ") + row.name);
        }

    // Hit twice while the bot looks every 100 ms, and asked on to the end of the bar
    SR::Bot const bot = MakeBot(1);
    SR::Ring ring;
    SR::Event& first = Look(ring, bot, Cast(base), base);
    uint32 const due = first.DueMs;
    unsigned other = 0;
    for (uint32 age = 100; age <= 3500; age += 100)
    {
        uint32 const start = base + (age >= 1400 ? 1000 : (age >= 900 ? 500 : 0));
        SR::Event& event = Look(ring, bot, Cast(start), base + age);
        other += &event != &first || event.DueMs != due;
    }

    Check(other == 0 && UsedSlots(ring) == 1, "a cast hit twice is one event");
}

// No due time before the human minimum, whatever is added or saved
void RunMinimum()
{
    unsigned early = 0;
    unsigned raised = 0;
    for (uint8 skill : {uint8(0), uint8(1), uint8(50), uint8(99)})
        for (uint32 n = 0; n < 10000; ++n)
        {
            SR::Bot const bot = MakeBot(skill, n + 1, n % 3 * 20);
            SR::Ring ring;
            uint32 const start = base + n * 13;
            SR::Event& event = Look(ring, bot, Cast(start), start + n % 500);
            early += SR::Before(event.DueMs, start + SOONEST);
            raised += event.DrawMs == PARAMS.MinMs;
            SR::Additions additions;
            additions.Expects = static_cast<ReactionExpects>(n % 3);
            additions.Thinks = n % 5 == 0;
            SR::Add(ring, event, bot, PARAMS, additions, start + n % 500);
            early += SR::Before(event.DueMs, start + SOONEST);
        }

    Check(early == 0 && raised > 0, "due before the human minimum: " + std::to_string(early));

    // A look long after the start (3 s): the bot turns to it now, and the draw is the key's all the same
    SR::Bot const bot = MakeBot(99);
    SR::Ring ring;
    uint32 const now = base + REACTION_MAX_STAMP_AGE_MS + 1;
    SR::Event& old = Look(ring, bot, Cast(base), now);
    Check(old.AtMs == now && old.DueMs == now + TRANSIT + SR::DrawMs(bot, PARAMS, Cast(base)),
          "a bar older than 3 s counts from the look");
    SR::Ring late;
    SR::Event& due = Look(late, bot, Cast(base), now - 1);
    Check(due.AtMs == base && SR::Passes(late, due, now - 1), "a bar first seen after its due time passes at once");
}

// A missed event is answered at the second look if its cause still stands, else never
void RunMiss()
{
    unsigned wrong = 0;
    for (uint8 skill : {uint8(1), uint8(99)})
        for (uint64 guid = 1; guid <= 200; ++guid)
        {
            SR::Bot const bot = MakeBot(skill, guid, 100);
            SR::Ring ring;
            SR::Event& event = Look(ring, bot, Cast(base), base);
            uint32 const seen = base + TRANSIT + event.DrawMs;
            wrong += !event.Missed || SR::Before(event.DueMs, seen + SR::MissStretch * PARAMS.MinMs);
            uint32 const due = event.DueMs;
            wrong += SR::Passes(ring, Look(ring, bot, Cast(base), seen), seen);
            wrong += SR::Passes(ring, Look(ring, bot, Cast(base), due - 1), due - 1);
            wrong += !SR::Passes(ring, Look(ring, bot, Cast(base), due), due);

            // The bar ends before the second look: never
            SR::Ring other;
            SR::Event& lost = Look(other, bot, Cast(base), base);
            SR::Ended(lost, bot, PARAMS, base + 1, base + 1);
            for (uint32 now = base; now != base + 20000; now += 100)
                wrong += SR::Passes(other, lost, now);
        }

    Check(wrong == 0, "missed: wrong " + std::to_string(wrong));

    // The share, and what other open events add to it
    unsigned missed = 0;
    unsigned missedLoaded = 0;
    constexpr uint32 Events = 20000;
    SR::Bot const bot = MakeBot(1, 4711, 20);
    for (uint32 n = 0; n < Events; ++n)
    {
        uint32 const now = base + n * 17;
        SR::Ring ring;
        missed += Look(ring, bot, Cast(now), now).Missed;
        SR::Ring loaded;
        for (uint64 unit = 1; unit <= 5; ++unit)
            Look(loaded, bot, Cast(now, SHEEP, unit), now);

        missedLoaded += Look(loaded, bot, Cast(now), now).Missed;
    }

    double const share = 100.0 * missed / Events;
    double const loadedShare = 100.0 * missedLoaded / Events;
    Check(std::fabs(share - 20.0) < 1.0, "missed share " + std::to_string(share));
    // Skill 1: 10 percent per open event, three of them at most
    Check(std::fabs(loadedShare - 50.0) < 1.5, "missed share under load " + std::to_string(loadedShare));
}

// The press after a bar that ended early
void RunEndedBar()
{
    unsigned wrong = 0;
    unsigned before = 0;
    unsigned inside = 0;
    unsigned after = 0;
    for (uint8 skill : {uint8(1), uint8(50), uint8(99)})
        for (uint64 guid = 1; guid <= 2000; ++guid)
        {
            SR::Bot const bot = MakeBot(skill, guid);
            SR::Ring ring;
            SR::Event& event = Look(ring, bot, Cast(base), base);
            uint32 const due = event.DueMs;
            uint32 const gone = base + 100 + static_cast<uint32>(guid);
            SR::Pick(event, base + 10000);
            SR::Ended(event, bot, PARAMS, gone, base + 10000);
            uint32 const held = gone + event.LagMs;
            uint32 const look = SR::Later(due, gone);
            bool const goes = !SR::Before(held, due);
            before += SR::Before(due, gone);
            inside += goes && !SR::Before(due, gone);
            after += !goes;

            // It is known until its press is out or no longer comes, and it has the timer while it is due ahead
            wrong += (SR::LatePick(ring, gone) == &event) != goes;
            wrong += SR::NextDue(ring, gone) != (goes && SR::Before(gone, due) ? due - gone : UINT32_MAX);
            wrong += SR::Before(gone, due) && SR::Passes(ring, event, due - 1);
            wrong += SR::Passes(ring, event, look) != goes;
            wrong += SR::Passes(ring, event, look + 30) != goes;
            // Asked again later, and after the press: nothing more
            wrong += SR::Passes(ring, event, held + SR::LateLookMs + 1);
            SR::Press(event);
            wrong += SR::Passes(ring, event, look + 30) || SR::LatePick(ring, look + 30);
        }

    Check(wrong == 0, "ended bar: wrong " + std::to_string(wrong));
    Check(before > 100 && inside > 100 && after > 100, "ended bar: before " + std::to_string(before) + ", inside " +
                                                           std::to_string(inside) + ", after " + std::to_string(after));

    // At its foreseeable end, or as good as there: no press, even one that was due
    SR::Bot const bot = MakeBot(99);
    for (uint32 early : {0u, PARAMS.Memory.EndToleranceMs})
        for (uint32 length : {200u, 1500u})
        {
            SR::Ring ring;
            SR::Event& event = Look(ring, bot, Cast(base), base);
            SR::Pick(event, base + length);
            uint32 const gone = base + length - early;
            SR::Ended(event, bot, PARAMS, gone, base + length);
            bool any = SR::LatePick(ring, gone) || SR::NextDue(ring, gone) != UINT32_MAX;
            for (uint32 now = gone; now != gone + 3000; now += 10)
                any = any || SR::Passes(ring, event, now);

            Check(!any, "a press after a bar that ran its time");
        }

    // Told twice, the first end stands
    SR::Ring ring;
    SR::Event& event = Look(ring, bot, Cast(base), base);
    SR::Ended(event, bot, PARAMS, base + 300, base + 2000);
    SR::Ended(event, bot, PARAMS, base + 2000, base + 2000);
    Check(event.GoneMs == base + 300 && !event.RanOut, "the second end overwrites the first");

    // Broken off and begun again at once: the press on its way goes out into the new bar, the new one has its own
    // delay, and that press is the bot's answer to both should the new bar go too
    {
        SR::Bot const slow = MakeBot(50);
        SR::Ring two;
        SR::Event& first = Look(two, slow, Cast(base), base);
        SR::Pick(first, base + 10000);
        uint32 const gone = first.DueMs - 20;
        SR::Ended(first, slow, PARAMS, gone, base + 10000);
        SR::Event& second = Look(two, slow, Cast(gone), gone);
        SR::Pick(second, gone + 10000);
        Check(&second != &first && second.DueMs - gone >= SOONEST && second.DueMs != first.DueMs,
              "the second cast takes over the first one's delay");
        Check(SR::LatePick(two, first.DueMs, CASTER) == &first && !SR::LatePick(two, first.DueMs, CASTER + 1) &&
                  SR::Passes(two, first, first.DueMs),
              "the press on its way as the next bar begins");
        SR::PressAt(two, SR::Kind::Cast, CASTER);
        SR::Ended(second, slow, PARAMS, first.DueMs + 10, gone + 10000);
        bool any = false;
        for (uint32 now = first.DueMs; now != first.DueMs + 5000; now += 10)
            any = any || SR::LatePick(two, now);

        Check(!any, "one press answers both bars");
        Check(SR::CutBar(first, gone) && !SR::CutBar(first, gone + 1), "the press that cut the bar, and that bar only");
        first.AfterBar = true;
        Check(!SR::CutBar(first, gone), "a press after the bar cut nothing");
    }

    // While the bar runs, a press out does not hold a second button
    SR::Ring running;
    SR::Event& cast = Look(running, bot, Cast(base), base);
    uint32 const due = cast.DueMs;
    SR::Passes(running, cast, due);
    SR::Press(cast);
    Check(SR::Passes(running, Look(running, bot, Cast(base), due + 50), due + 50), "a second button on a running cast");
}

// The price of the answer at the default prices, worked out by hand once
void RunPrices()
{
    struct Row
    {
        uint8 skill;
        uint32 options;
        uint32 load;
        bool top;
        int ease;
        bool thinks;
        int depth;
        bool predicted;
        uint32 cost;
        uint32 think;
        int type;
    };

    for (Row const& row : {
             Row{0, 8, 3, false, 3, true, 1, false, 1810, 400, 1},
             Row{1, 1, 0, false, 0, false, 0, false, 0, 0, 0},
             Row{1, 2, 1, true, 1, true, 0, false, 610, 40, 1},
             Row{1, 11, 4, false, 3, true, 1, false, 1810, 400, 1},
             Row{1, 4, 2, true, 2, true, 0, true, 890, 40, 2},
             Row{50, 1, 1, false, 1, true, 0, false, 335, 30, 0},
             Row{50, 3, 2, true, 3, true, 1, false, 893, 275, 1},
             Row{50, 8, 5, false, 2, false, 0, false, 910, 0, 1},
             Row{50, 5, 1, true, 0, true, 1, true, 359, 275, 2},
             Row{99, 2, 0, false, 0, true, 0, false, 70, 20, 1},
             Row{99, 4, 3, true, 1, true, 1, false, 378, 150, 1},
             Row{99, 12, 3, false, 3, true, 1, false, 720, 150, 1},
             Row{99, 6, 1, true, 2, false, 0, true, 136, 0, 2},
         })
    {
        SR::Bot const bot = MakeBot(row.skill);
        SR::Ring ring;
        for (uint64 unit = 1; unit <= row.load; ++unit)
            Look(ring, bot, Cast(base, SHEEP, unit), base);

        SR::Additions additions;
        additions.Options = row.options;
        additions.LoadTop = row.top;
        additions.Ease = static_cast<ReactionEase>(row.ease);
        additions.Thinks = row.thinks;
        additions.Depth = static_cast<ReactionThinkDepth>(row.depth);
        additions.Expects = row.predicted ? ReactionExpects::This : ReactionExpects::Nothing;
        SR::Event& event = Look(ring, bot, Cast(base), base);
        SR::Add(ring, event, bot, PARAMS, additions, base);
        Check(event.CostMs == row.cost && event.ThinkMs == row.think && static_cast<int>(event.Type) == row.type,
              "price at skill " + std::to_string(row.skill) + " with " + std::to_string(row.options) +
                  " options: " + std::to_string(event.CostMs) + ", not " + std::to_string(row.cost));
    }
}

// Against an enemy that mixes two spells evenly nobody answers sooner for expecting one, and a wrong expectation costs
// a weak bot more than a strong one
void RunExpectation()
{
    double loss[2] = {};
    for (int end = 0; end < 2; ++end)
    {
        SR::Bot const bot = MakeBot(end == 0 ? 1 : 99);
        double sum[3] = {};
        for (uint32 n = 0; n < 20000; ++n)
            for (int expects = 0; expects < 3; ++expects)
            {
                SR::Ring ring;
                uint32 const start = base + n * 13;
                SR::Event& event = Look(ring, bot, Cast(start), start);
                SR::Additions additions;
                additions.Expects = static_cast<ReactionExpects>(expects);
                SR::Add(ring, event, bot, PARAMS, additions, start);
                sum[expects] += event.DueMs - start;
            }

        // A thousandth for the rounding to whole ms
        Check(sum[1] < sum[0] && (sum[1] + sum[2]) / 2.0 >= sum[0] * 0.999,
              "a mixing enemy is answered sooner for expecting, end " + std::to_string(end));
        loss[end] = sum[2] / sum[0] - 1.0;
    }

    Check(loss[0] >= 2.0 * loss[1], "a wrong expectation costs a weak bot less than twice a strong one's loss");
}

// The additions move the due time by their price and their penalties, once
void RunAdditions()
{
    unsigned wrong = 0;
    for (uint8 skill : {uint8(0), uint8(1), uint8(50), uint8(99)})
        for (uint32 n = 0; n < 3000; ++n)
        {
            SR::Bot const bot = MakeBot(skill, n + 1);
            uint32 const others = n % 5;
            SR::Additions additions;
            additions.Category = 2;
            additions.Options = n % 12;
            additions.LoadTop = n % 7 < 3;
            additions.Ease = static_cast<ReactionEase>(n % 4);
            additions.Behind = n % 2;
            additions.Expects = static_cast<ReactionExpects>(n % 11 % 3);
            additions.Thinks = n % 3 != 0;
            additions.Depth = n % 3 == 1 ? ReactionThinkDepth::Deep : ReactionThinkDepth::Shortcut;

            SR::Ring ring;
            for (uint64 unit = 1; unit <= others; ++unit)
                Look(ring, bot, Cast(base, SHEEP, unit), base);

            if (n % 13 < 6)
                ring.Focus = {1, base - 500};

            SR::Event& event = Look(ring, bot, Cast(base), base);
            uint32 const bare = event.DueMs;
            SR::Add(ring, event, bot, PARAMS, additions, base);
            uint32 const due = event.DueMs;
            SR::Add(ring, event, bot, PARAMS, additions, base + 10);
            wrong += event.DueMs != due;

            wrong += event.Load != std::min(others, PARAMS.Load.MaxEvents) || event.Behind != additions.Behind ||
                     event.Switched != (n % 13 < 6);

            uint32 const saved =
                event.Type == ReactionType::Anticipated
                    ? event.DrawMs - AnticipatedMs(event.DrawMs, bot.Types.AnticipateShare, PARAMS.MinMs)
                    : 0;
            uint32 const lost = event.Type == ReactionType::Misled ? MisledMs(event.DrawMs, bot.Types.WrongShare) : 0;
            uint32 const low = event.CostMs + lost + (event.Behind ? PARAMS.BehindMinMs : 0) +
                               (event.Switched ? PARAMS.SwitchMinMs : 0);
            uint32 const high = event.CostMs + lost + (event.Behind ? PARAMS.BehindMaxMs : 0) +
                                (event.Switched ? PARAMS.SwitchMaxMs : 0);
            uint32 const moved = due - bare + saved;
            wrong += moved < low || moved > high;
        }

    Check(wrong == 0, "additions: wrong " + std::to_string(wrong));

    // The focus follows the first pass only, and an answer without a category leaves it alone
    SR::Bot const bot = MakeBot(99);
    SR::Ring ring;
    SR::Event& event = Look(ring, bot, Cast(base), base);
    SR::Additions additions;
    additions.Category = 4;
    SR::Add(ring, event, bot, PARAMS, additions, base);
    Check(!SR::Passes(ring, event, base) && ring.Focus.Category == 0, "focus before the pass");
    uint32 const due = event.DueMs;
    Check(SR::Passes(ring, event, due) && ring.Focus.Category == 4 && ring.Focus.AtMs == due, "focus at the pass");
    Check(SR::Passes(ring, event, due + 400) && ring.Focus.AtMs == due, "focus held by asking again");
    SR::Ring unpriced;
    SR::Event& answered = Look(unpriced, bot, Cast(base), base);
    uint32 const bare = answered.DueMs;
    SR::Passes(unpriced, answered, bare);
    additions.Behind = true;
    SR::Add(unpriced, answered, bot, PARAMS, additions, bare);
    Check(answered.DueMs == bare && SR::Passes(unpriced, answered, bare), "a price after the answer takes it back");
    SR::Event& hit = Look(ring, bot, {SR::Kind::Hit, 77, 0, due}, due);
    Check(SR::Passes(ring, hit, hit.DueMs) && ring.Focus.Category == 4, "an answer without a category moves the focus");
}

// What has no visible start: one event while the bot keeps looking, another after a quiet gap
void RunFirstLook()
{
    SR::Bot const bot = MakeBot(50);
    for (SR::Kind kind : {SR::Kind::Hit, SR::Kind::BetterTarget, SR::Kind::Control, SR::Kind::Danger})
    {
        SR::Ring ring;
        SR::Event& first = Look(ring, bot, {kind, CASTER, 0, base}, base);
        uint32 const due = first.DueMs;
        uint32 now = base;
        unsigned other = 0;
        for (int look = 0; look < 10; ++look)
        {
            now += SR::QuietGapMs;
            SR::Event& again = Look(ring, bot, {kind, CASTER, 0, now}, now);
            other += &again != &first || again.DueMs != due || again.AtMs != base;
        }

        Check(other == 0 && due == base + TRANSIT + first.DrawMs, "looked at all along: another event");
        now += SR::QuietGapMs + 1;
        Check(!SR::Passes(ring, first, now), "over after the quiet gap, still passes");
        uint32 const drawn = first.DrawMs;
        SR::Event& next = Look(ring, bot, {kind, CASTER, 0, now}, now);
        Check(next.AtMs == now && !next.Answered && next.DrawMs != drawn, "no new event after the quiet gap");
        SR::Event& unit = Look(ring, bot, {kind, CASTER + 1, 0, now}, now);
        Check(unit.AtMs == now && SR::OpenEvents(ring, now) == 2, "another unit is not another event");
    }

    // Dated from the moment it happened if the bot knows it, from the look if it does not (no start given)
    SR::Ring ring;
    uint32 const hitAt = base + 5000;
    Check(Look(ring, bot, {SR::Kind::Hit, 1, 0, hitAt}, hitAt + 70).AtMs == hitAt, "a hit is dated from the hit");
    Check(Look(ring, bot, {SR::Kind::Hit, 2, 0, hitAt + 71}, hitAt + 70).AtMs == hitAt + 70,
          "dated ahead of the clock");
    SR::Key unknown;
    unknown.Type = SR::Kind::Danger;
    unknown.StartMs = hitAt - 60000;
    SR::Event& first = Look(ring, bot, unknown, hitAt);
    uint32 const draw = first.DrawMs;
    Check(first.AtMs == hitAt, "no known moment: the look");
    Check(Look(ring, bot, unknown, hitAt + 9000).DrawMs != draw, "no known moment: each event its own draw");
}

// The identity tells two casts of a spell apart that the start cannot, and keeps a refreshed aura one event
void RunIdentity()
{
    SR::Bot const bot = MakeBot(50);
    auto const with = [](SR::Key key, uint32 identity)
    {
        key.Identity = identity;
        return key;
    };

    // Begun again 100 ms (as good as the same start) and 800 ms (as a pushback) after the first
    for (uint32 later : {100u, 800u})
    {
        SR::Ring ring;
        SR::Event& first = Look(ring, bot, with(Cast(base), 7), base + 20);
        uint32 const due = first.DueMs;
        uint32 const now = base + later + 20;
        SR::Event& second = Look(ring, bot, with(Cast(base + later), 8), now);
        Check(second.AtMs == base + later && SR::OpenEvents(ring, now) == 1 && !second.Answered,
              "another identity: not a new event");
        Check(second.DueMs == base + later + TRANSIT + second.DrawMs && second.DueMs != due,
              "another identity: not its own draw");

        for (uint32 identity : {0u, 7u})
        {
            SR::Ring known;
            SR::Event& before = Look(known, bot, with(Cast(base), 7), base + 20);
            SR::Event& after = Look(known, bot, with(Cast(base + later), identity), now);
            SR::Ring plain;
            Look(plain, bot, Cast(base), base + 20);
            SR::Event& dated = Look(plain, bot, Cast(base + later), now);
            Check(&before == &after && after.DueMs == dated.DueMs && after.FloorMs == dated.FloorMs &&
                      after.What.Identity == 7,
                  "the same or no identity: not the rules of the dates");
        }
    }

    SR::Ring named;
    SR::Ring plain;
    SR::Event& event = Look(named, bot, with(Cast(base), 7), base);
    Check(event.DueMs == Look(plain, bot, Cast(base), base).DueMs && event.What.Identity == 7,
          "the identity is part of the draw");
    SR::Event& late = Look(plain, bot, with(Cast(base), 9), base + 50);
    Check(late.What.Identity == 9 && SR::OpenEvents(plain, base + 50) == 1, "an identity learnt later is not kept");
    Check(Look(plain, bot, with(Cast(base + 60), 10), base + 100).AtMs == base + 60, "one learnt later tells nothing");

    // Refreshed every 300 ms, faster than any answer: one event, and the answer goes out. Dispelled and put on again:
    // a new one
    for (SR::Kind kind : {SR::Kind::Aura, SR::Kind::Ground})
    {
        SR::Ring ring;
        uint32 now = base;
        uint32 const due = Look(ring, bot, {kind, FRIEND, SHEEP, base, 5}, now).DueMs;
        bool passed = false;
        while (!passed && now - base < 20000)
        {
            now += 100;
            uint32 const refreshed = now - (now - base) % 300;
            passed = SR::Passes(ring, Look(ring, bot, {kind, FRIEND, SHEEP, refreshed, 5}, now), now);
        }

        Check(passed && now - due < 100, "a refreshed aura puts its answer off");
        SR::Event& again = Look(ring, bot, {kind, FRIEND, SHEEP, now + 400, 6}, now + 500);
        Check(again.AtMs == now + 400 && !again.Answered, "another aura of the spell: the old answer");
    }
}

// The bot's own cast is no quiet gap; one trouble seen in two ways is one event
void RunLooks()
{
    SR::Bot const bot = MakeBot(1);
    SR::Key const danger{SR::Kind::Danger, 0, 7, base};
    SR::Ring ring;
    SR::Event& event = Look(ring, bot, danger, base);
    uint32 const due = event.DueMs;
    SR::Event& cast = Look(ring, bot, Cast(base), base);
    uint32 const back = base + 6000;
    SR::Away(ring, base, back);
    Check(event.LastLookMs == back - 1 && cast.LastLookMs == base, "the own cast: the wrong events are kept");
    SR::Event& after = Look(ring, bot, {SR::Kind::Danger, 0, 7, back + 50}, back + 50);
    Check(&after == &event && after.DueMs == due && SR::Passes(ring, after, SR::Later(due, back + 50)),
          "the own cast ends an event");
    SR::Ring idle;
    SR::Event& gone = Look(idle, bot, danger, base);
    SR::Away(idle, base + SR::QuietGapMs + 1, base + 9000);
    Check(gone.LastLookMs == base, "an event over before the cast is kept");
    SR::Away(idle, base, base + SR::AwayMaxMs + 1);
    Check(gone.LastLookMs == base, "a long rest keeps an event");

    // Cast after cast: what the bot looks at in each check between them goes on, what it does not is over after two
    for (uint32 castMs : {1500u, 2500u, 3000u, 8000u})
        for (bool looks : {true, false})
        {
            SR::Ring chain;
            SR::Event& kept = Look(chain, bot, danger, base);
            uint32 at = base;
            for (unsigned casts = 0; casts < 6; ++casts)
            {
                SR::Away(chain, at, at + castMs);
                at += castMs;
                if (looks)
                    Look(chain, bot, {SR::Kind::Danger, 0, 7, at}, at);
                if (looks || casts == 0)
                    Check(SR::Lasts(kept, at), "cast after cast: over too soon");
            }

            Check(SR::Lasts(kept, at) == looks, "cast after cast: " + std::to_string(castMs));
        }

    // Answered and not looked at in the check before the wait: the next danger has its own reaction
    SR::Ring answered;
    SR::Event& old = Look(answered, bot, danger, base);
    Check(SR::Passes(answered, old, old.DueMs), "the first danger's answer");
    uint32 const seenAt = old.DueMs;
    Look(answered, bot, {SR::Kind::Danger, 0, 7, seenAt}, seenAt);
    SR::Away(answered, seenAt, seenAt + 5000);
    Check(SR::Lasts(old, seenAt + 5000), "answered, looked at before the wait: over too soon");
    SR::Away(answered, seenAt + 5000, seenAt + 10000);
    SR::Event& next = Look(answered, bot, {SR::Kind::Danger, 0, 7, seenAt + 10000}, seenAt + 10000);
    Check(!SR::Passes(answered, next, seenAt + 10000), "an old answer passes for a new danger at once");

    // The threat hold's question (ThreatStrategy.cpp): the line's event is dated from when it was crossed. One that
    // stands on is the same event however often it is asked, one crossed again has its own reaction after any pause
    SR::Bot const best = MakeBot(99);
    SR::Ring threat;
    SR::Key const line{SR::Kind::Danger, FRIEND, 102, base};
    auto const crossed = [&](uint32 sinceMs, uint32 now) -> SR::Event&
    {
        SR::Key const key{SR::Kind::Danger, FRIEND, 102, sinceMs};
        SR::Anew(threat, key);
        return Look(threat, best, key, now);
    };
    SR::Event& standing = crossed(base, base + 300);
    uint32 const standingDue = standing.DueMs;
    Check(standing.AtMs == base && &crossed(base, base + 900) == &standing && standing.DueMs == standingDue,
          "a line that stands on is asked again: another event");
    Check(SR::Passes(threat, standing, SR::Later(standingDue, base + 900)), "the line's answer");
    uint32 const again = base + 1300;
    SR::Event& anew = crossed(again, again + 100);
    Check(anew.AtMs == again && !SR::Passes(threat, anew, again + 100),
          "a line crossed again passes with the old answer");
    SR::Event& stood = crossed(again, again + REACTION_MAX_STAMP_AGE_MS + 100);
    Check(&stood == &anew && anew.AtMs == again, "a line that stands long begins anew");
    SR::Ring evicted;
    Check(Look(evicted, best, line, base + 900).DueMs == standingDue, "the same line after an eviction: another draw");

    // What a surprise made the bot look at is dated from the surprise, and no further back than the look it waited for
    Check(SR::FirstLook(0, SOONEST, base + 5000) == base + 5000, "a first look without a surprise is dated from now");
    uint32 const hit = base ? base : 1;
    Check(SR::FirstLook(hit, SOONEST, hit + SOONEST) == hit && SR::FirstLook(hit, SOONEST, hit + 5) == hit,
          "the look after a surprise is a wait before the reaction");
    Check(
        SR::FirstLook(hit, SOONEST, hit + 2000) == hit + 2000 - SOONEST && SR::FirstLook(hit, 0, hit + 30) == hit + 30,
        "a first look is dated from before the wait for it");
    SR::Ring surprised;
    uint32 const seenMs = hit + SOONEST;
    SR::Event const& own = Look(surprised, best, {SR::Kind::Danger, 0, 7, SR::FirstLook(hit, SOONEST, seenMs)}, seenMs);
    Check(own.AtMs == hit && !SR::Before(own.DueMs, seenMs), "an answer after a surprise waits twice, or not at all");

    // The slowest regular check outside matches, 1,000 ms at skill 1's stretch of 3 and the stagger: still one event
    SR::Ring slow;
    SR::Event& first = Look(slow, bot, danger, base);
    uint32 const slowDue = first.DueMs;
    uint32 look = base;
    while (SR::Before(look, slowDue))
        look += 3200;
    for (uint32 now = base + 3200; !SR::Before(look, now); now += 3200)
        Look(slow, bot, {SR::Kind::Danger, 0, 7, now}, now);
    Check(first.DueMs == slowDue && SR::Passes(slow, first, look), "a slow check: the answer is put off for good");

    SR::Ring trouble;
    Check(!SR::Underway(trouble, SR::Kind::Danger, 0, base), "an empty ring names an event");
    SR::Event& seen = Look(trouble, bot, danger, base);
    Check(SR::Underway(trouble, SR::Kind::Danger, 7, base + 100) == &seen &&
              !SR::Underway(trouble, SR::Kind::Danger, 8, base + 100) &&
              !SR::Underway(trouble, SR::Kind::Danger, 7, base + SR::QuietGapMs + 1),
          "underway: the id or the quiet gap");
    SR::Event& ground = Look(trouble, bot, {SR::Kind::Ground, CASTER, SHEEP, base}, base + 100);
    Check(SR::Underway(trouble, SR::Kind::Ground, 0, base + 200) == &ground &&
              !SR::Underway(trouble, SR::Kind::Ground, 0, base + 101 + SR::QuietGapMs),
          "underway: an effect without a caster or an id");
    SR::Look(ground, base + 3000);
    Check(SR::Underway(trouble, SR::Kind::Ground, 0, base + 5000) == &ground, "looked at again: over");

    // awareness-8 BA5: one danger draws one reaction, also when its escape is cut and begins again
    SR::Ring cut;
    SR::Event& danger1 = Look(cut, bot, danger, base);
    uint32 const drawnDue = danger1.DueMs;
    uint32 lookMs = base;
    for (; SR::Before(lookMs, drawnDue); lookMs += 200)
        SR::Look(danger1, lookMs);
    Check(SR::Passes(cut, danger1, lookMs), "the answer to a danger never comes");
    SR::Look(danger1, lookMs);
    uint32 const againMs = lookMs + 3000;  // the escape was cut, the stop's second over, and the danger is there still
    SR::Event* const still = SR::Underway(cut, SR::Kind::Danger, 7, againMs);
    Check(still == &danger1 && still->DueMs == drawnDue && SR::Passes(cut, *still, againMs),
          "an escape that was cut waits for a second reaction to the same danger");

    Check(SR::HealthBand(100.0f) == 10 && SR::HealthBand(99.9f) == 9 && SR::HealthBand(0.5f) == 0 &&
              SR::HealthBand(120.0f) == 10,
          "health bands");
}

// An aura put on again is a new event; one that was there at the last look is none
void RunAuras()
{
    SR::Bot const bot = MakeBot(50);
    for (SR::Kind kind : {SR::Kind::Aura, SR::Kind::Ground})
    {
        SR::Ring ring;
        SR::Event& first = Look(ring, bot, {kind, FRIEND, SHEEP, base}, base + 30);
        Look(ring, bot, {kind, FRIEND, SHEEP, base}, base + 400);
        SR::Event& elder = Look(ring, bot, {kind, FRIEND, SHEEP, base - 2000}, base + 500);
        Check(&elder == &first && elder.AtMs == base, "the same spell of another caster, there all along");
        SR::Event& again = Look(ring, bot, {kind, FRIEND, SHEEP, base + 600}, base + 650);
        Check(again.AtMs == base + 600 && SR::OpenEvents(ring, base + 650) == 1, "put on again: not a new event");
        SR::Event& other = Look(ring, bot, {kind, FRIEND, BOLT, base + 640}, base + 650);
        Check(other.AtMs == base + 640 && SR::OpenEvents(ring, base + 650) == 2, "another spell: not its own event");

        // Off and on again between two looks, dated by the tick to just before the last one
        SR::Ring dispelled;
        SR::Event& taken = Look(dispelled, bot, {kind, FRIEND, SHEEP, base}, base + 2000);
        Check(SR::Passes(dispelled, taken, SR::Later(taken.DueMs, base + 2000)), "an aura answered");
        SR::Key const renewed{kind, FRIEND, SHEEP, base + 1990};
        SR::Event& fresh = Look(dispelled, bot, renewed, base + 2050);
        Check(fresh.AtMs == base + 1990 && !fresh.Answered, "put on again at once: the old answer");

        // Gone (off, or run out): no answer any more
        uint32 const due = other.DueMs;
        SR::Ended(other, bot, PARAMS, base + 700, base + 700);
        Check(!SR::Passes(ring, other, SR::Later(due, base + 700)), "an answer to what is gone");
    }
}

// A friend's health: falling on is the same trouble, before the answer and after it, as long as the bot watches the
// patient; recovering is none
void RunFriendHealth()
{
    auto const band = [](uint32 id, uint32 startMs) { return SR::Key{SR::Kind::FriendHealth, FRIEND, id, startMs}; };
    unsigned wrong = 0;
    for (uint64 guid = 1; guid <= 300; ++guid)
    {
        SR::Bot const bot = MakeBot(guid % 2 ? 1 : 99, guid);
        SR::Ring ring;
        SR::Event& event = Look(ring, bot, band(8, base), base + 20);
        uint32 due = event.DueMs;
        // A band every 100 ms: the answer comes in time, and no sooner than a human could take in the last fall
        for (uint32 fall = 1; fall <= 4; ++fall)
        {
            uint32 const at = base + fall * 100;
            if (SR::Passes(ring, event, at + 20))
                break;

            SR::Event& lower = Look(ring, bot, band(8 - fall, at), at + 20);
            due = SR::Later(due, at + SOONEST);
            wrong += &lower != &event || lower.DueMs != due || SR::OpenEvents(ring, at + 20) != 1;
        }

        due = event.DueMs;
        uint32 const seen = event.SeenId;
        for (uint32 now = event.LastLookMs; SR::Before(now, due); now += 500)
            wrong += &Look(ring, bot, band(seen, base), now) != &event || event.DueMs != due;

        wrong += !SR::Passes(ring, event, due);
        SR::Event& better = Look(ring, bot, band(seen + 2, due + 500), due + 500);
        wrong += &better != &event || !SR::Passes(ring, better, due + 500);
        SR::Event& worse = Look(ring, bot, band(0, due + 900), due + 900);
        wrong += &worse != &event || !SR::Passes(ring, worse, due + 900);
        // Watched, it stays the same far past the quiet gap, through falls and recoveries
        uint32 watched = due + 900;
        for (uint32 look = 1; look <= 6; ++look)
        {
            watched += SR::QuietGapMs;
            SR::Event& still = Look(ring, bot, band(look % 2 ? 7 : 1, watched), watched);
            wrong += &still != &event || !SR::Passes(ring, still, watched);
        }

        // Another patient costs its own reaction meanwhile
        SR::Event& second = Look(ring, bot, SR::Key{SR::Kind::FriendHealth, FRIEND + 1, 3, watched}, watched);
        wrong += &second == &event || second.Answered || SR::Passes(ring, second, watched);
        wrong += second.DueMs != watched + TRANSIT + second.DrawMs;

        // Not looked at for longer than the quiet gap, it is a new trouble with its own reaction
        uint32 const later = watched + SR::QuietGapMs + 1;
        SR::Event& anew = Look(ring, bot, band(0, later), later);
        wrong += anew.AtMs != later || anew.Answered || SR::Passes(ring, anew, later);
        wrong += anew.DueMs != later + TRANSIT + anew.DrawMs;
    }

    Check(wrong == 0, "a friend's health: wrong " + std::to_string(wrong));

    // Wavering over a band's edge does not put the answer off
    SR::Bot const bot = MakeBot(99);
    SR::Ring ring;
    uint32 now = base;
    uint32 const due = Look(ring, bot, band(4, now), now).DueMs;
    for (uint32 look = 1; SR::Before(now, due); ++look)
    {
        now += 100;
        Look(ring, bot, band(4 + look % 2, now), now);
    }

    Check(SR::Passes(ring, *SR::Latest(ring, SR::Kind::FriendHealth, FRIEND), now), "health wavering over an edge");
}

// Sixteen events; the seventeenth takes the place of the oldest that is done with, else of the oldest
void RunFullRing()
{
    SR::Bot const bot = MakeBot(50);
    auto const fill = [&bot](SR::Ring& ring)
    {
        for (uint32 n = 0; n < SR::RingSize; ++n)
            Look(ring, bot, Cast(base + n * 10, BOLT, 100 + n), base + n * 10);
    };
    auto const has = [](SR::Ring& ring, uint64 unit) { return SR::Latest(ring, SR::Kind::Cast, unit) != nullptr; };
    uint32 const now = base + 2000;

    SR::Ring ring;
    fill(ring);
    Look(ring, bot, Cast(now), now);
    Check(!has(ring, 100) && has(ring, 101) && has(ring, CASTER), "full ring: the oldest goes");

    SR::Ring answered;
    fill(answered);
    for (uint64 unit : {110ULL, 105ULL, 107ULL})
        Check(SR::Passes(answered, *SR::Latest(answered, SR::Kind::Cast, unit), base + 60000), "answered");

    for (uint64 unit : {105ULL, 107ULL, 110ULL, 100ULL})
    {
        Check(has(answered, unit), "full ring: gone too soon");
        Look(answered, bot, Cast(now + unit * 5, BOLT, 1000 + unit), now);
        Check(!has(answered, unit), "full ring: the oldest answered event first " + std::to_string(unit));
    }

    // An ended bar whose press may still go out stays, one that ran out goes
    SR::Ring ended;
    fill(ended);
    SR::Event& late = *SR::Latest(ended, SR::Kind::Cast, 100);
    SR::Ended(late, bot, PARAMS, late.DueMs, late.DueMs + 5000);
    uint32 const at = late.DueMs;
    SR::Event& over = *SR::Latest(ended, SR::Kind::Cast, 109);
    SR::Ended(over, bot, PARAMS, base + 1000, base + 1000);
    Look(ended, bot, Cast(at), at);
    Check(has(ended, 100) && !has(ended, 109), "full ring: an ended bar");

    // Pushed out and seen again: the same draw
    SR::Event& back = Look(ring, bot, Cast(base, BOLT, 100), now + 10);
    Check(back.AtMs == base && back.DrawMs == SR::DrawMs(bot, PARAMS, Cast(base, BOLT, 100)), "full ring: seen again");
}

// The timer names the earliest due time ahead; skipping, making due and the question asked at intervals
void RunTimer()
{
    SR::Bot bot = MakeBot(50);
    bot.Types.LoadMissPercentPerEvent = 0;
    SR::Ring ring;
    Check(SR::NextDue(ring, base) == UINT32_MAX && !SR::DueEvent(ring, SR::Kind::Cast, base), "an empty ring");
    Check(SR::Latest(ring, SR::Kind::Cast, 0) == nullptr && SR::LatePick(ring, base) == nullptr,
          "an empty ring's events");

    uint32 first = UINT32_MAX;
    uint32 last = 0;
    for (uint64 unit = 1; unit <= 5; ++unit)
    {
        uint32 const due = SR::DueInMs(Look(ring, bot, Cast(base, BOLT, unit), base), base);
        first = std::min(first, due);
        last = std::max(last, due);
    }

    Check(SR::NextDue(ring, base) == first, "the earliest due time");
    {
        SR::Ring kicks;
        SR::Event& cast = Look(kicks, bot, Cast(base), base);
        uint32 const due = SR::Due(cast);
        Check(!SR::KickWaits(kicks, due + 10), "a cast nobody picked: no kick waits");
        SR::Pick(cast, due + 1000);
        Check(!SR::KickWaits(kicks, due - 1) && SR::KickWaits(kicks, due) && SR::KickWaits(kicks, due + 900),
              "a picked cast: the kick waits from its due time on");
        // Nobody tells the bot of a bar that ran its time
        Check(!SR::KickWaits(kicks, due + 1000) && !SR::KickWaits(kicks, due + 60000),
              "a kick waits for a bar that has run out");
        SR::Pick(cast, due + 1500);
        Check(SR::KickWaits(kicks, due + 1400), "a bar pushed back runs longer");
        SR::Event pressed = cast;
        SR::Press(cast);
        Check(!SR::KickWaits(kicks, due + 10), "the kick is out");
        cast = pressed;
        SR::Ended(cast, bot, PARAMS, due + 20, due + 500);
        Check(!SR::KickWaits(kicks, due + 30), "the bar is gone");
    }

    uint32 now = base;
    unsigned wakes = 0;
    for (uint32 next = SR::NextDue(ring, now); next != UINT32_MAX; next = SR::NextDue(ring, now))
    {
        Check(next > 0, "a timer that does not rest");
        now += next;
        ++wakes;
    }

    Check(wakes == 5 && now == base + last, "one wake per event: " + std::to_string(wakes));

    SR::Event& skipped = *SR::Latest(ring, SR::Kind::Cast, 2);
    SR::Skip(skipped);
    Check(SR::OpenEvents(ring, base) == 4 && SR::OpenEvents(ring, now) == 0,
          "one skipped or due, answered or not, occupies the bot no more");
    Check(!SR::Passes(ring, Look(ring, bot, Cast(base, BOLT, 2), now), now), "skipped");

    // A due time beyond the quiet gap: a look before it, and looks that come when the timer says let the answer go in
    // the tick it is due, whatever the length
    SR::Bot const slow = MakeBot(1, 4711, 100);
    for (SR::Kind kind : {SR::Kind::Danger, SR::Kind::Control, SR::Kind::BetterTarget})
        for (uint64 unit = 1; unit <= 200; ++unit)
        {
            SR::Ring sleeper;
            uint32 const firstDue = Look(sleeper, slow, {kind, unit, 7, base}, base).DueMs;
            uint32 at = base;
            unsigned looks = 0;
            while (SR::Before(at, firstDue) && looks < 50)
            {
                uint32 const next = SR::NextDue(sleeper, at);
                if (next == UINT32_MAX)
                    break;

                at += next + (SR::Before(at + next, firstDue) ? 60 : 0);
                Look(sleeper, slow, {kind, unit, 7, at}, at);
                ++looks;
            }

            Check(!SR::Before(at, firstDue) && at - firstDue <= 60 &&
                      SR::Passes(sleeper, Look(sleeper, slow, {kind, unit, 7, at}, at), at),
                  "woken for a look before the gap and at the due time");
        }

    SR::Ring lost;
    uint64 far = 1;
    while (SR::DueInMs(Look(lost, slow, {SR::Kind::Danger, far, 7, base}, base), base) <= SR::QuietGapMs)
    {
        lost = SR::Ring();
        ++far;
    }

    Check(SR::NextDue(lost, base) == SR::QuietGapMs - SR::LateLookMs &&
              SR::NextDue(lost, base + SR::QuietGapMs - SR::LateLookMs) == UINT32_MAX,
          "no wake for what goes quiet");

    // An aura is due: ask at once, also after the answer may go (the global cooldown); gone or long due: not any more
    SR::Key const aura{SR::Kind::Aura, FRIEND, SHEEP, base};
    SR::Ring cure;
    SR::Event& debuff = Look(cure, bot, aura, base);
    uint32 const due = debuff.DueMs;
    Check(!SR::DueEvent(cure, SR::Kind::Aura, due - 1) && SR::DueEvent(cure, SR::Kind::Aura, due) &&
              !SR::DueEvent(cure, SR::Kind::Cast, due),
          "an aura due");
    Check(!SR::DueEvent(cure, SR::Kind::Aura, due + SR::QuietGapMs + 1), "an aura long due");
    SR::Ring late;
    uint32 const lateDue = Look(late, slow, aura, base).DueMs;
    Check(SR::NextDue(late, base) == lateDue - base && SR::DueEvent(late, SR::Kind::Aura, lateDue),
          "an aura due long after the last look");
    SR::Ring gone = cure;
    SR::Ended(*SR::Latest(gone, SR::Kind::Aura, FRIEND), bot, PARAMS, due, due);
    Check(!SR::DueEvent(gone, SR::Kind::Aura, due), "an aura that is gone");
    Check(SR::Passes(cure, debuff, due) && SR::DueEvent(cure, SR::Kind::Aura, due + 1000), "an answer that waits");
}
}  // namespace

int main()
{
    RunCurve();
    for (uint32 start : {100000u, 0xFFFFFF00u, 0xFFFFF800u, 0x7FFFFF00u})
    {
        base = start;
        RunDraws();
        RunRestart();
        RunBackToBack();
        RunPushback();
        RunMinimum();
        RunMiss();
        RunEndedBar();
        RunPrices();
        RunAdditions();
        RunExpectation();
        RunIdentity();
        RunLooks();
        RunFirstLook();
        RunAuras();
        RunFriendHealth();
        RunFullRing();
        RunTimer();
    }

    std::printf("skill-reaction selftest: %u passed, %u failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
