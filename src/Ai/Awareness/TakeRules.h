/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TAKERULES_H
#define _PLAYERBOT_TAKERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "PictureRules.h"
#include "PlaceRules.h"
#include "WorthRules.h"

// The `target` judgement; part of AwarenessRules.h
namespace AwarenessRules
{
// Why `target` leaves a target
enum class TargetReason : std::uint8_t
{
    None,     // it takes it
    Strong,   // the target alone is stronger than the bot's side
    Many,     // the fight with those that join is
    Unknown,  // the target is not a living unit of the picture
    Town,     // AZ11: it is one of the other side's people (LeftAsTown), whatever its strength
    Count
};

constexpr char const* Word(TargetReason reason)
{
    switch (reason)
    {
        case TargetReason::None:
            return "none";
        case TargetReason::Strong:
            return "strong";
        case TargetReason::Many:
            return "many";
        case TargetReason::Unknown:
            return "unknown";
        case TargetReason::Town:
            return "town";
        default:
            return "?";
    }
}

// AT2a: why a unit joins the fight `target` judges: the engine's call at the pull, or the clause of the approach that
// matched it (ApproachClause; a creature on a path has no clause of its own, AW.44: its route ahead is its ground).
// AT6a: Formation, the target's formation brings it (JoinFormation)
enum class JoinClause : std::uint8_t
{
    None,
    Call,
    Reach,
    Wander,
    Formation
};

constexpr char const* Word(JoinClause clause)
{
    switch (clause)
    {
        case JoinClause::Call:
            return "call";
        case JoinClause::Formation:
            return "formation";
        case JoinClause::Reach:
            return "reach";
        case JoinClause::Wander:
            return "wander";
        default:
            return "none";
    }
}

// AT2a: the joiners a left target's row names; more are only counted
constexpr std::size_t JOINERS_NAMED = 3;

struct Joiner
{
    std::uint32_t entry = 0;  // a player's is 0
    JoinClause clause = JoinClause::None;
};

// A pull (awareness-supervised INTERFACE.md §5): where the target shall notice the bot, or is shot from, and where the
// bot fights it
struct PullPoints
{
    bool shoots = false;
    float openX = 0.0f;
    float openY = 0.0f;
    float openZ = 0.0f;
    float standX = 0.0f;
    float standY = 0.0f;
    float standZ = 0.0f;
    float healthLost = 0.0f;  // TargetAnswer's, of the fight there
};

// The fight as it would stand; strengths in thousandths
struct TargetAnswer
{
    bool take = false;
    TargetReason reason = TargetReason::Unknown;
    std::uint32_t ours = 0;
    std::uint32_t weight = 0;  // the fight's strength: `theirs` of that picture
    UnitList joins;            // the units given the bot in step 2, slots of the picture asked
    std::uint8_t others = 0;   // AT2a: the enemies beside the target, the joiners and those already fighting
    std::array<Joiner, JOINERS_NAMED> named{};  // AT2a: the first of `joins`
    // AV4a (AV.25): the share of its health the bot's side loses in this fight, at most 1: (`weight` / the side's
    // strength at full health) squared, the worth's own equation (WorthOf). 0 for an unknown target
    float healthLost = 0.0f;
    float raise = 1.0f;      // AX23: the target's healthRaise, the fight's length times this
    std::uint8_t mates = 0;  // the units beside the asking one that would fight with it, its own pet not counted
    // AV7b (AV.53), set by Awareness::JudgeTarget for a caller that asks for a pull: the target is left as `many`, but
    // can be drawn out of its group. `take` stays false. Without `planned` it is too far off to look for the points
    bool pull = false;
    bool planned = false;
    PullPoints points;
    bool asks = false;  // Unknown only because the pull is not looked for yet: ask again
    // AX7c: the fight is taken only with this joiner held first (its guid, 0: none), and the spell that holds it.
    // `weight`, `healthLost` and `joins` are then that fight's
    std::uint64_t holds = 0;
    std::uint32_t holdSpell = 0;
};

constexpr char const* Word(TargetAnswer const& answer) { return answer.take ? "take" : answer.pull ? "pull" : "leave"; }

// AW14: a caller's row about a candidate it leaves comes at most once per candidate and this many seconds
constexpr std::int64_t TARGET_ROW_SECONDS = 60;

// Whether that row is due: never written (last 0) or written at least TARGET_ROW_SECONDS before now (seconds)
constexpr bool RowDue(std::int64_t lastWrite, std::int64_t now)
{
    return lastWrite == 0 || now - lastWrite >= TARGET_ROW_SECONDS;
}

// AW53 (§3.9 part 3): the approach, the segment from the place of the unit that would attack to the place it fights
// from (the target's, or a pull's places: PullWay); its height runs linear from one end's to the other's
struct Approach
{
    float fromX = 0.0f;
    float fromY = 0.0f;
    float fromZ = 0.0f;
    float toX = 0.0f;
    float toY = 0.0f;
    float toZ = 0.0f;
    float seconds = 0.0f;  // AT1a: how long the approach takes; 0 when unknown
};

// The planar distance between the segments a-b and c-d (either may be one point): 0 where they cross, else the least
// of each end's distance to the other segment
inline float SegmentsDistance(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy)
{
    auto cross = [](double ox, double oy, double px, double py, double qx, double qy)
    { return (px - ox) * (qy - oy) - (py - oy) * (qx - ox); };
    double const c1 = cross(ax, ay, bx, by, cx, cy);
    double const c2 = cross(ax, ay, bx, by, dx, dy);
    double const c3 = cross(cx, cy, dx, dy, ax, ay);
    double const c4 = cross(cx, cy, dx, dy, bx, by);
    if (((c1 < 0.0 && c2 > 0.0) || (c1 > 0.0 && c2 < 0.0)) && ((c3 < 0.0 && c4 > 0.0) || (c3 > 0.0 && c4 < 0.0)))
        return 0.0f;
    return std::min(std::min(SegmentDistance(ax, ay, bx, by, cx, cy), SegmentDistance(ax, ay, bx, by, dx, dy)),
                    std::min(SegmentDistance(cx, cy, dx, dy, ax, ay), SegmentDistance(cx, cy, dx, dy, bx, by)));
}

// The steps of the search along the approach: the bracket shrinks to 0.618^steps of the approach's length
constexpr int APPROACH_STEPS = 40;

// Whether a ground piece reaches the approach: the planar segment a-b (a creature's route ahead, or one point) at the
// height `z`, widened on the map by `radius`, comes within `reach` plus POINT_MARGIN_YARDS of a point of the approach,
// straight in three dimensions. That distance is a point's distance to a flat set, convex along the approach, so a
// golden-section search finds its least; a piece farther on the map than that is not searched.
// AT1a: only a point of the approach within `band` of `z` in height counts. The approach's height is linear, so those
// points are one stretch of it, and the search runs over that stretch alone; with no such point nothing reaches
inline bool PieceReaches(Approach const& approach, float ax, float ay, float bx, float by, float z, float radius,
                         float reach, float band)
{
    float const limit = reach + POINT_MARGIN_YARDS;
    float const planar = SegmentsDistance(ax, ay, bx, by, approach.fromX, approach.fromY, approach.toX, approach.toY);
    if (planar - radius > limit + 0.01f)
        return false;
    double low = 0.0;
    double high = 1.0;
    double const rise = double(approach.toZ) - approach.fromZ;
    double const bottom = double(z) - band - approach.fromZ;
    double const top = double(z) + band - approach.fromZ;
    if (rise == 0.0)
    {
        if (bottom > 0.0 || top < 0.0)
            return false;
    }
    else
    {
        low = std::max(low, std::min(bottom / rise, top / rise));
        high = std::min(high, std::max(bottom / rise, top / rise));
        if (low > high)
            return false;
    }
    auto over = [&](double t)
    {
        float const x = static_cast<float>(approach.fromX + t * (double(approach.toX) - approach.fromX));
        float const y = static_cast<float>(approach.fromY + t * (double(approach.toY) - approach.fromY));
        double const height = approach.fromZ + t * rise;
        double const flat = std::max(0.0f, SegmentDistance(ax, ay, bx, by, x, y) - radius);
        return std::hypot(flat, double(z) - height) - limit;
    };
    constexpr double GOLDEN = 0.6180339887498949;
    double c = high - GOLDEN * (high - low);
    double d = low + GOLDEN * (high - low);
    double overC = over(c);
    double overD = over(d);
    for (int step = 0; step < APPROACH_STEPS && overC > 0.0 && overD > 0.0; ++step)
    {
        if (overC <= overD)
        {
            high = d;
            d = c;
            overD = overC;
            c = high - GOLDEN * (high - low);
            overC = over(c);
        }
        else
        {
            low = c;
            c = d;
            overC = overD;
            d = low + GOLDEN * (high - low);
            overD = over(d);
        }
    }
    return std::min(overC, overD) <= 0.0;
}

// The unit's ground at the approach's end, as §3.8's join by reach measured it (GroundDistance, its estimate's disc),
// within its height band (AT1a)
inline bool ReachesEnd(Seen const& unit, float x, float y, float z)
{
    float const planar = std::max(0.0f, GroundDistance(unit, x, y) - unit.estimateRadius);
    float const groundZ = unit.busy == Busy::Evading ? unit.homeZ : unit.z;
    return std::fabs(groundZ - z) <= unit.bandYards &&
           std::hypot(planar, groundZ - z) - unit.reachYards <= POINT_MARGIN_YARDS;
}

// AT1a: whether a wanderer can be near the approach by its end: the disc about its place that its pace covers in the
// approach's time (its estimate's disc added) comes within its reach plus POINT_MARGIN_YARDS of the approach on the
// map. An unknown pace or time: it can, from anywhere in its wander disc
inline bool WanderArrives(Seen const& unit, Approach const& approach)
{
    if (unit.wanderSpeed <= 0.0f || approach.seconds <= 0.0f)
        return true;
    float const radius = unit.estimateRadius + unit.wanderSpeed * approach.seconds;
    return SegmentDistance(approach.fromX, approach.fromY, approach.toX, approach.toY, unit.x, unit.y) - radius <=
           unit.reachYards + POINT_MARGIN_YARDS;
}

// `target` step 2 by place (§3.9 part 3): a unit that counts for a point (§3.2) and that the bot's place or the
// approach's end sees (AT1a: inSight, endSees) joins when
// - reach: from its ground as §3.2 gives it (an evading creature's home at its home's height, a creature on a path
//   along its route ahead, else its place; the planar part against its estimate's disc) its reach plus
//   POINT_MARGIN_YARDS covers a point of the approach within its height band of that ground (bandYards), the end
//   included; the bot's own place is no end of its own (AT1a), only the approach's first point;
// - wander: it wanders (wanderYards above 0), its wander disc about its home, at its home's height, grown by its reach
//   plus the margin, meets the approach within its band, and with its pace known it can get there in time
//   (WanderArrives; the two discs are tested apart, which counts the wanderer wherever it can be and maybe more).
// A creature on a path has no clause of its own (AW.44): its stored route ahead is its ground. Speed enters only the
// wander's pace. AT1b: `endSees` stands for the unit's own, the end's sight being the judged target's. AT2a: the clause
// that matched first, None when it does not join. WP66: a creature only; a player joins by its own choice, not by
// proximity, and a target in its reach is another rule's question (WP67b)
inline JoinClause ApproachClause(Seen const& unit, Approach const& approach, bool endSees)
{
    if (unit.type != UnitType::Creature || !CountsForPoint(unit) || (!unit.inSight && !endSees))
        return JoinClause::None;
    if (ReachesEnd(unit, approach.toX, approach.toY, approach.toZ))
        return JoinClause::Reach;
    float const band = unit.bandYards;
    float const reach = unit.reachYards;
    if (unit.wanderYards > 0.0f &&
        PieceReaches(approach, unit.homeX, unit.homeY, unit.homeX, unit.homeY, unit.homeZ, unit.wanderYards, reach,
                     band) &&
        WanderArrives(unit, approach))
        return JoinClause::Wander;
    float const radius = unit.estimateRadius;
    auto const reached = [](bool met) { return met ? JoinClause::Reach : JoinClause::None; };
    if (unit.busy == Busy::Evading)
        return reached(
            PieceReaches(approach, unit.homeX, unit.homeY, unit.homeX, unit.homeY, unit.homeZ, radius, reach, band));
    if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        if (PieceReaches(approach, unit.x, unit.y, unit.aheadX[0], unit.aheadY[0], unit.z, radius, reach, band))
            return JoinClause::Reach;
        for (std::size_t i = 1; i < unit.aheadCount && i < PATH_AHEAD_POINTS; ++i)
            if (PieceReaches(approach, unit.aheadX[i - 1], unit.aheadY[i - 1], unit.aheadX[i], unit.aheadY[i], unit.z,
                             radius, reach, band))
                return JoinClause::Reach;
        return JoinClause::None;
    }
    if (unit.busy == Busy::OnPath && (unit.moveX != 0.0f || unit.moveY != 0.0f))
        return reached(PieceReaches(approach, unit.x, unit.y, unit.x + unit.moveX * PATH_AHEAD_SECONDS,
                                    unit.y + unit.moveY * PATH_AHEAD_SECONDS, unit.z, radius, reach, band));
    return reached(PieceReaches(approach, unit.x, unit.y, unit.x, unit.y, unit.z, radius, reach, band));
}

