/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AwarenessRedirect.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Awareness.h"
#include "Chat.h"
#include "Creature.h"
#include "EventLog.h"
#include "Log.h"
#include "Map.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RedirectRules.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "WorldPacket.h"

namespace
{
using RedirectRules::Point;

constexpr uint32 DEADLINE_MS = 60 * IN_MILLISECONDS;   // a run's end from its take
constexpr uint32 KEEP_MS = 20 * IN_MILLISECONDS;       // `end keep` without `for`
constexpr uint32 HALT_WATCH_MS = 1 * IN_MILLISECONDS;  // `end halt`: how long the stopped bot is watched
constexpr uint32 POST_TTL_MS = 60 * IN_MILLISECONDS;   // a run left by a bot that logged out is dropped after it
constexpr uint32 MAX_INTERVAL_MS = 5 * IN_MILLISECONDS;
constexpr float MAX_YARDS = 200.0f;
constexpr float MIN_LEG_YD = 5.0f, MAX_LEG_YD = 100.0f;
constexpr float MIN_RADIUS_YD = 3.0f, MAX_RADIUS_YD = 50.0f;
constexpr float MAX_LAPS = 10.0f;
constexpr float MAX_LEAD_YD = 50.0f;
constexpr size_t MAX_PLACES = 32;
constexpr float HALT_SLIDE_YD = 0.5f;  // a stopped bot may be this far on: the update the stop came in
constexpr float NO_GROUND = -100000.0f;
constexpr uint8 MONSTER_MOVE_STOP = 1;  // MonsterMoveType of a stop (MovementPacketBuilder.cpp)
// SMSG_MONSTER_MOVE after the packed guid: a flag byte, the start (3 floats), the spline id, then the move's type
constexpr size_t MONSTER_MOVE_TYPE_AFTER_GUID = 1 + 3 * sizeof(float) + sizeof(uint32);

enum class Shape : uint8
{
    Line = 1,
    Zigzag,
    Circle,
    Places,
};

enum class End : uint8
{
    Stand,
    Keep,
    Halt,
};

// How an order goes out: the retreat's walk, or the steering layer's launch, straight or with its turn as a curve
enum class Launch : uint8
{
    Walk,
    Straight,
    Curve,
};

enum Outcome : uint32
{
    OUTCOME_DONE = 0,
    OUTCOME_DIED = 1,
    OUTCOME_GONE = 2,
    OUTCOME_DEADLINE = 3,
    OUTCOME_NO_CREATURE = 4,
    OUTCOME_OFF = 5,
};

// A run (AwarenessRedirect.h). The world thread posts it, the bot's map thread takes it, follows it and ends it. The
// map thread works on a copy and writes it back only while the entry is still the post it read (a new post replaces
// it); the packet counts are the entry's, kept at the write-back. No engine call is made while the lock is held
struct Run
{
    uint32 post = 0;
    uint32 postedMs = 0;
    std::string text;
    Shape shape = Shape::Line;
    End end = End::Stand;
    Launch launch = Launch::Walk;
    uint32 interval = 0;
    float lead = RedirectRules::LEAD_YD;
    uint32 forMs = 0;
    float angle = 0.0f, yards = 0.0f, leg = RedirectRules::ZIGZAG_LEG_YD;  // line, zigzag
    std::vector<Point> places;
    uint32 spawnId = 0;
    float radius = 0.0f, laps = 1.0f;  // circle

    bool started = false, finalOrdered = false;
    uint32 startMs = 0, lastUpdateMs = 0, mapId = 0;
    float speed = 0.0f;
    RedirectRules::Course course;
    float along = 0.0f;  // the bot's place on the course
    ObjectGuid creature;
    float aroundAngle = 0.0f, turned = 0.0f;  // circle: the bot's angle around the creature, the angle walked
    Point last, travel;
    float walked = 0.0f;
    RedirectRules::Readings readings;
    uint32 curves = 0;  // the orders that went out as a spline of more than two points
    bool halted = false;
    uint32 haltMs = 0;
    Point haltAt;
    float slid = 0.0f;  // the farthest the halted bot was from there

