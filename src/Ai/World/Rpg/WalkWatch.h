/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKWATCH_H
#define _PLAYERBOT_WALKWATCH_H

#include <cstdint>
#include <limits>
#include <vector>

#include "BlockedWayTypes.h"
#include "WalkRules.h"

class ObjectGuid;
class Player;
class PlayerbotAI;
struct HeldTrip;
struct Position;

// A walk's record (WalkRules.h) read from the engine: whoever starts a walk keeps a Watch and looks at it once a tick,
// before the tick's order. An order given since the last look is taken in then: the yards left are its way, less what
// the bot has run of it, and the rest from that way's end to the goal
namespace WalkWatch
{
constexpr float UNKNOWN_YARDS = std::numeric_limits<float>::max();

// The yards from the end of an order's way to the walk's goal, read once per order
using RestYards = float (*)(PlayerbotAI*, Player const&, BotMotionRules::Place const& end,
                            BotMotionRules::Place const& goal);

struct Walk
{
    WalkRules::Kind kind = WalkRules::Kind::Walk;
    WalkRules::Goal goal;
    WalkRules::Who who = WalkRules::Who::Walk;  // has the bot now
    RestYards rest = nullptr;                   // nullptr: `beyond`
    float beyond = 0.0f;                        // the rest as the order's judge found it
    // Its owner does not look while somebody else has the bot: a long gap, or orders in between, were theirs
    bool gaps = false;
};

struct Watch
{
    WalkRules::WalkRecord record;
    bool begun = false;
    WalkRules::Who who = WalkRules::Who::Walk;  // at the last look
    std::uint32_t lookMs = 0;
    std::uint32_t seenLaunch = 0;     // the door's count at the last look
    std::uint32_t staleLaunch = 0;    // the last order before this walk
    std::uint32_t droppedLaunch = 0;  // the last order as the walk before was dropped (Drop)
    std::uint32_t launch = 0;         // the walk's last order, 0: none yet
    BotMotionRules::Place orderedAt;
    float ordered = 0.0f;        // yards from there to its place
    float rest = 0.0f;           // yards from its way's end to the goal
    float left = UNKNOWN_YARDS;  // yards of the way left; unknown: no order was measured yet
    BotMotionRules::Place at;    // of the bot at the last look
    std::uint32_t stepMs = 0;    // the steering layer's last step then
    bool measured = false;       // the order's first reading was taken
    bool pushed = false;         // somebody else moved the bot before that order
    bool others = false;         // somebody else has moved it since
    bool interrupted = false;    // somebody else had the bot since that order, moved or held
    bool apart = false;          // the last look came after such a gap (Walk::gaps)
    bool firstReading = false;   // the last look was the order's first reading
    bool raised = false;         // ... and showed a push
};

WalkRules::Goal GoalAt(ObjectGuid guid, Position const& place);

// Who has a bot whose walk belongs to no trip
WalkRules::Who WhoHas(PlayerbotAI* botAI, std::uint32_t nowMs);
// ... and to the held trip: its owner as TravelProgress::State saw it last
WalkRules::Who WhoOnTrip(PlayerbotAI* botAI, HeldTrip const& trip);

// A result other than UnderWay stays until another goal, or until whoever acts on it drops the watch
WalkRules::Result Look(Watch& watch, PlayerbotAI* botAI, Walk const& walk);
// The held trip's walk: its goal is the waypoint ahead
WalkRules::Result LookAtTrip(PlayerbotAI* botAI, HeldTrip& trip);

// The walk's starter gave it an order, just now: the layer writes into this record that no way leads round
// (TakeBlocked)
void Ordered(Watch& watch, PlayerbotAI* botAI);
// Whether the layer found no way round for an order of this walk: true once, with the creatures and where they stood in
// `shut`. The record is `Blocked` then, until whoever acts on it drops the watch
bool TakeBlocked(Watch& watch, PlayerbotAI* botAI, std::vector<BlockedWay::Spot>* shut = nullptr);

// The record's own give-up of a walk, as a world-log row: `trip walk_given_up`, reason `<starter>:stalled`
// or `<starter>:no_way`
void GaveUpRow(Watch const& watch, Player* bot, char const* starter, std::uint32_t ref);

// The walk is over or given up: the next look begins a new one, to which no order given until now belongs
void Drop(Watch& watch);
}  // namespace WalkWatch

#endif
