/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DEADRULES_H
#define _PLAYERBOT_DEADRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "EscapeRules.h"
#include "PictureRules.h"
#include "PlaceRules.h"
#include "WorthRules.h"

// The rule of the dead; part of AwarenessRules.h
namespace AwarenessRules
{
// AW8: the rule of the dead (INTERFACE.md §3.4). How far from the corpse a leader counts (the core's reclaim radius
// of 39 yd less 5; less ARRIVE_YARDS the search's radius); tuning values: where a ghost starts to judge, when it
// stands at a point, the wait without a clear point, the bound of one return, the death in a row that takes the healer.
// AW30b: a search for the spirit healer that finds none counts as the grave's (graveWithoutHealer) only within
// GRAVE_SEARCH_YARDS of its point: the search is made around the ghost, which sees the grave from 100 yd off
constexpr float RISE_YARDS = 34.0f;
constexpr float GHOST_LOOK_YARDS = 60.0f;
constexpr float ARRIVE_YARDS = 3.0f;
constexpr float GRAVE_SEARCH_YARDS = 20.0f;
constexpr float RECLAIM_YARDS = 39.0f;  // the core's CORPSE_RECLAIM_RADIUS (DeadReturn.cpp asserts it)
constexpr std::uint32_t UNCLEAR_WAIT_SECONDS = 30;
// World PvP WP61: the same wait where only enemy players keep every point near the corpse from being clear [E]. Longer
// than a flag lasts after the wish has gone (PvpFlag.cpp asserts it), for once the ghost's own flag is down their reach
// is shorter; a test's shortgiveup shortens it
constexpr std::uint32_t PLAYER_WAIT_SECONDS = 330;
constexpr std::uint32_t PLAYER_WAIT_SHORT = 12;
// AW50: how long a ghost keeps its waiting point before a better one may replace it (MovesOn; tuning: half the wait,
// so within it the point changes at most once after the first choice)
constexpr std::uint32_t POINT_HOLD_SECONDS = 15;
constexpr std::uint32_t GHOST_BOUND_SECONDS = 600;
constexpr std::uint32_t ROW_HEALER_AT = 3;
// AW33b: a walk of the dead that comes less than WALK_PROGRESS_YARDS nearer its target within WALK_PROGRESS_SECONDS
// counts as one that cannot start (walkStalled; tuning: a ghost runs about 630 yd in a minute)
constexpr std::uint32_t WALK_PROGRESS_SECONDS = 60;
constexpr float WALK_PROGRESS_YARDS = 30.0f;
// AW38a: the death in a row at a corpse in deadly ground that takes the healer where its grave's ground is not deadly;
// the health the core's reclaim gives (ResurrectPlayer(0.5f)), at which a bot holds a point on a closed healer's way
constexpr std::uint32_t ROW_DEADLY_AT = 2;
constexpr float RISE_HEALTH_PCT = 50.0f;
// AS.64 (filling in AS.60): how long a ghost whose healer's way the grave's deadly ground closed waits for a clear
// point, on the wait's own clock (unclearSeconds); then it chooses once between its body and the healer (tuning: the
// user's "about one minute")
constexpr std::uint32_t GRAVE_DANGER_WAIT_SECONDS = 60;
static_assert(GRAVE_DANGER_WAIT_SECONDS >= UNCLEAR_WAIT_SECONDS, "the danger wait ends after the wait for a point");

// What the rule knows of a dead bot (INTERFACE.md §3.4, the table of facts)
struct DeadFacts
{
    bool inBattleground = false;
    bool released = true;            // a ghost, not a body
    std::uint32_t ghostSeconds = 0;  // the smaller of the seconds since the death and since the login
    bool corpseHere = true;          // a corpse on the ghost's map
    float corpseYards = 0.0f;
    bool reclaimHere = false;          // the core's distance test of a reclaim passes here
    std::uint32_t deathsInRow = 1;     // 1 for a first death
    bool ownedByPlayer = false;        // the bot's master is a real player
    bool leaderAtCorpse = false;       // the living leader stands within RISE_YARDS of the corpse
    bool atLeader = false;             // within spell distance of it
    bool leaderDown = false;           // the real player leading the bot lies dead near it
    PointAnswer own;                   // the ghost's own place; filled within GHOST_LOOK_YARDS of the corpse
    SafePoint best;                    // the search around the corpse; filled within GHOST_LOOK_YARDS
    bool atBest = false;               // within ARRIVE_YARDS of best
    std::uint32_t unclearSeconds = 0;  // since the first look without a clear point, 0 for none
    std::uint32_t playerWaitSeconds = PLAYER_WAIT_SECONDS;
    bool corpseWalkFailed = false;  // the walk to the corpse or the point could not start this tick
    bool healerChosen = false;      // this death already took the healer's way
    bool dangerHealer = false;      // AS.64: and took it at the danger wait's end (the memo's cause grave_danger)
    bool boundTaken = false;        // AW50: this death already took the bound's steps where no way was left
    bool lookedAround = false;      // AW50: a look of this death had every candidate in view or was made at the corpse
    bool winnerRises = false;       // AW50, Addendum 3: this look's search found a point to rise at now (WinnerRises)
    bool graveKnown = true;
    bool atGravePoint = false;  // AW33b: within GRAVE_SEARCH_YARDS of the grave's point (planar), where it revives
    bool healerInRange = false;
    bool graveWithoutHealer = false;  // this death's ghost stood at its grave and a search there found no healer
    bool graveWalkFailed = false;
    bool teleportSeen = false;  // a real player would see a teleport to the grave
    // AW38a: the corpse's ground for the bot healthy (Quiet without a corpse here) and the ground of the grave the
    // facts describe for the bot as that revive leaves it (sick, or at half health where the resurrection is granted)
    Ground corpseGround = Ground::Quiet;
    Ground graveGround = Ground::Quiet;
    double worth = WORTH_START;  // AW55: the worth it fights with (Self::worth), the rise's line (RiseLine)
};

// The steps: none; the corpse's way; the healer's way; the bound's
enum class DeadAct : std::uint8_t
{
    None,
    WalkCorpse,
    WalkPoint,
    Wait,
    Rise,
    WalkGrave,
    WaitGrave,
    HealerRevive,
    TeleportGrave,
    ReviveGrave,
    ReviveHere,
    Count
};

enum class DeadReason : std::uint8_t
{
    None,
    Clear,
    ReachedOne,
    Leader,
    Player,
    LeaderDown,
    NoClearPoint,
    CorpseAway,
    CorpseRunsExhausted,
    CorpseCamped,
    NoPath,
    NoGrave,
    NoHealer,
    Seen,
    WaitEnded,
    DeadlyGround,  // AW38a: a second death in a row at a corpse in deadly ground takes the healer
    GraveDanger,   // AW38a: the wait of a healer's way closed by the grave's deadly ground
    ReachedHolds,  // AW38a: the rise on a closed healer's way where the bot holds what reaches the point
    NoWay,         // AW50: the bound's steps before the bound, where no way is left (NoWayLeft) and from then on
    Count
};

struct DeadStep
{
    DeadAct act = DeadAct::None;
    DeadReason reason = DeadReason::None;
};

constexpr bool operator==(DeadStep const& a, DeadStep const& b) { return a.act == b.act && a.reason == b.reason; }

constexpr char const* Word(DeadAct act)
{
    switch (act)
    {
        case DeadAct::None:
            return "none";
        case DeadAct::WalkCorpse:
            return "walk_corpse";
        case DeadAct::WalkPoint:
            return "walk_point";
        case DeadAct::Wait:
            return "wait";
        case DeadAct::Rise:
            return "rise";
        case DeadAct::WalkGrave:
            return "walk_grave";
        case DeadAct::WaitGrave:
            return "wait_grave";
        case DeadAct::HealerRevive:
            return "healer_revive";
        case DeadAct::TeleportGrave:
            return "teleport_grave";
        case DeadAct::ReviveGrave:
            return "revive_grave";
        case DeadAct::ReviveHere:
            return "revive_here";
        default:
            return "?";
    }
}

constexpr char const* Word(DeadReason reason)
{
    switch (reason)
    {
        case DeadReason::None:
            return "none";
        case DeadReason::Clear:
            return "clear";
        case DeadReason::ReachedOne:
            return "reached_one";
        case DeadReason::Leader:
            return "leader";
        case DeadReason::Player:
            return "player";
        case DeadReason::LeaderDown:
            return "leader_down";
        case DeadReason::NoClearPoint:
            return "no_clear_point";
        case DeadReason::CorpseAway:
            return "corpse_away";
        case DeadReason::CorpseRunsExhausted:
            return "corpse_runs_exhausted";
        case DeadReason::CorpseCamped:
            return "corpse_camped";
        case DeadReason::NoPath:
            return "no_path";
        case DeadReason::NoGrave:
            return "no_grave";
        case DeadReason::NoHealer:
            return "no_healer";
        case DeadReason::Seen:
            return "seen";
        case DeadReason::WaitEnded:
            return "wait_ended";
        case DeadReason::DeadlyGround:
            return "deadly_ground";
        case DeadReason::GraveDanger:
            return "grave_danger";
        case DeadReason::ReachedHolds:
            return "reached_holds";
        case DeadReason::NoWay:
            return "no_way";
        default:
            return "?";
    }
}

// AW55 (AW.41, INTERFACE.md §3.9): the rise's one line, for every way and every bot. The bot's own worth W at the
// health it rises with (RISE_HEALTH_PCT) less the take's RESERVE: W x sqrt(0.5 - 1/3) = 0.41 W (0.82 at the start
// worth 2.0, 1.02 at 2.5, 0.51 at the floor)
inline std::uint32_t RiseLine(double worth) { return StrengthKept(worth, 0, RISE_HEALTH_PCT, RESERVE); }

// In view, at least one unit reaches the point and their weight is within the rise's line: what the ghost rises
// beside after the wait (line 8), on an open or a closed way, a player's bot alike. WP66: never beside a player the bot
// keeps away from, however weak
inline bool TakeableAtRise(PointAnswer const& answer, double worth)
{
    return answer.inView && answer.reaching > 0 && !answer.players && answer.weight <= RiseLine(worth);
}

// AS.64: at the danger wait's end the body is the less bad of two deadly places where the bot, rising at half health,
// outlives what reaches the point by its own worth: the point in view and its weight below W x sqrt(0.5), the take's
// test at the rise's health without the reserve (1.41 at the start worth: one ordinary creature up to a level above).
// WP61: nor here beside a player the bot keeps away from
inline bool SurvivesAtRise(PointAnswer const& answer, double worth)
{
    return answer.inView && !answer.players && answer.weight < Strength(worth, 0, RISE_HEALTH_PCT);
}

// A step of the corpse's way; of the healer's way (a step of the bound has the reason wait_ended); a revive
constexpr bool CorpseWay(DeadAct act)
{
    return act == DeadAct::WalkCorpse || act == DeadAct::WalkPoint || act == DeadAct::Wait || act == DeadAct::Rise;
}

constexpr bool HealerWay(DeadAct act)
{
    return act == DeadAct::WalkGrave || act == DeadAct::WaitGrave || act == DeadAct::HealerRevive ||
           act == DeadAct::TeleportGrave;
}

constexpr bool Revives(DeadAct act)
{
    return act == DeadAct::HealerRevive || act == DeadAct::ReviveGrave || act == DeadAct::ReviveHere;
}

// The step that sets the memo's healerChosen (rule line 3): a step of the healer's way, not of the bound (AW50: nor of
// the bound taken where no way is left)
constexpr bool ChoosesHealer(DeadStep const& step)
{
    return HealerWay(step.act) && step.reason != DeadReason::WaitEnded && step.reason != DeadReason::NoWay;
}

// AW38a: a closed healer's way (the corpse lies here and its grave had no healer or lies in deadly ground), not for a
// player's bot. AW55: it no longer changes the rise's test (one line, TakeableAtRise); it names the rise's reason
// (reached_holds) and closes the way where a walk failed (NoWayLeft)
constexpr bool ClosedRise(DeadFacts const& facts)
{
    return facts.corpseHere && (facts.graveWithoutHealer || facts.graveGround == Ground::Deadly) &&
           !facts.ownedByPlayer;
}

// AW50, the kept point (INTERFACE.md §3.4, AW50). The ghost may rise at a point now: in view and clear, or after the
// wait within the rise's line (AW55: TakeableAtRise at the bot's worth, one test for every way)
inline bool RisesAt(PointAnswer const& answer, bool afterWait, double worth)
{
    if (!answer.inView)
        return false;
    if (answer.clear)
        return true;
    return afterWait && TakeableAtRise(answer, worth);
}

// AW50, Addendum 3: the fact winnerRises. This look's search found a point the ghost may rise at now (RisesAt on its
// winner, at the clock as it stood before this look), or stopped for its walkable tests before it found one (a search
// that ran out of tests does not say no)
inline bool WinnerRises(SafePoint const& searched, bool afterWait, double worth)
{
    return searched.found ? RisesAt(searched.answer, afterWait, worth) : searched.outOfTests;
}

// AW50, at the point the point's answer (after AW50e): within ARRIVE_YARDS of its kept point the ghost rises by the
// point's answer, not its own place's. JudgePoint is planar and pads every reach by POINT_MARGIN_YARDS, so a unit the
// point's answer leaves out is beyond its reach from anywhere within ARRIVE_YARDS of the point
static_assert(ARRIVE_YARDS <= POINT_MARGIN_YARDS, "the rise at the kept point reads the point's answer");

// AW50 (after AW50e): the walk to the corpse or the point has failed: it could not start, or it ended at the kept point
// out of the reclaim's reach (a walk that ended on another floor). Read wherever the rule reads a failed corpse walk
constexpr bool WalkFailed(DeadFacts const& facts)
{
    return facts.corpseWalkFailed || (facts.atBest && !facts.reclaimHere);
}

// Line 8's walk to look from the corpse
constexpr bool IsLookWalk(DeadStep const& step)
{
    return step == DeadStep{DeadAct::WalkCorpse, DeadReason::NoClearPoint};
}

// AX28: the grave a ghost on the healer's way goes to (0: none): the kept one while it lies on the ghost's map, else
// the nearest now
inline std::uint32_t HealerGrave(std::uint32_t kept, bool keptOnMap, std::uint32_t nearest)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::GraveNearestNow)
        return nearest;
