/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_POPULATIONPOLICYSIM_H
#define _PLAYERBOT_POPULATIONPOLICYSIM_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
#include <queue>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "PopulationPolicy.h"
#include "PopulationRoster.h"
#include "PopulationStream.h"

// Simulators and selftests of the population rules (src/Bot/PopulationPolicy.h): proof code for the offline harness
// tests/population-selftest.cpp, kept out of the rule header the server includes.
namespace PopulationPolicy
{
// A synthetic roster over simulated days: the selftest of the schedule (harness and ".playerbots population
// selftest"). Guids 1..roster, 60 % team 0; acquainted bots spread over the roster, blocked ones too (the first
// acquainted bot is also blocked); random pins and logouts by other paths (refilled in login order).
struct RotationSimParams
{
    uint32_t roster = 300;
    uint32_t acquainted = 10;
    uint32_t blocked = 5;
    uint32_t days = 3;
    uint32_t pinPermille = 20;  // per tick, an online bot gets pinned for pinTicks
    uint32_t pinTicks = 12;
    uint32_t dropPermille = 5;  // per tick, an online bot that is not pinned logs out by another path
    uint32_t atCap = 0;         // GP13d: unacquainted bots at the cap (RotationEntry::atCap), spread over the roster
    uint32_t seed = 1;
    RotationSettings settings;
    // Checks: an acquainted bot's daily share at most this far below its owed share; the others' mean and minimum
    double acquaintedTolerance = 0.05;
    double otherMeanTolerance = 0.03;
    double otherMinTolerance = 0.2;
};

struct RotationSimStats
{
    RotationShares shares;
    uint32_t eligible = 0;
    uint32_t acquainted = 0;
    uint32_t ticks = 0;
    uint32_t capMisses = 0;      // ticks whose online count was not min(cap, eligible)
    uint32_t blockedOnline = 0;  // blocked bots seen online, summed over ticks
    uint32_t badSwaps = 0;       // swaps across teams, of a pinned or blocked bot, or inside the minimum session
    uint64_t swaps = 0;
    uint64_t logins = 0;
    double minAcquaintedShare = 1.0;
    double meanAcquaintedShare = 0.0;
    double minOtherShare = 1.0;
    double meanOtherShare = 0.0;
    double maxOtherShare = 0.0;
    double meanSessionSeconds = 0.0;
    // GP13d, with capOfflineFirst (the others' shares above are then the bots' below the cap)
    double meanCapShare = 0.0;  // the unacquainted bots' at the cap
    uint32_t capSamples = 0;
    // After the first day: ticks x bots that an unacquainted bot below the cap stayed offline past its minimum time,
    // the mean session and two ticks while an unacquainted, not pinned bot at the cap of its team was online past its
    // minimum time and a tick
    uint32_t capStuck = 0;
};

inline RotationSimStats SimulateRotation(RotationSimParams const& params)
{
    RotationSimStats stats;
    RotationSettings const& settings = params.settings;
    uint32_t const n = params.roster;
    uint32_t const day = 86400;
    uint32_t const start = 1000000;

    std::vector<RotationEntry> roster(n);
    uint32_t const acquaintedStep = params.acquainted ? std::max(1u, n / params.acquainted) : 0;
    uint32_t const blockedStep = params.blocked ? std::max(2u, n / params.blocked) : 0;
    uint32_t const atCapStep = params.atCap ? std::max(1u, n / params.atCap) : 0;
    uint32_t acquaintedCount = 0;
    uint32_t blockedCount = 0;
    uint32_t atCapCount = 0;
    for (uint32_t i = 0; i < n; ++i)
    {
        RotationEntry& entry = roster[i];
        entry.guid = i + 1;
        entry.team = (i % 5) < 3 ? 0 : 1;
        if (acquaintedStep && i % acquaintedStep == 0 && acquaintedCount < params.acquainted)
        {
            entry.acquainted = true;
            ++acquaintedCount;
        }
        if (blockedStep && blockedCount < params.blocked &&
            ((i == 0 && entry.acquainted) || (!entry.acquainted && i % blockedStep == blockedStep / 2)))
        {
            entry.blocked = true;
            ++blockedCount;
        }
        if (atCapStep && atCapCount < params.atCap && !entry.acquainted && !entry.blocked &&
            i % atCapStep == atCapStep - 1)
        {
            entry.atCap = true;
            ++atCapCount;
        }
    }

    uint32_t eligible = 0;
    for (RotationEntry const& entry : roster)
        if (!entry.blocked)
        {
            ++eligible;
            if (entry.acquainted)
                ++stats.acquainted;
        }

    stats.eligible = eligible;
    uint32_t const target = std::min(settings.cap, eligible);

    uint32_t rng = params.seed * 2654435761U + 1;
    auto const roll = [&rng]()
    {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return rng % 1000;
    };

    RotationSchedule schedule(params.seed);
    std::vector<uint32_t> lastChange(n, 0);
    std::vector<uint32_t> pinLeft(n, 0);
    std::vector<uint32_t> onlineSeconds(static_cast<size_t>(params.days) * n, 0);
    uint64_t totalOnline = 0;
    uint32_t now = start;

    auto const fill = [&]()
    {
        uint32_t online = 0;
        for (RotationEntry const& entry : roster)
            if (entry.online)
                ++online;

        if (online >= target)
            return;

        std::vector<uint32_t> const order = schedule.LoginOrder(now, roster, settings);
        for (size_t k = 0; k < order.size() && online < target; ++k, ++online)
        {
            roster[order[k] - 1].online = true;
            lastChange[order[k] - 1] = now;
            schedule.Note(order[k], true, now);
            ++stats.logins;
        }
    };

    stats.shares = schedule.Tick(now, roster, settings).shares;
    fill();

    uint32_t const ticks = params.days * day / settings.intervalSeconds;
    for (uint32_t t = 0; t < ticks; ++t)
    {
        uint32_t const d = (now - start) / day;
        for (uint32_t i = 0; i < n; ++i)
            if (roster[i].online && d < params.days)
            {
                onlineSeconds[static_cast<size_t>(d) * n + i] += settings.intervalSeconds;
                totalOnline += settings.intervalSeconds;
            }

        now += settings.intervalSeconds;
        for (uint32_t i = 0; i < n; ++i)
        {
            RotationEntry& entry = roster[i];
            if (pinLeft[i])
                --pinLeft[i];
            if (entry.online && !pinLeft[i] && roll() < params.pinPermille)
                pinLeft[i] = params.pinTicks;
            entry.pinned = entry.online && pinLeft[i] > 0;
            if (entry.online && !entry.pinned && roll() < params.dropPermille)
            {
                entry.online = false;
                lastChange[i] = now;
                schedule.Note(entry.guid, false, now);
            }
        }

        RotationTickResult const result = schedule.Tick(now, roster, settings);
        stats.shares = result.shares;
        for (RotationSwap const& swap : result.swaps)
        {
            RotationEntry& out = roster[swap.out - 1];
            RotationEntry& in = roster[swap.in - 1];
            bool const outReady =
                !lastChange[swap.out - 1] || now - lastChange[swap.out - 1] >= settings.minSessionSeconds;
            bool const inReady =
                !lastChange[swap.in - 1] || now - lastChange[swap.in - 1] >= settings.minSessionSeconds;
            if (!out.online || out.pinned || out.blocked || in.online || in.blocked || out.team != in.team ||
                !outReady || !inReady)
                ++stats.badSwaps;

            out.online = false;
            in.online = true;
            lastChange[swap.out - 1] = now;
            lastChange[swap.in - 1] = now;
            ++stats.swaps;
            ++stats.logins;
        }

        fill();
        ++stats.ticks;
        uint32_t online = 0;
        for (RotationEntry const& entry : roster)
        {
            if (!entry.online)
                continue;

            ++online;
            if (entry.blocked)
                ++stats.blockedOnline;
        }

        if (online != target)
            ++stats.capMisses;

        if (!settings.capOfflineFirst || now - start < day)
            continue;

        uint32_t const stuckAfter = settings.minSessionSeconds +
                                    std::max(settings.meanSessionSeconds, settings.intervalSeconds) +
                                    2 * settings.intervalSeconds;
        bool capOnline[2] = {false, false};
        for (uint32_t i = 0; i < n; ++i)
            if (roster[i].atCap && !roster[i].acquainted && !roster[i].blocked && roster[i].online &&
                !roster[i].pinned && now - lastChange[i] >= settings.minSessionSeconds + settings.intervalSeconds)
                capOnline[roster[i].team] = true;

        for (uint32_t i = 0; i < n; ++i)
            if (!roster[i].atCap && !roster[i].acquainted && !roster[i].blocked && !roster[i].online &&
                capOnline[roster[i].team] && now - lastChange[i] > stuckAfter)
                ++stats.capStuck;
    }

    // Daily shares, the first day left out as warm-up when there are more
    uint32_t const firstDay = params.days > 1 ? 1 : 0;
    double acquaintedSum = 0.0;
    double otherSum = 0.0;
    double capSum = 0.0;
    uint32_t acquaintedSamples = 0;
    uint32_t otherSamples = 0;
    for (uint32_t d = firstDay; d < params.days; ++d)
        for (uint32_t i = 0; i < n; ++i)
        {
            if (roster[i].blocked)
                continue;

            double const share = onlineSeconds[static_cast<size_t>(d) * n + i] / static_cast<double>(day);
            if (roster[i].acquainted)
            {
                stats.minAcquaintedShare = std::min(stats.minAcquaintedShare, share);
                acquaintedSum += share;
                ++acquaintedSamples;
            }
            else if (settings.capOfflineFirst && roster[i].atCap)
            {
                capSum += share;
                ++stats.capSamples;
            }
            else
            {
                stats.minOtherShare = std::min(stats.minOtherShare, share);
                stats.maxOtherShare = std::max(stats.maxOtherShare, share);
                otherSum += share;
                ++otherSamples;
            }
        }

    stats.meanAcquaintedShare = acquaintedSamples ? acquaintedSum / acquaintedSamples : 0.0;
    stats.meanOtherShare = otherSamples ? otherSum / otherSamples : 0.0;
    stats.meanCapShare = stats.capSamples ? capSum / stats.capSamples : 0.0;
    if (!otherSamples)
        stats.minOtherShare = 0.0;
    if (!acquaintedSamples)
        stats.minAcquaintedShare = 0.0;
    stats.meanSessionSeconds = stats.logins ? static_cast<double>(totalOnline) / stats.logins : 0.0;
    return stats;
}

// What the simulation got wrong, in words; empty = pass
inline std::vector<std::string> RotationSimFailures(RotationSimParams const& params, RotationSimStats const& stats)
{
    std::vector<std::string> failures;
    auto const fail = [&failures](bool bad, std::string const& what)
    {
        if (bad)
            failures.push_back(what);
    };

    std::string const tag =
        "roster " + std::to_string(params.roster) + " cap " + std::to_string(params.settings.cap) + ": ";
    fail(stats.capMisses != 0, tag + std::to_string(stats.capMisses) + " ticks off the cap");
    fail(stats.blockedOnline != 0, tag + "blocked bots came online");
    fail(stats.badSwaps != 0, tag + std::to_string(stats.badSwaps) + " swaps break a rule");
    if (stats.acquainted)
        fail(stats.minAcquaintedShare + params.acquaintedTolerance < stats.shares.acquainted,
             tag + "an acquainted bot got a daily share of " + std::to_string(stats.minAcquaintedShare) + ", owed " +
                 std::to_string(stats.shares.acquainted));

    if (stats.eligible > stats.acquainted)
    {
        fail(std::abs(stats.meanOtherShare - stats.shares.other) > params.otherMeanTolerance,
             tag + "the other bots' mean daily share is " + std::to_string(stats.meanOtherShare) + ", owed " +
                 std::to_string(stats.shares.other));
        fail(stats.minOtherShare + params.otherMinTolerance < stats.shares.other,
             tag + "another bot got a daily share of " + std::to_string(stats.minOtherShare) + ", owed " +
                 std::to_string(stats.shares.other));
    }

    // GP13d: the bots at the cap get what the others leave; none below the cap stays offline while one is online
    if (stats.capSamples)
        fail(std::abs(stats.meanCapShare - stats.shares.atCap) > params.otherMeanTolerance,
             tag + "the bots' at the cap mean daily share is " + std::to_string(stats.meanCapShare) + ", owed " +
                 std::to_string(stats.shares.atCap));

    fail(stats.capStuck != 0, tag + std::to_string(stats.capStuck) +
                                  " times a bot below the cap stayed offline while one at the cap was online");

    // Sessions last about the configured mean when the roster is above the cap (not with capOfflineFirst: the bots
    // below the cap then keep their sessions)
    if (stats.eligible > params.settings.cap && params.settings.cap && !params.settings.capOfflineFirst)
        fail(stats.meanSessionSeconds < params.settings.meanSessionSeconds * 0.5 ||
                 stats.meanSessionSeconds > params.settings.meanSessionSeconds * 2.0,
             tag + "mean session " + std::to_string(stats.meanSessionSeconds) + " s");

    // Without a surplus nobody is swapped
    if (stats.eligible <= params.settings.cap)
        fail(stats.swaps != 0, tag + "swaps although the whole roster fits under the cap");

    return failures;
}

// The rotation checks of the offline harness (tests/population-selftest.cpp): share arithmetic, swaps on a
// tiny roster, and simulated days (full: also roster 2500 / cap 2000, DH.1's defaults). Returns the number of checks.
inline uint32_t RotationSelftest(std::vector<std::string>& failures, bool full)
{
    uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back(what);
    };
    auto const same = [](double a, double b) { return std::abs(a - b) < 1e-9; };

    // Shares
    RotationShares shares = ComputeShares(2000, 2500, 50, 90);
    check(same(shares.acquainted, 0.9) && same(shares.other, (2000 - 45.0) / 2450),
          "shares at 2500/2000 with 50 acquainted");
    check(same(shares.acquainted * 50 + shares.other * 2450, 2000.0), "the shares fill the cap");
    shares = ComputeShares(200, 300, 300, 90);
    check(same(shares.acquainted, 200.0 / 300) && same(shares.other, 0.0), "all acquainted: the cap shared");
    shares = ComputeShares(200, 300, 250, 90);
    check(same(shares.acquainted, 0.8) && same(shares.other, 0.0), "more acquainted than the cap at 90 %");
    shares = ComputeShares(2000, 2500, 10, 50);
    check(same(shares.acquainted, 0.8) && same(shares.other, 0.8), "a share below the fair one is raised to it");
    shares = ComputeShares(200, 150, 10, 90);
    check(same(shares.acquainted, 1.0) && same(shares.other, 1.0), "roster under the cap: everyone online");
    check(same(ComputeShares(0, 100, 0, 90).other, 0.0), "cap 0: nobody");
    RotationSettings budgetSettings;
    budgetSettings.intervalSeconds = 300;
    budgetSettings.meanSessionSeconds = 7200;
    check(RotationBudget(2000, budgetSettings) == 84, "budget 2000 x 300 / 7200 rounds up to 84");
    check(RotationBudget(0, budgetSettings) == 0, "budget 0 without online bots");

