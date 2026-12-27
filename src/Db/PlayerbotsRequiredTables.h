/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOTS_REQUIRED_TABLES_H
#define _PLAYERBOTS_REQUIRED_TABLES_H

#include <array>
#include <set>
#include <string>
#include <vector>

// The tables and columns the module's stores read, each with the dated update (data/sql/playerbots/updates/) that
// makes it. A database that lacks one refuses the start. Game-free, so an offline selftest can feed it
namespace PlayerbotsRequiredTables
{
struct Requirement
{
    char const* Table;
    char const* Column;  // empty: the table itself
    char const* Update;  // the update file's name without .sql
};

inline constexpr std::array<Requirement, 47> Requirements = {{
    {"playerbots_bot_profile", "", "2026_10_23_00_playerbots_bot_profile"},
    {"playerbots_acquaintance", "", "2026_10_25_00_playerbots_acquaintance"},
    {"playerbots_ladder_roster", "", "2026_10_26_00_playerbots_ladder_roster"},
    {"playerbots_bot_profile", "percentile", "2026_10_27_00_playerbots_bot_profile_percentile"},
    {"playerbots_bot_traits", "", "2026_11_09_00_playerbots_bot_traits"},
    {"playerbots_quest_stats", "", "2026_11_09_01_playerbots_quest_stats"},
    {"playerbots_bot_record", "", "2026_11_14_00_playerbots_bot_record"},
    {"playerbots_bot_professions", "", "2026_11_18_07_playerbots_bot_professions"},
    {"playerbots_quest_poi_z", "", "2026_11_19_00_playerbots_quest_poi_z"},
    {"playerbots_bot_quest_fail", "", "2026_11_20_05_playerbots_bot_quest_fail"},
    {"playerbots_bot_background", "", "2026_11_20_06_playerbots_bot_past"},
    {"playerbots_bot_colour", "", "2026_11_20_06_playerbots_bot_past"},
    {"playerbots_auction_history", "", "2026_11_25_34_playerbots_auction_history"},
    {"playerbots_quest_impossible", "", "2026_11_26_00_playerbots_quest_impossible"},
    {"playerbots_auction_record", "", "2026_11_26_01_playerbots_auction_record"},
    {"playerbots_known_danger", "", "2026_11_27_10_playerbots_known_danger"},
    {"playerbots_known_danger_build", "", "2026_11_27_10_playerbots_known_danger"},
    {"playerbots_quest_node_target", "", "2026_11_30_44_playerbots_quest_node"},
    {"playerbots_quest_node_build", "", "2026_11_30_44_playerbots_quest_node"},
    {"playerbots_travelnode", "kind", "2026_11_30_58_playerbots_travel_kind"},
    {"playerbots_travelnode_round", "", "2026_11_30_58_playerbots_travel_kind"},
    {"playerbots_group_purpose", "", "2026_12_08_31_playerbots_group_purpose"},
    {"playerbots_group_purpose", "origin", "2026_12_15_01_playerbots_group_purpose_origin"},
    {"playerbots_group_purpose", "word", "2026_12_24_08_playerbots_group_purpose_word"},
    {"playerbots_friendship", "", "2026_12_08_32_playerbots_friendship"},
    {"playerbots_dungeon_catalogue", "", "2026_12_13_00_playerbots_dungeon_catalogue"},
    {"playerbots_bot_dungeon", "", "2026_12_13_01_playerbots_bot_dungeon"},
    {"playerbots_unreached_spawn", "", "2026_12_14_00_playerbots_unreached_spawn"},
    {"playerbots_dungeon_run", "", "2026_12_14_02_playerbots_dungeon_run"},
    {"playerbots_bot_earning", "", "2026_12_20_00_playerbots_bot_earning"},
    {"playerbots_loadout_store", "", "2026_12_20_01_playerbots_loadout_store"},
    {"playerbots_bot_pvp", "", "2026_12_22_02_playerbots_bot_pvp"},
    {"playerbots_arena_team", "", "2026_12_23_00_playerbots_arena_team"},
    {"playerbots_bot_arena", "", "2026_12_23_00_playerbots_arena_team"},
    {"playerbots_bot_circle", "", "2026_12_23_00_playerbots_bot_circle"},
    {"playerbots_bot_places", "", "2026_12_23_00_playerbots_bot_places"},
    {"playerbots_encounter_clears", "", "2026_12_23_01_playerbots_encounter_clears"},
    {"playerbots_guild_book", "", "2026_12_23_00_playerbots_guild_book"},
    {"playerbots_guild_charter", "", "2026_12_23_01_playerbots_guild_charter"},
    {"playerbots_guild_member", "", "2026_12_23_02_playerbots_guild_member"},
    {"playerbots_guild_book", "alone_for", "2026_12_23_03_playerbots_guild_running_time"},
    {"playerbots_guild_member", "absent", "2026_12_23_03_playerbots_guild_running_time"},
    {"playerbots_guild_book", "event_end", "2026_12_23_04_playerbots_guild_event"},
    {"playerbots_bot_guild_bank", "", "2026_12_23_06_playerbots_bot_guild_bank"},
    {"playerbots_guild_order", "", "2026_12_24_04_playerbots_guild_order"},
    {"playerbots_guild_mount_gift", "", "2026_12_25_02_playerbots_guild_mount_gift"},
    {"playerbots_guild_order", "after_mail", "2026_12_26_00_playerbots_guild_order_person"},
}};

// A present table ("table") or column ("table.column"), as the startup query fills the set
inline std::string Key(std::string const& table, std::string const& column)
{
    return column.empty() ? table : table + "." + column;
}

// The requirements whose table or column is not present, in update order
inline std::vector<Requirement> Missing(std::set<std::string> const& present)
{
    std::vector<Requirement> missing;
    for (Requirement const& requirement : Requirements)
        if (!present.count(Key(requirement.Table, requirement.Column)))
            missing.push_back(requirement);

    return missing;
}

// Startup, before the statements are prepared: one information_schema query; logs one error per missing item with
// its update and returns false when any is missing
bool Check();
}  // namespace PlayerbotsRequiredTables

#endif