#endif
    return kept && keptOnMap ? kept : nearest;
}

// The facts a walk of the dead that could not start or stalled is asked again with (Awareness::NextOfDeadWalkFailed).
// AW50, Addendum 3: line 8's walk to look from the corpse is the look (the ghost looked from as near as it got): the
// death has looked around and the walk has not failed; every other walk has
inline DeadFacts AfterWalkFailed(DeadFacts facts, DeadStep const& last)
{
    if (IsLookWalk(last))
        facts.lookedAround = true;
    else
        facts.corpseWalkFailed = true;
    return facts;
}

// World PvP WP61: a ghost whose walk to the point it would wait at does not get there (a ledge) waits for the players
// at its corpse as well where it stands, once the reclaim reaches from there; on the healer's way it would pay for a
// few yards
constexpr bool WaitsWhereItStands(DeadFacts const& facts, DeadStep const& last)
{
    return last == DeadStep{DeadAct::WalkPoint, DeadReason::NoClearPoint} && facts.best.onlyPlayers &&
           facts.reclaimHere;
}

// The facts such a ghost is asked again with: its own place is the kept point
inline DeadFacts StandingAtPoint(DeadFacts facts, float x, float y, float z)
{
    facts.best.x = x;
    facts.best.y = y;
    facts.best.z = z;
    facts.best.index = -1;
    facts.best.answer = facts.own;
    facts.best.clear = facts.own.clear && facts.own.inView;
    facts.atBest = true;
    return facts;
}