    // A tiny roster: team kept, pinned and blocked never chosen, minimum session respected
    RotationSettings settings;
    settings.cap = 2;
    settings.intervalSeconds = 60;
    settings.meanSessionSeconds = 60;
    settings.minSessionSeconds = 120;
    settings.acquaintedSharePct = 90;
    std::vector<RotationEntry> tiny(5);
    for (uint32_t i = 0; i < 5; ++i)
        tiny[i].guid = i + 1;
    tiny[0].online = true;  // team 0, online
    tiny[1].online = true;  // team 1, online, pinned
    tiny[1].team = 1;
    tiny[1].pinned = true;
    tiny[2].team = 1;           // team 1, offline
    tiny[3].blocked = true;     // team 0, blocked
    tiny[4].acquainted = true;  // team 0, offline, acquainted
    RotationSchedule schedule(7);
    uint32_t now = 5000;
    check(schedule.Tick(now, tiny, settings).swaps.empty(), "no swap at the first tick (online bots just seen)");
    now += 180;
    RotationTickResult result = schedule.Tick(now, tiny, settings);
    check(result.eligible == 4 && result.blocked == 1 && result.acquainted == 1 && result.online == 2,
          "tick counts eligible, blocked, acquainted, online");
    check(result.swaps.size() == 1 && result.swaps[0].out == 1 && result.swaps[0].in == 5,
          "the acquainted offline bot replaces the team 0 bot; the pinned team 1 bot stays");
    std::vector<uint32_t> order = schedule.LoginOrder(now, tiny, settings);
    check(std::find(order.begin(), order.end(), 4u) == order.end(), "a blocked bot is never in the login order");
    tiny[0].online = false;
    tiny[4].online = true;
    now += 60;
    result = schedule.Tick(now, tiny, settings);
    check(result.swaps.empty(), "inside the minimum session nobody is swapped again");
    order = schedule.LoginOrder(now, tiny, settings);
    check(!order.empty() && order.front() == 3 && order.back() == 1,
          "login order: the bot just logged out comes last (inside its minimum offline time)");
    schedule.Forget(5);
    check(same(schedule.Credit(5), 0.0) && schedule.Size() == 4, "Forget drops a bot's state");

    // Simulated days
    std::vector<RotationSimParams> runs;
    RotationSimParams base;
    base.roster = 300;
    base.acquainted = 10;
    base.blocked = 5;
    base.days = 3;
    base.settings.cap = 200;
    base.settings.intervalSeconds = 300;
    base.settings.meanSessionSeconds = 7200;
    base.settings.minSessionSeconds = 1800;
    runs.push_back(base);

    RotationSimParams under = base;
    under.roster = 150;
    under.dropPermille = 0;
    runs.push_back(under);

    // More acquainted bots than the cap: they share it, the others stay out (no logouts by other paths here: their
    // refill keeps the cap with whoever may log in, the others too)
    RotationSimParams crowded = base;
    crowded.acquainted = 250;
    crowded.blocked = 0;
    crowded.dropPermille = 0;
    runs.push_back(crowded);

    RotationSimParams fast = base;
    fast.settings.intervalSeconds = 60;
    fast.settings.meanSessionSeconds = 1200;
    fast.settings.minSessionSeconds = 300;
    fast.days = 2;
    runs.push_back(fast);

    if (full)
    {
        RotationSimParams large = base;
        large.roster = 2500;
        large.acquainted = 50;
        large.blocked = 40;
        large.settings.cap = 2000;
        runs.push_back(large);

        RotationSimParams calm = large;
        calm.pinPermille = 0;
        calm.dropPermille = 0;
        calm.seed = 99;
        runs.push_back(calm);
    }

    for (RotationSimParams const& params : runs)
    {
        RotationSimStats const stats = SimulateRotation(params);
        std::vector<std::string> const runFailures = RotationSimFailures(params, stats);
        check(runFailures.empty(), runFailures.empty() ? std::string() : runFailures.front());
        for (size_t k = 1; k < runFailures.size(); ++k)
            failures.push_back(runFailures[k]);
    }

    // Deterministic: the same seed gives the same result
    RotationSimStats const a = SimulateRotation(base);
    RotationSimStats const b = SimulateRotation(base);
    check(a.swaps == b.swaps && a.logins == b.logins && same(a.minOtherShare, b.minOtherShare),
          "the simulation is deterministic");

    // GP13d: while the stream is on, unacquainted bots at the cap go offline first. Their share: what the bots below
    // the cap leave once each of them has 1; the acquainted ones keep theirs
    std::vector<RotationEntry> tiers(10);
    for (uint32_t i = 0; i < 10; ++i)
    {
        tiers[i].guid = i + 1;
        tiers[i].atCap = i >= 6;  // 4 at the cap
    }
    tiers[0].acquainted = true;
    RotationSettings tierSettings;
    tierSettings.cap = 8;
    tierSettings.capOfflineFirst = true;
    RotationTickResult const tierResult = RotationSchedule(3).Tick(1000, tiers, tierSettings);
    RotationShares const plain = ComputeShares(8, 10, 1, 90);
    check(same(tierResult.shares.acquainted, plain.acquainted) && same(tierResult.shares.other, 1.0) &&
              same(tierResult.shares.atCap, (8.0 - plain.acquainted - 5.0) / 4.0),
          "offline first: the bots below the cap 1, those at the cap the rest, the acquainted one its share");
    tierSettings.cap = 4;
    RotationTickResult const scarce = RotationSchedule(3).Tick(1000, tiers, tierSettings);
    check(same(scarce.shares.atCap, 0.0) && same(scarce.shares.other, (4.0 - scarce.shares.acquainted) / 5.0),
          "offline first, a small cap: the bots at the cap nothing, those below share the rest");
    tierSettings.cap = 20;
    RotationTickResult const roomy = RotationSchedule(3).Tick(1000, tiers, tierSettings);
    check(same(roomy.shares.other, 1.0) && same(roomy.shares.atCap, 1.0), "offline first, all fit: everyone 1");

    // Stream off: the flag changes nothing; on: bots below the cap online first in both regimes (the cap above and
    // below the bots below the cap)
    RotationSimParams flagged = base;
    flagged.atCap = 120;
    RotationSimStats const off = SimulateRotation(flagged);
    check(off.swaps == a.swaps && off.logins == a.logins && off.minOtherShare == a.minOtherShare &&
              off.meanOtherShare == a.meanOtherShare && off.minAcquaintedShare == a.minAcquaintedShare,
          "stream off: bots at the cap change no swap and no share");
    std::vector<RotationSimParams> capRuns;
    RotationSimParams capFirst = flagged;
    capFirst.settings.capOfflineFirst = true;
    capFirst.dropPermille = 2;
    capFirst.otherMeanTolerance = 0.05;
    // Logouts by other paths cost an acquainted bot a lumpier day here: the bots below the cap are owed nearly as much
    // as it is, so after a drop it waits longer for its turn (its mean stays its share)
    capFirst.acquaintedTolerance = 0.1;
    capRuns.push_back(capFirst);
    capFirst.atCap = 50;
    capRuns.push_back(capFirst);
    if (full)
    {
        capFirst.roster = 2500;
        capFirst.acquainted = 50;
        capFirst.blocked = 40;
        capFirst.atCap = 900;
        capFirst.settings.cap = 2000;
        capRuns.push_back(capFirst);
    }

    for (RotationSimParams const& params : capRuns)
    {
        RotationSimStats const stats = SimulateRotation(params);
        std::vector<std::string> const runFailures = RotationSimFailures(params, stats);
        check(runFailures.empty() && stats.capSamples,
              "offline first, " + std::to_string(params.atCap) + " at the cap: " +
                  (runFailures.empty() ? std::string("no bot at the cap sampled") : runFailures.front()));
        for (size_t k = 1; k < runFailures.size(); ++k)
            failures.push_back(runFailures[k]);
    }

    return checks;
}

// The range a new bot starts in (level 1) is never retired from: a new level-1 bot would replace the retired one in the
// same range
inline bool RetireRangeAllowed(uint32_t firstLevel, uint32_t lastLevel, uint32_t createLevel = 1)
{
    return createLevel < firstLevel || createLevel > lastLevel;
}

struct RetireSimParams
{
    uint32_t bots = 2500;
    uint32_t hours = 48;
    uint32_t passesPerHour = 6;
    uint32_t maxPerPass = 1;
    uint32_t maxPerHour = 10;
    uint32_t maxScore = 0;
    uint32_t protectedPct = 15;  // bots with a protection bit
    uint32_t metPct = 5;         // bots with a score of 1-10
    uint32_t levelUpPerMille = 10;
    uint32_t createFailPerMille = 0;  // creations that fail
    uint32_t createFailHours = 0;     // ... in the first hours only; 0 = the whole run
    uint32_t createAttempts = 3;
    uint32_t seed = 1;
};

struct RetireSimStats
{
    uint64_t retired = 0;
    uint64_t created = 0;
    uint64_t protectedRetired = 0;  // a bot with a protection bit or a score above maxScore was retired
    uint64_t belowTarget = 0;       // a retire left a range below its target
    uint64_t overHour = 0;          // more retires in a sliding hour than maxPerHour
    uint64_t overPass = 0;          // more retires in a pass than maxPerPass
    uint64_t createRangeRetired = 0;
    uint64_t createFailures = 0;  // failed creation attempts
    uint64_t gaveUp = 0;          // replacements given up
    uint64_t gatedPasses = 0;     // passes without a retire because a replacement was owed
    uint32_t owedAtEnd = 0;
    uint32_t finalRoster = 0;
    uint32_t minRoster = UINT32_MAX;
    uint32_t maxRoster = 0;
};

// One simulated pass's retires (SimulateRetire): the bots chosen leave the roster and are returned
inline std::vector<uint32_t> SimulateRetirePass(RetireSimParams const& params, std::vector<RetireCandidate>& roster,
                                                std::vector<RetireRange> const& layout, std::vector<uint32_t>& recent,
                                                uint32_t now, uint32_t pass, RetireSimStats& stats)
{
    std::vector<RetireRange> ranges;
    for (RetireRange range : layout)
    {
        range.target = params.bots * (range.firstLevel == 80 ? 2.0 : 1.0) / 10.0;
        for (RetireCandidate const& bot : roster)
            if (bot.level >= range.firstLevel && bot.level <= range.lastLevel)
                ++range.count;

        if (RetireRangeAllowed(range.firstLevel, range.lastLevel) && RetireSurplus(range.count, range.target))
            ranges.push_back(range);
    }

    uint32_t const left = RetireHourLeft(recent, now, params.maxPerHour);
    std::vector<uint32_t> const chosen =
        SelectRetirees(roster, ranges, params.maxScore, std::min(left, params.maxPerPass), params.seed + pass);
    if (chosen.size() > params.maxPerPass)
        ++stats.overPass;

    std::vector<uint32_t> retired;
    for (uint32_t const guid : chosen)
    {
        auto const it =
            std::find_if(roster.begin(), roster.end(), [guid](RetireCandidate const& bot) { return bot.guid == guid; });
        if (it == roster.end())
            continue;

        if (it->protect || it->score > params.maxScore)
            ++stats.protectedRetired;

        if (!RetireRangeAllowed(1, 9) && it->level <= 9)
            ++stats.createRangeRetired;

        for (RetireRange& range : ranges)
            if (it->level >= range.firstLevel && it->level <= range.lastLevel)
            {
                --range.count;
                if (range.count < std::ceil(range.target))
                    ++stats.belowTarget;
            }

        roster.erase(it);
        ++stats.retired;
        retired.push_back(guid);
        recent.push_back(now);
        if (recent.size() > params.maxPerHour)
            ++stats.overHour;
    }

    return retired;
}

// Hours of passes over a roster skewed to 70-79, ranges of 10 levels with an equal share and the max level double
// (DH.1), every retire owing a new level-1 bot (H4b; failed creations retried, given up after createAttempts), bots
// levelling up at random between passes
inline RetireSimStats SimulateRetire(RetireSimParams const& params)
{
    uint64_t state = params.seed * 0x9E3779B97F4A7C15ull + 1;
    auto next = [&state](uint32_t bound)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return bound ? static_cast<uint32_t>(state % bound) : 0;
    };

    std::vector<RetireCandidate> roster;
    uint32_t nextGuid = 1;
    for (uint32_t i = 0; i < params.bots; ++i)
    {
        RetireCandidate bot;
        bot.guid = nextGuid++;
        bot.level = next(100) < 40 ? 70 + next(10) : 1 + next(80);
        if (next(100) < params.protectedPct)
            bot.protect = 1u << next(RetireProtectBits);

        if (next(100) < params.metPct)
            bot.score = 1 + next(10);

        roster.push_back(bot);
    }

    std::vector<RetireRange> layout;
    for (uint32_t first = 0; first < 80; first += 10)
        layout.push_back({std::max<uint32_t>(1, first), first + 9, 0, 0.0});

    layout.push_back({80, 80, 0, 0.0});
    RetireSimStats stats;
    CreateAccounting accounting;
    std::vector<uint32_t> recent;
    uint32_t const step = 3600 / std::max<uint32_t>(1, params.passesPerHour);
    uint32_t const passes = params.hours * std::max<uint32_t>(1, params.passesPerHour);
    uint32_t const failPasses = params.createFailHours * std::max<uint32_t>(1, params.passesPerHour);
    for (uint32_t pass = 0; pass < passes; ++pass)
    {
        uint32_t const now = 1000 + pass * step;
        for (RetireCandidate& bot : roster)
            if (bot.level < 80 && next(1000) < params.levelUpPerMille)
                ++bot.level;

        if (!RetireGate(accounting))
            ++stats.gatedPasses;
        else
            for (uint32_t const guid : SimulateRetirePass(params, roster, layout, recent, now, pass, stats))
                CreateOwe(accounting, guid, 0, 0, now);

        // The replacements due: the pass's own and the retries
        bool const failing = params.createFailPerMille && (!failPasses || pass < failPasses);
        for (uint32_t const retiredGuid : CreateDue(accounting, now, params.maxPerPass))
        {
            if (failing && next(1000) < params.createFailPerMille)
            {
                CreateApply(accounting, retiredGuid, CreateOutcome::Failed, now, step, params.createAttempts);
                continue;
            }

            RetireCandidate created;
            created.guid = nextGuid++;
            created.level = 1;
            CreateApply(accounting, retiredGuid, CreateOutcome::Created, now, step, params.createAttempts,
                        created.guid);
            if (CreateApply(accounting, retiredGuid, CreateOutcome::Confirmed, now, step, params.createAttempts) ==
                CreateDecision::Done)
                roster.push_back(created);
        }

        stats.minRoster = std::min<uint32_t>(stats.minRoster, static_cast<uint32_t>(roster.size()));
        stats.maxRoster = std::max<uint32_t>(stats.maxRoster, static_cast<uint32_t>(roster.size()));
    }

    stats.created = accounting.created;
    stats.createFailures = accounting.failures;
    stats.gaveUp = accounting.gaveUp;
    stats.owedAtEnd = static_cast<uint32_t>(accounting.owed.size());
    stats.finalRoster = static_cast<uint32_t>(roster.size());
    return stats;
}

