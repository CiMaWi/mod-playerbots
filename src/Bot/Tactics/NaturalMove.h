/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NATURALMOVE_H
#define _PLAYERBOT_NATURALMOVE_H

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#include "BotAttributes.h"
#include "Define.h"
#include "NaturalMoveConfig.h"
#include "NaturalReaction.h"
#include "SplitMix64.h"
#include "TacticGate.h"

// Natural chasing and tracking (G2b), the pure parts. Where ReachCombatTo ran to the target's exact position, with
// Playerbots.Natural.Track.Enable, the Natural tactic and a PvP context the chaser runs to a lagged, predicted point:
// every call, and every check of the bot in a fight (TrackFeed), puts the target's true position into a ring (one
// sample per gap, RingSamples of them), so a chase after a pause has its history; the chaser sees
// only the target as it was lag ms ago (log-normal around a median that falls with Speed) and predicts where it is
// now by Foresight: below VelocityFromSkill it runs to where it last saw the target; from there it extrapolates the
// velocity with a gain (a share of the true velocity, drawn per call); from TurnRateFromSkill it bends the
// extrapolation by the turn rate it read; from PatternFromSkill it reads jukes over HistoryMs and, when they repeat,
// expects the next one on time and runs the leg before as the next. A heading change of JukeDeg is a juke no level
// predicts. The predicted point is at most MaxLeadYards from the seen one; a target that moved less than MinMoveYards
// in the half second before the seen instant is standing; a chaser out of its reach that neither closed on the target
// nor ran for StuckMs aims at the true position for a while. Every draw comes from a hash of the bot, the instant and
// its call number (no RNG state). The game side is in MovementActions.cpp (ReachCombatTo) and NaturalMove.cpp
// (NaturalTrackHere; the params by SetPvpSkill in BotTactics.cpp); the numbers are TrackConfig's.

constexpr float TRACK_PI = 3.14159265358979323846f;
constexpr float TRACK_TWO_PI = 2.0f * TRACK_PI;
constexpr float TRACK_RAD_PER_DEG = TRACK_PI / 180.0f;
constexpr uint32 TRACK_PERCENT = 100;
constexpr uint32 TRACK_MAX_LAG_MS = 3000;             // no lag draw beyond this
constexpr float TRACK_MAX_GAIN = 1.25f;               // the gain draw's cap (a share of the true velocity)
constexpr uint32 TRACK_VELOCITY_WINDOW_MS = 250;      // the velocity is read over this much of what the chaser saw
constexpr uint32 TRACK_MIN_LEG_MS = 60;               // a pattern's current leg shorter than this: the window instead
constexpr uint32 TRACK_STAND_WINDOW_MS = 500;         // moved less than MinMoveYards in this before the seen instant
constexpr uint32 TRACK_STALE_MS = 1000;               // a ring whose newest sample is older than this starts again
constexpr float TRACK_LAG_SPAN_FACTOR = 1.5f;         // the ring covers this many median lags (the draw's tail)
constexpr float TRACK_MAX_TURN_RAD_PER_MS = 0.0035f;  // about 200 degrees per second: a faster turn rate is capped
constexpr uint32 TRACK_MIN_JUKES = 2;                 // jukes in the history that make a pattern
constexpr float TRACK_MIN_SEGMENT_YARDS = 0.05f;      // a segment between two samples shorter than this has no heading
constexpr float TRACK_CLOSE_YARDS = 1.0f;             // closing this much on the target is progress (StuckMs)
constexpr float TRACK_ESCAPE_YARDS = 8.0f;            // the target this much farther than the best: a new chase
constexpr float TRACK_MOVED_YARDS = 2.0f;             // the chaser running this far itself is progress (StuckMs)
constexpr uint32 TRACK_TRUE_AIM_MS = 1500;            // a stuck chaser aims at the true position this long
constexpr float TRACK_SAME_YARDS = 0.5f;              // a predicted point this close to the seen one needs no checks

constexpr uint64 TRACK_LAG_SALT = 0x6A09E667F3BCC908ULL;
constexpr uint64 TRACK_GAIN_SALT = 0xBB67AE8584CAA73BULL;