// AS33 (AS32 fault 6): MovementAction::MoveTo seeks its path only to the map's height under the target
// (SearchForBestPath), and finds none at a corpse off the mesh (in a hole of it, as at the Kolkar pools: the corpse
// half a yard above that height, every probe the same height), even where the walk's own path search reaches the
// corpse or a point beside it. A corpse walk MoveTo refuses goes, by that path search, to the first of these points
// it reaches: the corpse, then points on the line to the ghost CORPSE_NEAR_STEP_YARDS apart. A path (normal or
// incomplete) that ends within CORPSE_NEAR_YARDS of the corpse is a way to it: the rule rises there (the reclaim's
// reach) or looks from as near as it got
constexpr float CORPSE_NEAR_STEP_YARDS = 6.0f;
constexpr std::uint32_t CORPSE_NEAR_POINTS = 6;
constexpr float CORPSE_NEAR_YARDS = RISE_YARDS - ARRIVE_YARDS;
static_assert(CORPSE_NEAR_STEP_YARDS * (CORPSE_NEAR_POINTS - 1) <= CORPSE_NEAR_YARDS,
              "every point of the corpse's line lies within the reclaim's reach");

// The n-th point of that line (0: the corpse), never past the ghost
inline Spot CorpseNearPoint(float corpseX, float corpseY, float ghostX, float ghostY, std::uint32_t n)
{
    float const yards = PlanarDistance(corpseX, corpseY, ghostX, ghostY);
    if (yards <= 0.0f)
        return {corpseX, corpseY};
    float const along = std::min(yards, CORPSE_NEAR_STEP_YARDS * static_cast<float>(n));
    return {corpseX + (ghostX - corpseX) * along / yards, corpseY + (ghostY - corpseY) * along / yards};
}