// The retire selection rule (the offline harness, tests/population-selftest.cpp; full adds the long simulation)
inline uint32_t RetireSelftest(std::vector<std::string>& failures, bool full)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("retire: " + what);
    };

    std::vector<RetireRange> const one = {{10, 19, 10, 5.0}};  // surplus 5
    check(SelectRetirees({{100, 15, 0, 0}}, one, 0, 10, 1) == std::vector<uint32_t>{100},
          "an unprotected never-met bot in the range is chosen");
    for (uint32_t bit = 0; bit < RetireProtectBits; ++bit)
        check(SelectRetirees({{100, 15, 0, 1u << bit}}, one, 0, 10, 1).empty(),
              "protection " + RetireReasons(1u << bit, 0, 0) + " alone excludes the bot");
    check(SelectRetirees({{100, 15, 0, RetireRaidGuild}, {101, 15, 0, 0}}, one, 0, 10, 1) == std::vector<uint32_t>{101},
          "a raiding guild's member is never picked, another guild's is");

    // Score: never above maxScore, and the low scores only after every score-0 bot
    std::vector<RetireCandidate> mixed;
    for (uint32_t guid = 1; guid <= 4; ++guid)
        mixed.push_back({guid, 12, 0, 0});

    mixed.push_back({5, 12, 1, 0});
    mixed.push_back({6, 12, 2, 0});
    std::vector<uint32_t> const atZero = SelectRetirees(mixed, one, 0, 10, 3);
    check(atZero.size() == 4 && std::find(atZero.begin(), atZero.end(), 5u) == atZero.end(),
          "a bot with score 1 is never chosen at MaxScore 0");
    std::vector<uint32_t> const atOne = SelectRetirees(mixed, one, 1, 10, 3);
    check(atOne.size() == 5 && atOne.back() == 5 && std::find(atOne.begin(), atOne.end(), 6u) == atOne.end(),
          "at MaxScore 1 the score-1 bot comes after every score-0 bot, score 2 never");
    check(SelectRetirees({{5, 12, 1, 0}, {6, 12, 3, 0}}, one, 0, 10, 3).empty(),
          "no automatic fallback: only met bots left, MaxScore 0 retires none");

    // Caps: maxCount and never below the target
    std::vector<RetireCandidate> ten;
    for (uint32_t guid = 1; guid <= 10; ++guid)
        ten.push_back({guid, 14, 0, 0});

    check(SelectRetirees(ten, {{10, 19, 12, 9.5}}, 0, 5, 1).size() == 2, "surplus 12 over 9.5 is 2");
    check(SelectRetirees(ten, {{10, 19, 12, 9.5}}, 0, 1, 1).size() == 1, "maxCount 1 caps a surplus of 2");
    check(SelectRetirees(ten, {{10, 19, 12, 12.0}}, 0, 5, 1).empty(), "a range at its target loses none");
    check(SelectRetirees(ten, {{10, 19, 12, 11.2}}, 0, 5, 1).empty(), "a fractional target is kept whole (ceil)");
    check(SelectRetirees(ten, {{10, 19, 12, 12.0}}, 0, 5, 1, false).size() == 5,
          "the candidate batch ignores the surplus, not maxCount");
    std::vector<RetireCandidate> two = ten;
    for (uint32_t guid = 11; guid <= 15; ++guid)
        two.push_back({guid, 25, 0, 0});

    std::vector<uint32_t> const split = SelectRetirees(two, {{10, 19, 11, 10.0}, {20, 29, 13, 10.0}}, 0, 10, 1);
    uint32_t const fromFirst =
        static_cast<uint32_t>(std::count_if(split.begin(), split.end(), [](uint32_t guid) { return guid <= 10; }));
    check(split.size() == 4 && fromFirst == 1, "each range gives at most its own surplus");

    // Levels outside every range
    check(SelectRetirees({{1, 9, 0, 0}, {2, 20, 0, 0}, {3, 0, 0, 0}}, one, 0, 10, 1).empty(),
          "levels outside the range are never chosen");

    // Deterministic per seed, another seed another order
    std::vector<RetireCandidate> fifty;
    for (uint32_t guid = 1; guid <= 50; ++guid)
        fifty.push_back({guid, 15, 0, 0});

    std::vector<RetireRange> const wide = {{10, 19, 100, 0.0}};
    check(SelectRetirees(fifty, wide, 0, 5, 42) == SelectRetirees(fifty, wide, 0, 5, 42), "same seed, same pick");
    bool differs = false;
    for (uint32_t seed = 1; seed <= 5 && !differs; ++seed)
        differs = SelectRetirees(fifty, wide, 0, 5, seed) != SelectRetirees(fifty, wide, 0, 5, seed + 100);

    check(differs, "another seed picks other bots");

    // Helpers
    check(RetireSurplus(10, 5.0) == 5 && RetireSurplus(5, 5.0) == 0 && RetireSurplus(3, 5.0) == 0 &&
              RetireSurplus(6, 5.5) == 0 && RetireSurplus(4, -1.0) == 4,
          "RetireSurplus");
    check(!RetireRangeAllowed(1, 9) && RetireRangeAllowed(10, 19) && RetireRangeAllowed(80, 80),
          "the level-1 range is not retired from");
    std::vector<uint32_t> times = {100, 200, 3700, 3750};
    check(RetireHourLeft(times, 3800, 3) == 1 && times.size() == 2, "the sliding hour drops old retires");
    check(RetireHourLeft(times, 3800, 2) == 0, "the hour cap reached leaves none");
    check(RetireReasons(RetireGuildWithReal | RetireFriendOfReal, 3, 0) == "guild|friend|score", "RetireReasons text");

    // H4b: the replacement of a live retire (create, confirm the row, retry, give up)
    CreateAccounting happy;
    CreateOwe(happy, 7, 70, 4, 100, "Old");
    bool const owedGates = !RetireGate(happy) && CreateDue(happy, 100, 1) == std::vector<uint32_t>{7};
    bool const confirming =
        CreateApply(happy, 7, CreateOutcome::Created, 100, 600, 3, 900) == CreateDecision::Confirm &&
        CreateDue(happy, 100, 1).empty() && !RetireGate(happy);
    check(owedGates && confirming &&
              CreateApply(happy, 7, CreateOutcome::Confirmed, 101, 600, 3) == CreateDecision::Done &&
              happy.created == 1 && happy.owed.empty() && RetireGate(happy) && !happy.failures,
          "a replacement is created, confirmed and closes the gate again; no pass while it is owed");
    CreateAccounting failing;
    CreateOwe(failing, 8, 80, 1, 100);
    bool const firstRetry = CreateApply(failing, 8, CreateOutcome::Failed, 100, 600, 3) == CreateDecision::Retry &&
                            CreateDue(failing, 699, 1).empty() &&
                            CreateDue(failing, 700, 1) == std::vector<uint32_t>{8};
    bool const secondRetry = CreateApply(failing, 8, CreateOutcome::Failed, 700, 600, 3) == CreateDecision::Retry;
    check(firstRetry && secondRetry &&
              CreateApply(failing, 8, CreateOutcome::Failed, 1300, 600, 3) == CreateDecision::GaveUp &&
              failing.gaveUp == 1 && failing.failures == 3 && !failing.created && failing.owed.empty() &&
              !RetireGate(failing),
          "a failed creation waits a retry interval; the third failure gives up and pauses the retires");
    failing.paused = false;
    check(RetireGate(failing), "a reload (paused cleared) opens the gate again");
    CreateAccounting missing;
    CreateOwe(missing, 9, 90, 2, 100);
    CreateApply(missing, 9, CreateOutcome::Created, 100, 5, 3, 901);
    bool const missingRetry = CreateApply(missing, 9, CreateOutcome::Missing, 101, 5, 3) == CreateDecision::Retry &&
                              CreateFind(missing, 9) && CreateFind(missing, 9)->createdGuid == 901 &&
                              CreateDue(missing, 105, 1).empty() && CreateDue(missing, 106, 1).size() == 1;
    check(missingRetry && CreateApply(missing, 9, CreateOutcome::Created, 106, 5, 3, 901) == CreateDecision::Confirm &&
              CreateApply(missing, 9, CreateOutcome::Confirmed, 107, 5, 3) == CreateDecision::Done &&
              missing.created == 1 && missing.failures == 1,
          "a missing row is confirmed again (the character is not made twice)");
    CreateAccounting many;
    for (uint32_t guid = 1; guid <= 5; ++guid)
        CreateOwe(many, guid, guid, 1, 100);

    check(CreateDue(many, 100, 3) == std::vector<uint32_t>({1, 2, 3}) && CreateDue(many, 100, 0).size() == 1 &&
              CreateDue(many, 99, 3).empty(),
          "MaxPerPass bounds the creations per call (at least one), none before notBefore");
    check(CreateApply(many, 42, CreateOutcome::Confirmed, 100, 5, 3) == CreateDecision::Unknown && !many.created &&
              many.owed.size() == 5,
          "an unknown entry changes nothing");

    // Over simulated hours, every retire replaced by a level-1 bot: the roster stays constant, no protected or met
    // bot is retired, no range falls below its target, the caps hold
    RetireSimParams sim;
    sim.bots = 300;
    sim.hours = 12;
    sim.passesPerHour = 6;
    sim.maxPerPass = 1;
    sim.maxPerHour = 4;
    RetireSimStats const slow = SimulateRetire(sim);
    check(slow.retired > 0 && slow.retired == slow.created && slow.minRoster == sim.bots && slow.maxRoster == sim.bots,
          "300 bots, 12 h: " + std::to_string(slow.retired) + " retired, roster constant");
    check(!slow.protectedRetired && !slow.belowTarget && !slow.overHour && !slow.overPass && !slow.createRangeRetired,
          "300 bots, 12 h: no protected bot retired, targets and caps hold");
    sim.passesPerHour = 180;
    sim.maxPerPass = 3;
    sim.maxPerHour = 120;
    sim.hours = 2;
    RetireSimStats const fast = SimulateRetire(sim);
    check(fast.retired > 0 && fast.minRoster == sim.bots && fast.maxRoster == sim.bots && !fast.protectedRetired &&
              !fast.belowTarget && !fast.overHour && !fast.overPass,
          "300 bots, overlay rates (20 s, 3/pass, 120/h): " + std::to_string(fast.retired) + " retired, rules hold");

    // Failed creations: the roster is short by at most one pass's retires plus the replacements given up, no pass
    // retires while one is owed or after one was given up, and it is whole again once retried failures stop
    auto const accounted = [](RetireSimStats const& stats, RetireSimParams const& params)
    {
        return stats.retired == stats.created + stats.gaveUp + stats.owedAtEnd &&
               stats.finalRoster + stats.gaveUp + stats.owedAtEnd == params.bots &&
               stats.minRoster + stats.gaveUp + params.maxPerPass >= params.bots && stats.maxRoster <= params.bots &&
               !stats.protectedRetired && !stats.belowTarget && !stats.overHour && !stats.overPass &&
               !stats.createRangeRetired;
    };
    sim.createFailPerMille = 100;
    sim.createFailHours = 1;
    RetireSimStats const flaky = SimulateRetire(sim);
    check(accounted(flaky, sim) && flaky.createFailures > 0 && flaky.gatedPasses > 0 && !flaky.gaveUp &&
              flaky.retired == flaky.created && flaky.finalRoster == sim.bots,
          "overlay rates, 10 % failed creations in the first hour: " + std::to_string(flaky.createFailures) +
              " failures retried, the roster whole at the end");
    sim.createFailPerMille = 1000;
    RetireSimStats const broken = SimulateRetire(sim);
    check(accounted(broken, sim) && broken.gaveUp > 0 && broken.retired == broken.gaveUp &&
              broken.retired <= sim.maxPerPass,
          "overlay rates, every creation failing: " + std::to_string(broken.gaveUp) +
              " given up and counted, then the retires pause");
    if (full)
    {
        RetireSimParams big;
        big.bots = 2500;
        big.hours = 72;
        RetireSimStats const day = SimulateRetire(big);
        check(day.retired > 0 && day.minRoster == big.bots && day.maxRoster == big.bots && !day.protectedRetired &&
                  !day.belowTarget && !day.overHour && !day.overPass && !day.createRangeRetired,
              "2500 bots, 72 h at the defaults: " + std::to_string(day.retired) + " retired, rules hold");
        big.maxScore = 3;
        RetireSimStats const met = SimulateRetire(big);
        check(!met.protectedRetired && met.minRoster == big.bots, "MaxScore 3: no bot above it retired");
        big.maxScore = 0;
        big.createFailPerMille = 20;
        RetireSimStats const flakyDay = SimulateRetire(big);
        check(accounted(flakyDay, big) && flakyDay.createFailures > 0,
              "2500 bots, 72 h, 2 % failed creations: " + std::to_string(flakyDay.createFailures) +
                  " failures, every retire replaced or counted");
    }

    return checks;
}

// A creation-like roster of 2000 (the randomizer's 10 % at level 1 and 10 % at the top lift 1-9 and 80): the
// selftest's fixture and the harness's printed example
inline std::vector<ResizeRange> ResizeCreationFixture()
{
    std::vector<ResizeRange> ranges = ResizeLayout(80);
    std::vector<uint32_t> const counts = {380, 200, 200, 200, 200, 200, 200, 210, 210};
    for (size_t i = 0; i < ranges.size(); ++i)
    {
        ranges[i].count = counts[i];
        ranges[i].removable = counts[i];
    }

    return ranges;
}

// The counts after a plan (every bot removable again)
inline std::vector<ResizeRange> ResizeApply(std::vector<ResizeRange> ranges)
{
    for (ResizeRange& range : ranges)
    {
        range.count = static_cast<uint32_t>(static_cast<int32_t>(range.count) + range.delta);
        range.removable = range.count;
        range.delta = 0;
    }

    return ranges;
}

// The resize checks of the offline harness (tests/population-selftest.cpp): layout, shares, which ranges lose
// and gain for fixture counts, the removable limit and the class pick
inline uint32_t ResizeSelftest(std::vector<std::string>& failures)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("resize: " + what);
    };
    auto withCounts = [](std::vector<uint32_t> const& counts)
    {
        std::vector<ResizeRange> ranges = ResizeLayout(80);
        for (size_t i = 0; i < ranges.size() && i < counts.size(); ++i)
        {
            ranges[i].count = counts[i];
            ranges[i].removable = counts[i];
        }

        return ranges;
    };
    auto deltas = [](std::vector<ResizeRange> const& ranges)
    {
        std::vector<int32_t> out;
        for (ResizeRange const& range : ranges)
            out.push_back(range.delta);

        return out;
    };

    std::vector<ResizeRange> layout = ResizeLayout(80);
    check(layout.size() == 9 && layout[0].firstLevel == 1 && layout[0].lastLevel == 9 && layout[1].firstLevel == 10 &&
              layout[7].firstLevel == 70 && layout[7].lastLevel == 79 && layout[8].firstLevel == 80 &&
              layout[8].lastLevel == 80,
          "layout 80: 1-9, 10-19, ..., 70-79, 80");
    check(ResizeLayout(1).size() == 1 && ResizeRangeOf(layout, 9) == 0 && ResizeRangeOf(layout, 10) == 1 &&
              ResizeRangeOf(layout, 80) == 8 && ResizeRangeOf(layout, 0) < 0 && ResizeRangeOf(layout, 81) < 0,
          "the range of a level");
    ResizeTargets(layout, 2500);
    check(std::abs(layout[8].target - 250.0) < 1e-9 && std::abs(layout[0].target - 281.25) < 1e-9,
          "shares of 2500: 250 at 80, 281.25 in each other range");

    // 2000 -> 2050 -> 1950: the additions go to the ranges under their share, not to 1-9 or 80; the deletions to 1-9
    std::vector<ResizeRange> grow = ResizeCreationFixture();
    int32_t const added = ResizePlan(grow, 2050);
    int32_t middle = 0;
    for (size_t i = 1; i <= 6; ++i)
        middle += (grow[i].delta >= 8 && grow[i].delta <= 9) ? grow[i].delta : 1000;

    check(added == 50 && !grow[0].delta && !grow[7].delta && !grow[8].delta && middle == 50,
          "2000 -> 2050: +8 or +9 in each of 10-69, none in 1-9, 70-79 or 80: " + ResizePlanText(grow));
    std::vector<ResizeRange> shrink = ResizeApply(grow);
    int32_t const removed = ResizePlan(shrink, 1950);
    check(removed == -100 && shrink[0].delta == -100, "2050 -> 1950: all 100 from 1-9: " + ResizePlanText(shrink));

    std::vector<ResizeRange> deep = ResizeCreationFixture();
    int32_t const deepRemoved = ResizePlan(deep, 1700);
    check(deepRemoved == -300 && deep[0].delta < deep[8].delta && deep[8].delta < 0 && deep[7].delta < 0,
          "2000 -> 1700: most from 1-9, then 80 and 70-79 too: " + ResizePlanText(deep));

    std::vector<ResizeRange> empty = withCounts({225, 225, 0, 225, 225, 225, 225, 225, 200});
    check(ResizePlan(empty, 1875) == 100 && empty[2].delta == 100,
          "an empty range gains first: " + ResizePlanText(empty));

    std::vector<ResizeRange> one = withCounts({0, 0, 0, 0, 1000, 0, 0, 0, 0});
    check(ResizePlan(one, 900) == -100 && one[4].delta == -100, "all in one range: the deletions come from it");
    one = withCounts({0, 0, 0, 0, 1000, 0, 0, 0, 0});
    int32_t const spread = ResizePlan(one, 1080);
    std::vector<int32_t> const spreadDeltas = deltas(one);
    check(spread == 80 && !one[4].delta && *std::max_element(spreadDeltas.begin(), spreadDeltas.end()) <= 12,
          "all in one range: the additions spread over the others: " + ResizePlanText(one));

    std::vector<ResizeRange> topHeavy = withCounts({100, 100, 100, 100, 100, 100, 100, 100, 300});
    check(ResizePlan(topHeavy, 1200) == 100 && !topHeavy[8].delta, "80 over its 10 % gains nothing");
    std::vector<ResizeRange> topLight = withCounts({250, 250, 250, 250, 250, 250, 250, 250, 0});
    check(ResizePlan(topLight, 2100) == 100 && topLight[8].delta == 100, "80 under its 10 % may gain");

    std::vector<ResizeRange> limited = withCounts({500, 300, 200, 200, 200, 200, 200, 200, 150});
    limited[0].removable = 10;
    check(ResizePlan(limited, 2050) == -100 && limited[0].delta == -10 && limited[1].delta == -90,
          "a range loses no more than its removable bots: " + ResizePlanText(limited));
    std::vector<ResizeRange> stuck = withCounts({500, 300, 200, 200, 200, 200, 200, 200, 200});
    for (ResizeRange& range : stuck)
        range.removable = 0;

    check(ResizePlan(stuck, 2000) == 0 && deltas(stuck) == std::vector<int32_t>(9, 0), "nothing removable: no plan");
    std::vector<ResizeRange> same = ResizeCreationFixture();
    check(ResizePlan(same, 2000) == 0 && deltas(same) == std::vector<int32_t>(9, 0), "the same count: no plan");

    std::vector<uint32_t> classes(12, 0);
    classes[1] = 5;
    classes[2] = 3;
    classes[3] = 3;
    check(ResizeClass(classes, (1u << 0) | (1u << 1) | (1u << 2)) == 2, "the least represented class, lowest id");
    check(ResizeClass(classes, (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5)) == 6, "an empty class first");
    check(ResizeClass(classes, 0) == 0, "no class allowed: none");

    // The ordering of one RetireTick (ProcessReadyCallbacks, ResizeTick, CreateOwedBots): a retire pass deleted k bots
    // and owes k replacements. Started at once, the resize counts N - k and the replacements land on top of its count;
    // waiting for them, it counts N. The runtime order itself is covered by this model and the owed list draining.
    {
        uint32_t const roster = 2000;
        uint32_t const retired = 3;
        uint32_t characters = roster - retired;  // the pass deleted its bots
        size_t owed = retired;
        bool resizeStarted = false;
        uint32_t counted = 0;
        for (uint32_t tick = 0; tick < 6; ++tick)
        {
            if (!resizeStarted && ResizeMayStart(false, owed))
            {
                resizeStarted = true;
                counted = characters;
            }

            if (owed && tick >= 1)  // the creations land from the second tick on (a retry, the confirm query)
            {
                ++characters;
                --owed;
            }
        }

        check(resizeStarted && counted == roster && characters == roster,
              "a resize waits for the owed retire replacements: it counts the whole roster");
    }
    check(!ResizeMayStart(true, 0) && !ResizeMayStart(false, 1) && ResizeMayStart(false, 0),
          "a resize starts only with no retire batch running and no replacement owed");
    check(ResizeDoneCount(2563, 125, 0) == 2438 && ResizeDoneCount(2000, 0, 50) == 2050 &&
              ResizeDoneCount(2000, 30, 30) == 2000 && ResizeDoneCount(10, 20, 0) == 0,
          "the resize's done count is before - deleted + created, exact while the last deletes are uncommitted");
    return checks;
}

