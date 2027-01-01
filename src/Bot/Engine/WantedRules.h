/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WANTEDRULES_H
#define _PLAYERBOT_WANTEDRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

// Logic cost LI27g: the short list of things in a bot's view that it may want, and when one of them wakes the bot.
// The invariant: each change that can make a visible thing wanted leads to an insert (Put) or to a new judgement
// (Renew). What changed about the thing comes from the core's hooks; what changed about the bot renews, and a new order
// also puts its whole view in again. Pure rules: no bots, no server, so tests/wanted-selftest.cpp drives them.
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

// Whether a change of the bot that makes these kinds new can make a thing wanted that is not on its list: an order
// names its targets, and a bot that turns free-for-all has an enemy in every other one (LI27k). Then the whole view is
// sorted again; a renewal reaches only what is listed
constexpr bool SortsView(std::uint8_t newKinds) { return (newKinds & (Bit(Order) | Bit(Enemy))) != 0; }

// How often a bot compares its list with its place
constexpr std::uint32_t WALK_MS = 500;
constexpr std::uint32_t STAND_MS = 1000;
constexpr std::uint32_t CompareMs(bool moving) { return moving ? WALK_MS : STAND_MS; }

// A thing this many times farther than its far line counts as new when it comes back
constexpr float LEAVE_FACTOR = 1.1f;

// How close counts, in yards. A far line is where the bot's looks begin to take the thing. A near line is where some
// looks take what they left from afar; 0: the kind has none. againMs: a thing in reach counts as new this long after
// the last look, for a kind whose looks also weigh what changes all the time and nothing announces; 0: it does not
struct Reach
{
    float farYards = 0.0f;
    float nearYards = 0.0f;
    std::uint32_t againMs = 0;
};
using Reaches = std::array<Reach, KINDS>;

// 0: too far; 1: inside the far line; 2: inside the near line
constexpr std::uint8_t BandOf(Reach const& reach, float yards)
{
    if (reach.nearYards > 0.0f && yards <= reach.nearYards)
        return 2;
    return yards <= reach.farYards ? 1 : 0;
}

// When and where the bot compared
struct Moment
{
    std::uint32_t ms = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// A thing whose next line is farther off than the bot has moved and the thing can have moved is not measured: nothing
// about it can have changed. A thing that can walk counts as faster than any mount, and is measured again after SKIP_MS
// at the latest: one that jumps (a charge, a teleport) is seen as early as the shortest regular look saw it
constexpr float THING_YARDS_PER_SECOND = 30.0f;
constexpr std::uint32_t SKIP_MS = 1500;
constexpr float SLACK_MARGIN_YARDS = 1.0f;  // a size that changes

struct Entry
{
    std::uint64_t guid = 0;
    std::uint64_t key = 0;  // what the game says about the use of the thing
    std::uint8_t kinds = 0;
    // Per kind the nearest band that is settled (a look came, or the thing was refused), and the band that waits for
    // a look
    std::array<std::uint8_t, KINDS> settled{};
    std::array<std::uint8_t, KINDS> asked{};
    bool fixed = false;  // it never moves
    float slack = 0.0f;  // yards from its next line when last measured; 0: measure it
    Moment at;
    std::uint32_t settledMs = 0;  // its last look or refusal
    std::uint8_t refused = 0;     // the kinds the judge refused since the last renewal
};

// What the hooks noted for the bot's next compare. A bot that flies, fights or lies dead compares nothing, for minutes:
// past NOTES_MAX the notes go and the whole view is due instead, each thing in it as one that just came into view, so
// that no thing and no change is lost. Guard it with a lock
constexpr std::size_t NOTES_MAX = 256;
template <class Note>
struct Notes
{
    std::vector<Note> kept;
    bool viewDue = false;

    void Add(Note const& note)
    {
        if (viewDue)
            return;
        if (kept.size() < NOTES_MAX)
        {
            kept.push_back(note);
            return;
        }
        kept.clear();
        viewDue = true;
    }
    // Moves the notes to `taken` (emptied first); true: the whole view is due
    bool Take(std::vector<Note>& taken)
    {
        taken.clear();
        taken.swap(kept);
        return std::exchange(viewDue, false);
    }
    void Clear()
    {
        kept.clear();
        viewDue = false;
    }
    bool Empty() const { return kept.empty() && !viewDue; }
};

// One bot's list. Only the bot's own update uses it
class List
{
public:
    // A thing came into view (seen), or something about its use changed. The same thing with the same key stays as it
    // is: most flag changes (a fight's begin and end) say nothing about the use. kinds 0: the bot does not want it
    void Put(std::uint64_t guid, std::uint8_t kinds, std::uint64_t key, bool seen, bool fixed = false)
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
        entry.fixed = fixed;
        if (found == _entries.end())
            _entries.push_back(entry);
        else if (seen || found->key != key || found->kinds != kinds)
            *found = entry;
    }

    // The bot changed: what was refused is judged again, and the kinds in newKinds count as new, looked at or not
    void Renew(std::uint8_t newKinds)
    {
        for (Entry& entry : _entries)
        {
            for (std::uint8_t kind = 0; kind < KINDS; ++kind)
                if ((entry.refused | newKinds) & Bit(Kind(kind)))
                    entry.settled[kind] = 0;
            entry.refused = 0;
            entry.slack = 0.0f;
        }
    }
    bool AnyRefused() const
    {
        return std::any_of(_entries.begin(), _entries.end(), [](Entry const& entry) { return entry.refused != 0; });
    }

