/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKCOMPARE_H
#define _PLAYERBOT_WALKCOMPARE_H

#include <cstdint>
#include <memory>

#include "WalkWatch.h"

class PlayerbotAI;

// Temporary (consolidation-5 CN26g removes it): a walk record (WalkRules.h) kept beside each old progress clock. It
// only reads, and writes `decision walk_compare` rows where the two answers differ. Nothing runs while the world log
// is off.
namespace WalkCompare
{
enum class Site : std::uint8_t
{
    Quest,
    Gather,
    Loot
};

struct Walk
{
    Site site = Site::Quest;
    WalkRules::Goal goal;
    std::uint32_t ref = 0;
    bool fresh = false;  // the old clock begins with this look
};

struct Twin
{
    WalkWatch::Watch watch;
    Site site = Site::Quest;
    std::uint32_t ref = 0;
    float way = 0.0f;               // yards of the way left at the first look at the last order
    float straight = 0.0f;          // yards to the goal in a straight line
    BotMotionRules::Place countAt;  // of the bot when the record last counted
    float range = 0.0f;             // the farthest from there since
    std::uint32_t heldMs = 0;       // how long the clock has stood since
    std::uint32_t gaveMs = 0;       // when the record gave the walk up
    bool rowed = false;
    bool grewRowed = false;
    bool wayRowed = false;
};

// One look, before the old clock's own of the same tick and before the tick's order
void Look(Twin& twin, PlayerbotAI* botAI, Walk const& walk);
// The same for a twin that is made at its first look: the status data cannot hold the type (NewRpgInfo.h)
void Look(std::shared_ptr<Twin>& twin, PlayerbotAI* botAI, Walk const& walk);

// The old clock gave the walk up: `stalled` or `no_way`
void GaveUp(Twin& twin, PlayerbotAI* botAI, char const* word);
void GaveUp(std::shared_ptr<Twin> const& twin, PlayerbotAI* botAI, char const* word);
}  // namespace WalkCompare

#endif