// The characters a plan makes (the limits of capped accounts; an uncapped account counts its free slots)
inline uint32_t RefillPlanned(std::vector<RefillAccount> const& accounts, std::vector<uint32_t> const& plan,
                              uint32_t slotsPerAccount)
{
    uint32_t total = 0;
    for (size_t i = 0; i < plan.size() && i < accounts.size(); ++i)
    {
        uint32_t const free = accounts[i].held < slotsPerAccount ? slotsPerAccount - accounts[i].held : 0;
        total += plan[i] == RefillNoLimit ? free : plan[i];
    }

    return total;
}

// The refill checks of the offline harness (tests/population-selftest.cpp): the spare share, the start's target and
// sizing, and the refill count with the cap on and off
inline uint32_t RefillSelftest(std::vector<std::string>& failures)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("refill: " + what);
    };
    auto accounts = [](std::vector<uint32_t> const& held, RefillRole role)
    {
        std::vector<RefillAccount> list;
        for (uint32_t const count : held)
            list.push_back({count, role});

        return list;
    };

    // CS23d: the retire's top-level range (Retire.TestTarget); 0 retires nothing
    check(TopLevelRetireRanges(80, 0).empty() && TopLevelRetireRanges(70, 0).empty(),
          "a top-level target of 0 names no range: nothing retires");
    std::vector<RetireRange> const top = TopLevelRetireRanges(80, 250);
    check(top.size() == 1 && top[0].firstLevel == 80 && top[0].lastLevel == 80 && top[0].count == 0 &&
              top[0].target == 250.0,
          "a top-level target names the one range max-max with that target");
    check(RetireSurplus(300, top[0].target) == 50 && RetireSurplus(250, top[0].target) == 0,
          "the top level is retired from down to the target, never below");
    check(RosterSpareBots(2500) == 250 && RosterSpareBots(2001) == 201 && RosterSpareBots(0) == 0,
          "the spare share is a tenth of the roster, rounded up");
    check((2500 + RosterSpareBots(2500) + 9) / 10 == 275, "a roster of 2500 gets 275 accounts at 10 characters");

    // A fresh roster: 250 roster accounts and 25 spare ones (all type 1), nothing held
    std::vector<RefillAccount> const fresh = accounts(std::vector<uint32_t>(275, 0), RefillRole::Roster);
    std::vector<uint32_t> const off = RefillPlan(fresh, false, 2500, 10);
    check(off == std::vector<uint32_t>(275, RefillNoLimit) && RefillPlanned(fresh, off, 10) == 2750,
          "rotation off: every account fills up, as upstream");
    std::vector<uint32_t> const on = RefillPlan(fresh, true, 2500, 10);
    check(RefillPlanned(fresh, on, 10) == 2500 && on[0] == 10 && on[249] == 10 && on[250] == 0 && on[274] == 0,
          "rotation on: the first 250 accounts fill, the 25 spare ones stay empty");

    // CS26d: a start creates the roster's count only while the roster accounts hold no character; main's ladder pool
    // keeps its place in the target
    check(RefillTarget(2500, 0, 0) == 2500, "an empty roster: the start's target is the roster's count");
    check(RefillTarget(2500, 1, 0) == 0 && RefillTarget(2500, 2400, 0) == 0 && RefillTarget(2500, 2600, 0) == 0,
          "a roster holding any character: the start's target is none");
    check(RefillTarget(2500, 0, 40) == 2540 && RefillTarget(2500, 2400, 40) == 40,
          "main's ladder pool is added to the target either way");
    // GP13: the level-1 stream fills the roster, so a start makes none of it, only main's ladder pool
    check(RefillTarget(2500, 0, 0, true) == 0 && RefillTarget(2500, 2400, 0, true) == 0,
          "the stream on: the start's roster target is none, an empty roster too");
    check(RefillTarget(2500, 0, 40, true) == 40 && RefillTarget(2500, 0, 0, false) == 2500,
          "the stream on: main's ladder pool stays; off: the empty roster's count as before");
    check(RefillPlanned(fresh, RefillPlan(fresh, true, RefillTarget(2500, 0, 0, true), 10), 10) == 0,
          "the stream on: a fresh database's roster accounts get no character at the start");
    check(RosterAccountBots(2500, 0) == 2750 && RosterAccountBots(2500, 2400) == 2750,
          "the accounts are sized for the roster's count and its tenth while fewer characters are found");
    check(RosterAccountBots(2500, 2563) == 2563 + 257 && (RosterAccountBots(2500, 2563) + 9) / 10 == 282,
          "a roster grown past its count: the accounts are sized for the characters found and their tenth");

    // A resize deleted 100 (spread over the accounts); RosterSize stays at 2500
    std::vector<uint32_t> held(275, 0);
    for (size_t i = 0; i < 250; ++i)
        held[i] = i < 100 ? 9 : 10;

    std::vector<RefillAccount> const shrunk = accounts(held, RefillRole::Roster);
    check(RefillPlanned(shrunk, RefillPlan(shrunk, true, 2400, 10), 10) == 0,
          "a target of the characters held: nothing comes back");
    check(RefillPlanned(shrunk, RefillPlan(shrunk, true, RefillTarget(2500, 2400, 0), 10), 10) == 0,
          "after a resize to 2400 with RosterSize left at 2500: the factory creates none");
    check(RefillPlanned(shrunk, RefillPlan(shrunk, false, 2400, 10), 10) == 350,
          "rotation off: the deleted ones and the spare accounts fill up");

    // A resize added 50 on spare accounts: the next start makes nothing (RosterSize stays at 2500)
    held.assign(275, 0);
    for (size_t i = 0; i < 255; ++i)
        held[i] = 10;

    std::vector<RefillAccount> const grown = accounts(held, RefillRole::Roster);
    check(RefillPlanned(grown, RefillPlan(grown, true, RefillTarget(2500, 2550, 0), 10), 10) == 0,
          "after a resize to 2550: nothing more");

    std::vector<RefillAccount> const partial = accounts({10, 7, 0, 0}, RefillRole::Roster);
    check(RefillPlan(partial, true, 25, 10) == std::vector<uint32_t>({0, 3, 5, 0}),
          "the free slots fill in account order up to the target");
    check(RefillPlanned(partial, RefillPlan(partial, true, 10, 10), 10) == 0, "more held than the target: none");

    std::vector<RefillAccount> mixed = accounts({10, 4, 0}, RefillRole::Roster);
    mixed.push_back({3, RefillRole::AddClass});
    mixed.push_back({10, RefillRole::Spare});
    mixed.push_back({0, RefillRole::Spare});
    std::vector<uint32_t> const mixedPlan = RefillPlan(mixed, true, 20, 10);
    check(mixedPlan == std::vector<uint32_t>({0, 6, 0, RefillNoLimit, 0, 0}),
          "AddClass accounts fill up and do not count; unassigned ones get none");

    return checks;
}
// CS26g: the roster in memory (src/Bot/PopulationRoster.h) stays sorted by guid and equal to a roster loaded afresh
// from the same characters, whatever order the inserts and erases come in
inline uint32_t RosterSelftest(std::vector<std::string>& failures)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("roster: " + what);
    };
    using Entry = PopulationRoster::Entry;
    auto guids = [](PopulationRoster const& roster)
    {
        std::vector<uint32_t> list;
        for (Entry const& entry : roster.Entries())
            list.push_back(entry.guid);

        return list;
    };
    auto same = [](PopulationRoster const& a, PopulationRoster const& b)
    {
        return std::equal(
            a.Entries().begin(), a.Entries().end(), b.Entries().begin(), b.Entries().end(),
            [](Entry const& x, Entry const& y)
            { return x.guid == y.guid && x.account == y.account && x.race == y.race && x.classId == y.classId; });
    };

    PopulationRoster roster;
    roster.Load({{30, 2, 1, 1}, {10, 1, 2, 2}, {20, 1, 3, 3}, {10, 1, 2, 2}});
    check(guids(roster) == std::vector<uint32_t>({10, 20, 30}), "a load sorts by guid and keeps a guid once");
    check(roster.Entries()[1].account == 1 && roster.Entries()[1].race == 3 && roster.Entries()[1].classId == 3,
          "a load keeps account, race and class with the guid");

    check(roster.Insert({5, 3, 4, 4}) && roster.Insert({25, 3, 5, 5}) && roster.Insert({40, 3, 6, 6}),
          "an insert before the first, between two and after the last is made");
    check(guids(roster) == std::vector<uint32_t>({5, 10, 20, 25, 30, 40}), "the inserts keep the guid order");
    check(!roster.Insert({25, 9, 9, 9}) && roster.Size() == 6 && roster.Entries()[3].account == 3,
          "an insert of a guid that is there changes nothing");

    check(roster.Erase(5) && roster.Erase(40) && roster.Erase(20), "the first, the last and a middle guid erase");
    check(!roster.Erase(20) && !roster.Erase(99) && roster.Size() == 3, "an erase of a guid not there changes nothing");
    check(guids(roster) == std::vector<uint32_t>({10, 25, 30}), "the erases keep the guid order");
    check(roster.Contains(25) && !roster.Contains(20) && !roster.Contains(0), "contains: the guids there, only them");

    PopulationRoster before = roster;
    check(roster.Erase(25) && roster.Insert({25, 3, 5, 5}) && same(roster, before), "an erase and its insert restore");

    PopulationRoster empty;
    check(empty.Empty() && !empty.Contains(1) && !empty.Erase(1) && empty.Insert({1, 1, 1, 1}) && empty.Size() == 1,
          "an empty roster: nothing to find or erase; the first insert is made");

    // Mixed: 20 inserts and erases against a map of the same characters, then against a roster loaded from it
    std::map<uint32_t, Entry> model;
    for (Entry const& entry : roster.Entries())
        model[entry.guid] = entry;

    uint32_t state = 12345;
    bool agreed = true;
    for (uint32_t step = 0; step < 20; ++step)
    {
        state = state * 1103515245u + 12345u;
        uint32_t const guid = 1 + (state >> 16) % 40;
        Entry const entry = {guid, guid % 7, static_cast<uint8_t>(1 + guid % 10), static_cast<uint8_t>(1 + guid % 11)};
        if (step % 3 == 2)
            agreed = agreed && roster.Erase(guid) == (model.erase(guid) == 1);
        else
            agreed = agreed && roster.Insert(entry) == model.emplace(guid, entry).second;
    }

    check(agreed, "every insert and erase of the mixed sequence answers as the map does");
    std::vector<Entry> rows;
    for (auto const& [guid, entry] : model)
        rows.push_back(entry);

    PopulationRoster reloaded;
    reloaded.Load(rows);
    check(std::is_sorted(roster.Entries().begin(), roster.Entries().end(),
                         [](Entry const& a, Entry const& b) { return a.guid < b.guid; }) &&
              roster.Size() == model.size(),
          "after the mixed sequence the roster is sorted and holds the map's count");
    check(same(roster, reloaded), "after the mixed sequence the roster equals one loaded from the same characters");

    return checks;
}
// CS26h: MayLogOut against the three sites' verdicts before it: the rotation's IsPinned, the trim's IsRemovableBot
// and the "add" expiry's group test. Per fact, a site's old and new verdicts differ exactly where the step names a
// change; groupHasRealPlayer and dungeon are inputs of the old trim only.
inline uint32_t LogoutSelftest(std::vector<std::string>& failures)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("logout: " + what);
    };
    auto oldRotationKeeps = [](LogoutFacts const& f)
    {
        return !f.inWorld || f.teleporting || f.inFlight || f.inCombat || f.grouped || f.inBgOrArena || f.lfgActive ||
               f.ladderMoving || f.onInstanceableMap;
    };
    auto oldTrimKeeps = [](LogoutFacts const& f, bool groupHasRealPlayer, bool dungeon)
    {
        return !f.inWorld || f.inCombat || f.inFlight || f.teleporting || f.inBgOrArena || f.inBattlefield ||
               (f.onInstanceableMap && dungeon) || f.gameClientMaster || (f.grouped && groupHasRealPlayer);
    };
    auto oldExpiryKeeps = [](LogoutFacts const& f) { return f.grouped; };

    struct Row
    {
        char const* name;
        bool LogoutFacts::*field;
        bool trimChanges;
        bool rotationChanges;
    };
    // The table's rows in LogoutKeeps' bit order; the expiry changes on every row but the group
    std::vector<Row> const rows = {{"not in world", &LogoutFacts::inWorld, false, false},
                                   {"teleporting", &LogoutFacts::teleporting, false, false},
                                   {"in flight", &LogoutFacts::inFlight, false, false},
                                   {"in combat", &LogoutFacts::inCombat, false, false},
                                   {"a bot-only group", &LogoutFacts::grouped, true, false},
                                   {"battleground, arena or queue", &LogoutFacts::inBgOrArena, false, false},
                                   {"battlefield", &LogoutFacts::inBattlefield, false, true},
                                   {"LFG", &LogoutFacts::lfgActive, true, false},
                                   {"ladder move", &LogoutFacts::ladderMoving, true, false},
                                   {"instanceable map, no dungeon", &LogoutFacts::onInstanceableMap, true, false},
                                   {"game-client master", &LogoutFacts::gameClientMaster, false, true},
                                   {"dead (a body or a ghost)", &LogoutFacts::dead, true, true},
                                   {"a live group purpose", &LogoutFacts::purpose, true, true},
                                   {"a kept ladder team", &LogoutFacts::keptTeam, true, true}};

    LogoutFacts const clear;
    check(MayLogOut(clear) && LogoutKeeps(clear) == 0, "no fact set: the rule lets the bot go");
    check(!oldRotationKeeps(clear), "no fact set: the old rotation let the bot go");
    check(!oldTrimKeeps(clear, false, false), "no fact set: the old trim let the bot go");
    check(!oldExpiryKeeps(clear), "no fact set: the old expiry let the bot go");

    for (uint32_t i = 0; i < rows.size(); ++i)
    {
        Row const& row = rows[i];
        LogoutFacts facts;
        facts.*row.field = row.field != &LogoutFacts::inWorld;
        bool const keeps = !MayLogOut(facts);
        check(keeps && LogoutKeeps(facts) == 1u << i, std::string(row.name) + ": the rule keeps, its bit alone set");
        check((oldRotationKeeps(facts) != keeps) == row.rotationChanges,
              std::string(row.name) + ": the rotation changes only where named");
        check((oldTrimKeeps(facts, false, false) != keeps) == row.trimChanges,
              std::string(row.name) + ": the trim changes only where named");
        check((oldExpiryKeeps(facts) != keeps) == (row.field != &LogoutFacts::grouped),
              std::string(row.name) + ": the expiry changes on every row but the group");
    }

    LogoutFacts grouped;
    grouped.grouped = true;
    check(oldTrimKeeps(grouped, true, false) && !MayLogOut(grouped),
          "a group with a real player or a selfbot: the old trim kept the bot, the rule keeps it");
    LogoutFacts dungeon;
    dungeon.onInstanceableMap = true;
    check(oldTrimKeeps(dungeon, false, true) && !MayLogOut(dungeon),
          "a dungeon or raid: the old trim kept the bot, the rule keeps it");

    // WU34: the rotation took dead bots out of the world for about an hour (lab5 night 2026-11-19)
    LogoutFacts dead;
    dead.dead = true;
    check(!MayLogOut(dead) && LogoutKeeps(dead) == 2048u, "a dead bot may not log out (bit 11, 2048)");
    dead.dead = false;
    check(MayLogOut(dead), "the same bot alive may");

    // WS1a: a live group purpose keeps the bot, the asker before its group exists too (no other fact set)
    LogoutFacts asker;
    asker.purpose = true;
    check(!MayLogOut(asker) && LogoutKeeps(asker) == 4096u, "a bot with a live purpose may not log out (bit 12, 4096)");

    LogoutFacts all;
    for (Row const& row : rows)
        all.*row.field = row.field != &LogoutFacts::inWorld;
    check(LogoutKeeps(all) == (1u << rows.size()) - 1, "every fact set: every bit set");

    return checks;
}

