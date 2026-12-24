/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildsConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using GuildsRow = ConfigRow<GuildsConfig>;

constexpr std::array<GuildsRow, 5> GuildsRows = {{
    {"Enable", &GuildsConfig::Enable, 0, 0},
    {"BotsPerGuild", &GuildsConfig::BotsPerGuild, 1, 1000},
    {"ReservedPercent", &GuildsConfig::ReservedPercent, 0, 100},
    {"CharterSeconds", &GuildsConfig::CharterSeconds, 1, 31536000},
    {"EventGapSeconds", &GuildsConfig::EventGapSeconds, 1, 31536000},
}};

}  // namespace

ConfigFamily<GuildsConfig> const GuildsFamily{"Playerbots.Guilds.", GuildsRows};

GuildsConfig& GuildsConfigStorage()
{
    static GuildsConfig values;
    return values;
}
