/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPKEEPRULES_H
#define _PLAYERBOT_PVPKEEPRULES_H

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What a bot keeps of world PvP over a logout (WP60, WP.31): its enthusiasm and the last players who killed it. The
// store is PvpKeep.cpp. Game-free, for tests/pvp-memory-selftest.cpp. Every time is in unix seconds of GameTime
namespace WorldPvp::PvpKeep
{
constexpr std::size_t KILLERS_MAX = 4;
constexpr uint32_t KILLER_SECONDS = 4 * 60 * 60;

// One player who killed the bot, known until `until`; guid 0 for a free place
struct Killer
{
    uint32_t guid = 0;
    uint32_t until = 0;

    bool operator==(Killer const&) const = default;
};

using Killers = std::array<Killer, KILLERS_MAX>;

inline bool Holds(Killer const& killer, uint32_t now) { return killer.guid && now < killer.until; }

// Puts the killer in the place it has, else in the one that ends first: a free place (until 0), an ended one, or the
// oldest
inline void Put(Killers& killers, Killer const& killer)
{
    if (!killer.guid)
        return;
    auto place = std::find_if(killers.begin(), killers.end(),
                              [&killer](Killer const& known) { return known.guid == killer.guid; });
    if (place == killers.end())
        place = std::min_element(killers.begin(), killers.end(),
                                 [](Killer const& a, Killer const& b) { return a.until < b.until; });
    if (killer.until > place->until)
        *place = killer;
}

// A kill at `now`; one by a player already known only moves its end
inline void Remember(Killers& killers, uint32_t guid, uint32_t now) { Put(killers, {guid, now + KILLER_SECONDS}); }

inline bool Knows(Killers const& killers, uint32_t guid, uint32_t now)
{
    return std::any_of(killers.begin(), killers.end(),
                       [guid, now](Killer const& killer) { return killer.guid == guid && Holds(killer, now); });
}

// The killers still known at `now`, without gaps
inline Killers Live(Killers const& killers, uint32_t now)
{
    Killers live{};
    std::copy_if(killers.begin(), killers.end(), live.begin(),
                 [now](Killer const& killer) { return Holds(killer, now); });
    return live;
}

inline std::size_t Count(Killers const& killers, uint32_t now)
{
    return static_cast<std::size_t>(
        std::count_if(killers.begin(), killers.end(), [now](Killer const& killer) { return Holds(killer, now); }));
}

// The killer of the latest kill still known, 0 for none
inline uint32_t Latest(Killers const& killers, uint32_t now)
{
    auto const latest = std::max_element(killers.begin(), killers.end(),
                                         [](Killer const& a, Killer const& b) { return a.until < b.until; });
    return Holds(*latest, now) ? latest->guid : 0;
}

struct Kept
{
    std::optional<double> enthusiasm;  // settled at savedAt
    uint32_t savedAt = 0;
    Killers killers{};

    bool operator==(Kept const&) const = default;
};

// What is saved at `now`: the settled enthusiasm and the killers still known
inline Kept Make(double enthusiasm, Killers const& killers, uint32_t now)
{
    return {enthusiasm, now, Live(killers, now)};
}

// The value a login starts with. The time offline gives nothing: recovery counts time in play, and all of it up to the
// save is in the value
inline std::optional<double> StartOf(Kept const& kept, double max)
{
    if (!kept.enthusiasm)
        return std::nullopt;
    return std::clamp(*kept.enthusiasm, 0.0, max);
}

// --- The table playerbots_bot_pvp ---

enum class Kind : uint8_t
{
    Enthusiasm = 0,  // value: the enthusiasm; time: when it was saved
    Killer = 1       // other: the killer; time: its end
};

struct Row
{
    uint8_t kind = 0;
    uint32_t other = 0;
    double value = 0.0;
    uint32_t time = 0;
};

inline std::vector<Row> RowsOf(Kept const& kept)
{
    std::vector<Row> rows;
    if (kept.enthusiasm)
        rows.push_back({static_cast<uint8_t>(Kind::Enthusiasm), 0, *kept.enthusiasm, kept.savedAt});
    for (Killer const& killer : kept.killers)
        if (killer.guid)
            rows.push_back({static_cast<uint8_t>(Kind::Killer), killer.guid, 0.0, killer.until});
    return rows;
}

// One loaded row, in any order; an unknown kind is left out
inline void AddRow(Kept& kept, Row const& row)
{
    if (row.kind == static_cast<uint8_t>(Kind::Enthusiasm))
    {
        kept.enthusiasm = row.value;
        kept.savedAt = row.time;
    }
    else if (row.kind == static_cast<uint8_t>(Kind::Killer))
        Put(kept.killers, {row.other, row.time});
}

inline std::string DeleteText(uint32_t guid)
{
    return "DELETE FROM playerbots_bot_pvp WHERE guid = " + std::to_string(guid);
}

// The shortest text that reads back as the same double
inline std::string NumberText(double value)
{
    std::array<char, 32> text{};
    std::to_chars_result const end = std::to_chars(text.data(), text.data() + text.size(), value);
    return std::string(text.data(), end.ptr);
}

// Empty when there is nothing to insert
inline std::string InsertText(uint32_t guid, Kept const& kept)
{
    std::string text;
    for (Row const& row : RowsOf(kept))
    {
        text += text.empty() ? "INSERT INTO playerbots_bot_pvp (guid, kind, other, value, time) VALUES (" : ", (";
        text += std::to_string(guid) + ", " + std::to_string(row.kind) + ", " + std::to_string(row.other) + ", " +
                NumberText(row.value) + ", " + std::to_string(row.time) + ")";
    }
    return text;
}
}  // namespace WorldPvp::PvpKeep

#endif
