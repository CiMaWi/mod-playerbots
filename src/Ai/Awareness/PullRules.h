/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PULLRULES_H
#define _PLAYERBOT_PULLRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "AwarenessRules.h"
#include "WayCircleRules.h"
#include "WayRoundRules.h"

// The plan of a pull (awareness-supervised INTERFACE.md §5): where one creature shall notice the bot, or is shot from,
// and where it is fought, so that no other comes. Game-free, no allocation, for the selftest
// (tests/pull-rules-selftest.cpp)
namespace PullRules
{
using AwarenessRules::Approach;
using AwarenessRules::Picture;
using AwarenessRules::Seen;
using WayRoundRules::Circle;
using WayRoundRules::Entry;
using WayRoundRules::Spot;
using WayRoundRules::Yards;

// Tuning values
constexpr float CALL_MARGIN_YARDS = 3.0f;    // added to the radius of the engine's call for help
constexpr float STAND_CLEAR_YARDS = 10.0f;   // the stand point, outside every other circle
constexpr float NOTICE_CLEAR_YARDS = 6.0f;   // the notice point, outside every other circle
constexpr float WAY_WIDER_YARDS = 3.0f;      // the way keeps this far outside: what `target` counts as noticed
constexpr float NOTICE_INSIDE_YARDS = 1.0f;  // the notice point lies this far inside the target's circle
constexpr float OUTSIDE_YARDS = 2.0f;        // ... and the way reaches it from this far outside
constexpr float MELEE_YARDS = 4.0f;          // no nearer than this to the target
constexpr float LEASH_YARDS = 30.0f;         // the core's CreatureLeashRadius
constexpr float LEASH_MARGIN_YARDS = 5.0f;
// A shooter stands outside its target's circle where the leash leaves a step of the floor for that; else it may be
// noticed on its way there, which draws the target as well
constexpr float SHOT_OUTSIDE_YARDS = LEASH_YARDS - LEASH_MARGIN_YARDS - WayRoundRules::FLOOR_STEP_YARDS;
constexpr float NOTICE_WAIT_SECONDS = 3.0f;  // at the notice point, then nearer
constexpr float COMES_SECONDS = 3.0f;        // at the stand point, for the target to come up
// ... from where it was shot, or round a corner: a caster casts on for up to 4 s before it follows, then up to 25 yd
constexpr float COMES_FAR_SECONDS = 8.0f;
constexpr float CORNER_YARDS = 15.0f;      // from the notice point to a stand point out of an enemy's sight
constexpr float KEEPS_SLACK_YARDS = 0.1f;  // rounding, when a kept plan is read again
constexpr float PULL_SECONDS = 30.0f;      // from the first step to the fight at the stand point
constexpr float FAR_REST_SHARE = 1.25f;    // of the line beyond the rim of the sight, for the time of the way there

constexpr std::size_t SECTORS = 32;     // directions from the target; one stand point is asked about in each
constexpr std::size_t WAYS_MAX = 3;     // way searches of one plan, one in a call (AV.53)
constexpr std::uint8_t CALLS_MAX = 4;   // of one plan: every half second, a bot stands no longer than 2 s for it
constexpr unsigned QUESTIONS_MAX = 24;  // of floor and sight in one call
constexpr int SHOT_PLACES = 7;          // asked in one direction, from the farthest to the nearest
constexpr int CORNER_NEARER = 3;        // stand points of one direction asked about before the farthest
constexpr int CORNER_TURNS = 3;         // directions to either side in which the bot may be noticed
static_assert(3 * SHOT_PLACES + 1 <= QUESTIONS_MAX, "a direction must fit into a call");
static_assert(1 + CORNER_NEARER + 1 + 6 * CORNER_TURNS + 1 <= QUESTIONS_MAX, "... also one with a corner");

// Why there is no pull; in the order the tests are made, so the last one any stand point came to is the answer
enum class NoPull : std::uint8_t
{
    None,
    Unknown,  // the target is no living creature of the picture
    Busy,     // it or the bot fights
    Company,  // one that would answer its call stands beside it: a group
    Leash,    // no ground near enough to its home and far enough from it
    Stand,    // ... that lies outside the other circles
    Call,     // on the way there its call reaches another
    Notice,   // no place to be noticed or to shoot from outside the other circles
    Ground,   // the straight way back to the stand point has no floor
    Sight,    // the target is not seen from there
    Corner,   // an enemy that shoots: no ground out of its sight near where it notices the bot
    Way,      // no way to the notice point
    Joins,    // another joins on the way
    Late,     // it takes too long
    Strong,   // too strong alone, here or without the helpers at the stand point
    NotYet,   // this call's questions are used up: ask again with the same Tried
    Failed,   // never Find's: a pull of it was begun and ended without a fight (PullActRules.h)
    Count
};

constexpr char const* Word(NoPull why)
{
    constexpr std::array<char const*, static_cast<std::size_t>(NoPull::Count)> WORDS{
        "none",  "unknown", "busy", "company", "leash", "stand",  "call",    "notice", "ground",
        "sight", "corner",  "way",  "joins",   "late",  "strong", "not_yet", "failed"};
    return why < NoPull::Count ? WORDS[static_cast<std::size_t>(why)] : "?";
}

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    OthersOpen,
    NoticeAnywhere,
    NoticedAnyHeight,
    StandAnywhere,
    CallsAtItsPlaceOnly,
    JoinsNotAsked,
    NoLeash,
    NoTime,
    CompanyIgnored,
    CompanyNoMargin,
    WaitsForStanding,
    OnlyNeighbourMoves,
    GroundNotAsked,
    SightNotAsked,
    AnyStrength,
    FarthestStand,
    ShootsNoticed,
    WaysAtOnce,
    QuestionsNotCounted,
    TriedForgotten,
    CallsNotCounted,
    ShooterFollows,
    CornerAnywhere,
    NeverAtItsPlace,
    AtItsPlaceFirst,
    NeverFar,
    FarInSight
};

