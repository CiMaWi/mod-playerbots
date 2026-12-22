/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONRUNCONFIG_H
#define _PLAYERBOT_DUNGEONRUNCONFIG_H

#include "Define.h"

// A dungeon run across a server stop (Playerbots.Dungeon.*, DungeonRunMgr.cpp, rules DungeonRunRules.h), read at
// config load. The members are named after their keys without the prefix; the defaults are tentative (dungeons
// WD.17) and read from the nights.

struct DungeonRunConfig
{
    // 1..3600 (dungeons WD9c): after a start, a saved run waits so long for its members and checks; a settled run
    // resumes once every check holds, else it ends with its first failing reason at this bound
    uint32 RestoreWaitSeconds = 300;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (DungeonRunConfig.cpp)
extern ConfigFamily<DungeonRunConfig> const DungeonRunFamily;

// The one instance (DungeonRunConfig.cpp), filled by the config walk; readers call this. It is no member of
// PlayerbotAIConfig, whose header most of the module includes
DungeonRunConfig& DungeonRunConfigStorage();

#endif
