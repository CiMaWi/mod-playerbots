/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MATCHTRACERULES_H
#define _PLAYERBOT_MATCHTRACERULES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

#include "ControlChoice.h"
#include "GroupClaims.h"

// The match trace's rows for occasions, claims and stopped casts (PvP test bench VT18c), free of core objects so
// tests/match-trace-selftest.cpp proves them offline: their JSON, their size bounds, and who stopped a cast.
namespace MatchTraceRules
{
// The longest occasion name the size bound allows (MatchTrace.cpp asserts it for all of them)
constexpr std::size_t MAX_OCCASION_NAME = 32;
// Upper bounds of the rows' bytes with their comma, for guids and times of up to 7 digits and spells of up to 6
constexpr std::size_t OCCASION_BYTES = 56 + MAX_OCCASION_NAME;
constexpr std::size_t CLAIM_BYTES = 96;
constexpr std::size_t INTERRUPT_BYTES = 88;
constexpr std::size_t TEAM_BYTES = 120;

// What a claim row says: the claims of presses (GroupClaims::Kind without None), then the goals (GroupClaims::Intent)
constexpr std::array<char const*, 8> CLAIM_NAMES = {"interrupt", "control", "dispel",  "taunt",
                                                    "target",    "burst",   "protect", "retreat"};
constexpr std::uint8_t FIRST_INTENT = static_cast<std::uint8_t>(GroupClaims::Kind::Taunt);
static_assert(CLAIM_NAMES.size() == FIRST_INTENT + static_cast<std::size_t>(GroupClaims::Intent::Count));

// A control's purpose shares the claim's row, from this index on
constexpr std::uint8_t PURPOSES_FROM = 100;
// Trial: why no control goes at the healer to shut out
constexpr std::uint8_t WHYS_FROM = 150;
constexpr char const* WHY_NAMES[] = {"gone",  "claimed", "sight", "held", "heldElse", "immune",
                                     "noneReady", "rowsImmune", "far", "hit", "short"};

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

// tgt: a player's guid counter, 0 for another unit or none; spell: the press's, left out for a goal
inline std::string ClaimJson(std::uint32_t ms, std::uint64_t unit, std::uint8_t what, std::uint64_t target,
                             std::uint32_t spell)
{
    if (what >= WHYS_FROM)
        return RowStart(ms, "whynot", unit) + ",\"why\":\"" + WHY_NAMES[(what - WHYS_FROM) % std::size(WHY_NAMES)] +
               "\",\"tgt\":" + std::to_string(target) + "}";
    if (what >= PURPOSES_FROM)
        return RowStart(ms, "purpose", unit) + ",\"why\":\"" +
               ControlChoice::PURPOSE_NAMES[(what - PURPOSES_FROM) % std::size(ControlChoice::PURPOSE_NAMES)] +
               "\",\"tgt\":" + std::to_string(target) + ",\"spell\":" + std::to_string(spell) + "}";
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

// The unit reads a chance to kill the player `tgt` (WindowRules.h), or its end; points in tenths, why a mask
inline std::string WindowJson(std::uint32_t ms, std::uint64_t unit, bool open, std::uint64_t target,
                              std::int32_t points, std::uint32_t why)
{
    return RowStart(ms, "window", unit) + ",\"open\":" + (open ? "true" : "false") +
           ",\"tgt\":" + std::to_string(target) + ",\"points\":" + std::to_string(points) +
           ",\"why\":" + std::to_string(why) + "}";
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