// GP12: the level-1 stream (PopulationPolicy::Stream*). The WotLK race and class pairs a character may be
// (RandomPlayerbotFactory::IsValidRaceClassCombination), Death Knights included, with the team (0 Alliance, 1 Horde)
inline std::vector<StreamPair> StreamWotlkPairs()
{
    struct Race
    {
        uint8_t race;
        uint8_t team;
        std::vector<uint8_t> classes;
    };
    std::vector<Race> const races = {{1, 0, {1, 2, 4, 5, 6, 8, 9}},  {3, 0, {1, 2, 3, 4, 5, 6}},
                                     {4, 0, {1, 3, 4, 5, 6, 11}},    {7, 0, {1, 4, 6, 8, 9}},
                                     {11, 0, {1, 2, 3, 5, 6, 7, 8}}, {2, 1, {1, 3, 4, 6, 7, 9}},
                                     {5, 1, {1, 4, 5, 6, 8, 9}},     {6, 1, {1, 3, 6, 7, 11}},
                                     {8, 1, {1, 3, 4, 5, 6, 7, 8}},  {10, 1, {2, 3, 4, 5, 6, 8, 9}}};
    std::vector<StreamPair> pairs;
    for (Race const& race : races)
        for (uint8_t const cls : race.classes)
            pairs.push_back({race.race, cls, race.team});

    return pairs;
}

inline std::string StreamRaceName(uint8_t race)
{
    static char const* const names[] = {"",       "Human", "Orc",   "Dwarf", "Night elf", "Undead",
                                        "Tauren", "Gnome", "Troll", "",      "Blood elf", "Draenei"};
    return static_cast<size_t>(race) < std::size(names) ? names[race] : std::to_string(race);
}

inline std::string StreamClassName(uint8_t cls)
{
    static char const* const names[] = {"",       "Warrior", "Paladin", "Hunter", "Rogue", "Priest", "Death Knight",
                                        "Shaman", "Mage",    "Warlock", "",       "Druid"};
    return static_cast<size_t>(cls) < std::size(names) ? names[cls] : std::to_string(cls);
}

