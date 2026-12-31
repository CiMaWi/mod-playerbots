/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NATURALTURN_H
#define _PLAYERBOT_NATURALTURN_H

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "BotAttributes.h"
#include "Define.h"
#include "NaturalReaction.h"
#include "NaturalTurnConfig.h"
#include "SplitMix64.h"
#include "TacticGate.h"

// Natural facing and turning (G2a), the pure parts. Where a bot snapped to face its target (four call sites), with
// Playerbots.Natural.Facing.Enable, the Natural tactic and a PvP context it turns: a minimum-jerk flick
// (angle(t) = from + d * (10u^3 - 15u^4 + 6u^5), u = t / duration) whose duration grows with the angle and falls with
// Dexterity, ending off the target by an aim error drawn once per turn (log-normal, smaller for a narrow turn), then
// with a chance a correction sub-flick 120-250 ms later that leaves a quarter of the error; low Dexterity sometimes
// turns like a keyboard (a constant rate). The pre-gate stepper writes the server orientation every step and sends
// a heartbeat only on a change of more than PacketMinDeg at most every PacketMinMs. Every draw comes from a hash of the
// bot, the turn's start and its number (no RNG state). The game side is in NaturalTurn.cpp (PlayerbotAI::Face, the one
// door of a fighting bot's turns) and BotTactics.cpp (StepNaturalPreGate); the numbers are TurnConfig's.

constexpr float TURN_PI = 3.14159265358979323846f;
constexpr float TURN_TWO_PI = 2.0f * TURN_PI;
constexpr float TURN_RAD_PER_DEG = TURN_PI / 180.0f;
constexpr float TURN_DURATION_SIGMA = 0.15f;   // a flick's own log-normal spread around its duration by skill
constexpr uint32 TURN_MAX_LEG_MS = 3000;       // no leg lasts longer (a keyboard turn at a tiny configured rate)
constexpr float TURN_ERROR_MAX_DEG = 45.0f;    // the drawn aim error's cap
constexpr float TURN_ERROR_FULL_DEG = 90.0f;   // a turn this wide or wider carries the whole error, a narrower one less
constexpr float TURN_ERROR_MIN_SHARE = 0.25f;  // the share of the error a tiny turn still carries
constexpr float TURN_SAME_RAD = 0.01f;         // orientations closer than this (about 0.6 degrees) are the same
constexpr uint32 TURN_WAIT_MAX_MS = 2000;      // a cast wait longer than this is not counted (the bot went on)
constexpr float TURN_DIRECTION_READY_DEG = 10.0f;   // a direction turn: the bot already faces it within this
constexpr float TURN_DIRECTION_DONE_DEG = 50.0f;    // ... or its flick ended within this (the error cap and a margin)
constexpr uint32 TURN_DIRECTION_HOLD_MS = 1000;     // ... after its flick it keeps other turns away this long
constexpr uint32 TURN_DIRECTION_GIVE_UP_MS = 2000;  // ... an attempt not ready this long takes the instant write
constexpr uint32 TURN_PERCENT = 100;

// G2a measurement (13e-decide): why Face snapped instead of turning, and its caller, on the snap's trace line
// ("Turn: X snaps N deg to Y (why, site)"), so a run can attribute instant 180s to their writer
enum class TurnSnapWhy : uint8
{
    Moving,     // the bot moves (its path sets the facing)
    NoControl,  // stunned, feared, ...: the stepper does not run
    NotHere     // the natural facing is off here (the option, the context, the Natural tactic)
};

inline char const* TurnSnapWhyName(TurnSnapWhy why)
{
    switch (why)
    {
        case TurnSnapWhy::Moving:
            return "moving";
        case TurnSnapWhy::NoControl:
            return "no control";
        default:
            return "not here";
    }
}