// The instant has come (getMSTime wraps)
inline bool TrackReached(uint32 atMs, uint32 nowMs) { return static_cast<int32>(nowMs - atMs) >= 0; }

// The signed shortest turn from one heading to another, in (-pi, pi]
inline float TrackTurn(float from, float to)
{
    float delta = std::fmod(to - from, TRACK_TWO_PI);
    if (delta <= -TRACK_PI)
        delta += TRACK_TWO_PI;
    else if (delta > TRACK_PI)
        delta -= TRACK_TWO_PI;

    return delta;
}

// What the chaser reads, by Foresight (each level adds to the one below)
enum class TrackLevel : uint8
{
    LastSeen,  // runs to where it last saw the target
    Velocity,  // extrapolates the velocity
    TurnRate,  // bends the extrapolation by the turn rate
    Pattern,   // reads repeated jukes over its history
};

inline char const* TrackLevelName(TrackLevel level)
{
    switch (level)
    {
        case TrackLevel::LastSeen:
            return "last seen";
        case TrackLevel::Velocity:
            return "velocity";
        case TrackLevel::TurnRate:
            return "turn rate";
        case TrackLevel::Pattern:
            return "pattern";
    }

    return "?";
}

// The natural tracking's numbers for one bot (ComputeTrackParams, cached by PlayerbotAI::SetPvpSkill)
struct TrackParams
{
    uint32 LagMs = 110;  // the median lag (Speed)
    float LagSigma = 0.25f;
    bool Velocity = true;  // Foresight >= VelocityFromSkill
    bool TurnRate = true;  // and >= TurnRateFromSkill
    bool Pattern = true;   // and >= PatternFromSkill
    float Gain = 0.9f;     // the median share of the true velocity (Foresight)
    float GainSigma = 0.2f;
    uint32 HistoryMs = 1500;  // the history a pattern is read from (Foresight)

    TrackLevel Level() const
    {
        if (!Velocity)
            return TrackLevel::LastSeen;

        if (Pattern)
            return TrackLevel::Pattern;

        return TurnRate ? TrackLevel::TurnRate : TrackLevel::Velocity;
    }
};

// Speed carries the lag, Foresight the predictors, their gain and the history; skill 0 is full ability (the skill-99
// values). With the attribute defaults both are the skill.
inline TrackParams ComputeTrackParams(uint8 skill, BotAttributeValues const& attributes, float exponent,
                                      TrackConfig const& config)
{
    uint8 const speed = attributes.Get(BotAttribute::Speed);
    uint8 const foresight = attributes.Get(BotAttribute::Foresight);
    bool const full = skill == 0;
    float const speedPosition = full || speed == 0 ? 1.0f : SkillPosition(speed);
    float const foresightPosition = full || foresight == 0 ? 1.0f : SkillPosition(foresight);
    uint32 const ability = full || foresight == 0 ? 99u : foresight;
    auto const lerp = [exponent](uint32 atSkill1, uint32 atSkill99, float position)
    { return SkillLerp(static_cast<float>(atSkill1), static_cast<float>(atSkill99), position, exponent); };

    TrackParams params;
    params.LagMs = std::min(
        static_cast<uint32>(std::max(lerp(config.LagMsAtSkill1, config.LagMsAtSkill99, speedPosition), 0.0f) + 0.5f),
        TRACK_MAX_LAG_MS);
    params.LagSigma = static_cast<float>(config.LagSigmaPct) / static_cast<float>(TRACK_PERCENT);
    params.Velocity = ability >= config.VelocityFromSkill;
    params.TurnRate = params.Velocity && ability >= config.TurnRateFromSkill;
    params.Pattern = params.Velocity && ability >= config.PatternFromSkill;
    params.Gain = std::clamp(lerp(config.GainPctAtSkill1, config.GainPctAtSkill99, foresightPosition), 0.0f,
                             static_cast<float>(TRACK_PERCENT) * TRACK_MAX_GAIN) /
                  static_cast<float>(TRACK_PERCENT);
    params.GainSigma = static_cast<float>(config.GainSigmaPct) / static_cast<float>(TRACK_PERCENT);
    params.HistoryMs = static_cast<uint32>(
        std::max(lerp(config.HistoryMsAtSkill1, config.HistoryMsAtSkill99, foresightPosition), 0.0f) + 0.5f);
    return params;
}

