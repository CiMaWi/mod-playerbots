/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The crossing in hand (TravelLegs::StepCrossing, src/Ai/World/Rpg/VesselRules.h) against the three rules it is to
// replace: StepTransport, StepOffFirst and FollowStep.
//
// The invariant of the comparison: a random docking is driven by the rules in use; beside them runs the same owner
// asking StepCrossing (VesselCrossingOwners.h), which sees the same and is told the same (step issued, path refused,
// walk ended), and keeps its own record. On every turn the two say the same act with the same target or row, write the
// same event words with the same amounts, and hold the same state. A turn on which they do not is a difference: it is
// counted by its kind and ends that docking. Only the named kinds below (Kind) may occur.
//
// The dockings: ships with a window, looping cars with one, cars without; bots that come early, late or with little
// of the stand left; rows whose dock point, deck path or step fails, or whose step never reports; vessels that leave
// under a step; slow looks; a follower whose master sails without it, comes back or gets off elsewhere. Then the wrong
// rules (CrossMutant), one at a time: the comparison finds each.

#define CROSSING_MUTANTS

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "VesselCrossingOwners.h"

namespace
{
using namespace CrossingOwners;
using TravelCrossing::Row;
using TravelCrossing::Stop;
using TravelLegs::CrossMutant;
using TravelLegs::FollowAct;
using TravelLegs::TransportSight;
using Offset = TravelLifecycle::Point;

int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    ++(condition ? passed : failed);
    if (!condition)
        std::printf("FAIL: %s\n", name.c_str());
}

constexpr std::uint32_t ENTRY = 5000;
constexpr std::uint64_t VESSEL = 77;
constexpr std::uint32_t FROM = 0;  // the stops' indices
constexpr std::uint32_t TO = 1;
constexpr float APART = 400.0f;

// The kinds a difference may have; in each the rule in use reads the vessel wrongly
enum class Kind : std::uint8_t
{
    // A failed step's verdict. Follower: the stop its leader waits at counts as the vessel standing there. Get-off: the
    // vessel already stands at its next stop, and that stop's row is blamed (or no word is written, where it has none).
    // The new one says cut off, the row stays
    PosedStepCut,
    JudgedAtNextStop,
    // The stand test: a follower on its way to a leader's stop counts a car without a window as standing there from
    // before it came, and steps on at its first look. The new one waits for the second
    CarNotSeenYet,
    Unnamed
};
std::map<Kind, long> differences;
std::map<std::string, long> seenWords;
long turns = 0;
bool loud = false;

struct Random
{
    std::mt19937 engine;
    int Whole(int low, int high) { return std::uniform_int_distribution<int>(low, high)(engine); }
    float Real(float low, float high) { return low + (high - low) * static_cast<float>(Whole(0, 10000)) / 10000.0f; }
    bool Chance(int percent) { return Whole(1, 100) <= percent; }
};

enum class Fault : std::uint8_t
{
    None,
    PointRefused,  // the dock point has no path, or the deck path is refused
    PointShort,    // the walk to the dock point ends short of it
    StepFails,     // cancelled while the vessel stands
    StepSilent     // never an outcome
};

struct Vessel
{
    Stop stops[2];
    Fault board[2][TravelCrossing::MAX_ROWS]{};
    Fault leave[2][TravelCrossing::MAX_ROWS]{};
    std::uint32_t periodMs{0};
    std::uint32_t stands[2]{};
    std::uint32_t half{0};  // the second stand's start
    std::uint32_t phase{0};
    std::uint32_t shift{0};  // of the period's count against its first stand
    bool window{false};
    bool creeps{false};  // a car that shifts a little during its stand

    std::uint32_t Local(std::uint32_t now) const { return (now + phase) % periodMs; }
    std::uint32_t Progress(std::uint32_t now) const { return (Local(now) + shift) % periodMs; }

    // Its yards along the way from the first stop to the second
    float Along(std::uint32_t now) const
    {
        std::uint32_t const at = Local(now);
        auto const eased = [](std::uint32_t in, std::uint32_t length)
        {
            float const u = static_cast<float>(in) / static_cast<float>(length);
            return u * u * (3.0f - 2.0f * u) * APART;
        };
        if (at < stands[0])
            return creeps && at > stands[0] / 2 ? 0.19f : creeps ? -0.19f : 0.0f;
        if (at < half)
            return eased(at - stands[0], half - stands[0]);
        if (at < half + stands[1])
            return APART;
        return APART - eased(at - half - stands[1], periodMs - half - stands[1]);
    }

    Point At(std::uint32_t now) const
    {
        float const along = Along(now);
        std::uint32_t const map = along < APART / 2.0f ? stops[0].mapId : stops[1].mapId;
        return {map, stops[0].x + along, stops[0].y, stops[0].z};
    }

    TransportSight See(std::uint32_t now, std::uint32_t map) const
    {
        TransportSight sight;
        sight.scanned = true;
        sight.at = At(now);
        sight.found = sight.at.mapId == map;
        if (!sight.found)
            return sight;
        sight.guid = VESSEL;
        sight.o = stops[0].o;
        sight.mesh = true;
        sight.periodMs = periodMs;
        sight.progressMs = window ? Progress(now) : 0;
        return sight;
    }

    std::uint32_t Docked(std::uint32_t now) const
    {
        TransportSight const sight = See(now, At(now).mapId);
        return TravelLegs::PosedAt(sight, stops[0]) ? FROM : TravelLegs::PosedAt(sight, stops[1]) ? TO : NO_STOP;
    }
    Stop const* Record(std::uint32_t index) const { return index == NO_STOP ? nullptr : &stops[index]; }
};