// "12.3" for a share of 0.123
inline std::string StreamPercent(double share)
{
    long const tenths = std::lround(share * 1000.0);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

// The share table as the harness prints it: per team the classes' shares of the team, then per race its classes'
// shares of the race, largest first
inline std::vector<std::string> StreamShareText(std::vector<StreamCell> const& cells)
{
    std::vector<std::string> lines;
    for (uint8_t team = 0; team < 2; ++team)
    {
        std::map<uint8_t, double> classes;
        std::map<uint8_t, std::vector<StreamCell>> races;
        double teamShare = 0.0;
        for (StreamCell const& cell : cells)
            if (cell.team == team)
            {
                classes[cell.cls] += cell.share;
                races[cell.race].push_back(cell);
                teamShare += cell.share;
            }

        if (teamShare <= 0.0)
            continue;

        std::string line = std::string(team ? "Horde" : "Alliance") + " classes:";
        for (auto const& [cls, share] : classes)
            line += " " + StreamClassName(cls) + " " + StreamPercent(share / teamShare);

        lines.push_back(line);
        for (auto& [race, list] : races)
        {
            double raceShare = 0.0;
            for (StreamCell const& cell : list)
                raceShare += cell.share;

            std::stable_sort(list.begin(), list.end(),
                             [](StreamCell const& a, StreamCell const& b) { return a.share > b.share; });
            line = "  " + StreamRaceName(race) + " " + StreamPercent(raceShare / teamShare) + " of the team:";
            for (StreamCell const& cell : list)
                line += " " + StreamClassName(cell.cls) + " " + StreamPercent(cell.share / raceShare);

            lines.push_back(line);
        }
    }

    return lines;
}

// A run of the stream over simulated seconds: ticks of random length (and uptime jumps), a roster that levels at
// `hoursPerLevel` (each bot at its own speed, half to double), resizes, deletions that free the ceiling and one stop
// that loses the pace's state, and the retirement at the level cap (GP20's Death Knights: settings.deathKnightPercent).
// Every tick checks the stream's invariants.
struct StreamSimParams
{
    StreamSettings settings;
    uint32_t seconds = 4 * 3600;
    uint32_t tickMin = 1;
    uint32_t tickMax = 3;
    uint32_t jumpPermille = 0;  // per tick, an uptime jump of 60 s up to jumpMax more
    uint32_t jumpMax = 3600;
    double hoursPerLevel = 0.5;
    uint32_t startRoster = 0;     // bots at the start, levels 1-80 at random
    uint32_t deathKnightPct = 5;  // of the start roster, levels 55-80
    uint32_t removePerHour = 0;   // roster bots deleted per hour at random
    uint32_t resizePermille = 0;  // per tick, a resize starts and runs resizeSeconds
    uint32_t resizeSeconds = 120;
    uint32_t stopAt = 0;         // the second of a stop and start (the uptime begins at 0 again); 0 for none
    uint32_t capLevel = 80;      // the level cap: no bot levels above it
    uint32_t retirePerHour = 0;  // bots at the cap deleted per hour (the retirement), their places the stream's
    // GP13d: the replacement at the ceiling (StreamReplacePick); its creation follows the delete after 0 up to
    // replaceLagMax s, counted in the roster meanwhile; bots protected (half a score, half a protection bit) per mille;
    // a retire pass busy per tick for busySeconds; the start roster drawn from the first startCells cells and, with
    // startAtCap, all at the cap
    bool replace = false;
    uint32_t replaceLagMax = 0;
    uint32_t protectPermille = 0;
    uint32_t busyPermille = 0;
    uint32_t busySeconds = 60;
    uint32_t startCells = 0;
    bool startAtCap = false;
    uint32_t seed = 1;
};

struct StreamSimStats
{
    uint64_t created = 0;
    uint64_t overCeiling = 0;   // a bot made at or above the ceiling
    uint64_t intoFullArea = 0;  // a bot made into a start area without room
    uint64_t overHour = 0;      // more than PerHour + 1 bots in an hour of steady pace after the opening
    uint64_t bursts = 0;        // a second bot within one interval of a wait's end or an uptime jump
    uint64_t silent = 0;        // no bot for a whole interval while on with room, or a due bot without a pick
    uint64_t badPicks = 0;      // a pick that is no legal pair, or a Death Knight while none may be made
    uint64_t deathKnightsMade = 0;
    uint64_t deathKnightsWhileFull = 0;  // Death Knights made while no start area had room
    uint64_t overShare = 0;  // a Death Knight made while they held a tenth of the bots of level 55 and up, or none was
    uint64_t overWave = 0;   // the wave's Death Knights above DeathKnightPercent of its creations plus one
    uint64_t deletedBelowCap = 0;  // a bot below the level cap deleted
    uint64_t waitsBegun = 0;
    uint64_t waitTicks = 0;
    uint32_t finalRoster = 0;
    uint32_t maxYoung = 0;   // the most young bots a start area held
    uint32_t finalHigh = 0;  // the roster's bots of level 55 and up at the end
    uint32_t finalHighDeathKnights = 0;
    // GP13d: the replacement
    uint64_t replacements = 0;
    uint64_t replacedBelowCap = 0;   // a bot below the cap deleted by a replacement
    uint64_t replacedProtected = 0;  // a bot with a score or a protection deleted
    uint64_t replacedKnight = 0;     // a Death Knight deleted while they held at most a tenth of the bots of 55 and up
    uint64_t badReplaces = 0;        // a replacement off the ceiling, while resizing, a retire pass, one owed, or off
    uint64_t replaceOpening = 0;     // a replacement at another pace than PerHour
    uint64_t replaceOverHour = 0;    // more than PerHour + 1 replacements in an hour at PerHour
    uint64_t replaceStalls = 0;      // ticks an owed replacement's creation found no bot to make
    uint64_t unfollowed = 0;         // replacements whose creation never came (the one owed at the end aside)
    uint64_t shareGrew = 0;          // a delete and create pair that moved the shares away from their targets
    double startDeviation = 0.0;     // the sum over cells of |bots - share x roster without Death Knights|, at start
    double finalDeviation = 0.0;     // and at the end
};

struct StreamSimBot
{
    uint32_t guid = 0;  // its index + 1
    uint32_t score = 0;
    uint32_t protect = 0;
    uint8_t race = 0;
    uint8_t cls = 0;
    double born = 0.0;             // the second it was level 1
    double secondsPerLevel = 0.0;  // 0: its level stays `level`
    uint32_t level = 1;
    bool alive = true;
    bool high = false;  // counted in the census's bots of level 55 and up
};

inline uint32_t StreamSimLevel(StreamSimBot const& bot, double now, uint32_t cap)
{
    if (bot.secondsPerLevel <= 0.0)
        return std::min(cap, bot.level);

    return std::min<uint32_t>(cap, 1 + static_cast<uint32_t>(std::max(0.0, now - bot.born) / bot.secondsPerLevel));
}

inline StreamSimStats SimulateStream(StreamSimParams const& params)
{
    uint64_t state = params.seed * 0x9E3779B97F4A7C15ull + 1;
    auto next = [&state](uint32_t bound)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return bound ? static_cast<uint32_t>(state % bound) : 0;
    };

    StreamSettings const& settings = params.settings;
    std::vector<StreamPair> const pairs = StreamWotlkPairs();
    std::vector<StreamCell> const cells = StreamShares(pairs);
    std::vector<StreamCell> const deathKnightCells = StreamDeathKnightShares(pairs);
    uint32_t const cap = params.capLevel;
    StreamSimStats stats;
    StreamCensus census;
    StreamWave wave;
    std::vector<StreamSimBot> roster;
    std::vector<size_t> young;  // the bots that may still be young
    // The levelling bots below level 55 by the second they reach it
    std::priority_queue<std::pair<double, size_t>, std::vector<std::pair<double, size_t>>, std::greater<>> rising;
    double now = 0.0;
    auto countHigh = [&](StreamSimBot& bot, bool high)
    {
        bot.high = high;
        census.high = high ? census.high + 1 : census.high - 1;
        if (bot.cls == StreamDeathKnight)
            census.highDeathKnights = high ? census.highDeathKnights + 1 : census.highDeathKnights - 1;
    };
    auto add = [&](StreamSimBot bot)
    {
        bot.guid = static_cast<uint32_t>(roster.size()) + 1;
        if (params.protectPermille && next(1000) < params.protectPermille)
        {
            if (next(2))
                bot.score = 1 + next(100);
            else
                bot.protect = 1u << next(RetireProtectBits);
        }

        ++census.total;
        ++census.cells[StreamCellKey(bot.race, bot.cls)];
        if (bot.cls == StreamDeathKnight)
            ++census.deathKnights;

        if (StreamSimLevel(bot, now, cap) <= StreamYoungLevel)
            young.push_back(roster.size());

        if (StreamSimLevel(bot, now, cap) >= StreamDeathKnightLevel)
            countHigh(bot, true);
        else if (bot.secondsPerLevel > 0.0 && cap >= StreamDeathKnightLevel)
            rising.push({bot.born + (StreamDeathKnightLevel - 1) * bot.secondsPerLevel, roster.size()});

        roster.push_back(bot);
    };
    auto erase = [&](size_t i)
    {
        roster[i].alive = false;
        --census.total;
        --census.cells[StreamCellKey(roster[i].race, roster[i].cls)];
        if (roster[i].cls == StreamDeathKnight)
            --census.deathKnights;

        if (roster[i].high)
            countHigh(roster[i], false);

        if (StreamSimLevel(roster[i], now, cap) < cap)
            ++stats.deletedBelowCap;
    };
    // The bots' speeds come from their own sequence, so the ticks of two runs that make different bots stay the same
    uint64_t speedState = params.seed * 0xC2B2AE3D27D4EB4Full + 3;
    auto speed = [&]()
    {
        speedState ^= speedState << 13;
        speedState ^= speedState >> 7;
        speedState ^= speedState << 17;
        return params.hoursPerLevel * 3600.0 * (0.5 + static_cast<double>(speedState % 1501) / 1000.0);
    };

    for (uint32_t i = 0; i < params.startRoster; ++i)
    {
        StreamSimBot bot;
        if (next(100) < params.deathKnightPct && !params.startCells)
        {
            bot.race = pairs[next(static_cast<uint32_t>(pairs.size()))].race;
            bot.cls = StreamDeathKnight;
            bot.level = 55 + next(26);
        }
        else
        {
            uint32_t const pool =
                std::min(params.startCells ? params.startCells : UINT32_MAX, static_cast<uint32_t>(cells.size()));
            StreamCell const& cell = cells[next(pool)];
            bot.race = cell.race;
            bot.cls = cell.cls;
            if (params.startAtCap)
                bot.level = cap;
            else
            {
                bot.secondsPerLevel = speed();
                bot.born = -(next(80) + next(1000) / 1000.0) * bot.secondsPerLevel;
            }
        }

        add(bot);
    }

    // The cells' distance from their targets: |bots - share x roster without its Death Knights|, summed
    auto deviation = [&]()
    {
        double const base = static_cast<double>(census.total - census.deathKnights);
        double sum = 0.0;
        for (StreamCell const& cell : cells)
            sum += std::abs(census.cells[StreamCellKey(cell.race, cell.cls)] - cell.share * base);

        return sum;
    };
    stats.startDeviation = deviation();
    // A bot of the stream: the checks of its pick, then into the roster; `count` the roster before it, as the stream
    // counts it
    auto make = [&](StreamChoice const& choice, uint32_t count)
    {
        uint32_t const limit = settings.startAreaLimit;
        bool const areaRoom = StreamAnyRoom(cells, census, limit);
        StreamCell const& cell = choice.deathKnight ? deathKnightCells[choice.index] : cells[choice.index];
        if ((cell.cls == StreamDeathKnight) != choice.deathKnight ||
            (choice.deathKnight && !settings.deathKnightPercent) ||
            std::none_of(pairs.begin(), pairs.end(), [&cell](StreamPair const& pair)
                         { return pair.race == cell.race && pair.cls == cell.cls && pair.team == cell.team; }))
            ++stats.badPicks;

        if (count >= settings.ceiling)
            ++stats.overCeiling;

        if (!choice.deathKnight && limit && census.young[StreamStartArea(cell.race)] >= limit)
            ++stats.intoFullArea;

        StreamSimBot bot;
        bot.race = cell.race;
        bot.cls = cell.cls;
        bot.born = now;
        bot.secondsPerLevel = speed();
        if (choice.deathKnight)
        {
            // Made at level 55, half into it
            bot.born = now - (StreamDeathKnightLevel - 0.5) * bot.secondsPerLevel;
            if (!census.high || census.highDeathKnights * StreamDeathKnightParts >= census.high)
                ++stats.overShare;

            ++stats.deathKnightsMade;
            stats.deathKnightsWhileFull += !areaRoom;
        }

        add(bot);
        if (!choice.deathKnight)
            ++census.young[StreamStartArea(cell.race)];

        if (settings.deathKnightPercent)
        {
            ++wave.made;
            wave.deathKnights += choice.deathKnight;
            if (wave.deathKnights * 100 >= settings.deathKnightPercent * wave.made + 100)
                ++stats.overWave;
        }

        ++stats.created;
    };

    StreamPace pace;
    uint32_t uptime = 0;
    uint32_t resizeLeft = 0;
    uint32_t prevRate = UINT32_MAX;
    StreamWait prevWait = StreamWait::None;
    bool stopped = false;
    double quietSince = 0.0;
    double lastUnsteady = -1.0;
    double burstUntil = -1.0;
    uint32_t burstCount = 0;
    std::deque<double> steady;  // bots made at the steady pace, the last hour's
    double removeOwed = 0.0;
    double retireOwed = 0.0;
    uint32_t busyLeft = 0;
    bool replaceOwed = false;
    double replaceAt = 0.0;
    uint64_t landed = 0;
    std::deque<double> replaced;  // the replacements at PerHour, the last hour's
    // A pair the shares must not move away by: delete and create in one tick, neither a Death Knight, the deleted
    // bot's cell above its target by a bot or more, or by less without a start area limit (then the create's cell is
    // the one furthest below its target, the deleted cell's included)
    bool pairChecked = false;
    double pairBefore = 0.0;
    auto land = [&]()
    {
        StreamChoice const choice = StreamChoose(cells, deathKnightCells, census, settings, wave);
        if (choice.index < 0)
        {
            ++stats.replaceStalls;
            return;
        }

        make(choice, census.total);
        replaceOwed = false;
        ++landed;
        if (pairChecked && !choice.deathKnight && deviation() > pairBefore + 1e-9)
            ++stats.shareGrew;

        pairChecked = false;
    };
    while (now < params.seconds)
    {
        uint32_t dt = params.tickMin + next(params.tickMax - params.tickMin + 1);
        if (params.jumpPermille && next(1000) < params.jumpPermille)
            dt = 60 + next(params.jumpMax);

        now += dt;
        uptime += dt;
        if (params.stopAt && !stopped && now >= params.stopAt)
        {
            // The server stopped at the last tick and a new one started at once: its first tick, at uptime 0, only
            // starts the pace
            stopped = true;
            pace = StreamPace();
            StreamDue(pace, 1, StreamWait::None, 0);
            uptime = dt;
            quietSince = now - dt;
            wave = StreamWave();
        }

        for (; !rising.empty() && rising.top().first <= now; rising.pop())
            if (roster[rising.top().second].alive && !roster[rising.top().second].high)
                countHigh(roster[rising.top().second], true);

        for (removeOwed += params.removePerHour * dt / 3600.0; removeOwed >= 1.0 && census.total; removeOwed -= 1.0)
        {
            size_t i = next(static_cast<uint32_t>(roster.size()));
            while (!roster[i].alive)
                i = (i + 1) % roster.size();

            erase(i);
        }

        // The retirement: a bot at the cap, if one is
        for (retireOwed += params.retirePerHour * dt / 3600.0; retireOwed >= 1.0 && census.total; retireOwed -= 1.0)
        {
            size_t i = next(static_cast<uint32_t>(roster.size()));
            for (size_t n = 0; n < roster.size() && !(roster[i].alive && StreamSimLevel(roster[i], now, cap) >= cap);
                 ++n)
                i = (i + 1) % roster.size();

            if (roster[i].alive && StreamSimLevel(roster[i], now, cap) >= cap)
                erase(i);
        }

        resizeLeft = resizeLeft > dt ? resizeLeft - dt : 0;
        if (!resizeLeft && params.resizePermille && next(1000) < params.resizePermille)
            resizeLeft = params.resizeSeconds;

        busyLeft = busyLeft > dt ? busyLeft - dt : 0;
        if (!busyLeft && params.busyPermille && next(1000) < params.busyPermille)
            busyLeft = params.busySeconds;

        census.young.clear();
        young.erase(
            std::remove_if(young.begin(), young.end(), [&](size_t i)
                           { return !roster[i].alive || StreamSimLevel(roster[i], now, cap) > StreamYoungLevel; }),
            young.end());
        for (size_t const i : young)
            stats.maxYoung = std::max(stats.maxYoung, ++census.young[StreamStartArea(roster[i].race)]);

        if (replaceOwed && now >= replaceAt)
        {
            pairChecked = false;
            land();
        }

        // The roster as the stream counts it: an owed replacement's creation in it
        uint32_t const count = census.total + (replaceOwed ? 1 : 0);
        bool const mayReplace =
            params.replace && StreamMayReplace(settings, count, resizeLeft > 0, busyLeft > 0, replaceOwed);
        StreamReplacement replacement;
        if (mayReplace)
        {
            std::vector<StreamReplaceBot> bots;
            for (StreamSimBot const& bot : roster)
                if (bot.alive)
                    bots.push_back(
                        {bot.guid, bot.race, bot.cls, StreamSimLevel(bot, now, cap), bot.score, bot.protect});

            replacement = StreamReplacePick(cells, deathKnightCells, census, settings, wave, bots, cap, params.seed);
        }

        bool const replaceable = mayReplace && replacement.deletable;
        StreamWait const wait =
            StreamWaitFor(settings, count, resizeLeft > 0,
                          replaceable ? replacement.choice.index >= 0
                                      : StreamHasRoom(cells, deathKnightCells, census, settings, wave),
                          replaceable);
        uint32_t const rate = StreamRate(settings, count);
        if (rate != settings.perHour)
            replaced.clear();

        // The steady pace by the options alone (not by StreamRate, which is under test): past the opening
        bool const steadyPace = census.total >= settings.opening || settings.perHour >= 3600 / StreamOpeningSeconds;
        bool const resumed = (!pace.started || pace.waiting) && wait == StreamWait::None && rate;
        bool const jump = !resumed && wait == StreamWait::None && static_cast<uint64_t>(dt) * rate >= StreamUnitsPerBot;
        if (wait != StreamWait::None)
        {
            ++stats.waitTicks;
            if (prevWait == StreamWait::None)
                ++stats.waitsBegun;
        }

        prevWait = wait;
        bool const due = StreamDue(pace, rate, wait, uptime);
        bool const rateChanged = rate != prevRate;
        if (rateChanged || wait != StreamWait::None || resumed)
            quietSince = now;

        prevRate = rate;
        if (rateChanged)
            burstUntil = -1.0;

        if (!steadyPace)
            lastUnsteady = now;

        if (resumed || jump)
        {
            burstUntil = now + StreamInterval(rate);
            burstCount = 0;
        }

        if (!due)
        {
            if (wait == StreamWait::None && now - quietSince >= StreamInterval(rate))
                ++stats.silent;

            continue;
        }

        if (count >= settings.ceiling)
        {
            // A replacement: its bot deleted now, its creation owed
            if (!params.replace || count != settings.ceiling || resizeLeft || busyLeft || replaceOwed ||
                !settings.perHour || !replacement.guid)
            {
                ++stats.badReplaces;
                continue;
            }

            if (rate != settings.perHour)
                ++stats.replaceOpening;

            size_t const i = replacement.guid - 1;
            StreamSimBot const& gone = roster[i];
            if (!gone.alive || StreamSimLevel(gone, now, cap) < cap)
                ++stats.replacedBelowCap;

            if (gone.score || gone.protect)
                ++stats.replacedProtected;

            if (gone.cls == StreamDeathKnight &&
                !(census.high && census.highDeathKnights * StreamDeathKnightParts > census.high))
                ++stats.replacedKnight;

            double const base = static_cast<double>(census.total - census.deathKnights);
            double share = 0.0;
            for (StreamCell const& cell : cells)
                if (cell.race == gone.race && cell.cls == gone.cls)
                    share = cell.share;

            double const excess = census.cells[StreamCellKey(gone.race, gone.cls)] - share * base;
            pairChecked =
                gone.cls != StreamDeathKnight && excess > 1e-9 && (excess >= 1.0 - 1e-9 || !settings.startAreaLimit);
            pairBefore = deviation();
            erase(i);
            ++stats.replacements;
            replaceOwed = true;
            replaceAt = now + (params.replaceLagMax ? next(params.replaceLagMax + 1) : 0);
            if (replaceAt > now)
                pairChecked = false;
            else
                land();

            replaced.push_back(now);
            while (!replaced.empty() && replaced.front() <= now - 3600.0)
                replaced.pop_front();

            if (replaced.size() > settings.perHour + 1)
                ++stats.replaceOverHour;
        }
        else
        {
            StreamChoice const choice = StreamChoose(cells, deathKnightCells, census, settings, wave);
            if (choice.index < 0)
            {
                ++stats.silent;
                continue;
            }

            make(choice, count);
        }

        quietSince = now;
        if (now < burstUntil && ++burstCount > 1)
            ++stats.bursts;

        if (steadyPace && count < settings.ceiling)
        {
            steady.push_back(now);
            while (!steady.empty() && (steady.front() <= now - 3600.0 || steady.front() <= lastUnsteady))
                steady.pop_front();

            if (steady.size() > settings.perHour + 1)
                ++stats.overHour;
        }
    }

    stats.unfollowed = stats.replacements - landed - (replaceOwed ? 1 : 0);
    stats.finalDeviation = deviation();
    stats.finalRoster = census.total;
    stats.finalHigh = census.high;
    stats.finalHighDeathKnights = census.highDeathKnights;
    return stats;
}

// "perHour=.. opening=.. ..." for a failure line, so a counterexample can be replayed
inline std::string StreamSimText(StreamSimParams const& params)
{
    StreamSettings const& s = params.settings;
    return "seed=" + std::to_string(params.seed) + " perHour=" + std::to_string(s.perHour) +
           " opening=" + std::to_string(s.opening) + " limit=" + std::to_string(s.startAreaLimit) +
           " ceiling=" + std::to_string(s.ceiling) + " seconds=" + std::to_string(params.seconds) +
           " tick=" + std::to_string(params.tickMin) + "-" + std::to_string(params.tickMax) +
           " jumps=" + std::to_string(params.jumpPermille) + "/" + std::to_string(params.jumpMax) +
           " hoursPerLevel=" + std::to_string(params.hoursPerLevel) + " start=" + std::to_string(params.startRoster) +
           " remove=" + std::to_string(params.removePerHour) + " resize=" + std::to_string(params.resizePermille) +
           "/" + std::to_string(params.resizeSeconds) + " stopAt=" + std::to_string(params.stopAt) +
           " deathKnightPercent=" + std::to_string(s.deathKnightPercent) + " cap=" + std::to_string(params.capLevel) +
           " retire=" + std::to_string(params.retirePerHour) + " replace=" + std::to_string(params.replace) + "/" +
           std::to_string(params.replaceLagMax) + " protect=" + std::to_string(params.protectPermille) +
           " busy=" + std::to_string(params.busyPermille) + "/" + std::to_string(params.busySeconds) +
           " startCells=" + std::to_string(params.startCells) + " startAtCap=" + std::to_string(params.startAtCap);
}