inline bool JoinsOnApproach(Seen const& unit, Approach const& approach, bool endSees)
{
    return ApproachClause(unit, approach, endSees) != JoinClause::None;
}

inline bool JoinsOnApproach(Seen const& unit, Approach const& approach)
{
    return JoinsOnApproach(unit, approach, unit.endSees);
}

// The approach `target` judges: from `self` (THE_BOT or a slot) to the target's place; its time from the bot's speed
// (AT1a), a slot's not known
inline Approach ApproachOf(Picture const& picture, std::int16_t self, std::int16_t target)
{
    bool const bot = self == THE_BOT;
    Seen const& aim = picture.units[target];
    float const selfX = bot ? picture.self.x : picture.units[self].x;
    float const selfY = bot ? picture.self.y : picture.units[self].y;
    float const selfZ = bot ? picture.self.z : picture.units[self].z;
    Approach approach{selfX, selfY, selfZ, aim.x, aim.y, aim.z};
    if (bot && picture.self.speed > 0.0f)
        approach.seconds = std::sqrt((aim.x - selfX) * (aim.x - selfX) + (aim.y - selfY) * (aim.y - selfY) +
                                     (aim.z - selfZ) * (aim.z - selfZ)) /
                           picture.self.speed;
    return approach;
}

// The bot's way of a pull, instead of the one approach to the target's place: the pieces to where it opens, the last
// one from there to where it fights. Only that one's end is asked for the sight of a unit the bot does not see
struct PullWay
{
    Approach const* pieces = nullptr;
    std::size_t count = 0;
};