// The path search's answer is a way to the corpse: a path whose end lies within CORPSE_NEAR_YARDS of it
constexpr bool ReachesCorpse(bool pathFound, float endCorpseYards)
{
    return pathFound && endCorpseYards <= CORPSE_NEAR_YARDS;
}

// AW50, no way left (rule line 2): a closed healer's way, a failed walk out of the reclaim's reach (Addendum 3; was
// beyond GHOST_LOOK_YARDS, which it implies: within the reach the ghost can still rise where it stands), not a player's
// bot. Nothing the wait depends on changes during the death: the grave and its healer are fixed, and a path search from
// the same place gives the same answer
constexpr bool NoWayLeft(DeadFacts const& facts)
{
    return ClosedRise(facts) && WalkFailed(facts) && !facts.reclaimHere;
}

// The healer's way (rule line 3): wait without a grave; at the grave's point the healer's revive or a wait for one;
// else (AW33b: also in sight of the grave) the walk to the point, the teleport when the walk cannot start, a wait
// while a player would see the teleport
inline DeadStep HealerWayStep(DeadFacts const& facts, DeadReason why)
{
    if (!facts.graveKnown)
        return {DeadAct::WaitGrave, DeadReason::NoGrave};
    if (facts.atGravePoint)
        return facts.healerInRange ? DeadStep{DeadAct::HealerRevive, why}
                                   : DeadStep{DeadAct::WaitGrave, DeadReason::NoHealer};
    if (!facts.graveWalkFailed)
        return {DeadAct::WalkGrave, why};
    if (!facts.teleportSeen)
        return {DeadAct::TeleportGrave, why};
    return {DeadAct::WaitGrave, DeadReason::Seen};
}

// The bound (rule line 2): a revive here without a grave, at the grave's point the healer's or the grave's, else the
// teleport there, seen or not; `why` wait_ended, or (AW50) no_way where no way is left before the bound
inline DeadStep BoundStep(DeadFacts const& facts, DeadReason why = DeadReason::WaitEnded)
{
    if (!facts.graveKnown)
        return {DeadAct::ReviveHere, why};
    if (facts.atGravePoint)
        return {facts.healerInRange ? DeadAct::HealerRevive : DeadAct::ReviveGrave, why};
    return {DeadAct::TeleportGrave, why};
}

// A Rise of lines 5, 7 and 8, held while the real player who leads the bot lies dead near it
inline DeadStep RiseUnlessLeaderDown(DeadFacts const& facts, DeadReason why)
{
    return facts.leaderDown ? DeadStep{DeadAct::Wait, DeadReason::LeaderDown} : DeadStep{DeadAct::Rise, why};
}

