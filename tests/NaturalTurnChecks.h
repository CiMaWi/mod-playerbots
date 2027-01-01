/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NATURALTURNCHECKS_H
#define PLAYERBOTS_NATURALTURNCHECKS_H

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "NaturalTurn.h"

constexpr uint32 TURN_SELFTEST_DRAWS = 4000;  // turns drawn per skill in RunTurnChecks

// The door's rules (VP24): every mix of facts, the four kinds of goal, and wrong rules that must be caught
template <typename Check>
void RunTurnDoorChecks(Check&& check)
{
    auto const wrongWays = [](auto&& rule)
    {
        uint32 wrong = 0;
        for (uint32 bits = 0; bits < 32; ++bits)
        {
            TurnFacts const facts{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, (bits & 16) != 0};
            TurnWay const way = rule(facts);
            // What must hold, said apart from the rule: nobody turns stunned or by a hidden enemy's place; every
            // other bot turns; the flick runs only where its stepper would not end it at once, and there always
            bool const mayTurn = !facts.Controlled && !facts.Hidden;
            bool const stepperRuns = !facts.Moving && !facts.Airborne && !facts.Controlled;
            wrong += (way != TurnWay::Keep) != mayTurn ? 1 : 0;
            wrong += (way == TurnWay::Natural) != (mayTurn && stepperRuns && facts.Here) ? 1 : 0;
        }

        return wrong;
    };
    check(wrongWays(TurnWayOf) == 0, "the door keeps, flicks or writes at once as the bot's state allows");
    auto const without = [](TurnFacts facts, bool TurnFacts::* field)
    {
        facts.*field = false;
        return TurnWayOf(facts);
    };
    check(wrongWays([&](TurnFacts const& f) { return without(f, &TurnFacts::Hidden); }) != 0,
          "mutant refused: a turn to an enemy player the bot cannot see");
    check(wrongWays([&](TurnFacts const& f) { return without(f, &TurnFacts::Controlled); }) != 0,
          "mutant refused: a stunned bot turns");
    check(wrongWays([&](TurnFacts const& f) { return without(f, &TurnFacts::Moving); }) != 0,
          "mutant refused: a flick on the move, which the stepper ends at once");
    check(wrongWays([&](TurnFacts const& f) { return without(f, &TurnFacts::Airborne); }) != 0,
          "mutant refused: a flick in a jump or charge");
    check(wrongWays([](TurnFacts const& f)
                    { return f.Here || TurnWayOf(f) == TurnWay::Keep ? TurnWayOf(f) : TurnWay::Keep; }) != 0,
          "mutant refused: no turn at all where the natural facing is off");

    // The goals: the bearing for an object and a point, the bearing and the offset for a leap, else the direction
    auto const wrongGoals = [](auto&& goalOf)
    {
        uint32 wrong = 0;
        for (int32 bearingDeg = -180; bearingDeg <= 360; bearingDeg += 15)
        {
            for (int32 radDeg = -180; radDeg <= 180; radDeg += 45)
            {
                float const bearing = bearingDeg * TURN_RAD_PER_DEG;
                float const rad = radDeg * TURN_RAD_PER_DEG;
                auto const off = [&](TurnGoal::Kind kind, int32 wantDeg)
                {
                    float const got = goalOf(kind, rad, bearing);
                    bool const wrapped = got >= 0.0f && got < TURN_TWO_PI;
                    float const want = wantDeg * TURN_RAD_PER_DEG;
                    // compared on the circle: 0 and 360 degrees are one direction
                    return !wrapped ||
                           std::hypot(std::cos(got) - std::cos(want), std::sin(got) - std::sin(want)) > 1e-3f;
                };
                wrong += off(TurnGoal::Kind::Object, bearingDeg) ? 1 : 0;
                wrong += off(TurnGoal::Kind::Point, bearingDeg) ? 1 : 0;
                wrong += off(TurnGoal::Kind::Off, bearingDeg + radDeg) ? 1 : 0;
                wrong += off(TurnGoal::Kind::Direction, radDeg) ? 1 : 0;
            }
        }

        return wrong;
    };
    check(wrongGoals(TurnGoal::TurnGoalRad) == 0, "a unit, a point, a leap and a direction each give their own goal");
    check(wrongGoals([](TurnGoal::Kind, float, float bearing) { return TurnWrap(bearing); }) != 0,
          "mutant refused: a leap's offset is dropped, so the bot leaps at its enemy");
    check(wrongGoals([](TurnGoal::Kind, float rad, float bearing) { return TurnWrap(bearing + rad); }) != 0,
          "mutant refused: a direction is taken from the bearing");
    check(wrongGoals(
              [](TurnGoal::Kind kind, float rad, float bearing)
              { return kind == TurnGoal::Kind::Off ? bearing + rad : TurnGoal::TurnGoalRad(kind, rad, bearing); }) != 0,
          "mutant refused: a goal outside [0, 360)");
    check(TurnGoal::At(nullptr).NeedsTarget() && TurnGoal::OffFrom(nullptr, 0.0f).NeedsTarget() &&
              !TurnGoal::ToPoint(0.0f, 0.0f).NeedsTarget() && !TurnGoal::To(0.0f).NeedsTarget(),
          "only a unit and a leap need a target");
}

