/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPCONFIG_H
#define _PLAYERBOT_QUESTGROUPCONFIG_H

#include "QuestGroupRules.h"

// Quest groups' margins and clocks (Playerbots.QuestGroup.*, rules QuestGroupRules.h), read at config load. The members
// are named after their keys without the prefix; the Tuning members' defaults and meanings are the rules'.

struct QuestGroupConfig : Planner::QuestGroupRules::Tuning
{
    // Free bots form and join questing groups by themselves; off, only a bot under the test constraint qgroups does
    bool FreeForming = true;
    // Groups and guilds WS16d-2 (WS.41): the camp trigger's help reach, yards from the target passed over within which
    // a free bot whose running order seeks it too is asked about
    uint32_t CampYards = 40;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (QuestGroupConfig.cpp)
extern ConfigFamily<QuestGroupConfig> const QuestGroupFamily;

// The one instance (QuestGroupConfig.cpp), filled by the config walk; readers call this. It is no member of
// PlayerbotAIConfig, whose header most of the module includes
QuestGroupConfig& QuestGroupConfigStorage();

#endif