// The stream's checks: the share table (GP.30), the picker, the waits and the pace, then random runs that search for
// a counterexample to the invariants (never above the ceiling, never into a full area, at most PerHour + 1 in an hour
// after the opening, no burst after a wait or a jump, a stop loses at most one bot, never silent while on with room,
// only legal picks), and GP20's Death Knights: their rule, their shares and their wave, the scenarios at a cap of 70
// (their share from level 55 up converges, the start areas keep the rest of the inflow, nothing below the cap is
// deleted, a due one comes with every start area full) and none while they may not be made. `seed` starts the random
// runs; "--full" runs more.
inline uint32_t StreamSelftest(std::vector<std::string>& failures, bool full, uint32_t seed)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("stream: " + what);
    };
    auto within = [](double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; };

    // The share table: teams and races equal, the classes of a team 12 % except the single-race ones at 8 %
    std::vector<StreamPair> const pairs = StreamWotlkPairs();
    std::vector<StreamCell> const cells = StreamShares(pairs);
    check(cells.size() == 52, "52 race and class cells without Death Knights, got " + std::to_string(cells.size()));
    double sum = 0.0;
    std::map<uint8_t, double> raceShares;
    std::map<uint32_t, double> classShares;  // team << 8 | class
    bool deathKnight = false;
    bool withinLimit = true;
    for (StreamCell const& cell : cells)
    {
        sum += cell.share;
        raceShares[cell.race] += cell.share;
        classShares[static_cast<uint32_t>(cell.team) << 8 | cell.cls] += cell.share;
        deathKnight |= cell.cls == StreamDeathKnight;
    }

    for (StreamCell const& cell : cells)
        withinLimit &= cell.share <= StreamClassShareLimit * raceShares[cell.race] + 1e-9;

    check(within(sum, 1.0, 1e-9), "the shares add up to 1");
    check(!deathKnight, "no Death Knight cell among the nine classes' shares");
    check(withinLimit, "every class at most 40 % of its race");
    bool racesEqual = raceShares.size() == 10;
    for (auto const& [race, share] : raceShares)
        racesEqual &= within(share, 0.1, 1e-6);

    check(racesEqual, "ten races, each 20 % of its team (10 % of the roster)");
    bool classesRight = classShares.size() == 18;
    for (auto const& [key, share] : classShares)
    {
        uint8_t const cls = key & 0xFF;
        bool const single = cls == 11 || (cls == 7 && !(key >> 8)) || (cls == 2 && (key >> 8));
        classesRight &= within(share * 2.0, single ? 0.08 : 0.12, 5e-4);
    }

    check(classesRight, "per team: Druids, Alliance Shamans and Horde Paladins 8 %, every other class 12 %");
    // The user's table (DECISIONS GP.30), whole percent of the race
    struct Expected
    {
        uint8_t race;
        uint8_t cls;
        double percent;
    };
    std::vector<Expected> const expected = {
        {4, 11, 40}, {4, 3, 21},  {4, 5, 15},  {4, 4, 13},  {4, 1, 11},  {11, 7, 40}, {11, 2, 14},
        {11, 3, 14}, {11, 8, 13}, {11, 5, 11}, {11, 1, 8},  {6, 11, 40}, {6, 7, 23},  {6, 3, 19},
        {6, 1, 18},  {10, 2, 40}, {10, 5, 14}, {10, 8, 14}, {10, 9, 13}, {10, 4, 10}, {10, 3, 9}};
    for (Expected const& row : expected)
    {
        auto const it = std::find_if(cells.begin(), cells.end(), [&row](StreamCell const& cell)
                                     { return cell.race == row.race && cell.cls == row.cls; });
        double const percent = it == cells.end() ? -1.0 : it->share / raceShares[row.race] * 100.0;
        check(within(percent, row.percent, 0.55), StreamRaceName(row.race) + " " + StreamClassName(row.cls) + " " +
                                                      std::to_string(percent) + " % of the race, the table says " +
                                                      std::to_string(row.percent));
    }

    // One team alone (the other's races disabled): it takes the whole roster
    std::vector<StreamPair> horde;
    for (StreamPair const& pair : pairs)
        if (pair.team)
            horde.push_back(pair);

    double hordeSum = 0.0;
    for (StreamCell const& cell : StreamShares(horde))
        hordeSum += cell.share;

    check(within(hordeSum, 1.0, 1e-9), "one team alone holds the whole roster");
    // A race with two classes: each its half, above the 40 % limit, since the race's share must be met
    std::vector<StreamCell> const narrow = StreamShares({{1, 1, 0}, {1, 8, 0}, {3, 1, 0}, {3, 3, 0}, {3, 4, 0}});
    check(narrow.size() == 5 && within(narrow[0].share + narrow[1].share, 0.5, 1e-6) &&
              within(narrow[0].share, 0.25, 1e-3),
          "a race with two classes: its share met, each class its half");

    // GP20: whether a Death Knight may be made; their own shares (teams equal, the races of a team equal)
    check(DeathKnightMayBeMade(false, 2, 70, 55) && DeathKnightMayBeMade(false, 2, 55, 55) &&
              !DeathKnightMayBeMade(true, 2, 80, 55) && !DeathKnightMayBeMade(false, 1, 70, 55) &&
              !DeathKnightMayBeMade(false, 2, 54, 55),
          "a Death Knight may be made with its switch on, Wrath and a cap of the heroic level or above; never with "
          "the switch off");
    std::vector<StreamCell> const deathKnightCells = StreamDeathKnightShares(pairs);
    bool deathKnightsEqual = deathKnightCells.size() == 10;
    for (StreamCell const& cell : deathKnightCells)
        deathKnightsEqual &= cell.cls == StreamDeathKnight && within(cell.share, 0.1, 1e-9);

    check(deathKnightsEqual, "ten Death Knight cells, one per race, each a tenth of the Death Knights");
    std::vector<StreamCell> const hordeKnights = StreamDeathKnightShares(horde);
    check(hordeKnights.size() == 5 && within(hordeKnights[0].share, 0.2, 1e-9),
          "one team alone: five Death Knight cells of a fifth");
    std::vector<StreamPair> nineClasses;
    for (StreamPair const& pair : pairs)
        if (pair.cls != StreamDeathKnight)
            nineClasses.push_back(pair);

    // Due: below a tenth of the bots of level 55 and up, within the wave's part; never without such bots or a cell
    StreamCensus high;
    high.high = 100;
    high.highDeathKnights = 9;
    StreamWave wave;
    check(StreamDeathKnightDue(deathKnightCells, high, 25, wave) &&
              !StreamDeathKnightDue(deathKnightCells, high, 0, wave) &&
              !StreamDeathKnightDue(StreamDeathKnightShares(nineClasses), high, 25, wave),
          "a Death Knight is due below a tenth; none with a part of 0 or no legal cell");
    high.highDeathKnights = 10;
    bool const atShare = StreamDeathKnightDue(deathKnightCells, high, 100, wave);
    high.highDeathKnights = 0;
    high.high = 0;
    check(!atShare && !StreamDeathKnightDue(deathKnightCells, high, 100, wave),
          "none is due at a tenth, nor without a bot of level 55 and up");
    high.high = 100000;
    uint32_t waveKnights = 0;
    for (uint32_t n = 0; n < 100; ++n)
    {
        bool const due = StreamDeathKnightDue(deathKnightCells, high, 25, wave);
        ++wave.made;
        wave.deathKnights += due;
        waveKnights += due;
    }

    check(waveKnights == 25, "a part of 25 %: 25 Death Knights in 100 creations, got " + std::to_string(waveKnights));
    // Every start area full: a due Death Knight is still made (the limit does not apply), else the stream waits
    StreamCensus allFull;
    for (uint8_t const area : StreamStartAreas)
        allFull.young[area] = 3;

    allFull.high = 50;
    StreamSettings fullSettings;
    fullSettings.perHour = 60;
    fullSettings.ceiling = 1000;
    fullSettings.startAreaLimit = 3;
    fullSettings.deathKnightPercent = 25;
    StreamChoice const fullChoice = StreamChoose(cells, deathKnightCells, allFull, fullSettings, StreamWave());
    bool const fullRoom = StreamHasRoom(cells, deathKnightCells, allFull, fullSettings, StreamWave());
    fullSettings.deathKnightPercent = 0;
    check(fullRoom && fullChoice.deathKnight && fullChoice.index >= 0 &&
              StreamWaitFor(fullSettings, 50, false, fullRoom) == StreamWait::None &&
              StreamChoose(cells, deathKnightCells, allFull, fullSettings, StreamWave()).index < 0 &&
              !StreamHasRoom(cells, deathKnightCells, allFull, fullSettings, StreamWave()),
          "every start area full: a due Death Knight is made; with the switch off the stream waits");
    // The race: furthest below its share of the Death Knights
    StreamCensus knights;
    knights.cells[StreamCellKey(1, StreamDeathKnight)] = 5;
    knights.deathKnights = 5;
    for (uint32_t n = 0; n < 95; ++n)
    {
        int32_t const pick = StreamDeathKnightPick(deathKnightCells, knights);
        ++knights.deathKnights;
        ++knights.cells[StreamCellKey(deathKnightCells[pick].race, StreamDeathKnight)];
    }

    bool racesEven = true;
    for (StreamCell const& cell : deathKnightCells)
        racesEven &= knights.cells[StreamCellKey(cell.race, StreamDeathKnight)] == 10;

    check(racesEven, "100 Death Knights from five Humans: ten of every race");
    std::vector<StreamBot> const highRows = {{1, 6, 55}, {2, 1, 54}, {3, 2, 70}, {4, 6, 80}};
    StreamCensus const highCount = StreamCount(highRows);
    check(highCount.high == 3 && highCount.highDeathKnights == 2 && StreamCount(highRows, 71).high == 1,
          "the census: the bots of the heroic level and up and their Death Knights");

    // Start areas: eight, gnomes with dwarves and trolls with orcs
    std::vector<uint8_t> areas;
    for (uint8_t const race : {1, 2, 3, 4, 5, 6, 7, 8, 10, 11})
        if (std::find(areas.begin(), areas.end(), StreamStartArea(race)) == areas.end())
            areas.push_back(StreamStartArea(race));

    check(areas.size() == 8 && StreamStartArea(7) == 3 && StreamStartArea(8) == 2 && std::size(StreamStartAreas) == 8,
          "eight start areas: gnomes with dwarves, trolls with orcs");
    check(StreamAreaHasRoom(4, 5) && !StreamAreaHasRoom(5, 5) && StreamAreaHasRoom(1000, 0),
          "an area has room below its limit; a limit of 0 is none");

    // The picker: from an empty roster each cell stays within one bot of its share; Death Knights in the roster
    // change no cell's share
    StreamCensus census;
    census.total = 100;
    census.deathKnights = 100;
    census.cells[StreamCellKey(1, StreamDeathKnight)] = 100;
    double worst = 0.0;
    for (uint32_t n = 0; n < 2000; ++n)
    {
        int32_t const pick = StreamPick(cells, census, 0);
        if (pick < 0)
            break;

        ++census.total;
        ++census.cells[StreamCellKey(cells[pick].race, cells[pick].cls)];
        for (StreamCell const& cell : cells)
            worst = std::max(worst, std::abs(census.cells[StreamCellKey(cell.race, cell.cls)] -
                                             cell.share * (census.total - census.deathKnights)));
    }

    check(census.total == 2100 && worst < 1.0 + 1e-9,
          "2000 picks over 100 Death Knights: every cell within one bot of its share (worst " + std::to_string(worst) +
              ")");
    // A full area is skipped for the next cell; no room at all is no pick
    StreamCensus crowded;
    for (uint8_t const area : StreamStartAreas)
        crowded.young[area] = 3;

    check(StreamPick(cells, crowded, 3) < 0 && !StreamAnyRoom(cells, crowded, 3) && StreamPick(cells, crowded, 0) >= 0,
          "every area full: no pick and no room; no limit: a pick");
    crowded.young[6] = 2;
    int32_t const tauren = StreamPick(cells, crowded, 3);
    check(tauren >= 0 && cells[tauren].race == 6 && StreamAnyRoom(cells, crowded, 3),
          "only the Tauren area has room: a Tauren");
    std::vector<StreamBot> const rows = {{7, 1, 1}, {3, 3, 5}, {3, 6, 58}, {8, 7, 6}, {2, 1, 2}};
    StreamCensus const counted = StreamCount(rows);
    check(counted.total == 5 && counted.deathKnights == 1 && counted.young.at(3) == 2 && counted.young.at(2) == 1 &&
              counted.cells.at(StreamCellKey(3, 6)) == 1,
          "the census: gnomes and dwarves in one area, level 6 not young, Death Knights counted");

    // The waits, in their order
    StreamSettings settings;
    settings.perHour = 30;
    settings.ceiling = 100;
    check(StreamWaitFor(StreamSettings(), 0, false, true) == StreamWait::Off &&
              StreamWaitFor(settings, 50, true, true) == StreamWait::Resize &&
              StreamWaitFor(settings, 100, false, true) == StreamWait::Ceiling &&
              StreamWaitFor(settings, 50, false, false) == StreamWait::AreaFull &&
              StreamWaitFor(settings, 99, false, true) == StreamWait::None,
          "the waits: off, a resize, the ceiling, no area with room, else none");
    check(std::string(StreamWaitName(StreamWait::AreaFull)) == "area_full" &&
              std::string(StreamWaitName(StreamWait::Ceiling)) == "ceiling" &&
              std::string(StreamWaitName(StreamWait::Resize)) == "resize",
          "the wait words area_full, ceiling, resize");
    check(StreamWaitLogged(StreamWait::AreaFull) && StreamWaitLogged(StreamWait::Ceiling) &&
              StreamWaitLogged(StreamWait::Resize) && !StreamWaitLogged(StreamWait::Off) &&
              !StreamWaitLogged(StreamWait::None),
          "rows for the waits area_full, ceiling, resize; none for off and none");
    settings.opening = 40;
    check(StreamRate(settings, 39) == 720 && StreamRate(settings, 40) == 30 && StreamRate(StreamSettings(), 0) == 0 &&
              StreamInterval(720) == 5 && StreamInterval(7) == 515,
          "the rate: a bot per 5 s below Opening, then PerHour; intervals rounded up");

    // The pace: exact counts at 1 s ticks, a jump yields one bot, a wait owes nothing
    StreamPace pace;
    uint32_t made = 0;
    for (uint32_t t = 0; t <= 60; ++t)
        made += StreamDue(pace, 720, StreamWait::None, t);

    check(made == 12, "the opening's pace: 12 bots in 60 s, got " + std::to_string(made));
    pace = StreamPace();
    made = 0;
    for (uint32_t t = 0; t <= 3600; ++t)
        made += StreamDue(pace, 60, StreamWait::None, t);

    check(made == 60, "60 per hour: 60 bots in an hour, got " + std::to_string(made));
    bool const jumped = StreamDue(pace, 60, StreamWait::None, 3600 + 7200);
    made = 0;
    for (uint32_t t = 10801; t < 10800 + 60; ++t)
        made += StreamDue(pace, 60, StreamWait::None, t);

    check(jumped && made == 0 && StreamDue(pace, 60, StreamWait::None, 10860),
          "a jump of two hours: one bot, the next a whole interval later");
    for (uint32_t t = 10861; t < 20000; ++t)
        StreamDue(pace, 60, StreamWait::Ceiling, t);

    made = 0;
    for (uint32_t t = 20000; t < 20060; ++t)
        made += StreamDue(pace, 60, StreamWait::None, t);

    check(made == 0 && StreamDue(pace, 60, StreamWait::None, 20060),
          "after a long wait nothing is owed: the next bot an interval after it ends");

    // A stop and start loses at most one bot: the same run with and without a stop
    uint32_t stops = 0;
    for (uint32_t i = 0; i < (full ? 200u : 40u); ++i)
    {
        StreamSimParams params;
        params.seed = seed + 7919 * i;
        uint32_t const r = params.seed * 2654435761u;
        params.settings.perHour = 1 + r % 400;
        params.settings.opening = (r >> 9) % 3 ? 0 : (r >> 11) % 300;
        params.settings.ceiling = 100000;
        params.seconds = 3600 + (r >> 13) % 7200;
        params.tickMax = 1 + (r >> 17) % 3;  // ticks well below an interval, as a world update's
        params.stopAt = 1 + (r >> 3) % params.seconds;
        StreamSimStats const without = SimulateStream(
            [&]
            {
                StreamSimParams p = params;
                p.stopAt = 0;
                return p;
            }());
        StreamSimStats const with = SimulateStream(params);
        // A stop loses the pace's credit, less than a bot; afterwards the opening may catch up by one
        bool const ok = with.created + 1 >= without.created && with.created <= without.created + 1;
        stops += ok;
        if (!ok)
            failures.push_back("stream: " + std::to_string(with.created) + " bots with a stop, " +
                               std::to_string(without.created) + " without: " + StreamSimText(params));
    }

    check(stops == (full ? 200u : 40u), "a stop and start loses at most one bot");

    // GP20's scenarios: Death Knights switched on at a cap of 70, the roster full and renewed by the retirement at the
    // cap; the same with the switch off; and with crowded start areas
    uint32_t const scenarios = full ? 8 : 3;
    for (uint32_t i = 0; i < scenarios; ++i)
    {
        StreamSimParams params;
        params.seed = seed + 104729 * i;
        params.settings.perHour = 120;
        params.settings.startAreaLimit = 30;
        params.settings.ceiling = 800;
        params.settings.deathKnightPercent = 25;
        params.seconds = 12 * 3600;
        params.hoursPerLevel = 0.1;
        params.startRoster = 800;
        params.deathKnightPct = 0;
        params.capLevel = 70;
        params.retirePerHour = 60;
        StreamSimStats const on = SimulateStream(params);
        std::string const inputs = StreamSimText(params);
        double const share =
            on.finalHigh ? static_cast<double>(on.finalHighDeathKnights) / static_cast<double>(on.finalHigh) : 0.0;
        check(!on.overCeiling && !on.intoFullArea && !on.silent && !on.badPicks && !on.overShare && !on.overWave,
              "cap 70, switch on: the invariants: " + inputs);
        check(on.finalHigh >= 100 && within(share, 0.1, 0.02),
              "cap 70, switch on: the Death Knights' share from level 55 up converges to a tenth, got " +
                  std::to_string(on.finalHighDeathKnights) + " of " + std::to_string(on.finalHigh) + ": " + inputs);
        check(on.deathKnightsMade && on.deathKnightsMade * 100 <= 25 * on.created + 100,
              "cap 70, switch on: the start areas keep at least 75 % of the inflow (" +
                  std::to_string(on.deathKnightsMade) + " Death Knights of " + std::to_string(on.created) +
                  "): " + inputs);
        check(!on.deletedBelowCap, "cap 70, switch on: no bot below the cap deleted: " + inputs);

        params.settings.deathKnightPercent = 0;
        StreamSimStats const off = SimulateStream(params);
        check(!off.deathKnightsMade && !off.badPicks && !off.finalHighDeathKnights && off.created,
              "cap 70, switch off: no Death Knight, the stream goes on: " + StreamSimText(params));

        params.settings.deathKnightPercent = 25;
        params.settings.startAreaLimit = 2;
        params.hoursPerLevel = 0.5;
        StreamSimStats const crowded = SimulateStream(params);
        check(!crowded.intoFullArea && !crowded.silent && !crowded.overShare && !crowded.overWave &&
                  crowded.deathKnightsWhileFull,
              "crowded start areas: due Death Knights come while every area is full, no other bot does: " +
                  StreamSimText(params));
    }

    // Random runs searching for a counterexample to the invariants
    uint32_t const runs = full ? 400 : 60;
    for (uint32_t i = 0; i < runs; ++i)
    {
        uint64_t state = (seed + i) * 0x9E3779B97F4A7C15ull + 7;
        auto next = [&state](uint32_t bound)
        {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return bound ? static_cast<uint32_t>(state % bound) : 0;
        };
        StreamSimParams params;
        params.seed = seed + i;
        params.settings.perHour = next(4) ? 1 + next(300) : next(5000);
        params.settings.opening = next(2) ? next(600) : 0;
        params.settings.startAreaLimit = next(3) ? next(40) : 0;
        params.settings.ceiling = next(10) ? next(1200) : 0;
        params.seconds = 1800 + next(4 * 3600);
        params.tickMin = 1 + next(3);
        params.tickMax = params.tickMin + next(next(4) ? 5 : 60);
        params.jumpPermille = next(2) ? next(10) : 0;
        params.jumpMax = 1 + next(7200);
        params.hoursPerLevel = 0.05 + next(2000) / 1000.0;
        params.startRoster = next(2) ? next(params.settings.ceiling + 100) : 0;
        params.deathKnightPct = next(15);
        params.removePerHour = next(2) ? next(300) : 0;
        params.resizePermille = next(2) ? next(5) : 0;
        params.resizeSeconds = 10 + next(600);
        params.stopAt = next(3) ? 0 : 1 + next(params.seconds);
        params.settings.deathKnightPercent = next(2) ? next(101) : 0;
        params.capLevel = next(3) ? 80 : 50 + next(31);
        params.retirePerHour = next(2) ? next(200) : 0;
        // GP13d: the replacement at the ceiling in half the runs (drawn last, so the other inputs stay the same)
        params.replace = next(2);
        params.replaceLagMax = next(2) ? next(30) : 0;
        params.protectPermille = next(2) ? next(1001) : 0;
        params.busyPermille = next(2) ? next(5) : 0;
        params.busySeconds = 10 + next(300);
        StreamSimStats const stats = SimulateStream(params);
        std::string const inputs = StreamSimText(params);
        check(!stats.overCeiling, "above the ceiling " + std::to_string(stats.overCeiling) + "x: " + inputs);
        check(!stats.intoFullArea, "into a full area " + std::to_string(stats.intoFullArea) + "x: " + inputs);
        check(!stats.overHour, "more than PerHour + 1 in an hour " + std::to_string(stats.overHour) + "x: " + inputs);
        check(!stats.bursts, "a burst after a wait or a jump " + std::to_string(stats.bursts) + "x: " + inputs);
        check(!stats.silent, "silent while on with room " + std::to_string(stats.silent) + "x: " + inputs);
        check(!stats.badPicks, "an illegal pick " + std::to_string(stats.badPicks) + "x: " + inputs);
        check(!stats.overShare,
              "a Death Knight at or above its share " + std::to_string(stats.overShare) + "x: " + inputs);
        check(!stats.overWave,
              "Death Knights above the wave's part " + std::to_string(stats.overWave) + "x: " + inputs);
        check(!stats.replacedBelowCap && !stats.replacedProtected && !stats.replacedKnight && !stats.badReplaces &&
                  !stats.replaceOpening && !stats.replaceOverHour && !stats.unfollowed && !stats.shareGrew &&
                  (!stats.replaceStalls || params.removePerHour || params.retirePerHour) &&
                  (params.replace || !stats.replacements),
              "the replacement: below the cap " + std::to_string(stats.replacedBelowCap) + ", protected " +
                  std::to_string(stats.replacedProtected) + ", Death Knights " + std::to_string(stats.replacedKnight) +
                  ", off its state " + std::to_string(stats.badReplaces) + ", at the opening's pace " +
                  std::to_string(stats.replaceOpening) + ", over the hour " + std::to_string(stats.replaceOverHour) +
                  ", unfollowed " + std::to_string(stats.unfollowed) + ", shares moved away " +
                  std::to_string(stats.shareGrew) + ", stalls " + std::to_string(stats.replaceStalls) + ": " + inputs);
    }

    return checks;
}

