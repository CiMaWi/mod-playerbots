/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FRIENDSCONFIG_H
#define _PLAYERBOT_FRIENDSCONFIG_H

#include "Define.h"

// The friendship of random bots (Playerbots.Friends.*, FriendMgr.cpp, rules FriendRules.h; PlayerbotAIConfig::Friends),
// read at config load. The members are named after their keys without the prefix. The group time samples run at
// Playerbots.Acquaintance.GroupSampleSeconds (the acquaintance sampler's cadence). The defaults are picked sensibly
// and read from the nights; the conf.dist text above the first key describes the store.

struct FriendsConfig
{
    // 5..3600: seconds between two writes of the changed pairs (one asynchronous transaction)
    uint32 FlushSeconds = 60;
    // 0..10000: points per full minute two bots spend in the same group
    uint32 PointsPerGroupMinute = 1;
    // 0..10000: points per purpose the two finished together (`done`)
    uint32 PointsPerGoal = 15;
    // 1..2000000000: the cap of a pair's score
    uint32 MaxScore = 1000;
    // 1..2000000000: a pair at this effective score or more are friends (the cap counts them; WS.18's threshold)
    uint32 FriendScore = 60;
    // 1..1000: friends per bot at most; over it the weakest leaves
    uint32 MaxFriends = 10;
    // 10..315360000: running seconds apart in which a pair's score fades linearly to 0 (then the pair is gone)
    uint32 FadeSeconds = 1209600;
};

template <typename Struct>
struct ConfigFamily;

// The config table family (FriendsConfig.cpp)
extern ConfigFamily<FriendsConfig> const FriendsFamily;

// The one instance (FriendsConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.Friends.
FriendsConfig& FriendsConfigStorage();

#endif
