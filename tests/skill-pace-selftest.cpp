/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the pace of a bot's presses (src/Bot/Skill/Pace.h): the draw, the wish and its end, the mash gap,
// and whole fights with the kinds of rotation the classes have, played in the engine's order with and without the rule.
// Everything that reads the clock runs at four times, two of them just before getMSTime() wraps.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "BotEvents.h"
#include "Pace.h"

namespace
{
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

bool Within(double value, double expected, double share) { return std::fabs(value - expected) <= share * expected; }

constexpr uint64 GUID = 4711;
constexpr uint8 COMBAT = 0;
constexpr uint8 REACTION = 1;
constexpr uint32 FILLER = 133;
constexpr uint32 PROC = 11366;
constexpr uint32 STRIKE = 6603;
constexpr uint32 THIRD = 2136;
Pace::Load const CALM;

Pace::Hesitation Who(uint8 skill, uint64 guid = GUID) { return Pace::ComputeHesitation(guid, skill, 1.0f); }

// A bot that holds every new button for about a second, for the cases that need a held one
Pace::Hesitation Holder()
{
    Pace::Hesitation holder;
    holder.Guid = GUID;
    holder.HeldShare = 1.0f;
    holder.HoldMu = std::log(1000.0f);
    return holder;
}

// The end of the gap after a cast's start, with a global cooldown of 1.5 s
constexpr uint32 FREE = 1500 + Pace::MashGapMs;

bool Ask(Pace::State& state, Pace::Hesitation const& who, uint32 id, float rank, uint32 now, bool cooldownOver = true)
{
    return Pace::Ask(state, who, id, rank, CALM, now, [cooldownOver] { return cooldownOver; });
}

// In a fight, the filler pressed just now
Pace::State Fighting(uint32 now)
{
    Pace::State state;
    Pace::BeginFight(state, now);
    Pace::BeginCheck(state, COMBAT, 0, now);
    Pace::Press(state, FILLER, 1.0f, now);
    Pace::BeginCheck(state, COMBAT, 0, now);
    return state;
}

bool IsWanted(Pace::State& state, uint32 id)
{
    Pace::Button const* const button = Pace::Find(state, id);
    return button && button->Wanted;
}

// The share held and the median hold, through the rule's own questions
void RunDraws()
{
    struct Row
    {
        uint8 skill;
        double share;
        double median;
    };

    for (Row const& row : {Row{1, 0.8, 700.0}, Row{50, 0.4, 350.0}, Row{99, 0.0, 0.0}, Row{0, 0.0, 0.0}})
    {
        constexpr uint32 DRAWS = 200000;
        std::vector<uint32> holds;
        for (uint32 n = 0; n < DRAWS; ++n)
        {
            // Bots, buttons and moments in turn
            uint32 const now = base + n * 37;
            uint32 const id = 100 + n % 50;
            Pace::State state;
            state.Opening = false;
            Pace::BeginCheck(state, COMBAT, 0, now);
            bool const goes = Ask(state, Who(row.skill, 1 + n % 400), id, 5.0f, now);
            uint32 const hold = Pace::DueFor(state, id, now) - now;
            if (goes != (hold == 0) || Pace::Press(state, id, 5.0f, now).HoldMs != hold)
                Check(false, "the answer, the due time and the press disagree");

            if (hold)
                holds.push_back(hold);
        }

        double const share = static_cast<double>(holds.size()) / DRAWS;
        double median = 0.0;
        if (!holds.empty())
        {
            std::nth_element(holds.begin(), holds.begin() + holds.size() / 2, holds.end());
            median = holds[holds.size() / 2];
        }

        std::printf("skill %2u: held %.2f %% (%.0f), median hold %.0f ms (%.0f)\n", row.skill, 100.0 * share,
                    100.0 * row.share, median, row.median);
        std::string const skill = "skill " + std::to_string(row.skill);
        Check(std::fabs(share - row.share) <= 0.01, skill + ": share held " + std::to_string(share));
        Check(Within(median, row.median, 0.03), skill + ": median hold " + std::to_string(median));
    }

    // Neither the bot nor the button nor the moment alone decides, and load makes it more often and longer
    unsigned sameBot = 0;
    unsigned sameButton = 0;
    unsigned sameMoment = 0;
    unsigned heldCalm = 0;
    unsigned heldLoaded = 0;
    Pace::Hesitation const holder = Holder();
    for (uint32 n = 0; n < 1000; ++n)
    {
        uint32 const now = base + n;
        uint32 const hold = Pace::DrawHoldMs(holder, PROC, now, 1.0f);
        Pace::Hesitation other = holder;
        other.Guid = GUID + 1;
        sameBot += Pace::DrawHoldMs(other, PROC, now, 1.0f) == hold;
        sameButton += Pace::DrawHoldMs(holder, PROC + 1, now, 1.0f) == hold;
        sameMoment += Pace::DrawHoldMs(holder, PROC, now + 1, 1.0f) == hold;
        uint32 const calm = Pace::DrawHoldMs(Who(50), PROC, now, 1.0f);
        uint32 const loaded = Pace::DrawHoldMs(Who(50), PROC, now, 1.5f);
        heldCalm += calm != 0;
        heldLoaded += loaded != 0;
        if (calm && !Within(loaded, 1.5 * calm, 0.02))
            Check(false, "load does not hold longer");
    }

    Check(sameBot < 20 && sameButton < 20 && sameMoment < 20, "the draw misses the bot, the button or the moment");
    Check(heldLoaded > heldCalm * 5 / 4, "load does not hold more often");
    Check(Pace::BurdensOf(CALM) == 0 && Pace::BurdensOf({1, 100, false, 0}) == 0, "a duel is a burden");
    Check(Pace::BurdensOf({3, 20, true, 2}) == 6, "the burdens");
}

// One wish, one draw: asking again changes nothing, and the cooldown is asked for only where a wish could begin
void RunAsk()
{
    Pace::Hesitation const who = Holder();
    Pace::State state = Fighting(base);
    unsigned lookups = 0;
    auto const cooldown = [&lookups]
    {
        ++lookups;
        return true;
    };

    Check(!Pace::Ask(state, who, PROC, 9.0f, CALM, base, cooldown), "a held button goes at once");
    uint32 const due = Pace::DueFor(state, PROC, base);
    Check(due != base && Pace::NextDue(state, base) == due - base, "the hold's end is no timer");
    unsigned wrong = 0;
    for (uint32 now = base + 1; now != due + 300; ++now)
    {
        Pace::BeginCheck(state, COMBAT, 0, now);
        bool const goes = Pace::Ask(state, who, PROC, 9.0f, CALM, now, cooldown);
        wrong += goes != !Pace::Before(now, due) || Pace::DueFor(state, PROC, now) != Pace::Later(now, due);
        wrong += Pace::NextDue(state, now) != (Pace::Before(now, due) ? due - now : UINT32_MAX);
    }

    Check(wrong == 0, "asked again it answers differently " + std::to_string(wrong) + " times");
    Check(lookups == 1, "cooldown looked up " + std::to_string(lookups) + " times for one wish");

    Pace::Pressed const pressed = Pace::Press(state, PROC, 9.0f, due + 300);
    Check(pressed.New && pressed.HoldMs == due - base && pressed.WaitedMs == due + 300 - base,
          "what the press reports");
    Check(!IsWanted(state, PROC), "a press leaves its wish");

    // Familiar: at once, without a lookup, and no news
    Pace::BeginCheck(state, COMBAT, 0, due + 400);
    Check(Pace::Ask(state, who, PROC, 9.0f, CALM, due + 400, cooldown) && lookups == 1, "a familiar button");
    Check(!Pace::Press(state, PROC, 9.0f, due + 400).New, "a familiar button is new");

    // While it cools down there is no wish: it begins when the button is ready
    Pace::BeginCheck(state, COMBAT, 0, base + 20000);
    Check(Ask(state, who, THIRD, 9.0f, base + 20000, false) && !IsWanted(state, THIRD), "a wish while it cools down");
    Check(!Ask(state, who, THIRD, 9.0f, base + 21000) && Pace::Find(state, THIRD)->WantedMs == base + 21000,
          "the wish begins with the cooldown's end");

    // One that is held does not hold another: a familiar one, one not held, one with a hold of its own
    Pace::Press(state, FILLER, 1.0f, base + 21000);
    Pace::BeginCheck(state, COMBAT, 0, base + 21100);
    Check(!Ask(state, who, THIRD, 9.0f, base + 21100) && Ask(state, who, FILLER, 1.0f, base + 21100),
          "a held button holds a familiar one");
    Pace::Hesitation never = who;
    never.HeldShare = 1e-9f;
    Check(Ask(state, never, STRIKE, 5.0f, base + 21100), "a held button holds one that is not");
    uint32 const third = Pace::DueFor(state, THIRD, base + 21100);
    Ask(state, who, PROC + 1, 4.0f, base + 21100);
    Check(Pace::DueFor(state, THIRD, base + 21100) == third, "another's hold moves this one's");
    Check(Ask(state, who, THIRD, 9.0f, third), "two holds do not run side by side");
    Check(Pace::NextDue(state, base + 21100) ==
              std::min(third, Pace::DueFor(state, PROC + 1, base + 21100)) - (base + 21100),
          "the timer is not the first hold's end");

    // The bot settles on a held button
    uint32 const now = base + 21200;
    Pace::BeginCheck(state, COMBAT, 0, now);
    Pace::Release(state, PROC + 1, now);
    Check(Ask(state, who, PROC + 1, 4.0f, now) && Pace::Press(state, PROC + 1, 4.0f, now).HoldMs != 0,
          "a released button is held, or its draw is lost");

    // Spells and items with one number are two buttons
    Check(Pace::SpellButton(5512) != Pace::ItemButton(5512), "a spell and an item share a button");

    // Full ability and skill 99 hold nothing and look nothing up
    for (uint8 skill : {uint8(0), uint8(99)})
    {
        Pace::State calm = Fighting(base);
        lookups = 0;
        Check(Pace::Ask(calm, Who(skill), PROC, 9.0f, CALM, base, cooldown) && lookups == 0, "full ability hesitates");
    }
}

// What ends a wish: its press, a lower row pressed in a check that did not ask for it, a new fight; time only when
// nobody asked for it for longer than a cast or a control lasts
void RunWishEnds()
{
    Pace::Hesitation const who = Holder();
    Pace::State const start = [&who]
    {
        Pace::State state = Fighting(base);
        Ask(state, who, PROC, 9.0f, base);
        return state;
    }();
    uint32 const due = Pace::DueFor(start, PROC, base);

    Pace::State state = start;
    for (uint32 now = base; now != base + 60000; now += 3000)
    {
        Pace::BeginCheck(state, COMBAT, 0, now);
        Ask(state, who, PROC, 9.0f, now);
        Pace::Press(state, FILLER, 1.0f, now);
    }

    Check(IsWanted(state, PROC) && Pace::Find(state, PROC)->DueMs == due, "a filler pressed below ends the wish");

    state = start;
    uint32 const late = base + Pace::ForgottenMs;
    Pace::BeginCheck(state, COMBAT, 0, late);
    Pace::Press(state, THIRD, 12.0f, late);
    Pace::BeginCheck(state, COMBAT, 0, late);
    Check(IsWanted(state, PROC) && Ask(state, who, PROC, 9.0f, late), "a row above or a long cast ends the wish");
    Check(Ask(state, who, PROC, 9.0f, late + Pace::ForgottenMs), "it counts from the first ask, not from the last");

    // The reaction engine presses seldom and nothing lies below the lowest row: there a wish whose moment is over would
    // stay for the fight, and the button would go at once when it is wanted again
    for (uint8 engine : {COMBAT, REACTION})
    {
        state = Fighting(base);
        Pace::BeginCheck(state, engine, 0, base);
        Ask(state, who, PROC, 0.5f, base);
        for (uint32 now = base; now != base + 60000; now += 1500)
        {
            Pace::BeginCheck(state, COMBAT, 0, now);
            Pace::Press(state, FILLER, 1.0f, now);
        }

        Pace::State pressed = state;
        Check(!Pace::Press(pressed, PROC, 0.5f, base + 60000).New, "a press answers a wish long forgotten");
        Pace::BeginCheck(state, engine, 0, base + 60000);
        Check(Ask(state, who, PROC, 0.5f, base + 60000, false) && !Ask(state, who, PROC, 0.5f, base + 60000),
              "wanted again after a minute it keeps the old wish");
        Check(Pace::Find(state, PROC)->WantedMs == base + 60000, "the new wish begins at the old one's start");
    }

    state = start;
    Pace::BeginCheck(state, COMBAT, 0, base + FREE);
    Pace::Press(state, FILLER, 1.0f, base + FREE);
    Check(!IsWanted(state, PROC) && Pace::NextDue(state, base) == UINT32_MAX, "the pass came past it: still wanted");
    Pace::BeginCheck(state, COMBAT, 0, base + 3000);
    Check(!Ask(state, who, PROC, 9.0f, base + 3000), "wanted anew it keeps the old wish");

    // The ranks of the two engines do not compare
    state = start;
    Pace::BeginCheck(state, REACTION, 0, base + 100);
    Pace::Press(state, STRIKE, 2.0f, base + 100);
    Check(IsWanted(state, PROC), "a press of the other engine ends the wish");
    Ask(state, who, THIRD, 9.0f, base + 100);
    Pace::BeginCheck(state, COMBAT, 0, base + 200);
    Ask(state, who, PROC, 9.0f, base + 200);
    Pace::Press(state, FILLER, 1.0f, base + 200);
    Check(IsWanted(state, THIRD), "a press of the combat engine ends the reaction engine's wish");
    Pace::BeginCheck(state, REACTION, 0, base + 300);
    Pace::Press(state, STRIKE, 2.0f, base + 300);
    Check(!IsWanted(state, THIRD) && IsWanted(state, PROC), "the engine a wish belongs to");

    // On two rows it counts at the higher one
    state = start;
    Pace::BeginCheck(state, COMBAT, 0, base + 100);
    Ask(state, who, PROC, 9.0f, base + 100);
    Ask(state, who, PROC, 2.0f, base + 100);
    Pace::BeginCheck(state, COMBAT, 0, base + 200);
    Pace::Press(state, STRIKE, 5.0f, base + 200);
    Check(!IsWanted(state, PROC), "it counts at its lower row");

    state = start;
    Pace::BeginFight(state, base + 100);
    Check(!IsWanted(state, PROC) && Pace::NextDue(state, base) == UINT32_MAX, "a new fight keeps the wish");
}

// Familiar is what was pressed in the last 15 s, whatever fight that was; the first press of a fight is free
void RunFamiliar()
{
    Pace::Hesitation const who = Holder();
    for (bool newFight : {false, true})
        for (uint32 age : {14999u, 15001u})
        {
            Pace::State state = Fighting(base);
            if (newFight)
            {
                Pace::BeginFight(state, base + 14000);
                Pace::BeginCheck(state, COMBAT, 0, base + 14000);
                Check(Ask(state, who, PROC, 9.0f, base + 14000) && !IsWanted(state, PROC), "the first press is held");
                Pace::Press(state, STRIKE, 5.0f, base + 14000);
            }

            Pace::BeginCheck(state, COMBAT, 0, base + age);
            Check(Ask(state, who, FILLER, 1.0f, base + age) == (age < 15000),
                  "familiar after " + std::to_string(age) + " ms" + (newFight ? " in the next fight" : ""));
        }

    // What goes beside the global cooldown before the opener (a trinket) leaves the opening free, for itself too
    {
        Pace::State state;
        Pace::BeginFight(state, base);
        Pace::BeginCheck(state, COMBAT, 0, base);
        Check(Ask(state, who, THIRD, 9.0f, base), "a trinket before the opener is held");
        Pace::Press(state, THIRD, 9.0f, base, false);
        Pace::BeginCheck(state, COMBAT, 0, base);
        Check(Ask(state, who, PROC, 8.0f, base) && !IsWanted(state, PROC), "a trinket takes the opener's place");
        Pace::Press(state, PROC, 8.0f, base);
        Check(!Ask(state, who, STRIKE, 7.0f, base), "the second press on the global cooldown is free");
        Check(Ask(state, who, THIRD, 9.0f, base + 100), "a trinket pressed in the opening is not familiar");
        Pace::Press(state, STRIKE, 7.0f, base + 1600, false);
        Check(!Ask(state, who, PROC + 1, 7.0f, base + 1600), "a press beside the cooldown opens the fight again");
    }

    // More buttons than slots: none is lost that is wanted, the oldest press goes first, and when all are wanted
    // another one is not held
    Pace::State state = Fighting(base);
    uint32 const last = 1000 + static_cast<uint32>(Pace::MaxButtons);
    for (uint32 id = 1000; id < last; ++id)
        Pace::Press(state, id, 1.0f, base + id - 1000);

    Check(Pace::Find(state, FILLER) == nullptr && Pace::Find(state, 1001) && Pace::Find(state, last - 1) &&
              state.Count == Pace::MaxButtons,
          "the oldest press goes first");
    // The slot's next button starts anew: when its wish ends it is as new as before
    uint32 const now = base + 100;
    Pace::BeginCheck(state, COMBAT, 0, now);
    Ask(state, who, PROC, 9.0f, now);
    Pace::BeginCheck(state, COMBAT, 0, now);
    Pace::Press(state, last - 1, 1.0f, now);
    Check(!IsWanted(state, PROC) && !Ask(state, who, PROC, 9.0f, now), "a button takes over what its slot knew");
    Pace::BeginFight(state, base + 100000);
    Check(state.Count == 0, "a fight keeps what is no longer familiar");
    state.Opening = false;
    Pace::BeginCheck(state, COMBAT, 0, base);
    for (uint32 id = 1000; id < last; ++id)
        Ask(state, who, id, 9.0f, base);

    Check(state.Count == Pace::MaxButtons && Ask(state, who, last, 9.0f, base), "no slot is left: held");
    Pace::Press(state, last, 9.0f, base);
    Check(IsWanted(state, 1000) && IsWanted(state, last - 1), "a wish lost its slot");

    // And one long forgotten holds none
    Pace::Press(state, FILLER, 9.0f, base + 2 * Pace::ForgottenMs);
    Check(Pace::Find(state, FILLER) != nullptr, "a forgotten wish keeps its slot");

    // The slot of a wish that ended is taken before that of a familiar button
    state = Fighting(base);
    Ask(state, who, PROC, 9.0f, base);
    Pace::BeginCheck(state, COMBAT, 0, base + 100);
    Pace::Press(state, FILLER, 1.0f, base + 100);
    Pace::Press(state, STRIKE, 1.0f, base + 300);
    Check(Pace::Find(state, FILLER) && !Pace::Find(state, PROC), "a familiar button lost its slot to a new one");

    // Slots do not pile up over a long fight with ever new buttons
    state = Fighting(base);
    for (uint32 n = 0; n < 1000; ++n)
        Pace::Press(state, 1000 + n, 1.0f, base + n * 1500);

    Check(state.Count <= 12, "slots in use after 1000 buttons: " + std::to_string(state.Count));
}

// The gap after the bot is free; what is due waits for the later of the two only
void RunGap()
{
    Check(Pace::MashGapMs <= BotEvents::TIMER_MIN_MS, "the gap is longer than today's shortest wait");

    Pace::State state = Fighting(base);
    Pace::NoteBusy(state, 1500, base);
    Check(!Pace::IsFree(state, base) && !Pace::IsFree(state, base + FREE - 1) && Pace::IsFree(state, base + FREE),
          "free one gap after the global cooldown");
    // Looked at in the gap and after it, the end stays where it was
    Pace::BeginCheck(state, COMBAT, 0, base + FREE - 1);
    Check(Pace::FreeAt(state) == base + FREE, "a look in the gap moves it");
    Check(Pace::PressAt(state, base + 900) == base + FREE && Pace::PressAt(state, base + 1700) == base + 1700,
          "the waits are added");

    // The bot's timer: the gap's end, from wherever it looks (the end of its cast wakes it inside the gap), or a hold's
    // end if that comes first; none for a button that is due
    Pace::State timed = Fighting(base);
    Pace::NoteBusy(timed, 1500, base);
    Check(Pace::NextLook(timed, base) == FREE && Pace::NextLook(timed, base + FREE - 1) == 1 &&
              Pace::NextLook(timed, base + FREE) == UINT32_MAX,
          "no look at the end of the gap");
    Ask(timed, Holder(), PROC, 9.0f, base);
    uint32 const hold = Pace::NextDue(timed, base);
    Check(Pace::NextLook(timed, base) == std::min(hold, FREE) &&
              Pace::NextLook(timed, base + hold) == (hold < FREE ? FREE - hold : UINT32_MAX),
          "no look at the end of the hold");

    // A press off the global cooldown leaves the bot free: the cast goes right after it
    Pace::BeginCheck(state, COMBAT, 0, base + FREE);
    Pace::Press(state, STRIKE, 9.0f, base + FREE);
    Pace::BeginCheck(state, COMBAT, 0, base + FREE);
    Check(Pace::IsFree(state, base + FREE), "a press off the global cooldown begins a gap");

    // An own cast that breaks off frees the bot then
    Pace::NoteBusy(state, 3000, base + 2000);
    Pace::BeginCheck(state, COMBAT, 0, base + 3000);
    Check(Pace::FreeAt(state) == base + 3000 + Pace::MashGapMs, "a cast broken off binds the bot to its old end");

    // The answer to a dated event is never asked for: with every other button held it goes at its own due time
    Pace::Hesitation const who = Holder();
    SkillReaction::Bot bot;
    bot.Guid = GUID;
    bot.State = ComputeReactionState(ReactionParams(), 1, 1.0f);
    bot.Speed = 1;
    unsigned late = 0;
    for (uint32 n = 0; n < 200; ++n)
    {
        uint32 const seen = base + 5000 + n * 5000;
        SkillReaction::Ring ring;
        SkillReaction::Event& cast =
            SkillReaction::Open(ring, bot, ReactionParams(), {SkillReaction::Kind::Cast, 501, 116, seen}, seen);
        Pace::State held = Fighting(seen);
        Pace::NoteBusy(held, 1500, seen);
        for (uint32 id : {PROC, THIRD, STRIKE})
            Ask(held, who, id, 9.0f, seen);

        uint32 const at = Pace::PressAt(held, SkillReaction::Due(cast));
        late += at != Pace::Later(seen + FREE, cast.DueMs) || !SkillReaction::Passes(ring, cast, at);
        held.Opening = true;
        Pace::Press(held, STRIKE, 20.0f, at);
        late += held.Opening || IsWanted(held, STRIKE);
    }

    Check(late == 0, "an answer to a dated event waits for the hesitation");
}

// A row of a rotation, top to bottom. All times in ms
struct Row
{
    char const* name = "";
    uint32 cooldown = 0;
    uint32 cast = 0;
    uint32 dot = 0;        // wanted only once this has run out on the target
    uint32 procEvery = 0;  // wanted only while a chance is up, which comes about this often
    uint32 procLasts = 0;
    uint32 cost = 0;  // of 100, which come back at Rotation::perSecond
    bool offGcd = false;
    bool dated = false;  // the chance is an event the bot reacts to, not a new button
};

struct Rotation
{
    std::string name;
    std::vector<Row> rows;
    uint32 perSecond = 0;
};

struct Fights
{
    uint32 lengthMs;
    uint32 pauseMs;
    uint32 tickMs;            // the bot looks at server ticks only; 1: exactly when it wants to
    uint32 wokenEveryMs = 0;  // something wakes it about this often, and its own cast's end does; 0: its timers alone
};

// What came of a rotation, over all seeds
struct Play
{
    double perMinute = 0.0;
    std::vector<uint32> presses;                      // by row
    std::vector<double> lateMs;                       // by row: from wanted and ready to pressed, the mean
    std::vector<std::pair<uint32, size_t>> sequence;  // each press: when, which row
    uint32 newPresses = 0;
    uint32 heldPresses = 0;
    unsigned idle = 0;       // looks at which the bot was free, a row was ready and nothing went out
    unsigned slow = 0;       // presses later than the gap and a tick after both the bot and a row were ready
    unsigned overtaken = 0;  // looks at which a dated answer was due and possible and did not go out
};

constexpr uint32 GCD = 1500;
constexpr uint32 LOOK_MS = 10;        // two looks lie at least this far apart
constexpr uint32 FIGHT_MS = 1200000;  // of one seed
constexpr uint64 SEEDS = 5;

// The fights of one bot, played in the engine's order: the rows from the top, the rule asked before the cooldown, one
// press a pass, another pass after a press off the global cooldown, no look during an own cast. Without who: no rule
void PlaySeed(Play& play, Rotation const& rotation, Pace::Hesitation const* who, Fights const& fights, uint64 seed)
{
    std::vector<Row> const& rows = rotation.rows;
    size_t const count = rows.size();
    uint32 const fightCount = FIGHT_MS / fights.lengthMs;
    uint32 const gapMs = Pace::MashGapMs;
    ReactionState const reaction = ComputeReactionState(ReactionParams(), 50, 1.0f);

    // The chances come at the same times whatever the bot does
    std::vector<std::vector<uint32>> chances(count);
    for (size_t row = 0; row < count; ++row)
    {
        double at = 0.0;
        for (uint64 n = 0; rows[row].procEvery && at < fightCount * (fights.lengthMs + fights.pauseMs); ++n)
        {
            at -= std::log(UnitFromHash(SplitMix64(SplitMix64(seed * 1000 + row) ^ n))) * rows[row].procEvery;
            chances[row].push_back(static_cast<uint32>(at));
        }

        chances[row].push_back(UINT32_MAX);
    }

    std::vector<size_t> nextChance(count, 0);
    std::vector<uint32> readyAt(count, 0);
    std::vector<uint32> dotEnd(count, 0);
    std::vector<uint32> upFrom(count, 0);
    std::vector<uint32> upUntil(count, 0);
    Pace::State state;
    uint32 begin = 1000;
    for (uint32 fight = 0; fight < fightCount; ++fight, begin += fights.lengthMs + fights.pauseMs)
    {
        uint32 freeAt = begin;  // one gap after the end of the global cooldown and the own cast
        uint32 powerAt = begin;
        double power = 100.0;
        std::fill(dotEnd.begin(), dotEnd.end(), 0);
        std::fill(upUntil.begin(), upUntil.end(), 0);
        Pace::BeginFight(state, base + begin);
        for (uint32 now = begin; now < begin + fights.lengthMs;)
        {
            uint32 const clock = base + now;
            power = std::min(100.0, power + (now - powerAt) * rotation.perSecond / 1000.0);
            powerAt = now;
            for (size_t row = 0; row < count; ++row)
                for (; chances[row][nextChance[row]] <= now; ++nextChance[row])
                    if (uint32 const at = chances[row][nextChance[row]]; at >= begin && at >= upUntil[row])
                    {
                        upFrom[row] = at;
                        upUntil[row] = at + rows[row].procLasts;
                        if (rows[row].dated)
                            upFrom[row] += 90 + ReactionMs(reaction, 150, SplitMix64(seed ^ at));
                    }

            bool const isFree = now >= freeAt;
            auto const wanted = [&](size_t row)
            { return (!rows[row].procEvery || (upFrom[row] <= now && now < upUntil[row])) && dotEnd[row] <= now; };
            auto const possible = [&](size_t row)
            { return readyAt[row] <= now && power >= rows[row].cost && (isFree || rows[row].offGcd); };
            // From when it was wanted and ready, whatever the bot did
            auto const readySince = [&](size_t row)
            { return std::max({begin, readyAt[row], dotEnd[row], rows[row].procEvery ? upFrom[row] : 0}); };

            // The pass
            if (who)
                Pace::BeginCheck(state, COMBAT, freeAt - gapMs > now ? freeAt - gapMs - now : 0, clock);

            size_t pressed = count;
            size_t firstHeld = count;
            size_t answer = count;
            uint32 readyRowSince = UINT32_MAX;
            for (size_t row = 0; row < count; ++row)
            {
                if (!wanted(row))
                    continue;

                if (possible(row))
                {
                    // How long a row was too dear is not worked out
                    readyRowSince = std::min(readyRowSince, rows[row].cost ? now : readySince(row));
                    if (rows[row].dated && answer == count)
                        answer = row;
                }

                if (pressed != count)
                    continue;

                bool const goes = !who || rows[row].dated ||
                                  Pace::Ask(state, *who, static_cast<uint32>(row) + 1, static_cast<float>(count - row),
                                            CALM, clock, [&] { return readyAt[row] <= now; });
                if (!possible(row))
                    continue;

                if (goes)
                    pressed = row;
                else if (firstHeld == count)
                    firstHeld = row;
            }

            if (pressed == count && Pace::IsFree(state, clock))
                pressed = firstHeld;

            play.idle += isFree && readyRowSince != UINT32_MAX && pressed == count;
            play.overtaken += answer != count && pressed > answer;
            uint32 next = now + BotEvents::FALLBACK_COMBAT_MS;
            if (fights.wokenEveryMs)
                next = std::min(next, now - now % 100 +
                                          100 * (1 + static_cast<uint32>(SplitMix64(seed ^ now / 100) %
                                                                         (fights.wokenEveryMs / 50))));

            if (pressed != count)
            {
                Row const& row = rows[pressed];
                play.slow += isFree && now > std::max(freeAt, readyRowSince) + LOOK_MS + fights.tickMs;
                play.sequence.emplace_back(now, pressed);
                play.lateMs[pressed] += now - readySince(pressed);
                ++play.presses[pressed];
                if (who)
                {
                    Pace::Pressed const how = Pace::Press(state, static_cast<uint32>(pressed) + 1,
                                                          static_cast<float>(count - pressed), clock);
                    play.newPresses += how.New;
                    play.heldPresses += how.HoldMs != 0;
                }

                power -= row.cost;
                upUntil[pressed] = 0;
                readyAt[pressed] = row.cooldown ? now + row.cast + row.cooldown : 0;
                dotEnd[pressed] = row.dot ? now + row.cast + row.dot : 0;
                if (row.offGcd)
                    continue;

                freeAt = now + std::max(GCD, row.cast) + gapMs;
                if (who)
                    Pace::NoteBusy(state, std::max(GCD, row.cast), clock);

                if (row.cast)
                    next = now + row.cast + (fights.wokenEveryMs ? 0 : gapMs);
            }

            // The next look: the first of the timers and the events, at the end of an own cast alone
            if (pressed == count || !rows[pressed].cast)
            {
                auto const at = [&next, now](uint32 time) { next = time > now ? std::min(next, time) : next; };
                if (uint32 const look = who ? Pace::NextLook(state, clock) : freeAt - now; look != UINT32_MAX)
                    at(now + look);

                for (size_t row = 0; row < count; ++row)
                {
                    at(readyAt[row]);
                    at(dotEnd[row]);
                    at(rows[row].dated ? upFrom[row] : chances[row][nextChance[row]]);
                    if (rows[row].cost > power)
                        at(now + BotEvents::PowerWaitMs(static_cast<uint32>(power), rows[row].cost,
                                                        static_cast<float>(rotation.perSecond)));
                }
            }

            next = std::max(next, now + LOOK_MS);
            now = (next + fights.tickMs - 1) / fights.tickMs * fights.tickMs;
        }
    }
}

Play PlayAll(Rotation const& rotation, Fights const& fights, Pace::Hesitation const* who = nullptr)
{
    Play play;
    play.presses.resize(rotation.rows.size());
    play.lateMs.resize(rotation.rows.size());
    for (uint64 seed = 1; seed <= SEEDS; ++seed)
        PlaySeed(play, rotation, who, fights, seed);

    for (size_t row = 0; row < rotation.rows.size(); ++row)
        play.lateMs[row] /= std::max(1u, play.presses[row]);

    play.perMinute = play.sequence.size() * 60000.0 / (SEEDS * FIGHT_MS);
    return play;
}

// The rotation at skill 1, 50 and 99 beside itself without the rule
struct Ladder
{
    Play none;
    std::map<uint8, Play> at;
};

// What holds for every rotation. perMinute: how far the presses may be off
Ladder Climb(Rotation const& rotation, Fights const& fights, double perMinute)
{
    Ladder ladder;
    ladder.none = PlayAll(rotation, fights);
    std::string const where = rotation.name + ", " + std::to_string(fights.lengthMs / 1000) + " s, tick " +
                              std::to_string(fights.tickMs) + (fights.wokenEveryMs ? ", woken" : "") + ", skill ";
    for (uint8 skill : {uint8(1), uint8(50), uint8(99)})
    {
        Pace::Hesitation const who = Who(skill);
        Play& play = ladder.at[skill] = PlayAll(rotation, fights, &who);
        std::string const at = where + std::to_string(skill) + ": ";
        double const share = play.perMinute / ladder.none.perMinute;
        Check(std::fabs(share - 1.0) <= perMinute, at + "presses a minute " + std::to_string(share));
        Check(play.idle == 0, at + "nothing pressed while a button was ready: " + std::to_string(play.idle));
        Check(play.slow == 0, at + "pressed later than the gap: " + std::to_string(play.slow));
        Check(play.overtaken == 0, at + "a dated answer waited: " + std::to_string(play.overtaken));
        if (skill == 99)
            Check(play.sequence == ladder.none.sequence && play.heldPresses == 0, at + "not the list's order");
    }

    return ladder;
}

void Print(Rotation const& rotation, Fights const& fights, Ladder const& ladder)
{
    std::printf("%s, fights of %u s: %.1f presses a minute without the rule\n", rotation.name.c_str(),
                fights.lengthMs / 1000, ladder.none.perMinute);
    for (auto const& [skill, play] : ladder.at)
    {
        std::printf("  skill %2u: %6.2f %%, held %u of %u new;", skill, 100.0 * play.perMinute / ladder.none.perMinute,
                    play.heldPresses, play.newPresses);
        for (size_t row = 0; row < rotation.rows.size(); ++row)
            std::printf(" %s %.0f ms (%u)", rotation.rows[row].name, play.lateMs[row], play.presses[row]);

        std::printf("\n");
    }
}

constexpr uint32 CAST_MS = 3000;

std::vector<Rotation> const PLAIN = {
    {"a long filler",
     {{.name = "chance", .procEvery = 15000, .procLasts = 10000},
      {.name = "dot", .dot = 12000},
      {.name = "cooldown", .cooldown = 20000},
      {.name = "filler", .cast = CAST_MS}}},
    {"an instant filler",
     {{.name = "chance", .procEvery = 15000, .procLasts = 10000},
      {.name = "dot", .dot = 12000},
      {.name = "cooldown", .cooldown = 20000},
      {.name = "filler"}}},
    {"five cooldowns, no filler",
     {{.name = "judge", .cooldown = 9000},
      {.name = "strike", .cooldown = 4000},
      {.name = "storm", .cooldown = 10000},
      {.name = "exorcism", .cooldown = 15000, .procEvery = 12000, .procLasts = 15000},
      {.name = "ground", .cooldown = 8000}}},
};

// The kinds the classes add: cooldowns in the place of runes, dots with casts of their own, a power that has to come
// back, buttons off the global cooldown, answers to what is seen
std::vector<Rotation> const CLASSES = {
    {"death knight",
     {{.name = "icy touch", .dot = 15000},
      {.name = "plague", .dot = 15000},
      {.name = "horn", .cooldown = 20000},
      {.name = "obliterate", .cooldown = 5000},
      {.name = "rime", .procEvery = 20000, .procLasts = 15000},
      {.name = "frost strike", .cooldown = 4500},
      {.name = "blood strike", .cooldown = 10000}}},
    {"warrior",
     {{.name = "wish", .cooldown = 30000, .offGcd = true},
      {.name = "rend", .dot = 15000},
      {.name = "overpower", .procEvery = 8000, .procLasts = 9000},
      {.name = "mortal", .cooldown = 5000},
      {.name = "sunder"}}},
    {"warlock",
     {{.name = "corruption", .dot = 18000},
      {.name = "affliction", .cast = 1500, .dot = 15000},
      {.name = "agony", .dot = 24000},
      {.name = "haunt", .cooldown = 8000, .cast = 1500},
      {.name = "trance", .procEvery = 18000, .procLasts = 10000},
      {.name = "bolt", .cast = 2500}}},
    {"rogue",
     {{.name = "trinket", .cooldown = 60000, .offGcd = true},
      {.name = "slice", .dot = 18000, .cost = 25},
      {.name = "rupture", .dot = 16000, .cost = 25},
      {.name = "eviscerate", .cooldown = 9000, .cost = 35},
      {.name = "sinister", .cost = 45}},
     10},
    {"shaman",
     {{.name = "maelstrom", .procEvery = 12000, .procLasts = 30000},
      {.name = "stormstrike", .cooldown = 8000},
      {.name = "shock", .cooldown = 6000},
      {.name = "lash", .cooldown = 6000},
      {.name = "nova", .cooldown = 10000},
      {.name = "wolves", .cooldown = 180000}}},
    {"hunter",
     {{.name = "kill command", .cooldown = 30000, .offGcd = true},
      {.name = "sting", .dot = 21000},
      {.name = "chimera", .cooldown = 10000},
      {.name = "aimed", .cooldown = 8000},
      {.name = "steady", .cast = 2000}}},
    {"mage",
     {{.name = "veins", .cooldown = 60000, .offGcd = true},
      {.name = "trinket", .cooldown = 45000, .offGcd = true},
      {.name = "brain freeze", .procEvery = 20000, .procLasts = 15000},
      {.name = "deep freeze", .cooldown = 30000, .procEvery = 12000, .procLasts = 15000},
      {.name = "bolt", .cast = 2500}}},
    {"healer",
     {{.name = "heal", .cast = 1500, .procEvery = 6000, .procLasts = 8000, .dated = true},
      {.name = "kick", .cooldown = 10000, .procEvery = 12000, .procLasts = 2500, .offGcd = true, .dated = true},
      {.name = "renew", .dot = 12000},
      {.name = "riptide", .cooldown = 6000},
      {.name = "totem", .cooldown = 30000},
      {.name = "bolt", .cast = 2500}}},
};

void RunFights()
{
    for (Fights const& fights : {Fights{15000, 10000, 1}, Fights{15000, 30000, 1}, Fights{120000, 10000, 1},
                                 Fights{120000, 10000, 50}, Fights{120000, 10000, 1, 700}})
    {
        for (Rotation const& rotation : PLAIN)
        {
            Ladder const ladder = Climb(rotation, fights, 0.03);
            if (fights.tickMs == 1 && fights.pauseMs == 10000)
                Print(rotation, fights, ladder);

            // As often as drawn
            double const share = static_cast<double>(ladder.at.at(1).heldPresses) / ladder.at.at(1).newPresses;
            Check(std::fabs(share - 0.8) <= 0.05, rotation.name + ": held of the new presses " + std::to_string(share));
        }

        // Before a long filler the chance and the cooldown come later the weaker the bot, by less than two casts, and
        // they do come
        Ladder const ladder = Climb(PLAIN[0], fights, 0.03);
        for (size_t row : {size_t(0), size_t(2)})
        {
            double const weak = ladder.at.at(1).lateMs[row];
            double const middle = ladder.at.at(50).lateMs[row];
            double const strong = ladder.at.at(99).lateMs[row];
            std::string const name = std::string(PLAIN[0].rows[row].name) + " before a long filler: ";
            Check(weak > middle && middle > strong, name + "not later the weaker the bot");
            Check(weak - strong < 2 * CAST_MS, name + "later by two casts");
            Check(ladder.at.at(1).presses[row] > ladder.none.presses[row] * 4 / 5, name + "hardly pressed");
        }

        double furthest = 0.0;
        for (Rotation const& rotation : CLASSES)
        {
            Ladder const classLadder = Climb(rotation, fights, 0.03);
            furthest = std::max(furthest, std::fabs(classLadder.at.at(1).perMinute / classLadder.none.perMinute - 1.0));
            // In a long fight also what is off the global cooldown comes late
            for (size_t row = 0; row < rotation.rows.size() && fights.lengthMs > 60000; ++row)
                if (rotation.rows[row].offGcd && !rotation.rows[row].dated)
                    Check(classLadder.at.at(1).lateMs[row] > classLadder.at.at(99).lateMs[row] + 50,
                          rotation.name + ": no hesitation off the global cooldown");
        }

        std::printf(
            "the classes' rotations, fights of %u s, %u s apart, tick %u%s: skill 1 presses at most %.2f %% off\n",
            fights.lengthMs / 1000, fights.pauseMs / 1000, fights.tickMs, fights.wokenEveryMs ? ", woken" : "",
            100.0 * furthest);
    }
}

// Rotations nobody thought of. One alone may gain or lose a press a fight by its other order, all together do not
void RunAnyRotation()
{
    constexpr uint32 ROTATIONS = 150;
    double weak = 0.0;
    for (uint64 n = 0; n < ROTATIONS; ++n)
    {
        uint64 hash = SplitMix64(n + 12345);
        auto const pick = [&hash](uint32 low, uint32 high)
        { return UniformFromHash(hash = SplitMix64(hash), low, high); };
        Rotation rotation;
        rotation.name = "rotation " + std::to_string(n);
        for (uint32 rows = pick(3, 9); rows; --rows)
        {
            Row row;
            switch (pick(0, 4))
            {
                case 0:
                    row.cooldown = pick(4, 60) * 1000;
                    break;
                case 1:
                    row.dot = pick(9, 30) * 1000;
                    break;
                case 2:
                    row.procEvery = pick(6, 30) * 1000;
                    row.procLasts = pick(5, 20) * 1000;
                    break;
                case 3:
                    row.cooldown = pick(6, 30) * 1000;
                    row.cast = pick(2, 6) * 500;
                    break;
                default:
                    row.cooldown = pick(20, 120) * 1000;
                    row.offGcd = true;
                    break;
            }

            rotation.rows.push_back(row);
        }

        if (uint32 const filler = pick(0, 2))
            rotation.rows.push_back({.name = "filler", .cast = filler == 1 ? 0 : pick(3, 6) * 500});

        Ladder const ladder = Climb(rotation, {n % 2 ? 15000u : 120000u, 10000, 1}, 0.25);
        weak += ladder.at.at(1).perMinute / ladder.none.perMinute / ROTATIONS;
    }

    std::printf("%u rotations drawn at random: skill 1 presses %.2f %% of what the lists do\n", ROTATIONS,
                100.0 * weak);
    Check(std::fabs(weak - 1.0) <= 0.01, "presses a minute over all rotations " + std::to_string(weak));
}
}  // namespace

int main()
{
    RunDraws();
    for (uint32 start : {100000u, 0xFFFFFF00u, 0xFFFFF800u, 0x7FFFFF00u})
    {
        base = start;
        RunAsk();
        RunWishEnds();
        RunFamiliar();
        RunGap();
    }

    // The clock wraps, then changes its sign, in the middle of the plays
    base = 0u - FIGHT_MS / 2;
    RunFights();
    base = 0x7FFFFFFFu - FIGHT_MS / 2;
    RunAnyRotation();

    std::printf("skill-pace selftest: %u passed, %u failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
