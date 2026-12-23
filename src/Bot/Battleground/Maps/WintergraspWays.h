/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WINTERGRASPWAYS_H
#define PLAYERBOTS_WINTERGRASPWAYS_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include "SideTypes.h"

// Wintergrasp's far ways, stop by stop (tests/bg-wintergrasp-selftest.cpp). One path search across the field gives up
// at its limit of nodes after a third of a second, so who goes far asks for the next stop only
namespace BgSide::Wintergrasp
{
struct Stop
{
    Point At;
    float Z = 0.0f;
};

enum StopId : uint8_t
{
    WORKSHOP_NE,
    WORKSHOP_NW,
    WORKSHOP_SE,
    WORKSHOP_SW,
    GATE,
    TOWER_WEST,
    TOWER_MIDDLE,
    TOWER_EAST,
    START_ALLIANCE,
    START_HORDE,
    RIDGE,
    EAST_ROAD,
    EAST_RIVER,
    WEST_ROAD,
    RIVER,
    FRONT_WEST,
    RIVER_SOUTH,
    BELOW_NE,
    BELOW_SW,
    BELOW_NW,
    RIVER_WEST,
    RIVER_NORTH,
    TOWER_ROAD,
    BRIDGE_WEST,
    BRIDGE_EAST,
    BANK_SOUTH,
    BANK_NORTH,
    TOWER_BANK,
    STOPS
};

inline constexpr std::array<Stop, STOPS> WAY_STOPS = {
    {{{4949.3f, 2432.6f}, 320.0f}, {{4948.5f, 3342.3f}, 377.0f}, {{4398.1f, 2356.5f}, 376.0f},
     {{4390.8f, 3304.1f}, 372.0f}, {{5118.0f, 2841.0f}, 405.0f}, {{4557.2f, 3623.9f}, 397.0f},
     {{4398.2f, 2822.5f}, 407.0f}, {{4459.1f, 1944.3f}, 435.0f}, {{5131.0f, 2186.1f}, 380.6f},
     {{5025.0f, 3700.0f}, 363.4f}, {{4906.0f, 2902.0f}, 382.0f}, {{4731.7f, 2202.1f}, 352.0f},
     {{4752.7f, 2431.9f}, 354.7f}, {{4724.4f, 3726.8f}, 358.0f}, {{4640.0f, 2850.0f}, 352.0f},
     {{5035.0f, 3000.0f}, 369.4f}, {{4490.0f, 2620.0f}, 352.0f}, {{4994.1f, 2538.7f}, 348.5f},
     {{4420.0f, 3155.0f}, 360.7f}, {{4775.0f, 3375.0f}, 352.6f}, {{4530.0f, 2992.0f}, 352.0f},
     {{4800.0f, 2637.0f}, 355.5f}, {{4525.0f, 2150.0f}, 377.8f}, {{4531.0f, 2840.9f}, 388.5f},
     {{4687.0f, 2850.0f}, 389.3f}, {{4472.0f, 2560.0f}, 358.0f}, {{4398.0f, 3060.9f}, 358.7f},
     {{4562.0f, 2363.9f}, 372.8f}}};

struct Way
{
    StopId From;
    StopId To;
    float Yards;
    bool Dry;  // the river takes an engine's health
};

// Walked on the map's own mesh
inline constexpr std::array<Way, 78> WAYS = {{{RIVER_SOUTH, BANK_SOUTH, 63.0f, true},
                                              {BELOW_SW, BANK_NORTH, 100.0f, true},
                                              {WORKSHOP_NE, BELOW_NE, 122.0f, true},
                                              {TOWER_MIDDLE, BRIDGE_WEST, 143.0f, true},
                                              {RIVER_WEST, BANK_NORTH, 154.0f, false},
                                              {WORKSHOP_SW, BELOW_SW, 156.0f, true},
                                              {BRIDGE_WEST, BRIDGE_EAST, 161.0f, true},
                                              {RIDGE, FRONT_WEST, 164.0f, true},
                                              {RIVER, RIVER_WEST, 181.0f, false},
                                              {WORKSHOP_SE, TOWER_BANK, 182.0f, true},
                                              {GATE, FRONT_WEST, 189.0f, true},
                                              {WORKSHOP_NW, BELOW_NW, 191.0f, true},
                                              {BELOW_SW, RIVER_WEST, 197.0f, false},
                                              {WORKSHOP_NE, EAST_RIVER, 210.0f, false},
                                              {EAST_RIVER, RIVER_NORTH, 219.0f, true},
                                              {EAST_RIVER, TOWER_BANK, 221.0f, true},
                                              {BELOW_NE, RIVER_NORTH, 224.0f, true},
                                              {EAST_ROAD, TOWER_ROAD, 224.0f, true},
                                              {RIVER, BRIDGE_EAST, 224.0f, false},
                                              {GATE, RIDGE, 225.0f, true},
                                              {TOWER_ROAD, TOWER_BANK, 225.0f, true},
                                              {TOWER_WEST, WEST_ROAD, 228.0f, true},
                                              {RIDGE, BRIDGE_EAST, 229.0f, true},
                                              {EAST_ROAD, EAST_RIVER, 232.0f, false},
                                              {TOWER_MIDDLE, RIVER_SOUTH, 234.0f, true},
                                              {WORKSHOP_SE, BANK_SOUTH, 236.0f, true},
                                              {TOWER_MIDDLE, BANK_NORTH, 245.0f, true},
                                              {RIVER_SOUTH, BRIDGE_WEST, 246.0f, true},
                                              {TOWER_EAST, TOWER_ROAD, 253.0f, true},
                                              {TOWER_MIDDLE, RIVER_WEST, 262.0f, false},
                                              {BANK_SOUTH, TOWER_BANK, 267.0f, false},
                                              {RIVER, RIVER_NORTH, 271.0f, false},
                                              {WORKSHOP_SE, TOWER_ROAD, 274.0f, true},
                                              {RIVER, RIVER_SOUTH, 280.0f, false},
                                              {EAST_RIVER, BELOW_NE, 285.0f, true},
                                              {TOWER_MIDDLE, BANK_SOUTH, 285.0f, true},
                                              {RIVER_WEST, BRIDGE_WEST, 290.0f, false},
                                              {TOWER_MIDDLE, BRIDGE_EAST, 294.0f, true},
                                              {BRIDGE_WEST, BANK_NORTH, 296.0f, true},
                                              {EAST_ROAD, TOWER_BANK, 305.0f, true},
                                              {START_HORDE, WEST_ROAD, 309.0f, true},
                                              {RIVER_NORTH, BRIDGE_EAST, 311.0f, false},
                                              {EAST_RIVER, BANK_SOUTH, 321.0f, false},
                                              {RIDGE, RIVER, 322.0f, false},
                                              {RIVER_SOUTH, TOWER_BANK, 327.0f, true},
                                              {RIVER_WEST, BRIDGE_EAST, 334.0f, false},
                                              {GATE, BELOW_NE, 344.0f, true},
                                              {EAST_RIVER, RIVER_SOUTH, 353.0f, false},
                                              {RIVER_SOUTH, RIVER_NORTH, 353.0f, false},
                                              {TOWER_WEST, BELOW_NW, 359.0f, false},
                                              {RIVER_NORTH, BANK_SOUTH, 369.0f, false},
                                              {WORKSHOP_NW, FRONT_WEST, 379.0f, true},
                                              {WORKSHOP_NW, START_HORDE, 379.0f, false},
                                              {RIDGE, RIVER_NORTH, 380.0f, true},
                                              {WORKSHOP_SE, EAST_ROAD, 385.0f, true},
                                              {WEST_ROAD, BELOW_NW, 388.0f, false},
                                              {GATE, RIVER_NORTH, 390.0f, true},
                                              {WORKSHOP_SW, TOWER_WEST, 390.0f, true},
                                              {EAST_RIVER, TOWER_ROAD, 391.0f, false},
                                              {WORKSHOP_SE, EAST_RIVER, 391.0f, true},
                                              {WORKSHOP_NE, EAST_ROAD, 396.0f, false},
                                              {RIDGE, RIVER_WEST, 397.0f, false},
                                              {RIDGE, BELOW_NE, 405.0f, true},
                                              {TOWER_MIDDLE, RIVER, 407.0f, false},
                                              {START_ALLIANCE, BELOW_NE, 410.0f, true},
                                              {START_ALLIANCE, EAST_ROAD, 410.0f, false},
                                              {RIVER_NORTH, TOWER_BANK, 411.0f, true},
                                              {WORKSHOP_SW, BELOW_NW, 418.0f, false},
                                              {RIVER_SOUTH, RIVER_WEST, 424.0f, false},
                                              {START_HORDE, BELOW_NW, 428.0f, true},
                                              {BELOW_SW, BELOW_NW, 434.0f, false},
                                              {TOWER_EAST, EAST_ROAD, 438.0f, true},
                                              {TOWER_ROAD, BANK_SOUTH, 441.0f, true},
                                              {EAST_RIVER, RIVER, 445.0f, false},
                                              {BRIDGE_EAST, BANK_SOUTH, 446.0f, true},
                                              {EAST_ROAD, BANK_SOUTH, 450.0f, false},
                                              {FRONT_WEST, BELOW_NW, 468.0f, false},
                                              {BELOW_NW, RIVER_WEST, 480.0f, false}}};

using WayTable = std::array<std::array<float, STOPS>, STOPS>;

// The yards between every two stops, through others where that is nearer
inline WayTable const& WayYards(bool dry)
{
    auto const measure = [](bool onlyDry)
    {
        WayTable yards;
        for (auto& row : yards)
            row.fill(std::numeric_limits<float>::infinity());

        for (Way const& way : WAYS)
        {
            if (onlyDry && !way.Dry)
                continue;

            yards[way.From][way.To] = yards[way.To][way.From] = way.Yards;
            yards[way.From][way.From] = yards[way.To][way.To] = 0.0f;
        }

        for (std::size_t over = 0; over < STOPS; ++over)
            for (std::size_t from = 0; from < STOPS; ++from)
                for (std::size_t to = 0; to < STOPS; ++to)
                    yards[from][to] = std::min(yards[from][to], yards[from][over] + yards[over][to]);

        return yards;
    };
    static WayTable const all = measure(false);
    static WayTable const dryOnes = measure(true);
    return dry ? dryOnes : all;
}

inline StopId NearestStop(Point const& at)
{
    return static_cast<StopId>(
        std::ranges::min_element(WAY_STOPS, {}, [&](Stop const& stop) { return Straight(stop.At, at); }) -
        WAY_STOPS.begin());
}

// One bot's walk to a far place. It keeps to the stop it heads for: chosen anew at every step, two ways of about the
// same length would turn it back and forth
class FarWalk
{
public:
    // The stop to go to next; none where the place itself is near enough to be searched for
    std::optional<Stop> Next(Point const& from, Point const& to, bool dry)
    {
        constexpr float reached = 25.0f;
        constexpr float moved = 100.0f;  // another place than before
        if (Straight(from, to) <= SEARCHABLE)
        {
            _heading.reset();
            return {};
        }

        // Also who rose at a graveyard far off the way
        if (!_heading || dry != _dry || Straight(_to, to) > moved ||
            Straight(from, WAY_STOPS[*_heading].At) > NEXT_STOP)
        {
            _dry = dry;
            Choose(from, to);
        }

        while (!_isPastLast && Straight(from, WAY_STOPS[*_heading].At) <= reached)
        {
            // Elsewhere the ways that failed may do
            if (std::exchange(_reached, _heading) != _heading)
                _lost.reset();

            if (*_heading == _last)
                _isPastLast = true;
            else
                _heading = After(*_heading);
        }

        // From the last stop straight to the place
        return _isPastLast ? std::nullopt : std::optional(WAY_STOPS[*_heading]);
    }

