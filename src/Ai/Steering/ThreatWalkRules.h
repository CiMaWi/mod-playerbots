/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_THREATWALKRULES_H
#define _PLAYERBOT_THREATWALKRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "SteeringRules.h"

// A walk and a rest near a player the bot keeps away from (world PvP WP67a), without the game. A creature's answers
// (SteeringRules::Choose) do not fit a player: its reach is two to three times as wide, it goes where it likes, it is
// never taken and never waited out. So a walk goes round it while a way round is there, else it waits, and a bot whose
// PvP flag is down, which nobody may attack, goes past after a while, on the side away from it where the ground has
// room. One whose flag is up waits longer, for it can be attacked, but not for ever. Steering.cpp is the glue;
// tests/threat-walk-selftest.cpp walks whole ways with it
namespace SteeringRules
{
// Tuning values [E]
constexpr float THREAT_WAY_YARDS = 150.0f;           // the way looked along: past the widest reach seen from afar
constexpr float THREAT_NEARER_YARDS = 5.0f;          // a bot inside the reach may come this much nearer
constexpr std::uint32_t THREAT_PATIENCE_MS = 60000;  // held up this long, a bot with its flag down goes past ...
// ... and this long one with its flag up: the net under WP68, which gives the place up long before. While a player
// holds a walk its trip's clocks stand (TravelProgress::Owner::Steer), so nothing else ends the wait
constexpr std::uint32_t THREAT_PATIENCE_FLAGGED_MS = 180000;
// ... and at the contested place the bot came for, where enemies are what it expects: a look, then it goes in
constexpr std::uint32_t THREAT_PATIENCE_CONTEST_MS = 5000;
// The first two by this much shorter under the test constraint shortgiveup: long enough that the place is judged first
// (PvpPlace)
constexpr std::uint32_t THREAT_PATIENCE_SHORT = 6;
constexpr std::uint32_t THREAT_FREE_MS = 10000;   // this long with none in the way, and the next one counts anew
constexpr std::uint32_t THREAT_RETRY_MS = 30000;  // after a way round that failed the walk waits this long
constexpr std::uint32_t THREAT_NET_MS = 60000;    // the longest way round
constexpr std::uint32_t THREAT_STILL_MS = 5000;   // one that gains nothing this long has failed ...
constexpr float THREAT_GAIN_YARDS = 2.0f;         // ... a gain being this much
constexpr std::uint8_t THREAT_REPLANS_MAX = 5;    // one planned anew more often has failed
constexpr float THREAT_REST_YARDS = 10.0f;        // a rest is led this much out of the reach ...
constexpr float THREAT_REST_SIT_YARDS = 5.0f;     // ... and goes on from this much, not to stand at its edge
constexpr int THREAT_SAMPLES = 12;                // of ATTENTION_SECONDS, for one that moves
// How far outside the reach the pieces of a way round run, tried in turn: near it, or wider round several players or
// an obstacle. The first leaves room for the corner a walk cuts
constexpr std::array<float, 4> THREAT_SLACK_YARDS{5.0f, 15.0f, 30.0f, 45.0f};
// A walk that goes past them keeps this reach round them, and tries its pieces from the widest on: as far from them as
// the ground allows, and with no room for a piece straight on
constexpr float THREAT_PASS_YARDS = 2.0f;
constexpr std::array<float, 4> THREAT_PASS_SLACK_YARDS{15.0f, 10.0f, 6.0f, 3.0f};
constexpr std::uint8_t THREAT_PASS_REPLANS_MAX = 2;
// As many questions to the ground for the pieces in one look: a place where they all fail is no place for a way round
constexpr std::uint32_t THREAT_ASKS_MAX = 24;
constexpr std::size_t THREAT_ONWARD_MAX = 12;  // the waypoints after the walk's own end it looks on to (WayOn)

// How long threats have held the bot up, over all of them: a walk's waits and ways round, a rest's moves
struct ThreatStop
{
    bool on = false;
    std::uint32_t sinceMs = 0;
    std::uint32_t lastMs = 0;
    bool failed = false;  // a way round failed, at failedMs
    std::uint32_t failedMs = 0;
    std::uint8_t replans = 0;  // of the way round it walks
    bool passes = false;       // it waited long enough: it goes past
    bool flagged = false;      // ... and its flag was up already then
    std::uint32_t nearMs = 0;  // while it does: when one was last near
    bool straight = false;     // ... and a way past them on their far side failed: straight on
};

// A threat holds the bot up now. True once: from now on the bot goes past them. `shortened`: a test's patience.
// `contests`: it is at the contested place it came for
inline bool HoldsUp(ThreatStop& stop, bool ownFlag, std::uint32_t nowMs, bool shortened = false, bool contests = false)
{
    // Already past the wait: GoesPast says when that ends
    if (stop.passes)
        return false;
    if (stop.on && nowMs - stop.lastMs >= THREAT_FREE_MS)
        stop = ThreatStop{};
    if (!stop.on)
    {
        stop.on = true;
        stop.sinceMs = nowMs;
    }
    stop.lastMs = nowMs;
    std::uint32_t const patienceMs = contests ? THREAT_PATIENCE_CONTEST_MS
                                              : (ownFlag ? THREAT_PATIENCE_FLAGGED_MS : THREAT_PATIENCE_MS) /
                                                    (shortened ? THREAT_PATIENCE_SHORT : 1);
    if (nowMs - stop.sinceMs < patienceMs)
        return false;
    stop.passes = true;
    stop.flagged = ownFlag;
    stop.nearMs = nowMs;
    return true;
}

// Whether the bot goes past the threats: from HoldsUp until a flag that was down goes up (now it can be attacked: it
// waits anew), until a look shows nobody and the last near one is THREAT_FREE_MS ago, or until nobody asked for
// THREAT_PATIENCE_MS. The age is tested before a near one renews it: else an old pass would last beside the next threat
inline bool GoesPast(ThreatStop& stop, bool ownFlag, bool anyNear, std::uint32_t nowMs)
{
    if (!stop.passes)
        return false;
    if ((ownFlag && !stop.flagged) || nowMs - stop.nearMs >= (anyNear ? THREAT_PATIENCE_MS : THREAT_FREE_MS))
        stop = ThreatStop{};
    else if (anyNear)
        stop.nearMs = nowMs;
    return stop.passes;
}

inline bool MayRound(ThreatStop const& stop, std::uint32_t nowMs)
{
    return !stop.failed || nowMs - stop.failedMs >= THREAT_RETRY_MS;
}

// How near the bot on its way and the threat come over ATTENTION_SECONDS, both going on as they do now
inline float NearestSoon(Bot const& bot, Unit const& threat, Way const& way)
{
    Point const velocity = Velocity(threat);
    float nearest = std::numeric_limits<float>::max();
    for (int i = 0; i <= THREAT_SAMPLES; ++i)
    {
        float const seconds = ATTENTION_SECONDS * static_cast<float>(i) / static_cast<float>(THREAT_SAMPLES);
        Point const at = Add(Point{threat.x, threat.y}, Scale(velocity, seconds));
        nearest = std::min(nearest, Length(Sub(Ahead(way, bot.speed * seconds), at)));
    }
    return nearest;
}

// Where a threat stands to the bot's way
struct ThreatPlace
{
    bool onWay = false;   // the way comes into its reach, or deeper into it by more than THREAT_NEARER_YARDS
    bool soon = false;    // ... within ATTENTION_SECONDS
    bool inside = false;  // the bot is in its reach now
    bool end = false;     // the walk's own end lies in it
};

// One that stands: all of the way. One that moves: ATTENTION_SECONDS, for where it will be later nobody knows; so an
// enemy that walks ahead on the same road, or away, is not in the way
inline ThreatPlace PlaceOf(Bot const& bot, Unit const& threat, Way const& way)
{
    ThreatPlace place;
    Point centre;
    float radius = 0.0f;
    if (!IsThreat(threat) || way.count < 2 || !KeepOutOf(threat, bot.petYards, centre, radius))
        return place;
    float const yards = Length(Sub(centre, Point{bot.x, bot.y}));
    place.inside = yards < radius;
    float const nearest = place.inside ? yards - THREAT_NEARER_YARDS : radius;
    bool const stands = !threat.moving || threat.allowedSpeed <= 0.0f;
    place.soon = NearestSoon(bot, threat, way) < nearest;
    place.onWay = place.soon || (stands && FromWay(way, centre, centre) < nearest);
    place.end = place.onWay && !way.cut && Length(Sub(way.points[way.count - 1], centre)) < nearest;
    return place;
}

// The walk's way on past its own end, for a trip whose next waypoint is near or in the reach: the waypoints after it
inline Way WayOn(Way way, Point const* onward, std::size_t count, float longest = THREAT_WAY_YARDS)
{
    if (way.cut || !way.count || !count)
        return way;
    std::array<Point, WAY_POINTS> path{};
    std::size_t points = 0;
    for (std::size_t i = 1; i < way.count; ++i)
        path[points++] = way.points[i];
    for (std::size_t i = 0; i < count && points < path.size(); ++i)
        path[points++] = onward[i];
    return WayOf(way.points[0], path.data(), points, way.fresh, longest);
}

// The part of a long way that the creatures' choice looks along
inline Way NearPart(Way const& way)
{
    if (way.count < 2)
        return way;
    Way part = WayOf(way.points[0], way.points.data() + 1, way.count - 1, way.fresh);
    part.cut = part.cut || way.cut;
    return part;
}

// Any threat of the near picture in the way
inline bool AnyInWay(Bot const& bot, Unit const* units, std::size_t unitCount, Way const& way)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
        if (PlaceOf(bot, units[u], way).onWay)
            return true;
    return false;
}

