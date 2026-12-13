/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPCONFIG_H
#define _PLAYERBOT_QUESTGROUPCONFIG_H

#include "QuestGroupRules.h"

// Quest groups' margins and clocks (Playerbots.QuestGroup.*, rules QuestGroupRules.h), read at config load. The members
// are named after their keys without the prefix; their defaults and meanings are the rules' Tuning's.

struct QuestGroupConfig : Planner::QuestGroupRules::Tuning
{
};

template <typename Struct>
struct ConfigFamily;

// The config table family (QuestGroupConfig.cpp)
extern ConfigFamily<QuestGroupConfig> const QuestGroupFamily;

// The one instance (QuestGroupConfig.cpp), filled by the config walk; readers call this. It is no member of
// PlayerbotAIConfig, whose header most of the module includes
QuestGroupConfig& QuestGroupConfigStorage();

#endif