// AT1b: a picture's units as bits, for the end's sight of one judgement (AsTaken's `endBlind`)
static_assert(PICTURE_SIZE <= 32, "a unit's bit must fit in 32 bits");
constexpr std::uint32_t UnitBit(std::size_t slot) { return std::uint32_t(1) << slot; }

// AX7c: a joiner the bot can hold before the fight (HoldRules.h): its slot, the spell, and the units (UnitBit) its own
// call and formation bring as it wakes; of these, `formation` those of its formation
struct Hold
{
    std::int16_t slot = NOT_IN_PICTURE;
    std::uint32_t spell = 0;
    std::uint32_t brings = 0;
    std::uint32_t formation = 0;
};

struct HoldSet
{
    std::array<Hold, PICTURE_SIZE> list{};
    std::size_t count = 0;
};

inline constexpr HoldSet NO_HOLDS{};

// AT6a (AT.9): the engine's formation rule, two bits of the formation row's groupAI (core CreatureGroups.h,
// GroupAIFlags)
constexpr std::uint16_t FORMATION_MEMBERS_ASSIST_LEADER = 0x001;
constexpr std::uint16_t FORMATION_LEADER_ASSISTS_MEMBERS = 0x002;

// Whether the target's formation enters the target's fight (core CreatureGroup::MemberEngagingTarget): the leader
// engaged calls the members under MEMBER_ASSIST_LEADER, another member engaged calls the rest and the leader under
// LEADER_ASSIST_MEMBER. `groupAI` is the engaged unit's own formation row's
constexpr bool FormationCalls(std::uint16_t groupAI, bool targetLeads)
{
    return (groupAI & (targetLeads ? FORMATION_MEMBERS_ASSIST_LEADER : FORMATION_LEADER_ASSISTS_MEMBERS)) != 0;
}