// A place in a threat's reach
inline bool Covers(Unit const& threat, Point at, float petYards)
{
    Point centre;
    float radius = 0.0f;
    return IsThreat(threat) && KeepOutOf(threat, petYards, centre, radius) && Length(Sub(at, centre)) < radius;
}

inline bool InThreatReach(Point at, Met const* met, std::size_t metCount, float petYards)
{
    for (std::size_t i = 0; i < metCount; ++i)
        if (Covers(met[i].unit, at, petYards))
            return true;
    return false;
}

// What the walk does about the threats among its met units, beside Choose's answers for the creatures (out.each in the
// same order; Settle over both). `way`: as far as THREAT_WAY_YARDS on to the walk's own end. Round one that stands by
// the two straight pieces a creature is gone round by (WayPast), as soon as it is seen in the way; round one that
// moves, or with no such pieces, by the layer's own steps where they gain ground, once it is near. Else a wait, once
// it is near: also for a walk whose own end lies in the reach, after a way round that failed, and for a bot in the
// reach, which the wait's keep-outs lead out of it first. A bot that goes past them (`stop`; their reach is
// THREAT_PASS_YARDS then) takes the widest two pieces the ground has room for, and with none its own way: it waits no
// more. No creature in the reach is attacked meanwhile. `ground`: as Choose's
template <typename PieceGround>
void AnswerThreats(WalkIn const& in, Way const& way, ThreatStop const& stop, WalkOut& out, PieceGround&& ground)
{
    std::array<ThreatPlace, UNITS_MAX> places{};
    std::size_t const unitCount = in.units ? in.unitCount : 0;
    bool any = false;
    bool probe = false;
    bool blocked = stop.passes ? stop.straight : !MayRound(stop, in.nowMs);
    for (std::size_t i = 0; i < out.count; ++i)
    {
        Point const at{in.met[i].unit.x, in.met[i].unit.y};
        if (out.each[i].answer == WalkAnswer::Attack && InThreatReach(at, in.met, out.count, in.bot.petYards))
            out.each[i].answer = WalkAnswer::Nothing;
        places[i] = PlaceOf(in.bot, in.met[i].unit, way);
        any = any || places[i].onWay;
        blocked = blocked || (places[i].onWay && (places[i].end || places[i].inside));
    }
    if (!any)
        return;
    std::array<PastEnds, UNITS_MAX> beyond{};
    for (std::size_t i = 0; i < out.count; ++i)
    {
        Unit const& threat = in.met[i].unit;
        WalkChoice& choice = out.each[i];
        if (!places[i].onWay)
            continue;
        choice.onWay = true;
        choice.why = WalkWhy::Threat;
        choice.destination = places[i].end && !stop.passes;
        choice.answer = places[i].soon && !stop.passes ? WalkAnswer::Wait : WalkAnswer::Nothing;
        probe = probe || (!blocked && places[i].soon && !stop.passes);
        if (!blocked && !threat.moving)
            PastPoints(way, threat, in.units, unitCount, in.met, out.count, in.bot.petYards, beyond[i]);
    }
    std::array<float, 4> const& slacks = stop.passes ? THREAT_PASS_SLACK_YARDS : THREAT_SLACK_YARDS;
    std::size_t cheapest = UNITS_MAX;
    std::uint32_t asks = 0;
    for (std::size_t s = 0; s < slacks.size() && cheapest == UNITS_MAX; ++s)
        for (std::size_t i = 0; i < out.count && asks < THREAT_ASKS_MAX; ++i)
        {
            if (!beyond[i].count)
                continue;
            PastWay const past =
                WayPast(in.bot, beyond[i], in.met[i].unit, in.units, unitCount, in.met, out.count, ground, slacks[s]);
            asks += past.groundTests;
            if (past.found && (cheapest == UNITS_MAX || past.seconds < out.each[cheapest].past.seconds))
            {
                out.each[i].past = past;
                cheapest = i;
            }
        }
    // The pieces keep out of every threat's reach: one way round is all of theirs
    if (cheapest < UNITS_MAX)
    {
        for (std::size_t i = 0; i < out.count; ++i)
            if (places[i].onWay)
                out.each[i].answer = i == cheapest ? WalkAnswer::Round : WalkAnswer::Nothing;
        return;
    }
    if (!probe)
        return;
    Point const point = WalkPoint(way, in.units, unitCount, in.met, out.count, in.bot.petYards);
    if (InKeepOut(point, in.units, unitCount, in.met, out.count, in.bot.petYards))
        return;
    WalkIn seen = in;
    seen.way = way;
    out.point = point;
    out.probed = true;
    out.gains = Probe(seen, point, out.probe, ground);
    for (std::size_t i = 0; out.gains && i < out.count; ++i)
        if (out.each[i].why == WalkWhy::Threat && out.each[i].answer == WalkAnswer::Wait)
            out.each[i].answer = WalkAnswer::Round;
}

