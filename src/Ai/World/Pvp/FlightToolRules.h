/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLIGHTTOOLRULES_H
#define _PLAYERBOT_FLIGHTTOOLRULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// What carries a bot away from enemy players (world PvP): its own instant spells that hide it, speed it up or free its
// feet. The flight presses the first that fits before its step (FleeAttackersAction), and a bot with one ready
// leaves a fight it is losing earlier (Enthusiasm.h, FightCourse). The bot's own spells say what is ready
// (FlightTools). Player-free for the selftest (tests/flight-tool-rules-selftest.cpp)
namespace FlightToolRules
{
enum class Way : std::uint8_t
{
    Hide,   // nobody sees it any more
    Run,    // faster for a while
    Shape,  // a faster form, which also shakes off what holds the feet
    Leap,   // away in one step, the way the bot looks
    Free    // takes off what slows or roots it
};

struct Tool
{
    std::uint8_t playerClass;  // the engine's class id
    char const* spell;
    Way way;
    float withinYards;  // pressed with a pursuer this near; farther off it is kept
};

// In the order of use within a class
constexpr std::array TOOLS{
    Tool{2, "hand of freedom", Way::Free, 25.0f}, Tool{4, "vanish", Way::Hide, 40.0f},
    Tool{4, "sprint", Way::Run, 25.0f},           Tool{7, "ghost wolf", Way::Shape, 60.0f},
    Tool{8, "blink", Way::Leap, 25.0f},           Tool{11, "dash", Way::Run, 25.0f},
    Tool{11, "travel form", Way::Shape, 60.0f},
};

// The world log's word of a way (literals: the log keeps the pointer)
constexpr char const* Word(Way way)
{
    switch (way)
    {
        case Way::Hide:
            return "hide";
        case Way::Run:
            return "run";
        case Way::Shape:
            return "shape";
        case Way::Leap:
            return "leap";
        case Way::Free:
            return "free";
    }
    return "none";
}

constexpr int NONE = -1;

// What the bot is and does as it runs. `yards`: to the nearest pursuer
struct Runner
{
    std::uint8_t playerClass;
    float yards;
    bool moves;     // it is on the run, the pursuer behind it
    bool slowed;    // slowed or rooted
    bool faster;    // a sprint, a dash or a faster form is on already
    bool cat;       // in cat form
    bool underSky;  // outdoors
};

// Above this run rate a bot is sped up; below it a dash that a slow eats up counts for nothing
constexpr float SPED_UP_RATE = 1.25f;

// Whether a sprint, a dash or a faster form is on. `carried`: by travel form, ghost wolf or a mount; `gain`: the
// largest speed aura on the bot that is not passive (a talent's rate, as Feral Swiftness in cat form, is no reason to
// keep Dash)
constexpr bool SpedUp(bool carried, float runRate, int gain) { return carried || (gain > 0 && runRate > SPED_UP_RATE); }

// Whether the tool can carry off such a bot at all, now or in a moment (yards, `moves` and `slowed` change as it runs).
// The leave check asks this, the press asks Fits
constexpr bool Serves(Tool const& tool, Runner const& runner)
{
    if (tool.playerClass != runner.playerClass)
        return false;
    if (runner.faster && (tool.way == Way::Run || tool.way == Way::Shape))
        return false;
    if (tool.way == Way::Shape)
        return runner.underSky;
    // Dash is a cat's
    return !(tool.way == Way::Run && runner.playerClass == 11) || runner.cat;
}

constexpr bool Fits(Tool const& tool, Runner const& runner)
{
    if (!Serves(tool, runner) || runner.yards > tool.withinYards)
        return false;
    switch (tool.way)
    {
        case Way::Hide:
        case Way::Run:
        case Way::Shape:
            return true;
        case Way::Leap:
            return runner.moves;
        case Way::Free:
            return runner.slowed;
    }
    return false;
}

// The first tool from `from` on that fits, NONE for none
constexpr int Next(Runner const& runner, std::size_t from)
{
    for (std::size_t i = from; i < TOOLS.size(); ++i)
        if (Fits(TOOLS[i], runner))
            return static_cast<int>(i);
    return NONE;
}
}  // namespace FlightToolRules

#endif