// AT6a: `joins` (the engine's call at the target's place) with the target's formation. `members` are the slots of
// the target's formation members the engine lets attack the bot (the caller asks it; a member outside the picture
// cannot be counted). When the formation calls, each of them that lives and fights nobody (the engine: no victim)
// joins, whatever its side, place and sight: added once and marked in `joins.formation`; one the place already named
// is only marked. Otherwise `joins` stays as it is
inline void JoinFormation(Picture const& picture, std::int16_t target, UnitList& joins, UnitList const& members,
                          std::uint16_t groupAI, bool targetLeads)
{
    if (!FormationCalls(groupAI, targetLeads))
        return;
    for (std::uint8_t i = 0; i < members.size; ++i)
    {
        std::int16_t const ref = members.refs[i];
        if (ref < 0 || ref >= picture.count || ref == target)
            continue;
        Seen const& unit = picture.units[ref];
        std::uint32_t const bit = UnitBit(static_cast<std::size_t>(ref));
        if (unit.busy == Busy::Dead || Fights(unit) || (joins.formation & bit))
            continue;
        joins.formation |= bit;
        bool named = false;
        for (std::uint8_t k = 0; k < joins.size; ++k)
            named = named || joins.refs[k] == ref;
        if (!named && joins.size < PICTURE_SIZE)
            joins.refs[joins.size++] = ref;
    }
}