#ifdef PULL_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

struct Input
{
    Picture const* picture = nullptr;
    std::int16_t target = AwarenessRules::NOT_IN_PICTURE;
    Spot leash;  // the centre of the target's leash (Awareness::LeashPoint)
    // Bot, speed, circles, players and numbers of the walk's question; its goal and route are the plan's
    WayRoundRules::Input way;
    WayRoundRules::Floor const* floor = nullptr;  // read around the bot; its cells are the stand points
    float spentSeconds = 0.0f;  // since the pull's first step, when the plan is asked again on the way
    float callRadius = 10.0f;   // the core's CreatureFamilyAssistanceRadius
    // The range of an attack from afar; 0: none, the bot goes to be noticed
    float shotYards = 0.0f;
    float shotLeastYards = 0.0f;
    bool closes = false;   // it only opens from afar and fights hand to hand, as a bot without a shot does
    bool careful = false;  // AwarenessRules::JudgeTarget's
};

struct Plan
{
    NoPull why = NoPull::Unknown;
    std::uint64_t creature = 0;  // the other one that is in the way
    bool wait = false;           // it moves: the same question may have another answer soon
    bool shoots = false;         // from `open`; else the bot is noticed there
    bool corner = false;         // `stand` is out of the sight of the target, which shoots
    bool outOfSight = false;     // `open` is out of sight: the way ends at the rim of the sight, not there
    Spot open;
    Spot stand;
    WayRoundRules::Way way;              // to `open`
    float seconds = 0.0f;                // at most, until the fight at `stand`
    float comesSeconds = COMES_SECONDS;  // at `stand`, for the target to come up; 0: it is attacked from there

    bool Found() const { return why == NoPull::None; }
};

// What the calls about one target have tried, kept by the caller from a `NotYet` to the next call; every other answer
// empties it. Empty it, too, when the target has gone on: the directions are the target's
struct Tried
{
    std::uint32_t sectors = 0;
    std::uint32_t opens = 0;  // directions of a corner's notice points whose way was asked
    bool here = false;        // no corner: the directions are those to its own place
    std::uint8_t ways = 0;
    std::uint8_t calls = 0;
    NoPull why = NoPull::Unknown;  // the plan's, so far
    std::uint64_t creature = 0;
    bool wait = false;
};

// How far the spot lies outside the circle, wherever its creature goes; NO_WAY off its height band
inline float EdgeOn(Circle const& circle, Spot const& spot)
{
    float least = WayRoundRules::NO_WAY;
    Spot from = circle.at;
    for (std::size_t i = 0; i <= circle.aheadCount; ++i)
    {
        Spot const& to = i < circle.aheadCount ? circle.ahead[i] : from;
        float const apart = std::max(spot.z - std::max(from.z, to.z), std::min(from.z, to.z) - spot.z);
        if (apart <= circle.bandYards + WayRoundRules::BAND_MARGIN_YARDS)
            least = std::min(
                least, AwarenessRules::SegmentDistance(from.x, from.y, to.x, to.y, spot.x, spot.y) - circle.radius);
        from = to;
    }
    return least;
}

// Whether both places of a found plan still keep their distances from every circle but the target's
inline bool Keeps(Spot const& open, Spot const& stand, std::uint64_t target, Circle const* circles, std::size_t count)
{
    return std::none_of(circles, circles + count,
                        [&](Circle const& circle)
                        {
                            return circle.id != target &&
                                   (EdgeOn(circle, open) + KEEPS_SLACK_YARDS < NOTICE_CLEAR_YARDS ||
                                    EdgeOn(circle, stand) + KEEPS_SLACK_YARDS < STAND_CLEAR_YARDS);
                        });
}