    uint32 packets = 0, stopPackets = 0;  // the entry's, counted by CountPacket
};

std::mutex runsLock;
std::unordered_map<ObjectGuid, Run> runs;  // guarded by runsLock
uint32 lastPost = 0;                       // guarded by runsLock
std::atomic<uint32> runCount{0};           // runs' size

float Degrees(float radians) { return radians * 180.0f / RedirectRules::PI; }

int64 Tenths(float yards) { return static_cast<int64>(std::lround(yards * 10.0f)); }

void Mark(Player* bot, char const* word, uint32 id, int64 amount)
{
    EventLog::Emit(bot, EventLog::EventType::Mark, word, id, amount);
}

// The spawn's creatures as a copy taken under the map's list lock (map-chunks MC12e), not the raw spawn-id store
Creature* FindCreature(Player* bot, uint32 spawnId)
{
    std::vector<Creature*> creatures;
    bot->GetMap()->GetCreaturesBySpawnId(spawnId, creatures);
    for (Creature* creature : creatures)
        if (creature && creature->IsInWorld() && creature->IsAlive())
            return creature;
    return nullptr;
}

// The ground at a point, searched down from ever higher above the bot (AwarenessWalk's search)
std::optional<float> Ground(Player* bot, Point point)
{
    for (float const up : {2.0f, 12.0f, 30.0f})
    {
        float const ground = bot->GetMapWaterOrGroundLevel(point.x, point.y, bot->GetPositionZ() + up);
        if (ground > NO_GROUND)
            return ground;
    }
    return std::nullopt;
}

void Start(Player* bot, Run& run, Point position, Point centre, uint32 now)
{
    run.started = true;
    run.startMs = now;
    run.lastUpdateMs = now;
    run.mapId = bot->GetMapId();
    run.speed = bot->GetSpeed(MOVE_RUN);
    run.readings.speed = run.speed;
    run.last = position;
    switch (run.shape)
    {
        case Shape::Line:
            run.course = RedirectRules::Line(position, run.angle, run.yards);
            break;
        case Shape::Zigzag:
            run.course = RedirectRules::Zigzag(position, run.angle, run.yards, run.leg);
            break;
        case Shape::Places:
        {
            std::vector<Point> points{position};
            points.insert(points.end(), run.places.begin(), run.places.end());
            run.course = RedirectRules::MakeCourse(std::move(points));
            break;
        }
        case Shape::Circle:
        {
            Point const from = position - centre;
            run.aroundAngle = std::atan2(from.y, from.x);
            break;
        }
    }
    LOG_INFO("playerbots",
             "[AW] {} redirect start: {} every {} ms, speed {:.1f} yd/s{}, lead {:.1f} yd, from ({:.1f}, {:.1f}, "
             "{:.1f}), course {:.1f} yd",
             bot->GetName(), run.text, run.interval, run.speed, bot->IsMounted() ? " mounted" : "", run.lead,
             position.x, position.y, bot->GetPositionZ(),
             run.shape == Shape::Circle ? 2.0f * RedirectRules::PI * run.radius * run.laps : run.course.Length());
    Mark(bot, "redirect_start", run.interval, Tenths(run.speed));
}

// The next order: the lead ahead on the course, on the ground there, with the retreat's walk
void Order(PlayerbotAI* botAI, Player* bot, Run& run, Point position, Point centre, uint32 now)
{
    Point target;
    bool final = false;
    if (run.shape == Shape::Circle)
        target = RedirectRules::CircleTarget(centre, position, run.radius, run.lead);
    else
    {
        bool const keep = run.end != End::Stand;
        float along = run.along + run.lead;
        if (!keep && along >= run.course.Length())
        {
            along = run.course.Length();
            final = true;
        }
        target = RedirectRules::PointAt(run.course, along, keep);
    }
    // A bot already at the course's end needs no last order (MoveTo refuses a move of no length)
    if (final && RedirectRules::Length(target - position) < RedirectRules::STOP_YD * 10.0f)
    {
        run.finalOrdered = true;
        return;
    }

    std::optional<float> const z = Ground(bot, target);
    bool moved = false;
    if (z)
    {
        PerfMonitorScope scope(
            PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "AwarenessRedirect::Order") : nullptr);
        if (run.launch == Launch::Walk)
            moved = Awareness::FleeWalk(botAI, run.mapId, target.x, target.y, *z);
        else
        {
            std::size_t const points = Steering::LaunchMove(bot, target.x, target.y, *z, run.launch == Launch::Curve);
            moved = points != 0;
            run.curves += points > 2 ? 1 : 0;
        }
    }
    run.readings.Order(now, run.travel, RedirectRules::Unit(target - position), moved);
    run.finalOrdered = moved && final;
}