// The caller (forward-declared in PlayerbotAI.h)
enum class TurnSnapSite : uint8
{
    Other = 0,
    CastSpell,    // PlayerbotAI::CastSpell's arc check
    CastUpdate,   // the bot's own cast in progress (the AI update)
    Attack,       // AttackAction's swing
    CastCommand,  // the "cast" chat command
    SetFacing,    // the "set facing" action
    GroundCast,   // a cast at a place on the ground
    Leap,         // a leap that goes the way the bot faces, or the other way (NaturalTurnForCast)
    UseObject,    // a chest, door or flag it opens
    UseItem,      // an item used on a unit
    Emote,        // an emote answered
    Guard,        // the side a hidden enemy may come from
    Talk,         // the one it speaks, trades or repairs with
    Arrive,       // the object its walk ended at
    Fish,         // the water, before a fishing cast
    Tame          // the beast, before the taming cast
};

inline char const* TurnSnapSiteName(TurnSnapSite site)
{
    switch (site)
    {
        case TurnSnapSite::CastSpell:
            return "cast";
        case TurnSnapSite::CastUpdate:
            return "casting";
        case TurnSnapSite::Attack:
            return "attack";
        case TurnSnapSite::CastCommand:
            return "cast command";
        case TurnSnapSite::SetFacing:
            return "set facing";
        case TurnSnapSite::GroundCast:
            return "ground cast";
        case TurnSnapSite::Leap:
            return "leap";
        case TurnSnapSite::UseObject:
            return "use object";
        case TurnSnapSite::UseItem:
            return "use item";
        case TurnSnapSite::Emote:
            return "emote";
        case TurnSnapSite::Guard:
            return "guard";
        case TurnSnapSite::Talk:
            return "talk";
        case TurnSnapSite::Arrive:
            return "arrive";
        case TurnSnapSite::Fish:
            return "fish";
        case TurnSnapSite::Tame:
            return "tame";
        default:
            return "other";
    }
}

// How the door turns a bot (VP24). Keep: not at all, since a stunned, feared or confused bot cannot turn, and a bot
// knows no direction to an enemy it cannot see (VP.1). Natural: the flick, for a bot that stands in control where the
// natural facing is on. Instant: the rest; a moving bot's path writes its facing at the next update anyway.
enum class TurnWay : uint8
{
    Keep,
    Natural,
    Instant,
};

// controlled: stunned, feared or confused; airborne: a jump or a charge carries the bot; here: Natural.Facing.Enable
struct TurnFacts
{
    bool Controlled = false;
    bool Hidden = false;  // the goal is given by an enemy player the bot cannot see
    bool Airborne = false;
    bool Moving = false;
    bool Here = false;
};

constexpr TurnWay TurnWayOf(TurnFacts const& facts)
{
    if (facts.Controlled || facts.Hidden)
        return TurnWay::Keep;

    return facts.Here && !facts.Moving && !facts.Airborne ? TurnWay::Natural : TurnWay::Instant;
}

// Where the door turns to (VP24). An object is kept in front: the flick is corrected on it, and the answer is the
// core's arc. The others are directions, held until their cast goes: off an object's bearing (pi: the back to it), a
// point, or an orientation.
class WorldObject;
struct TurnGoal
{
    enum class Kind : uint8
    {
        Object,
        Off,
        Point,
        Direction,
    };

    Kind What = Kind::Object;
    WorldObject* Target = nullptr;  // Object, Off
    float X = 0.0f;                 // Point
    float Y = 0.0f;
    float Rad = 0.0f;  // Off: from the bearing; Direction: the orientation

    static TurnGoal At(WorldObject* target) { return {Kind::Object, target, 0.0f, 0.0f, 0.0f}; }
    static TurnGoal OffFrom(WorldObject* target, float rad) { return {Kind::Off, target, 0.0f, 0.0f, rad}; }
    static TurnGoal ToPoint(float x, float y) { return {Kind::Point, nullptr, x, y, 0.0f}; }
    static TurnGoal To(float rad) { return {Kind::Direction, nullptr, 0.0f, 0.0f, rad}; }

    bool NeedsTarget() const { return What == Kind::Object || What == Kind::Off; }

