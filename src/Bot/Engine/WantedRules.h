/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WANTEDRULES_H
#define _PLAYERBOT_WANTEDRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

// Logic cost LI27g: the short list of things in a bot's view that it may want, and when one of them wakes the bot.
// The invariant: each change that can make a visible thing wanted leads to an insert (Put) or to a new sort (Sort).
// What changed about the thing comes from the core's hooks; what changed about the bot needs a sort.
// Pure rules: no bots, no server, so tests/wanted-selftest.cpp drives them.
namespace WantedRules
{
enum Kind : std::uint8_t
{
    Giver,   // a person or object that may have a quest for the bot
    Order,   // a creature or object the bot's order seeks
    Object,  // a herb, an ore or a chest
    Corpse,  // a corpse with loot or a hide
    Enemy,   // a player of the other side
    KINDS
};

constexpr std::uint8_t Bit(Kind kind) { return static_cast<std::uint8_t>(1u << kind); }

inline char const* Name(Kind kind)
{
    constexpr std::array<char const*, KINDS> NAMES = {"giver", "order", "object", "corpse", "enemy"};
    return kind < KINDS ? NAMES[kind] : "?";
}

// How often a bot compares its list with its place
constexpr std::uint32_t WALK_MS = 500;
constexpr std::uint32_t STAND_MS = 1000;
constexpr std::uint32_t CompareMs(bool moving) { return moving ? WALK_MS : STAND_MS; }

// A thing this many times farther than its far line counts as new when it comes back
constexpr float LEAVE_FACTOR = 1.1f;

// How close counts, in yards. A far line is where the bot's looks begin to take the thing. A near line is where some
// looks take what they left from afar; 0: the kind has none
struct Reach
{
    float farYards = 0.0f;
    float nearYards = 0.0f;
};
using Reaches = std::array<Reach, KINDS>;

// 0: too far; 1: inside the far line; 2: inside the near line
constexpr std::uint8_t BandOf(Reach const& reach, float yards)
{
    if (yards <= reach.nearYards)
        return 2;
    return yards <= reach.farYards ? 1 : 0;
}

struct Entry
{
    std::uint64_t guid = 0;
    std::uint64_t key = 0;  // what the game says about the use of the thing
    std::uint8_t kinds = 0;
    // Per kind the nearest band that is settled (a look came, or the thing was refused), and the band that waits for
    // a look
    std::array<std::uint8_t, KINDS> settled{};
    std::array<std::uint8_t, KINDS> asked{};
};

// One bot's list. Only the bot's own update uses it
class List
{
public:
    // A thing came into view (seen), or something about its use changed. The same thing with the same key stays as it
    // is: most flag changes (a fight's begin and end) say nothing about the use. kinds 0: the bot does not want it
    void Put(std::uint64_t guid, std::uint8_t kinds, std::uint64_t key, bool seen)
    {
        auto const found =
            std::find_if(_entries.begin(), _entries.end(), [guid](Entry const& entry) { return entry.guid == guid; });
        if (!kinds)
        {
            if (found != _entries.end())
                Drop(static_cast<std::size_t>(found - _entries.begin()));
            return;
        }
        Entry entry;
        entry.guid = guid;
        entry.key = key;
        entry.kinds = kinds;
        if (found == _entries.end())
            _entries.push_back(entry);
        else if (seen || found->key != key || found->kinds != kinds)
            *found = entry;
    }

    // The bot changed: the caller puts all things in view again, and each counts as new
    void Clear() { _entries.clear(); }
    bool Empty() const { return _entries.empty(); }
    std::size_t Size() const { return _entries.size(); }

    // Compares each thing with the bot's place. yardsOf(guid): its distance, none for a thing no longer in view.
    // judge(guid, kind): whether the bot wants it now; asked once per band, right after yardsOf for the same thing.
    // Returns the kinds that ask for a look. They ask again at each compare until Looked
    template <class YardsOf, class Judge>
    std::uint8_t Compare(Reaches const& reaches, YardsOf&& yardsOf, Judge&& judge)
    {
        std::uint8_t asks = 0;
        for (std::size_t i = 0; i < _entries.size();)
        {
            Entry& entry = _entries[i];
            std::optional<float> const yards = yardsOf(entry.guid);
            if (!yards)
            {
                Drop(i);
                continue;
            }
            for (std::uint8_t kind = 0; kind < KINDS; ++kind)
                if ((entry.kinds & Bit(Kind(kind))) && Asks(entry, Kind(kind), reaches[kind], *yards, judge))
                    asks |= Bit(Kind(kind));
            ++i;
        }
        return asks;
    }

    // The bot looked: what asked is settled, until the thing or the bot changes or the thing comes nearer
    void Looked()
    {
        for (Entry& entry : _entries)
            for (std::uint8_t kind = 0; kind < KINDS; ++kind)
                entry.settled[kind] = std::max(entry.settled[kind], std::exchange(entry.asked[kind], std::uint8_t(0)));
    }

private:
    template <class Judge>
    static bool Asks(Entry& entry, Kind kind, Reach const& reach, float yards, Judge& judge)
    {
        std::uint8_t const band = BandOf(reach, yards);
        if (!band)
        {
            entry.asked[kind] = 0;
            if (yards > reach.farYards * LEAVE_FACTOR)
                entry.settled[kind] = 0;
            return false;
        }
        if (band <= entry.settled[kind])
            return entry.asked[kind] != 0;
        if (band <= entry.asked[kind])
            return true;
        if (!judge(entry.guid, kind))
        {
            entry.settled[kind] = band;
            entry.asked[kind] = 0;
            return false;
        }
        entry.asked[kind] = band;
        return true;
    }

    // The order of the entries means nothing
    void Drop(std::size_t at)
    {
        _entries[at] = _entries.back();
        _entries.pop_back();
    }

    std::vector<Entry> _entries;
};
}  // namespace WantedRules

#endif
