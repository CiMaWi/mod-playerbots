/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DungeonRunConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using DungeonRunRow = ConfigRow<DungeonRunConfig>;

// Listed in conf.dist: a scenario overlay sets it to seconds
constexpr std::array<DungeonRunRow, 1> DungeonRunRows = {{
    {"RestoreWaitSeconds", &DungeonRunConfig::RestoreWaitSeconds, 1, 3600, ConfigKind::TuningListed},
}};

}  // namespace

ConfigFamily<DungeonRunConfig> const DungeonRunFamily{"Playerbots.Dungeon.", DungeonRunRows};

DungeonRunConfig& DungeonRunConfigStorage()
{
    static DungeonRunConfig values;
    return values;
}
