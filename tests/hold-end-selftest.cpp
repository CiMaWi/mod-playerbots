/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the first press after a hold (src/Bot/Skill/HoldEnd.h) with the pace that holds it back
// (Pace.h, PacePass.h): the two ends and the own freeing apart, never before the end, by skill, arenas only, presses
// alone, one timer. Everything that reads the clock runs at three times, one just before getMSTime() wraps.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "HoldEnd.h"
#include "PacePass.h"

namespace
{
unsigned checks = 0;
unsigned failed = 0;
uint32 base = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;

    ++failed;
    std::printf("FAIL (clock %u) %s\n", base, what.c_str());
}

using HoldEnd::Kind;

ReactionParams const PARAMS;
uint32 const SOONEST = PARAMS.MinMs + SkillReaction::TransitMs(PARAMS);
constexpr uint32 UPDATE = 77;

SkillReaction::Bot MakeBot(uint8 skill, uint64 guid)
{
    ReactionTypeInputs inputs;
    inputs.Speed = inputs.Wisdom = inputs.Focus = inputs.Dexterity = inputs.Foresight = skill;
    SkillReaction::Bot bot;
    bot.Guid = guid;
    bot.State = ComputeReactionState(PARAMS, skill, 1.0f);
    bot.Types = ComputeReactionTypeState(PARAMS, inputs, 1.0f);
    bot.Speed = skill;
    return bot;
}

SkillReaction::Key Sheep(uint64 guid, uint32 endMs) { return {SkillReaction::Kind::Aura, guid, 12826, endMs}; }

void RunKinds()
{
    Check(HoldEnd::KindOf({true, true, false, true}) == Kind::Foreseen, "a hold that ran out is foreseen");
    Check(HoldEnd::KindOf({true, true, false, false}) == Kind::Surprise, "one that was broken is a surprise");
    for (bool const expired : {true, false})
    {
        Check(HoldEnd::KindOf({false, true, false, expired}) == Kind::None, "outside arenas nothing waits");
        Check(HoldEnd::KindOf({true, false, false, expired}) == Kind::None, "the end of another aura is no hold's");
        Check(HoldEnd::KindOf({true, true, true, expired}) == Kind::None, "still held: this was not the end");
    }
}

uint32 Median(uint8 skill, Kind kind)
{
    std::vector<uint32> waits;
    for (uint64 guid = 1; guid <= 2001; ++guid)
        waits.push_back(HoldEnd::WaitMs(MakeBot(skill, guid), PARAMS, Sheep(guid, base), kind));
    std::nth_element(waits.begin(), waits.begin() + 1000, waits.end());
    return waits[1000];
}

void RunWaits()
{
    bool never = true;
    bool soonest = true;
    bool same = true;
    bool varies = false;
    for (uint64 guid = 1; guid <= 500; ++guid)
        for (uint8 const skill : {20, 80})
        {
            SkillReaction::Bot const bot = MakeBot(skill, guid);
            uint32 const foreseen = HoldEnd::WaitMs(bot, PARAMS, Sheep(guid, base), Kind::Foreseen);
            uint32 const surprise = HoldEnd::WaitMs(bot, PARAMS, Sheep(guid, base), Kind::Surprise);
            never = never && HoldEnd::WaitMs(bot, PARAMS, Sheep(guid, base), Kind::None) == 0;
            soonest = soonest && foreseen >= SOONEST && surprise >= SOONEST;
            same = same && foreseen == HoldEnd::WaitMs(bot, PARAMS, Sheep(guid, base), Kind::Foreseen);
            varies = varies || foreseen != HoldEnd::WaitMs(bot, PARAMS, Sheep(guid, base + 5000), Kind::Foreseen);
        }
    Check(never, "no hold, no wait");
    Check(soonest, "never sooner than a human can");
    Check(same && varies, "one draw a hold");

    uint32 const weak = Median(20, Kind::Foreseen);
    uint32 const strong = Median(80, Kind::Foreseen);
    uint32 const weakSurprise = Median(20, Kind::Surprise);
    uint32 const strongSurprise = Median(80, Kind::Surprise);
    Check(weak > strong && weakSurprise > strongSurprise, "a slow bot comes later");
    Check(strong < strongSurprise && weak < weakSurprise,
          "ready for the end it foresaw, a bot is sooner than surprised");
    Check(Median(99, Kind::Foreseen) < Median(99, Kind::Surprise), "the best one too");
    // Ready, it needs no reaction: about the shortest time there is, however slow its reactions are
    Check(weak < SOONEST + PARAMS.MinMs / 2, "the reaction ran during the hold");
    std::printf("middle waits: foreseen %u at 80, %u at 20; surprise %u, %u\n", strong, weak, strongSurprise,
                weakSurprise);
}

