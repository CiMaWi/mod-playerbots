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

// Logic cost LI27a: what only the clock finds. A look has a find when it ran an action that did something, handled a
// packet, a chat command or a due reply, or took a new plan (moves, casts and a changed state alone are not enough). A
// find of the clock is one made by a regular or standing look that no event and no known time asked for. Pure rules, no
// bots and no server (tests/bot-events-selftest.cpp); the rows are counted in PlayerbotAI.cpp.
namespace ClockFinds
{
// What else would have brought the bot's next look when the clock did (LI27j)
enum class Next : std::uint8_t
{
    Unsaid,
    Walks,  // the end of its move
    Soon,   // a known time at most SOON_MS off: the clock was only sooner
    Later,  // a known time
    Never   // nothing but an event
};
constexpr std::uint32_t SOON_MS = 2000;
constexpr std::uint32_t NO_KNOWN_TIME = 0xFFFFFFFF;

constexpr Next NextOf(bool moving, std::uint32_t knownMs)
{
    if (knownMs <= SOON_MS)
        return Next::Soon;
    return moving ? Next::Walks : knownMs == NO_KNOWN_TIME ? Next::Never : Next::Later;
}

inline char const* NextWord(Next next)
{
    constexpr char const* WORDS[] = {"", "walks", "soon", "later", "never"};
    return WORDS[static_cast<std::uint8_t>(next)];
}

struct Look
{
    BotEvents::Cause cause = BotEvents::Cause::Fallback;
    std::uint32_t wokenBy = 0;  // the events noted since the last look (BotEvents bits)
    bool orderDue = false;      // the quest order's wait ended at its due time: a known time
    bool paced = false;         // the sleep before this look was BotTravel::PaceMs, not the clock's own
    Next next = Next::Unsaid;
    bool follows = false;  // the look before it did something, so this one comes after any clock (LI27j)
    // `net`: the bot is under the constraint `netclock`, only the net's look is left of the clock; `blind`: and under
    // `nosight`, a wake switched off; nullptr: today's clock
    char const* arm = nullptr;
};

struct Done
{
    bool command = false;
    bool reply = false;
    bool planned = false;
    std::string packet;  // the handler's name of a packet handled; empty for none
    std::string action;  // the first executed action that is no no-op; empty for none
    std::string how{};   // what an action's check came to: its outcome, a quest order's with its part; empty: unsaid
};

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

// LI27j: what a check outside a fight leaves behind, for the clock's next look
struct Left
{
    bool acted = false;     // it did something: what the bot does in a row it does without a pause
    bool asked = false;     // the quest order asked for its wait, whether or not that wait could begin
    bool questing = false;  // the bot stands at its quest order
    bool bodyLies = false;  // it is dead and its spirit not released yet
};

// Whether the clock's next look comes after its usual delay. Else the bot waits for an event or a known time. An order
// that could not begin its wait has named no time, and it ends before it looks: a late look would end it unseen
constexpr bool ClockGoesOn(Left const& left) { return left.acted || left.asked || left.questing || left.bodyLies; }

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

// `Clock find: <cause>, <status>, <what> [<next> <how>]`, the cause `pace` for a look the travel pace timed and the
// arm's word for one of a bot under `netclock`; empty when there is no find of the clock
inline std::string FindName(Look const& look, char const* status, Done const& done)
{
    if (!ByClock(look))
        return {};
    std::string const what = What(done);
    if (what.empty())
        return {};
    std::string name = "Clock find: ";
    name += look.paced ? "pace" : look.arm ? look.arm : BotEvents::CauseName(look.cause);
    name += ", ";
    name += status;
    name += ", ";
    name += what;
    std::string tail = NextWord(look.next);
    if (!done.how.empty())
        tail += (tail.empty() ? "" : " ") + done.how;
    return tail.empty() ? name : name + " [" + tail + "]";
}

// `Chance trigger: <name>, <status>`: a chance trigger whose roll fired
inline std::string ChanceName(std::string const& trigger, char const* status)
{
    return "Chance trigger: " + trigger + ", " + status;
}
}  // namespace ClockFinds

#endif