Vessel MakeVessel(Random& random, bool maybeNoExit)
{
    Vessel vessel;
    int const kind = random.Whole(0, 2);  // ship, looping car, car without a window
    vessel.window = kind < 2;
    vessel.creeps = kind == 2 && random.Chance(15);
    for (std::uint32_t& stand : vessel.stands)
        stand = kind == 0 ? random.Whole(5000, 60000) : random.Whole(1300, 8000);
    std::uint32_t const legA = kind == 0 ? random.Whole(15000, 60000) : random.Whole(3000, 15000);
    std::uint32_t const legB = kind == 0 ? random.Whole(15000, 60000) : random.Whole(3000, 15000);
    vessel.half = vessel.stands[0] + legA;
    vessel.periodMs = vessel.half + vessel.stands[1] + legB;
    vessel.phase = random.Whole(0, vessel.periodMs - 1);
    vessel.shift = random.Whole(0, vessel.periodMs - 1);
    bool const apart = kind == 0 && random.Chance(60);
    int const faults = random.Chance(50) ? random.Whole(10, 60) : 0;
    for (std::uint32_t i = 0; i < 2; ++i)
    {
        Stop& stop = vessel.stops[i];
        stop.entry = ENTRY;
        stop.stop = i + 1;
        stop.mapId = i && apart ? 1 : 0;
        stop.x = 1000.0f + (i ? APART : 0.0f);
        stop.o = 0.5f;
        stop.hasWindow = vessel.window;
        std::uint32_t const arrive = i ? vessel.half : 0;
        stop.arriveMs = vessel.window ? (arrive + vessel.shift) % vessel.periodMs : 0;
        stop.departMs = vessel.window ? (arrive + vessel.stands[i] + vessel.shift) % vessel.periodMs : 0;
        stop.periodMs = vessel.window ? vessel.periodMs : 0;
        stop.boardCount = static_cast<std::uint8_t>(random.Whole(1, 3));
        stop.leaveCount = static_cast<std::uint8_t>(random.Whole(maybeNoExit ? 0 : 1, 3));
        for (std::uint8_t r = 0; r < TravelCrossing::MAX_ROWS; ++r)
        {
            auto const make = [&](float side)
            {
                Row row;
                row.seq = r;
                row.kind = random.Chance(30) ? TravelCrossing::Kind::Jump : TravelCrossing::Kind::Walk;
                row.gap = random.Real(1.0f, 4.0f);
                row.rise = random.Real(-1.0f, 1.0f);
                row.deck = {-10.0f, side + 4.0f * r, 1.0f};
                row.dock = {stop.x - 10.0f - row.gap, side + 4.0f * r, 1.0f - row.rise};
                return row;
            };
            stop.board[r] = make(3.0f);
            stop.leave[r] = make(-12.0f);
            auto const fault = [&](int first)
            { return random.Chance(faults) ? static_cast<Fault>(random.Whole(first, 4)) : Fault::None; };
            vessel.board[i][r] = fault(1);
            vessel.leave[i][r] = fault(1);
        }
    }
    return vessel;
}

// The bot and what it does, by the clock
struct Bot
{
    bool aboard{false};
    Point at;       // ashore
    Offset offset;  // aboard

    struct Step
    {
        std::uint32_t endMs{0};
        std::uint32_t stop{0};
        bool boards{false};
        Fault fault{Fault::None};
        bool silentCut{false};
        Row row;
    };
    std::optional<Step> step;

    struct Move
    {
        std::uint32_t startMs{0};
        std::uint32_t endMs{0};
        Point from;
        Point to;
        Offset deckFrom;
        Offset deckTo;
        std::uint32_t mark{0};
    };
    std::optional<Move> move;
    std::uint32_t marks{0};

    Point Where(Vessel const& vessel, std::uint32_t now) const
    {
        if (!aboard)
            return at;
        Point where = vessel.At(now);
        return {where.mapId, where.x + offset.X, where.y + offset.Y, where.z + offset.Z};
    }

    void Walk(std::uint32_t now)
    {
        if (!move)
            return;
        float const length = static_cast<float>(std::max<std::uint32_t>(move->endMs - move->startMs, 1));
        float const u = std::min(1.0f, static_cast<float>(now - move->startMs) / length);
        auto const mix = [u](float a, float b) { return u >= 1.0f ? b : a + (b - a) * u; };
        if (aboard)
            offset = {mix(move->deckFrom.X, move->deckTo.X), mix(move->deckFrom.Y, move->deckTo.Y),
                      mix(move->deckFrom.Z, move->deckTo.Z)};
        else
            at = {at.mapId, mix(move->from.x, move->to.x), mix(move->from.y, move->to.y),
                  mix(move->from.z, move->to.z)};
        if (u >= 1.0f)
            move.reset();
    }

    void GoTo(Point const& to, std::uint32_t now)
    {
        move = Move{
            now,    now + static_cast<std::uint32_t>(TravelRoute::Distance(at, to) / 7.0f * 1000.0f), at, to, {}, {},
            ++marks};
    }

    void GoOnDeck(Offset const& to, std::uint32_t now)
    {
        float const yards = std::sqrt(TravelLifecycle::DistanceSquared(offset, to));
        move = Move{now, now + static_cast<std::uint32_t>(yards / 7.0f * 1000.0f), {}, {}, offset, to, ++marks};
    }