// The bot's one answer (Settle) is about its threats: a way round leads with one, or one is waited for
inline bool ThreatLeads(WalkOut const& out)
{
    bool const round = out.answer == WalkAnswer::Round;
    if (!round && out.answer != WalkAnswer::Wait)
        return false;
    for (std::size_t i = 0; i < out.count; ++i)
        if (out.each[i].why == WalkWhy::Threat && out.each[i].answer == out.answer &&
            (!round || out.each[i].id == out.lead))
            return true;
    return false;
}

// What is left of the way round comes into a threat's reach by more than THREAT_NEARER_YARDS, or into a creature's: the
// threat moved, or somebody else came in sight
inline bool RoundClosed(Bot const& bot, Unit const* units, std::size_t unitCount, WalkPast const& past)
{
    if (!past.on || past.piece >= 2)
        return false;
    Point const from{bot.x, bot.y};
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        Point centre;
        float radius = 0.0f;
        if (!KeepOutOf(units[u], bot.petYards, centre, radius))
            continue;
        if (IsThreat(units[u]))
            radius -= THREAT_NEARER_YARDS;
        // Inside already: the keep-out leads the bot out, and the way round goes on
        if (Length(Sub(centre, from)) < radius)
            continue;
        Point const later = Add(centre, Scale(Velocity(units[u]), ATTENTION_SECONDS));
        if (PieceToPiece(from, past.piece == 0 ? past.side : past.to, centre, later) < radius ||
            (past.piece == 0 && PieceToPiece(past.side, past.to, centre, later) < radius))
            return true;
    }
    return false;
}

