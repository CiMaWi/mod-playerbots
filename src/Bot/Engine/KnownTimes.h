/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_KNOWNTIMES_H
#define _PLAYERBOT_KNOWNTIMES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

// Logic cost LI27h: the times a bot outside a fight waits for. The rule that waits names the end of its wait
// (PlayerbotAI::LookAt, Waits), and the sleep after each check ends at the first of them. A named time stays until it
// has passed, so another look that comes before it does not lose it. Pure rules: tests/bot-events-selftest.cpp.
namespace BotEvents
{
constexpr std::uint32_t NO_TIME = std::numeric_limits<std::uint32_t>::max();

// What the bot waits for
enum class Due : std::uint8_t
{
    Status,    // the end of its status's time
    Act,       // the answer to an act at a quest's or an objective's target, the stay at an npc
    Errand,    // the next step at a mailbox, a bank or a vendor
    Gather,    // a node's respawn, the time at a stop, a catch
    Join,      // a group's request, the finder's teleport
    Cooldown,  // a cooldown of a spell it asked for
    Buff,      // the next look for mates to strengthen
    Mount,     // the next try to mount
    Rest,      // the next step of a recovery
    Promise,   // the promise to hold a neighbour first (HoldFirst.cpp)
    Move,      // the end of the time in which a move to the same place is refused as a repeat
    Loot,      // the next try at a loot it put off
    Scan,      // the next scan for loot around the bot
    Walk,      // the last yards of a trip's piece of way: the next piece is ordered before the bot stops
    Lead,      // the next look of the leader of a dungeon run
    // What the bot's own walk changes and no event tells (WAY_LOOK_MS)
    Ride,   // whether it can mount now
    Near,   // a node too far off its way
    Order,  // what its quest order judges anew in sight
    Count
};

constexpr std::array<std::string_view, static_cast<std::size_t>(Due::Count)> DUE_WORDS = {
    "status",  "act",  "errand", "gather", "join", "cooldown", "buff", "mount", "rest",
    "promise", "move", "loot",   "scan",   "walk", "lead",     "ride", "near",  "order"};

// LI27k: on its way a bot comes where it may mount and nearer to a node that was too far off; its quest order judges
// what is in sight anew. Who waits for such a thing names this look: the mean of the regular looks (1.5 to 4.5 s)
constexpr std::uint32_t WAY_LOOK_MS = 3000;
// What is a known way off is looked at when the bot can have gone it, and no sooner than this
constexpr std::uint32_t WAY_LEAST_MS = 1000;

// LI27k: the time of a small habit that brings looks. It comes whatever happens, so a look that only it brought must
// not find what a wake should have told (ClockFinds.h). The chance habits (HabitTurn) bring none: they ride on the
// looks that come anyway
constexpr bool IsHabitDue(Due due) { return due == Due::Scan; }

struct HabitTime
{
    Due due = Due::Count;  // Count: none
    std::uint32_t ms = NO_TIME;
};

// A small habit's time that ends the bot's sleep, and the first of its other known times, both from `sinceMs` on
struct HabitWait
{
    Due due = Due::Count;  // the habit's kind; Count: none
    std::uint32_t sinceMs = 0;
    std::uint32_t habitMs = 0;
    std::uint32_t otherMs = NO_TIME;

    // The sleep counts in whole updates, so a look may come this much before its time
    static constexpr std::uint32_t EARLY_MS = 200;

    void Other(std::uint32_t inMs) { otherMs = std::min(otherMs, inMs); }

    // The habit whose time alone has come, Count for none
    Due Brought(std::uint32_t nowMs) const
    {
        std::uint32_t const reached = nowMs - sinceMs + EARLY_MS;
        return reached >= habitMs && reached < otherMs ? due : Due::Count;
    }
};

class KnownTimes
{
public:
    // The bot wants a look in `inMs`. The earlier of two times of one kind stays: at that look the one who still
    // waits names its time again
    void Name(Due due, std::uint32_t nowMs, std::uint32_t inMs)
    {
        std::size_t const kind = static_cast<std::size_t>(due);
        std::uint32_t const ms = std::clamp<std::uint32_t>(inMs, 1, MOST_MS);
        if (Left(kind, nowMs) <= ms)
            return;
        at[kind] = nowMs + ms;
        named |= 1u << kind;
    }

    // The ms to the first time still ahead, NO_TIME for none; the habits' first goes to `habit`. The passed ones are
    // forgotten: their look has been
    std::uint32_t NextMs(std::uint32_t nowMs, HabitTime& habit)
    {
        std::uint32_t next = NO_TIME;
        for (std::size_t kind = 0; named >> kind; ++kind)
        {
            std::uint32_t const left = Left(kind, nowMs);
            if (left == NO_TIME)
                named &= ~(1u << kind);
            if (!IsHabitDue(static_cast<Due>(kind)))
                next = std::min(next, left);
            else if (left < habit.ms)
                habit = {static_cast<Due>(kind), left};
        }
        return next;
    }

    // Whether a time of this kind was named and lies ahead
    bool Ahead(Due due, std::uint32_t nowMs) const { return Left(static_cast<std::size_t>(due), nowMs) != NO_TIME; }

