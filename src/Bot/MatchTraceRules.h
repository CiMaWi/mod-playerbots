/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MATCHTRACERULES_H
#define _PLAYERBOT_MATCHTRACERULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "GroupClaims.h"

// The match trace's rows for places, casts, occasions, claims and stopped casts (PvP test bench VT18c, pvp repairs
// VX12a), free of core objects so tests/match-trace-selftest.cpp proves them offline: their JSON, their size bounds,
// the trace's caps and who stopped a cast.
namespace MatchTraceRules
{
// The longest occasion name the size bound allows (MatchTrace.cpp asserts it for all of them)
constexpr std::size_t MAX_OCCASION_NAME = 32;
// Upper bounds of the rows' bytes with their comma, for guids and times of up to 7 digits and spells of up to 6
constexpr std::size_t OCCASION_BYTES = 56 + MAX_OCCASION_NAME;
constexpr std::size_t CLAIM_BYTES = 96;
constexpr std::size_t INTERRUPT_BYTES = 88;
constexpr std::size_t TEAM_BYTES = 120;
constexpr std::size_t SETUP_BYTES = 96;

constexpr std::size_t PLACE_BYTES = 162;
constexpr std::size_t CAST_BYTES = 96;

// A match asked for by trace=1 is sampled finely, one that the every-Nth rule picks is not
constexpr std::uint32_t PlaceIntervalMs(bool forced) { return forced ? 100 : 1000; }

// Places have a bound of their own, so a long match keeps them and its events: ten players every 100 ms for 30 minutes
constexpr std::uint32_t MAX_PLACES = 10 * 10 * 30 * 60;
// Rows only deaths may use once the others have reached the caps
constexpr std::uint32_t MAX_DEATH_RESERVE = 16;

enum class RowClass : std::uint8_t
{
    Event,
    Place,
    Death
};

// Which rows a trace still takes. The caps of events and bytes count everything but places; places have their own.
// Once any bound has cut the trace only deaths are kept.
class Budget
{
public:
    Budget(std::uint32_t maxEvents, std::size_t maxBytes, std::uint32_t maxPlaces, std::size_t baseBytes,
           std::size_t deathBytes)
        : _maxEvents(maxEvents),
          _maxBytes(maxBytes),
          _maxPlaces(maxPlaces),
          _reserve(std::min(MAX_DEATH_RESERVE, maxEvents / 4)),
          _reserveBytes(_reserve * deathBytes),
          _bytes(baseBytes)
    {
    }

    bool Take(RowClass type, std::size_t bytes)
    {
        bool const death = type == RowClass::Death;
        char const* reason = nullptr;
        if (_reason && !death)
            reason = _reason;
        else if (type == RowClass::Place)
            reason = _places >= _maxPlaces ? "places" : nullptr;
        else if (_events >= (death ? _maxEvents : _maxEvents - _reserve))
            reason = "events";
        else if (_bytes + bytes > (death ? _maxBytes : _maxBytes - _reserveBytes))
            reason = "bytes";

        if (reason)
        {
            ++_dropped;
            if (!_reason)
                _reason = reason;

            return false;
        }

        if (type == RowClass::Place)
        {
            ++_places;
            _placeBytes += bytes;
        }
        else
        {
            ++_events;
            _bytes += bytes;
        }

        return true;
    }

