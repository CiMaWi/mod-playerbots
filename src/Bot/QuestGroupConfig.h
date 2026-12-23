/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPCONFIG_H
#define _PLAYERBOT_QUESTGROUPCONFIG_H

#include "CompanyRules.h"
#include "QuestGroupRules.h"

// Quest groups' margins and clocks (Playerbots.QuestGroup.*, rules QuestGroupRules.h), read at config load. The members
// are named after their keys without the prefix; the Tuning members' defaults and meanings are the rules'.

struct QuestGroupConfig : Planner::QuestGroupRules::Tuning
{
    // Free bots form and join questing groups by themselves; off, only a bot under the test constraint qgroups does
    bool FreeForming = true;
    // Groups and guilds WS18d (WS.58): the sight trigger's reach, yards from the asking bot within which the friendly
    // players it sees are asked about (its look reaches no farther than the sight distance)
    uint32_t AskYards = 100;
    // Groups and guilds WS19f (WS.74): a lone bot working a field order looks for players to ask at most this often,
    // seconds (QuestGroupRules::SightDue), between its planner's moments
    uint32_t SightSeconds = 30;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (QuestGroupConfig.cpp)
extern ConfigFamily<QuestGroupConfig> const QuestGroupFamily;

// The one instance (QuestGroupConfig.cpp), filled by the config walk; readers call this. It is no member of
// PlayerbotAIConfig, whose header most of the module includes
QuestGroupConfig& QuestGroupConfigStorage();

// Groups-2 GR16 (GR.9): a company member's clocks (Playerbots.Company.*: GraceSeconds, HoldSeconds, and groups-3 GC6's
// RaiseSeconds; defaults and
// bounds CompanyRules::Clocks, Bounded), read at config load; a scenario overlay sets them to seconds. GR17 (GR.10):
// KnowScore, the score from which a bot knows a person (CompanyRules::Knowing). A member of its own, not a second base:
// MSVC fails on a config row's member pointer through a second base
struct CompanyConfig : CompanyRules::Clocks
{
    uint32_t knowScore = CompanyRules::Knowing{}.knowScore;

    CompanyRules::Knowing KnowingOf() const { return {knowScore}; }
};

extern ConfigFamily<CompanyConfig> const CompanyFamily;

CompanyConfig& CompanyConfigStorage();

#endif