// One update of a run (a copy); the end's outcome when it ended
std::optional<Outcome> Step(PlayerbotAI* botAI, Player* bot, Run& run)
{
    uint32 const now = getMSTime();
    if (!bot->IsAlive())
        return OUTCOME_DIED;
    if (!bot->IsInWorld() || (run.started && bot->GetMapId() != run.mapId))
        return OUTCOME_GONE;
    if (!TestConstraints::Redirects(botAI->testConstraints))
        return OUTCOME_OFF;

    Point const position{bot->GetPositionX(), bot->GetPositionY()};
    Point centre;
    if (run.shape == Shape::Circle)
    {
        Creature* creature =
            run.started ? ObjectAccessor::GetCreature(*bot, run.creature) : FindCreature(bot, run.spawnId);
        if (!creature || !creature->IsAlive())
            return OUTCOME_NO_CREATURE;
        run.creature = creature->GetGUID();
        centre = {creature->GetPositionX(), creature->GetPositionY()};
    }
    if (!run.started)
    {
        Start(bot, run, position, centre, now);
        Order(botAI, bot, run, position, centre, now);
        return std::nullopt;
    }

    uint32 const elapsed = getMSTimeDiff(run.lastUpdateMs, now);
    Point const step = position - run.last;
    float off = 0.0f;
    if (run.shape == Shape::Circle)
    {
        off = RedirectRules::CircleOff(centre, position, run.radius);
        Point const from = position - centre;
        float const angle = std::atan2(from.y, from.x);
        run.turned += RedirectRules::AngleStep(run.aroundAngle, angle);
        run.aroundAngle = angle;
    }
    else
    {
        RedirectRules::Fix const fix = RedirectRules::Project(run.course, position, run.along,
                                                              RedirectRules::PROGRESS_WINDOW_YD, run.end != End::Stand);
        run.along = fix.along;
        off = fix.off;
    }
    run.readings.Update(now, elapsed, step, off, !run.finalOrdered && !run.halted);
    run.walked += RedirectRules::Length(step);
    if (RedirectRules::Length(step) >= RedirectRules::STOP_YD)
        run.travel = RedirectRules::Unit(step);
    run.last = position;
    run.lastUpdateMs = now;

    uint32 const since = getMSTimeDiff(run.startMs, now);
    if (run.shape == Shape::Circle && std::fabs(run.turned) >= 2.0f * RedirectRules::PI * run.laps)
        return OUTCOME_DONE;
    if (run.halted)
    {
        run.slid = std::max(run.slid, RedirectRules::Length(position - run.haltAt));
        return getMSTimeDiff(run.haltMs, now) >= HALT_WATCH_MS ? std::optional<Outcome>(OUTCOME_DONE) : std::nullopt;
    }
    if (run.end == End::Halt && since >= run.forMs)
    {
        bot->StopMoving();
        run.halted = true;
        run.haltMs = now;
        run.haltAt = position;
        return std::nullopt;
    }
    if (run.forMs && since >= run.forMs)
        return OUTCOME_DONE;
    if (run.finalOrdered && bot->movespline->Finalized())
        return OUTCOME_DONE;
    if (since > DEADLINE_MS)
        return OUTCOME_DEADLINE;
    if (!run.finalOrdered && (!run.readings.ordered || now - run.readings.lastOrderMs >= run.interval))
        Order(botAI, bot, run, position, centre, now);
    return std::nullopt;
}

