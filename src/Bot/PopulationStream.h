/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_POPULATIONSTREAM_H
#define _PLAYERBOT_POPULATIONSTREAM_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

// Pure rules of the level-1 stream, no game types: a concern of its own beside PopulationPolicy.h (CS26 keeps that
// header within its ceiling). Population.cpp applies them; the population selftest checks them.
namespace PopulationPolicy
{
// GP12: the level-1 stream (Playerbots.Population.Stream.*). While it is on, new bots enter at level 1 at a steady pace
// by the server's uptime, each the race and class furthest below its share (GP.30) among those whose start area has
// room, up to the roster's ceiling (Rotation.RosterSize). The game side passes the legal race and class pairs, the
// roster's rows and the uptime; nothing here reads the game.

constexpr uint32_t StreamOpeningSeconds = 5;  // the opening's pace: a bot every 5 s while the roster is below Opening
constexpr uint32_t StreamUnitsPerBot = 3600;  // the pace's credit: a rate per hour adds its rate every second
constexpr uint32_t StreamYoungLevel = 5;      // a start area counts the roster bots of its races at this level or below
constexpr double StreamClassShareLimit = 0.4;  // GP.30: a class at most 40 % of a race
constexpr uint8_t StreamDeathKnight = 6;       // counted in the roster and the ceiling, never made by the stream

// The eight start areas, each named by the id of a race that starts there
constexpr uint8_t StreamStartAreas[] = {1, 2, 3, 4, 5, 6, 10, 11};

// A race's start area: gnomes (7) start with the dwarves (3), trolls (8) with the orcs (2), every other race alone
inline uint8_t StreamStartArea(uint8_t race) { return race == 7 ? 3 : race == 8 ? 2 : race; }

// A start area has room while it holds fewer young bots than the limit; a limit of 0 is none
inline bool StreamAreaHasRoom(uint32_t young, uint32_t limit) { return !limit || young < limit; }

struct StreamSettings
{
    uint32_t perHour = 0;         // new bots per running hour; 0 is off
    uint32_t opening = 0;         // while the roster holds fewer bots, the pace is a bot every StreamOpeningSeconds
    uint32_t startAreaLimit = 0;  // young bots a start area may hold; 0 is no limit
    uint32_t ceiling = 0;         // the roster's size the stream fills up to (Rotation.RosterSize)
};

// What the stream waits for; a wait owes nothing (StreamDue)
enum class StreamWait : uint8_t
{
    None,
    Off,      // PerHour is 0
    Resize,   // a resize runs and counts the roster
    Ceiling,  // the roster is at the ceiling
    AreaFull  // no legal race and class has a start area with room
};

// The wait's word in the decision rows and the status
inline char const* StreamWaitName(StreamWait wait)
{
    switch (wait)
    {
        case StreamWait::Off:
            return "off";
        case StreamWait::Resize:
            return "resize";
        case StreamWait::Ceiling:
            return "ceiling";
        case StreamWait::AreaFull:
            return "area_full";
        default:
            return "none";
    }
}

// A wait the decision rows record (one row when it begins, one when it ends): resize, ceiling, area_full; off and none
// write nothing
inline bool StreamWaitLogged(StreamWait wait)
{
    return wait == StreamWait::Resize || wait == StreamWait::Ceiling || wait == StreamWait::AreaFull;
}

// The pace in bots per hour: the opening's quick pace while the roster is below Opening, else PerHour; 0 when off
inline uint32_t StreamRate(StreamSettings const& settings, uint32_t roster)
{
    if (!settings.perHour)
        return 0;

    return roster < settings.opening ? std::max(settings.perHour, 3600 / StreamOpeningSeconds) : settings.perHour;
}

// The seconds between two bots at a rate, rounded up; 0 for no rate
inline uint32_t StreamInterval(uint32_t rate) { return rate ? (StreamUnitsPerBot + rate - 1) / rate : 0; }

// A race and class a new bot may be (RandomPlayerbotFactory::IsValidRaceClassCombination and the creation masks), with
// the race's team (0 Alliance, 1 Horde)
struct StreamPair
{
    uint8_t race = 0;
    uint8_t cls = 0;
    uint8_t team = 0;
};

// A pair's share of the whole roster (GP.30); the shares of all cells add up to 1
struct StreamCell
{
    uint8_t race = 0;
    uint8_t cls = 0;
    uint8_t team = 0;
    double share = 0.0;
};

// A roster bot as the stream counts it
struct StreamBot
{
    uint8_t race = 0;
    uint8_t cls = 0;
    uint32_t level = 1;
};

inline uint32_t StreamCellKey(uint8_t race, uint8_t cls) { return static_cast<uint32_t>(race) << 8 | cls; }

// The roster as the stream sees it: every bot (Death Knights too) for the ceiling, the bots per race and class for the
// shares, the young bots per start area for the room
struct StreamCensus
{
    uint32_t total = 0;
    uint32_t deathKnights = 0;
    std::unordered_map<uint32_t, uint32_t> cells;  // StreamCellKey -> bots
    std::unordered_map<uint8_t, uint32_t> young;   // start area -> bots of StreamYoungLevel or below
};

inline StreamCensus StreamCount(std::vector<StreamBot> const& roster)
{
    StreamCensus census;
    census.total = static_cast<uint32_t>(roster.size());
    for (StreamBot const& bot : roster)
    {
        ++census.cells[StreamCellKey(bot.race, bot.cls)];
        if (bot.cls == StreamDeathKnight)
            ++census.deathKnights;

        if (bot.level <= StreamYoungLevel)
            ++census.young[StreamStartArea(bot.race)];
    }

    return census;
}

// Scales the `members` of `values` in proportion so they add up to `target`, none above its cap: a member the scale
// would lift above its cap stays at the cap and the others share the rest
inline void StreamScale(std::vector<double>& values, std::vector<size_t> const& members,
                        std::vector<double> const& caps, double target)
{
    std::vector<bool> capped(members.size(), false);
    for (size_t round = 0; round <= members.size(); ++round)
    {
        double rest = target;
        double free = 0.0;
        for (size_t i = 0; i < members.size(); ++i)
            if (capped[i])
                rest -= caps[members[i]];
            else
                free += values[members[i]];

        if (free <= 0.0)
            break;

        double const factor = std::max(rest, 0.0) / free;
        bool more = false;
        for (size_t i = 0; i < members.size(); ++i)
            if (!capped[i] && values[members[i]] * factor > caps[members[i]])
                capped[i] = more = true;

        if (more)
            continue;

        for (size_t i = 0; i < members.size(); ++i)
            values[members[i]] = capped[i] ? caps[members[i]] : values[members[i]] * factor;

        return;
    }

    for (size_t i = 0; i < members.size(); ++i)
        if (capped[i])
            values[members[i]] = caps[members[i]];
}

// GP.30's share table over the legal pairs, sorted by race and class: the teams equal, the races of a team equal, the
// classes of a team equal except where a class reaches StreamClassShareLimit of the races that can play it (of a race
// with fewer classes, its equal part); the cells then fitted to the race and class shares, each within the limit of
// its race (iterative proportional fitting). Death Knights get no cell.
inline std::vector<StreamCell> StreamShares(std::vector<StreamPair> const& legal)
{
    std::vector<StreamCell> cells;
    for (StreamPair const& pair : legal)
        if (pair.cls != StreamDeathKnight && std::none_of(cells.begin(), cells.end(), [&pair](StreamCell const& cell)
                                                          { return cell.race == pair.race && cell.cls == pair.cls; }))
            cells.push_back({pair.race, pair.cls, pair.team, 0.0});

    std::sort(cells.begin(), cells.end(), [](StreamCell const& a, StreamCell const& b)
              { return a.race != b.race ? a.race < b.race : a.cls < b.cls; });
    std::vector<uint8_t> teams;
    for (StreamCell const& cell : cells)
        if (std::find(teams.begin(), teams.end(), cell.team) == teams.end())
            teams.push_back(cell.team);

    std::vector<double> values(cells.size(), 1.0);
    std::vector<double> caps(cells.size(), 0.0);
    for (uint8_t const team : teams)
    {
        double const teamShare = 1.0 / static_cast<double>(teams.size());
        std::map<uint8_t, std::vector<size_t>> races;
        std::map<uint8_t, std::vector<size_t>> classes;
        for (size_t i = 0; i < cells.size(); ++i)
            if (cells[i].team == team)
            {
                races[cells[i].race].push_back(i);
                classes[cells[i].cls].push_back(i);
            }

        double const raceShare = teamShare / static_cast<double>(races.size());
        for (auto const& [race, members] : races)
            for (size_t const i : members)
                caps[i] = std::max(StreamClassShareLimit, 1.0 / static_cast<double>(members.size())) * raceShare;

        // The class shares: equal, each at most the caps of its cells
        std::vector<double> classShares(classes.size(), 1.0);
        std::vector<double> classCaps;
        std::vector<size_t> all;
        for (auto const& [cls, members] : classes)
        {
            double cap = 0.0;
            for (size_t const i : members)
                cap += caps[i];

            all.push_back(classCaps.size());
            classCaps.push_back(cap);
        }

        StreamScale(classShares, all, classCaps, teamShare);
        for (uint32_t round = 0; round < 5000; ++round)
        {
            std::vector<double> const before = values;
            size_t column = 0;
            for (auto const& [cls, members] : classes)
                StreamScale(values, members, caps, classShares[column++]);

            for (auto const& [race, members] : races)
                StreamScale(values, members, caps, raceShare);

            double change = 0.0;
            for (size_t i = 0; i < values.size(); ++i)
                change = std::max(change, std::abs(values[i] - before[i]));

            if (change < 1e-12)
                break;
        }
    }

    for (size_t i = 0; i < cells.size(); ++i)
        cells[i].share = values[i];

    return cells;
}

// Whether a legal cell's start area has room
inline bool StreamAnyRoom(std::vector<StreamCell> const& cells, StreamCensus const& census, uint32_t limit)
{
    for (StreamCell const& cell : cells)
    {
        auto const it = census.young.find(StreamStartArea(cell.race));
        if (StreamAreaHasRoom(it == census.young.end() ? 0 : it->second, limit))
            return true;
    }

    return false;
}

// What the stream waits for now; a ceiling of 0 leaves no room
inline StreamWait StreamWaitFor(StreamSettings const& settings, uint32_t roster, bool resizing, bool anyRoom)
{
    if (!settings.perHour)
        return StreamWait::Off;

    if (resizing)
        return StreamWait::Resize;

    if (roster >= settings.ceiling)
        return StreamWait::Ceiling;

    return anyRoom ? StreamWait::None : StreamWait::AreaFull;
}

// The cell of the next bot (its index in `cells`), or -1 when no start area has room: the cell furthest below its
// share, counted in bots over the roster without its Death Knights and the new bot, among those whose start area has
// room; ties go to the first cell (the lowest race, then class)
inline int32_t StreamPick(std::vector<StreamCell> const& cells, StreamCensus const& census, uint32_t limit)
{
    double const base = static_cast<double>(census.total - std::min(census.total, census.deathKnights)) + 1.0;
    int32_t best = -1;
    double bestDeficit = 0.0;
    for (size_t i = 0; i < cells.size(); ++i)
    {
        auto const young = census.young.find(StreamStartArea(cells[i].race));
        if (!StreamAreaHasRoom(young == census.young.end() ? 0 : young->second, limit))
            continue;

        auto const held = census.cells.find(StreamCellKey(cells[i].race, cells[i].cls));
        double const deficit = cells[i].share * base - (held == census.cells.end() ? 0 : held->second);
        if (best < 0 || deficit > bestDeficit + 1e-9)
        {
            best = static_cast<int32_t>(i);
            bestDeficit = deficit;
        }
    }

    return best;
}

// The pace's state, in memory only: a restart begins with none and loses less than one bot
struct StreamPace
{
    uint64_t credit = 0;  // StreamUnitsPerBot is one bot; below one bot after every tick
    uint32_t last = 0;    // the uptime of the last tick
    bool started = false;
    bool waiting = false;
};

// Whether a bot is due at `uptime` (the server's uptime in seconds, read at each tick; `rate` from StreamRate). The
// credit grows by the rate for every running second and is spent a bot at a time. A wait owes nothing: neither its
// seconds nor the tick that ends it add credit. A tick that alone brings a whole bot (an uptime jump) yields one bot
// and no credit, so a jump or an ended wait never makes a burst.
inline bool StreamDue(StreamPace& pace, uint32_t rate, StreamWait wait, uint32_t uptime)
{
    uint32_t const elapsed = pace.started && uptime > pace.last ? uptime - pace.last : 0;
    bool const resumed = !pace.started || pace.waiting;
    pace.started = true;
    pace.last = uptime;
    pace.waiting = wait != StreamWait::None || !rate;
    if (pace.waiting || resumed)
        return false;

    uint64_t const units = static_cast<uint64_t>(elapsed) * rate;
    if (units >= StreamUnitsPerBot)
    {
        pace.credit = 0;
        return true;
    }

    pace.credit += units;
    if (pace.credit < StreamUnitsPerBot)
        return false;

    pace.credit -= StreamUnitsPerBot;
    return true;
}
}  // namespace PopulationPolicy

#endif