    // The kinds named and come since the last NextMs, a part of an update early too: what this look was wanted for
    std::uint32_t Come(std::uint32_t nowMs) const
    {
        std::uint32_t come = 0;
        for (std::size_t kind = 0; named >> kind; ++kind)
            if (std::uint32_t const left = Left(kind, nowMs); left == NO_TIME || left <= HabitWait::EARLY_MS)
                come |= named & (1u << kind);
        return come;
    }

private:
    // The ms clock wraps: a time lies ahead within half its range
    static constexpr std::uint32_t MOST_MS = 1u << 30;

    std::uint32_t Left(std::size_t kind, std::uint32_t nowMs) const
    {
        std::uint32_t const left = at[kind] - nowMs;
        return (named >> kind & 1u) && left && left <= MOST_MS ? left : NO_TIME;
    }

    std::array<std::uint32_t, static_cast<std::size_t>(Due::Count)> at{};
    std::uint32_t named = 0;
};

static_assert(static_cast<std::size_t>(Due::Count) < 32);

// The sooner of a time and a wait with `leftMs` to go; 0: the wait is over
constexpr std::uint32_t Sooner(std::uint32_t next, std::uint32_t leftMs)
{
    return leftMs ? std::min(next, leftMs) : next;
}

// What is left of a wait of `ms` that runs since `sinceMs`, 0 once it is over
constexpr std::uint32_t WaitLeftMs(std::uint32_t sinceMs, std::uint32_t ms, std::uint32_t nowMs)
{
    std::uint32_t const gone = nowMs - sinceMs;
    return gone < ms ? ms - gone : 0;
}

// LI27i: a small habit (a chat line, an emote, an invitation) draws the time of its next turn instead of rolling a die
// at each look, so that fewer looks do not make it rarer. The die rolled at most once in RepeatDelay; at the regular
// look (1.5 to 4.5 s) and RepeatDelay 2 s that was one roll in 3.5 s, 7/4 of the delay
constexpr std::uint32_t HabitRollMs(std::uint32_t repeatDelayMs) { return repeatDelayMs * 7 / 4; }

// The wait for the next turn of a habit with 1 chance in `sides` per roll: as many rolls as the die would have taken,
// drawn at once. `u` is uniform in (0, 1]
inline std::uint32_t HabitGapMs(std::int32_t sides, std::uint32_t rollMs, double u)
{
    double const rolls = sides > 1 ? 1.0 + std::floor(std::log(u) / std::log1p(-1.0 / sides)) : 1.0;
    return static_cast<std::uint32_t>(std::min(rolls * rollMs, static_cast<double>(1u << 30)));
}

// The time of one habit's next turn. A turn runs from the one before it, not from the look that took it: the rate does
// not depend on how often the bot looks
class HabitTurn
{
public:
    bool Drawn() const { return drawn; }
    // No turn is waited for: the die decides (a fight, a battleground)
    void Forget() { drawn = false; }

    // The ms to the turn, 0 once it has come
    std::uint32_t LeftMs(std::uint32_t nowMs) const
    {
        std::int32_t const left = static_cast<std::int32_t>(atMs - nowMs);
        return left > 0 ? static_cast<std::uint32_t>(left) : 0;
    }

    // Draws the next turn, `gapMs` after the one that has come. One a whole gap behind comes at the next look; after
    // a long time without a look (LATE_MS) the turns start anew from now
    void Draw(std::uint32_t nowMs, std::uint32_t gapMs)
    {
        std::uint32_t const late = nowMs - atMs;
        if (!drawn || late > LATE_MS)
            atMs = nowMs + gapMs;
        else
            atMs = late < gapMs ? atMs + gapMs : nowMs;
        drawn = true;
    }

private:
    static constexpr std::uint32_t LATE_MS = 40000;  // longer than any sleep (NET_MOST_MS)

    std::uint32_t atMs = 0;
    bool drawn = false;
};

// What the planner's job waits for (PlannerHook)
struct PlanWait
{
    std::uint32_t lastJobMs = 0;   // when the last job went out; 0: none yet
    bool jobOut = false;           // a job that answers the bot's situation is out
    bool asked = false;            // a plan is asked for
    bool askedNew = false;         // and was not at the last sleep
    std::uint32_t spacingMs = 0;   // between two jobs
    std::uint32_t keepMs = 0;      // a job out longer is lost
    std::uint32_t fallbackMs = 0;  // a fallback status asks this often; 0: the bot is in none
};

// The ms to the look that sends the next job or finds the last one lost, NO_TIME for none. An ask whose spacing is
// over already gets one look: the check that asked had passed the planner's step
constexpr std::uint32_t PlanDueMs(PlanWait const& wait, std::uint32_t nowMs)
{
    auto const left = [&wait, nowMs](std::uint32_t ms)
    { return Sooner(NO_TIME, WaitLeftMs(wait.lastJobMs, ms, nowMs)); };
    if (wait.jobOut)
        return left(wait.keepMs + 1);
    if (wait.asked)
        return wait.lastJobMs && nowMs - wait.lastJobMs < wait.spacingMs ? left(wait.spacingMs)
                                                                         : (wait.askedNew ? 1 : NO_TIME);
    return wait.lastJobMs && wait.fallbackMs ? left(wait.fallbackMs) : NO_TIME;
}
}  // namespace BotEvents

#endif