// What a dead bot does next (INTERFACE.md §3.4): the first line that matches
inline DeadStep NextOfDead(DeadFacts const& facts)
{
    // 1. Not the rule's: a battleground, a body, a player's ghost whose corpse is on another map
    if (facts.inBattleground || !facts.released || (facts.ownedByPlayer && !facts.corpseHere))
        return {};
    // 2. The bound. AW50: before it the bound's steps (no_way) where no way is left and from then on for the death; a
    // teleport a real player would see waits until the bound
    if (facts.ghostSeconds >= GHOST_BOUND_SECONDS)
        return BoundStep(facts);
    if (facts.boundTaken || NoWayLeft(facts))
    {
        DeadStep const step = BoundStep(facts, DeadReason::NoWay);
        return step.act == DeadAct::TeleportGrave && facts.teleportSeen ? DeadStep{DeadAct::WaitGrave, DeadReason::Seen}
                                                                        : step;
    }
    // 3. The healer's way, kept once chosen. Closed for this death while the corpse lies here and its grave had no
    // healer (AW30b) or (AW38a) lies in ground deadly for the bot as that revive leaves it. On either closure a walk
    // that cannot start waits at the grave without a healer, on the danger closure alone where the ghost stands (tried
    // again next tick); the corpse's way follows. AW38a: a second death in a row at a corpse in deadly ground takes an
    // open way (a player would). AS.64: the healer taken at the danger wait's end (line 8) is kept for the death, also
    // beyond GHOST_LOOK_YARDS
    bool const healerClosed = facts.graveWithoutHealer && facts.corpseHere;
    bool const dangerClosed = facts.graveGround == Ground::Deadly && facts.corpseHere;
    if (healerClosed || dangerClosed)
    {
        if (dangerClosed && facts.dangerHealer)
            return HealerWayStep(facts, DeadReason::GraveDanger);
        if (WalkFailed(facts))
            return healerClosed ? DeadStep{DeadAct::WaitGrave, DeadReason::NoHealer}
                                : DeadStep{DeadAct::Wait, DeadReason::NoPath};
    }
    else
    {
        DeadReason healer = DeadReason::None;
        if (!facts.corpseHere)
            healer = DeadReason::CorpseAway;
        // GC6 (GR.24): deaths in a row send no ghost to the healer while a living leader stands at its body
        else if (facts.deathsInRow >= ROW_HEALER_AT && !facts.ownedByPlayer && !facts.leaderAtCorpse)
            healer = DeadReason::CorpseRunsExhausted;
        else if (facts.deathsInRow >= ROW_DEADLY_AT && facts.corpseGround == Ground::Deadly && !facts.ownedByPlayer &&
                 !facts.leaderAtCorpse)
            healer = DeadReason::DeadlyGround;
        else if (WalkFailed(facts))
            healer = DeadReason::NoPath;
        if (facts.healerChosen || healer != DeadReason::None)
            return HealerWayStep(facts, healer);
    }
    // 5. The leader at the corpse: the group is its support, but not against a player the bot keeps away from (WP61)
    if (facts.leaderAtCorpse && !facts.best.playerReaches)
        return facts.atLeader && facts.reclaimHere ? RiseUnlessLeaderDown(facts, DeadReason::Leader)
                                                   : DeadStep{DeadAct::WalkPoint, DeadReason::Leader};
    // 6. Too far to see what stands at the corpse
    if (facts.corpseYards > GHOST_LOOK_YARDS)
        return {DeadAct::WalkCorpse, DeadReason::None};
    // 7. A clear point: rise at the first place with room to spare on the way. AW50 (after AW50e): at the kept point
    // (atBest) the ghost reads the point's answer, not its own place's, and never walks to the point; the reclaim
    // reaches there (line 3 took a failed walk). A clear point it cannot rise at is none (line 8). Addendum 3: off its
    // point the place with room where the ghost stands comes first, whatever the point is
    bool const afterWait = facts.unclearSeconds >= UNCLEAR_WAIT_SECONDS;
    bool const atPoint = facts.atBest && facts.best.found;
    bool const risesAtPoint = atPoint && facts.reclaimHere && RisesAt(facts.best.answer, afterWait, facts.worth);
    if (!atPoint && facts.reclaimHere && facts.own.clear && facts.own.inView && facts.own.clearance >= COMFORT_YARDS)
        return RiseUnlessLeaderDown(facts, DeadReason::Clear);
    if (facts.best.found && facts.best.clear)
    {
        if (risesAtPoint)
            return RiseUnlessLeaderDown(facts, DeadReason::Clear);
        if (!atPoint)
            return {DeadAct::WalkPoint, DeadReason::Clear};
    }
    // 8. No clear point: look from the corpse, wait at the best, then beside one ordinary creature or the healer. On a
    // closed healer's way (the corpse lies here past line 3; not a player's bot) there is no healer to prefer: the
    // rise where what reaches the point is within the rise's line (AW55: one line for both ways, TakeableAtRise; the
    // reason word still tells the ways apart), else the wait there, looking again. The look from the corpse once a
    // death (AW50): after a look around an unseen candidate counts as not clear. At the point the point's answer
    // (after AW50e): a point within the line is in view (TakeableAtRise), so at it the ghost rises; it walks only to a
    // point it does not stand at. Addendum 3: while this look's search found a point to rise at (winnerRises) the
    // wait's step goes on, as only the kept point's hold keeps the ghost from it, and the hold ends within
    // POINT_HOLD_SECONDS; only then the exits. AS.64: on the danger closure the wait lasts GRAVE_DANGER_WAIT_SECONDS
    // on its clock; then the body where the bot outlives its rise at the best point (SurvivesAtRise) at a first death
    // in a row (ROW_DEADLY_AT: a bot that rose here and died again takes the grave), else the healer, kept (line 3).
    // WP61: where players alone keep a point from being clear, the ghost waits for them (playerWaitSeconds) before
    // those exits; a rise beside a creature within the line comes first, as ever
    // AX25: the candidates are tested from the ghost's place, so none found from afar is also answered at the corpse
    if ((facts.best.unseen > 0 || !facts.best.found) && !facts.lookedAround && facts.corpseYards > ARRIVE_YARDS)
        return {DeadAct::WalkCorpse, DeadReason::NoClearPoint};
    bool const camped = facts.best.onlyPlayers;
    DeadStep const waitStep = facts.best.found && !facts.atBest
                                  ? DeadStep{DeadAct::WalkPoint, DeadReason::NoClearPoint}
                                  : DeadStep{DeadAct::Wait, camped ? DeadReason::Player : DeadReason::NoClearPoint};
    if (!afterWait)
        return waitStep;
    DeadReason const why = ClosedRise(facts) ? DeadReason::ReachedHolds : DeadReason::ReachedOne;
    if (risesAtPoint)
        return RiseUnlessLeaderDown(facts, why);
    if (facts.best.found && TakeableAtRise(facts.best.answer, facts.worth))
        return {DeadAct::WalkPoint, why};
    if (facts.winnerRises || (camped && facts.unclearSeconds < facts.playerWaitSeconds))
        return waitStep;
    if (facts.ownedByPlayer)
        return {DeadAct::Wait, DeadReason::NoClearPoint};
    if (healerClosed)
        return {DeadAct::Wait, DeadReason::NoHealer};
    if (dangerClosed)
    {
        if (facts.unclearSeconds < GRAVE_DANGER_WAIT_SECONDS)
            return {DeadAct::Wait, DeadReason::GraveDanger};
        if (facts.deathsInRow < ROW_DEADLY_AT && facts.best.found && SurvivesAtRise(facts.best.answer, facts.worth))
            return atPoint && facts.reclaimHere ? RiseUnlessLeaderDown(facts, DeadReason::GraveDanger)
                                                : DeadStep{DeadAct::WalkPoint, DeadReason::GraveDanger};
        return HealerWayStep(facts, DeadReason::GraveDanger);
    }
    return HealerWayStep(facts, camped ? DeadReason::CorpseCamped : DeadReason::NoClearPoint);
}

// AW33b: the delay a step of the dead hands the AI: the step's own, never longer than the time left to the bound, 1 ms
// at least (the AI's next update), so the bound's step is asked when it falls due
constexpr std::uint32_t DeadDelayMs(std::uint32_t stepDelayMs, std::uint32_t ghostSeconds)
{
    std::uint32_t const leftMs = ghostSeconds < GHOST_BOUND_SECONDS ? (GHOST_BOUND_SECONDS - ghostSeconds) * 1000 : 0;
    return std::max<std::uint32_t>(1, std::min(stepDelayMs, leftMs));
}

// AW33b: the steps that walk, each with a progress test (walkStalled)
constexpr bool WalkOfDead(DeadAct act)
{
    return act == DeadAct::WalkCorpse || act == DeadAct::WalkPoint || act == DeadAct::WalkGrave;
}