    void Begin(Random& random, Vessel const& vessel, std::uint32_t stop, bool boards, Row const& row, std::uint32_t now)
    {
        float const start = boards ? TravelRoute::Distance(at, {at.mapId, row.dock.x, row.dock.y, row.dock.z})
                                   : TravelLegs::OffsetYards(offset, row.deck);
        TravelCrossing::Move const plan =
            TravelCrossing::MoveOf(row, boards ? Direction::Board : Direction::Leave, start);
        std::uint32_t lastMs = static_cast<std::uint32_t>(plan.seconds * 1000.0f) + random.Whole(0, 600);
        if (random.Chance(8))
            lastMs += random.Whole(1000, 3500);
        Fault const fault = (boards ? vessel.board : vessel.leave)[stop][row.seq];
        if (fault == Fault::StepFails)
            lastMs = random.Whole(50, 1200);
        step = Step{now + lastMs, stop, boards, fault, random.Chance(30), row};
        move.reset();
    }

    // The passenger check's verdict on the step, once
    std::optional<Outcome> Settle(Random& random, Vessel const& vessel, std::uint32_t now)
    {
        if (!step || step->fault == Fault::StepSilent)
            return std::nullopt;
        std::optional<Outcome> outcome;
        if (now >= step->endMs && vessel.Docked(step->endMs) == step->stop)
            outcome = step->fault == Fault::StepFails ? Outcome::Cancelled
                      : step->boards                  ? Outcome::Boarded
                                                      : Outcome::Exited;
        else if (vessel.Docked(now) != step->stop && !step->silentCut)
            outcome = step->boards && random.Chance(10) ? Outcome::Lost : Outcome::Cancelled;
        if (!outcome)
            return std::nullopt;
        Row const& row = step->row;
        if (outcome == Outcome::Boarded)
        {
            aboard = true;
            offset = {row.deck.x, row.deck.y, row.deck.z};
        }
        else if (outcome == Outcome::Exited)
        {
            aboard = false;
            at = {vessel.stops[step->stop].mapId, row.dock.x, row.dock.y, row.dock.z};
        }
        else if (step->boards && random.Chance(50))
            at.x += random.Real(-3.0f, 3.0f);  // it fell back beside the edge
        step.reset();
        return outcome;
    }
};

std::string Notes(std::vector<TransportNote> const& notes, std::size_t from)
{
    std::string words;
    for (std::size_t i = from; i < notes.size(); ++i)
        words += std::string(TravelLegs::TransportSource(notes[i].event)) + ":" + std::to_string(notes[i].entry) + ":" +
                 std::to_string(notes[i].amount) + " ";
    return words;
}

void Differ(Kind kind, unsigned seed, char const* who, std::uint32_t now, std::string const& old,
            std::string const& fresh)
{
    long& count = differences[kind];
    if (++count <= 6 && loud)
        std::printf("  kind %d, %s, seed %u, at %u: in use [%s], new [%s]\n", static_cast<int>(kind), who, seed, now,
                    old.c_str(), fresh.c_str());
}

void Count(std::string const& who, std::vector<TransportNote> const& notes)
{
    if (TravelLegs::crossMutant == CrossMutant::None)
        for (TransportNote const& note : notes)
            ++seenWords[who + " " + TravelLegs::TransportSource(note.event)];
}

// The rule in use says the row failed, the new one that the vessel left
bool CutNotFailed(std::string const& old, std::string const& fresh)
{
    return old.find("cross_failed") != std::string::npos && fresh.find("cross_cut") != std::string::npos;
}

Observation SeenBy(Random& random, Vessel const& vessel, Bot& bot, std::uint32_t now, std::uint32_t& scanMs,
                   std::uint32_t paceMs)
{
    Observation seen;
    seen.nowMs = now;
    seen.membershipAvailable = !random.Chance(1);
    bot.Walk(now);
    if (seen.membershipAvailable)
        seen.passengerOutcome = bot.Settle(random, vessel, now);
    seen.bot = bot.Where(vessel, now);
    if (bot.aboard)
    {
        seen.aboard = ENTRY;
        seen.aboardGuid = VESSEL;
        seen.offset = bot.offset;
    }
    if (seen.passengerOutcome || now - scanMs >= paceMs)
    {
        scanMs = now;
        seen.transport = vessel.See(now, seen.bot.mapId);
    }
    return seen;
}

std::uint32_t LateStart(Random& random, Vessel& vessel, std::uint32_t now)
{
    // A third of the bots come while the vessel stands with little of its stand left
    if (random.Chance(33))
        vessel.phase =
            (vessel.stands[0] - random.Whole(0, 4000) + 4 * vessel.periodMs - now % vessel.periodMs) % vessel.periodMs;
    return now;
}