    // The orientation to turn to; bearingRad: from the bot to the target or the point (not read for a direction)
    float GoalRad(float bearingRad) const { return TurnGoalRad(What, Rad, bearingRad); }

    static float TurnGoalRad(Kind what, float rad, float bearingRad);
};

constexpr uint64 TURN_ERROR_SALT = 0x452821E638D01377ULL;
constexpr uint64 TURN_SIGN_SALT = 0xBE5466CF34E90C6CULL;
constexpr uint64 TURN_DURATION_SALT = 0xC0AC29B7C97C50DDULL;
constexpr uint64 TURN_KEYBOARD_SALT = 0x3F84D5B5B5470917ULL;
constexpr uint64 TURN_CORRECT_SALT = 0x9216D5D98979FB1BULL;
constexpr uint64 TURN_DELAY_SALT = 0xD1310BA698DFB5ACULL;
constexpr uint64 TURN_CORRECTION_SALT = 0x2FFD72DBD01ADFB7ULL;

// An orientation in [0, 2 pi)
inline float TurnWrap(float angle)
{
    float wrapped = std::fmod(angle, TURN_TWO_PI);
    if (wrapped < 0.0f)
        wrapped += TURN_TWO_PI;

    return wrapped >= TURN_TWO_PI ? 0.0f : wrapped;
}

// The signed shortest turn from one orientation to another, in (-pi, pi]
inline float TurnDelta(float from, float to)
{
    float const delta = TurnWrap(to - from);
    return delta > TURN_PI ? delta - TURN_TWO_PI : delta;
}

// The minimum-jerk position at u in [0, 1]: 0 to 1 with zero speed and acceleration at both ends
inline float MinimumJerk(float u)
{
    float const t = std::clamp(u, 0.0f, 1.0f);
    return t * t * t * (10.0f + t * (6.0f * t - 15.0f));
}

inline float TurnGoal::TurnGoalRad(Kind what, float rad, float bearingRad)
{
    switch (what)
    {
        case Kind::Off:
            return TurnWrap(bearingRad + rad);
        case Kind::Direction:
            return TurnWrap(rad);
        default:
            return TurnWrap(bearingRad);
    }
}

// The instant has come (getMSTime wraps)
inline bool TurnReached(uint32 atMs, uint32 nowMs) { return static_cast<int32>(nowMs - atMs) >= 0; }

// The natural facing's numbers for one bot (ComputeTurnParams, cached by PlayerbotAI::SetPvpSkill)
struct TurnParams
{
    uint32 MsFor180 = 90;   // a 180-degree flick (Dexterity)
    uint32 MinMs = 40;      // the shortest leg
    float ErrorDeg = 2.0f;  // the median aim error (Dexterity)
    float ErrorSigma = 0.4f;
    uint32 CorrectionPct = 35;  // the chance of a correction sub-flick (Dexterity)
    uint32 CorrectionDelayMinMs = 120;
    uint32 CorrectionDelayMaxMs = 250;
    uint32 CorrectionResidualPct = 25;
    uint32 KeyboardPct = 0;  // the chance of a keyboard turn (Dexterity)
    uint32 KeyboardDegPerS = 180;
    // Not by skill: TurnRefreshRules copies them at every turn, so a .reload config reaches logged-in bots
    uint32 PacketMinDeg = 8;
    uint32 PacketMinMs = 80;
};

inline void TurnRefreshRules(TurnParams& params, TurnConfig const& config)
{
    params.PacketMinDeg = config.PacketMinDeg;
    params.PacketMinMs = config.PacketMinMs;
}

