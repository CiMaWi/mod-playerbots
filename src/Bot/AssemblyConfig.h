/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ASSEMBLYCONFIG_H
#define _PLAYERBOT_ASSEMBLYCONFIG_H

#include "Define.h"

// Assembly's clocks (Playerbots.Assembly.*, AssemblyMgr.cpp, rules AssemblyRules.h; PlayerbotAIConfig::Assembly),
// read at config load. The members are named after their keys without the prefix. The defaults are picked sensibly
// and read from the nights; a scenario overlay sets them to seconds (the plan's section 3.7).

struct AssemblyConfig
{
    // 1..3600: how long a step waits for answers before its open slots go to the next step
    uint32 FriendsSeconds = 20;
    uint32 GuildSeconds = 20;
    uint32 EarshotSeconds = 15;
    uint32 ZoneSeconds = 20;
    // 1..7200: the city step's, the asker's walk to its capital included (WS12e)
    uint32 CitySeconds = 600;
    // 1..604800: a request's deadline when `assembly want` names none
    uint32 DeadlineSeconds = 3600;
    // 1..604800: a request that ended failed or at its deadline is not asked again (asker, kind, target) for so long
    uint32 MemorySeconds = 1800;
    // 60..604800 (dungeons WD5c): a dungeon purpose handed over at Ready gets this deadline from then on, the bound of
    // its trip and run; the run's end ends it before
    uint32 DungeonRunSeconds = 14400;
    // 1..3600 (dungeons WD5c): the run's end ends the purpose once no bot member stands in a dungeon, at the latest
    // this long after the run ended (a walk out takes up to about 9 minutes)
    uint32 DungeonLeaveSeconds = 900;
    // 1..3600 (groups-3 GC13): the person of a dungeon's party is out of the dungeon this long: its bots ask whether to
    // leave
    uint32 DungeonAskLeaveSeconds = 300;
    // 1..3600 (groups-3 GC16): a dungeon party's wait for its person is said after this long
    uint32 DungeonSaySeconds = 20;
    // 1..3600 (groups-3 GC16): a person low on health or mana that stands beside the tank this long counts as ready
    uint32 DungeonReadySeconds = 20;
    // 1..3600 (groups-3 GC17): a bot of a person's dungeon party is not back this long after a wipe: the others ask the
    // person whether to leave
    uint32 DungeonRecoverSeconds = 600;
    // 10..3600 (dungeons-2 WE5): a set-out dungeon party whose members are not all inside this long after its set-out
    // ends failed, never_in (the nights' longest entry after a set-out: about 30 minutes)
    uint32 DungeonEntrySeconds = 1800;
    // 1..3600 (dungeons WD5f): a dungeon party at Ready waits at its provisions place until every member is
    // provisioned, at most this long; a party without a provisions place sets out at once
    uint32 DungeonProvisionsWaitSeconds = 120;
    // 0..2000 (dungeons WD27, WD.33): in that wait each member takes the dungeon's quests whose giver stands within so
    // many yards of the meeting place; a giver farther away is not walked to
    uint32 DungeonQuestBoundYards = 250;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (AssemblyConfig.cpp)
extern ConfigFamily<AssemblyConfig> const AssemblyFamily;

// The one instance (AssemblyConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.Assembly.
AssemblyConfig& AssemblyConfigStorage();

#endif