// The pieces the bot goes on a found plan, as the plan asked them: its way, then back to the stand point.
// AwarenessRules::JudgeTarget takes them; returns their number
inline std::size_t PiecesOf(Plan const& plan, float speed, std::array<Approach, WayRoundRules::WAY_MAX + 1>& pieces)
{
    std::size_t count = 0;
    float seconds = 0.0f;
    auto const add = [&](Spot const& a, Spot const& b) { pieces[count++] = {a.x, a.y, a.z, b.x, b.y, b.z, seconds}; };
    for (std::size_t i = 0; i + 1 < plan.way.count; ++i)
    {
        seconds += Yards(plan.way.points[i], plan.way.points[i + 1]) / speed;
        add(plan.way.points[i], plan.way.points[i + 1]);
    }
    seconds = plan.seconds;
    add(plan.open, plan.stand);
    return count;
}

template <class Asks>
class Finder
{
public:
    Finder(Input const& in, Tried& tried, Asks& asks) : _in(in), _picture(*in.picture), _tried(tried), _asks(asks) {}

    // The tests that need no floor and no question of the map; None: a plan may be looked for
    Plan const& Ahead()
    {
        if (_in.target < 0 || _in.target >= _picture.count || _in.way.speed <= 0.0f)
            return _plan;
        Seen const& target = Target();
        if (target.type != AwarenessRules::UnitType::Creature || target.busy == AwarenessRules::Busy::Dead)
            return _plan;
        if (target.busy == AwarenessRules::Busy::Fighting || target.busy == AwarenessRules::Busy::Evading ||
            _picture.self.fightsGuid)
            return Refused(NoPull::Busy);
        _at = {target.x, target.y, target.z};
        if (!TakenAlone({_picture.self.x, _picture.self.y, _picture.self.z}))
            return Refused(NoPull::Strong);
        if (!HasCompany())
            _plan.why = NoPull::None;
        return _plan;
    }

    Plan Find()
    {
        Search();
        // Asked often enough: what was tried is the answer. A call that was not enough has tried one direction at least
        if (_plan.why == NoPull::NotYet && ++_tried.calls >= CALLS_MAX && !Wrong(Mutant::CallsNotCounted))
            Resume();
        if (_plan.why != NoPull::NotYet)
            _tried = {};
        return _plan;
    }

private:
    struct Candidate
    {
        float yards;
        float botYards;
        std::uint16_t step;  // how many of the floor's steps farther than it need be
        std::uint16_t cell;
    };

    Plan const& Search()
    {
        if (!_in.floor || !Ahead().Found())
            return _plan;
        Circles();
        Reaches();
        if (OffTheFloor())
            return Refused(NoPull::Notice);
        _plan.why = NoPull::Leash;
        Collect();

        if (_tried.sectors || _tried.here)
            Resume();
        if (Target().casts && Closes() && !Wrong(Mutant::ShooterFollows))
            return OutOfSight();
        for (std::size_t i = 0; i < _count && _tried.ways < WAYS_MAX; ++i)
        {
            Spot const& stand = StandAt(_order[i].cell);
            float const yards = _order[i].yards;
            std::size_t const sector = SectorOf(stand);
            if (!(_tried.sectors >> sector & 1u) && Passes(stand, yards) &&
                Answered(sector, [&] { return Asked(stand, yards); }))
                return _plan;
        }
        return _plan;
    }

    // An enemy that shoots stands and casts, and follows one that is out of its sight: it is drawn round a corner. With
    // none it is fought where it stands, if nobody joins there
    Plan const& OutOfSight()
    {
        for (std::size_t i = 0; i < _count && _tried.ways < WAYS_MAX && !_tried.here; ++i)
        {
            Spot const& stand = StandAt(_order[i].cell);
            std::size_t const sector = SectorOf(stand);
            if (!(_tried.sectors >> sector & 1u) && !Wrong(Mutant::AtItsPlaceFirst) && Stands(stand) &&
                Answered(sector, [&] { return Cornered(i, sector); }))
                return _plan;
        }
        if (!_tried.here)
        {
            _tried.here = true;
            _tried.sectors = 0;
        }
        float const towards = std::atan2(Bot().y - _at.y, Bot().x - _at.x);
        for (std::size_t turn = 0; turn < SECTORS && _tried.ways < WAYS_MAX && !Wrong(Mutant::NeverAtItsPlace); ++turn)
        {
            float const angle = towards + Turned(turn);
            Spot stand;
            Spot open;
            if ((_tried.sectors >> turn & 1u) || !OnFloor(angle, MELEE_YARDS, stand) ||
                !OnFloor(angle, _nearest, open) || (_tried.opens >> SectorOf(open) & 1u) || !NearHome(stand) ||
                !NearHome(open) || !Stands(stand) || !OpensAt(open, stand))
                continue;
            if (Answered(turn,
                         [&]
                         {
                             if (!Sees(open, _at))
                                 return Falls(NoPull::Sight);
                             return Floored(open, stand) ? Planned(open, stand, COMES_SECONDS) : Falls(NoPull::Ground);
                         }))
                return _plan;
        }
        return _plan;
    }

