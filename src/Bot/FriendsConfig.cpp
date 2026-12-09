/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FriendsConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using FriendsRow = ConfigRow<FriendsConfig>;

constexpr std::array<FriendsRow, 7> FriendsRows = {{
    {"FlushSeconds", &FriendsConfig::FlushSeconds, 5, 3600},
    {"PointsPerGroupMinute", &FriendsConfig::PointsPerGroupMinute, 0, 10000},
    {"PointsPerGoal", &FriendsConfig::PointsPerGoal, 0, 10000},
    {"MaxScore", &FriendsConfig::MaxScore, 1, 2000000000},
    {"FriendScore", &FriendsConfig::FriendScore, 1, 2000000000},
    {"MaxFriends", &FriendsConfig::MaxFriends, 1, 1000},
    // A scenario overlay sets it to seconds (the plan's §3.7)
    {"FadeSeconds", &FriendsConfig::FadeSeconds, 10, 315360000, ConfigKind::TuningListed},
}};

}  // namespace

ConfigFamily<FriendsConfig> const FriendsFamily{"Playerbots.Friends.", FriendsRows};

FriendsConfig& FriendsConfigStorage()
{
    static FriendsConfig values;
    return values;
}