    // No way to the stop was found: another one is chosen
    void Lose()
    {
        if (_heading)
            _lost.set(*_heading);

        _heading.reset();
    }

private:
    static constexpr float SEARCHABLE = 350.0f;
    static constexpr float NEXT_STOP = 450.0f;

    void Choose(Point const& from, Point const& to)
    {
        constexpr float bends = 1.3f;  // a walked way against the straight line
        // Where nothing better is left, a stop too far off will do
        constexpr float farOff = 10000.0f;
        WayTable const& yards = WayYards(_dry);
        float shortest = std::numeric_limits<float>::infinity();
        _to = to;
        _isPastLast = false;
        for (std::size_t first = 0; first < STOPS; ++first)
        {
            float const toFirst = Straight(from, WAY_STOPS[first].At);
            float const onWay = bends * toFirst + (toFirst > NEXT_STOP || _lost[first] ? farOff : 0.0f);
            for (std::size_t last = 0; last < STOPS; ++last)
            {
                float const toPlace = Straight(WAY_STOPS[last].At, to);
                float const way = onWay + yards[first][last] + bends * toPlace + (toPlace > SEARCHABLE ? farOff : 0.0f);
                if (way >= shortest)
                    continue;

                shortest = way;
                _heading = static_cast<StopId>(first);
                _last = static_cast<StopId>(last);
            }
        }
    }

    // The neighbour on the shortest way to the last stop
    StopId After(StopId stop) const
    {
        WayTable const& yards = WayYards(_dry);
        float shortest = std::numeric_limits<float>::infinity();
        StopId after = _last;
        for (Way const& way : WAYS)
        {
            if ((way.From != stop && way.To != stop) || (_dry && !way.Dry))
                continue;

            StopId const other = way.From == stop ? way.To : way.From;
            if (_lost[other])
                continue;

            if (float const whole = way.Yards + yards[other][_last]; whole < shortest)
            {
                shortest = whole;
                after = other;
            }
        }

        return after;
    }

    Point _to;
    std::optional<StopId> _heading;
    std::optional<StopId> _reached;
    std::bitset<STOPS> _lost;
    StopId _last = GATE;
    bool _isPastLast = false;
    bool _dry = false;
};
}  // namespace BgSide::Wintergrasp

#endif