// The walk a progress test watches: to the corpse, a point or the leader (reported as corpseWalkFailed), or to the
// grave (graveWalkFailed)
enum class WalkKind : std::uint8_t
{
    None,
    Corpse,
    Grave
};

// AW33b, the progress test of a walk of the dead (INTERFACE.md §3.4, walkStalled), kept in the return's memo: the
// window's walk, its target and the yards the ghost had left to it when the window began (byWay: along the way
// ordered, else the straight distance)
struct WalkWatch
{
    WalkKind kind = WalkKind::None;
    float x = 0.0f;
    float y = 0.0f;
    float yards = 0.0f;
    std::uint32_t startMs = 0;
    bool byWay = false;
};

// A point of the way a walk was ordered along (the search's path)
struct WayPoint
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// PB15a: the yards of a way still ahead of a ghost: from its nearest place on the way to the way's end (0 without a way
// of two points). So a ghost that walks its way gains also where the way leads off from the target, and one that walks
// to and fro gains nothing
inline float WayLeft(std::span<WayPoint const> way, float x, float y, float z)
{
    float nearest = -1.0f;
    float left = 0.0f;
    float after = 0.0f;
    for (std::size_t i = way.size(); i > 1; --i)
    {
        WayPoint const& a = way[i - 2];
        WayPoint const& b = way[i - 1];
        float const dx = b.x - a.x;
        float const dy = b.y - a.y;
        float const dz = b.z - a.z;
        float const square = dx * dx + dy * dy + dz * dz;
        float const along = (x - a.x) * dx + (y - a.y) * dy + (z - a.z) * dz;
        float const t = square > 0.0f ? std::clamp(along / square, 0.0f, 1.0f) : 0.0f;
        float const off = std::hypot(x - a.x - t * dx, y - a.y - t * dy, z - a.z - t * dz);
        float const length = std::sqrt(square);
        if (nearest < 0.0f || off < nearest)
        {
            nearest = off;
            left = after + (1.0f - t) * length;
        }
        after += length;
    }
    return left;
}

// The watch after a tick of a walk, `yards` the ghost's yards left to the target now (byWay: WayLeft of the walk under
// way, else the planar distance; the first measure by a way begins a new window, as the two do not compare). A new
// window begins with another kind of walk, a target more than WALK_PROGRESS_YARDS from the window's, the ghost that
// much nearer than at the window's start, or the ghost at the target (within ARRIVE_YARDS: a point closer than the
// progress asks). AW38a: that much nearer the window's own target too (the target's shift added: a point beside the
// corpse that the walk turns to is no progress of a ghost that stands)
inline WalkWatch WatchWalk(WalkWatch watch, WalkKind kind, float x, float y, float yards, std::uint32_t nowMs,
                           bool byWay = false)
{
    float const shift = PlanarDistance(watch.x, watch.y, x, y);
    bool const fresh = watch.kind != kind || shift > WALK_PROGRESS_YARDS || byWay != watch.byWay;
    if (fresh || yards <= ARRIVE_YARDS || yards + shift + WALK_PROGRESS_YARDS <= watch.yards)
        return {kind, x, y, yards, nowMs, byWay};
    return watch;
}

// walkStalled: the window is WALK_PROGRESS_SECONDS old (it began anew at every progress)
constexpr bool WalkStalled(WalkWatch const& watch, std::uint32_t nowMs)
{
    return watch.kind != WalkKind::None && nowMs - watch.startMs >= WALK_PROGRESS_SECONDS * 1000;
}

// A step that does not walk ends the window, except a stalled one: the walk's failure stands while the rule waits
// (a wait while a player would see the teleport, the wait of a closed healer's way)
constexpr WalkWatch WatchPause(WalkWatch const& watch, std::uint32_t nowMs)
{
    return WalkStalled(watch, nowMs) ? watch : WalkWatch{};
}

// AX28: the walk watch after a failed walk: the walk that becomes the look begins with a new clock
inline WalkWatch WatchAfterFailed(WalkWatch const& watch, DeadStep const& last)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::LookKeepsClock)
        return watch;
#endif
    return IsLookWalk(last) ? WalkWatch{} : watch;
}

// AW33b: a body that holds a self-resurrection (a soulstone, Reincarnation) before its release. It rises by itself
// where its place is clear and in view on its own picture, at once in a battleground or as a player's bot; on a place
// that is not it waits SELF_RISE_WAIT_SECONDS from the death for the place to clear, then releases (the ghost's rule
// takes over and the self-resurrection is given up). Dungeons WJ20a: a grouped body on a non-raid dungeon map waits
// SELF_RISE_DUNGEON_WAIT_SECONDS (mod-dungeon-clear's body hold), over its group's fight: it may save the run
constexpr std::uint32_t SELF_RISE_WAIT_SECONDS = 30;
constexpr std::uint32_t SELF_RISE_DUNGEON_WAIT_SECONDS = 300;

enum class SelfRiseAct : std::uint8_t
{
    Rise,
    Wait,
    Release
};

struct SelfRiseFacts
{
    bool ownedByPlayer = false;     // the bot's master is a real player
    bool inBattleground = false;    // a battleground or an arena
    bool inDungeonParty = false;    // grouped, on a non-raid dungeon map
    std::uint32_t bodySeconds = 0;  // since the death edge
    PointAnswer own;                // the body's place on its own picture
};

constexpr SelfRiseAct SelfRiseStep(SelfRiseFacts const& facts)
{
    if (facts.inBattleground || facts.ownedByPlayer)
        return SelfRiseAct::Rise;
    if (facts.own.clear && facts.own.inView)
        return SelfRiseAct::Rise;
    std::uint32_t const wait = facts.inDungeonParty ? SELF_RISE_DUNGEON_WAIT_SECONDS : SELF_RISE_WAIT_SECONDS;
    if (facts.bodySeconds < wait)
        return SelfRiseAct::Wait;
    return SelfRiseAct::Release;
}

