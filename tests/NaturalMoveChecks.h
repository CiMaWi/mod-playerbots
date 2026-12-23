/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NATURALMOVECHECKS_H
#define PLAYERBOTS_NATURALMOVECHECKS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include "NaturalMove.h"

constexpr uint32 TRACK_SELFTEST_BOTS = 24;     // simulated chasers per skill and run in RunTrackChecks
constexpr uint32 TRACK_SELFTEST_DRAWS = 4000;  // lag and gain draws per skill in RunTrackChecks
constexpr float TRACK_SELFTEST_RUN = 0.007f;   // the simulated target's run speed (yards per ms)

// tests/tactics-selftest, suite track: the numbers by skill, the draws, the ring, then simulated chases
// (a call every 100 ms, as the AI's checks) on a straight run, a circle and a zigzag: the prediction error falls with
// skill, every level misses a sudden turn (at its first call after it and over the lag and a sample gap after it,
// leading along the old heading), the turn rate helps on the circle and the pattern on the zigzag
template <typename Check>
void RunTrackChecks(Check&& check)
{
    TrackConfig const config;
    auto const attributesAt = [](uint8 ability)
    {
        BotAttributeValues values;
        for (uint32 index = 0; index < BOT_ATTRIBUTE_COUNT; ++index)
            values.Value[index] = index >= BOT_ABILITY_COUNT ? 50 : ability;

        return values;
    };
    auto const paramsAt = [&](uint8 skill) { return ComputeTrackParams(skill, attributesAt(skill), 1.0f, config); };
    auto const within = [](float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; };

    // The numbers by skill
    TrackParams const p99 = paramsAt(99);
    TrackParams const p1 = paramsAt(1);
    TrackParams const p0 = ComputeTrackParams(0, attributesAt(0), 1.0f, config);
    check(p1.LagMs == config.LagMsAtSkill1 && p99.LagMs == config.LagMsAtSkill99,
          "the lag runs from LagMsAtSkill1 to LagMsAtSkill99");
    check(p0.LagMs == p99.LagMs && p0.Pattern && within(p0.Gain, p99.Gain, 1e-5f), "skill 0 is full ability");
    check(p1.Level() == TrackLevel::LastSeen && paramsAt(40).Level() == TrackLevel::Velocity &&
              paramsAt(55).Level() == TrackLevel::TurnRate && paramsAt(70).Level() == TrackLevel::Pattern,
          "the levels: last seen, velocity from 35, turn rate from 50, pattern from 65");
    check(within(p1.Gain, 0.0f, 1e-5f) && within(p99.Gain, 0.9f, 1e-5f) && p1.HistoryMs == 0 && p99.HistoryMs == 1500,
          "the gain runs from 0 to 0.9 and the history from 0 to 1500 ms");
    bool lagFalls = true;
    bool gainRises = true;
    for (uint8 skill = 2; skill <= 99; ++skill)
    {
        lagFalls = lagFalls && paramsAt(skill).LagMs <= paramsAt(skill - 1).LagMs;
        gainRises = gainRises && paramsAt(skill).Gain >= paramsAt(skill - 1).Gain;
    }

    check(lagFalls && gainRises, "the lag falls and the gain rises with skill");

    // The draws: log-normal around the medians
    {
        TrackRing ring;
        for (uint32 index = 0; index <= 30; ++index)
            ring.Push(TrackSample{index * 100, 0.7f * static_cast<float>(index), 0.0f, 0.0f}, MaxTrackRingSamples);

        std::array<uint32, TRACK_SELFTEST_DRAWS> lags{};
        std::array<float, TRACK_SELFTEST_DRAWS> gains{};
        for (uint32 index = 0; index < TRACK_SELFTEST_DRAWS; ++index)
        {
            TrackPrediction const prediction =
                TrackPredict(ring, paramsAt(50), config, 3000, TrackHash(9, 3000, index));
            lags[index] = prediction.LagMs;
            gains[index] = prediction.Gain;
        }

        std::sort(lags.begin(), lags.end());
        std::sort(gains.begin(), gains.end());
        float const lagMedian = static_cast<float>(paramsAt(50).LagMs);
        float const p90 = std::exp(1.2816f * 0.25f);
        check(within(static_cast<float>(lags[TRACK_SELFTEST_DRAWS / 2]), lagMedian, lagMedian * 0.03f) &&
                  within(static_cast<float>(lags[TRACK_SELFTEST_DRAWS * 9 / 10]), lagMedian * p90, lagMedian * 0.05f) &&
                  within(static_cast<float>(lags[TRACK_SELFTEST_DRAWS / 10]), lagMedian / p90, lagMedian * 0.05f),
              "the lag draw is log-normal around the median (sigma 25 %)");
        check(within(gains[TRACK_SELFTEST_DRAWS / 2], paramsAt(50).Gain, paramsAt(50).Gain * 0.03f) &&
                  gains[TRACK_SELFTEST_DRAWS - 1] <= TRACK_MAX_GAIN,
              "the gain draw is log-normal around the median and capped");
    }

    // The ring
    {
        TrackRing ring;
        TrackPoint point;
        check(!TrackPositionAt(ring, 100, 0, point), "an empty ring has no position");
        for (uint32 index = 0; index < 40; ++index)
            ring.Push(TrackSample{index * 100, static_cast<float>(index), 0.0f, 0.0f}, 16);

        bool covered = true;
        TrackPositionAt(ring, 3900, 250, point, &covered);
        bool const middle = within(point.X, 36.5f, 1e-4f) && covered;
        TrackPositionAt(ring, 3950, 0, point, &covered);
        bool const newest = within(point.X, 39.0f, 1e-4f) && covered;
        TrackPositionAt(ring, 3900, 5000, point, &covered);
        check(ring.Count == 16 && ring.At(0).Ms == 3900 && ring.At(15).Ms == 2400 && middle && newest &&
                  within(point.X, 24.0f, 1e-4f) && !covered,
              "the ring keeps RingSamples, interpolates and clamps to its newest and oldest sample");
        float vx = 0.0f;
        float vy = 0.0f;
        check(TrackVelocityAt(ring, 3900, 100, 250, vx, vy) && within(vx, 0.01f, 1e-6f) &&
                  !TrackVelocityAt(ring, 3900, 1400, 250, vx, vy),
              "the velocity is read where the ring reaches");
        // Clock wrap
        TrackRing wrapped;
        uint32 const base = 0xFFFFFF00u;
        for (uint32 index = 0; index < 6; ++index)
            wrapped.Push(TrackSample{base + index * 100, static_cast<float>(index), 0.0f, 0.0f}, 16);

        TrackPositionAt(wrapped, base + 500, 150, point);
        check(within(point.X, 3.5f, 1e-4f), "the ring works across the clock's wrap");
    }

    // Observation: the gap, a new target, a stale ring
    {
        TrackBotState state;
        state.Params = p99;
        uint32 const gap = TrackSampleGapMs(p99, config);
        check(gap == 111 && TrackSampleGapMs(p1, config) == config.SampleMs,
              "the sample gap widens so that the ring covers the lag and the history");
        TrackObserve(state, config, 1, 1000, 0.0f, 0.0f, 0.0f);
        TrackObserve(state, config, 1, 1000 + gap - 1, 1.0f, 0.0f, 0.0f);
        bool const held = state.Ring.Count == 1;
        TrackObserve(state, config, 1, 1000 + gap, 1.0f, 0.0f, 0.0f);
        bool const pushed = state.Ring.Count == 2;
        TrackObserve(state, config, 2, 1000 + 2 * gap, 1.0f, 0.0f, 0.0f);
        bool const newTarget = state.Ring.Count == 1 && state.TargetGuid == 2;
        TrackObserve(state, config, 2, 1000 + 2 * gap + TRACK_STALE_MS + 1, 1.0f, 0.0f, 0.0f);
        check(held && pushed && newTarget && state.Ring.Count == 1 && state.Restarts == 3,
              "one sample per gap; a new target and a stale ring start again");
    }

    // The feed (TrackFeed): a chase, a pause of 1500 ms without chase calls (an in-range cast), a chase again. Fed
    // only by chase calls the ring is stale then and the chaser runs to the true position; fed at every check (100
    // ms) it sees the target at least its lag ago. The feed leaves another target's live ring alone.
    {
        TrackParams const p80 = paramsAt(80);
        auto const after = [&](bool feed)
        {
            TrackBotState state;
            state.Params = p80;
            for (uint32 ms = 1000; ms <= 4000; ms += 100)
            {
                float const x = TRACK_SELFTEST_RUN * static_cast<float>(ms);
                if (ms <= 1500 || ms == 3000)
                    TrackObserve(state, config, 1, ms, x, 0.0f, 0.0f);
                else if (feed)
                    TrackFeed(state, config, 1, ms, x, 0.0f, 0.0f);

                if (ms == 3000)
                    return std::make_pair(TrackPredict(state.Ring, state.Params, config, ms, TrackHash(5, ms, 0)),
                                          state.Restarts);
            }

            return std::make_pair(TrackPrediction{}, 0u);
        };
        auto const [unfed, unfedRestarts] = after(false);
        auto const [fed, fedRestarts] = after(true);
        check(unfed.SeenAgeMs == 0 && unfedRestarts == 2,
              "fed only by chase calls, a chase after a pause starts the ring again and sees the true position");
        check(fed.SeenAgeMs >= fed.LagMs && fed.SeenAgeMs > 0 && fedRestarts == 1 && fed.Mode != TrackMode::LastSeen,
              "fed at every check, a chase after a pause sees the target its lag ago and predicts from there");

        TrackBotState state;
        state.Params = p80;
        TrackObserve(state, config, 2, 1000, 0.0f, 0.0f, 0.0f);
        bool const kept = !TrackFeed(state, config, 1, 1000 + TRACK_STALE_MS, 5.0f, 0.0f, 0.0f) &&
                          state.TargetGuid == 2 && state.Restarts == 1;
        bool const taken = TrackFeed(state, config, 1, 1000 + TRACK_STALE_MS + 1, 5.0f, 0.0f, 0.0f) &&
                           state.TargetGuid == 1 && state.Restarts == 2;
        check(kept && taken, "the feed keeps another target's live ring and takes a stale one");
    }

    // The simulated chases: the target's true path, a call every 100 ms with each chaser's own phase
    struct Path
    {
        char const* Name;
        uint32 Kind;  // 0 straight, 1 circle, 2 zigzag, 3 a sudden turn at 4000 ms
    };
    auto const positionAt = [](uint32 kind, uint32 ms)
    {
        float const t = static_cast<float>(ms);
        switch (kind)
        {
            case 1:
            {
                float const radius = 10.0f;
                float const angle = TRACK_SELFTEST_RUN * t / radius;
                return TrackPoint{radius * std::cos(angle), radius * std::sin(angle), 0.0f};
            }
            case 2:
            {
                // Legs of 700 ms at +-45 degrees from the drift
                uint32 const legMs = 700;
                float const side = TRACK_SELFTEST_RUN * std::sqrt(0.5f);
                uint32 const legs = ms / legMs;
                float const into = static_cast<float>(ms % legMs);
                float const y = (legs % 2 == 0 ? into : static_cast<float>(legMs) - into) * side;
                return TrackPoint{side * t, y, 0.0f};
            }
            case 3:
            {
                if (ms <= 4000)
                    return TrackPoint{TRACK_SELFTEST_RUN * t, 0.0f, 0.0f};

                return TrackPoint{TRACK_SELFTEST_RUN * 4000.0f, TRACK_SELFTEST_RUN * (t - 4000.0f), 0.0f};
            }
            default:
                return TrackPoint{TRACK_SELFTEST_RUN * t, 0.0f, 0.0f};
        }
    };
    // The mean error (yards) of the predicted point against the true position now, over chasers and calls; with
    // Pattern/TurnRate overrides for the comparisons. The sudden turn is read over turnWindowMs after the turn (100:
    // at its first call after it).
    struct Result
    {
        float Error = 0.0f;
        float AlongNew = 0.0f;      // sudden turn: the prediction's progress along the new heading
        float TrueAlongNew = 0.0f;  // sudden turn: the target's true progress along the new heading
        float LeadOld = 0.0f;       // sudden turn: the lead (predicted minus seen point) along the old heading
        float LeadNew = 0.0f;       // sudden turn: the lead along the new heading
        float PatternShare = 0.0f;
    };
    auto const chase = [&](TrackParams const& params, uint32 kind, uint32 turnWindowMs)
    {
        Result result;
        uint32 count = 0;
        uint32 patterns = 0;
        for (uint32 bot = 0; bot < TRACK_SELFTEST_BOTS; ++bot)
        {
            TrackBotState state;
            state.Params = params;
            uint32 const phase = (bot * 37) % 100;
            for (uint32 ms = phase; ms <= 8000; ms += 100)
            {
                TrackPoint const now = positionAt(kind, ms);
                TrackObserve(state, config, 1, ms, now.X, now.Y, now.Z);
                bool const measured = kind == 3 ? ms > 4000 && ms <= 4000 + turnWindowMs : ms >= 3000;
                if (!measured)
                    continue;

                TrackPrediction const prediction =
                    TrackPredict(state.Ring, state.Params, config, ms, TrackHash(bot + 1, ms, state.Calls++));
                result.Error += TrackDistance2d(prediction.Point, now);
                result.AlongNew += prediction.Point.Y;
                result.TrueAlongNew += now.Y;
                result.LeadOld += prediction.Point.X - prediction.Seen.X;
                result.LeadNew += prediction.Point.Y - prediction.Seen.Y;
                patterns += prediction.Mode == TrackMode::Pattern ? 1 : 0;
                ++count;
            }
        }

        if (count > 0)
        {
            result.Error /= static_cast<float>(count);
            result.AlongNew /= static_cast<float>(count);
            result.TrueAlongNew /= static_cast<float>(count);
            result.LeadOld /= static_cast<float>(count);
            result.LeadNew /= static_cast<float>(count);
            result.PatternShare = static_cast<float>(patterns) / static_cast<float>(count);
        }

        return result;
    };
    auto const simulate = [&](TrackParams const& params, uint32 kind) { return chase(params, kind, 100); };

    std::array<uint8, 6> const skills = {1, 30, 45, 60, 80, 99};
    for (Path const& path : {Path{"straight run", 0}, Path{"circle", 1}, Path{"zigzag", 2}})
    {
        bool falls = true;
        float previous = 1e9f;
        std::string errors;
        for (uint8 skill : skills)
        {
            float const error = simulate(paramsAt(skill), path.Kind).Error;
            falls = falls && error < previous;
            previous = error;
            errors += (errors.empty() ? "" : "/") + std::to_string(static_cast<int>(error * 100.0f + 0.5f));
        }

        check(falls, std::string("the prediction error falls with skill on a ") + path.Name +
                         " (cyd at skill 1/30/45/60/80/99: " + errors + ")");
    }

    // A sudden turn: no level reads it before it sees it (at the first call after the turn the prediction runs on
    // along the old heading: less than half the new heading's progress, an error of at least half of it)
    {
        float const progress = TRACK_SELFTEST_RUN * 50.0f;  // the mean progress on the new heading at that call
        bool missed = true;
        std::string errors;
        for (uint8 skill : skills)
        {
            Result const result = simulate(paramsAt(skill), 3);
            missed = missed && result.AlongNew < progress * 0.5f && result.Error >= progress * 0.5f;
            errors += (errors.empty() ? "" : "/") + std::to_string(static_cast<int>(result.Error * 100.0f + 0.5f));
        }

        check(missed, "every level misses a sudden turn (cyd at skill 1/30/45/60/80/99: " + errors + ")");
    }

    // Over the whole window in which the turn hides (the lag and one sample gap after it) no level anticipates the new
    // heading (less than a quarter of the target's mean progress on it, an error of at least half of it), and the lead
    // keeps pointing along the old heading (no lead below the velocity level)
    {
        bool missed = true;
        bool ledOld = true;
        std::string errors;
        std::string leads;
        auto const cyd = [](float yards) { return std::to_string(static_cast<int>(std::lround(yards * 100.0f))); };
        for (uint8 skill : skills)
        {
            TrackParams const params = paramsAt(skill);
            Result const result = chase(params, 3, params.LagMs + TrackSampleGapMs(params, config));
            missed =
                missed && result.AlongNew < result.TrueAlongNew * 0.25f && result.Error >= result.TrueAlongNew * 0.5f;
            ledOld = ledOld && (params.Level() == TrackLevel::LastSeen
                                    ? std::fabs(result.LeadOld) < 1e-4f && std::fabs(result.LeadNew) < 1e-4f
                                    : result.LeadOld > 0.0f && result.LeadOld > 2.0f * std::fabs(result.LeadNew));
            errors += (errors.empty() ? "" : "/") + cyd(result.AlongNew) + ":" + cyd(result.TrueAlongNew);
            leads += (leads.empty() ? "" : "/") + cyd(result.LeadOld) + ":" + cyd(result.LeadNew);
        }

        check(missed,
              "every level misses a sudden turn over the lag and a sample gap after it (cyd on the new "
              "heading, predicted:true, at skill 1/30/45/60/80/99: " +
                  errors + ")");
        check(ledOld,
              "after a sudden turn the lead keeps pointing along the old heading (cyd old:new at skill "
              "1/30/45/60/80/99: " +
                  leads + ")");
    }

    // The turn rate helps on the circle, the pattern on the zigzag (the same bot without them)
    {
        TrackParams arcOff = paramsAt(60);
        arcOff.TurnRate = false;
        check(simulate(paramsAt(60), 1).Error < simulate(arcOff, 1).Error, "the turn rate tracks a circle better");
        TrackParams patternOff = p99;
        patternOff.Pattern = false;
        Result const withPattern = simulate(p99, 2);
        check(withPattern.PatternShare > 0.5f && withPattern.Error < simulate(patternOff, 2).Error,
              "a skilled bot reads the zigzag's pattern and tracks it better");
        check(simulate(p99, 0).PatternShare == 0.0f, "a straight run shows no pattern");
    }

    // Standing, the lead cap
    {
        TrackRing ring;
        for (uint32 index = 0; index < 16; ++index)
            ring.Push(TrackSample{index * 100, 5.0f + 0.001f * static_cast<float>(index), 3.0f, 1.0f}, 16);

        TrackPrediction const standing = TrackPredict(ring, p99, config, 1500, TrackHash(3, 1500, 0));
        check(standing.Mode == TrackMode::Standing && TrackDistance2d(standing.Point, standing.Seen) == 0.0f,
              "a standing target is where it was seen");
        TrackRing fast;
        for (uint32 index = 0; index < 16; ++index)
            fast.Push(TrackSample{index * 100, 5.0f * static_cast<float>(index), 0.0f, 0.0f}, 16);

        TrackParams slow = p99;
        slow.LagMs = 1000;
        TrackPrediction const capped = TrackPredict(fast, slow, config, 1500, TrackHash(3, 1500, 1));
        check(capped.Capped &&
                  within(TrackDistance2d(capped.Point, capped.Seen), static_cast<float>(config.MaxLeadYards), 1e-3f),
              "the lead is capped at MaxLeadYards");
        TrackRing single;
        single.Push(TrackSample{1000, 1.0f, 2.0f, 3.0f}, 16);
        TrackPrediction const fresh = TrackPredict(single, p99, config, 1000, TrackHash(3, 1000, 2));
        check(fresh.Point.X == 1.0f && fresh.Point.Y == 2.0f && fresh.Point.Z == 3.0f,
              "a fresh ring aims at its one sample");
    }

    // Stuck chasers (reach 5 yd): a standing one, one running at an equal distance, one within reach
    {
        float const reach = 5.0f;
        uint32 const stuckMs = config.StuckMs;
        TrackBotState state;
        auto const aim = [&](float distance, uint32 ms)
        { return TrackAimTrue(state, distance, reach, 0.0f, 0.0f, ms, stuckMs); };
        // Chase calls every 100 ms (a gap over TRACK_STALE_MS would start a new count)
        auto const aimEvery = [&](float distance, uint32 fromMs, uint32 toMs, bool want)
        {
            bool all = true;
            for (uint32 ms = fromMs; ms < toMs; ms += 100)
                all = all && aim(distance, ms) == want;

            return all;
        };
        bool const first = !aim(10.0f, 1000);
        bool const closing = !aim(8.5f, 1100);
        bool const waiting = aimEvery(8.4f, 1200, 1100 + stuckMs, false);
        bool const stuck = aim(8.4f, 1100 + stuckMs);
        bool const holds = aimEvery(8.4f, 1100 + stuckMs + 100, 1100 + stuckMs + TRACK_TRUE_AIM_MS, true);
        bool const again = !aim(8.4f, 1100 + stuckMs + TRACK_TRUE_AIM_MS);
        check(first && closing && waiting && stuck && holds && again && state.Unsticks == 1,
              "a chaser out of reach that neither closed nor ran for StuckMs aims at the true position for a while, "
              "then tracks again");
        bool const escaped = !aim(30.0f, 1200 + stuckMs + TRACK_TRUE_AIM_MS);
        check(escaped && state.BestDistance == 30.0f, "a target far away starts a new count");

        TrackBotState running;
        bool runningFree = true;
        for (uint32 ms = 1000; ms <= 1000 + 3 * stuckMs; ms += 100)
        {
            float const x = TRACK_SELFTEST_RUN * static_cast<float>(ms);
            runningFree = runningFree && !TrackAimTrue(running, 10.0f, reach, x, 0.0f, ms, stuckMs);
        }

        check(runningFree && running.Unsticks == 0, "a chase at an equal distance (the chaser runs) is not stuck");
        TrackBotState holding;
        bool holdingFree = true;
        for (uint32 ms = 1000; ms <= 1000 + 3 * stuckMs; ms += 100)
            holdingFree = holdingFree && !TrackAimTrue(holding, 4.5f, reach, 0.0f, 0.0f, ms, stuckMs);

        check(holdingFree && holding.Unsticks == 0, "a bot within its reach (holding its range) is not stuck");

        // A caster in reach at its last chase call, then a pause of StuckMs + 500 ms without chase calls (it cast
        // standing; the feed kept the ring live), then a chase to a target 3 yd out of reach: a new count, no unstick
        TrackBotState paused;
        bool const inReach = !TrackAimTrue(paused, reach - 0.5f, reach, 0.0f, 0.0f, 1000, stuckMs);
        bool const afterPause = !TrackAimTrue(paused, reach + 3.0f, reach, 0.0f, 0.0f, 1000 + stuckMs + 500, stuckMs);
        bool const counts = !TrackAimTrue(paused, reach + 3.0f, reach, 0.0f, 0.0f, 1100 + stuckMs + 500, stuckMs);
        check(inReach && afterPause && counts && paused.Unsticks == 0 && paused.BestAtMs == 1000 + stuckMs + 500,
              "the first chase after a pause of StuckMs starts a new count (no unstick from the mark before it)");
    }

    // 13e-decide: the chase refresh (Track.RefreshMs 250): a waited-for move 250 ms old and a point 1.5 yd away
    check(TrackRefreshDue(10250, 10000, 1.5f, 250) && !TrackRefreshDue(10249, 10000, 1.5f, 250) &&
              !TrackRefreshDue(10500, 10000, 0.9f, 250) && !TrackRefreshDue(10500, 10000, 1.5f, 0) &&
              !TrackRefreshDue(10500, 0, 1.5f, 250),
          "a tracked chase refreshes a move 250 ms old by more than 1 yd; RefreshMs 0 keeps the hold");
}

#endif
