/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENAJOINS_H
#define _PLAYERBOT_ARENAJOINS_H

#include <map>
#include <string>

#include "Define.h"

class Player;

// The module's one way into an arena queue (the bot captains, the matchmaker, the test player): the core's
// JoinArenaQueue, from anywhere (no battlemaster needed), with every refusal counted by its reason. World thread
class ArenaJoins
{
public:
    static ArenaJoins& Instance()
    {
        static ArenaJoins instance;
        return instance;
    }

    // Whether the player, with the group it leads, may ask now: no move or match holds the team, and nobody is taken
    // out of an instance
    static bool MayAsk(Player* player, bool asGroup);
    // Queues the group the player leads, or the player alone (a skirmish). Empty on success, else the reason
    std::string Join(Player* player, uint8 arenaType, bool rated, bool asGroup = true);

    uint64 Joined() const { return _joined; }
    uint64 Refused() const { return _refusedTotal; }
    // "<n> joined, <n> refused (<reason> <n>, ...)" since the start
    std::string StatusText() const;

private:
    ArenaJoins() = default;

    uint64 _joined = 0;
    uint64 _refusedTotal = 0;
    std::map<std::string, uint64> _refused;
};

#endif