void EndRun(Player* bot, Run const& run, Outcome outcome, uint32 packets, uint32 stopPackets)
{
    static char const* const words[] = {"done", "died", "gone", "deadline", "no_creature", "off"};
    RedirectRules::Readings const& r = run.readings;
    uint32 const since = run.started ? getMSTimeDiff(run.startMs, getMSTime()) : 0;
    LOG_INFO(
        "playerbots",
        "[AW] {} redirect end {}: {} after {} ms, walked {:.1f} yd; orders {} refused {}, interval {} ms (most "
        "{}), turns {} seen {}, latency {} ms (most {}), off {:.2f} yd (most {:.2f}), stops {} for {} ms, "
        "packets {} stops {}, {:.1f} yd from the course's end, curves {}, jumps {} (most {:.2f} yd over), bend {:.0f} "
        "degrees at most, slid {:.2f} yd",
        bot->GetName(), words[outcome], run.text, since, run.walked, r.orders, r.refused, r.MeanInterval(),
        r.intervalMax, r.turns, r.turnsSeen, r.MeanLatency(), r.latencyMax, r.MeanOff(), r.offMax, r.stops, r.stoodMs,
        packets, stopPackets,
        run.course.points.empty() ? 0.0f : RedirectRules::Length(run.course.points.back() - run.last), run.curves,
        r.jumps, r.jumpMax, Degrees(r.bendMax), run.slid);
    Mark(bot, "redirect_orders", r.orders, r.refused);
    Mark(bot, "redirect_interval", r.MeanInterval(), r.intervalMax);
    Mark(bot, "redirect_turns", r.turns, r.turnsSeen);
    Mark(bot, "redirect_latency", r.MeanLatency(), r.latencyMax);
    Mark(bot, "redirect_offline", static_cast<uint32>(Tenths(r.MeanOff())), Tenths(r.offMax));
    Mark(bot, "redirect_stops", r.stops, static_cast<int64>(r.stoodMs));
    Mark(bot, "redirect_packets", packets, stopPackets);
    Mark(bot, "redirect_bend", static_cast<uint32>(std::lround(Degrees(r.bendMax))), Tenths(r.jumpMax));
    if (run.curves)
        Mark(bot, "redirect_curves", run.curves, r.orders);
    if (r.jumps)
        Mark(bot, "redirect_jump", r.jumps, Tenths(r.jumpMax));
    if (run.halted)
        Mark(bot, run.slid > HALT_SLIDE_YD ? "redirect_slide" : "redirect_halt", getMSTimeDiff(run.haltMs, getMSTime()),
             Tenths(run.slid));
    if (outcome == OUTCOME_DONE)
        Mark(bot, "redirect_done", since, Tenths(run.walked));
    else
        Mark(bot, "redirect_fail", outcome, since);
}

