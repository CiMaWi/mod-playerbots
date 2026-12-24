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
constexpr float SHOT_STEP_YARDS = 2.0f;      // between two places to shoot from
constexpr float LEASH_YARDS = 30.0f;         // the core's CreatureLeashRadius
constexpr float LEASH_MARGIN_YARDS = 5.0f;
constexpr float NOTICE_WAIT_SECONDS = 3.0f;  // at the notice point, then nearer
constexpr float PULL_SECONDS = 30.0f;        // from the first step to the fight at the stand point

constexpr std::size_t SECTORS = 8;   // one stand point for each direction from the target is asked about
constexpr std::size_t WAYS_MAX = 3;  // way searches of one plan
constexpr std::size_t WALKED_MAX = 32;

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
    Way,      // no way to the notice point
    Joins,    // another joins on the way
    Late,     // it takes too long
    Strong,   // too strong alone, here or without the helpers at the stand point
    Count
};

constexpr char const* Word(NoPull why)
{
    constexpr std::array<char const*, static_cast<std::size_t>(NoPull::Count)> WORDS{
        "none",   "unknown", "busy",  "company", "leash", "stand", "call",
        "notice", "ground",  "sight", "way",     "joins", "late",  "strong"};
    return why < NoPull::Count ? WORDS[static_cast<std::size_t>(why)] : "?";
}

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    OthersOpen,
    NoticeAnywhere,
    StandAnywhere,
    CallsAtItsPlaceOnly,
    JoinsNotAsked,
    NoLeash,
    NoTime,
    CompanyIgnored,
    CompanyNoMargin,
    WaitsForStanding,
    GroundNotAsked,
    SightNotAsked,
    AnyStrength,
    FarthestStand,
    ShootsNoticed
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
    // Bot, speed, circles, players and numbers of the walk's question; its goal and route are the plan's
    WayRoundRules::Input way;
    WayRoundRules::Floor const* floor = nullptr;  // read around the bot
    Spot const* walked = nullptr;                 // places the bot walked, at most WALKED_MAX count
    std::size_t walkedCount = 0;
    float spentSeconds = 0.0f;  // since the pull's first step, when the plan is asked again on the way
    float callRadius = 10.0f;   // the core's CreatureFamilyAssistanceRadius
    // The range of an attack from afar; 0: none, the bot goes to be noticed
    float shotYards = 0.0f;
    float shotLeastYards = 0.0f;
    bool careful = false;  // AwarenessRules::JudgeTarget's
};

struct Plan
{
    NoPull why = NoPull::Unknown;
    std::uint64_t creature = 0;  // the other one that is in the way
    bool wait = false;           // it moves: the same question may have another answer soon
    bool shoots = false;         // from `open`; else the bot is noticed there
    Spot open;
    Spot stand;
    WayRoundRules::Way way;  // to `open`
    float seconds = 0.0f;    // at most, until the fight at `stand`
    std::uint8_t ways = 0;   // searches made

    bool Found() const { return why == NoPull::None; }
};

template <class Asks>
class Finder
{
public:
    Finder(Input const& in, Asks& asks) : _in(in), _picture(*in.picture), _asks(asks) {}

    Plan Find()
    {
        if (_in.target < 0 || _in.target >= _picture.count || !_in.floor || _in.way.speed <= 0.0f)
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
        Callers();
        if (HasCompany())
            return _plan;
        Circles();
        Reaches();
        _plan.why = NoPull::Leash;
        Collect();

        std::uint32_t tried = 0;
        for (std::size_t i = 0; i < _count && _plan.ways < WAYS_MAX; ++i)
        {
            Spot const& stand = StandAt(_order[i].place);
            std::uint32_t const sector = 1u << SectorOf(stand);
            if ((tried & sector) || !Passes(stand, _order[i].yards))
                continue;
            tried |= sector;
            if (Asked(stand, _order[i].yards))
                return _plan;
        }
        return _plan;
    }

private:
    struct Candidate
    {
        float yards;
        float botYards;
        std::uint16_t step;   // how many of the floor's steps farther than it need be
        std::uint16_t place;  // a cell, then the walked places
    };

