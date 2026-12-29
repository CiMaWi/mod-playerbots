/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENEMYHARMLEARNING_H
#define _PLAYERBOT_ENEMYHARMLEARNING_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "EnemyHarmRules.h"

// What creature kinds do around themselves, as the data states it and as the server saw it cast (AZ.11). Game-free;
// EnemyHarms.cpp hears the casts and deaths. Proven by tests/enemy-harm-selftest.cpp under its mutants.
// - A script casts its death's strike from the fatal hit, before the creature is dead, or from its death: a strike is
//   the death's own when the creature dies in the same world update and the strike came before its death ended
// - A creature that kills itself says nothing: such a strike comes when it chooses, not when it is killed
// - The latest death of a kind decides: a strike that only happened to come with a death goes with the next one
// - A pulse is a cast that names the periodic effect it came from; the strongest one stays, as some grow
namespace EnemyHarmRules
{
constexpr std::size_t RECENT_MAX = 8;  // creatures that strike and die in one update on one thread nest no deeper

inline std::uint64_t DeathKey(std::uint32_t entry) { return static_cast<std::uint64_t>(entry) << 32; }

// Spell ids stay below 2^20
inline std::uint64_t PulseKey(std::uint32_t entry, std::uint32_t auraId, std::uint8_t effect)
{
    return DeathKey(entry) | (static_cast<std::uint64_t>(auraId) << 2) | (effect + 1u);
}

// The latest strikes of the creatures one thread runs; a cast and the death it belongs to share the thread
class RecentStrikes
{
public:
    void Note(std::uint64_t unit, std::uint32_t update, Strike const& strike)
    {
        _each[_next] = {unit, update, strike};
        _next = (_next + 1) % RECENT_MAX;
    }

    // What the dying creature struck in this update, all its strikes together; a radius of 0: nothing
    Strike OfDeath(std::uint64_t unit, std::uint32_t update) const
    {
        Strike all;
        for (One const& one : _each)
        {
            bool sameUpdate = one.update == update;
#ifdef ENEMY_HARM_RULES_MUTANTS
            sameUpdate = sameUpdate || mutant == Mutant::AnyUpdate;
#endif
            if (one.unit == unit && sameUpdate)
                all = Both(all, one.strike);
        }
        return all;
    }

private:
    struct One
    {
        std::uint64_t unit = 0;
        std::uint32_t update = 0;
        Strike strike;
    };
    std::array<One, RECENT_MAX> _each{};
    std::size_t _next = 0;
};

// Every map thread reads and writes it; a write only when a kind's harm is new or changes
class KnownStrikes
{
public:
    void Clear()
    {
        std::unique_lock const lock(_mutex);
        _known.clear();
    }

    // What the data says of a kind's death; what is seen later does not change it
    void State(std::uint64_t key, Strike const& strike)
    {
        std::unique_lock const lock(_mutex);
        _known[key] = {strike, true};
    }

    // A radius of 0: none known
    Strike Find(std::uint64_t key) const
    {
        std::shared_lock const lock(_mutex);
        auto const found = _known.find(key);
        return found == _known.end() ? Strike{} : found->second.strike;
    }

    // One pulse was seen. True: the first of its kind
    bool SeePulse(std::uint64_t key, Strike const& strike)
    {
        Strike const known = Find(key);
        if (Same(known, Stronger(known, strike)))
            return false;
        std::unique_lock const lock(_mutex);
        Known& entry = _known[key];
        bool const first = !entry.strike;
        entry.strike = Stronger(entry.strike, strike);
        return first;
    }

    // One death was seen, with its strike or without. True: the kind is new
    bool SeeDeath(std::uint64_t key, Strike const& strike, bool ownHand)
    {
#ifdef ENEMY_HARM_RULES_MUTANTS
        if (mutant == Mutant::OwnHandCounts)
            ownHand = false;
#endif
        if (ownHand || Same(Find(key), strike))
            return false;
        std::unique_lock const lock(_mutex);
        auto const found = _known.find(key);
        if (found != _known.end() && found->second.stated)
            return false;
        if (!strike)
        {
#ifdef ENEMY_HARM_RULES_MUTANTS
            if (mutant == Mutant::NeverForgets)
                return false;
#endif
            _known.erase(key);
            return false;
        }
        _known[key] = {strike, false};
        return found == _known.end();
    }

private:
    struct Known
    {
        Strike strike;
        bool stated = false;
    };

    static bool Same(Strike const& a, Strike const& b)
    {
        return a.radius == b.radius && a.damage == b.damage && a.share == b.share;
    }

    mutable std::shared_mutex _mutex;
    std::unordered_map<std::uint64_t, Known> _known;
};
}  // namespace EnemyHarmRules

#endif