// A rise on record: the seconds as a ghost, how many reach the place, the yards from the corpse, the death's number
// in a row
struct RiseRow
{
    std::uint32_t ghostSeconds = 0;
    std::uint32_t reaching = 0;
    std::uint32_t corpseYards = YARDS_NONE;
    std::uint32_t deathsInRow = 1;
};

// Rise amount: ghost s | reaching << 15 | corpse yd << 22 | death in a row << 32 (15, 7, 10, 7 bits)
constexpr std::uint64_t RiseAmount(RiseRow const& row)
{
    return Capped(row.ghostSeconds, ROSE_NONE) | Capped(row.reaching, COUNT_MAX) << 15 |
           Capped(row.corpseYards, YARDS_NONE) << 22 | Capped(row.deathsInRow, COUNT_MAX) << 32;
}

// The Rise row's word: for a rise at the corpse the reason of the rule's Rise (clear, reached_one, leader), for one by
// the spirit healer `healer` or `bound` (a step of the bound); `other` for a rise the rule did not order (a spell, a
// step older than the caller's limit, a rise at the corpse after a healer's step). AW33b: `self` for a body's
// self-resurrection the self-rise rule ordered (SelfRiseStep's Rise, within the caller's limit)
constexpr char const* RiseWord(DeadStep const& last, bool ordered, bool atCorpse, bool selfOrdered = false)
{
    if (selfOrdered)
        return "self";
    if (!ordered)
        return "other";
    if (last.act == DeadAct::Rise)
        return atCorpse ? Word(last.reason) : "other";
    if (atCorpse || (!HealerWay(last.act) && !Revives(last.act)))
        return "other";
    return last.reason == DeadReason::WaitEnded || last.reason == DeadReason::NoWay ? "bound" : "healer";
}

// AW9: the cause a step of the healer's way or of the bound names (the `death` rows and the healer's revive): the
// bound's own word (AW50: also no_way), else the cause the memo kept when the healer's way was chosen, else the step's
// reason
constexpr DeadReason HealerCause(DeadStep const& step, DeadReason healerReason)
{
    if (step.reason == DeadReason::WaitEnded || step.reason == DeadReason::NoWay)
        return step.reason;
    return healerReason != DeadReason::None ? healerReason : step.reason;
}

// AW9, the return's memo (game side Awareness::NextOfDead). The death a return belongs to: the death edge's stamp,
// else the memo's own once it has one, else the corpse's ghost time, else 1. A corpse that comes onto the ghost's map
// does not change it, so the healer once chosen stays chosen (P4)
constexpr std::uint32_t DeathKey(std::uint32_t edge, std::uint32_t memo, std::uint32_t corpse)
{
    return edge ? edge : memo ? memo : corpse ? corpse : 1;
}

// The seconds as a ghost for the bound, before the test's aging: since the corpse's ghost time when the corpse lies on
// the ghost's map, else since the death edge, else since the memo's first ask of this death; never more than since
// the login. Negative inputs (a clock that went back) count as 0
struct GhostClock
{
    bool corpse = false;
    std::int64_t sinceCorpse = 0;
    bool edge = false;
    std::int64_t sinceEdge = 0;
    std::int64_t sinceMemo = 0;
    std::int64_t sinceLogin = 0;
};

constexpr std::int64_t GhostSecondsOf(GhostClock const& clock)
{
    std::int64_t const since = clock.corpse ? clock.sinceCorpse : clock.edge ? clock.sinceEdge : clock.sinceMemo;
    return std::max<std::int64_t>(0, std::min(since, clock.sinceLogin));
}

// The unclear clock, asked with the point the ghost goes to (AW50, Addendum 3: the kept point as KeepPoint fills it,
// the point lines 7 and 8 read): started (at now, never 0) by the first look at which it is not clear; AW50: it does
// not go back, a later clear look leaves it running (AW.15: the ghost waits 30 s). A look with a clear point before
// it, or a search that stopped for its walkable tests before it found anything, leaves 0
constexpr std::uint32_t UnclearStart(std::uint32_t startMs, SafePoint const& best, std::uint32_t nowMs)
{
    if (startMs || (best.found && best.clear) || (!best.found && best.outOfTests))
        return startMs;
    return nowMs ? nowMs : 1;
}

// AW50: the death's ghost has looked around once from this look on: it had every candidate in view, or it was made at
// the corpse (INTERFACE.md §3.4, AW50, line 8). Only the rise and a new death clear it (the memo). AX25: a look from
// afar counts only with a point, found now or kept (`pointKept`)
constexpr bool LooksAround(bool looked, SafePoint const& searched, bool pointKept, float corpseYards)
{
    return looked || (searched.unseen == 0 && (searched.found || pointKept)) || corpseYards <= ARRIVE_YARDS;
}

// AX25: a ghost that arrives at a point this far from its corpse, in the plane and in height, can reclaim it there
inline bool ReclaimReaches(float planarYards, float heightYards)
{
    return std::hypot(planarYards, heightYards) <= RECLAIM_YARDS - ARRIVE_YARDS;
}

// Water movement WM9b: the height a ghost takes at a place with the bed at `ground` and the water's surface at `level`
// (far below everything: no water). Water it would not wade carries it (its water walking); where the surface is out of
// the reclaim's reach it dives to the corpse's depth, or to the bed that lies above it
inline float GhostFloor(float ground, float level, float corpseZ, float planarYards)
{
    if (WadeOk(level, ground))
        return ground;
    return ReclaimReaches(planarYards, level - corpseZ) ? level : std::min(level, std::max(ground, corpseZ));
}

// AX25: whether the ghost's search tests its candidates from the ghost's place now, or from the place kept from an
// earlier look (`movedYards` from it). The walk to a point and an unfinished search keep the place
constexpr bool LooksAnew(bool placeKept, float movedYards, bool walksToPoint, bool outOfTests)
{
    return !placeKept || (movedYards > ARRIVE_YARDS && !walksToPoint && !outOfTests);
}

