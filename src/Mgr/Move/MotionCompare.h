/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MOTIONCOMPARE_H
#define _PLAYERBOT_MOTIONCOMPARE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <source_location>

class Player;
class PlayerbotAI;

// Consolidation 4 CN28c, deleted whole by CN28d: what the steering layer guesses about the bot's move against what the
// door's record says (BotMotion.h). It decides nothing; each new difference is a `Motion` row. The callers ask
// EventLog::Wanted first
namespace MotionCompare
{
enum class Guess : std::uint8_t
{
    Own,      // OwnOrderRuns: the layer's order moves the bot
    Path,     // OwnPathRuns: the path that an action ordered for the fight moves it
    Foreign,  // WatchMoves: something else moves it
    Since,    // ... and since when
    Stopped,  // WatchOwnMoves: other code stopped the layer's move or that path
    Raw,      // NoteMade: other code gave an order or a stop since the last step
    Held,     // NoteHeldPlace: an order to the asked place still has the bot
    Count
};

// What a step of the fight guessed
struct Guesses
{
    bool foreign = false;
    std::uint32_t foreignMs = 0;
    bool stopped = false;
    // What WatchOwnMoves went by: it knew a path, an order, and that the layer stopped the bot since its last step
    bool path = false;
    bool ordered = false;
    bool layerStopped = false;
};

struct Caller
{
    char const* file = nullptr;
    std::uint32_t line = 0;
    std::uint32_t atMs = 0;
};

struct Store
{
    std::array<bool, static_cast<std::size_t>(Guess::Count)> differs{};  // as last looked, so a row is its beginning
    std::uint32_t pathOrder = 0;                                         // that path's order number
    std::uint32_t launches = 0;  // orders of actions since the fight's last look, without the path's
    Caller asked;                // NoteMade's last caller, also outside a fight
    std::uint32_t stamps = 0;    // NoteMade's stamps since then, and the last one's caller
    char const* stampFile = "";
    std::uint32_t stampLine = 0;
    bool stampMoved = false;  // the bot moved when the last stamp was made
    std::array<std::uint32_t, static_cast<std::size_t>(Guess::Count)> agreed{};  // both said yes since the last sum
    std::array<std::uint32_t, 4> words{};  // looks by the record's word: move, follow, chase, jump
    std::uint32_t aboard = 0;              // looks at an order of a vehicle
    std::uint32_t looks = 0;
    std::uint32_t sumMs = 0;
    std::uint32_t movedBy = 0;  // the number or the spline that moved the bot at the last look, and since when
    std::uint32_t movedMs = 0;
    std::uint32_t endedOrder = 0;  // the recorded order whose end was last looked at
    std::uint32_t endedSpline = 0;
};

// The door recorded an order of an action; NoteMade stamps only while a fight or a named place has the layer
void Launched(PlayerbotAI* botAI);
// Steering::FightPathOrdering's end: the action moved, so the order that runs is the fight's path
void PathOrdered(PlayerbotAI* botAI);
// The fight is over, its path with it
void ForgetPath(PlayerbotAI* botAI);
// Steering::NoteMade was told of an order or a stop, in a fight or not
void Asked(PlayerbotAI* botAI, std::source_location const& caller);
// ... and stamped it as foreign
void Stamped(PlayerbotAI* botAI, std::source_location const& caller);
// At each step of the layer, before it changes anything
void AtStep(PlayerbotAI* botAI, Player& bot, bool own, bool path);
// At each step of a fight or a named place, with the guesses of that step
void AtFight(PlayerbotAI* botAI, Player& bot, Guesses const& guesses);
// MovementAction::NoteHeldPlace
void HeldPlace(PlayerbotAI* botAI, Player& bot, float x, float y, bool held);
}  // namespace MotionCompare

#endif