void RunTrip(unsigned seed)
{
    Random random{std::mt19937(seed)};
    Vessel vessel = MakeVessel(random, false);
    std::uint32_t now = LateStart(random, vessel, random.Whole(2000, 900000));
    Trip old;
    TravelRoute::Leg leg;
    leg.type = TravelRoute::LegType::Transport;
    leg.object = ENTRY;
    leg.periodMs = vessel.periodMs;
    leg.from = {vessel.stops[0].mapId, vessel.stops[0].x - 15.0f, 0.0f, 0.0f};
    leg.to = {vessel.stops[1].mapId, vessel.stops[1].x - 15.0f, 0.0f, 0.0f};
    old.legs = {leg};
    old.legStartMs = old.waitSinceMs = old.stateMs = now;
    old.record = {};
    TripOwner fresh;
    fresh.trip = old;
    fresh.from = FROM;
    fresh.to = TO;
    Bot bot;
    Row const& first = vessel.stops[0].board[0];
    bot.at = {vessel.stops[0].mapId, first.dock.x - random.Real(0.0f, 40.0f), first.dock.y, first.dock.z};
    std::uint32_t scanMs = 0;
    std::uint32_t const paceMs = random.Chance(70) ? TravelLegs::TRANSPORT_SCAN_MS : TravelLegs::TRANSPORT_SLOW_SCAN_MS;
    int const tick = random.Whole(40, 300);
    std::uint32_t shortMs = 0;
    std::size_t noted = 0;
    for (;;)
    {
        now += random.Chance(2) ? random.Whole(500, 3000) : random.Whole(tick / 2, tick * 3 / 2);
        ++turns;
        Observation seen = SeenBy(random, vessel, bot, now, scanMs, paceMs);
        seen.boardAt = &vessel.stops[0];
        seen.leaveAt = &vessel.stops[1];
        seen.followersAtDock = !random.Chance(5);
        // A step fight now and then
        if (old.passengerGuid && random.Chance(1))
            old.record.combatMs = fresh.trip.record.combatMs += random.Whole(500, 5000);
        Decision const was = StepTransport(old, seen);
        Decision const is = fresh.Step(seen);
        if (bot.step && !old.crossMs)
            bot.step.reset();
        // The glue: one act, told to both
        bool const free = !bot.step && random.Chance(90);
        auto const refuse = [&]
        {
            RowRefused(old, seen);
            fresh.Refused(seen);
        };
        bool const same = was.act == is.act && was.reason == is.reason && was.target.mapId == is.target.mapId &&
                          TravelRoute::Distance(was.target, is.target) < 0.01f;
        if (same)
        {
            TravelLegs::RowRef const ref = RowNow(old, seen);
            Row const* const row = ref.Get();
            std::uint32_t const stop = ref.stop == seen.boardAt ? FROM : TO;
            switch (was.act)
            {
                case Act::Walk:
                {
                    if (bot.move || !row)
                        break;
                    Fault const fault = vessel.board[0][row->seq];
                    Point const dock{ref.stop->mapId, row->dock.x, row->dock.y, row->dock.z};
                    if (fault != Fault::PointRefused && fault != Fault::PointShort)
                    {
                        bot.GoTo(dock, now);
                        break;
                    }
                    if (!shortMs)
                        shortMs = now;
                    if (now - shortMs > 3000)
                    {
                        shortMs = 0;
                        refuse();
                    }
                    break;
                }
                case Act::Board:
                case Act::Disembark:
                    if (free && row && !old.crossMs && !bot.move && vessel.Docked(now) == stop)
                    {
                        bot.Begin(random, vessel, stop, was.act == Act::Board, *row, now);
                        CrossIssued(old, seen);
                        fresh.Begun(seen);
                    }
                    break;
                case Act::Deck:
                    if (!free || !row || bot.move)
                        break;
                    if (vessel.leave[stop][row->seq] == Fault::PointRefused)
                        refuse();
                    else
                        bot.GoOnDeck({row->deck.x, row->deck.y, row->deck.z}, now);
                    break;
                case Act::Stand:
                    if (free)
                    {
                        bool const taken = random.Chance(70);
                        if (taken)
                            bot.GoOnDeck({random.Real(-12.0f, 0.0f), random.Real(-6.0f, 6.0f), 1.0f}, now);
                        NotePlace(old, taken);
                        NotePlace(fresh.trip, taken);
                    }
                    break;
                default:
                    break;
            }
        }
        std::string const oldWords = Notes(old.transportNotes, noted);
        std::string const newWords = Notes(fresh.trip.transportNotes, noted);
        bool const held = old.boarding == fresh.trip.boarding && old.passengerGuid == fresh.trip.passengerGuid &&
                          old.placed == fresh.trip.placed && old.aheadRefused == fresh.trip.aheadRefused &&
                          old.departed == fresh.trip.departed && old.carHeld == fresh.trip.carHeld &&
                          (old.crossMs != 0) == (fresh.crossing.begunMs != 0) && old.cancelled == fresh.crossing.ended;
        if (!same || !held || oldWords != newWords)
        {
            Differ(Kind::Unnamed, seed, "trip", now,
                   std::string(TravelLegs::ActWord(was.act)) + " " + std::to_string(static_cast<int>(old.boarding)) +
                       " " + oldWords,
                   std::string(TravelLegs::ActWord(is.act)) + " " +
                       std::to_string(static_cast<int>(fresh.trip.boarding)) + " " + newWords);
            break;
        }
        noted = old.transportNotes.size();
        if (was.act == Act::Done || was.act == Act::Fail)
            break;
    }
    Count("trip", old.transportNotes);
}