    // Asks about one direction. True: the call is over, with a plan or without
    template <class Ask>
    bool Answered(std::size_t sector, Ask&& ask)
    {
        std::uint8_t const ways = _tried.ways;
        bool const may = (!_wayAsked || Wrong(Mutant::WaysAtOnce)) && MayAsk();
        if (may && ask())
            return true;
        // Cut short, the direction is asked again first of all
        if (!may || _cut)
        {
            Refused(NoPull::NotYet);
            return true;
        }
        _wayAsked = _wayAsked || _tried.ways != ways;
        if (!Wrong(Mutant::TriedForgotten))
            _tried.sectors |= 1u << sector;
        _tried.why = _plan.why;
        _tried.creature = _plan.creature;
        _tried.wait = _plan.wait;
        return false;
    }

    // The bot fights the target hand to hand
    bool Closes() const { return _in.shotYards <= 0.0f || _in.closes; }

    // One direction's step, to either side by turns: 0, 1, -1, 2, ...
    static float Turned(std::size_t turn)
    {
        constexpr float STEP = 2.0f * 3.14159265f / static_cast<float>(SECTORS);
        float const steps = static_cast<float>((turn + 1) / 2);
        return (turn % 2 ? steps : -steps) * STEP;
    }

    // The place this far from the target in this direction; false: no floor there
    bool OnFloor(float angle, float yards, Spot& spot) const
    {
        spot = {_at.x + yards * std::cos(angle), _at.y + yards * std::sin(angle), _at.z};
        std::uint16_t const cell = _in.floor->CellAt(spot);
        if (cell == WayRoundRules::NO_CELL)
            return false;
        spot.z = _in.floor->cells[cell].at.z;
        return true;
    }

    // Whether its casts do not reach the spot from where it stands. It is away from its home when it wanders
    bool Hidden(Spot const& spot) { return Wrong(Mutant::CornerAnywhere) || (Counted() && !_asks.Casts(_at, spot)); }
    bool HiddenFromHome(Spot const& spot)
    {
        Spot const home{Target().homeX, Target().homeY, Target().homeZ};
        return Yards(home, _at) <= WayRoundRules::SAME_PLACE_YARDS || Wrong(Mutant::CornerAnywhere) ||
               (Counted() && !_asks.Casts(home, spot));
    }

    // A stand point out of its sight in this direction, the first of which is _order[first], and beside it the place
    // where the bot is noticed or shoots
    bool Cornered(std::size_t first, std::size_t sector)
    {
        std::array<Spot, CORNER_NEARER> nearer;
        int count = 0;
        Spot stand;
        for (std::size_t i = first; i < _count; ++i)
        {
            Spot const& spot = StandAt(_order[i].cell);
            if (SectorOf(spot) != sector || !Stands(spot))
                continue;
            if (count < CORNER_NEARER)
                nearer[static_cast<std::size_t>(count++)] = spot;
            stand = spot;
        }
        // What hides the nearer ground hides the farthest: a direction in its sight costs one question
        if (!Hidden(stand))
            return Falls(NoPull::Corner);
        for (int i = 0; i < count; ++i)
            if (Spot const& spot = nearer[static_cast<std::size_t>(i)]; Yards(spot, stand) > 0.0f && Hidden(spot))
            {
                stand = spot;
                break;
            }
        if (_cut || !HiddenFromHome(stand))
            return Falls(NoPull::Corner);
        float const angle = std::atan2(stand.y - _at.y, stand.x - _at.x);
        for (std::size_t turn = 1; turn <= 2 * CORNER_TURNS; ++turn)
        {
            Spot open;
            if (!OnFloor(angle + Turned(turn), _nearest, open) || (_tried.opens >> SectorOf(open) & 1u) ||
                Yards(open, stand) > CORNER_YARDS || !NearHome(open))
                continue;
            // It comes by the notice point
            if (!Unheard(_at, open) || !Unheard(open, stand) || !OpensAt(open, stand))
                continue;
            if (!Sees(open, _at) || !Floored(open, stand) || !Sees(stand, open))
            {
                if (_cut)
                    return false;
                continue;
            }
            std::uint8_t const ways = _tried.ways;
            bool const found = Planned(open, stand, COMES_FAR_SECONDS);
            _plan.corner = found;
            if (found || _cut || _tried.ways != ways)
            {
                if (_tried.ways != ways)
                    _tried.opens |= 1u << SectorOf(open);
                return found;
            }
        }
        return Falls(NoPull::Corner);
    }

    Seen const& Target() const { return _picture.units[static_cast<std::size_t>(_in.target)]; }

    Spot const& StandAt(std::uint16_t cell) const { return _in.floor->cells[cell].at; }