Pace::State Fighting()
{
    Pace::State state;
    Pace::BeginFight(state, base - 5000);
    Pace::BeginCheck(state, 0, 0, base - 5000);
    Pace::Press(state, 133, 1.0f, base - 5000);
    Pace::BeginCheck(state, 0, 0, base);
    return state;
}

bool Goes(Pace::State& state, PacePass::Row const& row, uint32 nowMs, uint32 busyMs = 0, bool fight = true)
{
    PacePass::Pass<int> pass(state, Pace::Hesitation(), 0, busyMs, fight, true, nowMs);
    return pass.Goes(row, Pace::Load(), [] { return true; });
}

void RunHands()
{
    PacePass::Row press;
    press.Id = 2136;
    press.Press = true;
    PacePass::Row dated = press;
    dated.Dated = true;
    PacePass::Row const move;

    for (Kind const kind : {Kind::Foreseen, Kind::Surprise})
    {
        constexpr uint32 WAIT = 300;
        Pace::State state = Fighting();
        HoldEnd::Ended(state, kind, WAIT, base, UPDATE);
        Check(!Goes(state, press, base) && !Goes(state, press, base + WAIT - 1), "no press before the hands are ready");
        Check(!Goes(state, dated, base + WAIT - 1), "nor an answer: the two waits run side by side");
        Check(!Goes(state, press, base + 50, 200), "nor beside a global cooldown that still runs");
        Check(!Goes(state, press, base + 60, 0, false), "nor when the fight went on without the bot and left it");
        Pace::State moving = Fighting();
        HoldEnd::Ended(moving, kind, WAIT, base, UPDATE);
        Check(Goes(moving, move, base), "the feet go at once");
        Check(Pace::IsFree(moving, base + WAIT) && Goes(moving, press, base + WAIT), "then the press goes");

        // The look of the end itself was there before; the rule adds the one at which the press goes
        Pace::State timed = Fighting();
        Check(Pace::NextLook(timed, base) == UINT32_MAX, "no look without a hold");
        HoldEnd::Ended(timed, kind, WAIT, base, UPDATE);
        uint32 looks = 0;
        for (uint32 now = base; looks < 9; ++looks)
        {
            Pace::BeginCheck(timed, 0, 0, now);
            uint32 const next = Pace::NextLook(timed, now);
            if (next == UINT32_MAX)
                break;
            now += next;
        }
        Check(looks == 1, "one timer a hold, not " + std::to_string(looks));
        Check(!Pace::Before(base, Pace::GapEnd(timed)), "the check itself is not put off");
    }

    Pace::State state = Fighting();
    HoldEnd::Ended(state, Kind::None, 0, base, UPDATE);
    Check(Goes(state, press, base), "no hold's end: as before");

    // The own freeing, within the update the hold ended in
    state = Fighting();
    HoldEnd::Ended(state, Kind::Surprise, 300, base, UPDATE);
    Check(!Goes(state, press, base), "broken by another: it waits");
    HoldEnd::OwnCast(state, UPDATE);
    Check(Goes(state, press, base), "the bot broke it itself: no wait");
    state = Fighting();
    HoldEnd::Ended(state, Kind::Surprise, 300, base, UPDATE);
    HoldEnd::OwnCast(state, UPDATE + 1);
    Check(!Goes(state, press, base), "a cast of a later update did not break it");
    state = Fighting();
    HoldEnd::Ended(state, Kind::Foreseen, 300, base, UPDATE);
    HoldEnd::OwnCast(state, UPDATE);
    Check(!Goes(state, press, base), "what ran out was not broken by the bot");

    // Held anew: the later end counts, also when its wait is the shorter one
    state = Fighting();
    HoldEnd::Ended(state, Kind::Surprise, 900, base, UPDATE);
    HoldEnd::Ended(state, Kind::Foreseen, 250, base + 300, UPDATE + 9);
    Check(!Pace::IsFree(state, base + 549) && Pace::IsFree(state, base + 550), "the last end counts");

    // A wait that is over does not come back when the clock has gone half round
    state = Fighting();
    HoldEnd::Ended(state, Kind::Foreseen, 300, base, UPDATE);
    Pace::BeginFight(state, base + 1000);
    Check(Pace::IsFree(state, base + 1000 + 0x80000000u) || state.ReadyMs == 0, "an old wait is forgotten");
}
}  // namespace

int main()
{
    RunKinds();
    for (uint32 const start : {100000u, 0xFFFFFF80u, 0x7FFFFF80u})
    {
        base = start;
        RunWaits();
        RunHands();
    }

    std::printf("hold-end selftest: %u passed, %u failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
