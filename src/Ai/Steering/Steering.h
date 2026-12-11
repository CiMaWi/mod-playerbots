/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STEERING_H
#define PLAYERBOTS_STEERING_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "SteeringRanks.h"
#include "SteeringRules.h"

class ChatHandler;
class Player;
class PlayerbotAI;

// The steering layer's game side (awareness-2 AS5b; INTERFACE.md §3, §5, §7, §10, §13). Sources add ranked entries
// with a lapse on the bot's map thread; while any source has entries, the layer steps on its own clock from the early
// block of PlayerbotAI::UpdateAI (BotWork::Steer): its own near picture, the rule (SteeringRules::Decide), then a bare
// straight order when the decision changes or the order under way is nearly used up. It never takes the update.
// Death, a teleport and a change of map empty the list. A bot that never steers has no store.
namespace Steering
{
constexpr std::uint32_t STEP_MS = static_cast<std::uint32_t>(SteeringRules::STEP_SECONDS * 1000.0f);
constexpr float NEAR_YARDS = 50.0f;  // the near picture's radius (§3)

// One bot's layer: the list, the rule's memory, the clock, the order under way, the last step's output and the test
// source's entries. Created at the first Set; everything in it is fixed size
struct Store
{
    SteeringRules::List list;
    SteeringRules::Memory memory;
    std::array<SteeringRules::Unit, SteeringRules::UNITS_MAX> units{};
    std::size_t unitCount = 0;
    SteeringRules::Output last;  // the last step's decision and report; Read returns its report
    bool stepped = false;
    std::uint32_t nextStepMs = 0;
    bool due = true;  // a source changed its entries: a step at the next update
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    // The order under way: the layer's own spline, known by its end
    bool ordered = false;
    std::uint8_t orderedCandidate = SteeringRules::NO_DIRECTION;
    float orderX = 0.0f;
    float orderY = 0.0f;
    float orderZ = 0.0f;
    bool stopped = false;  // the decision to stand stopped the bot once
    // The bot's counters (§13)
    std::uint32_t steps = 0;
    std::uint32_t orders = 0;
    std::uint32_t stops = 0;
    std::uint32_t groundTests = 0;
    std::uint32_t refusedLaunches = 0;
    float walkedYards = 0.0f;  // the test print's reading: the way walked between steps, and the time spent moving
    std::uint32_t movingMs = 0;
    float lastX = 0.0f;
    float lastY = 0.0f;
    std::uint32_t lastStepMs = 0;
    // The test source (`aw steer`): its entries, renewed at every step until cleared, or given one lifetime
    std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> testEntries{};
    std::size_t testCount = 0;
    bool testRenew = false;
};

// Replaces the source's entries; each ends lapseMs from now (capped at LAPSE_CAP_MS); the next step comes at the next
// update. On the bot's map thread
void Set(PlayerbotAI* botAI, Source source, SteeringRules::Entry const* entries, std::size_t count,
         std::uint32_t lapseMs);
// Removes the source's entries
void Clear(PlayerbotAI* botAI, Source source);
// The report of the last step; nullptr for a bot that never steered
SteeringRules::Report const* Read(PlayerbotAI const* botAI);
// Whether any source has entries
bool Active(PlayerbotAI const* botAI);

// The step, from the early block while BotWork::Steer is set; it never takes the update
void Update(PlayerbotAI* botAI, Player* bot);
// A teleport empties the list (PlayerbotAI::HandleTeleportAck: the world thread's loop, never while maps update)
void Teleported(PlayerbotAI* botAI);

// `playerbots aw steer <bot> [print [<tag>] | clear | set [once <ms>] <item> ..]` (tests, constraint steer): the test
// source's entries; a print (also with no verb) of the list, the report and the counters
bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
}  // namespace Steering

#endif
