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

#include "PopulationPolicy.h"

// Pure rules of the level-1 stream, no game types: a concern of its own beside PopulationPolicy.h (CS26 keeps that
// header within its ceiling). Population.cpp applies them; the population selftest checks them.
namespace PopulationPolicy
{
// GP12: the level-1 stream (Playerbots.Population.Stream.*). While it is on, new bots enter at level 1 at a steady pace
// by the server's uptime, each the race and class furthest below its share (GP.30) among those whose start area has
// room, up to the roster's ceiling (Rotation.RosterSize). The game side passes the legal race and class pairs, the
// roster's rows and the uptime; nothing here reads the game.
// GP20: Death Knights are a tenth class of every race, made at the heroic start level while they may be made
// (DeathKnightMayBeMade): a new bot is one while the Death Knights hold less than a tenth of the roster's bots of that
// level and up, up to Stream.DeathKnightPercent of the stream's creations (the launch wave), so the start areas keep
// the rest. The start areas' limit does not apply to them, and the nine classes' shares stay as they are.

constexpr uint32_t StreamOpeningSeconds = 5;  // the opening's pace: a bot every 5 s while the roster is below Opening
constexpr uint32_t StreamUnitsPerBot = 3600;  // the pace's credit: a rate per hour adds its rate every second
constexpr uint32_t StreamYoungLevel = 5;      // a start area counts the roster bots of its races at this level or below
constexpr double StreamClassShareLimit = 0.4;  // GP.30: a class at most 40 % of a race
constexpr uint8_t StreamDeathKnight = 6;  // counted in the roster and the ceiling, outside the nine classes' shares
constexpr uint32_t StreamDeathKnightLevel = 55;  // the heroic start level's default (the census takes the server's)
constexpr uint32_t StreamDeathKnightParts = 10;  // GP20: Death Knights hold one in ten bots of the heroic level and up

// GP20: whether a Death Knight may be made at all: its switch on (Playerbots.DisableDeathKnightLogin 0), the Wrath
// expansion (2) and a level cap at least the heroic start level. Every creation path asks it: the stream, a retired
// bot's replacement, a resize, the startup factory's account fill and the factory itself.
inline bool DeathKnightMayBeMade(bool loginDisabled, uint32_t expansion, uint32_t maxLevel, uint32_t heroicLevel)
{
    return !loginDisabled && expansion >= 2 && maxLevel >= heroicLevel;
}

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
    // Stream.DeathKnightPercent while Death Knights may be made, else 0: of the stream's creations at most this share
    // are Death Knights; 0 = none
    uint32_t deathKnightPercent = 0;
};