// One observed position of the target
struct TrackSample
{
    uint32 Ms = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

struct TrackPoint
{
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

inline float TrackDistance2d(TrackPoint const& a, TrackPoint const& b) { return std::hypot(a.X - b.X, a.Y - b.Y); }

// The target's past positions (newest first by At); holds the maximum, uses RingSamples of it
struct TrackRing
{
    std::array<TrackSample, MaxTrackRingSamples> Samples{};
    uint32 Count = 0;
    uint32 Newest = 0;

    void Clear()
    {
        Count = 0;
        Newest = 0;
    }

    // back 0: the newest sample, Count - 1: the oldest
    TrackSample const& At(uint32 back) const
    {
        return Samples[(Newest + MaxTrackRingSamples - back % MaxTrackRingSamples) % MaxTrackRingSamples];
    }

    void Push(TrackSample const& sample, uint32 capacity)
    {
        Newest = Count == 0 ? 0 : (Newest + 1) % MaxTrackRingSamples;
        Samples[Newest] = sample;
        Count = std::min(Count + 1, std::clamp(capacity, MinTrackRingSamples, MaxTrackRingSamples));
    }
};

// The target's position ageMs before nowMs, between the two samples around it; clamped to the newest sample (a
// younger age) and to the oldest (an older age: covered false). False on an empty ring.
inline bool TrackPositionAt(TrackRing const& ring, uint32 nowMs, uint32 ageMs, TrackPoint& out, bool* covered = nullptr)
{
    if (covered)
        *covered = true;

    if (ring.Count == 0)
        return false;

    for (uint32 back = 0; back < ring.Count; ++back)
    {
        TrackSample const& sample = ring.At(back);
        uint32 const sampleAge = nowMs - sample.Ms;
        if (sampleAge < ageMs)
            continue;

        if (sampleAge == ageMs || back == 0)
        {
            out = TrackPoint{sample.X, sample.Y, sample.Z};
            return true;
        }

        TrackSample const& newer = ring.At(back - 1);
        uint32 const newerAge = nowMs - newer.Ms;
        float const share = sampleAge > newerAge
                                ? static_cast<float>(sampleAge - ageMs) / static_cast<float>(sampleAge - newerAge)
                                : 1.0f;
        out = TrackPoint{sample.X + (newer.X - sample.X) * share, sample.Y + (newer.Y - sample.Y) * share,
                         sample.Z + (newer.Z - sample.Z) * share};
        return true;
    }

    TrackSample const& oldest = ring.At(ring.Count - 1);
    out = TrackPoint{oldest.X, oldest.Y, oldest.Z};
    if (covered)
        *covered = false;

    return true;
}

// The mean velocity (yards per ms) over windowMs that ends ageMs ago; false where the ring does not reach that far
inline bool TrackVelocityAt(TrackRing const& ring, uint32 nowMs, uint32 ageMs, uint32 windowMs, float& vx, float& vy)
{
    TrackPoint end;
    TrackPoint start;
    bool covered = false;
    if (windowMs == 0 || !TrackPositionAt(ring, nowMs, ageMs, end) ||
        !TrackPositionAt(ring, nowMs, ageMs + windowMs, start, &covered) || !covered)
        return false;

    vx = (end.X - start.X) / static_cast<float>(windowMs);
    vy = (end.Y - start.Y) / static_cast<float>(windowMs);
    return true;
}

// The least gap between two ring samples: SampleMs, or wider so that RingSamples reach back over the lag's tail and
// the history (or the velocity and standing windows) the bot reads
inline uint32 TrackSampleGapMs(TrackParams const& params, TrackConfig const& config)
{
    uint32 const samples = std::clamp(config.RingSamples, MinTrackRingSamples, MaxTrackRingSamples);
    uint32 const reads = !params.Velocity ? 0u
                         : params.Pattern
                             ? std::max({params.HistoryMs, 2 * TRACK_VELOCITY_WINDOW_MS, TRACK_STAND_WINDOW_MS})
                             : std::max(2 * TRACK_VELOCITY_WINDOW_MS, TRACK_STAND_WINDOW_MS);
    uint32 const need = static_cast<uint32>(static_cast<float>(params.LagMs) * TRACK_LAG_SPAN_FACTOR) + reads;
    return std::max(config.SampleMs, (need + samples - 2) / (samples - 1));
}

// How the predicted point came about (tactics show, the trace line)
enum class TrackMode : uint8
{
    None,
    LastSeen,  // LastSeen level, or no velocity readable yet
    Standing,  // the target stood
    Velocity,
    Arc,      // the turn rate bent it
    Juke,     // the turn-rate reader saw a juke and went straight on the new heading
    Pattern,  // a repeated juke read
    Count
};

inline char const* TrackModeName(TrackMode mode)
{
    switch (mode)
    {
        case TrackMode::None:
            return "none";
        case TrackMode::LastSeen:
            return "last seen";
        case TrackMode::Standing:
            return "standing";
        case TrackMode::Velocity:
            return "velocity";
        case TrackMode::Arc:
            return "arc";
        case TrackMode::Juke:
            return "juke";
        case TrackMode::Pattern:
            return "pattern";
        case TrackMode::Count:
            break;
    }

    return "?";
}

struct TrackPrediction
{
    TrackPoint Point;      // where the chaser runs
    TrackPoint Seen;       // the target as the chaser saw it
    uint32 LagMs = 0;      // the lag drawn
    uint32 SeenAgeMs = 0;  // the age of what it saw: the newest sample at least LagMs old (the oldest on a young ring)
    float Gain = 0.0f;
    TrackMode Mode = TrackMode::None;
    bool Capped = false;     // MaxLeadYards cut the lead
    bool JukeAhead = false;  // the pattern expected a juke between the seen instant and now
};

// The jukes the chaser read in its history: a heading change of at least JukeDeg between the segments on either side
// of one segment (a juke between two samples), its corner where the two segments' lines cross
struct TrackPatternRead
{
    uint32 Jukes = 0;
    uint32 NewestAgeMs = 0;  // the newest juke's age and corner, the velocity after it (yards per ms)
    TrackPoint Newest;
    float AfterVx = 0.0f;
    float AfterVy = 0.0f;
    uint32 PrevAgeMs = 0;  // the juke before it
    TrackPoint Prev;
    uint32 OldestAgeMs = 0;
};

inline TrackPatternRead TrackReadJukes(TrackRing const& ring, uint32 nowMs, uint32 first, uint32 historyMs,
                                       float jukeRad)
{
    TrackPatternRead read;
    if (first >= ring.Count)
        return read;

    uint32 const seenAgeMs = nowMs - ring.At(first).Ms;
    // Segment k runs from sample k + 1 to sample k; segment k against segment k + 2 (the juke inside k + 1), while
    // the middle segment is within the history
    uint32 back = first;
    while (back + 3 < ring.Count && nowMs - ring.At(back + 2).Ms <= seenAgeMs + historyMs)
    {
        TrackSample const& p0 = ring.At(back);
        TrackSample const& p1 = ring.At(back + 1);
        TrackSample const& p2 = ring.At(back + 2);
        TrackSample const& p3 = ring.At(back + 3);
        float const ax = p2.X - p3.X;
        float const ay = p2.Y - p3.Y;
        float const bx = p0.X - p1.X;
        float const by = p0.Y - p1.Y;
        float const lengthA = std::hypot(ax, ay);
        if (lengthA < TRACK_MIN_SEGMENT_YARDS || std::hypot(bx, by) < TRACK_MIN_SEGMENT_YARDS ||
            std::fabs(TrackTurn(std::atan2(ay, ax), std::atan2(by, bx))) < jukeRad)
        {
            ++back;
            continue;
        }

        // The corner: p2 + s * a meets p1 - u * b; else the middle segment's middle. Its instant at the speed before.
        float const cross = ax * by - ay * bx;
        float const s = cross != 0.0f ? ((p1.X - p2.X) * by - (p1.Y - p2.Y) * bx) / cross : -1.0f;
        float const middleLength = std::hypot(p1.X - p2.X, p1.Y - p2.Y);
        TrackPoint corner{(p1.X + p2.X) * 0.5f, (p1.Y + p2.Y) * 0.5f, (p1.Z + p2.Z) * 0.5f};
        uint32 cornerMs = p2.Ms + (p1.Ms - p2.Ms) / 2;
        if (s >= 0.0f && s * lengthA <= middleLength)
        {
            float const along = s * lengthA;
            corner = TrackPoint{p2.X + s * ax, p2.Y + s * ay, p2.Z};
            float const speed = lengthA / static_cast<float>(std::max(p2.Ms - p3.Ms, 1u));
            cornerMs = p2.Ms + std::min(static_cast<uint32>(along / std::max(speed, 1e-6f)), p1.Ms - p2.Ms);
        }

        uint32 const age = nowMs - cornerMs;
        if (read.Jukes == 0)
        {
            float const afterMs = static_cast<float>(std::max(p0.Ms - p1.Ms, 1u));
            read.NewestAgeMs = age;
            read.Newest = corner;
            read.AfterVx = bx / afterMs;
            read.AfterVy = by / afterMs;
        }
        else if (read.Jukes == 1)
        {
            read.PrevAgeMs = age;
            read.Prev = corner;
        }

        read.OldestAgeMs = age;
        ++read.Jukes;
        back += 2;
    }

    return read;
}

// Where the chaser runs now: what it saw (the newest sample at least the drawn lag old: no interpolation across
// samples it has not seen yet) plus its prediction over that age, capped at MaxLeadYards
inline TrackPrediction TrackPredict(TrackRing const& ring, TrackParams const& params, TrackConfig const& config,
                                    uint32 nowMs, uint64 hash)
{
    TrackPrediction prediction;
    double const lagZ = Probit(UnitFromHash(SplitMix64(hash ^ TRACK_LAG_SALT)));
    prediction.LagMs =
        std::min(static_cast<uint32>(
                     static_cast<float>(params.LagMs) * std::exp(params.LagSigma * static_cast<float>(lagZ)) + 0.5f),
                 TRACK_MAX_LAG_MS);
    if (ring.Count == 0)
        return prediction;

    uint32 first = 0;
    while (first + 1 < ring.Count && nowMs - ring.At(first).Ms < prediction.LagMs)
        ++first;

    TrackSample const& seen = ring.At(first);
    uint32 const seenAge = nowMs - seen.Ms;
    prediction.SeenAgeMs = seenAge;
    prediction.Seen = TrackPoint{seen.X, seen.Y, seen.Z};
    prediction.Point = prediction.Seen;
    prediction.Mode = TrackMode::LastSeen;
    if (!params.Velocity)
        return prediction;

    // A standing target (also a fresh ring: nothing moved yet)
    TrackPoint before;
    TrackPositionAt(ring, nowMs, seenAge + TRACK_STAND_WINDOW_MS, before);
    if (TrackDistance2d(before, prediction.Seen) < static_cast<float>(config.MinMoveYards))
    {
        prediction.Mode = TrackMode::Standing;
        return prediction;
    }

    float vx = 0.0f;
    float vy = 0.0f;
    if (!TrackVelocityAt(ring, nowMs, seenAge, TRACK_VELOCITY_WINDOW_MS, vx, vy))
        return prediction;

    double const gainZ = Probit(UnitFromHash(SplitMix64(hash ^ TRACK_GAIN_SALT)));
    prediction.Gain = std::min(params.Gain * std::exp(params.GainSigma * static_cast<float>(gainZ)), TRACK_MAX_GAIN);
    float const horizon = static_cast<float>(seenAge);
    float const jukeRad = static_cast<float>(config.JukeDeg) * TRACK_RAD_PER_DEG;
    float dx = vx * horizon;
    float dy = vy * horizon;
    prediction.Mode = TrackMode::Velocity;

    TrackPatternRead const read = params.Pattern && params.HistoryMs > 0
                                      ? TrackReadJukes(ring, nowMs, first, params.HistoryMs, jukeRad)
                                      : TrackPatternRead{};
    if (read.Jukes >= TRACK_MIN_JUKES)
    {
        // A repeated juke: the current leg's velocity (since the newest corner), the next juke a period after it and
        // the leg before the newest corner as the next one (the zigzag's other heading)
        uint32 const periodMs = (read.OldestAgeMs - read.NewestAgeMs) / (read.Jukes - 1);
        uint32 const legMs = read.NewestAgeMs > seenAge ? read.NewestAgeMs - seenAge : 0;
        float cx = read.AfterVx;
        float cy = read.AfterVy;
        if (legMs >= TRACK_MIN_LEG_MS)
        {
            cx = (prediction.Seen.X - read.Newest.X) / static_cast<float>(legMs);
            cy = (prediction.Seen.Y - read.Newest.Y) / static_cast<float>(legMs);
        }

        float const prevMs = static_cast<float>(std::max(read.PrevAgeMs - read.NewestAgeMs, 1u));
        float const px = (read.Newest.X - read.Prev.X) / prevMs;
        float const py = (read.Newest.Y - read.Prev.Y) / prevMs;
        // The next juke's age (negative: after now). Due before the seen instant but not read yet (its corner needs
        // two samples after it): the target is on the other heading already.
        int32 const nextAge = static_cast<int32>(read.NewestAgeMs) - static_cast<int32>(periodMs);
        if (nextAge >= static_cast<int32>(seenAge))
        {
            dx = px * horizon;
            dy = py * horizon;
            prediction.JukeAhead = true;
        }
        else if (nextAge >= 0)
        {
            float const beforeMs = static_cast<float>(seenAge - static_cast<uint32>(nextAge));
            float const afterMs = static_cast<float>(nextAge);
            dx = cx * beforeMs + px * afterMs;
            dy = cy * beforeMs + py * afterMs;
            prediction.JukeAhead = true;
        }
        else
        {
            dx = cx * horizon;
            dy = cy * horizon;
        }

        prediction.Mode = TrackMode::Pattern;
    }
    else if (params.TurnRate)
    {
        float ux = 0.0f;
        float uy = 0.0f;
        if (TrackVelocityAt(ring, nowMs, seenAge + TRACK_VELOCITY_WINDOW_MS, TRACK_VELOCITY_WINDOW_MS, ux, uy) &&
            (ux != 0.0f || uy != 0.0f) && (vx != 0.0f || vy != 0.0f))
        {
            float const from = std::atan2(uy, ux);
            float const to = std::atan2(vy, vx);
            float const turn = TrackTurn(from, to);
            if (std::fabs(turn) >= jukeRad)
                prediction.Mode = TrackMode::Juke;
            else
            {
                // An arc at the turn rate read: the heading turns rate * t over the horizon
                float const rate = std::clamp(turn / static_cast<float>(TRACK_VELOCITY_WINDOW_MS),
                                              -TRACK_MAX_TURN_RAD_PER_MS, TRACK_MAX_TURN_RAD_PER_MS);
                float const sweep = rate * horizon;
                if (std::fabs(sweep) > 1e-4f)
                {
                    float const speed = std::hypot(vx, vy);
                    // The window's mean heading lags its end by half the window's turn
                    float const heading = to + rate * static_cast<float>(TRACK_VELOCITY_WINDOW_MS) * 0.5f;
                    dx = speed / rate * (std::sin(heading + sweep) - std::sin(heading));
                    dy = speed / rate * (std::cos(heading) - std::cos(heading + sweep));
                    prediction.Mode = TrackMode::Arc;
                }
            }
        }
    }

    dx *= prediction.Gain;
    dy *= prediction.Gain;
    float const lead = std::hypot(dx, dy);
    float const maxLead = static_cast<float>(config.MaxLeadYards);
    if (lead > maxLead)
    {
        float const scale = lead > 0.0f ? maxLead / lead : 0.0f;
        dx *= scale;
        dy *= scale;
        prediction.Capped = true;
    }

    prediction.Point = TrackPoint{prediction.Seen.X + dx, prediction.Seen.Y + dy, prediction.Seen.Z};
    return prediction;
}

inline uint64 TrackHash(uint64 botGuid, uint32 nowMs, uint32 call)
{
    return SplitMix64(SplitMix64((botGuid << 32) ^ nowMs ^ 0x5851F42D4C957F2DULL) ^ call);
}

// The per-bot state (BotTactics::GetTrackState; the bot's own update, tactics show on the world thread)
struct TrackBotState
{
    TrackParams Params;
    TrackRing Ring;
    uint64 TargetGuid = 0;  // the ring's target (raw guid)
    uint32 Calls = 0;       // predictions made (the hash's call number)
    // StuckMs: the least distance to the target this chase, where the chaser stood then and since when; the true aim
    // until
    float BestDistance = 0.0f;
    float MarkX = 0.0f;
    float MarkY = 0.0f;
    uint32 BestAtMs = 0;
    uint32 TrueUntilMs = 0;
    uint32 AimCallMs = 0;         // the last chase call (TrackAimTrue); one older than TRACK_STALE_MS drops the mark
    uint32 IssueMs = 0;           // the last tracked chase's move (LastMovement::msTime; 0: none), 13e-decide
    uint32 InSightCheckedMs = 0;  // OutsidePvpInSight's cached answer
    bool InSight = false;
    // What the bot did (tactics show)
    uint32 Restarts = 0;  // the ring started again (a new target, or stale)
    uint32 Chases = 0;    // destinations set from a tracked point
    uint32 LagMsSum = 0;
    uint32 Capped = 0;
    uint32 Unsticks = 0;
    uint32 Refreshes = 0;  // tracked moves that replaced a waited-for one (Track.RefreshMs)
    std::array<uint32, static_cast<uint32>(TrackMode::Count)> Modes{};
    TrackMode LastMode = TrackMode::None;
    uint32 LastLagMs = 0;
    float LastLeadYards = 0.0f;
    float LastOffYards = 0.0f;  // the tracked point's distance from the true position
    uint32 LastMs = 0;

