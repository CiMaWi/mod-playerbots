/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLEERULES_H
#define _PLAYERBOT_FLEERULES_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

// The flight from attacking enemy players (FleeAttackersAction): its state and the rules that begin and end it.
// Player-free for the selftest (tests/flee-rules-selftest.cpp)
namespace FleeRules
{
enum class Outcome : std::uint8_t
{
    None,
    Escaped,   // out of PvP combat, or clear of every attacker
    Cornered,  // for the cornered time the nearest attacker, close behind, got no farther, or no way led on
    Bound      // the flight's time bound
};

// The world log's source word of a Flee row (literals: the log keeps the pointer)
constexpr char const* Word(Outcome outcome)
{
    switch (outcome)
    {
        case Outcome::Escaped:
            return "escaped";
        case Outcome::Cornered:
            return "cornered";
        case Outcome::Bound:
            return "bound";
        default:
            return "none";
    }
}

// A gain is the nearest attacker this much farther than ever before in the flight
constexpr float GAIN_YARDS = 1.0f;
// A flight runs on this far past the escape distance, where the next one would begin: a pursuer who is dropped at the
// escape distance itself is back within it a second later
constexpr float CLEAR_FACTOR = 1.5f;
// Farther behind than this a pursuer corners nobody: one who is as fast as the bot does not catch it, and one who
// stops to cast falls back. The flight goes on until its bound
constexpr float CORNERED_YARDS = 10.0f;
// A bot that runs and stays within this circle for the cornered time has run into a bay: attackers who shoot stay
// farther off than CORNERED_YARDS, and it would run on the spot, hitting nobody, until its bound
constexpr float STAYS_YARDS = 8.0f;
// A turn adds at most this much to the time without a gain, so a pause of the bot's AI (a stun, a delay) counts once
constexpr std::uint32_t TURN_MS = 1000;

// Who attacks the bot, an enemy player or a pet, as the bot that wants to leave sees him
struct Pursuer
{
    float yards = 0.0f;
    bool atHand = false;    // he fights at hand and does not cast now; else he shoots or casts
    bool helpless = false;  // stunned, confused or afraid
    bool rooted = false;
    bool slowed = false;
};

// The bot itself
struct Leaver
{
    bool held = false;  // rooted, stunned, confused or afraid
    bool slowed = false;
};

// Beyond this a pursuer who shoots or casts has to come after the bot first
constexpr float SHOT_YARDS = 30.0f;
// A slowed pursuer nearer than this still strikes before the bot is away
constexpr float STRIKE_YARDS = 5.0f;

// Whether a bot that wants to leave the fight gets away from this pursuer. From one who is as fast and free to follow
// it does not: more of the bots that fight on live than of those that run from him (open-world fights VW.28)
constexpr bool GetsAway(Pursuer const& pursuer, Leaver const& bot)
{
    if (pursuer.helpless)
        return true;
    if (bot.held)
        return false;
    if (!pursuer.atHand)
        return pursuer.yards > SHOT_YARDS;
    return pursuer.rooted || pursuer.yards > CORNERED_YARDS ||
           (pursuer.slowed && !bot.slowed && pursuer.yards > STRIKE_YARDS);
}

struct Limits
{
    float escapeYards;
    std::uint32_t corneredMs;
    std::uint32_t boundMs;
};

struct Flight
{
    bool active = false;
    // It ended cornered or by its bound: the bot stands and fights and does not flee again in this fight episode (in
    // PvP combat or engaged; EpisodeEnd)
    bool stood = false;
    std::uint32_t startMs = 0;
    std::uint32_t lastMs = 0;
    std::uint32_t noGainMs = 0;
    float bestYards = 0.0f;
    std::uint32_t mapId = 0;
    float startX = 0.0f;
    float startY = 0.0f;
    // The middle of the circle it has not left, and for how long (StaysPut)
    float stayX = 0.0f;
    float stayY = 0.0f;
    std::uint32_t stayMs = 0;
    // The way out taken last, and when it was looked for (FleeEntries.h)
    std::optional<float> way;
    std::uint32_t lookMs = 0;
    std::optional<std::uint32_t> searchMs;  // ... and the way round (FleeWay.h)
    // The tools pressed at pursuers (HinderRules.h), the last one's time, and whether the start's row is written
    std::uint32_t hinders = 0;
    std::uint32_t hinderMs = 0;
    bool hinderNoted = false;
    bool hinderKnown = false;
};

// Whether a flight begins: enemy players are in PvP combat with the bot, the nearest closer than the escape distance,
// and it has not stood in this PvP combat
inline bool Begins(Flight const& flight, std::uint32_t foes, float nearestYards, Limits const& limits)
{
    return !flight.active && !flight.stood && foes != 0 && nearestYards < limits.escapeYards;
}

inline void Begin(Flight& flight, float nearestYards, std::uint32_t nowMs)
{
    flight = Flight();
    flight.active = true;
    flight.startMs = nowMs;
    flight.lastMs = nowMs;
    flight.bestYards = nearestYards;
}

// One turn of a flight under way. `foes`: the enemy players in PvP combat with the bot, `nearestYards` the nearest's
// distance; `canMove`: the bot is not rooted, stunned or the like; `noWay`: the steering layer's last step had
// nowhere to go (NowhereToGo, WP63). The time without a gain counts only turns in which the bot can move and
// the nearest attacker is close behind, and the measure starts again from where he is after that. Without a way out it
// counts however far he is: who shoots needs not come near
inline Outcome Judge(Flight& flight, std::uint32_t foes, float nearestYards, bool canMove, bool noWay,
                     std::uint32_t nowMs, Limits const& limits)
{
    std::uint32_t const turnMs = std::min<std::uint32_t>(nowMs - flight.lastMs, TURN_MS);
    flight.lastMs = nowMs;
    if (!foes || nearestYards >= limits.escapeYards * CLEAR_FACTOR)
        return Outcome::Escaped;
    if (nowMs - flight.startMs >= limits.boundMs)
        return nearestYards >= limits.escapeYards ? Outcome::Escaped : Outcome::Bound;
    bool const gains = nearestYards >= flight.bestYards + GAIN_YARDS || nearestYards > CORNERED_YARDS;
    if (!canMove || (gains && !noWay))
    {
        flight.bestYards = std::min(nearestYards, CORNERED_YARDS);
        flight.noGainMs = 0;
        return Outcome::None;
    }
    flight.noGainMs += turnMs;
    return flight.noGainMs >= limits.corneredMs ? Outcome::Cornered : Outcome::None;
}

// Whether the bot, free to move, got no farther than STAYS_YARDS from one place for the cornered time. Asked at each
// turn of the flight, before Judge (which notes the turn's time); the time it cannot move does not count
inline bool StaysPut(Flight& flight, float x, float y, bool canMove, std::uint32_t nowMs, Limits const& limits)
{
    if (!canMove || std::hypot(x - flight.stayX, y - flight.stayY) >= STAYS_YARDS)
    {
        flight.stayX = x;
        flight.stayY = y;
        flight.stayMs = 0;
        return false;
    }
    flight.stayMs += std::min<std::uint32_t>(nowMs - flight.lastMs, TURN_MS);
    return flight.stayMs >= limits.corneredMs;
}

inline void End(Flight& flight, Outcome outcome)
{
    flight = Flight();
    flight.stood = outcome == Outcome::Cornered || outcome == Outcome::Bound;
}

// Item use WI16 (lane 2 reads it): the bot is cornered, it ended its flight cornered or by its bound and stands in
// this PvP combat
inline bool Cornered(Flight const& flight) { return flight.stood; }

// Whether the trigger of a strategy that wants the bot to flee is on (`wants`: its own reason, now). A flight under
// way runs to its outcome whatever the strategy wants by then; a bot that stood flees again only after its fight
// episode ended (EpisodeEnd); no flight begins out of PvP combat
inline bool Due(Flight const& flight, bool wants, bool pvpCombat)
{
    return flight.active || (wants && pvpCombat && !flight.stood);
}

// The fight episode's one reset edge (WorldPvp::NoteEpisode): `was` the last update's "in PvP combat or engaged",
// `now` this one's; true once, at the falling edge (a death passes it too)
inline bool EpisodeFell(bool& was, bool now)
{
    if (now == was)
        return false;
    was = now;
    return !now;
}

// At that edge the stand is over: the next PvP combat may be fled. A flight under way runs on to its outcome (its
// Flee row); a death resets the whole flight (PlayerbotAI::DoNextAction)
inline void EpisodeEnd(Flight& flight) { flight.stood = false; }

// The clock of the flights remembered (FleeInfo): a flight counts for this long. Ages are differences, since the
// millisecond clock wraps after 49.7 days
constexpr std::uint32_t REMEMBER_MS = 5000;

constexpr bool Forgotten(std::uint32_t atMs, std::uint32_t nowMs) { return nowMs - atMs > REMEMBER_MS; }

// Whether the last flight is too recent for the next one
constexpr bool TooSoon(std::uint32_t atMs, std::uint32_t minIntervalMs, std::uint32_t nowMs)
{
    return nowMs - atMs < minIntervalMs;
}

// Whether two headings in [0, 2 pi) differ by less than `limit` radians, the short way round
inline bool HeadingsWithin(float first, float second, float limit)
{
    constexpr float FULL_TURN = 6.2831853f;
    float const apart = std::fabs(first - second);
    return std::min(apart, FULL_TURN - apart) < limit;
}
}  // namespace FleeRules

#endif