// GP13d: the replacement at the ceiling (StreamReplacePick) and its waits, then the scenarios: a skewed roster at the
// cap converges to its shares at the PerHour pace although Opening is above the ceiling; with every bot protected
// the stream waits; with lags, busy retire passes, resizes, protected bots and Death Knights every invariant holds.
// The random runs of StreamSelftest search the rest.
inline uint32_t ReplaceSelftest(std::vector<std::string>& failures, bool full, uint32_t seed)
{
    uint32_t checks = 0;
    auto check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("replace: " + what);
    };

    std::vector<StreamPair> const pairs = StreamWotlkPairs();
    std::vector<StreamCell> const cells = StreamShares(pairs);
    std::vector<StreamCell> const deathKnightCells = StreamDeathKnightShares(pairs);
    StreamReplaceBot const plain{7, 1, 1, 80, 0, 0};
    check(StreamDeletable(plain, 80) && !StreamDeletable({7, 1, 1, 79, 0, 0}, 80) &&
              !StreamDeletable({7, 1, 1, 80, 1, 0}, 80) && !StreamDeletable({7, 1, 1, 80, 0, RetireArenaTeam}, 80) &&
              !StreamDeletable({0, 1, 1, 80, 0, 0}, 80) && !StreamDeletable(plain, 0),
          "deletable: at the cap, score 0, no protection; never below the cap, met, protected or without a cap");
    check(!StreamDeletable({7, 1, 1, 80, 0, RetireRaidGuild}, 80) && StreamDeletable(plain, 80),
          "deletable: never a raiding guild's member, another guild's member is");

    StreamSettings settings;
    settings.perHour = 30;
    settings.ceiling = 100;
    settings.opening = 500;
    check(StreamMayReplace(settings, 100, false, false, false) &&
              !StreamMayReplace(settings, 99, false, false, false) &&
              !StreamMayReplace(settings, 101, false, false, false) &&
              !StreamMayReplace(settings, 100, true, false, false) &&
              !StreamMayReplace(settings, 100, false, true, false) &&
              !StreamMayReplace(settings, 100, false, false, true) &&
              !StreamMayReplace(StreamSettings(), 0, false, false, false),
          "a replacement only at exactly the ceiling, with no resize, retire pass or replacement owed, the stream on");
    check(StreamWaitFor(settings, 100, false, true, true) == StreamWait::None &&
              StreamWaitFor(settings, 100, false, false, true) == StreamWait::AreaFull &&
              StreamWaitFor(settings, 100, false, true, false) == StreamWait::Ceiling &&
              StreamWaitFor(settings, 101, false, true, true) == StreamWait::Ceiling &&
              StreamWaitFor(settings, 100, true, true, true) == StreamWait::Resize,
          "the waits at the ceiling: none with a replacement, area_full without its bot, else the ceiling; above it "
          "always the ceiling");
    check(StreamRate(settings, 100) == 30 && StreamRate(settings, 99) == 720 && StreamRate(settings, 101) == 30,
          "Opening above the ceiling: the opening's pace below the ceiling, PerHour at it");

    // The pick: the cell furthest above its share; never below the cap, met or protected
    std::vector<StreamBot> rows;
    for (uint32_t n = 0; n < 40; ++n)
        rows.push_back({1, 1, 80});  // Human Warriors, far above their share

    for (uint32_t n = 0; n < 20; ++n)
        rows.push_back({2, 1, 80});  // Orc Warriors, above it too

    std::vector<StreamReplaceBot> bots = {
        {1, 1, 1, 79, 0, 0}, {2, 1, 1, 80, 3, 0}, {3, 1, 1, 80, 0, RetireFriendOfReal},
        {4, 2, 1, 80, 0, 0}, {5, 2, 1, 80, 0, 0}, {6, 1, 1, 80, 0, 0}};
    StreamCensus census = StreamCount(rows);
    StreamReplacement pick = StreamReplacePick(cells, deathKnightCells, census, settings, StreamWave(), bots, 80, seed);
    double share = 0.0;
    for (StreamCell const& cell : cells)
        if (cell.race == 1 && cell.cls == 1)
            share = cell.share;

    check(pick.guid == 6 && pick.deletable == 3 && pick.held == 40 && std::abs(pick.target - share * 61) < 1e-9 &&
              pick.choice.index >= 0 && !pick.choice.deathKnight,
          "the pick: the never-met Human Warrior at the cap, its cell 40 against its share of 61, a bot follows");
    bots[5].level = 70;
    pick = StreamReplacePick(cells, deathKnightCells, census, settings, StreamWave(), bots, 80, seed);
    uint32_t const first = pick.guid;
    check((first == 4 || first == 5) && pick.deletable == 2,
          "the Human Warrior below the cap: an Orc Warrior instead, within its cell by the order key");
    pick = StreamReplacePick(cells, deathKnightCells, census, settings, StreamWave(), bots, 80, seed + 1);
    StreamReplacement const again =
        StreamReplacePick(cells, deathKnightCells, census, settings, StreamWave(), bots, 80, seed);
    check(again.guid == first && (pick.guid == 4 || pick.guid == 5), "the order key: the same seed, the same bot");
    // No cell above its share: the largest excess is still taken; ties go to the lowest race, then class
    StreamCensus empty;
    std::vector<StreamReplaceBot> const even = {{1, 3, 1, 80, 0, 0}, {2, 1, 2, 80, 0, 0}, {3, 1, 1, 80, 0, 0}};
    pick = StreamReplacePick(cells, deathKnightCells, empty, settings, StreamWave(), even, 80, seed);
    double excess[3] = {0.0, 0.0, 0.0};
    for (size_t k = 0; k < even.size(); ++k)
        for (StreamCell const& cell : cells)
            if (cell.race == even[k].race && cell.cls == even[k].cls)
                excess[k] = -cell.share;

    size_t bestIndex = 0;
    for (size_t k = 1; k < 3; ++k)
        if (excess[k] > excess[bestIndex] + 1e-9 ||
            (std::abs(excess[k] - excess[bestIndex]) <= 1e-9 &&
             (even[k].race != even[bestIndex].race ? even[k].race < even[bestIndex].race
                                                   : even[k].cls < even[bestIndex].cls)))
            bestIndex = k;

    check(pick.guid == even[bestIndex].guid, "no cell above its share: the largest excess, ties by race and class");
    // Death Knights: only while above a tenth of the bots of 55 and up
    std::vector<StreamBot> knightRows;
    for (uint32_t n = 0; n < 100; ++n)
        knightRows.push_back({static_cast<uint8_t>(n < 10 ? 1 : 2), static_cast<uint8_t>(n < 10 ? 6 : 1), 80});

    std::vector<StreamReplaceBot> const knight = {{1, 1, 6, 80, 0, 0}};
    StreamCensus knights = StreamCount(knightRows);
    bool const atTenth =
        StreamReplacePick(cells, deathKnightCells, knights, settings, StreamWave(), knight, 80, seed).deletable == 0;
    knightRows.push_back({1, 6, 80});
    knights = StreamCount(knightRows);
    check(atTenth &&
              StreamReplacePick(cells, deathKnightCells, knights, settings, StreamWave(), knight, 80, seed).guid == 1,
          "a Death Knight at a tenth of the bots of 55 and up stays; above it, it may go");
    // Every start area full and no Death Knight due: deletable, but nothing deleted (area_full)
    settings.startAreaLimit = 2;
    for (uint8_t const area : StreamStartAreas)
        census.young[area] = 2;

    bots[5].level = 80;
    pick = StreamReplacePick(cells, deathKnightCells, census, settings, StreamWave(), bots, 80, seed);
    check(pick.deletable == 3 && !pick.guid && pick.choice.index < 0 &&
              StreamWaitFor(settings, 100, false, pick.choice.index >= 0, pick.deletable > 0) == StreamWait::AreaFull,
          "every start area full: nothing deleted, the stream waits (area_full)");
    settings.startAreaLimit = 0;

    // With no deletable bot the stream waits at the ceiling and owes nothing; once one exists it resumes at its rate
    StreamPace pace;
    uint32_t made = 0;
    for (uint32_t t = 0; t < 3600; ++t)
        made += StreamDue(pace, StreamRate(settings, 100), StreamWaitFor(settings, 100, false, true, false), t);

    uint32_t firstAfter = 0;
    for (uint32_t t = 3600; t < 3600 + 600 && !firstAfter; ++t)
        if (StreamDue(pace, StreamRate(settings, 100), StreamWaitFor(settings, 100, false, true, true), t))
            firstAfter = t;

    check(!made && firstAfter == 3600 + StreamInterval(30),
          "no deletable bot: the stream waits; then the next replacement a whole interval later (" +
              std::to_string(firstAfter) + ")");

    // The scenarios: a skewed roster at the cap, Opening above the ceiling (the trap: replacements at the opening's
    // pace would delete a bot every 5 s)
    StreamSimParams skew;
    skew.seed = seed;
    skew.settings.perHour = 120;
    skew.settings.opening = 1000;
    skew.settings.ceiling = 300;
    skew.seconds = 6 * 3600;
    skew.hoursPerLevel = 20.0;  // the new bots stay below the cap
    skew.startRoster = 300;
    skew.startCells = 8;
    skew.startAtCap = true;
    skew.replace = true;
    StreamSimStats const converged = SimulateStream(skew);
    std::string const inputs = StreamSimText(skew);
    auto clean = [](StreamSimStats const& stats)
    {
        return !stats.overCeiling && !stats.intoFullArea && !stats.overHour && !stats.bursts && !stats.silent &&
               !stats.badPicks && !stats.replacedBelowCap && !stats.replacedProtected && !stats.replacedKnight &&
               !stats.badReplaces && !stats.replaceOpening && !stats.replaceOverHour && !stats.unfollowed &&
               !stats.shareGrew && !stats.replaceStalls;
    };
    check(clean(converged), "skewed roster: the invariants: " + inputs);
    check(converged.replacements >= 300 && converged.replacements <= 6 * 121 && converged.finalRoster == 300,
          "skewed roster: every bot at the cap replaced at PerHour, the roster at the ceiling (" +
              std::to_string(converged.replacements) + " replacements): " + inputs);
    check(converged.startDeviation > 300.0 && converged.finalDeviation < static_cast<double>(cells.size()),
          "skewed roster: the shares converge, distance " + std::to_string(converged.startDeviation) + " -> " +
              std::to_string(converged.finalDeviation) + ": " + inputs);

    StreamSimParams guarded = skew;
    guarded.protectPermille = 1000;
    StreamSimStats const waited = SimulateStream(guarded);
    check(clean(waited) && !waited.replacements && !waited.created && waited.waitTicks,
          "every bot protected: nothing deleted, the stream waits at the ceiling: " + StreamSimText(guarded));

    // Lags, busy retire passes, resizes, protected bots and Death Knights at a cap of 70
    uint32_t const mixed = full ? 6 : 2;
    for (uint32_t i = 0; i < mixed; ++i)
    {
        StreamSimParams params;
        params.seed = seed + 15485863 * i;
        params.settings.perHour = 60 + 60 * i;
        params.settings.opening = 2000;
        params.settings.startAreaLimit = 10;
        params.settings.ceiling = 600;
        params.settings.deathKnightPercent = 25;
        params.seconds = 8 * 3600;
        params.hoursPerLevel = 0.1;
        params.startRoster = 600;
        params.deathKnightPct = 15;
        params.capLevel = 70;
        params.replace = true;
        params.replaceLagMax = 20;
        params.protectPermille = 300;
        params.busyPermille = 3;
        params.resizePermille = 2;
        StreamSimStats const stats = SimulateStream(params);
        check(clean(stats) && !stats.overShare && !stats.overWave && stats.replacements &&
                  stats.finalRoster + 1 >= params.settings.ceiling,
              "lags, retire passes, resizes and Death Knights: the invariants (" + std::to_string(stats.replacements) +
                  " replacements): " + StreamSimText(params));
    }

    return checks;
}
}  // namespace PopulationPolicy

#endif