// The course words after the interval; false: not a course
bool ParseCourse(std::vector<std::string> const& words, size_t& next, Run& run)
{
    auto number = [&](float& value)
    {
        if (next >= words.size())
            return false;
        char* stop = nullptr;
        float const parsed = std::strtof(words[next].c_str(), &stop);
        if (stop == words[next].c_str() || *stop)
            return false;
        value = parsed;  // an optional number that is not there keeps its default
        ++next;
        return true;
    };
    auto optional = [&](float& value)
    {
        size_t const at = next;
        if (!number(value))
            next = at;
    };

    std::string const& shape = words[next++];
    float spawn = 0.0f;
    if (shape == "line")
    {
        run.shape = Shape::Line;
        return number(run.angle) && number(run.yards) && run.yards > 0.0f && run.yards <= MAX_YARDS;
    }
    if (shape == "zigzag")
    {
        run.shape = Shape::Zigzag;
        if (!number(run.angle) || !number(run.yards) || run.yards <= 0.0f || run.yards > MAX_YARDS)
            return false;
        optional(run.leg);
        return run.leg >= MIN_LEG_YD && run.leg <= MAX_LEG_YD;
    }
    if (shape == "circle")
    {
        run.shape = Shape::Circle;
        if (!number(spawn) || !number(run.radius) || spawn < 1.0f || run.radius < MIN_RADIUS_YD ||
            run.radius > MAX_RADIUS_YD)
            return false;
        run.spawnId = static_cast<uint32>(spawn);
        optional(run.laps);
        return run.laps > 0.0f && run.laps <= MAX_LAPS;
    }
    if (shape == "places")
    {
        run.shape = Shape::Places;
        Point place;
        while (run.places.size() < MAX_PLACES && number(place.x))
        {
            if (!number(place.y))
                return false;
            run.places.push_back(place);
        }
        return !run.places.empty();
    }
    return false;
}

bool Parse(std::string_view rest, Run& run)
{
    std::vector<std::string> words;
    std::string text(rest);
    for (size_t at = 0; at < text.size();)
    {
        size_t const begin = text.find_first_not_of(' ', at);
        if (begin == std::string::npos)
            break;
        size_t const end = std::min(text.find(' ', begin), text.size());
        words.push_back(text.substr(begin, end - begin));
        at = end;
    }
    if (words.size() < 2)
        return false;

    char* stop = nullptr;
    long const interval = std::strtol(words[0].c_str(), &stop, 10);
    if (*stop || interval < 0 || interval > static_cast<long>(MAX_INTERVAL_MS))
        return false;
    run.interval = static_cast<uint32>(interval);

    size_t next = 1;
    if (!ParseCourse(words, next, run))
        return false;

    bool forGiven = false;
    while (next + 1 < words.size())
    {
        std::string const& key = words[next];
        std::string const& value = words[next + 1];
        next += 2;
        if (key == "end" && (value == "stand" || value == "keep" || value == "halt") && run.shape != Shape::Circle)
            run.end = value == "keep" ? End::Keep : value == "halt" ? End::Halt : End::Stand;
        else if (key == "order" && (value == "straight" || value == "curve"))
            run.launch = value == "curve" ? Launch::Curve : Launch::Straight;
        else if (key == "lead")
        {
            run.lead = std::strtof(value.c_str(), &stop);
            if (*stop || run.lead < 1.0f || run.lead > MAX_LEAD_YD)
                return false;
        }
        else if (key == "for")
        {
            float const seconds = std::strtof(value.c_str(), &stop);
            if (*stop || seconds <= 0.0f || seconds * IN_MILLISECONDS > DEADLINE_MS)
                return false;
            run.forMs = static_cast<uint32>(seconds * IN_MILLISECONDS);
            forGiven = true;
        }
        else
            return false;
    }
    if (next != words.size())
        return false;
    if (run.end == End::Halt && !forGiven)
        return false;
    if (run.end == End::Keep && !forGiven)
        run.forMs = KEEP_MS;
    return true;
}
}  // namespace

