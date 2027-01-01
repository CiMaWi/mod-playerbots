/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CLOCKFINDS_H
#define _PLAYERBOT_CLOCKFINDS_H

#include <cstdint>
#include <string>
#include <string_view>

#include "BotEvents.h"
#include "KnownTimes.h"

// Logic cost LI27a: what only the clock finds. A look has a find when it ran an action that did something, handled a
// packet, a chat command or a due reply, or took a new plan (moves, casts and a changed state alone are not enough). A
// find of the clock is one made by a regular or standing look that no event and no known time asked for. LI27k: so is
// one at a look that only a small habit's time brought, when it is not that habit's work: the habits look every few
// seconds, and would hide a wake that is missing. Pure rules, no bots and no server (tests/bot-events-selftest.cpp);
// the rows are written in PlayerbotAI.cpp.
namespace ClockFinds
{
struct Look
{
    BotEvents::Cause cause = BotEvents::Cause::Fallback;
    std::uint32_t wokenBy = 0;  // the events noted since the last look (BotEvents bits)
    bool orderDue = false;      // the quest order's wait ended at its due time: a known time
    bool paced = false;         // the sleep before this look was BotTravel::PaceMs, not the clock's own
    bool follows = false;       // the look before it did something, so this one comes after any clock (LI27j)
    bool net = false;           // the sleep before it was as long as a sleep gets: about 30 s (LI27k)
    BotEvents::Due habit = BotEvents::Due::Count;  // the habit whose time alone brought it (HabitWait)
    // A test's arm: `old` under the constraint `oldclock`, `blind` under `nosight`; nullptr for every other bot
    char const* arm = nullptr;
};

struct Done
{
    bool command = false;
    bool reply = false;
    bool planned = false;
    std::string packet;   // the handler's name of a packet handled; empty for none
    std::string action;   // the first executed action that is no no-op; empty for none
    std::string how{};    // what the look came to: its outcome, a quest order's with its part; empty: unsaid
    bool habits = false;  // the action is a habit's own work (IsHabit)
};

// The triggers of the small habits: what they start is their own work, whichever look takes it along
inline bool IsHabit(std::string_view trigger)
{
    return trigger == "often" || trigger == "random" || trigger == "seldom" || trigger == "loot scan";
}

// An action that runs at every look without doing anything is no find: its reason, or nullptr for any other action
inline char const* NoOpReason(std::string_view action)
{
    // Its Execute says true without acting when a player is near or leads the group; otherwise it is the random-bot
    // manager's housekeeping, not something the bot found
    if (action == "random bot update")
        return "says true without acting; the manager's housekeeping";
    // Forgets the deaths in a row and may tell of the kill in chat. Every look handles the packets it finds before it
    // decides, so whatever reads that count after the experience came reads it forgotten, whenever the look comes
    if (action == "xp gain")
        return "handled before any decision that reads the count of deaths";
    if (action == "way danger")
        return "judges the trip's way and always says true";
    return nullptr;
}

// A packet the bot has a handler for and that brings no look (LI27c): it comes in masses, or leads to nothing. Its
// reason, or nullptr for one that wakes the bot. Found by the clock, it is no find either
inline char const* LeftOutReason(std::string_view packet)
{
    if (packet == "xpgain")
        return "its action's work is handled before any decision that reads it (NoOpReason)";
    if (packet == "cast failed" || packet == "group destroyed")
        return "no strategy has an action for it";
    // An emote that names the bot wakes it all the same (PlayerbotAI::HandleBotOutgoingPacket)
    if (packet == "receive emote" || packet == "receive text emote")
        return "others' emotes: every player around gets them";
    return nullptr;
}

// Whether a look is the clock's: a regular or a standing look that no event and no known time asked for
constexpr bool ByClock(Look const& look)
{
    return (look.cause == BotEvents::Cause::Fallback || look.cause == BotEvents::Cause::Step) && !look.wokenBy &&
           !look.orderDue && !look.follows;
}

// Whether only a habit's time brought the look
constexpr bool ByHabit(Look const& look)
{
    return look.habit != BotEvents::Due::Count && !look.wokenBy &&
           (look.cause == BotEvents::Cause::Timer || look.cause == BotEvents::Cause::Step);
}

// Whether what the look finds is a find
constexpr bool Counts(Look const& look) { return ByClock(look) || ByHabit(look); }

// Whether a find goes to the world log too, on every server: no wake and no known time brought the bot to it. The looks
// of the travel pace and of the old clock come so often that their finds say nothing
constexpr bool IsLogged(Look const& look) { return ByHabit(look) || (ByClock(look) && look.net); }

// LI27j: what a check outside a fight leaves behind, for the clock's next look
struct Left
{
    bool acted = false;     // it did something: what the bot does in a row it does without a pause
    bool asked = false;     // the quest order asked for its wait, whether or not that wait could begin
    bool questing = false;  // the bot stands at its quest order
    bool dead = false;      // the release and the corpse's timer: no event tells them
    bool joining = false;   // its party meets: a mate who comes needs a buff, food or water, and no event tells it
};

// Whether the clock's next look comes after its usual delay. Else the bot waits for an event or a known time. An order
// that could not begin its wait has named no time, and it ends before it looks: a late look would end it unseen
constexpr bool ClockGoesOn(Left const& left)
{
    return left.acted || left.asked || left.questing || left.dead || left.joining;
}

// What the look found, in the order a find is named by: command, reply, packet, plan, action; empty for nothing
inline std::string What(Done const& done)
{
    if (done.command)
        return "command";
    if (done.reply)
        return "reply";
    if (!done.packet.empty() && !LeftOutReason(done.packet))
        return "packet " + done.packet;
    if (done.planned)
        return "plan";
    return done.action;
}

// What of it is a find; empty for none
inline std::string Found(Look const& look, Done const& done)
{
    if (!Counts(look))
        return {};
    std::string const what = What(done);
    return ByHabit(look) && done.habits && what == done.action ? std::string{} : what;
}

// What brought the look: `scan`, `pace` for a look the travel pace timed, `net`, else the cause's word; a
// test's arm before it
inline std::string CauseWord(Look const& look)
{
    std::string const word = ByHabit(look) ? "scan"
                             : look.paced  ? "pace"
                             : look.net    ? "net"
                                           : BotEvents::CauseName(look.cause);
    return look.arm ? std::string(look.arm) + " " + word : word;
}

// `Clock find: <cause>, <status>, <what> [<how>]`; empty when there is no find
inline std::string FindName(Look const& look, char const* status, Done const& done)
{
    std::string const found = Found(look, done);
    if (found.empty())
        return {};
    std::string const name = "Clock find: " + CauseWord(look) + ", " + status + ", " + found;
    return done.how.empty() ? name : name + " [" + done.how + "]";
}

// `Chance trigger: <name>, <status>`: a chance trigger whose roll fired
inline std::string ChanceName(std::string const& trigger, char const* status)
{
    return "Chance trigger: " + trigger + ", " + status;
}
}  // namespace ClockFinds

#endif
