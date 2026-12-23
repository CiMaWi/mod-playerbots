/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTUSECREDITS_H
#define _PLAYERBOT_QUESTUSECREDITS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

// Questing-coverage: which kill credits a script gives when a spell hits its creature or object. The gather copies a
// smart script into ScriptLines, and CreditsAfter follows it from the line the hit runs to every credit: the line's
// links, the action lists it calls, the timers it starts and the phase it sets. No game header:
// tests/quest-use-credits-selftest.cpp checks it
namespace Planner
{
// A creature or gameobject whose script gives the credit entry's kill credit when the spell hits it
struct HitCredit
{
    std::uint32_t spellId{0};
    std::uint32_t entry{0};
    bool isObject{false};
    bool dead{false};  // the creature lies dead where it spawns
    std::uint32_t credited{0};
};

namespace UseScript
{
enum class On : std::uint8_t
{
    Hit,    // a spell's hit
    Timer,  // a timed event the script starts
    Tick,   // an update event, in or out of a fight: it runs in its phases
    Other
};

enum class Does : std::uint8_t
{
    Credit,  // args: the credited entries
    Lists,   // args: the action lists, one of them or all
    Timer,   // args: the timed event's id
    Phase,   // args: the event phase
    Other
};

struct Line
{
    std::uint32_t id{0};
    std::uint32_t link{0};  // the line this one runs too; 0: none
    On on{On::Other};
    std::uint32_t onArg{0};   // Hit: the spell, Timer: the timed event's id
    std::uint32_t phases{0};  // the phases the line runs in, one bit each; 0: every phase
    Does does{Does::Other};
    std::vector<std::uint32_t> args;
};

namespace Detail
{
template <typename ListOf>
void Follow(std::vector<Line> const& script, std::size_t at, ListOf& listOf, std::vector<bool>& seen,
            std::vector<std::uint32_t>& credits)
{
    if (seen[at])
        return;
    seen[at] = true;
    Line const& line = script[at];
    std::uint32_t const arg = line.args.empty() ? 0 : line.args.front();
    if (line.does == Does::Credit)
        credits.insert(credits.end(), line.args.begin(), line.args.end());
    // A list runs all its lines, and its actions work on the script that called it: a timer or a phase a list sets is
    // that script's, which no quest credit needs yet
    if (line.does == Does::Lists)
        for (std::uint32_t const id : line.args)
            for (Line const& step : listOf(id))
                if (step.does == Does::Credit)
                    credits.insert(credits.end(), step.args.begin(), step.args.end());
    for (std::size_t i = 0; i < script.size(); ++i)
    {
        Line const& next = script[i];
        bool const linked = line.link && next.id == line.link;
        bool const timed = line.does == Does::Timer && next.on == On::Timer && next.onArg == arg;
        bool const phased = line.does == Does::Phase && next.on == On::Tick && arg >= 1 && arg <= 32 &&
                            (next.phases & (1u << (arg - 1))) != 0;
        if (linked || timed || phased)
            Follow(script, i, listOf, seen, credits);
    }
}
}  // namespace Detail

// The entries credited after the script's line `at` runs, ascending. `listOf(id)`: the lines of an action list
template <typename ListOf>
std::vector<std::uint32_t> CreditsAfter(std::vector<Line> const& script, std::size_t at, ListOf listOf)
{
    std::vector<std::uint32_t> credits;
    std::vector<bool> seen(script.size(), false);
    if (at < script.size())
        Detail::Follow(script, at, listOf, seen, credits);
    std::sort(credits.begin(), credits.end());
    credits.erase(std::unique(credits.begin(), credits.end()), credits.end());
    return credits;
}
}  // namespace UseScript
}  // namespace Planner

#endif
