/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_THREATWALKRULES_H
#define _PLAYERBOT_THREATWALKRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "SteeringRules.h"

// A walk and a rest near a player the bot keeps away from (world PvP WP67a), without the game: how long one holds the
// bot up before it goes past, which places lie in its reach, where a wait stands and when a rest moves. The way round
// it is the walk's own (WalkChoiceRules.h, `players`). A player is never taken: a bot whose PvP flag is down, which
// nobody may attack, goes past after a while; one whose flag is up waits longer, for it can be attacked, but not for
// ever. Steering.cpp is the glue, tests/threat-walk-selftest.cpp the check
namespace SteeringRules
{
// Tuning values [E]
constexpr float THREAT_NEARER_YARDS = 5.0f;          // a bot inside the reach may come this much nearer
constexpr float THREAT_WAY_YARDS = 150.0f;           // the way kept for a trip's waypoints on it (WayOn)
constexpr std::size_t THREAT_ONWARD_MAX = 12;        // ... and as many of them after the walk's own end
constexpr std::uint32_t THREAT_PATIENCE_MS = 60000;  // held up this long, a bot with its flag down goes past ...
// ... and this long one with its flag up: the net under WP68, which gives the place up long before. While a player
// holds a walk its trip's clocks stand (TravelProgress::Owner::Steer), so nothing else ends the wait
constexpr std::uint32_t THREAT_PATIENCE_FLAGGED_MS = 180000;
// ... and at the contested place the bot came for, where enemies are what it expects: a look, then it goes in
constexpr std::uint32_t THREAT_PATIENCE_CONTEST_MS = 5000;
// The first two by this much shorter under the test constraint shortgiveup: long enough that the place is judged first
// (PvpPlace)
constexpr std::uint32_t THREAT_PATIENCE_SHORT = 6;
constexpr std::uint32_t THREAT_FREE_MS = 10000;  // this long with none in the way, and the next one counts anew
constexpr std::size_t THREATS_KNOWN_MAX = 8;     // as many as the look gives (WorldPvp::THREATS_NEAR_MAX)
constexpr float THREAT_REST_YARDS = 10.0f;       // a rest is led this much out of the reach ...
constexpr float THREAT_REST_SIT_YARDS = 5.0f;    // ... and goes on from this much, not to stand at its edge
// AZ20b: a stand is led this much out of a strong creature's reach: enough that one that comes on at a walk leaves the
// bot in peace for some seconds
constexpr float STRONG_LEAD_YARDS = 15.0f;
constexpr float STRONG_NEAR_YARDS = 70.0f;  // ... with the near picture that wide while it is led, not to lose it
// ... and a creature that walks climbs at most this much of what lies between: its height now is no shelter from one
// that comes down the hillside, whose band (AT.5) lets it strike at the moment it has come down
constexpr float STRONG_CLIMB = 0.5f;
// The reach a player keeps once the bot goes past it: a road within 3 yd of that (WayRoundRules::MEET_YARDS) is left
// for the far side, and with no room beside it the bot goes straight on
constexpr float THREAT_PASS_YARDS = 5.0f;

// How long threats have held the bot up, over all of them: a walk's waits and ways round, a rest's moves
struct ThreatStop
{
    bool on = false;
    std::uint32_t sinceMs = 0;
    std::uint32_t lastMs = 0;
    bool passes = false;       // it waited long enough: it goes past
    bool flagged = false;      // ... and its flag was up already then
    std::uint32_t nearMs = 0;  // while it does: when one was last near
    bool straight = false;     // ... and no way past them led on: straight on, without a circle for them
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

// A place in a threat's reach
inline bool Covers(Unit const& threat, Point at, float petYards)
{
    Point centre;
    float radius = 0.0f;
    return IsThreat(threat) && KeepOutOf(threat, petYards, centre, radius) && Length(Sub(at, centre)) < radius;
}

// The one bar before a fight: no creature in the reach of a player the bot keeps away from is chosen
inline bool InThreatReach(Point at, Unit const* units, std::size_t unitCount, float petYards)
{
    for (std::size_t i = 0; i < unitCount; ++i)
        if (Covers(units[i], at, petYards))
            return true;
    return false;
}

// The walk still counts a player that the near picture no longer gives: the way round it led the bot out of the look
// for players (`lookYards`, WorldPvp::THREAT_LOOK_YARDS). It is where it was last, for as long as the count of the time
// held up lasts without one; let go at once it would call the bot back to what it goes round. One that was gone nearer
// is gone. Asked while the walk source holds and the bot does not go past
inline bool StaysKnown(Point last, Point bot, float lookYards, std::uint32_t goneMs)
{
#ifdef STEERING_RULES_MUTANTS
    if (mutant == Mutant::ThreatLetGo)
        return false;
#endif
    return Length(Sub(last, bot)) >= lookYards && goneMs < THREAT_FREE_MS;
}

// A player as the look gave it last
struct ThreatSeen
{
    Unit unit;
    std::uint32_t seenMs = 0;
};

// The way on past the walk's own end, for a trip whose next waypoints the way round a player leaves behind
// (LeftBehind): `onward` is those waypoints, `longest` the yards kept
inline Way WayOn(Way const& way, Point const* onward, std::size_t count, float longest = THREAT_WAY_YARDS)
{
    Way out;
    if (!way.count)
        return out;
    out.points[out.count++] = way.points[0];
    float left = longest;
    for (std::size_t i = 1; i < way.count + count && out.count < WAY_POINTS; ++i)
    {
        Point const from = out.points[out.count - 1];
        Point const to = Sub(i < way.count ? way.points[i] : onward[i - way.count], from);
        float const piece = Length(to);
        if (piece >= left)
        {
            out.points[out.count++] = Add(from, Scale(to, piece > 0.0f ? left / piece : 0.0f));
            break;
        }
        left -= piece;
        out.points[out.count++] = Add(from, to);
    }
    return out;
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

// Whether the reach of a unit that comes on passes over the bot (no nearer than `yards`), and where the bot is off its
// way: `spot`, on the side the bot stands on
inline bool StepsAside(Unit const& unit, Point bot, float petYards, Point& spot, float& yards)
{
    Point centre;
    float radius = 0.0f;
    Point const velocity = Velocity(unit);
    float const speed = Length(velocity);
    if (speed <= 0.0f || !KeepOutOf(unit, petYards, centre, radius))
        return false;
    Point const ahead = Scale(velocity, 1.0f / speed);
    Point const toBot = Sub(bot, centre);
    float const off = Length(toBot);
    float const side = CrossOf(ahead, toBot);
    if (Dot(ahead, toBot) <= 0.0f || std::fabs(side) >= radius + THREAT_NEARER_YARDS || off >= yards)
        return false;
    yards = off;
    Point const across = side >= 0.0f ? Point{-ahead.y, ahead.x} : Point{ahead.y, -ahead.x};
    spot = Add(bot, Scale(across, radius + THREAT_NEARER_YARDS - std::fabs(side)));
    return true;
}

// Where the bot waits. One that stands or goes away: where the wait began (`from`). One that comes on so that its reach
// passes over that place: off its way, on the side the bot stands on, so the bot steps aside and does not run ahead of
// it. The keep-outs outrank the place
inline Point WaitSpot(Point from, Point bot, Unit const* units, std::size_t unitCount, float petYards)
{
    float nearest = std::numeric_limits<float>::max();
    Point spot = from;
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
        if (IsThreat(units[u]))
            StepsAside(units[u], bot, petYards, spot, nearest);
    return spot;
}

// AZ20b: where a bot goes that the ground stopped on its way off `cause`: out of the way of that creature, else nowhere
inline Point StrongSpot(Point bot, Unit const* units, std::size_t unitCount, std::uint64_t cause, float petYards)
{
    float nearest = std::numeric_limits<float>::max();
    Point spot = bot;
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
        if (units[u].id == cause)
            StepsAside(units[u], bot, petYards, spot, nearest);
    return spot;
}

// AZ20b, BA15: whether the watch begins a stay that leads a bot off `cause`, 0 for none. `nearsEdge`: a follower near
// a vessel's edge stays with its leader; it walks the map's transports, so it is asked last
template <typename Edge>
bool StayBegins(std::uint64_t cause, Edge&& nearsEdge)
{
    return cause && !nearsEdge();
}

// Whether somebody is near a bot that rests where it is (RecoveryNear): a player it keeps away from, and with
// `creatures` (a recovery) one of those; an ordinary rest is moved by no creature but StrongNear's. `led`: the layer
// leads the bot off already, its threats' reach wider by THREAT_REST_YARDS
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

// AZ20b: how much wider than its reach a creature counts for a bot it leads off. Its way ahead (ATTENTION_SECONDS) is
// in it whichever way it turns: a bend of its path, or one yard gained, would end the stay for the next look to begin
// it anew. STRONG_LEAD_YARDS beyond that the stay ends
inline float StrongHoldYards(Unit const& unit)
{
    return STRONG_LEAD_YARDS + (unit.moving ? unit.allowedSpeed * ATTENTION_SECONDS : 0.0f);
}

// AZ20b: a bot outside a fight does not stay where a creature it would leave as `strong` comes within reach. The id of
// one that does (RecoveryNear), 0: none. `strong`: the target judgement, asked only of a creature that near. It must
// move: beside one that stood there already the bot went by its own choice, and led off it would only come back.
// `known`: the creature that led the bot off last (0: none), of which it knows that it comes, also behind a hill.
// `led`: it leads the bot off now, and then one that stopped counts too, and the stay ends farther off than it begins.
// `aside`: the ground stopped the bot (StrongSpot): then one that stopped ends the stay, for the bot gets no farther
// off
template <typename Strong>
inline std::uint64_t StrongNear(Watcher const& bot, Unit const* units, std::size_t unitCount, std::uint64_t known,
                                bool led, bool aside, Strong&& strong)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        Unit unit = units[u];
        bool comes = unit.moving || (led && !aside);
        bool sees = known && unit.id == known;
        bool holds = led && unit.aggroReach > 0.0f;
        bool climbs = comes;
#ifdef STEERING_RULES_MUTANTS
        sees = sees && mutant != Mutant::StandForgets;
        climbs = climbs && mutant != Mutant::StandTrustsHeight;
        holds = holds && mutant != Mutant::StandEndsAtEdge;
        comes = comes || mutant == Mutant::StandLeavesStill;
        if (mutant == Mutant::StandLeavesAny && !unit.player && comes && RecoveryNear(bot, unit))
            return unit.id;
#endif
        unit.inSight = unit.inSight || sees;
        if (climbs)
            unit.heightToBot -= STRONG_CLIMB * Length(Sub(KeepOutAnchor(unit), Point{bot.x, bot.y}));
        if (holds)
            unit.aggroReach += aside ? THREAT_REST_SIT_YARDS : StrongHoldYards(unit);
        if (!unit.player && comes && RecoveryNear(bot, unit) && strong(unit))
            return unit.id;
    }
    return 0;
}

// ... and where it leads the bot: out of the reach of `cause` by more than what ends the stay, seen or not, whatever
// its height. On the near picture the layer's step is about to read. `aside`: the ground stopped the bot, and it goes
// aside (StrongSpot): then the creature's own reach alone keeps it out, for inside the wider one it may only go
// straight away
inline void LeadOffStrong(Unit* units, std::size_t unitCount, std::uint64_t cause, bool aside)
{
    for (std::size_t u = 0; u < unitCount && u < UNITS_MAX; ++u)
    {
        if (units[u].id != cause || units[u].aggroReach <= 0.0f)
            continue;
        if (!aside)
            units[u].aggroReach += StrongHoldYards(units[u]) + THREAT_REST_YARDS - THREAT_REST_SIT_YARDS;
        units[u].inSight = true;
        units[u].heightToBot = 0.0f;
    }
}
}  // namespace SteeringRules

#endif