// Whether a way round still gains on where it goes
struct RoundGain
{
    bool on = false;
    Point aim;
    float best = 0.0f;
    std::uint32_t bestMs = 0;
};

inline bool Gains(RoundGain& gain, Point bot, Point aim, std::uint32_t nowMs)
{
    float const yards = Length(Sub(aim, bot));
    if (!gain.on || Length(Sub(aim, gain.aim)) > 1.0f || yards <= gain.best - THREAT_GAIN_YARDS)
        gain = {true, aim, yards, nowMs};
    return nowMs - gain.bestMs < THREAT_STILL_MS;
}

// A way round a threat at each step. Closed plans it anew from here; so does Dry, where the kept way ends in the reach
// now: one that was cut is ordered anew first. Spent and Net have failed (NoteRound). `rest`: of the kept way
inline WalkKeep KeepRound(Bot const& bot, Way const& rest, Unit const* units, std::size_t unitCount, Met const* met,
                          std::size_t metCount, bool inFight, std::uint32_t steeredMs, WalkPast const& past,
                          RoundGain& gain, std::uint32_t nowMs)
{
    if (inFight)
        return WalkKeep::Fight;
    if (!rest.count || (!AnyInWay(bot, units, unitCount, rest) && Withdraws(rest, met, metCount, bot.petYards)))
        return WalkKeep::Clear;
    bool const pieces = past.on && past.piece < 2;
    Point const aim = !pieces ? rest.points[rest.count - 1] : past.piece == 0 ? past.side : past.to;
    bool const gains = Gains(gain, Point{bot.x, bot.y}, aim, nowMs);
    if (past.on && (!pieces || !gains || RoundClosed(bot, units, unitCount, past)))
        return WalkKeep::Closed;
    if (!gains)
        return WalkKeep::Spent;
    if (!past.on && RunsDry(rest, units, unitCount, met, metCount, bot.petYards))
        return WalkKeep::Dry;
    return steeredMs >= THREAT_NET_MS ? WalkKeep::Net : WalkKeep::Renew;
}