    Seen const& Target() const { return _picture.units[static_cast<std::size_t>(_in.target)]; }

    Spot const& StandAt(std::uint16_t place) const
    {
        return place < _in.floor->count ? _in.floor->cells[place].at : _in.walked[place - _in.floor->count];
    }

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

    // Who may answer the target's call, wherever it calls from
    void Callers()
    {
        for (std::size_t i = 0; i < _picture.count; ++i)
        {
            Seen const& unit = _picture.units[i];
            bool const free = unit.busy == AwarenessRules::Busy::Idle || unit.busy == AwarenessRules::Busy::OnPath;
            if (static_cast<std::int16_t>(i) != _in.target && free && unit.type == AwarenessRules::UnitType::Creature &&
                unit.side == AwarenessRules::Side::Enemy && _asks.Answers(static_cast<std::int16_t>(i)))
                _answers |= AwarenessRules::UnitBit(i);
        }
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
        bool stands = false;
        bool any = false;
        for (std::size_t i = 0; i < _picture.count && !stands; ++i)
        {
            Seen const& unit = _picture.units[i];
            if (!(_answers & AwarenessRules::UnitBit(i)) || CallYards(unit, _at, _at) > radius)
                continue;
            stands = !MovesAbout(unit);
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

    // How near to the target the bot opens and stands
    void Reaches()
    {
        if (_in.shotYards > 0.0f)
        {
            float const unnoticed = Wrong(Mutant::ShootsNoticed) ? 0.0f : _outside;
            _nearest = std::max({MELEE_YARDS, _in.shotLeastYards, std::min(unnoticed, _in.shotYards)});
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
        {
            if (c == _own)
                continue;
            Circle const& circle = _circles[c];
            Spot from = circle.at;
            for (std::size_t i = 0; i <= circle.aheadCount; ++i)
            {
                Spot const& to = i < circle.aheadCount ? circle.ahead[i] : from;
                float const apart = std::max(spot.z - std::max(from.z, to.z), std::min(from.z, to.z) - spot.z);
                float const edge = AwarenessRules::SegmentDistance(from.x, from.y, to.x, to.y, spot.x, spot.y) -
                                   (circle.radius - WAY_WIDER_YARDS);
                if (apart <= circle.bandYards + WayRoundRules::BAND_MARGIN_YARDS && edge < least)
                {
                    least = edge;
                    whose = circle.id;
                }
                from = to;
            }
        }
        return least;
    }

    // The stand points far enough from the target and near enough to its home, the nearest to the target first. Within
    // a step of the floor all are as near: there the one nearest to the bot is first
    void Collect()
    {
        std::size_t const walked = std::min(_in.walkedCount, WALKED_MAX);
        for (std::size_t p = 0; p < _in.floor->count + walked; ++p)
        {
            Spot const& stand = StandAt(static_cast<std::uint16_t>(p));
            float const yards = Yards(stand, _at);
            if (yards >= _nearest && (NearHome(stand) || Wrong(Mutant::NoLeash)))
                _order[_count++] = {yards, Yards(stand, Bot()),
                                    static_cast<std::uint16_t>((yards - _nearest) / WayRoundRules::FLOOR_STEP_YARDS),
                                    static_cast<std::uint16_t>(p)};
        }
        std::sort(_order.begin(), _order.begin() + static_cast<std::ptrdiff_t>(_count),
                  [](Candidate const& a, Candidate const& b)
                  {
                      if (a.step != b.step)
                          return (a.step < b.step) != Wrong(Mutant::FarthestStand);
                      return a.botYards != b.botYards ? a.botYards < b.botYards : a.place < b.place;
                  });
    }

    bool NearHome(Spot const& spot) const
    {
        return std::hypot(spot.x - Target().homeX, spot.y - Target().homeY) <= LEASH_YARDS - LEASH_MARGIN_YARDS;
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
        std::uint64_t whose = 0;
        if (ClearAt(stand, whose) < STAND_CLEAR_YARDS && !Wrong(Mutant::StandAnywhere))
            return Falls(NoPull::Stand, whose);
        for (std::size_t i = 0; i < _picture.count && !Wrong(Mutant::CallsAtItsPlaceOnly); ++i)
            if ((_answers & AwarenessRules::UnitBit(i)) &&
                CallYards(_picture.units[i], _at, stand) <= _in.callRadius + CALL_MARGIN_YARDS)
                return Falls(NoPull::Call, _picture.units[i].guid);
        // A shooter's own place is only known when the sight was asked
        return _in.shotYards > 0.0f || OpensAt(Towards(stand, _nearest, yards), stand);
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

    bool Floored(Spot const& a, Spot const& b)
    {
        float const yards = Yards(a, b);
        return yards <= WayRoundRules::REACH_SLACK_YARDS || Wrong(Mutant::GroundNotAsked) ||
               _asks.Ground(a, b) + WayRoundRules::REACH_SLACK_YARDS >= yards;
    }

    bool Sees(Spot const& a, Spot const& b) { return Wrong(Mutant::SightNotAsked) || _asks.Sees(a, b); }

    // The tests that ask the map, and the plan
    bool Asked(Spot const& stand, float yards)
    {
        bool const shoots = _in.shotYards > 0.0f;
        float from = std::min(_farthest, yards);
        while (true)
        {
            Spot const open = Towards(stand, from, yards);
            if (shoots && !OpensAt(open, stand))
                return false;
            if (!Floored(open, stand))
                return Falls(NoPull::Ground);
            if (Sees(open, _at) && (Yards(open, stand) <= 0.0f || Sees(stand, open)))
                return Planned(open, stand, yards);
            if (from <= _nearest)
                return Falls(NoPull::Sight);
            from = std::max(_nearest, from - SHOT_STEP_YARDS);
        }
    }

    bool Planned(Spot const& open, Spot const& stand, float standYards)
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
        ++_plan.ways;
        WayRoundRules::Answer const answer = _asks.Way(way);
        bool const found =
            answer.result == WayRoundRules::Result::Clear || answer.result == WayRoundRules::Result::Round;
        if (!found || !answer.way.count || answer.way.count == WayRoundRules::WAY_MAX ||
            Yards(answer.way.points[answer.way.count - 1], end) > WayRoundRules::SAME_PLACE_YARDS)
            return Falls(NoPull::Way);
        WayRoundRules::Way to = answer.way;
        if (Yards(end, open) > 0.0f)
            to.points[to.count++] = open;

        float seconds = 0.0f;
        for (std::size_t i = 0; i + 1 < to.count; ++i)
        {
            seconds += Yards(to.points[i], to.points[i + 1]) / _in.way.speed;
            if (std::uint64_t const joiner = JoinerOn(to.points[i], to.points[i + 1], seconds, false))
                return Falls(NoPull::Joins, joiner);
        }
        seconds += NOTICE_WAIT_SECONDS;
        // Not noticed, it goes nearer, and all of that back
        if (!shoots)
            seconds += (openYards - MELEE_YARDS) / _in.way.speed;
        seconds += (standYards - (shoots ? openYards : MELEE_YARDS)) / _in.way.speed;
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
        _plan.seconds = seconds;
        return true;
    }

    Input const& _in;
    Picture const& _picture;
    Asks& _asks;
    Plan _plan;
    Spot _at;
    std::uint32_t _answers = 0;
    std::array<Circle, WayRoundRules::CIRCLES_MAX> _circles{};
    std::size_t _circleCount = 0;
    std::size_t _own = 0;
    float _outside = 0.0f;
    float _nearest = 0.0f;
    float _farthest = 0.0f;
    std::array<Candidate, WayRoundRules::CELLS_MAX + WALKED_MAX> _order;
    std::size_t _count = 0;
};

// The plan for one target. asks:
//   Way(WayRoundRules::Input const&) -> WayRoundRules::Answer, over the same floor, with a walk of its own
//   Ground(a, b) -> how many yards of the straight line have floor
//   Sees(a, b) -> whether a unit at a sees one at b
//   Answers(slot) -> whether the engine lets this unit answer the target's call against the bot, its place left out
template <class Asks>
Plan Find(Input const& in, Asks&& asks)
{
    if (!in.picture)
        return {};
    return Finder<std::remove_reference_t<Asks>>(in, asks).Find();
}
}  // namespace PullRules

#endif