void RunGetOff(unsigned seed)
{
    Random random{std::mt19937(seed)};
    Vessel const vessel = MakeVessel(random, random.Chance(30));
    std::uint32_t now = random.Whole(2000, 900000);
    Trip old;
    // Twice a period on some vessels, so that one stop comes round again
    BeginOffFirst(old, ENTRY, VESSEL, vessel.periodMs * random.Whole(1, 3), now);
    GetOffOwner fresh;
    fresh.trip = old;
    Bot bot;
    bot.aboard = true;
    bot.offset = {random.Real(-10.0f, 0.0f), random.Real(-12.0f, 3.0f), 1.0f};
    std::uint32_t scanMs = 0;
    int const tick = random.Whole(40, 400);
    std::size_t noted = 0;
    for (;;)
    {
        now += random.Chance(2) ? random.Whole(500, 3000) : random.Whole(tick / 2, tick * 3 / 2);
        ++turns;
        Observation seen = SeenBy(random, vessel, bot, now, scanMs, TravelLegs::TRANSPORT_SCAN_MS);
        std::uint32_t const docked = bot.aboard ? vessel.Docked(now) : NO_STOP;
        seen.leaveAt = vessel.Record(docked);
        bool const elsewhere =
            (old.crossMs || old.cancelled) && seen.leaveAt && seen.leaveAt->stop != old.offFirst.stop;
        OffStep const was = StepOffFirst(old, seen);
        OffStep const is = fresh.Step(seen, docked);
        if (bot.step && !old.crossMs)
            bot.step.reset();
        bool const free = !bot.step && random.Chance(90);
        if (was == is && free && !bot.move && (was == OffStep::Deck || was == OffStep::Disembark))
        {
            Row const* const row = RowNow(old, seen).Get();
            if (row && was == OffStep::Disembark && !old.crossMs)
            {
                bot.Begin(random, vessel, docked, false, *row, now);
                CrossIssued(old, seen);
                fresh.Begun(seen);
            }
            else if (row && was == OffStep::Deck && vessel.leave[docked][row->seq] == Fault::PointRefused)
            {
                RowRefused(old, seen);
                fresh.Refused(seen);
            }
            else if (row && was == OffStep::Deck)
                bot.GoOnDeck({row->deck.x, row->deck.y, row->deck.z}, now);
        }
        std::string const oldWords = Notes(old.transportNotes, noted);
        std::string const newWords = Notes(fresh.trip.transportNotes, noted);
        TravelLegs::OffFirst const& a = old.offFirst;
        TravelLegs::OffFirst const& b = fresh.trip.offFirst;
        bool const held = a.boxed == b.boxed && a.crossed == b.crossed && a.sinceMs == b.sinceMs &&
                          a.gaveUp == b.gaveUp && (old.crossMs != 0) == (fresh.crossing.begunMs != 0) &&
                          old.cancelled == fresh.crossing.ended;
        if (was != is || !held || oldWords != newWords)
        {
            Differ(
                elsewhere && newWords.find("cross_cut") != std::string::npos ? Kind::JudgedAtNextStop : Kind::Unnamed,
                seed, "get-off", now, std::to_string(static_cast<int>(was)) + " " + oldWords,
                std::to_string(static_cast<int>(is)) + " " + newWords);
            break;
        }
        noted = old.transportNotes.size();
        if (was == OffStep::Off || was == OffStep::Lost || was == OffStep::GiveUp)
            break;
    }
    Count("get-off", old.transportNotes);
}

// The leader: a bot on a transport leg from the first stop to the second, or a player
struct Master
{
    bool isBot{true};
    bool aboard{false};
    std::uint32_t side{FROM};  // ashore: at which stop
    bool crossing{false};      // a bot about to step aboard (Boarding::Board)
    std::uint32_t actMs{0};    // its next act
    std::uint32_t boards{0};

    void Turn(Random& random, Vessel const& vessel, std::uint32_t now)
    {
        std::uint32_t const docked = vessel.Docked(now);
        if (docked == NO_STOP)
        {
            crossing = false;
            actMs = 0;
            if (!aboard && random.Chance(1) && random.Chance(10))
                side = side == FROM && vessel.stops[0].mapId == vessel.stops[1].mapId ? TO : FROM;  // by its own way
            return;
        }
        if (!actMs)
            actMs = now + random.Whole(200, 5000);
        if (now < actMs)
            return;
        actMs = now + random.Whole(500, 6000);
        if (aboard)
        {
            if (random.Chance(docked == TO ? 80 : 15))
            {
                aboard = false;
                side = docked;
            }
        }
        else if (docked == side && (crossing || !isBot))
        {
            aboard = random.Chance(85);
            crossing = false;
            boards += aboard;
        }
        else if (docked == side && (side == FROM || random.Chance(20)))
        {
            crossing = true;
            actMs = now + random.Whole(100, 1500);
        }
    }

    Point At(Vessel const& vessel, std::uint32_t now) const
    {
        if (aboard)
            return vessel.At(now);
        TravelCrossing::Spot const& dock = side == FROM ? vessel.stops[0].board[0].dock : vessel.stops[1].leave[0].dock;
        return {vessel.stops[side].mapId, dock.x, dock.y + 1.0f, dock.z};
    }
};