// AT1b (AT.5): the units whose join on the bot's approach to `target` hangs on whether the approach's end sees them:
// the bot does not see them, and they join when the end does (JoinsOnApproach). Of these alone the caller asks the
// engine (Awareness::EndBlindIn); for every other unit the end's sight changes no join. None for a target that is no
// creature (no approach is read) and none `joins` already brings
inline std::uint32_t EndRaysWanted(Picture const& picture, std::int16_t target, UnitList const& joins)
{
    if (target < 0 || target >= picture.count || picture.units[target].type != UnitType::Creature)
        return 0;
    std::uint32_t named = 0;
    for (std::uint8_t i = 0; i < joins.size; ++i)
        if (joins.refs[i] >= 0 && joins.refs[i] < picture.count)
            named |= UnitBit(static_cast<std::size_t>(joins.refs[i]));
    Approach const approach = ApproachOf(picture, THE_BOT, target);
    std::uint32_t wanted = 0;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (static_cast<std::int16_t>(i) == target || (named & UnitBit(i)) || unit.inSight || !unit.endSees ||
            unit.busy == Busy::Dead || Fights(unit))
            continue;
        if (JoinsOnApproach(unit, approach, true))
            wanted |= UnitBit(i);
    }
    return wanted;
}

// `target` steps 1 to 3 (§3.8, step 2 as §3.9 part 3 has it): the picture as it would be if `self` (THE_BOT or a slot)
// attacked `target`, a living unit of the picture other than `self`. Slots stay as they are; `joined` receives the
// units given `self` in step 2.
// 1. `self` fights the target; the target, when it fights nobody, fights `self`.
// 2. Unless the target is a player or a pet (what comes to a player's help is not read), each unit that fights nobody
//    is given `self`, once however often it is named: the units of `joins` (the engine's call at the pull,
//    Awareness::JoinersIn) and every unit that joins on the approach from `self` to the target (JoinsOnApproach).
// 3. Each ally that stands by `self` (StandsBy) and fights nobody is given the target
// AT1b: the units of `endBlind` (UnitBit) are not seen from the approach's end (EndRaysWanted, Awareness::EndBlindIn).
// AT2a: `clauses`, when given, gets each unit of `joined` its clause at the same index; AT6a: a unit of `joins` marked
// in `joins.formation` joins as Formation, the others of `joins` as Call. AV7b: with a `pull` of the bot the approach
// is that way, and both stand at its end; `joins` are then the calls the target makes on it (Awareness::PullJoiners)
inline Picture AsTaken(Picture const& picture, std::int16_t self, std::int16_t target, UnitList const& joins,
                       UnitList& joined, std::uint32_t endBlind = 0, JoinClause* clauses = nullptr,
                       PullWay const& pull = {})
{
    Picture taken = picture;
    bool const bot = self == THE_BOT;
    bool const pulled = bot && pull.count;
    if (pulled)
    {
        Approach const& last = pull.pieces[pull.count - 1];
        taken.self.x = taken.units[target].x = last.toX;
        taken.self.y = taken.units[target].y = last.toY;
        taken.self.z = taken.units[target].z = last.toZ;
    }
    Seen const& aim = picture.units[target];
    std::uint64_t const selfGuid = bot ? picture.self.guid : picture.units[self].guid;
    float const selfX = bot ? taken.self.x : picture.units[self].x;
    float const selfY = bot ? taken.self.y : picture.units[self].y;
    auto setFight = [&taken](std::size_t slot, std::uint64_t guid, std::int16_t ref)
    {
        taken.units[slot].busy = Busy::Fighting;
        taken.units[slot].fightsGuid = guid;
        taken.units[slot].fightsIndex = ref;
    };
    std::array<bool, PICTURE_SIZE> given{};
    given[static_cast<std::size_t>(target)] = true;
    if (bot)
    {
        taken.self.fightsGuid = aim.guid;
        taken.self.fightsIndex = target;
    }
    else
    {
        given[static_cast<std::size_t>(self)] = true;
        setFight(static_cast<std::size_t>(self), aim.guid, target);
    }
    if (!Fights(aim))
        setFight(static_cast<std::size_t>(target), selfGuid, self);
    if (aim.type == UnitType::Creature)
    {
        auto join = [&](std::size_t slot, JoinClause clause)
        {
            Seen const& unit = picture.units[slot];
            if (given[slot] || unit.busy == Busy::Dead || Fights(unit))
                return;
            given[slot] = true;
            setFight(slot, selfGuid, self);
            if (clauses)
                clauses[joined.size] = clause;
            if (clause == JoinClause::Formation)
                joined.formation |= UnitBit(slot);
            joined.refs[joined.size++] = static_cast<std::int16_t>(slot);
        };
        for (std::uint8_t i = 0; i < joins.size; ++i)
            if (joins.refs[i] >= 0 && joins.refs[i] < picture.count)
            {
                std::size_t const slot = static_cast<std::size_t>(joins.refs[i]);
                join(slot, (joins.formation & UnitBit(slot)) ? JoinClause::Formation : JoinClause::Call);
            }
        Approach const approach = ApproachOf(picture, self, target);
        PullWay const way = pulled ? pull : PullWay{&approach, 1};
        for (std::size_t i = 0; i < picture.count; ++i)
            for (std::size_t p = 0; p < way.count && !given[i] && !Fights(picture.units[i]); ++p)
            {
                bool const endSees = p + 1 == way.count && picture.units[i].endSees && !(endBlind & UnitBit(i));
                JoinClause const clause = ApproachClause(picture.units[i], way.pieces[p], endSees);
                if (clause != JoinClause::None)
                    join(i, clause);
            }
    }
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (!given[i] && !Fights(unit) && StandsBy(unit, selfX, selfY))
        {
            given[i] = true;
            setFight(i, aim.guid, target);
        }
    }
    return taken;
}