// The ghost stands at the best point: one was found and it is within ARRIVE_YARDS of it
inline bool AtBest(SafePoint const& best, float x, float y)
{
    return best.found && PlanarDistance(x, y, best.x, best.y) <= ARRIVE_YARDS;
}

// Whether the search's winner replaces the kept point: with none kept the first found winner; else only when the point
// was kept POINT_HOLD_SECONDS, the ghost cannot rise at it now and can at the winner (RisesAt; Addendum 3: no room
// term, the search's order already puts room first). "Away from the creatures" is the search's order
inline bool MovesOn(SafePoint const& kept, SafePoint const& searched, std::uint32_t keptSeconds, bool afterWait,
                    double worth)
{
    if (!searched.found)
        return false;
    if (!kept.found)
        return true;
    if (keptSeconds < POINT_HOLD_SECONDS || RisesAt(kept.answer, afterWait, worth))
        return false;
    return RisesAt(searched.answer, afterWait, worth);
}

// The facts' best as the caller fills it: the kept point (`kept`, its answer judged again at this look) or the
// search's winner where MovesOn replaces it (`keptMs` then this look's time), with this look's unseen count and test
// state; clear only while in view. The memo keeps the result for the death (cleared at a new death: no memory of a
// place, AW.1)
inline SafePoint KeepPoint(SafePoint kept, std::uint32_t& keptMs, SafePoint const& searched, std::uint32_t nowMs,
                           bool afterWait, double worth)
{
    std::uint32_t const keptSeconds = kept.found ? (nowMs - keptMs) / 1000 : 0;
    if (MovesOn(kept, searched, keptSeconds, afterWait, worth))
    {
        kept = searched;
        keptMs = nowMs;
    }
    kept.clear = kept.found && kept.answer.clear && kept.answer.inView;
    kept.unseen = searched.unseen;
    kept.tests = searched.tests;
    kept.outOfTests = searched.outOfTests;
    kept.playerReaches = searched.playerReaches;
    kept.onlyPlayers = searched.onlyPlayers;
    return kept;
}

// A walk under way goes on while the rule names the same step and its point moved at most ARRIVE_YARDS; otherwise a
// new walk starts towards where the step points now (AW8's review, item 1)
constexpr bool WalkGoesOn(bool moving, DeadStep const& before, DeadStep const& now, float pointMovedYards)
{
    return moving && before == now && pointMovedYards <= ARRIVE_YARDS;
}

// AW50a: the walk-start row of a walk of the dead (INTERFACE.md §3.4, AW50 Rows): at the first order after a change of
// step, at the first of the death, or when the target moved more than ARRIVE_YARDS from the last start's
inline bool WalkStartDue(bool stepChanged, bool started, float lastX, float lastY, float x, float y)
{
    return stepChanged || !started || PlanarDistance(lastX, lastY, x, y) > ARRIVE_YARDS;
}

// AW50a: why a walk of the dead was refused, on the row the refusal leads to (its `gate` alternative, the number)
enum class WalkGate : std::uint8_t
{
    None = 0,
    Teleport = 1,    // the bot cannot move this instant: a teleport is pending (the release's)
    CannotMove = 2,  // the bot cannot move this instant otherwise (a control effect, a root, a vehicle)
    NoPath = 3,      // the bot could move and the order was refused: the path search found no path
    Stalled = 4      // the walk watch: less than WALK_PROGRESS_YARDS nearer over its window (WalkStalled)
};

// AW30b, the memo's graveWithoutHealer (game side: the spirit healer action's search, Awareness::NextOfDeadAtGrave). A
// search for the spirit healer counts as the grave's when the ghost made it within GRAVE_SEARCH_YARDS of the grave's
// point (planar); the walk of WaitGrave (no_healer) ends within ARRIVE_YARDS of that point, inside it
constexpr bool GraveSearchCounts(float graveYards) { return graveYards <= GRAVE_SEARCH_YARDS; }

// The fact is set by a ghost at its grave whose search of this tick counted and found no living spirit healer, and
// it stays for this death (the memo is cleared at the rise and at a new death)
constexpr bool GraveWithoutHealer(bool already, bool atGrave, bool searched, bool healerInRange)
{
    return already || (atGrave && searched && !healerInRange);
}

// AW9: deaths in a row (INTERFACE.md §3.5). A death within ROW_SECONDS of the bot's last rise, on the map and within
// ROW_YARDS of the last death's place (AW55) is in a row with the one before it; tuning values
constexpr std::uint32_t ROW_SECONDS = 300;
constexpr float ROW_YARDS = 40.0f;

// A death against the bot's last rise and its last death (AW55: the row is anchored at the death's place, not the
// rise's, which lies about 31 yd from the corpse): whether it rose since the login, the seconds since that rise, the
// last death's map (false where no death since the login has a place), the planar yards from that death's place
struct RowDeath
{
    bool rose = false;
    std::uint32_t sinceRiseSeconds = 0;
    bool sameMap = false;
    float deathYards = 0.0f;
};

// The count after this death: one more inside the three limits, else 1. Nothing else is input: a kill, experience, a
// repair or the spirit healer between two deaths changes nothing
constexpr std::uint32_t RowAfterDeath(std::uint32_t row, RowDeath const& death)
{
    bool const inRow =
        death.rose && death.sinceRiseSeconds < ROW_SECONDS && death.sameMap && death.deathYards <= ROW_YARDS;
    return inRow ? row + 1 : 1;
}

// The count a rise leaves: a rise follows a death, which counts 1 at least (a bot dead at login has no death edge)
constexpr std::uint32_t RowAtRise(std::uint32_t row) { return std::max<std::uint32_t>(row, 1); }
}  // namespace AwarenessRules

#endif
