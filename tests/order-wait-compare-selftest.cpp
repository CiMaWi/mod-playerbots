/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Consolidation-4 CN25g: the readers of an order's quiet, its empty node, its paid wait, its sit and its end answer as
// they did when every wait of its own wrote lastFound. OldRun hides the moved fields with the old ones and Old holds
// the old functions word for word; random orders run through both. The step's last commit deletes this file.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>

#include "QuestFieldExec.h"

using namespace Planner;
namespace X = Planner::QuestFieldExec;

struct OldRun : QuestOrderRun
{
    std::uint32_t lastFound{0};
    std::uint32_t paidSince{0};
    std::uint32_t paidMs{0};
    bool sitting{false};
    std::uint32_t satAt{0};
    std::uint32_t satQuiet{0};
};

namespace Old
{
using X::ExpectedOpen;
using X::HandInOpen;
using X::HasPoint;
using X::Later;
using X::LOOK_MS;
using X::MinutesMs;
using X::NpcSlackMs;
using X::QuickMs;
using X::SIT_AFTER_MS;
using X::Stamp;
using X::WaitYards;
using X::WalkBoundMinutes;

inline std::uint32_t QuietSince(OldRun const& run) { return Later(run.lastFound, Later(run.pointAt, run.arrivedAt)); }

inline std::uint32_t SitQuiet(OldRun const& run) { return Later(QuietSince(run), run.placeAt); }

inline bool SitsDown(OldRun const& run, bool still, std::uint32_t now)
{
    if (!run.arrivedAt || run.sitting || !still)
        return false;
    std::uint32_t const since = SitQuiet(run);
    if (run.satQuiet == since || now - since < SIT_AFTER_MS)
        return false;
    return !run.stoodAt || now - run.stoodAt >= SIT_AFTER_MS;
}

inline void SatDown(OldRun& run, std::uint32_t now, std::uint32_t sitMs = 0)
{
    run.sitting = true;
    run.satAt = Stamp(now);
    run.satQuiet = SitQuiet(run);
    run.sitMs = sitMs;
}

inline std::uint32_t StoodUp(OldRun& run, std::uint32_t now, bool byOther)
{
    std::uint32_t const sat = run.sitting ? now - run.satAt : 0;
    run.sitting = false;
    if (byOther)
    {
        run.satQuiet = 0;
        run.stoodAt = Stamp(now);
    }
    return sat;
}

inline bool MovesOn(OldRun const& run, std::uint32_t now)
{
    return run.sitting && run.waitSpot && run.sitMs && now - run.satAt >= run.sitMs;
}

inline std::uint32_t QuietMs(OldRun const& run, std::uint32_t now)
{
    if (HasPoint(run))
    {
        bool const found = run.lastFound && Later(run.lastFound, run.arrivedAt) == run.lastFound;
        std::uint32_t const since = Later(run.pointAt, found ? run.lastFound : 0);
        return since ? now - since : 0;
    }
    std::uint32_t const atPlace = now - run.arrivedAt;
    return run.lastFound ? std::min(atPlace, now - run.lastFound) : atPlace;
}

inline bool LeftInQuiet(OldRun const& run, std::uint32_t now)
{
    return run.lastLeft && now - run.lastLeft <= QuietMs(run, now);
}

inline bool EmptyHolds(OldRun const& run) { return run.emptyAt && Later(run.lastFound, run.emptyAt) == run.emptyAt; }

inline bool SeesEmpty(OldRun const& run, float yards, std::uint32_t now, bool busy)
{
    QuestOrder const& order = run.order;
    if (order.word != QuestOrderWord::Field || !order.node || run.aimNpc || run.seeks.empty())
        return false;
    if (!run.pointAt || yards > WaitYards(run) || busy || EmptyHolds(run))
        return false;
    return !LeftInQuiet(run, now);
}

inline void ReportEmpty(OldRun& run, std::uint32_t now)
{
    run.emptyAt = Stamp(now);
    run.paidSince = 0;
    run.paidMs = 0;
    run.respawnMs = 0;
}

inline bool BeginPaidWait(OldRun& run, std::uint32_t now, float pricedMinutes)
{
    if (!EmptyHolds(run) || run.paidSince || (!(pricedMinutes > 0.0f) && !run.respawnMs))
        return false;
    run.paidSince = Stamp(now);
    run.paidMs = std::max(QuickMs(run, MinutesMs(std::max(pricedMinutes, 0.0f))), run.respawnMs);
    return true;
}

inline bool PaidWait(OldRun const& run) { return run.paidSince && EmptyHolds(run); }

inline bool AwaitsRespawn(OldRun const& run) { return run.respawnMs && EmptyHolds(run); }

inline QuestOrderEnd QuietEnd(OldRun const& run, std::uint32_t now)
{
    if (HandInOpen(run.order, run.open))
        return QuestOrderEnd::NoEnder;
    return LeftInQuiet(run, now) ? QuestOrderEnd::Danger : QuestOrderEnd::Dry;
}

inline std::optional<QuestOrderEnd> End(OldRun const& run, std::uint32_t now, bool finding)
{
    if (run.replaced)
        return QuestOrderEnd::Replaced;
    QuestOrder const& order = run.order;
    if (order.end == QuestOrderEnd::Done && !order.expected.empty() && !ExpectedOpen(order, run.open))
        return QuestOrderEnd::Done;
    if (order.end == QuestOrderEnd::Arrived && run.arrivedAt && !finding)
        return QuestOrderEnd::Arrived;
    if (!run.arrivedAt)
    {
        if (!run.startedAt)
            return std::nullopt;
        // the start counts the log, so its count is the start's stamp until a credit comes
        // AU3d, AU.26: the time the bot could not walk (a fight, a recovery or rest) since the stamp is not counted
        auto const since = [&run, now](std::uint32_t stamp, std::uint32_t pausedAt)
        {
            std::uint32_t const wall = now - stamp;
            return wall - std::min(run.pausedMs - pausedAt, wall);
        };
        std::uint32_t walked = run.lastCount ? since(run.lastCount, run.pausedAtCount) : since(run.startedAt, 0);
        if (run.closerAt)
            walked = std::min(walked, since(run.closerAt, run.pausedAtCloser));
        if (walked >= MinutesMs(WalkBoundMinutes(order)) + NpcSlackMs(order))
            return QuestOrderEnd::Time;
        return std::nullopt;
    }
    std::uint32_t const atPlace = now - run.arrivedAt;
    // WQ18b part 3: an order at NPCs counts its stay from the last count of the log too (each hand-in and each take
    // restarts it, as a credit restarts the walk's bound); a field's stay is the planned one, from the arrival
    bool const atNpc = order.word == QuestOrderWord::HandIn;
    std::uint32_t const stayed = atNpc && run.lastCount ? std::min(atPlace, now - run.lastCount) : atPlace;
    // planner-3 PV6: a wait for a known respawn outlasts the stay (bounded by its paidMs)
    bool const awaits = run.respawnMs && PaidWait(run) && now - run.paidSince < run.paidMs;
    if (!awaits && stayed >= QuickMs(run, MinutesMs(order.minutes)) + NpcSlackMs(order))
        return PaidWait(run) && !finding ? QuietEnd(run, now) : QuestOrderEnd::Time;
    // Groups-guilds WS18g (WS.65): a member that waits at its group's service stop waits its stay out; no quiet there
    if (finding || order.stop == QuestStopKind::Service)
        return std::nullopt;
    if (PaidWait(run))
        return now - run.paidSince >= run.paidMs ? std::optional<QuestOrderEnd>(QuietEnd(run, now)) : std::nullopt;
    return QuietMs(run, now) >= QuickMs(run, LOOK_MS) ? std::optional<QuestOrderEnd>(QuietEnd(run, now)) : std::nullopt;
}

inline bool Working(OldRun const& run, std::uint32_t now, bool holds)
{
    if (run.order.word != QuestOrderWord::Field)
        return false;
    return holds || (run.lastFound && now - run.lastFound < LOOK_MS);
}
}  // namespace Old