// AS.65: a walk to one target among others (a quest order's held creature, a gathering stop) that finds no way round
// passes that target over and the caller picks another; it ends its order or status at this many in one of them
constexpr std::uint8_t WAY_BLOCKED_PASSES = 3;

// Whether this blocked walk passes its target over (true) or ends the order or status. A walk to a target, or to an
// order's field spot (AV.27), counts in `passes`, which the caller keeps per order or status; a walk to any other place
// of its own ends it at once
constexpr bool PassesBlocked(bool toTarget, std::uint8_t& passes)
{
    if (!toTarget)
        return false;
    if (passes < 255)
        ++passes;
    return passes < WAY_BLOCKED_PASSES;
}

// `target`'s predicate (§3.9 part 2), one function for both callers: the bot's side at its health less the reserve
// holds the fight's weight. JudgeTarget asks it of a fight it would start, JudgeFight (§3.10 part 1, rule (a)) of the
// fight it is in
constexpr bool Takes(std::uint32_t ours, std::uint32_t weight) { return ours >= weight; }

// `target` (§3.8, §3.9 part 2): the sides around `self` on the picture as it would be (AsTaken), with `self` weighed at
// its health less RESERVE (StrengthKeptAt; whoever stands beside it whole): it takes when `ours` holds the fight's
// `weight`. `careful` (the stretch after a death, set by the caller) keeps CARE_RESERVE instead and takes only a fight
// with the target alone: one enemy on the picture as it would be. `reason` is Strong when the target's own strength is
// above `ours`, else Many; Unknown (leave) when the target is not a living unit of the picture other than `self`.
// `joins` are slots of this picture; `endBlind` the units the approach's end does not see (AsTaken). `pull`: the fight
// judged where the bot draws the target to. AX7c: `held`, a joiner that does not act, NOT_IN_PICTURE for none;
// `clauses` gets the clause of each unit of the answer's `joins`
inline TargetAnswer JudgeFightOn(Picture const& picture, std::int16_t self, std::int16_t target, UnitList const& joins,
                                 bool careful, std::uint32_t endBlind, PullWay const& pull, std::int16_t held,
                                 std::array<JoinClause, PICTURE_SIZE>& clauses)
{
    TargetAnswer answer;
    bool const selfLiving =
        self == THE_BOT || (self >= 0 && self < picture.count && picture.units[self].busy != Busy::Dead);
    if (!selfLiving || target < 0 || target >= picture.count || target == self ||
        picture.units[target].busy == Busy::Dead)
        return answer;
    answer.raise = picture.units[target].healthRaise;
    Picture const taken = AsTaken(picture, self, target, joins, answer.joins, endBlind, clauses.data(), pull);
    for (std::size_t i = 0; i < answer.joins.size && i < JOINERS_NAMED; ++i)
        answer.named[i] = {picture.units[answer.joins.refs[i]].entry, clauses[i]};
    Sides const sides = SidesAround(taken, self);
    bool const alone = sides.against.size == 1 && sides.against.refs[0] == target;
    answer.others = static_cast<std::uint8_t>(sides.against.size > 0 ? sides.against.size - 1 : 0);
    std::uint64_t const selfGuid = self == THE_BOT ? picture.self.guid : picture.units[self].guid;
    for (std::uint8_t i = 0; i < sides.beside.size; ++i)
    {
        std::int16_t const ref = sides.beside.refs[i];
        answer.mates += ref == THE_BOT || !selfGuid || picture.units[ref].ownerGuid != selfGuid;
    }
    answer.ours = StrengthKeptAt(taken, self, careful ? CARE_RESERVE : RESERVE) + StrengthOf(taken, sides.beside);
    answer.weight = PriceOf(taken, sides.against, held);
    double full = StrengthWholeAt(taken, self);
    for (std::uint8_t i = 0; i < sides.beside.size; ++i)
        full += StrengthWholeAt(taken, sides.beside.refs[i]);
    double const share = full > 0.0 ? answer.weight / full : 1.0;
    answer.healthLost = static_cast<float>(std::min(1.0, share * share));
    answer.take = Takes(answer.ours, answer.weight) && (!careful || alone);
    if (!answer.take)
        answer.reason = StrengthAt(picture, target) > answer.ours ? TargetReason::Strong : TargetReason::Many;
    else
        answer.reason = TargetReason::None;
    return answer;
}

