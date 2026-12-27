/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AssemblyConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using AssemblyRow = ConfigRow<AssemblyConfig>;

// Every key is listed in conf.dist: a scenario overlay sets them to seconds (the plan's section 3.7)
constexpr std::array<AssemblyRow, 16> AssemblyRows = {{
    {"FriendsSeconds", &AssemblyConfig::FriendsSeconds, 1, 3600, ConfigKind::TuningListed},
    {"GuildSeconds", &AssemblyConfig::GuildSeconds, 1, 3600, ConfigKind::TuningListed},
    {"EarshotSeconds", &AssemblyConfig::EarshotSeconds, 1, 3600, ConfigKind::TuningListed},
    {"ZoneSeconds", &AssemblyConfig::ZoneSeconds, 1, 3600, ConfigKind::TuningListed},
    {"CitySeconds", &AssemblyConfig::CitySeconds, 1, 7200, ConfigKind::TuningListed},
    {"DeadlineSeconds", &AssemblyConfig::DeadlineSeconds, 1, 604800, ConfigKind::TuningListed},
    {"MemorySeconds", &AssemblyConfig::MemorySeconds, 1, 604800, ConfigKind::TuningListed},
    {"DungeonRunSeconds", &AssemblyConfig::DungeonRunSeconds, 60, 604800, ConfigKind::TuningListed},
    {"DungeonLeaveSeconds", &AssemblyConfig::DungeonLeaveSeconds, 1, 3600, ConfigKind::TuningListed},
    {"DungeonAskLeaveSeconds", &AssemblyConfig::DungeonAskLeaveSeconds, 1, 3600, ConfigKind::TuningListed},
    {"DungeonSaySeconds", &AssemblyConfig::DungeonSaySeconds, 1, 3600, ConfigKind::TuningListed},
    {"DungeonReadySeconds", &AssemblyConfig::DungeonReadySeconds, 1, 3600, ConfigKind::TuningListed},
    {"DungeonRecoverSeconds", &AssemblyConfig::DungeonRecoverSeconds, 1, 3600, ConfigKind::TuningListed},
    {"DungeonEntrySeconds", &AssemblyConfig::DungeonEntrySeconds, 10, 3600, ConfigKind::TuningListed},
    {"DungeonProvisionsWaitSeconds", &AssemblyConfig::DungeonProvisionsWaitSeconds, 1, 3600, ConfigKind::TuningListed},
    {"DungeonQuestBoundYards", &AssemblyConfig::DungeonQuestBoundYards, 0, 2000, ConfigKind::TuningListed},
}};

}  // namespace

ConfigFamily<AssemblyConfig> const AssemblyFamily{"Playerbots.Assembly.", AssemblyRows};

AssemblyConfig& AssemblyConfigStorage()
{
    static AssemblyConfig values;
    return values;
}