    std::size_t SectorOf(Spot const& stand) const
    {
        constexpr float PI = 3.14159265f;
        float const share = (std::atan2(stand.y - _at.y, stand.x - _at.x) + PI) / (2.0f * PI);
        return static_cast<std::size_t>(share * static_cast<float>(SECTORS)) % SECTORS;
    }

    Plan const& Refused(NoPull why)
    {
        _plan.why = why;
        return _plan;
    }

    // The answer so far of the calls before
    void Resume()
    {
        _plan.why = _tried.why;
        _plan.creature = _tried.creature;
        _plan.wait = _tried.wait;
    }

    // A stand point fell out here, because of this creature. The farthest any came is the plan's answer
    bool Falls(NoPull why, std::uint64_t creature = 0)
    {
        if (why < _plan.why)
            return false;
        if (why > _plan.why)
        {
            _plan.why = why;
            _plan.creature = creature;
            _plan.wait = false;
        }
        _plan.wait = _plan.wait || Moves(creature);
        return false;
    }

    bool Moves(std::uint64_t creature) const
    {
        for (std::size_t i = 0; creature && i < _picture.count; ++i)
            if (_picture.units[i].guid == creature)
                return MovesAbout(_picture.units[i]);
        return false;
    }

    static bool MovesAbout(Seen const& unit)
    {
        return WayCircleRules::Moves(unit) || unit.busy == AwarenessRules::Busy::OnPath;
    }

    // The judgement of the fight with the target and nobody else against the bot, which stands there
    bool TakenAlone(Spot const& stand) const
    {
        Picture alone = _picture;
        alone.self.x = stand.x;
        alone.self.y = stand.y;
        alone.self.z = stand.z;
        for (std::size_t i = 0; i < alone.count; ++i)
            if (static_cast<std::int16_t>(i) != _in.target && alone.units[i].side != AwarenessRules::Side::Ally)
                alone.units[i].busy = AwarenessRules::Busy::Dead;
        return Wrong(Mutant::AnyStrength) ||
               AwarenessRules::JudgeTarget(alone, AwarenessRules::THE_BOT, _in.target, {}, _in.careful).take;
    }

    // Whether the unit may answer the target's call, wherever it calls from; the caller is asked once
    bool Answers(std::size_t i)
    {
        std::uint32_t const bit = AwarenessRules::UnitBit(i);
        if (!(_answerAsked & bit))
        {
            _answerAsked |= bit;
            Seen const& unit = _picture.units[i];
            bool const free = unit.busy == AwarenessRules::Busy::Idle || unit.busy == AwarenessRules::Busy::OnPath;
            if (static_cast<std::int16_t>(i) != _in.target && free && unit.type == AwarenessRules::UnitType::Creature &&
                unit.side == AwarenessRules::Side::Enemy && _asks.Answers(static_cast<std::int16_t>(i)))
                _answers |= bit;
        }
        return _answers & bit;
    }

    // How far the unit is from the target's call while that goes from a to b
    static float CallYards(Seen const& unit, Spot const& a, Spot const& b)
    {
        float flat = AwarenessRules::SegmentDistance(a.x, a.y, b.x, b.y, unit.x, unit.y);
        float fromX = unit.x;
        float fromY = unit.y;
        for (std::size_t i = 0; i < unit.aheadCount; ++i)
        {
            flat = std::min(flat, AwarenessRules::SegmentsDistance(a.x, a.y, b.x, b.y, fromX, fromY, unit.aheadX[i],
                                                                   unit.aheadY[i]));
            fromX = unit.aheadX[i];
            fromY = unit.aheadY[i];
        }
        float const height = unit.z - std::clamp(unit.z, std::min(a.z, b.z), std::max(a.z, b.z));
        return std::hypot(std::max(0.0f, flat - unit.estimateRadius), height);
    }

    bool HasCompany()
    {
        if (Wrong(Mutant::CompanyIgnored))
            return false;
        float const radius = _in.callRadius + (Wrong(Mutant::CompanyNoMargin) ? 0.0f : CALL_MARGIN_YARDS);
        // The two part when either of them moves about (AV.56)
        bool const leaves = MovesAbout(Target()) && !Wrong(Mutant::OnlyNeighbourMoves);
        bool stands = false;
        bool any = false;
        for (std::size_t i = 0; i < _picture.count && !stands; ++i)
        {
            Seen const& unit = _picture.units[i];
            if (CallYards(unit, _at, _at) > radius || !Answers(i))
                continue;
            stands = !leaves && !MovesAbout(unit);
            if (!any || stands)
                _plan.creature = unit.guid;
            any = true;
        }
        if (!any)
            return false;
        _plan.why = NoPull::Company;
        _plan.wait = !stands || Wrong(Mutant::WaitsForStanding);
        return true;
    }