// AX7c: `joins` with whom the held one brings as it wakes; one already named keeps its mark
inline UnitList WithBrought(UnitList joins, Hold const& hold, std::size_t count)
{
    std::uint32_t named = 0;
    for (std::uint8_t i = 0; i < joins.size; ++i)
        if (joins.refs[i] >= 0)
            named |= UnitBit(static_cast<std::size_t>(joins.refs[i]));
    for (std::size_t i = 0; i < count && joins.size < PICTURE_SIZE; ++i)
        if (hold.brings & ~named & UnitBit(i))
        {
            joins.refs[joins.size++] = static_cast<std::int16_t>(i);
            joins.formation |= hold.formation & UnitBit(i);
        }
    return joins;
}

// `target` as every caller asks it (JudgeFightOn). AX7c: a fight the bot alone leaves as `many` is judged again with
// one joiner held first, for each of `holds` that joins by the call or its formation: one that joins by its reach or on
// its way comes before the bot can hold it. The cheapest such fight the bot takes is the answer, on a tie the one whose
// held unit stands nearest to the bot. Never careful, never with a mate beside the bot, never for a player's or a
// pet's fight. Without a hold that turns the answer it is the plain one, unchanged. AZ11: one of the other side's
// people is left as `town`, with the figures of that fight and no pull or hold asked
inline TargetAnswer JudgeTarget(Picture const& picture, std::int16_t self, std::int16_t target, UnitList const& joins,
                                bool careful = false, std::uint32_t endBlind = 0, PullWay const& pull = {},
                                HoldSet const& holds = NO_HOLDS)
{
    std::array<JoinClause, PICTURE_SIZE> clauses{};
    TargetAnswer plain = JudgeFightOn(picture, self, target, joins, careful, endBlind, pull, NOT_IN_PICTURE, clauses);
    if (plain.reason != TargetReason::Unknown && LeftAsTown(picture, target))
    {
        plain.take = false;
        plain.reason = TargetReason::Town;
        return plain;
    }
    if (!holds.count || plain.reason != TargetReason::Many || self != THE_BOT || careful || plain.mates ||
        picture.units[target].type != UnitType::Creature)
        return plain;
    TargetAnswer best = plain;
    float bestYards = 0.0f;
    for (std::size_t h = 0; h < holds.count && h < holds.list.size(); ++h)
    {
        Hold const& hold = holds.list[h];
        bool holdable = false;
        for (std::uint8_t i = 0; i < plain.joins.size && !holdable; ++i)
            holdable = plain.joins.refs[i] == hold.slot &&
                       (clauses[i] == JoinClause::Call || clauses[i] == JoinClause::Formation);
        if (!hold.spell || !holdable)
            continue;
        std::array<JoinClause, PICTURE_SIZE> heldClauses{};
        TargetAnswer answer = JudgeFightOn(picture, self, target, WithBrought(joins, hold, picture.count), careful,
                                           endBlind, pull, hold.slot, heldClauses);
        if (!answer.take || answer.mates)
            continue;
        Seen const& unit = picture.units[hold.slot];
        float const yards = PlanarDistance(picture.self.x, picture.self.y, unit.x, unit.y);
        if (best.take && (answer.weight > best.weight || (answer.weight == best.weight && yards >= bestYards)))
            continue;
        answer.holds = unit.guid;
        answer.holdSpell = hold.spell;
        best = answer;
        bestYards = yards;
    }
    return best;
}
}  // namespace AwarenessRules

#endif