// tests/tactics-selftest, suite turn: the curve's shape, durations by skill, the error spread, the
// correction and keyboard shares, the packet rule and whole turns stepped at map-tick rates
template <typename Check>
void RunTurnChecks(Check&& check)
{
    TurnConfig const config;
    auto const attributesAt = [](uint8 ability)
    {
        BotAttributeValues values;
        for (uint32 index = 0; index < BOT_ATTRIBUTE_COUNT; ++index)
            values.Value[index] = index >= BOT_ABILITY_COUNT ? 50 : ability;

        return values;
    };
    auto const within = [](float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; };
    float const degree = TURN_RAD_PER_DEG;

    TurnParams const p99 = ComputeTurnParams(99, attributesAt(99), 1.0f, config);
    TurnParams const p50 = ComputeTurnParams(50, attributesAt(50), 1.0f, config);
    TurnParams const p1 = ComputeTurnParams(1, attributesAt(1), 1.0f, config);
    TurnParams const p0 = ComputeTurnParams(0, attributesAt(0), 1.0f, config);

    // The curve
    check(MinimumJerk(0.0f) == 0.0f && MinimumJerk(1.0f) == 1.0f && within(MinimumJerk(0.5f), 0.5f, 1e-6f),
          "the minimum-jerk curve runs from 0 to 1 through 0.5 at half time");
    bool monotonic = true;
    for (uint32 step = 1; step <= 100; ++step)
        monotonic = monotonic && MinimumJerk(step / 100.0f) >= MinimumJerk((step - 1) / 100.0f);

    check(monotonic, "the curve never turns back");
    float const peak = (MinimumJerk(0.501f) - MinimumJerk(0.499f)) / 0.002f;
    float const startSpeed = MinimumJerk(0.02f) / 0.02f;
    float const endSpeed = (1.0f - MinimumJerk(0.98f)) / 0.02f;
    check(within(peak, 1.875f, 0.01f), "the peak speed is 1.875 times the mean, at half time (a flick)");
    check(startSpeed < 0.01f && endSpeed < 0.01f, "the turn starts and stops at zero speed");
    check(within(TurnDelta(350.0f * degree, 10.0f * degree), 20.0f * degree, 1e-4f) &&
              within(TurnDelta(10.0f * degree, 350.0f * degree), -20.0f * degree, 1e-4f),
          "a turn takes the shortest way across north");
    check(TurnWrap(-0.5f * degree) < TURN_TWO_PI && TurnWrap(-0.5f * degree) > 359.0f * degree &&
              within(TurnWrap(TURN_TWO_PI + degree), degree, 1e-4f),
          "orientations wrap into [0, 360)");

    // Durations by skill
    check(p99.MsFor180 == config.MsFor180AtSkill99 && p1.MsFor180 == config.MsFor180AtSkill1,
          "a 180-degree flick takes 450 ms at skill 1 and 90 ms at 99");
    check(p0.MsFor180 == p99.MsFor180 && p0.ErrorDeg == p99.ErrorDeg && p0.KeyboardPct == p99.KeyboardPct,
          "skill 0 is full ability");
    check(p50.MsFor180 < p1.MsFor180 && p50.MsFor180 > p99.MsFor180, "the flick quickens with skill");
    check(TurnLegMs(p99, TURN_PI, false, 0.0) == 90 && TurnLegMs(p1, TURN_PI, false, 0.0) == 450 &&
              TurnLegMs(p1, 0.0f, false, 0.0) == config.MinMs &&
              TurnLegMs(p1, TURN_PI / 2.0f, false, 0.0) < TurnLegMs(p1, TURN_PI, false, 0.0),
          "the duration grows with the angle from MinMs");
    check(TurnLegMs(p1, TURN_PI, true, 0.0) == 1000 && TurnLegMs(p1, TURN_PI / 2.0f, true, 2.0) == 500,
          "a keyboard turn runs at 180 degrees per second, without spread");

    // Draws over many turns: the error, the flick's spread, the correction and keyboard shares
    auto const median = [](std::vector<float> values)
    {
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    };
    struct Drawn
    {
        std::vector<float> Error;
        std::vector<float> FlickMs;
        uint32 Positive = 0;
        uint32 Corrected = 0;
        uint32 Keyboard = 0;
        uint32 DelayOut = 0;
        float MaxError = 0.0f;
    };
    auto const draw = [&](TurnParams const& params, float turnRad)
    {
        Drawn drawn;
        for (uint32 index = 0; index < TURN_SELFTEST_DRAWS; ++index)
        {
            uint64 const hash = TurnHash(1000 + index % 97, 50000 + index * 37, index);
            TurnPlan const plan = PlanTurn(params, 0.0f, turnRad, 50000, hash);
            float const error = std::fabs(plan.ErrorRad) / TURN_RAD_PER_DEG;
            drawn.Error.push_back(error);
            drawn.MaxError = std::max(drawn.MaxError, error);
            drawn.Positive += plan.ErrorRad > 0.0f ? 1 : 0;
            drawn.Corrected += plan.Correct ? 1 : 0;
            drawn.Keyboard += plan.Leg.Keyboard ? 1 : 0;
            drawn.DelayOut +=
                plan.CorrectDelayMs < params.CorrectionDelayMinMs || plan.CorrectDelayMs > params.CorrectionDelayMaxMs
                    ? 1
                    : 0;
            if (!plan.Leg.Keyboard)
                drawn.FlickMs.push_back(static_cast<float>(plan.Leg.DurMs));
        }

        return drawn;
    };
    auto const share = [](uint32 count) { return count * 100.0f / TURN_SELFTEST_DRAWS; };
    Drawn const d1 = draw(p1, TURN_PI * 0.75f);
    Drawn const d50 = draw(p50, TURN_PI * 0.75f);
    Drawn const d99 = draw(p99, TURN_PI * 0.75f);
    Drawn const narrow = draw(p1, 20.0f * degree);
    check(within(median(d1.Error), config.ErrorDegAtSkill1, 1.0f) &&
              within(median(d99.Error), config.ErrorDegAtSkill99, 0.2f),
          "the median aim error is 14 degrees at skill 1 and 2 at 99");
    check(median(d1.Error) > median(d50.Error) && median(d50.Error) > median(d99.Error), "the error falls with skill");
    std::vector<float> sortedLow = d1.Error;
    std::sort(sortedLow.begin(), sortedLow.end());
    float const lowP10 = sortedLow[TURN_SELFTEST_DRAWS / 10];
    float const lowP90 = sortedLow[TURN_SELFTEST_DRAWS * 9 / 10];
    check(lowP10 > 5.0f && lowP10 < 10.0f && lowP90 > 20.0f && lowP90 < 30.0f,
          "the error spreads log-normally (skill 1: p10 5-10, p90 20-30 degrees)");
    check(d1.MaxError <= TURN_ERROR_MAX_DEG + 0.01f, "the error is capped at 45 degrees");
    check(median(narrow.Error) < median(d1.Error) * 0.5f, "a narrow turn carries less error");
    check(within(share(d1.Positive), 50.0f, 3.0f) && within(share(d99.Positive), 50.0f, 3.0f),
          "the error falls on either side evenly");
    check(within(share(d1.Corrected), static_cast<float>(config.CorrectionPctAtSkill1), 3.0f) &&
              within(share(d99.Corrected), static_cast<float>(config.CorrectionPctAtSkill99), 3.0f),
          "a correction follows 70 % of the turns at skill 1 and 35 % at 99");
    check(d1.DelayOut == 0 && d99.DelayOut == 0, "the correction comes 120-250 ms after the flick");
    check(within(share(d1.Keyboard), static_cast<float>(config.KeyboardPctAtSkill1), 3.0f) && d99.Keyboard == 0,
          "35 % keyboard turns at skill 1, none at 99");
    float const want1 = config.MinMs + (p1.MsFor180 - config.MinMs) * 0.75f;
    float const want99 = config.MinMs + (p99.MsFor180 - config.MinMs) * 0.75f;
    check(within(median(d1.FlickMs), want1, want1 * 0.03f) && within(median(d99.FlickMs), want99, want99 * 0.05f),
          "the flick's median duration is the configured one");
    std::vector<float> sortedMs = d1.FlickMs;
    std::sort(sortedMs.begin(), sortedMs.end());
    float const msP10 = sortedMs[sortedMs.size() / 10];
    float const msP90 = sortedMs[sortedMs.size() * 9 / 10];
    check(msP10 < want1 * 0.9f && msP90 > want1 * 1.1f && msP10 > want1 * 0.7f && msP90 < want1 * 1.4f,
          "the flick's duration spreads (p10 and p90 within 10-30 % of the median)");

    // The packet rule
    check(TurnPacketDue(p99, 0.0f, 9.0f * degree, 1000, 1080) && !TurnPacketDue(p99, 0.0f, 7.0f * degree, 1000, 2000) &&
              !TurnPacketDue(p99, 0.0f, 90.0f * degree, 1000, 1079),
          "a heartbeat needs more than 8 degrees and 80 ms");
    check(TurnCastWaitMs(0, 5000) == 0 && TurnCastWaitMs(4000, 4300) == 300 && TurnCastWaitMs(1000, 4000) == 0,
          "a cast wait counts up to 2 s");
    {
        TurnBotState waits;
        waits.NoteCastWait(7, 1000);
        waits.NoteCastWait(7, 1200);
        check(waits.TakeCastWait(7, 1500) == 500 && waits.CastWaitSinceMs == 0, "a cast wait keeps its first start");
        waits.NoteCastWait(7, 1000);
        waits.NoteCastWait(7, 4000);
        check(waits.TakeCastWait(7, 4300) == 300, "a wait the bot gave up (older than 2 s) starts again");
        waits.NoteCastWait(7, 1000);
        waits.NoteCastWait(9, 1100);
        check(waits.TakeCastWait(9, 1300) == 200, "a wait at another target starts again");
        waits.NoteCastWait(7, 1000);
        check(waits.TakeCastWait(9, 1100) == 0 && waits.CastWaitSinceMs == 0,
              "a cast at another target counts no wait");
    }

    // Whole turns stepped at a map tick: plan, step, hold, correct, send
    struct Run
    {
        uint32 Steps = 0;
        uint32 Packets = 0;
        uint32 MinGapMs = UINT32_MAX;
        float MaxStepDeg = 0.0f;
        float FirstStepDeg = 0.0f;
        float LastStepDeg = 0.0f;
        float PeakStepDeg = 0.0f;
        float FinalOffDeg = 0.0f;  // the end against the target
        float SentOffDeg = 0.0f;   // the last heartbeat against the end
        uint32 Corrections = 0;
        bool Ended = false;
    };
    auto const run =
        [&](TurnParams params, float targetRad, uint32 tickMs, uint32 startMs, uint64 hash, bool keyboard, bool correct)
    {
        Run result;
        TurnBotState state;
        state.Params = params;
        TurnPlan plan = PlanTurn(params, 0.0f, targetRad, startMs, hash);
        plan.Leg = PlanTurnLeg(params, 0.0f, targetRad + plan.ErrorRad, startMs, keyboard, hash);
        plan.Correct = correct;
        state.Begin(plan, 1, startMs);
        float orientation = 0.0f;
        uint32 lastPacketMs = 0;
        bool sent = false;
        uint32 nowMs = startMs;
        for (uint32 step = 0; step < 400 && state.Active(); ++step)
        {
            nowMs += tickMs;
            TurnStepOut const out = StepTurn(state, nowMs, orientation, TurnNeedsTarget(state, nowMs), targetRad);
            if (out.Write)
            {
                float const moved = std::fabs(TurnDelta(orientation, out.Orientation)) / TURN_RAD_PER_DEG;
                if (result.Steps == 0)
                    result.FirstStepDeg = moved;

                result.MaxStepDeg = std::max(result.MaxStepDeg, moved);
                if (moved > 0.0f)
                    result.LastStepDeg = moved;

                result.PeakStepDeg = std::max(result.PeakStepDeg, moved);
                orientation = out.Orientation;
                ++result.Steps;
            }

            if (out.Packet)
            {
                if (sent)
                    result.MinGapMs = std::min(result.MinGapMs, nowMs - lastPacketMs);

                lastPacketMs = nowMs;
                sent = true;
                ++result.Packets;
            }
        }

        result.Ended = !state.Active();
        result.FinalOffDeg = std::fabs(TurnDelta(targetRad, orientation)) / TURN_RAD_PER_DEG;
        result.SentOffDeg = std::fabs(TurnDelta(state.SentRad, orientation)) / TURN_RAD_PER_DEG;
        result.Corrections = state.Corrections;
        return result;
    };

    Run const slow = run(p1, TURN_PI * 0.999f, 10, 100000, 7, false, false);
    check(slow.Ended && slow.PeakStepDeg > 2.5f * slow.FirstStepDeg && slow.PeakStepDeg > 2.5f * slow.LastStepDeg,
          "stepped at 10 ms a turn is a flick: slow at both ends, fast in the middle");
    check(slow.MaxStepDeg < 45.0f, "skill 1 never turns more than 45 degrees in a 10 ms step");
    check(slow.Packets >= 3 && slow.Packets <= slow.Steps / 8 + 2 && slow.MinGapMs >= p1.PacketMinMs,
          "a 180-degree flick sends a few heartbeats, at least 80 ms apart");
    check(slow.SentOffDeg < 0.1f, "the clients get the turn's end");
    Run const fast = run(p99, TURN_PI * 0.999f, 50, 100000, 7, false, false);
    check(fast.Ended && fast.Steps >= 2 && fast.MaxStepDeg < 175.0f,
          "even skill 99 at a 50 ms tick needs two steps for 180 degrees (no instant 180)");
    Run const corrected = run(p1, TURN_PI / 2.0f, 20, 100000, 11, false, true);
    check(corrected.Ended && corrected.Corrections == 1, "a planned correction runs once and the turn ends");
    TurnPlan const planned = PlanTurn(p1, 0.0f, TURN_PI / 2.0f, 100000, 11);
    check(within(corrected.FinalOffDeg,
                 std::fabs(planned.ErrorRad) / TURN_RAD_PER_DEG * config.CorrectionResidualPct / 100.0f, 0.05f),
          "the correction leaves a quarter of the error");
    Run const keys = run(p1, TURN_PI / 2.0f, 50, 100000, 13, true, false);
    check(keys.Ended && within(keys.MaxStepDeg, 9.0f, 0.05f) && keys.Steps >= 5,
          "a keyboard turn moves at a constant 9 degrees per 50 ms");
    Run const wrapped = run(p50, TURN_PI / 2.0f, 20, UINT32_MAX - 100, 17, false, false);
    check(wrapped.Ended && wrapped.FinalOffDeg <= TURN_ERROR_MAX_DEG && wrapped.Steps >= 3,
          "a turn survives the clock's wrap");

    // Someone else turns the bot: the turn ends
    {
        TurnBotState state;
        state.Params = p1;
        state.Begin(PlanTurn(p1, 0.0f, TURN_PI, 1000, 23), 1, 1000);
        TurnStepOut const first = StepTurn(state, 1020, 0.0f, false, 0.0f);
        TurnStepOut const second = StepTurn(state, 1040, first.Orientation + 0.5f, false, 0.0f);
        check(first.Write && second.Abandoned && !state.Active(), "a foreign turn ends the bot's own");
    }
    // The correction's target gone: it is dropped
    {
        TurnBotState state;
        state.Params = p1;
        TurnPlan plan = PlanTurn(p1, 0.0f, TURN_PI / 2.0f, 1000, 29);
        plan.Correct = true;
        state.Begin(plan, 1, 1000);
        float orientation = 0.0f;
        uint32 nowMs = 1000;
        while (state.Active() && nowMs < 5000)
        {
            nowMs += 20;
            TurnStepOut const out = StepTurn(state, nowMs, orientation, false, 0.0f);
            if (out.Write)
                orientation = out.Orientation;
        }

        check(!state.Active() && state.Corrections == 0, "without its target the correction is dropped");
    }
    // A direction turn (blink back: the back to target 7 at 0 degrees, the bot facing it): Turn, Wait while its
    // flick runs, Ready after it; another target's turn, an abandoned one or a stale one is no help
    {
        TurnBotState state;
        state.Params = p1;
        float const goal = TURN_PI;
        bool const first = TurnDirectionNext(state, 7, 0.0f, goal, 1000) == TurnDirectionStep::Turn;
        TurnPlan plan = PlanTurn(p1, 0.0f, goal, 1000, 31);
        plan.Correct = false;
        state.Begin(plan, 0, 1000);
        state.DirectionKey = 7;
        bool const waits = TurnDirectionNext(state, 7, 0.0f, goal, 1000) == TurnDirectionStep::Wait;
        bool const otherTurns = TurnDirectionNext(state, 8, 0.0f, goal, 1000) == TurnDirectionStep::Turn;
        float orientation = 0.0f;
        uint32 nowMs = 1000;
        while (state.Active() && nowMs < 5000)
        {
            nowMs += 20;
            TurnStepOut const out = StepTurn(state, nowMs, orientation, false, 0.0f);
            if (out.Write)
                orientation = out.Orientation;
        }

        bool const ready = TurnDirectionNext(state, 7, orientation, goal, nowMs) == TurnDirectionStep::Ready;
        bool const farOff = TurnDirectionNext(state, 7, goal + TURN_PI / 2.0f, goal, nowMs) == TurnDirectionStep::Turn;
        bool const stale =
            TurnDirectionNext(state, 7, orientation, goal, nowMs + TURN_MAX_LEG_MS + 1) == TurnDirectionStep::Turn ||
            std::fabs(TurnDelta(orientation, goal)) <= TURN_DIRECTION_READY_DEG * degree;
        bool const facing =
            TurnDirectionNext(TurnBotState{}, 9, goal + 5.0f * degree, goal, 1000) == TurnDirectionStep::Ready;
        state.Begin(plan, 3, nowMs);
        bool const cleared = state.DirectionKey == 0;
        check(first && waits && otherTurns && ready && farOff && stale && facing && cleared,
              "a direction turn waits for its flick, then the cast goes; another, far-off or stale turn turns anew");
    }
    // The checks "set facing" takes for a half turn at skill 1 (one check every 100 ms, the stepper every 20 ms): the
    // first only, for the turn goes on by itself
    {
        TurnBotState state;
        state.Params = p1;
        state.Params.KeyboardPct = 0;
        float orientation = TURN_PI;
        uint32 taken = 0;
        uint32 skipped = 0;
        for (uint32 nowMs = 1000; nowMs <= 3000; nowMs += 20)
        {
            TurnStepOut const out = StepTurn(state, nowMs, orientation, true, 0.0f);
            if (out.Write)
                orientation = out.Orientation;
            if (nowMs % 100 != 0 || std::fabs(TurnDelta(orientation, 0.0f)) <= TURN_PI / 4.0f)
                continue;
            if (state.TurningTo(5))
            {
                ++skipped;
                continue;
            }
            ++taken;
            state.Begin(PlanTurn(state.Params, orientation, 0.0f, nowMs, TurnHash(1, nowMs, state.Turns)), 5, nowMs);
        }
        bool const otherTarget = state.TurningTo(6);
        check(taken == 1 && skipped >= 1 && !otherTarget && !state.TurningTo(5),
              "a turn under way to the target takes one check of set facing, not one after the other");
    }
    // Blink back against "set facing" (the AI's checks every 100 ms, the stepper every 20 ms, the target 5 at 0
    // degrees, the bot facing it): "set facing" (relevance 37 over blink back's 35) turns to the target while it is
    // outside +-45 degrees, unless a direction turn holds (hold); else blink back's direction turn (the back to the
    // target), cast once Ready or Snap. otherSnaps: someone else turns the bot back to the target at every check while
    // a turn runs, so no turn can finish. The cast's ms (0: none within 6 s)
    auto const blinkCastMs = [&](TurnParams const& params, bool hold, bool otherSnaps, bool& snapped) -> uint32
    {
        TurnBotState state;
        state.Params = params;
        float orientation = 0.0f;
        uint64 const target = 5;
        snapped = false;
        for (uint32 nowMs = 1000; nowMs <= 7000; nowMs += 20)
        {
            TurnStepOut const out = StepTurn(state, nowMs, orientation, true, 0.0f);
            if (out.Write)
                orientation = out.Orientation;

            if (nowMs % 100 != 0)
                continue;

            if (otherSnaps && state.Turning())
                orientation = 0.0f;

            bool const facing = std::fabs(TurnDelta(orientation, 0.0f)) <= TURN_PI / 4.0f;
            if (!facing && !(hold && TurnDirectionHolds(state, nowMs)))
            {
                // "set facing": Face's turn to the target (a turn under way to it goes on)
                if (!state.Turning() || state.TargetGuid != target)
                    state.Begin(PlanTurn(params, orientation, 0.0f, nowMs, TurnHash(1, nowMs, state.Turns)), target,
                                nowMs);

                continue;
            }

            TurnDirectionStep const step = TurnDirectionNext(state, target, orientation, TURN_PI, nowMs);
            if (step == TurnDirectionStep::Ready || step == TurnDirectionStep::Snap)
            {
                snapped = step == TurnDirectionStep::Snap;
                TurnDirectionEnd(state);
                return nowMs;
            }

            if (step == TurnDirectionStep::Turn)
                TurnDirectionBegin(state,
                                   PlanTurn(params, orientation, TURN_PI, nowMs, TurnHash(2, nowMs, state.Turns)),
                                   target, nowMs);
        }

        return 0u;
    };
    {
        bool snapped = false;
        bool casts = true;
        for (TurnParams const& params : {p99, p50, p1})
        {
            uint32 const castMs = blinkCastMs(params, true, false, snapped);
            casts = casts && castMs != 0 && castMs - 1000 <= TURN_MAX_LEG_MS && !snapped;
        }

        // Without the hold "set facing" turns the bot back at every check: only the give-up casts
        blinkCastMs(p99, false, false, snapped);
        bool const loopedFast = snapped;
        blinkCastMs(p1, false, false, snapped);
        bool const loopedSlow = snapped;
        uint32 const givenUpMs = blinkCastMs(p1, true, true, snapped);
        bool const givesUp = givenUpMs != 0 && snapped && givenUpMs - 1000 <= TURN_DIRECTION_GIVE_UP_MS + 200;
        check(casts && loopedFast && loopedSlow && givesUp,
              "blink back's direction turn holds \"set facing\" off, so it casts after its flick (without the hold "
              "only the give-up casts); a turn that cannot finish gives up and casts after TURN_DIRECTION_GIVE_UP_MS");
    }

    // 13e-decide: the snap trace line names every reason and caller apart
    check(std::string(TurnSnapWhyName(TurnSnapWhy::Moving)) != TurnSnapWhyName(TurnSnapWhy::NoControl) &&
              std::string(TurnSnapWhyName(TurnSnapWhy::NoControl)) != TurnSnapWhyName(TurnSnapWhy::NotHere) &&
              std::string(TurnSnapSiteName(TurnSnapSite::Other)) == "other" &&
              std::string(TurnSnapSiteName(TurnSnapSite::SetFacing)) == "set facing",
          "the snap's reasons and callers have their own names");
    bool sitesApart = true;
    for (uint8 a = 0; a <= static_cast<uint8>(TurnSnapSite::Emote); ++a)
        for (uint8 b = 0; b < a; ++b)
            sitesApart = sitesApart && std::string(TurnSnapSiteName(static_cast<TurnSnapSite>(a))) !=
                                           TurnSnapSiteName(static_cast<TurnSnapSite>(b));

    check(sitesApart, "every caller of the door has its own name");
    RunTurnDoorChecks(check);
}

#endif