    void ResetStuck()
    {
        BestAtMs = 0;
        TrueUntilMs = 0;
    }

    // A predicted point used as a destination
    void NoteChase(TrackPrediction const& prediction, float offYards, uint32 nowMs)
    {
        ++Chases;
        LagMsSum += prediction.SeenAgeMs;
        Capped += prediction.Capped ? 1 : 0;
        ++Modes[static_cast<uint32>(prediction.Mode)];
        LastMode = prediction.Mode;
        LastLagMs = prediction.SeenAgeMs;
        LastLeadYards = TrackDistance2d(prediction.Point, prediction.Seen);
        LastOffYards = offYards;
        LastMs = std::max(nowMs, 1u);
    }
};

// 13e-decide (Natural.Track.RefreshMs): a tracked chase replaces the move it waits for (MoveTo's destination hold) once
// that move (issued at issueMs) is refreshMs old and the new point is more than TRACK_REFRESH_YARDS from its point
constexpr float TRACK_REFRESH_YARDS = 1.0f;

inline bool TrackRefreshDue(uint32 nowMs, uint32 issueMs, float shiftYards, uint32 refreshMs)
{
    return refreshMs != 0 && issueMs != 0 && nowMs - issueMs >= refreshMs && shiftYards > TRACK_REFRESH_YARDS;
}

// The target's true position at a ReachCombatTo call: a new target or a stale ring starts again, a sample goes in
// once per TrackSampleGapMs
inline void TrackObserve(TrackBotState& state, TrackConfig const& config, uint64 targetGuid, uint32 nowMs, float x,
                         float y, float z)
{
    if (state.TargetGuid != targetGuid || (state.Ring.Count > 0 && nowMs - state.Ring.At(0).Ms > TRACK_STALE_MS))
    {
        state.Ring.Clear();
        state.TargetGuid = targetGuid;
        state.ResetStuck();
        ++state.Restarts;
    }

    if (state.Ring.Count > 0 && nowMs - state.Ring.At(0).Ms < TrackSampleGapMs(state.Params, config))
        return;

    state.Ring.Push(TrackSample{nowMs, x, y, z}, config.RingSamples);
}

// The ring's feed at the bot's own checks in a fight (NaturalMove.cpp FeedNaturalTrack): the current target's true
// position, so a chase after a pause (an in-range cast, a held move) sees the target as it was lag ms ago, not where
// it is now (a ring fed only by chase calls was stale then and started again on one sample of age 0). It never starts
// the ring again over another target's live ring (a chase to a CC or kick target keeps its history); a stale or empty
// ring takes the current target. False: not fed.
inline bool TrackFeed(TrackBotState& state, TrackConfig const& config, uint64 targetGuid, uint32 nowMs, float x,
                      float y, float z)
{
    if (state.TargetGuid != targetGuid && state.Ring.Count > 0 && nowMs - state.Ring.At(0).Ms <= TRACK_STALE_MS)
        return false;

    TrackObserve(state, config, targetGuid, nowMs, x, y, z);
    return true;
}

// StuckMs: a chaser out of its reach that for stuckMs neither closed TRACK_CLOSE_YARDS on the target nor ran
// TRACK_MOVED_YARDS itself aims at the target's true position for TRACK_TRUE_AIM_MS, then tracks again. A chase at an
// equal distance (the chaser runs) and a bot within reach (a caster holding its range) are no stuck chasers; a target
// that got far away (a blink, a charge) starts a new count, and so does the first chase after a pause (no chase call
// for TRACK_STALE_MS: an in-range cast, a held move; the feed keeps the ring live then, not the mark). distance and
// reach as ReachCombatTo's (combat reaches in)
inline bool TrackAimTrue(TrackBotState& state, float distance, float reach, float botX, float botY, uint32 nowMs,
                         uint32 stuckMs)
{
    if (state.AimCallMs != 0 && nowMs - state.AimCallMs > TRACK_STALE_MS)
        state.ResetStuck();

    state.AimCallMs = std::max(nowMs, 1u);
    if (state.TrueUntilMs != 0)
    {
        if (!TrackReached(state.TrueUntilMs, nowMs))
            return true;

        state.TrueUntilMs = 0;
    }

    bool const ran = std::hypot(botX - state.MarkX, botY - state.MarkY) >= TRACK_MOVED_YARDS;
    if (state.BestAtMs == 0 || distance <= reach || ran || distance < state.BestDistance - TRACK_CLOSE_YARDS ||
        distance > state.BestDistance + TRACK_ESCAPE_YARDS)
    {
        state.BestDistance = distance;
        state.MarkX = botX;
        state.MarkY = botY;
        state.BestAtMs = std::max(nowMs, 1u);
        return false;
    }

    if (stuckMs == 0 || nowMs - state.BestAtMs < stuckMs)
        return false;

    ++state.Unsticks;
    state.TrueUntilMs = std::max(nowMs + TRACK_TRUE_AIM_MS, 1u);
    state.BestDistance = distance;
    state.MarkX = botX;
    state.MarkY = botY;
    state.BestAtMs = std::max(nowMs, 1u);
    return true;
}

// The game side (NaturalMove.cpp): whether the bot tracks naturally now (the option, the Natural tactic here, a PvP
// context of Natural.Track.Contexts, or out of PvP and out of instances in a real player's sight with
// OutsidePvpInSight, cached for InSightCacheMs). The bot's own update, or the world thread while the maps wait.
class PlayerbotAI;
bool NaturalTrackHere(PlayerbotAI* botAI, uint32 nowMs);

#endif