struct Tally
{
    std::uint64_t asked = 0;
    std::uint64_t differ = 0;
};

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)) : 20261225u;
    std::mt19937 random(seed);
    auto const roll = [&random](std::uint32_t count) { return static_cast<std::uint32_t>(random() % count); };
    char const* const names[] = {"QuietSince",    "QuietMs", "LeftInQuiet", "EmptyHolds", "SeesEmpty", "PaidWait",
                                 "AwaitsRespawn", "Working", "SitsDown",    "MovesOn",    "End",       "record"};
    Tally tally[std::size(names)];
    std::uint64_t ends[16] = {};
    std::uint64_t waits = 0, lapsed = 0, ties = 0, wrong = 0;
    int const orders = 20000;
    for (int order = 0; order < orders; ++order)
    {
        QuestOrderRun run;
        run.order.word = static_cast<QuestOrderWord>(roll(4) ? static_cast<int>(QuestOrderWord::Field)
                                                             : static_cast<int>(QuestOrderWord::HandIn));
        run.order.node = roll(5) ? 7 : 0;
        run.order.minutes = 0.2f + roll(80) / 10.0f;
        run.order.walkMinutes = roll(30) / 10.0f;
        run.order.stop = roll(12) ? QuestStopKind{} : QuestStopKind::Service;
        run.quick = !roll(5);
        run.aimNpc = !roll(8);
        if (roll(6))
            run.seeks.emplace_back();
        // a third of the clocks wrap during the order
        std::uint32_t now = roll(3) ? 1000 + roll(1000000) : 0u - roll(400000);
        run.startedAt = run.lastCount = X::Stamp(now);
        OldRun old;
        static_cast<QuestOrderRun&>(old) = run;
        // the record's own rule, kept apart: the last wait's kind and start
        OrderWaitKind kind = OrderWaitKind::None;
        std::uint32_t since = 0;
        bool foundSince = false;
        for (int step = 0; step < 150; ++step)
        {
            now += roll(6) ? roll(8) * 1000 + roll(3) : roll(3) ? 0 : roll(90000);
            std::uint32_t const stamp = X::Stamp(now);
            auto const both = [&run, &old](auto const& change)
            {
                change(run);
                change(static_cast<QuestOrderRun&>(old));
            };
            std::uint32_t const act = roll(16);
            if (act == 0 && (!run.arrivedAt || !roll(20)))
                both([stamp](QuestOrderRun& r) { r.arrivedAt = stamp; });
            else if (act == 1 && run.arrivedAt && (!run.pointAt || !roll(10)))
                both([stamp](QuestOrderRun& r) { r.pointAt = stamp; });
            else if (act == 2)
            {
                run.lastFound = old.lastFound = stamp;
                foundSince = true;
            }
            else if (act == 3 || act == 4)
            {
                OrderWaitKind const next = act == 3 ? OrderWaitKind::Group : OrderWaitKind::StandBack;
                if (X::PaidWait(run))
                    ++lapsed;
                if (run.emptyAt == stamp)
                    ++ties;
                // a find in the wait's own tick is no end of it
                if (kind != next || (foundSince && run.lastFound != run.wait.at))
                    since = stamp;
                kind = next;
                foundSince = false;
                X::NoteWait(run, next, now);
                old.lastFound = stamp;
                ++waits;
            }
            else if (act == 5)
                both([stamp](QuestOrderRun& r) { r.lastLeft = stamp; });
            else if (act == 6 || act == 7)
            {
                if (run.arrivedAt)
                {
                    X::ReportEmpty(run, now);
                    Old::ReportEmpty(old, now);
                    std::uint32_t const respawn = roll(2) ? 5000 + roll(200000) : 0;
                    both([respawn](QuestOrderRun& r) { r.respawnMs = respawn; });
                    kind = OrderWaitKind::None;
                }
            }
            else if (act == 8 || act == 9)
            {
                float const minutes = roll(4) ? roll(50) / 10.0f : 0.0f;
                bool const began = X::BeginPaidWait(run, now, minutes);
                wrong += began != Old::BeginPaidWait(old, now, minutes);
                if (began)
                {
                    kind = OrderWaitKind::Respawn;
                    since = stamp;
                }
            }
            else if (act == 10)
            {
                std::uint32_t const place = roll(3) ? stamp : 0;
                both(
                    [place](QuestOrderRun& r)
                    {
                        r.placeAt = place;
                        r.waitSpot = place ? 1 : 0;
                    });
            }
            else if (act == 11)
            {
                bool const other = roll(2);
                wrong += X::StoodUp(run, now, other) != Old::StoodUp(old, now, other);
            }

            bool const still = roll(5) > 0;
            bool const holds = !roll(6);
            float const yards = static_cast<float>(roll(12));
            auto const ask = [&tally](std::size_t reader, auto const& a, auto const& b)
            {
                ++tally[reader].asked;
                tally[reader].differ += !(a == b);
            };
            ask(0, X::QuietSince(run), Old::QuietSince(old));
            ask(1, X::QuietMs(run, now), Old::QuietMs(old, now));
            ask(2, X::LeftInQuiet(run, now), Old::LeftInQuiet(old, now));
            ask(3, X::EmptyHolds(run), Old::EmptyHolds(old));
            ask(4, X::SeesEmpty(run, yards, now, holds), Old::SeesEmpty(old, yards, now, holds));
            ask(5, X::PaidWait(run), Old::PaidWait(old));
            ask(6, X::AwaitsRespawn(run), Old::AwaitsRespawn(old));
            ask(7, X::Working(run, now, holds), Old::Working(old, now, holds));
            bool const sits = X::SitsDown(run, still, now);
            ask(8, sits, Old::SitsDown(old, still, now));
            ask(9, X::MovesOn(run, now), Old::MovesOn(old, now));
            std::optional<QuestOrderEnd> const end = X::End(run, now, holds);
            ask(10, end, Old::End(old, now, holds));
            ask(11, true,
                run.wait.kind == kind && (kind == OrderWaitKind::None || run.wait.since == since) &&
                    run.wait.paidSince == old.paidSince && run.wait.paidMs == old.paidMs &&
                    run.wait.sitting == old.sitting && run.stoodAt == old.stoodAt);
            ++ends[end ? static_cast<std::size_t>(*end) & 15 : 15];
            if (sits)
            {
                std::uint32_t const length = roll(2) ? 20000 + roll(25000) : 0;
                X::SatDown(run, now, length);
                Old::SatDown(old, now, length);
            }
        }
    }
    for (std::size_t i = 0; i < std::size(names); ++i)
    {
        std::printf("%s: asked %llu, differ %llu\n", names[i], static_cast<unsigned long long>(tally[i].asked),
                    static_cast<unsigned long long>(tally[i].differ));
        wrong += tally[i].differ;
    }
    std::printf("ends by word:");
    for (std::uint64_t const count : ends)
        std::printf(" %llu", static_cast<unsigned long long>(count));
    std::printf("\nseed=%u orders=%d waits=%llu ended-paid=%llu ties=%llu\n%s: %llu wrong\n", seed, orders,
                static_cast<unsigned long long>(waits), static_cast<unsigned long long>(lapsed),
                static_cast<unsigned long long>(ties), wrong ? "FAILED" : "same answers",
                static_cast<unsigned long long>(wrong));
    return wrong ? 1 : 0;
}