// Dexterity (mechanics) carries the flick's speed, the aim error, the correction's chance and the keyboard share;
// skill 0 is full ability (the skill-99 values). With the attribute defaults Dexterity is the skill.
inline TurnParams ComputeTurnParams(uint8 skill, BotAttributeValues const& attributes, float exponent,
                                    TurnConfig const& config)
{
    uint8 const dexterity = attributes.Get(BotAttribute::Dexterity);
    float const position = skill == 0 || dexterity == 0 ? 1.0f : SkillPosition(dexterity);
    auto const lerp = [position, exponent](uint32 atSkill1, uint32 atSkill99)
    { return SkillLerp(static_cast<float>(atSkill1), static_cast<float>(atSkill99), position, exponent); };
    auto const percent = [](float value)
    { return std::min(static_cast<uint32>(std::max(value, 0.0f) + 0.5f), TURN_PERCENT); };

    TurnParams params;
    params.MinMs = std::max(config.MinMs, 1u);
    params.MsFor180 =
        std::max(static_cast<uint32>(std::max(lerp(config.MsFor180AtSkill1, config.MsFor180AtSkill99), 0.0f) + 0.5f),
                 params.MinMs);
    params.ErrorDeg = std::clamp(lerp(config.ErrorDegAtSkill1, config.ErrorDegAtSkill99), 0.0f,
                                 static_cast<float>(TURN_ERROR_MAX_DEG));
    params.ErrorSigma = static_cast<float>(config.ErrorSigmaPct) / static_cast<float>(TURN_PERCENT);
    params.CorrectionPct = percent(lerp(config.CorrectionPctAtSkill1, config.CorrectionPctAtSkill99));
    params.CorrectionDelayMinMs = config.CorrectionDelayMinMs;
    params.CorrectionDelayMaxMs = std::max(config.CorrectionDelayMaxMs, config.CorrectionDelayMinMs);
    params.CorrectionResidualPct = std::min(config.CorrectionResidualPct, TURN_PERCENT);
    params.KeyboardPct = percent(lerp(config.KeyboardPctAtSkill1, config.KeyboardPctAtSkill99));
    params.KeyboardDegPerS = std::max(config.KeyboardDegPerS, 1u);
    TurnRefreshRules(params, config);
    return params;
}

// One leg of a turn (the flick or its correction): from an orientation by a signed delta over DurMs
struct TurnLeg
{
    float From = 0.0f;
    float Delta = 0.0f;
    uint32 StartMs = 0;
    uint32 DurMs = 0;
    bool Keyboard = false;  // a constant rate instead of the minimum-jerk curve

    float Goal() const { return TurnWrap(From + Delta); }
    bool Done(uint32 nowMs) const { return nowMs - StartMs >= DurMs; }

    float At(uint32 nowMs) const
    {
        uint32 const elapsed = nowMs - StartMs;
        if (elapsed >= DurMs)
            return Goal();

        float const u = static_cast<float>(elapsed) / static_cast<float>(DurMs);
        return TurnWrap(From + Delta * (Keyboard ? u : MinimumJerk(u)));
    }
};

// A leg's duration: a flick MinMs + (MsFor180 - MinMs) * degrees / 180 with its own spread (z: a standard normal
// draw), a keyboard turn at KeyboardDegPerS; at least MinMs, at most TURN_MAX_LEG_MS
inline uint32 TurnLegMs(TurnParams const& params, float absDeltaRad, bool keyboard, double z)
{
    float const degrees = absDeltaRad / TURN_RAD_PER_DEG;
    float ms = 0.0f;
    if (keyboard)
        ms = degrees * 1000.0f / static_cast<float>(params.KeyboardDegPerS);
    else
        ms =
            (static_cast<float>(params.MinMs) + static_cast<float>(params.MsFor180 - params.MinMs) * degrees / 180.0f) *
            std::exp(TURN_DURATION_SIGMA * static_cast<float>(z));

    return std::clamp(static_cast<uint32>(std::max(ms, 0.0f) + 0.5f), params.MinMs, TURN_MAX_LEG_MS);
}

inline TurnLeg PlanTurnLeg(TurnParams const& params, float fromRad, float goalRad, uint32 nowMs, bool keyboard,
                           uint64 hash)
{
    TurnLeg leg;
    leg.From = TurnWrap(fromRad);
    leg.Delta = TurnDelta(leg.From, goalRad);
    leg.StartMs = nowMs;
    leg.Keyboard = keyboard;
    leg.DurMs =
        TurnLegMs(params, std::fabs(leg.Delta), keyboard, Probit(UnitFromHash(SplitMix64(hash ^ TURN_DURATION_SALT))));
    return leg;
}