// PastAim for a way round a threat: a bot's step is ORDER_SECONDS long, and a corner nearer than that is reached
inline Point RoundAim(WalkPast& past, Bot const& bot, Point ahead)
{
    return PastAim(past, Point{bot.x, bot.y}, ahead, std::max(WAY_POINT_YARDS, bot.speed * ORDER_SECONDS));
}

// How far along the way its nearest place to a point lies
inline float AlongTo(Way const& way, Point at)
{
    float along = 0.0f;
    float length = 0.0f;
    float best = std::numeric_limits<float>::max();
    for (std::size_t i = 1; i < way.count; ++i)
    {
        Point const d = Sub(way.points[i], way.points[i - 1]);
        float const piece = Length(d);
        float const t =
            piece > 0.0f ? std::clamp(Dot(Sub(at, way.points[i - 1]), d) / (piece * piece), 0.0f, 1.0f) : 0.0f;
        float const yards = Length(Sub(at, Add(way.points[i - 1], Scale(d, t))));
        if (yards < best)
        {
            best = yards;
            along = length + t * piece;
        }
        length += piece;
    }
    return along;
}

// Whether a waypoint of the kept way lies behind a bot that went round: its walk does not go back for it
inline bool LeftBehind(Way const& kept, Point bot, Point waypoint)
{
    if (kept.count < 2 || FromWay(kept, waypoint, waypoint) > WAY_POINT_YARDS)
        return false;
    return AlongTo(kept, waypoint) < AlongTo(kept, bot);
}

// What the way round's end means for the next one
inline void NoteRound(ThreatStop& stop, WalkKeep keep, std::uint32_t nowMs)
{
    if (keep == WalkKeep::Renew)
        return;
    std::uint8_t const most = stop.passes ? THREAT_PASS_REPLANS_MAX : THREAT_REPLANS_MAX;
    bool const again = (keep == WalkKeep::Closed || keep == WalkKeep::Dry) && ++stop.replans <= most;
    if (again)
        return;
    stop.replans = 0;
    if (keep == WalkKeep::Clear || keep == WalkKeep::Fight)
        return;
    stop.failed = true;
    stop.failedMs = nowMs;
    stop.straight = stop.passes;
}

// Where the bot waits. One that stands or goes away: where the wait began (`from`). One that comes on so that its reach
// passes over that place: off its way, on the side the bot stands on, so the bot steps aside and does not run ahead of
// it. The keep-outs outrank the place
inline Point WaitSpot(Point from, Point bot, Unit const* units, std::size_t unitCount, float petYards)
{
    float nearest = std::numeric_limits<float>::max();
    Point spot = from;
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        Point centre;
        float radius = 0.0f;
        Point const velocity = Velocity(units[u]);
        float const speed = Length(velocity);
        if (!IsThreat(units[u]) || speed <= 0.0f || !KeepOutOf(units[u], petYards, centre, radius))
            continue;
        Point const ahead = Scale(velocity, 1.0f / speed);
        Point const toBot = Sub(bot, centre);
        float const yards = Length(toBot);
        float const side = CrossOf(ahead, toBot);
        if (Dot(ahead, toBot) <= 0.0f || std::fabs(side) >= radius + THREAT_NEARER_YARDS || yards >= nearest)
            continue;
        nearest = yards;
        Point const across = side >= 0.0f ? Point{-ahead.y, ahead.x} : Point{ahead.y, -ahead.x};
        spot = Add(bot, Scale(across, radius + THREAT_NEARER_YARDS - std::fabs(side)));
    }
    return spot;
}

// Whether somebody is near a bot that rests where it is (RecoveryNear): a player it keeps away from, and with
// `creatures` (a recovery) one of those; an ordinary rest is not moved by a creature. `led`: the layer leads the bot
// off already, its threats' reach wider by THREAT_REST_YARDS
inline bool AnyRestNear(Watcher const& bot, Unit const* units, std::size_t unitCount, bool creatures, bool led)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        Unit unit = units[u];
        bool const threat = IsThreat(unit);
        if (threat && led)
            unit.aggroReach = std::max(0.0f, unit.aggroReach - THREAT_REST_YARDS + THREAT_REST_SIT_YARDS);
        if ((threat || creatures) && RecoveryNear(bot, unit))
            return true;
    }
    return false;
}
}  // namespace SteeringRules

#endif
