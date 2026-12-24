/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDSCONFIG_H
#define _PLAYERBOT_GUILDSCONFIG_H

#include "Define.h"
#include "GuildRules.h"

// The bots' guild life (Playerbots.Guilds.*, GuildBook.cpp, rules GuildRules.h), read at config load. The members are
// named after their keys without the prefix. The other first values are constants in GuildRules.h.

struct GuildsConfig
{
    // The book judges its guilds and other threads see its view. Off: after the load the entries stay as they are
    bool Enable = true;
    // 1..1000: a faction has one guild's place per so many of its bots
    uint32 BotsPerGuild = GuildRules::DEFAULT_BOTS_PER_GUILD;
    // 0..100: the percentage of bots that stay out of every bot guild
    uint32 ReservedPercent = GuildRules::DEFAULT_RESERVED_PERCENT;
    // 1..31536000 seconds of running time: a charter that is not full by then is given up. A test sets it short
    uint32 CharterSeconds = GuildRules::CHARTER_LIFE;
    // 1..31536000 seconds of running time from the end of a raiding guild's meeting to the start of its next; another
    // guild waits three times as long. A test sets it short
    uint32 EventGapSeconds = GuildRules::DEFAULT_MEETING_GAP;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (GuildsConfig.cpp)
extern ConfigFamily<GuildsConfig> const GuildsFamily;

// The one instance (GuildsConfig.cpp), filled by the config walk; readers call this. It is no member of
// PlayerbotAIConfig, whose header most of the module includes
GuildsConfig& GuildsConfigStorage();

#endif