// A turn's aim error in signed radians: log-normal around ErrorDeg, capped, a narrower turn carrying less of it
inline float TurnErrorRad(TurnParams const& params, float absTurnRad, uint64 hash)
{
    double const z = Probit(UnitFromHash(SplitMix64(hash ^ TURN_ERROR_SALT)));
    float const drawn =
        std::min(params.ErrorDeg * std::exp(params.ErrorSigma * static_cast<float>(z)), TURN_ERROR_MAX_DEG);
    float const share = std::clamp(absTurnRad / (TURN_ERROR_FULL_DEG * TURN_RAD_PER_DEG), TURN_ERROR_MIN_SHARE, 1.0f);
    float const sign = UnitFromHash(SplitMix64(hash ^ TURN_SIGN_SALT)) < 0.5 ? -1.0f : 1.0f;
    return sign * drawn * share * TURN_RAD_PER_DEG;
}

// A turn as Face plans it: the flick towards the target plus the error, and whether and when it is corrected
struct TurnPlan
{
    TurnLeg Leg;
    float ErrorRad = 0.0f;
    bool Correct = false;
    uint32 CorrectDelayMs = 0;  // after the flick's end
    uint64 Hash = 0;
};

inline uint64 TurnHash(uint64 botGuid, uint32 nowMs, uint32 turn)
{
    return SplitMix64(SplitMix64((botGuid << 32) ^ nowMs) ^ turn);
}

inline TurnPlan PlanTurn(TurnParams const& params, float fromRad, float targetRad, uint32 nowMs, uint64 hash)
{
    TurnPlan plan;
    plan.Hash = hash;
    plan.ErrorRad = TurnErrorRad(params, std::fabs(TurnDelta(fromRad, targetRad)), hash);
    bool const keyboard =
        UnitFromHash(SplitMix64(hash ^ TURN_KEYBOARD_SALT)) * TURN_PERCENT < static_cast<double>(params.KeyboardPct);
    plan.Leg = PlanTurnLeg(params, fromRad, targetRad + plan.ErrorRad, nowMs, keyboard, hash);
    plan.Correct =
        UnitFromHash(SplitMix64(hash ^ TURN_CORRECT_SALT)) * TURN_PERCENT < static_cast<double>(params.CorrectionPct);
    uint32 const span = params.CorrectionDelayMaxMs - params.CorrectionDelayMinMs;
    plan.CorrectDelayMs =
        params.CorrectionDelayMinMs +
        std::min(static_cast<uint32>(UnitFromHash(SplitMix64(hash ^ TURN_DELAY_SALT)) * (span + 1)), span);
    return plan;
}

// A heartbeat goes out on a change of more than PacketMinDeg since the last one, at most every PacketMinMs
inline bool TurnPacketDue(TurnParams const& params, float sentRad, float nowRad, uint32 sentMs, uint32 nowMs)
{
    return std::fabs(TurnDelta(sentRad, nowRad)) > static_cast<float>(params.PacketMinDeg) * TURN_RAD_PER_DEG &&
           nowMs - sentMs >= params.PacketMinMs;
}

// A cast that waited for the arc goes ahead: the wait to count (0: none, or too old to be this cast's)
inline uint32 TurnCastWaitMs(uint32 sinceMs, uint32 nowMs)
{
    if (sinceMs == 0)
        return 0;

    uint32 const waitMs = nowMs - sinceMs;
    return waitMs <= TURN_WAIT_MAX_MS ? waitMs : 0;
}

enum class TurnPhase : uint8
{
    Idle,
    Flick,       // the turn's flick
    Hold,        // the flick ended off by its error; a correction is due at CorrectAtMs
    Correction,  // the correction sub-flick
};

