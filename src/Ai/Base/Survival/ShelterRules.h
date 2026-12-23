/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SHELTERRULES_H
#define PLAYERBOTS_SHELTERRULES_H

#include <cstddef>
#include <cstdint>
#include <string_view>

// PvP survival (VR14): when a bot in trouble leaves the sight of the enemies who shoot at it, and when it comes back.
// The last healer of an arena side goes sooner and stays until it is healed. Pure: the game side reads the facts and
// walks
namespace ShelterRules
{
constexpr float TROUBLE_SECONDS = 8.0f;        // it begins under this ...
constexpr float TROUBLE_PCT = 60.0f;           // ... and under this health
constexpr float WELL_PCT = 60.0f;              // it comes back at this health ...
constexpr float ALONE_PCT = 85.0f;             // the last healer of its side goes under this ...
constexpr float ALONE_WELL_PCT = 95.0f;        // ... and comes back at this
constexpr float SAFE_SECONDS = 12.0f;          // ... when it lives this long
constexpr float ARRIVAL_SPARE_SECONDS = 0.5f;  // the bot lives this much longer than the walk
constexpr float MATE_SECONDS = 6.0f;           // a healer comes back for a mate under this
constexpr std::uint32_t HOLD_MS = 2000;        // it lasts at least this long
constexpr std::uint32_t WALK_MS = 5000;        // the way to the place
constexpr std::uint32_t FOLLOWED_MS = 2000;    // seen or hit this long at a stretch, no new place: no shelter
constexpr std::uint32_t MOST_MS = 12000;       // the enemies have the mates alone for so long; no limit without mates
constexpr std::uint32_t REFUSE_MS = 8000;  // no new one after an end other than Well; the last healer: Followed, Place

struct Facts
{
    std::uint32_t nowMs = 0;
    float healthPct = 100.0f;
    float liveS = 3600.0f;
    std::uint32_t shooters = 0;  // enemies who aim at the bot from afar and see it
    std::uint32_t melee = 0;     // enemies on it at arm's length
    bool healer = false;
    bool alone = false;           // a healer whose side is dead: nobody waits for it, and time is on its side
    bool mends = true;            // somebody heals it there, or it can eat
    float mateSeconds = 3600.0f;  // the shortest life among the mates
    bool place = false;           // a place out of sight is known, or the bot is at one
    bool atPlace = false;         // no enemy sees the bot
    float walkSeconds = 0.0f;     // to the place
    bool held = false;            // rooted, stunned or out of control
    bool killInReach = false;     // the bot's target dies in a moment and the bot can hit it
    bool leaves = false;          // a flight from the fight or a drink has the bot
};

enum class End : std::uint8_t
{
    None = 0,
    Well,      // healed up, and it lives long
    Mate,      // a mate needs the healer
    Kill,      // the target falls first
    Followed,  // the enemies came round
    Place,     // no way there in time
    Time,      // long enough
    Left,      // a flight or a drink took over, or the fight is over
    Count
};

constexpr std::string_view Word(End end)
{
    constexpr std::string_view WORDS[] = {"none", "well", "mate", "kill", "followed", "place", "time", "left"};
    static_assert(sizeof(WORDS) / sizeof(WORDS[0]) == static_cast<std::size_t>(End::Count));
    return end < End::Count ? WORDS[static_cast<std::size_t>(end)] : std::string_view("none");
}

// The bot would go if it knew a place: asked first, because the question for one costs sight rays. Against melee alone
// a corner saves nothing: they come along
constexpr bool Wants(Facts const& facts)
{
    return facts.mends && !facts.leaves && !facts.held && !facts.killInReach &&
           (facts.alone ? facts.healthPct < ALONE_PCT
                        : facts.liveS < TROUBLE_SECONDS && facts.healthPct < TROUBLE_PCT) &&
           facts.shooters > 0 && facts.shooters >= facts.melee &&
           !(facts.healer && facts.mateSeconds < MATE_SECONDS && facts.mateSeconds < facts.liveS);
}

class State
{
public:
    // Each look of the bot; true while it is on its way or out of sight
    bool Step(Facts const& facts)
    {
        if (!_on)
        {
            if (!Bars(facts) && Wants(facts) && facts.place && facts.walkSeconds + ARRIVAL_SPARE_SECONDS < facts.liveS)
                Begin(facts.nowMs);
            return _on;
        }
        if (End const end = EndOf(facts); end != End::None)
            Close(end, facts.nowMs);
        return _on;
    }

    // The bot is dead or the fight is over: no fact counts any more
    void Leave(std::uint32_t nowMs)
    {
        if (_on)
            Close(End::Left, nowMs);
    }

    bool Refused(std::uint32_t nowMs) const
    {
        // by the time left, so an old end does not refuse again half a clock later
        return _refused && _refuseUntilMs - nowMs - 1u < REFUSE_MS;
    }

    // The last healer goes again at once, unless the last walk did not get it out of sight
    bool Bars(Facts const& facts) const
    {
        return Refused(facts.nowMs) && !(facts.alone && _end != End::Followed && _end != End::Place);
    }

    bool On() const { return _on; }
    bool Arrived() const { return _arrived; }
    End LastEnd() const { return _end; }

private:
    void Begin(std::uint32_t nowMs)
    {
        _on = true;
        _arrived = false;
        _refused = false;
        _end = End::None;
        _sinceMs = _quietMs = nowMs;
    }

    End EndOf(Facts const& facts)
    {
        if (facts.leaves)
            return End::Left;
        if (facts.killInReach)
            return End::Kill;
        if (facts.healer && facts.mateSeconds < MATE_SECONDS && facts.mateSeconds < facts.liveS)
            return End::Mate;
        std::uint32_t const ageMs = facts.nowMs - _sinceMs;
        _arrived = _arrived || facts.atPlace;
        if (!_arrived)
            return (!facts.place && !facts.held) || ageMs >= WALK_MS ? End::Place : End::None;
        if (facts.atPlace && !facts.melee)
            _quietMs = facts.nowMs;
        if (facts.nowMs - _quietMs >= FOLLOWED_MS)
            return End::Followed;
        if (ageMs >= HOLD_MS && facts.healthPct >= (facts.alone ? ALONE_WELL_PCT : WELL_PCT) &&
            facts.liveS >= SAFE_SECONDS)
            return End::Well;
        return ageMs >= MOST_MS && !facts.alone ? End::Time : End::None;
    }

    void Close(End end, std::uint32_t nowMs)
    {
        _on = false;
        _end = end;
        _refused = end != End::Well;
        _refuseUntilMs = nowMs + REFUSE_MS;
    }

    bool _on = false;
    bool _arrived = false;
    bool _refused = false;
    End _end = End::None;
    std::uint32_t _sinceMs = 0;
    std::uint32_t _quietMs = 0;  // the last look at which nobody saw or hit it
    std::uint32_t _refuseUntilMs = 0;
};
}  // namespace ShelterRules

#endif