    // Every circle but the target's is shut and a little wider. The target's own is shut where it stands now, so that
    // the bot is noticed from the side of the stand point; with no room for it, it may be noticed earlier
    void Circles()
    {
        _circleCount = std::min(_in.way.circleCount, WayRoundRules::CIRCLES_MAX);
        _own = _circleCount;
        for (std::size_t c = 0; c < _circleCount; ++c)
        {
            Circle& circle = _circles[c] = _in.way.circles[c];
            circle.entry = circle.entry == Entry::Unseen || Wrong(Mutant::OthersOpen) ? Entry::Unseen : Entry::Shut;
            circle.radius += WAY_WIDER_YARDS;
            if (circle.id == Target().guid)
                _own = c;
        }
        if (Target().reachYards <= 0.0f)
            return;
        if (_own == _circleCount)
        {
            if (_circleCount == WayRoundRules::CIRCLES_MAX)
                return;
            _circles[_circleCount++] = WayCircleRules::CircleOf(Target(), nullptr, 0.0f, 0.0f);
        }
        else
            _circles[_own].radius -= WAY_WIDER_YARDS;
        Circle& own = _circles[_own];
        own.entry = Entry::Shut;
        own.aheadCount = 0;
        own.at = _at;
        _outside = own.radius + OUTSIDE_YARDS;
    }

    // The floor at the target's place lies above or below its height band: it notices no bot there, and none reaches it
    bool OffTheFloor() const
    {
        if (_in.shotYards > 0.0f || Wrong(Mutant::NoticedAnyHeight))
            return false;
        using WayRoundRules::Floor;
        std::uint16_t cell = _in.floor->FirstAt(Floor::Index(_at.x), Floor::Index(_at.y));
        bool const any = cell != WayRoundRules::NO_CELL;
        float const band = Target().bandYards + WayRoundRules::BAND_MARGIN_YARDS;
        while (cell != WayRoundRules::NO_CELL && std::fabs(_in.floor->cells[cell].at.z - _at.z) > band)
            cell = _in.floor->next[cell];
        return any && cell == WayRoundRules::NO_CELL;
    }

    // How near to the target the bot opens and stands
    void Reaches()
    {
        if (_in.shotYards > 0.0f)
        {
            float const unnoticed = Wrong(Mutant::ShootsNoticed) ? 0.0f : _outside;
            _nearest =
                std::max({MELEE_YARDS, _in.shotLeastYards, std::min({unnoticed, _in.shotYards, SHOT_OUTSIDE_YARDS})});
            _farthest = std::max(_nearest, _in.shotYards);
        }
        else
            _nearest = _farthest = std::max(MELEE_YARDS, Target().reachYards - NOTICE_INSIDE_YARDS);
    }

    // The spot's least distance outside every other circle, wherever its creature goes, and whose that is
    float ClearAt(Spot const& spot, std::uint64_t& whose) const
    {
        float least = WayRoundRules::NO_WAY;
        for (std::size_t c = 0; c < _circleCount; ++c)
            if (float const edge = c == _own ? least : EdgeOn(_circles[c], spot) + WAY_WIDER_YARDS; edge < least)
            {
                least = edge;
                whose = _circles[c].id;
            }
        return least;
    }

    // The stand points far enough from the target and near enough to its home, the nearest to the target first. Within
    // a step of the floor all are as near: there the one nearest to the bot is first. Out of its sight every place is
    // far enough
    void Collect()
    {
        float const nearest = Target().casts && Closes() && !Wrong(Mutant::ShooterFollows) ? MELEE_YARDS : _nearest;
        for (std::size_t c = 0; c < _in.floor->count; ++c)
        {
            Spot const& stand = StandAt(static_cast<std::uint16_t>(c));
            float const yards = Yards(stand, _at);
            if (yards >= nearest && (NearHome(stand) || Wrong(Mutant::NoLeash)))
                _order[_count++] = {yards, Yards(stand, Bot()),
                                    static_cast<std::uint16_t>((yards - nearest) / WayRoundRules::FLOOR_STEP_YARDS),
                                    static_cast<std::uint16_t>(c)};
        }
        std::sort(_order.begin(), _order.begin() + static_cast<std::ptrdiff_t>(_count),
                  [](Candidate const& a, Candidate const& b)
                  {
                      if (a.step != b.step)
                          return (a.step < b.step) != Wrong(Mutant::FarthestStand);
                      return a.botYards != b.botYards ? a.botYards < b.botYards : a.cell < b.cell;
                  });
    }

    bool NearHome(Spot const& spot) const
    {
        return std::hypot(spot.x - _in.leash.x, spot.y - _in.leash.y) <= LEASH_YARDS - LEASH_MARGIN_YARDS;
    }