    // Whether a change of the bot could matter: something was judged
    bool AnyJudged() const
    {
        auto const judged = [](std::uint8_t band) { return band != 0; };
        return std::any_of(_entries.begin(), _entries.end(),
                           [&judged](Entry const& entry)
                           {
                               return std::any_of(entry.settled.begin(), entry.settled.end(), judged) ||
                                      std::any_of(entry.asked.begin(), entry.asked.end(), judged);
                           });
    }

    // Whether a thing of this kind stands in reach, looked at or not
    bool Near(Kind kind) const
    {
        return std::any_of(_entries.begin(), _entries.end(), [kind](Entry const& entry)
                           { return (entry.kinds & Bit(kind)) && (entry.settled[kind] || entry.asked[kind]); });
    }

    void Clear() { _entries.clear(); }
    bool Empty() const { return _entries.empty(); }
    std::size_t Size() const { return _entries.size(); }

    // Compares each thing with the bot's place. yardsOf(guid): its distance, none for a thing no longer in view.
    // judge(guid, kind): whether the bot wants it now; asked once per band, right after yardsOf for the same thing.
    // Returns the kinds that ask for a look. They ask again at each compare until Looked
    template <class YardsOf, class Judge>
    std::uint8_t Compare(Reaches const& reaches, Moment const& now, YardsOf&& yardsOf, Judge&& judge)
    {
        std::uint8_t asks = 0;
        for (std::size_t i = 0; i < _entries.size();)
        {
            Entry& entry = _entries[i];
            if (Skips(entry, now))
            {
                ++i;
                continue;
            }
            std::optional<float> const yards = yardsOf(entry.guid);
            if (!yards)
            {
                Drop(i);
                continue;
            }
            std::uint8_t asked = 0;
            entry.slack = std::numeric_limits<float>::max();
            entry.at = now;
            for (std::uint8_t kind = 0; kind < KINDS; ++kind)
            {
                if (!(entry.kinds & Bit(Kind(kind))))
                    continue;
                if (Asks(entry, Kind(kind), reaches[kind], *yards, judge))
                    asked |= Bit(Kind(kind));
                entry.slack = std::min(entry.slack, SlackOf(entry.settled[kind], reaches[kind], *yards));
            }
            if (asked)
                entry.slack = 0.0f;
            asks |= asked;
            ++i;
        }
        return asks;
    }

    // The bot looked: what asked is settled, until the thing or the bot changes or the thing comes nearer
    void Looked(std::uint32_t nowMs)
    {
        for (Entry& entry : _entries)
        {
            if (std::any_of(entry.asked.begin(), entry.asked.end(), [](std::uint8_t band) { return band != 0; }))
                entry.settledMs = nowMs;
            for (std::uint8_t kind = 0; kind < KINDS; ++kind)
                entry.settled[kind] = std::max(entry.settled[kind], std::exchange(entry.asked[kind], std::uint8_t(0)));
        }
    }

private:
    static bool Skips(Entry const& entry, Moment const& now)
    {
        if (entry.slack <= SLACK_MARGIN_YARDS)
            return false;
        std::uint32_t const passedMs = now.ms - entry.at.ms;
        if (!entry.fixed && passedMs >= SKIP_MS)
            return false;
        float const x = now.x - entry.at.x;
        float const y = now.y - entry.at.y;
        float const z = now.z - entry.at.z;
        float const walked = entry.fixed ? 0.0f : THING_YARDS_PER_SECOND * static_cast<float>(passedMs) / 1000.0f;
        return std::sqrt(x * x + y * y + z * z) + walked + SLACK_MARGIN_YARDS < entry.slack;
    }

    // How far off the next line is that can change the answer: the far line for what is not settled, the near line for
    // what is settled only outside it, and for what is settled the line where it counts as new again
    static float SlackOf(std::uint8_t settled, Reach const& reach, float yards)
    {
        if (!settled)
            return yards - reach.farYards;
        if (reach.againMs)
            return 0.0f;
        float const leave = reach.farYards * LEAVE_FACTOR - yards;
        return settled == 1 && reach.nearYards > 0.0f ? std::min(leave, yards - reach.nearYards) : leave;
    }

    template <class Judge>
    static bool Asks(Entry& entry, Kind kind, Reach const& reach, float yards, Judge& judge)
    {
        std::uint8_t const band = BandOf(reach, yards);
        if (!band)
        {
            entry.asked[kind] = 0;
            if (yards > reach.farYards * LEAVE_FACTOR)
            {
                entry.settled[kind] = 0;
                entry.refused &= ~Bit(kind);
            }
            return false;
        }
        if (entry.settled[kind] && reach.againMs && entry.at.ms - entry.settledMs >= reach.againMs)
            entry.settled[kind] = 0;
        if (band <= entry.settled[kind])
            return entry.asked[kind] != 0;
        if (band <= entry.asked[kind])
            return true;
        if (!judge(entry.guid, kind))
        {
            entry.settled[kind] = band;
            entry.asked[kind] = 0;
            entry.refused |= Bit(kind);
            entry.settledMs = entry.at.ms;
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