// What FollowVessel reads (NewRpgFollow.cpp)
FollowOwner::View Look(Vessel const& vessel, Bot const& bot, Master const& master,
                       TravelLegs::FollowCrossing::OwedRide const& owed, std::uint32_t now)
{
    FollowOwner::View view;
    view.nowMs = now;
    view.bot = bot.Where(vessel, now);
    view.offset = bot.offset;
    std::uint32_t const docked = vessel.Docked(now);
    std::uint32_t const progress = vessel.window ? vessel.Progress(now) : 0;
    if (bot.aboard && master.aboard)
    {
        view.vessel = VESSEL;
        view.entry = ENTRY;
        view.aboard = view.masterAboard = true;
        view.ahead = master.isBot ? &vessel.stops[TO] : nullptr;
        view.progressMs = progress;
        return view;
    }
    Point const leader = master.At(vessel, now);
    bool const here = vessel.At(now).mapId == view.bot.mapId;
    bool const vesselSeen = here && (owed.vessel || master.aboard || bot.aboard);
    if (owed.vessel)
    {
        view.owedStop = vessel.Record(owed.from);
        view.owedLeave = vessel.Record(owed.to);
        view.masterBack = !master.aboard && view.owedStop && master.side == owed.from;
    }
    if (!vesselSeen)
    {
        if (owed.vessel || bot.aboard || master.aboard || master.side != FROM)
            return view;
        if (!TravelLegs::NearStop(vessel.stops[FROM], view.bot))
            return view;
        view.stop = &vessel.stops[FROM];
        view.stopIndex = FROM;
        view.posed = true;
        if (!master.isBot || docked != FROM)
            return view;
        view.posed = !master.crossing;
        view.vessel = VESSEL;
        view.entry = ENTRY;
        view.progressMs = progress;
        view.periodMs = vessel.periodMs;
        return view;
    }
    view.vessel = VESSEL;
    view.entry = ENTRY;
    view.aboard = bot.aboard;
    view.masterAboard = master.aboard;
    if (view.aboard)
        view.direction = Direction::Leave;
    view.progressMs = progress;
    view.periodMs = vessel.periodMs;
    view.stop = vessel.Record(docked);
    view.stopIndex = docked;
    if (owed.vessel && owed.to == NO_STOP && !master.aboard && view.stop && docked != owed.from &&
        TravelLegs::NearStopRows(*view.stop, leader, Direction::Leave, TravelLegs::PLAYER_STOP_YARDS))
        view.masterOffAt = docked;
    if (master.aboard && master.isBot)
    {
        view.masterFrom = FROM;
        view.masterTo = TO;
    }
    view.hold = view.aboard && !master.aboard && view.stop && !owed.vessel && master.isBot && master.crossing &&
                docked == master.side && docked == FROM;
    return view;
}

void RunFollower(unsigned seed)
{
    Random random{std::mt19937(seed)};
    Vessel vessel = MakeVessel(random, false);
    std::uint32_t now = LateStart(random, vessel, random.Whole(2000, 900000));
    Master master;
    master.isBot = random.Chance(50);
    Bot bot;
    Row const& first = vessel.stops[0].board[0];
    bot.at = {vessel.stops[0].mapId, first.dock.x - random.Real(0.0f, 50.0f), first.dock.y, first.dock.z};
    if (random.Chance(25))
    {
        bot.aboard = master.aboard = true;
        bot.offset = {random.Real(-10.0f, 0.0f), random.Real(-12.0f, 3.0f), 1.0f};
    }
    TravelLegs::FollowCrossing old;
    FollowOwner fresh;
    std::vector<TransportNote> oldNotes;
    std::vector<TransportNote> newNotes;
    std::size_t noted = 0;
    int const tick = random.Whole(40, 500);
    // Some long enough for an owed ride's clock to run out, twice
    std::uint32_t const untilMs =
        now + 30000 + (random.Chance(20) ? 14 * vessel.periodMs + 120000 : 5 * vessel.periodMs);
    bool same = true;
    while (now < untilMs && same)
    {
        now += random.Chance(2) ? random.Whole(500, 3000) : random.Whole(tick / 2, tick * 3 / 2);
        ++turns;
        bot.Walk(now);
        master.Turn(random, vessel, now);
        // Another map than its master's: the step has no work, the passenger check goes on
        if (master.At(vessel, now).mapId != bot.Where(vessel, now).mapId)
            continue;
        std::optional<Outcome> outcome = bot.Settle(random, vessel, now);
        for (int pass = 0; pass < 8 && same; ++pass)
        {
            FollowOwner::View view = Look(vessel, bot, master, old.owed, now);
            view.outcome = outcome;
            outcome.reset();
            std::uint32_t const workedAt = old.stop;
            bool const judged = old.crossMs != 0;
            FollowOwner::Answer const was = FollowStep(old, view, oldNotes);
            FollowOwner::Answer const is = fresh.Step(view, TO, newNotes);
            if (bot.step && !old.crossMs)
                bot.step.reset();
            same = was.act == is.act && was.row == is.row &&
                   (was.act != FollowAct::Cross || std::fabs(was.move.seconds - is.move.seconds) < 0.001f);
            bool again = false;
            if (same && was.act == FollowAct::Walk)
            {
                Stop const& stop = *(view.stop ? view.stop : view.owedStop);
                std::uint32_t const index = view.stop ? view.stopIndex : old.owed.from;
                Point const dock{stop.mapId, was.row->dock.x, was.row->dock.y, was.row->dock.z};
                float const yards = TravelRoute::Distance(bot.at, dock);
                bool const ours = old.walkMark && old.walkMark == bot.marks;
                Fault const fault = vessel.board[index][was.row->seq];
                if (!bot.move && !bot.step && !bot.aboard)
                {
                    if (ours)
                    {
                        bool const more = FollowWalkEnded(old, stop, yards, false, oldNotes);
                        same = more == CrossWalkEnded(fresh.crossing, stop, yards, newNotes);
                        again = !more;
                    }
                    if (same && !again && fault == Fault::PointRefused)
                    {
                        FollowWalkEnded(old, stop, yards, true, oldNotes);
                        CrossRowRefused(fresh.crossing, stop, newNotes);
                        again = true;
                    }
                    else if (same && !again)
                    {
                        Point to = dock;
                        if (fault == Fault::PointShort)
                        {
                            float const share = yards > 6.0f ? 1.0f - 4.0f / yards : 0.0f;
                            to = {bot.at.mapId, bot.at.x + (dock.x - bot.at.x) * share,
                                  bot.at.y + (dock.y - bot.at.y) * share, bot.at.z + (dock.z - bot.at.z) * share};
                        }
                        bot.GoTo(to, now);
                        FollowWalkIssued(old, yards, bot.marks);
                        CrossWalkBegun(fresh.crossing, yards, bot.marks);
                    }
                }
            }
            else if (same && was.act == FollowAct::Deck && !bot.step && !bot.move && random.Chance(90))
            {
                std::uint32_t const index = view.stop ? view.stopIndex : TO;
                if (vessel.leave[index][was.row->seq] != Fault::PointRefused)
                    bot.GoOnDeck({was.row->deck.x, was.row->deck.y, was.row->deck.z}, now);
                else if (view.stop)
                {
                    FollowRowRefused(old, *view.stop, view.direction, oldNotes);
                    CrossRowRefused(fresh.crossing, *view.stop, newNotes);
                }
                else
                {
                    FollowAheadRefused(old);
                    fresh.aheadRefused = true;
                }
            }
            else if (same && was.act == FollowAct::Cross && !bot.step && !bot.move && random.Chance(90))
            {
                bot.Begin(random, vessel, view.stopIndex, view.direction == Direction::Board, *was.row, now);
                FollowCrossIssued(old, *view.stop, view.direction, now, oldNotes);
                CrossBegun(fresh.crossing, *view.stop, now, newNotes);
            }
            std::string const oldWords = Notes(oldNotes, noted);
            std::string const newWords = Notes(newNotes, noted);
            TravelLegs::FollowCrossing::OwedRide const& a = old.owed;
            TravelLegs::FollowCrossing::OwedRide const& b = fresh.owed;
            bool const held = a.vessel == b.vessel && a.from == b.from && a.to == b.to && a.sinceMs == b.sinceMs &&
                              a.boundMs == b.boundMs && a.aboard == b.aboard &&
                              old.aheadRefused == fresh.aheadRefused &&
                              (old.crossMs != 0) == (fresh.crossing.begunMs != 0);
            if (!same || !held || oldWords != newWords)
            {
                same = false;
                bool const posedCut = judged && view.posed && !view.vessel && workedAt == view.stopIndex &&
                                      CutNotFailed(oldWords, newWords);
                bool const unseen = !vessel.window && was.act == FollowAct::Cross && is.act == FollowAct::Wait &&
                                    now - fresh.crossing.standsMs < TravelLegs::TRANSPORT_SCAN_MS &&
                                    old.posedMs < fresh.crossing.standsMs;
                Differ(posedCut ? Kind::PosedStepCut
                       : unseen ? Kind::CarNotSeenYet
                                : Kind::Unnamed,
                       seed, "follower", now, std::to_string(static_cast<int>(was.act)) + " " + oldWords,
                       std::to_string(static_cast<int>(is.act)) + " " + newWords);
            }
            noted = oldNotes.size();
            if (TravelLegs::crossMutant == CrossMutant::None && old.owed.vessel && !a.aboard)
                ++seenWords["follower turns owing a ride"];
            if (!again)
                break;
        }
    }
    Count("follower", oldNotes);
}

