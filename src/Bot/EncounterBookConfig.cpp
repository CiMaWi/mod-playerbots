/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EncounterBookConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using EncounterBookRow = ConfigRow<EncounterBookConfig>;

constexpr std::array<EncounterBookRow, 1> EncounterBookRows = {{
    {"Knowledge", &EncounterBookConfig::Knowledge, 0, 0, ConfigKind::Role},
}};

}  // namespace

ConfigFamily<EncounterBookConfig> const EncounterBookFamily{"Playerbots.Encounter", EncounterBookRows};

EncounterBookConfig& EncounterBookConfigStorage()
{
    static EncounterBookConfig values;
    return values;
}