// What one pre-gate step does
struct TurnStepOut
{
    bool Write = false;  // write Orientation as the server orientation
    float Orientation = 0.0f;
    bool Packet = false;     // send a heartbeat (the orientation written last)
    bool Abandoned = false;  // someone else turned the bot: the turn ended
};

// The per-bot state (BotTactics::GetTurnState; the bot's own update, tactics show on the world thread)
struct TurnBotState
{
    TurnParams Params;
    TurnPhase Phase = TurnPhase::Idle;
    TurnLeg Leg;
    uint64 TargetGuid = 0;    // the object faced (raw guid), looked up again for the correction
    uint64 DirectionKey = 0;  // a direction turn's target (raw guid; TargetGuid 0 then: no correction)
    // The direction attempt (its turns until the cast goes; Begin keeps it): since when and at which target
    uint32 DirectionSinceMs = 0;
    uint64 DirectionSinceKey = 0;
    uint64 Hash = 0;
    float ErrorRad = 0.0f;
    bool Correct = false;
    uint32 CorrectAtMs = 0;
    float WrittenRad = 0.0f;  // the orientation the stepper wrote last
    bool Written = false;
    float SentRad = 0.0f;  // the orientation the clients saw last
    uint32 SentMs = 0;
    bool FinalPending = false;   // a leg's end not yet sent (the packet rate held it back)
    uint32 CastWaitSinceMs = 0;  // a cast waits for the arc since (0: none)
    uint64 CastWaitTarget = 0;   // ... at this target (raw guid)
    // What the bot did (tactics show)
    uint32 Turns = 0;
    uint32 KeyboardTurns = 0;
    uint32 Corrections = 0;
    uint32 Packets = 0;
    uint32 Snaps = 0;
    uint32 Abandons = 0;
    uint32 CastWaits = 0;
    uint32 CastWaitMs = 0;
    uint32 LastTurnMs = 0;
    uint32 LastTurnDeg = 0;
    uint32 LastTurnDurMs = 0;
    float LastErrorDeg = 0.0f;

    bool Active() const { return Phase != TurnPhase::Idle || FinalPending; }
    bool Turning() const { return Phase == TurnPhase::Flick || Phase == TurnPhase::Correction; }
    bool TurningTo(uint64 targetGuid) const { return Turning() && TargetGuid == targetGuid; }

    // A cast waits for the arc at this target: starts the span, or starts it again when the old one is another
    // target's or too old to be this cast's (the bot gave the cast up)
    void NoteCastWait(uint64 targetGuid, uint32 nowMs)
    {
        if (CastWaitSinceMs == 0 || CastWaitTarget != targetGuid || nowMs - CastWaitSinceMs > TURN_WAIT_MAX_MS)
        {
            CastWaitSinceMs = std::max(nowMs, 1u);
            CastWaitTarget = targetGuid;
        }
    }

    // The cast goes ahead: the span to count (0: none, another target's or too old); the span ends either way
    uint32 TakeCastWait(uint64 targetGuid, uint32 nowMs)
    {
        uint32 const waitMs = CastWaitTarget == targetGuid ? TurnCastWaitMs(CastWaitSinceMs, nowMs) : 0;
        CastWaitSinceMs = 0;
        CastWaitTarget = 0;
        return waitMs;
    }

    void Stop()
    {
        Phase = TurnPhase::Idle;
        Correct = false;
        FinalPending = false;
        Written = false;
    }

    // A new turn (Face)
    void Begin(TurnPlan const& plan, uint64 targetGuid, uint32 nowMs)
    {
        Phase = TurnPhase::Flick;
        Leg = plan.Leg;
        TargetGuid = targetGuid;
        DirectionKey = 0;
        Hash = plan.Hash;
        ErrorRad = plan.ErrorRad;
        Correct = plan.Correct;
        CorrectAtMs = nowMs + plan.Leg.DurMs + plan.CorrectDelayMs;
        Written = false;
        FinalPending = false;
        SentRad = plan.Leg.From;
        ++Turns;
        KeyboardTurns += plan.Leg.Keyboard ? 1 : 0;
        LastTurnMs = std::max(nowMs, 1u);
        LastTurnDeg = static_cast<uint32>(std::fabs(plan.Leg.Delta) / TURN_RAD_PER_DEG + 0.5f);
        LastTurnDurMs = plan.Leg.DurMs;
        LastErrorDeg = plan.ErrorRad / TURN_RAD_PER_DEG;
    }
};

