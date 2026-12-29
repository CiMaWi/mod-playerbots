/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKCOMPARE_H
#define _PLAYERBOT_WALKCOMPARE_H

#include <cstdint>
#include <limits>
#include <memory>

#include "WalkRules.h"

class ObjectGuid;
class PlayerbotAI;
struct Position;

// Temporary (consolidation-5 CN26g removes it): a walk record (WalkRules.h) kept beside each old progress clock. It
// only reads, and writes `decision walk_compare` rows where the two answers differ. Nothing runs while the world log
// is off.
namespace WalkCompare
{
enum class Site : std::uint8_t
{
    Trip,
    GoTo,
    Quest,
    Gather,
    Loot
};

struct Walk
{
    Site site = Site::Trip;
    WalkRules::Goal goal;
    std::uint32_t ref = 0;
    bool fresh = false;  // the old clock begins with this look
};

struct Twin
{
    WalkRules::WalkRecord record;
    Site site = Site::Trip;
    std::uint32_t ref = 0;
    bool begun = false;
    WalkRules::Who who = WalkRules::Who::Walk;  // at the last look
    std::uint32_t lookMs = 0;
    std::uint32_t seenLaunch = 0;   // the door's count at the last look
    std::uint32_t staleLaunch = 0;  // the last order before this walk
    std::uint32_t launch = 0;       // the walk's last order
    BotMotionRules::Place orderedAt;
    float ordered = 0.0f;                            // yards from there to its place
    float rest = 0.0f;                               // yards from its way's end to the goal
    float left = std::numeric_limits<float>::max();  // yards of the way left; max: no order was measured yet
    float way = 0.0f;                                // the same at the first look at that order
    float straight = 0.0f;                           // yards to the goal in a straight line
    bool measured = false;                           // that first look was taken
    bool pushed = false;                             // somebody else moved the bot before that order
    bool others = false;                             // somebody else has moved it since
    BotMotionRules::Place at;                        // of the bot at the last look
    BotMotionRules::Place countAt;                   // ... and when the record last counted
    float range = 0.0f;                              // the farthest from there since
    std::uint32_t heldMs = 0;                        // how long the clock has stood since
    std::uint32_t gaveMs = 0;                        // when the record gave the walk up
    bool rowed = false;
    bool grewRowed = false;
    bool wayRowed = false;
};

WalkRules::Goal GoalAt(ObjectGuid guid, Position const& place);

// One look, before the old clock's own of the same tick and before the tick's order
void Look(Twin& twin, PlayerbotAI* botAI, Walk const& walk);
// The same for a twin that is made at its first look: the status data cannot hold the type (NewRpgInfo.h)
void Look(std::shared_ptr<Twin>& twin, PlayerbotAI* botAI, Walk const& walk);

// The held trip's look: its goal is the waypoint ahead
void LookAtTrip(PlayerbotAI* botAI);

// The old clock gave the walk up: `stalled` or `no_way`
void GaveUp(Twin& twin, PlayerbotAI* botAI, char const* word);
void GaveUp(std::shared_ptr<Twin> const& twin, PlayerbotAI* botAI, char const* word);
}  // namespace WalkCompare

#endif
