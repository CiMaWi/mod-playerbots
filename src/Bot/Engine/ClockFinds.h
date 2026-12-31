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
struct Look
{
    BotEvents::Cause cause = BotEvents::Cause::Fallback;
    std::uint32_t wokenBy = 0;  // the events noted since the last look (BotEvents bits)
    bool orderDue = false;      // the quest order's wait ended at its due time: a known time
    bool paced = false;         // the sleep before this look was BotTravel::PaceMs, not the clock's own
};

struct Done
{
    bool command = false;
    bool reply = false;
    bool planned = false;
    std::string packet;  // the handler's name of a packet handled; empty for none
    std::string action;  // the first executed action that is no no-op; empty for none
};

// An action that runs at every look without doing anything is no find: its reason, or nullptr for any other action
inline char const* NoOpReason(std::string_view action)
{
    // Its Execute says true without acting when a player is near or leads the group; otherwise it is the random-bot
    // manager's housekeeping, not something the bot found
    if (action == "random bot update")
        return "says true without acting; the manager's housekeeping";
    return nullptr;
}

// Whether a look is the clock's: a regular or a standing look that no event and no known time asked for
constexpr bool ByClock(Look const& look)
{
    return (look.cause == BotEvents::Cause::Fallback || look.cause == BotEvents::Cause::Step) && !look.wokenBy &&
           !look.orderDue;
}

// What the look found, in the order a find is named by: command, reply, packet, plan, action; empty for nothing
inline std::string What(Done const& done)
{
    if (done.command)
        return "command";
    if (done.reply)
        return "reply";
    if (!done.packet.empty())
        return "packet " + done.packet;
    if (done.planned)
        return "plan";
    return done.action;
}

// `Clock find: <cause>, <status>, <what>`, the cause `pace` for a look the travel pace timed; empty when there is no
// find of the clock
inline std::string FindName(Look const& look, char const* status, Done const& done)
{
    if (!ByClock(look))
        return {};
    std::string const what = What(done);
    if (what.empty())
        return {};
    std::string name = "Clock find: ";
    name += look.paced ? "pace" : BotEvents::CauseName(look.cause);
    name += ", ";
    name += status;
    name += ", ";
    name += what;
    return name;
}

// `Chance trigger: <name>, <status>`: a chance trigger whose roll fired
inline std::string ChanceName(std::string const& trigger, char const* status)
{
    return "Chance trigger: " + trigger + ", " + status;
}
}  // namespace ClockFinds

#endif