    // The place this far from the target towards the stand point, on the floor's height
    Spot Towards(Spot const& stand, float yards, float standYards) const
    {
        if (yards >= standYards)
            return stand;
        Spot spot = WayRoundRules::Between(_at, stand, yards / standYards);
        if (std::uint16_t const cell = _in.floor->CellAt(spot); cell != WayRoundRules::NO_CELL)
            spot.z = _in.floor->cells[cell].at.z;
        return spot;
    }

    // The tests that ask nobody
    bool Passes(Spot const& stand, float yards)
    {
        // A shooter's own place is only known when the sight was asked
        return Stands(stand) && (_in.shotYards > 0.0f || OpensAt(Towards(stand, _nearest, yards), stand));
    }

    bool Stands(Spot const& stand)
    {
        std::uint64_t whose = 0;
        if (ClearAt(stand, whose) < STAND_CLEAR_YARDS && !Wrong(Mutant::StandAnywhere))
            return Falls(NoPull::Stand, whose);
        return Unheard(_at, stand);
    }

    // Whether its call reaches nobody while it goes from a to b
    bool Unheard(Spot const& a, Spot const& b)
    {
        for (std::size_t i = 0; i < _picture.count && !Wrong(Mutant::CallsAtItsPlaceOnly); ++i)
            if (CallYards(_picture.units[i], a, b) <= _in.callRadius + CALL_MARGIN_YARDS && Answers(i))
                return Falls(NoPull::Call, _picture.units[i].guid);
        return true;
    }

    bool OpensAt(Spot const& open, Spot const& stand)
    {
        std::uint64_t whose = 0;
        if (ClearAt(open, whose) < NOTICE_CLEAR_YARDS && !Wrong(Mutant::NoticeAnywhere))
            return Falls(NoPull::Notice, whose);
        // The soonest it can be there: one that comes in this time comes in any
        float const seconds = std::max(0.1f, (Yards(Bot(), open) + Yards(open, stand)) / _in.way.speed);
        if (std::uint64_t const joiner = JoinerOn(open, stand, seconds, true))
            return Falls(NoPull::Joins, joiner);
        return true;
    }

    Spot const& Bot() const { return _in.way.bot; }

    // The first one that joins while the bot goes from a to b, there after `seconds` (`target`'s clauses)
    std::uint64_t JoinerOn(Spot const& a, Spot const& b, float seconds, bool end) const
    {
        if (Wrong(Mutant::JoinsNotAsked))
            return 0;
        Approach const approach{a.x, a.y, a.z, b.x, b.y, b.z, seconds};
        for (std::size_t i = 0; i < _picture.count; ++i)
        {
            Seen const& unit = _picture.units[i];
            if (static_cast<std::int16_t>(i) != _in.target && !AwarenessRules::Fights(unit) &&
                AwarenessRules::JoinsOnApproach(unit, approach, end && unit.endSees))
                return unit.guid;
        }
        return 0;
    }

    bool MayAsk() const { return _questions < QUESTIONS_MAX || Wrong(Mutant::QuestionsNotCounted); }

    // One question less; false: none is left in this call
    bool Counted()
    {
        _cut = _cut || !MayAsk();
        ++_questions;
        return !_cut;
    }

    bool Floored(Spot const& a, Spot const& b)
    {
        float const yards = Yards(a, b);
        return yards <= WayRoundRules::REACH_SLACK_YARDS || Wrong(Mutant::GroundNotAsked) ||
               (Counted() && _asks.Ground(a, b) + WayRoundRules::REACH_SLACK_YARDS >= yards);
    }

    bool Sees(Spot const& a, Spot const& b) { return Wrong(Mutant::SightNotAsked) || (Counted() && _asks.Sees(a, b)); }

    // The tests that ask the map, and the plan
    bool Asked(Spot const& stand, float yards)
    {
        bool const shoots = _in.shotYards > 0.0f;
        float const farthest = std::min(_farthest, yards);
        for (int place = 0; place < SHOT_PLACES; ++place)
        {
            float const from =
                farthest - (farthest - _nearest) * static_cast<float>(place) / static_cast<float>(SHOT_PLACES - 1);
            Spot const open = Towards(stand, from, yards);
            if (shoots && !OpensAt(open, stand))
                return false;
            if (!Floored(open, stand))
                return Falls(NoPull::Ground);
            if (Sees(open, _at) && (Yards(open, stand) <= 0.0f || Sees(stand, open)))
                return Planned(open, stand, !Closes() ? 0.0f : shoots ? COMES_FAR_SECONDS : COMES_SECONDS);
            if (_cut || farthest <= _nearest)
                break;
        }
        return Falls(NoPull::Sight);
    }