long Compare(unsigned first, unsigned count)
{
    differences.clear();
    for (unsigned seed = first; seed < first + count; ++seed)
    {
        RunTrip(seed);
        RunGetOff(seed);
        RunFollower(seed);
    }
    return differences[Kind::Unnamed];
}

// The answers one by one
void Direct()
{
    Random random{std::mt19937(7)};
    Vessel vessel = MakeVessel(random, false);
    Stop stop = vessel.stops[0];
    stop.hasWindow = true;
    stop.periodMs = 100000;
    stop.arriveMs = 90000;
    stop.departMs = 10000;  // over the period's end
    stop.boardCount = stop.leaveCount = 2;
    std::vector<TransportNote> notes;
    Crossing crossing;
    CrossView view;
    view.stop = &stop;
    view.stopIndex = 4;
    view.nowMs = view.lookMs = 1000;
    view.looked = view.found = true;
    view.at = 4;
    view.progressMs = 95000;
    auto const dockAt = [&stop](std::uint8_t row, float off)
    { return Point{stop.mapId, stop.board[row].dock.x - off, stop.board[row].dock.y, stop.board[row].dock.z}; };
    auto const step = [&] { return StepCrossing(crossing, view, notes); };
    view.bot = dockAt(0, 5.0f);
    Check(step().word == CrossWord::Walk, "off the dock point: walk");
    view.bot = dockAt(0, 0.0f);
    CrossAnswer answer = step();
    Check(answer.word == CrossWord::Cross && answer.stands && answer.row == &stop.board[0],
          "on it, in the window: cross");
    view.nowMs = 15900;
    Check(step().word == CrossWord::Wait, "a look 14.9 s old with 15 s left then: too late");
    view.nowMs = 1000;
    view.at = NO_STOP;
    Check(step().word == CrossWord::Wait && !step().stands, "the vessel elsewhere: wait");
    view.at = 4;
    CrossBegun(crossing, stop, 1000, notes);
    Check(notes.back().event == TransportEvent::Cross && step().word == CrossWord::UnderWay, "begun: under way");
    view.stop = nullptr;
    view.nowMs = view.lookMs = 1300;
    Check(step().word == CrossWord::UnderWay, "a step is seen to its end when its owner asks no edge");
    view.stop = &stop;
    view.stopIndex = 5;
    Check(step().word == CrossWord::UnderWay && crossing.stop == 4, "nor does another edge take it over");
    view.stopIndex = 4;
    view.outcome = Outcome::Cancelled;
    view.looked = false;
    Check(step().word == CrossWord::Wait && crossing.ended, "failed: an older look does not judge it");
    view.outcome.reset();
    view.looked = true;
    answer = step();
    Check(notes.back().event == TransportEvent::CrossFailed && crossing.row == 1 && answer.word == CrossWord::Walk &&
              answer.row == &stop.board[1],
          "the vessel stands: the row is spent, to the next one");
    view.bot = dockAt(1, 0.0f);
    CrossBegun(crossing, stop, 2000, notes);
    view.nowMs = view.lookMs = 7000;
    view.at = NO_STOP;
    Check(step().word == CrossWord::CutOff && notes.back().event == TransportEvent::CrossCut && crossing.row == 1,
          "no outcome after 5 s and the vessel gone: cut off, the row stays");
    CrossWalkBegun(crossing, 10.0f, 3);
    Check(CrossWalkEnded(crossing, stop, 8.0f, notes) && !crossing.walkLaunch, "a walk that came nearer: again");
    CrossWalkBegun(crossing, 8.0f, 4);
    Check(!CrossWalkEnded(crossing, stop, 7.5f, notes) && step().word == CrossWord::NoRow, "no nearer: no row left");
    Check(!CrossRowRefused(crossing, stop, notes), "nothing more to spend");
    view.direction = Direction::Leave;
    view.offset = {0.0f, 0.0f, 1.0f};
    view.progressMs = 84000;
    Check(step().word == CrossWord::Wait && crossing.row == 0, "aboard, 6 s before the docking: wait; every row anew");
    view.leadMs = TravelLegs::DECK_LEAD_MS;
    Check(step().word == CrossWord::Wait, "also with the lead of 5 s");
    view.progressMs = 85500;
    Check(step().word == CrossWord::Deck && !step().stands, "4.5 s before: to the deck point");
    view.at = 4;
    view.progressMs = 95000;
    view.offset = {stop.leave[0].deck.x, stop.leave[0].deck.y, stop.leave[0].deck.z};
    CrossBegun(crossing, stop, 7000, notes);
    view.outcome = Outcome::Exited;
    Check(step().word == CrossWord::Across && notes.back().event == TransportEvent::Crossed && crossing.stop == NO_STOP,
          "ashore: across, nothing in hand");
    view.outcome.reset();

    // A car without a window
    stop.hasWindow = false;
    stop.periodMs = 0;
    view.nowMs = view.lookMs = 10000;
    Check(step().word == CrossWord::Wait, "a car seen once: wait");
    view.nowMs = view.lookMs = 10249;
    Check(step().word == CrossWord::Wait, "again within a scan's time: wait");
    view.nowMs = view.lookMs = 10250;
    Check(step().word == CrossWord::Cross, "after it: cross");
    view.moved = true;
    view.nowMs = view.lookMs = 10600;
    Check(step().word == CrossWord::Wait, "it moved: anew");
    crossing = {};
    view.stop = nullptr;
    Check(step().word == CrossWord::None, "no edge, no step: nothing");
}