// A direction turn (Face with a direction): a turn to a direction relative to a target before a cast
// that goes the way the bot faces (disengage faces the target, blink turns its back on it). Ready: the cast may go now
// (the bot faces the direction within TURN_DIRECTION_READY_DEG, or the flick of this target's direction turn is over
// and left it within TURN_DIRECTION_DONE_DEG, its aim error); Wait: that flick goes on; Turn: a new turn is due (none
// yet, another turn, or this one abandoned or ended far off); Snap: a new turn is due, but this target's attempt has
// run TURN_DIRECTION_GIVE_UP_MS (its turns could not finish: someone else turned the bot back), so the instant write
// and the cast now, as without the natural facing.
enum class TurnDirectionStep : uint8
{
    Ready,
    Wait,
    Turn,
    Snap,
};

inline TurnDirectionStep TurnDirectionNext(TurnBotState const& state, uint64 key, float actualRad, float goalRad,
                                           uint32 nowMs)
{
    float const left = std::fabs(TurnDelta(actualRad, goalRad));
    if (left <= TURN_DIRECTION_READY_DEG * TURN_RAD_PER_DEG)
        return TurnDirectionStep::Ready;

    bool const mine = state.TargetGuid == 0 && state.DirectionKey == key && state.LastTurnMs != 0 &&
                      nowMs - state.LastTurnMs <= TURN_MAX_LEG_MS;
    if (mine && state.Phase == TurnPhase::Flick)
        return TurnDirectionStep::Wait;

    if (mine && left <= TURN_DIRECTION_DONE_DEG * TURN_RAD_PER_DEG)
        return TurnDirectionStep::Ready;

    uint32 const attemptMs = nowMs - state.DirectionSinceMs;
    if (state.DirectionSinceMs != 0 && state.DirectionSinceKey == key && attemptMs >= TURN_DIRECTION_GIVE_UP_MS &&
        attemptMs <= TURN_DIRECTION_GIVE_UP_MS + TURN_MAX_LEG_MS)
        return TurnDirectionStep::Snap;

    return TurnDirectionStep::Turn;
}

// A direction turn starts (TurnDirectionNext said Turn; the plan without a correction): the first turn of an attempt
// at this target starts its span, a later one (the last was abandoned or ended far off) keeps it
inline void TurnDirectionBegin(TurnBotState& state, TurnPlan plan, uint64 key, uint32 nowMs)
{
    bool const sameAttempt = state.DirectionSinceMs != 0 && state.DirectionSinceKey == key &&
                             nowMs - state.DirectionSinceMs <= TURN_DIRECTION_GIVE_UP_MS + TURN_MAX_LEG_MS;
    plan.Correct = false;
    state.Begin(plan, 0, nowMs);
    state.DirectionKey = key;
    if (!sameAttempt)
    {
        state.DirectionSinceMs = std::max(nowMs, 1u);
        state.DirectionSinceKey = key;
    }
}

// The direction turn's cast goes (Ready or Snap): the attempt and the hold end
inline void TurnDirectionEnd(TurnBotState& state)
{
    state.DirectionKey = 0;
    state.DirectionSinceMs = 0;
    state.DirectionSinceKey = 0;
}

// Whether a direction turn holds the bot's facing: its flick runs, or it ended within TURN_DIRECTION_HOLD_MS and its
// cast has not gone yet (TurnDirectionEnd). No turn back to the target starts then ("set facing" stays out, Face
// keeps the orientation): blink back turns its back on the target, which made "not facing target" (relevance 37 over
// blink back's 35) turn the bot back at every check, so it never blinked. Bounded by TURN_MAX_LEG_MS.
inline bool TurnDirectionHolds(TurnBotState const& state, uint32 nowMs)
{
    if (state.DirectionKey == 0 || state.TargetGuid != 0 || state.LastTurnMs == 0)
        return false;

    return nowMs - state.LastTurnMs <= std::min(state.LastTurnDurMs + TURN_DIRECTION_HOLD_MS, TURN_MAX_LEG_MS);
}