// What the stream waits for; a wait owes nothing (StreamDue)
enum class StreamWait : uint8_t
{
    None,
    Off,      // PerHour is 0
    Resize,   // a resize runs and counts the roster
    Ceiling,  // the roster is at the ceiling
    AreaFull  // no legal race and class has a start area with room, and no Death Knight is due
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

// The pace in bots per hour: the opening's quick pace while the roster is below Opening and below the ceiling, else
// PerHour (GP13d: a replacement at the ceiling never runs at the opening's pace); 0 when off
inline uint32_t StreamRate(StreamSettings const& settings, uint32_t roster)
{
    if (!settings.perHour)
        return 0;

    return roster < settings.opening && roster < settings.ceiling
               ? std::max(settings.perHour, 3600 / StreamOpeningSeconds)
               : settings.perHour;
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
// shares, the young bots per start area for the room, the bots of the heroic start level and up for the Death Knights'
// share
struct StreamCensus
{
    uint32_t total = 0;
    uint32_t deathKnights = 0;
    uint32_t high = 0;                             // bots of the heroic start level and up
    uint32_t highDeathKnights = 0;                 // the Death Knights among them
    std::unordered_map<uint32_t, uint32_t> cells;  // StreamCellKey -> bots
    std::unordered_map<uint8_t, uint32_t> young;   // start area -> bots of StreamYoungLevel or below
};

inline StreamCensus StreamCount(std::vector<StreamBot> const& roster, uint32_t heroicLevel = StreamDeathKnightLevel)
{
    StreamCensus census;
    census.total = static_cast<uint32_t>(roster.size());
    for (StreamBot const& bot : roster)
    {
        ++census.cells[StreamCellKey(bot.race, bot.cls)];
        if (bot.cls == StreamDeathKnight)
            ++census.deathKnights;

        if (bot.level >= heroicLevel)
        {
            ++census.high;
            if (bot.cls == StreamDeathKnight)
                ++census.highDeathKnights;
        }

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

// GP20: the Death Knights' cells over the legal pairs, sorted by race: the teams equal and the races of a team equal,
// as GP.30 gives every class; the shares are of the Death Knights alone and add up to 1
inline std::vector<StreamCell> StreamDeathKnightShares(std::vector<StreamPair> const& legal)
{
    std::vector<StreamCell> cells;
    for (StreamPair const& pair : legal)
        if (pair.cls == StreamDeathKnight && std::none_of(cells.begin(), cells.end(), [&pair](StreamCell const& cell)
                                                          { return cell.race == pair.race; }))
            cells.push_back({pair.race, pair.cls, pair.team, 0.0});

    std::sort(cells.begin(), cells.end(), [](StreamCell const& a, StreamCell const& b) { return a.race < b.race; });
    std::map<uint8_t, uint32_t> races;  // team -> its races
    for (StreamCell const& cell : cells)
        ++races[cell.team];

    for (StreamCell& cell : cells)
        cell.share = 1.0 / static_cast<double>(races.size()) / static_cast<double>(races[cell.team]);

    return cells;
}

// GP20: the stream's creations while Death Knights may be made, in memory only (a restart begins a new wave)
struct StreamWave
{
    uint64_t made = 0;          // every creation
    uint64_t deathKnights = 0;  // the Death Knights among them
};

// GP20: whether the next bot is a Death Knight: some may be made (`percent` above 0, a legal cell), they hold less than
// a tenth of the bots of the heroic start level and up (none is due without such a bot), and the wave has room: with
// this one, the Death Knights stay within `percent` of the wave's creations plus one, so the start areas keep the rest
inline bool StreamDeathKnightDue(std::vector<StreamCell> const& cells, StreamCensus const& census, uint32_t percent,
                                 StreamWave const& wave)
{
    return percent && !cells.empty() && census.high &&
           static_cast<uint64_t>(census.highDeathKnights) * StreamDeathKnightParts < census.high &&
           wave.deathKnights * 100 < static_cast<uint64_t>(percent) * (wave.made + 1);
}

// GP20: the Death Knight's cell (its index in `cells`): the race furthest below its share of the roster's Death
// Knights and the new one; ties go to the first (the lowest race); -1 for no cell
inline int32_t StreamDeathKnightPick(std::vector<StreamCell> const& cells, StreamCensus const& census)
{
    double const base = static_cast<double>(census.deathKnights) + 1.0;
    int32_t best = -1;
    double bestDeficit = 0.0;
    for (size_t i = 0; i < cells.size(); ++i)
    {
        auto const held = census.cells.find(StreamCellKey(cells[i].race, StreamDeathKnight));
        double const deficit = cells[i].share * base - (held == census.cells.end() ? 0 : held->second);
        if (best < 0 || deficit > bestDeficit + 1e-9)
        {
            best = static_cast<int32_t>(i);
            bestDeficit = deficit;
        }
    }

    return best;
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

// What the stream waits for now; a ceiling of 0 leaves no room. `anyRoom`: a start area has room or a Death Knight is
// due (StreamHasRoom). GP13d: `replaceable`, a replacement may run (StreamMayReplace) and a bot may be deleted
// (StreamReplacement::deletable); at exactly the ceiling the stream then goes on, `anyRoom` being whether the
// replacement's bot can follow (its choice), else it waits there; above the ceiling it always waits
inline StreamWait StreamWaitFor(StreamSettings const& settings, uint32_t roster, bool resizing, bool anyRoom,
                                bool replaceable = false)
{
    if (!settings.perHour)
        return StreamWait::Off;

    if (resizing)
        return StreamWait::Resize;

    if (roster > settings.ceiling || (roster == settings.ceiling && !replaceable))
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

// Whether the stream has room for its next bot: a start area with room, or a due Death Knight (the start areas' limit
// does not apply to them)
inline bool StreamHasRoom(std::vector<StreamCell> const& cells, std::vector<StreamCell> const& deathKnightCells,
                          StreamCensus const& census, StreamSettings const& settings, StreamWave const& wave)
{
    return StreamAnyRoom(cells, census, settings.startAreaLimit) ||
           StreamDeathKnightDue(deathKnightCells, census, settings.deathKnightPercent, wave);
}

// The next bot: a due Death Knight's cell (an index in `deathKnightCells`), else StreamPick's (in `cells`); index -1
// when there is none
struct StreamChoice
{
    int32_t index = -1;
    bool deathKnight = false;
};

inline StreamChoice StreamChoose(std::vector<StreamCell> const& cells, std::vector<StreamCell> const& deathKnightCells,
                                 StreamCensus const& census, StreamSettings const& settings, StreamWave const& wave)
{
    if (StreamDeathKnightDue(deathKnightCells, census, settings.deathKnightPercent, wave))
        return {StreamDeathKnightPick(deathKnightCells, census), true};

    return {StreamPick(cells, census, settings.startAreaLimit), false};
}

// GP13d: the full roster (PLAN 3.15, GP.49). At the ceiling each new bot needs a slot: the never-met bot at the level
// cap whose race and class is furthest above its share is deleted through the existing deletion with its guards (DH.2,
// DH.3) and the stream creates in its place; with none to delete the stream waits at the ceiling as before. A
// replacement runs only at exactly the ceiling (above it, after a lowered ceiling, the resize is the tool), only when
// its creation can follow, one at a time and at the PerHour pace (StreamRate). The game side counts its creation in the
// roster from the delete on, as a retired bot's owed replacement, so the roster stays at the ceiling.

// A roster bot as the replacement sees it
struct StreamReplaceBot
{
    uint32_t guid = 0;
    uint8_t race = 0;
    uint8_t cls = 0;
    uint32_t level = 0;
    uint32_t score = 0;    // its highest acquaintance score with a real player
    uint32_t protect = 0;  // RetireProtect bits
};

// A bot the replacement may delete: at the level cap and never met (score 0, no protection: no guild with a real
// player, on no friend list, in no arena team, ...); `capLevel` 0 deletes none
inline bool StreamDeletable(StreamReplaceBot const& bot, uint32_t capLevel)
{
    return capLevel && bot.guid && bot.level >= capLevel && !bot.score && !bot.protect;
}

// Whether a replacement may run now: the stream on, the roster exactly at the ceiling (counted as for StreamWaitFor:
// with the bots in creation and the owed replacements), no resize, no retire pass busy and no replacement owed
inline bool StreamMayReplace(StreamSettings const& settings, uint32_t roster, bool resizing, bool retireBusy,
                             bool replacing)
{
    return settings.perHour && settings.ceiling && roster == settings.ceiling && !resizing && !retireBusy && !replacing;
}

// The replacement's pick: the bot to delete, the share numbers behind it (the decision row's) and the bot that follows
struct StreamReplacement
{
    uint32_t guid = 0;  // the bot to delete; 0: none
    uint8_t race = 0;
    uint8_t cls = 0;
    uint32_t held = 0;       // its cell's bots (a Death Knight: its race's Death Knights)
    double target = 0.0;     // its cell's share of the base StreamPick uses (a Death Knight: StreamDeathKnightPick's)
    uint32_t deletable = 0;  // the bots that may be deleted; above 0 with guid 0: none of them can be followed
    StreamChoice choice;     // the bot that follows, chosen in the census without the deleted one
};

// The census without one of its bots
inline StreamCensus StreamCensusWithout(StreamCensus census, StreamReplaceBot const& bot, uint32_t heroicLevel)
{
    auto const decrement = [](uint32_t& value) { value -= std::min(value, 1u); };
    decrement(census.total);
    decrement(census.cells[StreamCellKey(bot.race, bot.cls)]);
    bool const knight = bot.cls == StreamDeathKnight;
    if (knight)
        decrement(census.deathKnights);

    if (bot.level >= heroicLevel)
    {
        decrement(census.high);
        if (knight)
            decrement(census.highDeathKnights);
    }

    if (bot.level <= StreamYoungLevel)
        decrement(census.young[StreamStartArea(bot.race)]);

    return census;
}

// The bot to delete: among the deletable bots, of the cell with the largest excess (its bots minus its share of
// StreamPick's base: the roster without its Death Knights, plus 1), even when no cell is above its share; ties go to
// the lowest race, then class, and within the cell to the lowest RetireOrderKey. A Death Knight is a candidate only
// while they hold more than a tenth of the bots of the heroic start level and up, its excess measured among the Death
// Knights (StreamDeathKnightPick's base). A bot of no legal cell has a share of 0. Nothing is picked when the stream's
// choice in the census without the bot finds no bot to follow (StreamChoose).
inline StreamReplacement StreamReplacePick(std::vector<StreamCell> const& cells,
                                           std::vector<StreamCell> const& deathKnightCells, StreamCensus const& census,
                                           StreamSettings const& settings, StreamWave const& wave,
                                           std::vector<StreamReplaceBot> const& bots, uint32_t capLevel, uint32_t seed,
                                           uint32_t heroicLevel = StreamDeathKnightLevel)
{
    StreamReplacement result;
    bool const knightsAbove =
        census.high && static_cast<uint64_t>(census.highDeathKnights) * StreamDeathKnightParts > census.high;
    double const base = static_cast<double>(census.total - std::min(census.total, census.deathKnights)) + 1.0;
    double const knightBase = static_cast<double>(census.deathKnights) + 1.0;
    StreamReplaceBot const* best = nullptr;
    double bestExcess = 0.0;
    uint32_t bestKey = 0;
    for (StreamReplaceBot const& bot : bots)
    {
        bool const knight = bot.cls == StreamDeathKnight;
        if (!StreamDeletable(bot, capLevel) || (knight && !knightsAbove))
            continue;

        ++result.deletable;
        double share = 0.0;
        for (StreamCell const& cell : knight ? deathKnightCells : cells)
            if (cell.race == bot.race && cell.cls == bot.cls)
                share = cell.share;

        auto const held = census.cells.find(StreamCellKey(bot.race, bot.cls));
        double const excess = (held == census.cells.end() ? 0 : held->second) - share * (knight ? knightBase : base);
        uint32_t const key = RetireOrderKey(bot.guid, seed);
        bool better = !best || excess > bestExcess + 1e-9;
        if (best && !better && excess >= bestExcess - 1e-9)
        {
            if (bot.race != best->race || bot.cls != best->cls)
                better = bot.race != best->race ? bot.race < best->race : bot.cls < best->cls;
            else
                better = key != bestKey ? key < bestKey : bot.guid < best->guid;
        }

        if (better)
        {
            best = &bot;
            bestExcess = excess;
            bestKey = key;
        }
    }

    if (!best)
        return result;

    StreamChoice const choice =
        StreamChoose(cells, deathKnightCells, StreamCensusWithout(census, *best, heroicLevel), settings, wave);
    if (choice.index < 0)
        return result;

    auto const held = census.cells.find(StreamCellKey(best->race, best->cls));
    result.guid = best->guid;
    result.race = best->race;
    result.cls = best->cls;
    result.held = held == census.cells.end() ? 0 : held->second;
    result.target = result.held - bestExcess;
    result.choice = choice;
    return result;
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