constexpr char const* MUTANTS[] = {"no slack for the step",
                                   "the stop's pose is enough",
                                   "a car stands at the first look",
                                   "a creeping car stands",
                                   "the look's age ignored",
                                   "an older look judges a failed step",
                                   "a cut spends the row",
                                   "a cut gives every row back",
                                   "a step may last for ever",
                                   "a spent row is taken again",
                                   "spent rows follow to the next stop",
                                   "to the deck point at any time",
                                   "to the deck point only at the stop",
                                   "the dock point reached from 2 yards",
                                   "a walk that ends no nearer is walked again"};
static_assert(std::size(MUTANTS) + 1 == static_cast<std::size_t>(CrossMutant::Count), "a name for each wrong rule");
}  // namespace

int main(int argc, char** argv)
{
    unsigned const count = argc > 1 ? static_cast<unsigned>(std::stoul(argv[1])) : 4000;
    Direct();
    loud = true;
    long const unnamed = Compare(1, count);
    loud = false;
    std::printf("%u dockings of each owner, %ld turns\n", count, turns);
    for (auto const& [word, times] : seenWords)
        std::printf("  %-32s %ld\n", word.c_str(), times);
    std::printf(
        "differences: a follower's cut step taken for a failed row %ld, a get-off's %ld, a car taken for "
        "standing at a follower's first look %ld, unnamed %ld\n",
        differences[Kind::PosedStepCut], differences[Kind::JudgedAtNextStop], differences[Kind::CarNotSeenYet],
        unnamed);
    Check(unnamed == 0, "no difference without a name");
    for (char const* const word :
         {"trip crossed", "trip cross_failed", "trip cross_cut", "trip missed", "trip stuck_aboard", "trip no_exit",
          "trip back", "trip let_go", "get-off crossed", "get-off cross_failed", "get-off cross_cut",
          "get-off stuck_aboard", "follower crossed", "follower cross_failed", "follower cross_cut",
          "follower follow_timeout", "follower turns owing a ride"})
        Check(seenWords[word] >= 20, std::string("the dockings hold enough of: ") + word);

    int missed = 0;
    for (std::size_t m = 0; m < std::size(MUTANTS); ++m)
    {
        TravelLegs::crossMutant = static_cast<CrossMutant>(m + 1);
        long const found = Compare(1, count / 4);
        std::printf("mutant \"%s\": %ld\n", MUTANTS[m], found);
        missed += found == 0;
    }
    TravelLegs::crossMutant = CrossMutant::None;
    std::printf("mutants missed: %d\n", missed);
    Check(missed == 0, "every wrong rule is found");
    std::printf("vessel-crossing: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