    bool Cut() const { return _reason != nullptr; }
    char const* Reason() const { return _reason ? _reason : ""; }
    std::uint32_t Dropped() const { return _dropped; }
    std::uint32_t Events() const { return _events; }
    std::uint32_t Places() const { return _places; }
    // The estimated bytes of the line without its places, and of the places
    std::size_t Bytes() const { return _bytes; }
    std::size_t PlaceBytes() const { return _placeBytes; }

private:
    std::uint32_t _maxEvents;
    std::size_t _maxBytes;
    std::uint32_t _maxPlaces;
    std::uint32_t _reserve;
    std::size_t _reserveBytes;
    std::size_t _bytes;
    std::size_t _placeBytes = 0;
    std::uint32_t _events = 0;
    std::uint32_t _places = 0;
    std::uint32_t _dropped = 0;
    char const* _reason = nullptr;
};

// What a claim row says: the claims of presses (GroupClaims::Kind without None), then the goals (GroupClaims::Intent)
constexpr std::array<char const*, 9> CLAIM_NAMES = {"interrupt", "control", "dispel",  "taunt", "target",
                                                    "burst",     "protect", "retreat", "hold"};
constexpr std::uint8_t FIRST_INTENT = static_cast<std::uint8_t>(GroupClaims::Kind::Taunt);
static_assert(CLAIM_NAMES.size() == FIRST_INTENT + static_cast<std::size_t>(GroupClaims::Intent::Count));

// A press's kind (never None) and a goal as an index of CLAIM_NAMES
constexpr std::uint8_t ClaimIndex(GroupClaims::Kind kind) { return static_cast<std::uint8_t>(kind) - 1; }
constexpr std::uint8_t ClaimIndex(GroupClaims::Intent intent)
{
    return FIRST_INTENT + static_cast<std::uint8_t>(intent);
}

inline std::string RowStart(std::uint32_t ms, std::string_view kind, std::uint64_t unit)
{
    return "{\"t\":" + std::to_string(ms) + ",\"k\":\"" + std::string(kind) + "\",\"u\":" + std::to_string(unit);
}

inline std::string OccasionJson(std::uint32_t ms, std::uint64_t unit, std::string_view name)
{
    return RowStart(ms, "occasion", unit) + ",\"kind\":\"" + std::string(name) + "\"}";
}

// What one player is doing at one moment
struct Place
{
    float x;
    float y;
    float z;
    float o;
    std::uint8_t health;   // %
    std::uint8_t mana;     // %, 0 without a mana bar
    std::uint64_t target;  // a player's guid counter, 0 for another unit or none
    std::uint32_t moveFlags;
    bool moving;
    std::uint8_t speed;  // what the unit could run, in tenths of a yard a second
    bool slowed;         // under another's snare, daze or chill (a root is a cc_on row)
};

inline std::string PlaceJson(std::uint32_t ms, std::uint64_t unit, Place const& place)
{
    char coords[128];
    std::snprintf(coords, sizeof(coords), ",\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"o\":%.3f", place.x, place.y, place.z,
                  place.o);
    char speed[32];
    std::snprintf(speed, sizeof(speed), ",\"sp\":%u.%u,\"sl\":%d}", place.speed / 10u, place.speed % 10u,
                  place.slowed ? 1 : 0);
    return RowStart(ms, "pos", unit) + coords + ",\"hp\":" + std::to_string(place.health) +
           ",\"mp\":" + std::to_string(place.mana) + ",\"tg\":" + std::to_string(place.target) +
           ",\"mov\":" + (place.moving ? "1" : "0") + ",\"mf\":" + std::to_string(place.moveFlags) + speed;
}

// A cast's start (with its cast time in ms) or finish
inline std::string CastJson(std::uint32_t ms, std::uint64_t unit, bool start, std::uint32_t spell, std::uint64_t target,
                            std::uint32_t castMs)
{
    return RowStart(ms, start ? "cast_start" : "cast_finish", unit) + ",\"spell\":" + std::to_string(spell) +
           ",\"tgt\":" + std::to_string(target) + (start ? ",\"ct\":" + std::to_string(castMs) : "") + "}";
}

// tgt: a player's guid counter, 0 for another unit or none; spell: the press's, left out for a goal
inline std::string ClaimJson(std::uint32_t ms, std::uint64_t unit, std::uint8_t what, std::uint64_t target,
                             std::uint32_t spell)
{
    return RowStart(ms, "claim", unit) + ",\"what\":\"" + CLAIM_NAMES[what < CLAIM_NAMES.size() ? what : 0] +
           "\",\"tgt\":" + std::to_string(target) + (spell ? ",\"spell\":" + std::to_string(spell) : "") + "}";
}

// unit's cast of `spell` was stopped by the player `by` (or its pet) with the spell `with`
inline std::string InterruptJson(std::uint32_t ms, std::uint64_t unit, std::uint64_t by, std::uint32_t spell,
                                 std::uint32_t with)
{
    return RowStart(ms, "interrupt", unit) + ",\"by\":" + std::to_string(by) + ",\"spell\":" + std::to_string(spell) +
           ",\"with\":" + std::to_string(with) + "}";
}

// The unit reads a new phase of its team's fight (arena team play VA3) about the player `tgt`, 0 for none; own and
// enemy: tenths of a second until each side loses its next member, -10 unknown
inline std::string TeamJson(std::uint32_t ms, std::uint64_t unit, std::string_view phase, std::uint64_t target,
                            std::int32_t own, std::int32_t enemy)
{
    return RowStart(ms, "team", unit) + ",\"phase\":\"" + std::string(phase) + "\",\"tgt\":" + std::to_string(target) +
           ",\"own\":" + std::to_string(own) + ",\"enemy\":" + std::to_string(enemy) + "}";
}

// The unit's answer on its team's set-up (PvP round 2, VZ16): the moment (SetupRules::MomentName), the row of the
// control it would hold with (-1: none), the tenths of a yard to walk for it, and whether the answer without walks,
// which it acts on, says the same
inline std::string SetupJson(std::uint32_t ms, std::uint64_t unit, std::string_view moment, std::int32_t row,
                             std::int32_t yards, bool same)
{
    return RowStart(ms, "setup", unit) + ",\"m\":\"" + std::string(moment) + "\",\"row\":" + std::to_string(row) +
           ",\"yd\":" + std::to_string(yards) + ",\"same\":" + (same ? "1" : "0") + "}";
}

// The casts that ended on this thread and not by their caster, until the spell that ended them names itself. The core
// cancels the cast inside the stopping spell and tells of that spell right after: of its cast once the interrupt
// effect ran, of its aura once the aura's effects did. A cast that broke off for another reason finds no such spell
// and is forgotten.
class StopMemory
{
public:
    // The stop and its author's hook are one call: on a running clock that is this long at most
    static constexpr std::uint32_t KEEP_MS = 10;

    void Note(std::uint32_t arena, std::uint64_t unit, std::uint32_t spell, std::uint32_t nowMs)
    {
        _open[_next] = Stop{arena, unit, spell, nowMs};
        _next = (_next + 1) % _open.size();
        _any = true;
    }

    // One test: false until a traced cast was stopped on this thread
    bool Any() const { return _any; }

    // The spell of the unit's stopped cast, taken out; 0 for none
    std::uint32_t Take(std::uint32_t arena, std::uint64_t unit, std::uint32_t nowMs)
    {
        std::uint32_t spell = 0;
        bool any = false;
        for (Stop& stop : _open)
        {
            if (stop.spell && nowMs - stop.ms > KEEP_MS)
                stop = Stop{};
            if (stop.spell && !spell && stop.arena == arena && stop.unit == unit)
            {
                spell = stop.spell;
                stop = Stop{};
            }
            any = any || stop.spell;
        }

        _any = any;
        return spell;
    }

private:
    struct Stop
    {
        std::uint32_t arena = 0;
        std::uint64_t unit = 0;
        std::uint32_t spell = 0;  // 0: free
        std::uint32_t ms = 0;
    };

    std::array<Stop, 4> _open{};
    std::size_t _next = 0;
    bool _any = false;
};
}  // namespace MatchTraceRules

#endif