// The correction is due and needs the target's orientation from the bot now
inline bool TurnNeedsTarget(TurnBotState const& state, uint32 nowMs)
{
    return state.Phase == TurnPhase::Hold && state.Correct && TurnReached(state.CorrectAtMs, nowMs);
}

// One pre-gate step: the orientation to write and whether a heartbeat goes out. actualRad
// is the bot's orientation now: one other than the last written means someone else turned it (a snap, a path, a
// script) and the turn ends. targetRad (haveTarget) is read only when TurnNeedsTarget said so; without it the
// correction is dropped.
inline TurnStepOut StepTurn(TurnBotState& state, uint32 nowMs, float actualRad, bool haveTarget, float targetRad)
{
    TurnStepOut out;
    TurnParams const& params = state.Params;
    if (state.Written && std::fabs(TurnDelta(state.WrittenRad, actualRad)) > TURN_SAME_RAD)
    {
        state.Stop();
        ++state.Abandons;
        out.Abandoned = true;
        return out;
    }

    if (TurnNeedsTarget(state, nowMs))
    {
        state.Correct = false;
        state.Phase = TurnPhase::Idle;
        if (haveTarget)
        {
            float const residual =
                state.ErrorRad * static_cast<float>(params.CorrectionResidualPct) / static_cast<float>(TURN_PERCENT);
            state.Leg = PlanTurnLeg(params, state.Written ? state.WrittenRad : actualRad, targetRad + residual, nowMs,
                                    state.Leg.Keyboard, SplitMix64(state.Hash ^ TURN_CORRECTION_SALT));
            state.ErrorRad = residual;
            state.Phase = TurnPhase::Correction;
            ++state.Corrections;
        }
    }

    if (state.Turning())
    {
        float const angle = state.Leg.At(nowMs);
        out.Write = true;
        out.Orientation = angle;
        state.WrittenRad = angle;
        state.Written = true;
        bool const done = state.Leg.Done(nowMs);
        if (done)
            state.Phase = state.Correct ? TurnPhase::Hold : TurnPhase::Idle;

        if (TurnPacketDue(params, state.SentRad, angle, state.SentMs, nowMs))
        {
            out.Packet = true;
            state.SentRad = angle;
            state.SentMs = nowMs;
            ++state.Packets;
            state.FinalPending = false;
        }
        else if (done)
            state.FinalPending = std::fabs(TurnDelta(state.SentRad, angle)) > TURN_SAME_RAD;

        return out;
    }

    // The leg's end goes out as soon as the packet rate allows
    if (state.FinalPending && nowMs - state.SentMs >= params.PacketMinMs)
    {
        out.Packet = true;
        state.SentRad = state.WrittenRad;
        state.SentMs = nowMs;
        ++state.Packets;
        state.FinalPending = false;
    }

    return out;
}

class PlayerbotAI;

// The door for a leap (PlayerbotAI::Face with the target's bearing plus offsetRad), as the class actions call it: true
// when the cast may go now, false while the natural turn runs (the caller waits)
class Unit;
bool NaturalTurnForCast(PlayerbotAI* botAI, Unit* target, float offsetRad);

// Whether a direction turn holds the bot's facing now (TurnDirectionHolds; false while Natural.Facing.Enable is 0):
// "set facing" is no use then
bool NaturalDirectionTurnHolds(PlayerbotAI* botAI);
// Whether a natural turn to this target is under way: "set facing" is no use then either. It would take every check
// until the flick ends, and the actions below it that need no facing would wait
bool NaturalTurnRunsTo(PlayerbotAI* botAI, Unit const* target);

#endif