    bool Planned(Spot const& open, Spot const& stand, float comesSeconds)
    {
        bool const shoots = _in.shotYards > 0.0f;
        // The way ends outside the target's circle, the last piece into it is straight
        float const openYards = Yards(open, _at);
        Spot end = open;
        if (openYards > 0.0f && openYards < _outside)
        {
            end = WayRoundRules::Between(_at, open, _outside / openYards);
            if (std::uint16_t const cell = _in.floor->CellAt(end); cell != WayRoundRules::NO_CELL)
                end.z = _in.floor->cells[cell].at.z;
            if (!Floored(end, open))
                return Falls(NoPull::Ground);
        }
        std::array<Spot, 2> const route{Bot(), end};
        WayRoundRules::Input way = _in.way;
        way.goal = end;
        way.route = route.data();
        way.routeCount = route.size();
        way.final = true;
        way.circles = _circles.data();
        way.circleCount = _circleCount;
        ++_tried.ways;
        WayRoundRules::Answer const answer = _asks.Way(way);
        bool const found =
            answer.result == WayRoundRules::Result::Clear || answer.result == WayRoundRules::Result::Round;
        if (!found || !answer.way.count || answer.way.count == WayRoundRules::WAY_MAX)
            return Falls(NoPull::Way);
        // Out of sight the way leads to the rim of the sight: the bot goes there and asks again
        float const rest = Yards(answer.way.points[answer.way.count - 1], end);
        bool const outOfSight = rest > WayRoundRules::SAME_PLACE_YARDS;
        if (outOfSight && (Wrong(Mutant::NeverFar) ||
                           (Yards(Bot(), end) <= _in.way.numbers.sightYards && !Wrong(Mutant::FarInSight))))
            return Falls(NoPull::Way);
        WayRoundRules::Way to = answer.way;
        if (!outOfSight && Yards(end, open) > 0.0f)
            to.points[to.count++] = open;

        float seconds = 0.0f;
        for (std::size_t i = 0; i + 1 < to.count; ++i)
        {
            seconds += Yards(to.points[i], to.points[i + 1]) / _in.way.speed;
            if (std::uint64_t const joiner = JoinerOn(to.points[i], to.points[i + 1], seconds, false))
                return Falls(NoPull::Joins, joiner);
        }
        if (outOfSight)
            seconds += FAR_REST_SHARE * rest / _in.way.speed;
        seconds += NOTICE_WAIT_SECONDS;
        // Not noticed, it goes nearer, and all of that back
        if (!shoots)
            seconds += 2.0f * (openYards - MELEE_YARDS) / _in.way.speed;
        seconds += Yards(open, stand) / _in.way.speed;
        if (std::uint64_t const joiner = JoinerOn(open, stand, seconds, true))
            return Falls(NoPull::Joins, joiner);
        if (seconds + _in.spentSeconds > PULL_SECONDS && !Wrong(Mutant::NoTime))
            return Falls(NoPull::Late);
        if (!TakenAlone(stand))
            return Falls(NoPull::Strong);
        _plan.why = NoPull::None;
        _plan.creature = 0;
        _plan.wait = false;
        _plan.shoots = shoots;
        _plan.open = open;
        _plan.stand = stand;
        _plan.way = to;
        _plan.outOfSight = outOfSight;
        _plan.seconds = seconds;
        _plan.comesSeconds = comesSeconds;
        return true;
    }

    Input const& _in;
    Picture const& _picture;
    Tried& _tried;
    Asks& _asks;
    Plan _plan;
    unsigned _questions = 0;
    bool _cut = false;  // a question more was needed
    bool _wayAsked = false;
    Spot _at;
    std::uint32_t _answerAsked = 0;
    std::uint32_t _answers = 0;
    std::array<Circle, WayRoundRules::CIRCLES_MAX> _circles{};
    std::size_t _circleCount = 0;
    std::size_t _own = 0;
    float _outside = 0.0f;
    float _nearest = 0.0f;
    float _farthest = 0.0f;
    std::array<Candidate, WayRoundRules::CELLS_MAX> _order;
    std::size_t _count = 0;
};

// The plan for one target, or `NotYet`: one call asks for one way and QUESTIONS_MAX times for floor and sight. asks:
//   Way(WayRoundRules::Input const&) -> WayRoundRules::Answer, over the same floor, with a walk of its own
//   Ground(a, b) -> how many yards of the straight line have floor
//   Sees(a, b) -> whether a unit at a sees one at b
//   Casts(a, b) -> whether a spell cast at a reaches a unit at b; more than sees it, through a tree for one
//   Answers(slot) -> whether the engine lets this unit answer the target's call against the bot, its place left out
template <class Asks>
Plan Find(Input const& in, Tried& tried, Asks&& asks)
{
    if (!in.picture)
        return {};
    return Finder<std::remove_reference_t<Asks>>(in, tried, asks).Find();
}

// Find's tests that ask no floor, no sight and no way: Found when it is worth a call
template <class Asks>
Plan Ahead(Input const& in, Asks&& asks)
{
    if (!in.picture)
        return {};
    Tried tried;
    return Finder<std::remove_reference_t<Asks>>(in, tried, asks).Ahead();
}
}  // namespace PullRules

#endif
