/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NATURALREACTIONCHECKS_H
#define PLAYERBOTS_NATURALREACTIONCHECKS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include "BotAttributes.h"
#include "NaturalReaction.h"
#include "TacticGate.h"

// Pure checks of the natural reaction (NaturalReaction.h) with the configured numbers on synthetic hashes, skills and
// times; no bots
template <typename Check, typename Say>
void RunReactionChecks(Check&& check, Say&& say, ReactionParams const& params, float exponent)
{
    auto const within = [](double value, double expected, double tolerance)
    { return std::fabs(value - expected) <= tolerance * std::fabs(expected); };

    constexpr uint32 Draws = 10000;

    // The probit against known quantiles, and increasing
    check(std::fabs(Probit(0.5)) < 1e-9 && std::fabs(Probit(0.975) - 1.959963985) < 1e-6 &&
              std::fabs(Probit(0.025) + 1.959963985) < 1e-6 && std::fabs(Probit(0.001) + 3.090232306) < 1e-6,
          "probit quantiles");
    bool increasing = true;
    for (uint32 step = 2; step < 1000; ++step)
        increasing = increasing && Probit(step / 1000.0) > Probit((step - 1) / 1000.0);

    check(increasing, "probit not increasing");
    check(UnitFromHash(0) > 0.0 && UnitFromHash(~0ULL) < 1.0, "unit from hash leaves (0, 1)");

    // 10 000 events per skill: the median of the draws is the configured median and the spread of their logarithms
    // the configured sigma (+-5 %); the minimum holds; a hash always gives the same time
    for (uint8 skill : {1, 20, 50, 80, 99})
    {
        ReactionState const state = ComputeReactionState(params, skill, exponent);
        float const position = SkillPosition(skill);
        double const median = SkillLerp(params.MedianMsAtSkill1, params.MedianMsAtSkill99, position, exponent);
        double const sigma = SkillLerp(params.SigmaAtSkill1, params.SigmaAtSkill99, position, exponent);
        std::vector<double> raw;
        raw.reserve(Draws);
        double sum = 0.0;
        double sumSquares = 0.0;
        uint32 belowMin = 0;
        uint32 raised = 0;
        bool stable = true;
        for (uint32 draw = 0; draw < Draws; ++draw)
        {
            uint64 const hash = ReactionEventHash(1000 + draw, static_cast<uint8>(1 + draw % 6), draw * 7919);
            double const value = ReactionRawMs(state, hash);
            raw.push_back(value);
            sum += std::log(value);
            sumSquares += std::log(value) * std::log(value);
            uint32 const clamped = ReactionMs(state, params.MinMs, hash);
            belowMin += clamped < params.MinMs ? 1 : 0;
            raised += value < params.MinMs ? 1 : 0;
            stable = stable && clamped == ReactionMs(state, params.MinMs, hash);
        }

        std::nth_element(raw.begin(), raw.begin() + Draws / 2, raw.end());
        double const measuredMedian = raw[Draws / 2];
        double const mean = sum / Draws;
        double const measuredSigma = std::sqrt(std::max(0.0, sumSquares / Draws - mean * mean));
        check(within(measuredMedian, median, 0.05),
              std::format("skill {}: median {:.1f} ms, configured {:.1f}", skill, measuredMedian, median));
        check(sigma == 0.0 ? measuredSigma < 1e-6 : within(measuredSigma, sigma, 0.05),
              std::format("skill {}: sigma {:.4f}, configured {:.4f}", skill, measuredSigma, sigma));
        check(belowMin == 0 && stable,
              std::format("skill {}: {} draws under the minimum, stable {}", skill, belowMin, stable ? "yes" : "no"));
        say(
            std::format("skill {}: median {:.1f} ms (configured {:.1f}), sigma "
                        "{:.4f} ({:.4f}), raised to the minimum {:.1f} %",
                        skill, measuredMedian, median, measuredSigma, sigma, raised * 100.0 / Draws));
    }

    // The penalty of an event behind the bot and the cost of a change of focus, each within its range
    bool behindOk = true;
    bool switchOk = true;
    double behindSum = 0.0;
    double switchSum = 0.0;
    for (uint32 draw = 0; draw < Draws; ++draw)
    {
        uint64 const hash = SplitMix64(draw ^ ReactionSalt::Event);
        uint32 const behind = BehindPenaltyMs(params, hash);
        uint32 const switched = SwitchCostMs(params, hash);
        behindOk = behindOk && behind >= params.BehindMinMs && behind <= params.BehindMaxMs;
        switchOk = switchOk && switched >= params.SwitchMinMs && switched <= params.SwitchMaxMs;
        behindSum += behind;
        switchSum += switched;
    }

    double const behindMid = (params.BehindMinMs + params.BehindMaxMs) / 2.0;
    double const switchMid = (params.SwitchMinMs + params.SwitchMaxMs) / 2.0;
    check(behindOk && (behindMid == 0.0 || within(behindSum / Draws, behindMid, 0.05)),
          std::format("behind penalty mean {:.1f} ms, expected {:.1f}", behindSum / Draws, behindMid));
    check(switchOk && (switchMid == 0.0 || within(switchSum / Draws, switchMid, 0.05)),
          std::format("switch cost mean {:.1f} ms, expected {:.1f}", switchSum / Draws, switchMid));

    // The focus: elsewhere for another category within FocusTimeoutMs, never without one
    ReactionFocus const focus{1, 10000};
    check((params.FocusTimeoutMs <= 100 || ReactionFocusElsewhere(focus, params, 3, 10100)) &&
              !ReactionFocusElsewhere(focus, params, 1, 10100) &&
              !ReactionFocusElsewhere(focus, params, 3, 10000 + params.FocusTimeoutMs) &&
              !ReactionFocusElsewhere(ReactionFocus(), params, 3, 100),
          "the focus is not elsewhere for another category within FocusTimeoutMs only");

    // The cadence's stagger: upstream's guid % 201 at 200, at most StaggerMs
    bool staggerOk = true;
    for (uint64 const guid : {1ULL, 200ULL, 201ULL, 4242ULL, 987654321ULL})
        staggerOk = staggerOk && CheckStaggerMs(guid, UPSTREAM_CHECK_STAGGER_MS) == guid % 201 &&
                    CheckStaggerMs(guid, 20) <= 20 && CheckStaggerMs(guid, 0) == 0;

    check(staggerOk, "the check stagger is not upstream's guid % 201 at 200, or exceeds StaggerMs");

    // The cure and dispel triggers and the party dispel value: the cadence's interval while it runs, when faster
    check(ReactionCheckIntervalMs(1000, true, 100) == 100 && ReactionCheckIntervalMs(50, true, 100) == 50 &&
              ReactionCheckIntervalMs(1, true, 100) == 1,
          "a reaction trigger under the cadence does not check at min(its interval, CheckMs)");
    check(ReactionCheckIntervalMs(1000, false, 100) == 1000 && ReactionCheckIntervalMs(1, false, 20) == 1,
          "a reaction trigger without the cadence does not keep its own interval");

    // G0h3's reaction types, on a copy of the configured prices
    {
        ReactionParams on = params;
        // The load and anticipation checks need prices: fixed ones (the defaults), so a configured 0 cannot void them
        on.Load = ReactionLoadParams();
        on.Anticipate.ShareAt1 = 0.1f;
        on.Anticipate.ShareAt99 = 0.5f;
        auto const pricesAt = [&](uint8 attribute)
        {
            ReactionTypeInputs inputs;
            inputs.Speed = attribute;
            inputs.Wisdom = attribute;
            inputs.Focus = attribute;
            inputs.Dexterity = attribute;
            inputs.Foresight = attribute;
            return ComputeReactionTypeState(on, inputs, exponent);
        };
        ReactionTypeState const low = pricesAt(1);
        ReactionTypeState const mid = pricesAt(50);
        ReactionTypeState const high = pricesAt(99);
        // Choice: every doubling of the options adds the price (+-5 %, at least 1 ms of rounding), less at high Wisdom
        uint32 const maxOptions = on.Choice.MaxOptions;
        auto const hickOk = [&](ReactionTypeState const& prices)
        {
            bool ok = HickCostMs(prices, 0, maxOptions) == 0 && HickCostMs(prices, 1, maxOptions) == 0 &&
                      HickCostMs(prices, maxOptions * 2, maxOptions) == HickCostMs(prices, maxOptions, maxOptions);
            for (uint32 options = 1; options * 2 <= maxOptions; options *= 2)
            {
                double const added = static_cast<double>(HickCostMs(prices, options * 2, maxOptions)) -
                                     HickCostMs(prices, options, maxOptions);
                ok = ok && std::fabs(added - prices.HickMsPerDoubling) <=
                               std::max(1.0, 0.05 * static_cast<double>(prices.HickMsPerDoubling));
            }

            return ok;
        };
        check(hickOk(low) && hickOk(mid) && hickOk(high) &&
                  (low.HickMsPerDoubling == 0.0f || high.HickMsPerDoubling < low.HickMsPerDoubling),
              std::format("doubling the options does not add {:.1f} / {:.1f} / {:.1f} ms at Wisdom 1 / 50 / 99 "
                          "(+-5 %), or not less at high Wisdom",
                          low.HickMsPerDoubling, mid.HickMsPerDoubling, high.HickMsPerDoubling));
        // Load: each other open event costs time and misses, less at high Focus, and the top event keeps the protected
        // share of both off
        check(LoadPenaltyMs(low, 0, false) == 0 && LoadPenaltyMs(low, 1, false) == low.LoadMsPerEvent &&
                  LoadPenaltyMs(low, 2, false) == 2 * low.LoadMsPerEvent &&
                  LoadMissPercent(low, 1, false) == low.LoadMissPercentPerEvent &&
                  high.LoadMsPerEvent < low.LoadMsPerEvent &&
                  high.LoadMissPercentPerEvent < low.LoadMissPercentPerEvent &&
                  LoadPenaltyMs(high, 1, true) < LoadPenaltyMs(high, 1, false) &&
                  LoadPenaltyMs(low, 1, true) == LoadPenaltyMs(low, 1, false),
              std::format("the load of one event: {} ms and {} % at Focus 1, {} and {} at 99, {} ms for the top one",
                          LoadPenaltyMs(low, 1, false), LoadMissPercent(low, 1, false), LoadPenaltyMs(high, 1, false),
                          LoadMissPercent(high, 1, false), LoadPenaltyMs(high, 1, true)));

        // Ease: common < rare < focus target < new target at every Dexterity (the focus target at a new target's
        // price below FocusDexterity)
        bool easeOrder = true;
        for (uint8 dexterity : {1, 20, 39, 40, 41, 60, 80, 99})
        {
            ReactionTypeInputs inputs;
            inputs.Dexterity = dexterity;
            ReactionTypeState const prices = ComputeReactionTypeState(on, inputs, exponent);
            uint32 const common = EaseCostMs(prices, ReactionEase::Common);
            uint32 const rare = EaseCostMs(prices, ReactionEase::Rare);
            uint32 const focusTarget = EaseCostMs(prices, ReactionEase::Focus);
            uint32 const newTarget = EaseCostMs(prices, ReactionEase::NewTarget);
            bool const focusKnown = dexterity >= on.Ease.FocusDexterity;
            easeOrder = easeOrder && common < rare && rare < focusTarget &&
                        (focusKnown ? focusTarget < newTarget : focusTarget == newTarget);
        }

        check(easeOrder, "the ease order is not common < rare < focus target < new target at every Dexterity");

        // Anticipation: a predicted cast saves the configured share of the draw (Foresight 50, +-5 %), never below
        // the minimum
        ReactionState const middle = ComputeReactionState(params, 50, exponent);
        bool anticipatedOk = true;
        double drawSum = 0.0;
        double shortenedSum = 0.0;
        for (uint32 draw = 0; draw < Draws; ++draw)
        {
            uint32 const full = ReactionMs(middle, on.MinMs, SplitMix64(draw ^ ReactionSalt::Event));
            uint32 const shortened = AnticipatedMs(full, mid.AnticipateShare, on.MinMs);
            anticipatedOk = anticipatedOk && shortened <= full && shortened >= on.MinMs;
            if (full * (1.0 - mid.AnticipateShare) >= on.MinMs + 1.0)
            {
                drawSum += full;
                shortenedSum += shortened;
            }
        }

        double const saved = drawSum > 0.0 ? 1.0 - shortenedSum / drawSum : 0.0;
        check(anticipatedOk && within(saved, mid.AnticipateShare, 0.05),
              std::format("a predicted cast saves {:.3f} of the draw, configured {:.3f} (Foresight 50)", saved,
                          mid.AnticipateShare));

        // Thinking: the shortcut is cheaper than the deep check, whose share follows Wisdom, and the wait Patience
        check(ThinkCostMs(mid, ReactionThinkDepth::Shortcut) == mid.ThinkShortcutMs &&
                  ThinkCostMs(mid, ReactionThinkDepth::Deep) == mid.ThinkDeepMs &&
                  mid.ThinkShortcutMs < mid.ThinkDeepMs,
              "a deep check does not cost more than the shortcut");
        uint32 deepChosen = 0;
        for (uint32 draw = 0; draw < Draws; ++draw)
            deepChosen += ChooseThinkDepth(mid, SplitMix64(draw * 7 + 3)) == ReactionThinkDepth::Deep ? 1 : 0;

        ReactionTypeInputs restless;
        restless.Patience = 0;
        ReactionTypeInputs patient;
        patient.Patience = 100;
        check(std::fabs(deepChosen * 100.0 / Draws - mid.ThinkDeepPercent) <= 1.5 &&
                  low.ThinkDeepPercent <= high.ThinkDeepPercent &&
                  ComputeReactionTypeState(on, restless, exponent).PatienceWaitMs == on.Think.PatienceWaitMsAt0 &&
                  ComputeReactionTypeState(on, patient, exponent).PatienceWaitMs == on.Think.PatienceWaitMsAt100,
              std::format("deep checks {:.1f} % at Wisdom 50 (configured {} %), or the wait not from Patience",
                          deepChosen * 100.0 / Draws, mid.ThinkDeepPercent));

        // The queue-like follow-up: after an own cast or GCD that ends before the next check, the check lands within
        // the draw of the end (exactly at it when that is before the regular check), never later than the regular one
        bool queueOk = true;
        for (ReactionTypeState const* prices : {&low, &high})
        {
            for (uint32 draw = 0; draw < Draws; ++draw)
            {
                uint64 const hash = SplitMix64(draw * 31 + 5);
                uint32 const drawMs = QueueDrawMs(*prices, hash);
                uint32 const remaining = static_cast<uint32>((hash >> 40) % 300);
                uint32 const delay = QueueCheckDelayMs(remaining, 100, drawMs);
                bool const endsFirst = remaining < 100;
                queueOk = queueOk && drawMs >= prices->QueueMinMs && drawMs <= prices->QueueMaxMs && delay <= 100 &&
                          (endsFirst ? delay >= remaining && delay - remaining <= drawMs &&
                                           (remaining + drawMs > 100 || delay == remaining + drawMs)
                                     : delay == 100);
            }
        }

        check(queueOk, std::format("the follow-up check does not land within its draw of the end ({}-{} ms at "
                                   "Speed 1, {}-{} ms at 99) or comes after the regular check",
                                   low.QueueMinMs, low.QueueMaxMs, high.QueueMinMs, high.QueueMaxMs));

        // The opponent memory: the fake rate after the casts and cancels seen (an interrupt is no cancel, the same
        // cast seen twice one cast), a repeated spell predicted, bounded to its slots, cleared for the next match
        uint32 const tolerance = params.Memory.EndToleranceMs;
        uint32 const casts = std::max(10u, params.Memory.MinCasts);
        OpponentMemory memory;
        memory.Clear(77);
        uint32 clock = 300000;
        uint32 cancels = 0;
        bool memoryOk = memory.MatchId == 77 && memory.Find(7) == nullptr;
        for (uint32 cast = 0; cast < casts; ++cast)
        {
            uint32 const end = clock + 2000;
            memoryOk = memoryOk && memory.Predicts(7, 100, end, tolerance) == (cast > 0);
            memory.NoteCast(7, 100, end, clock, tolerance);
            memory.NoteCast(7, 100, end, clock + 100, tolerance);
            memoryOk = memoryOk && memory.Predicts(7, 100, end, tolerance) == (cast > 0) &&
                       (memory.FakeRate(7, params.Memory.MinCasts) == 0.0f) ==
                           (cast + 1 < params.Memory.MinCasts || cancels == 0);
            if (cast % 3 == 0)
            {
                memory.NoteCastGone(7, clock + 500, tolerance, false);
                ++cancels;
            }
            else if (cast % 5 == 4)
                memory.NoteCastGone(7, clock + 600, tolerance, true);
            else
                memory.NoteCastGone(7, end + 50, tolerance, false);

            clock = end + 1000;
        }

        OpponentMemorySlot const* seen = memory.Find(7);
        float const rate = memory.FakeRate(7, params.Memory.MinCasts);
        memoryOk = memoryOk && seen && seen->CastsSeen == casts && seen->CancelsSeen == cancels &&
                   std::fabs(rate - static_cast<float>(cancels) / casts) < 1e-6f;
        // A new cast before the end of the one in view: that one was cancelled, and another spell is not predicted
        memory.NoteCast(9, 200, clock + 2000, clock, tolerance);
        memory.NoteCast(9, 300, clock + 2300, clock + 300, tolerance);
        OpponentMemorySlot const* switched = memory.Find(9);
        memoryOk = memoryOk && switched && switched->CastsSeen == 2 && switched->CancelsSeen == 1 &&
                   !memory.Predicts(9, 300, clock + 2300, tolerance);
        for (uint32 enemy = 1; enemy < OPPONENT_MEMORY_SLOTS; ++enemy)
            memory.NoteCast(1000 + enemy, 100, clock + 5000, clock + 1000 + enemy, tolerance);

        memoryOk = memoryOk && memory.Find(7) == nullptr && memory.Find(9) && memory.Find(1001) &&
                   memory.Find(1000 + OPPONENT_MEMORY_SLOTS - 1);
        memory.Clear(78);
        memoryOk = memoryOk && memory.MatchId == 78 && memory.Find(9) == nullptr && memory.Find(1001) == nullptr;
        check(memoryOk, std::format("the opponent memory: fake rate {:.3f} after {} cancels in {} casts, "
                                    "expected {:.3f}; or a repeat, the bound or the clear failed",
                                    rate, cancels, casts, static_cast<float>(cancels) / casts));

        // The busy bot: its own cast stops for a kick of an important cast only when it would end too late; no kick a
        // busy bot reaches only within the margin of the cast's end; the stop off by its flag
        ReactionReevalParams rules = params.Reeval;
        rules.Enable = true;
        uint32 const important = rules.ImportantCastMs;
        uint32 const margin = rules.BusyMarginMs;
        uint32 const ownLeft = std::max(rules.MinOwnRemainingMs, 1000u);
        ReactionReevalParams rulesOff = rules;
        rulesOff.Enable = false;
        check(StopOwnCastForKick(rules, important, ownLeft, ownLeft) &&
                  !StopOwnCastForKick(rules, important, ownLeft + margin + 1, ownLeft) &&
                  (important == 0 || !StopOwnCastForKick(rules, important - 1, ownLeft, ownLeft)) &&
                  (rules.MinOwnRemainingMs == 0 ||
                   !StopOwnCastForKick(rules, important, 1, rules.MinOwnRemainingMs - 1)) &&
                  !StopOwnCastForKick(rulesOff, important, ownLeft, ownLeft),
              "the own cast is not stopped for an important kick it would make too late, or is stopped otherwise");
        check(InterruptOutOfReach(rules, 2000, 1000, 2000 + margin) &&
                  InterruptOutOfReach(rules, 2000, -500, 2000 + margin) &&
                  !InterruptOutOfReach(rules, 1999, 1000, 2000 + margin) &&
                  !InterruptOutOfReach(rules, 2000, 2000, 2000 + margin),
              "a kick made late by being busy is not dropped, or one in reach or late from its reaction alone is");

        // Without the busy time: the same due time, but no earlier than the own cast's start
        check(BusyFreeDueMs(-350, 200) == -200 && BusyFreeDueMs(-100, 200) == -100 && BusyFreeDueMs(550, 0) == 550 &&
                  BusyFreeDueMs(-350, 0) == 0,
              "the kick's due without the busy time is not the due time from the own cast's start on");

        // One stop per enemy cast: a bot whose kick never follows and that starts its next own cast at once, checked
        // every 100 ms through a 3 s enemy cast with a pushback, stops once; none in the backoff after that wasted
        // stop, one again after it; a followed stop leaves the next cast its own
        ReactionBusyState watch;
        uint32 stops = 0;
        uint32 const castStart = 10000;
        uint32 const castMs = 3000;
        for (uint32 now = castStart; now < castStart + castMs; now += 100)
        {
            uint32 const end = castStart + castMs + (now >= castStart + 1000 ? 250 : 0);
            if (!watch.Watches(7, 116, end, castMs / 2))
                watch.Watch(7, 116, end, castStart + 600);

            if (watch.StopDue(now))
            {
                watch.NoteStop(now, 7, 2139);
                watch.NoteStopUnfollowed(now);
                ++stops;
            }
        }

        uint32 const inBackoff = castStart + castMs + 500;
        watch.Watch(7, 116, inBackoff + castMs, inBackoff + 600);
        bool const backedOff = !watch.StopDue(inBackoff + 600) && !watch.StopDue(inBackoff + castMs);
        uint32 const after = castStart + 600 + REACTION_STOP_BACKOFF_MS;
        watch.Watch(7, 116, after + castMs, after);
        bool const again = watch.StopDue(after);
        watch.NoteStop(after, 7, 2139);
        bool const spent = !watch.StopDue(after + 100);
        watch.Watch(8, 116, after + 2 * castMs, after + castMs);
        check(stops == 1 && backedOff && again && spent && watch.StopDue(after + castMs) && watch.UnfollowedStops == 1,
              std::format("the busy stop is not once per enemy cast: {} stops in one cast, backoff {}, after it "
                          "{}, spent {}",
                          stops, backedOff ? "held" : "broken", again ? "due" : "not due", spent ? "yes" : "no"));

        say(
            std::format("types at attribute 50: choice {:.0f} ms per doubling, load {} ms / {} %, ease "
                        "{}/{}/{}/{} ms, think {}/{} ms (deep {} %), anticipate {:.2f}, queue {}-{} ms",
                        mid.HickMsPerDoubling, mid.LoadMsPerEvent, mid.LoadMissPercentPerEvent, mid.EaseMs[0],
                        mid.EaseMs[1], mid.EaseMs[2], mid.EaseMs[3], mid.ThinkShortcutMs, mid.ThinkDeepMs,
                        mid.ThinkDeepPercent, mid.AnticipateShare, mid.QueueMinMs, mid.QueueMaxMs));
    }
}

#endif