bool AwarenessRedirect::HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    Run run;
    if (!Parse(rest, run))
    {
        handler->SendErrorMessage(
            "Usage: .playerbots aw redirect <bot> <interval ms 0-{}> line <angle> <yd> | zigzag <angle> <yd> [<leg>] "
            "| circle <spawn id> <radius> [<laps>] | places <x> <y> [<x> <y> ..]  [lead <yd>] [end "
            "stand|keep|halt] [for <s>] [order straight|curve]",
            MAX_INTERVAL_MS);
        return false;
    }
    run.text = std::string(rest);
    run.postedMs = getMSTime();
    {
        std::lock_guard<std::mutex> guard(runsLock);
        // A run of a bot that logged out stays until here
        for (auto it = runs.begin(); it != runs.end();)
            it = GetMSTimeDiffToNow(it->second.postedMs) > DEADLINE_MS + POST_TTL_MS ? runs.erase(it) : std::next(it);
        run.post = ++lastPost;
        runs[botAI->GetBot()->GetGUID()] = run;
        runCount.store(static_cast<uint32>(runs.size()), std::memory_order_relaxed);
    }

    // The constraints with the run (after it: the order's post sets the order bit the run's update needs)
    TravelOrder order;
    order.on = TestConstraints::PASSIVE | TestConstraints::REDIRECT;
    order.place = "aw redirect";
    order.postedMs = run.postedMs;
    TravelOrders::Post(botAI, std::move(order));
    handler->PSendSysMessage("AW redirect: {} {} ordered; see [AW] {} redirect", botAI->GetBot()->GetName(), run.text,
                             botAI->GetBot()->GetName());
    return true;
}

bool AwarenessRedirect::Update(PlayerbotAI* botAI, Player* bot)
{
    if (!runCount.load(std::memory_order_relaxed))
        return false;

    Run run;
    {
        std::lock_guard<std::mutex> guard(runsLock);
        auto const found = runs.find(bot->GetGUID());
        if (found == runs.end())
            return false;
        run = found->second;
    }
    // Its constraint comes with the order posted after the run; a run waits for it
    if (!run.started && !TestConstraints::Redirects(botAI->testConstraints))
        return false;

    std::optional<Outcome> const outcome = Step(botAI, bot, run);
    uint32 packets = 0, stopPackets = 0;
    {
        std::lock_guard<std::mutex> guard(runsLock);
        auto const found = runs.find(bot->GetGUID());
        if (found == runs.end() || found->second.post != run.post)
        {
            if (found == runs.end())
                return false;
            botAI->AddWork(BotWork::Order);  // a new post: taken at the next update
            return true;
        }
        packets = found->second.packets;
        stopPackets = found->second.stopPackets;
        if (outcome)
            runs.erase(found);
        else
        {
            run.packets = packets;
            run.stopPackets = stopPackets;
            found->second = std::move(run);
        }
        runCount.store(static_cast<uint32>(runs.size()), std::memory_order_relaxed);
    }
    if (outcome)
        EndRun(bot, run, *outcome, packets, stopPackets);
    else
        botAI->AddWork(BotWork::Order);
    return !outcome;
}

void AwarenessRedirect::CountPacket(Player* bot, WorldPacket const& packet)
{
    if (packet.GetOpcode() != SMSG_MONSTER_MOVE || !runCount.load(std::memory_order_relaxed))
        return;

    // The packed guid: a mask byte, then one byte for each bit set
    uint8 const mask = packet.read<uint8>(0);
    size_t at = 1;
    uint64 raw = 0;
    for (uint32 i = 0; i < 8; ++i)
    {
        if (!(mask & (1 << i)))
            continue;
        if (at >= packet.size())
            return;
        raw |= uint64(packet.read<uint8>(at++)) << (i * 8);
    }
    if (raw != bot->GetGUID().GetRawValue())
        return;
    size_t const typeAt = at + MONSTER_MOVE_TYPE_AFTER_GUID;
    bool const stop = typeAt < packet.size() && packet.read<uint8>(typeAt) == MONSTER_MOVE_STOP;

    std::lock_guard<std::mutex> guard(runsLock);
    auto const found = runs.find(bot->GetGUID());
    if (found == runs.end())
        return;
    ++found->second.packets;
    if (stop)
        ++found->second.stopPackets;
}
