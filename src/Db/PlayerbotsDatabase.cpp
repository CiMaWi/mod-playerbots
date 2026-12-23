/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerbotsDatabase.h"

#include "MySQLPreparedStatement.h"

PlayerbotsDatabasePool PlayerbotsDatabase;

void PlayerbotsDatabaseConnection::DoPrepareStatements()
{
    if (!m_reconnecting)
        m_stmts.resize(MAX_PLAYERBOTS_STATEMENTS);

    PrepareStatement(PLAYERBOTS_SEL_CUSTOM_STRATEGY_BY_OWNER, "SELECT DISTINCT name FROM playerbots_custom_strategy WHERE owner = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_CUSTOM_STRATEGY_BY_OWNER_AND_NAME, "SELECT idx, action_line FROM playerbots_custom_strategy WHERE owner = ? AND name = ? ORDER BY idx", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_CUSTOM_STRATEGY_BY_OWNER_AND_NAME_AND_IDX, "SELECT action_line FROM playerbots_custom_strategy WHERE owner = ? AND name = ? AND idx = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_DEL_CUSTOM_STRATEGY, "DELETE FROM playerbots_custom_strategy WHERE name = ? AND owner = ? AND idx = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_UPD_CUSTOM_STRATEGY, "UPDATE playerbots_custom_strategy SET action_line = ? WHERE name = ? AND owner = ? AND idx = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_CUSTOM_STRATEGY, "INSERT INTO playerbots_custom_strategy (name, owner, idx, action_line) VALUES (?, ?, ?, ?)", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_DB_STORE, "SELECT `key`,`value` FROM `playerbots_db_store` WHERE `guid` = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_DEL_DB_STORE, "DELETE FROM `playerbots_db_store` WHERE `guid` = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_DB_STORE, "INSERT INTO `playerbots_db_store` (`guid`, `key`, `value`) VALUES (?, ?, ?)", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_ENCHANTS, "SELECT class, spec, spellid, slotid FROM playerbots_enchants", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_EQUIP_CACHE, "SELECT clazz, lvl, slot, quality, item FROM playerbots_equip_cache", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_EQUIP_CACHE, "INSERT INTO playerbots_equip_cache (clazz, lvl, slot, quality, item) VALUES (?, ?, ?, ?, ?)", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_GUILD_TASKS_BY_VALUE, "SELECT `value`, `time`, validIn FROM playerbots_guild_tasks WHERE `value` = ? AND guildid = ? AND `type` = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_TASKS_BY_OWNER, "SELECT `value`, `time`, validIn, guildid FROM playerbots_guild_tasks WHERE owner = ? AND `type` = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_TASKS_BY_OWNER_AND_TYPE, "SELECT `value`, `time`, validIn FROM playerbots_guild_tasks WHERE owner = ? AND guildid = ? AND `type` = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_TASKS_BY_OWNER_DISTINCT, "SELECT DISTINCT guildid FROM playerbots_guild_tasks WHERE owner = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_TASKS_BY_OWNER_ORDERED, "SELECT `value`, `time`, validIn, guildid FROM playerbots_guild_tasks WHERE owner = ? AND type = ? ORDER BY guildid", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_DEL_GUILD_TASKS, "DELETE FROM playerbots_guild_tasks WHERE owner = ? AND guildid = ? AND `type` = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_GUILD_TASKS, "INSERT INTO playerbots_guild_tasks (owner, guildid, `time`, validIn, `type`, `value`) VALUES (?, ?, ?, ?, ?, ?)", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_RANDOM_BOTS_VALUE, "SELECT value FROM playerbots_random_bots WHERE event = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BOT, "SELECT `bot` FROM playerbots_random_bots WHERE event = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BY_OWNER_AND_EVENT, "SELECT bot FROM playerbots_random_bots WHERE owner = ? AND event = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BY_OWNER_AND_BOT, "SELECT `event`, `value`, `time`, validIn, `data` FROM playerbots_random_bots WHERE owner = ? AND bot = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_RANDOM_BOTS_BY_EVENT_AND_VALUE, "SELECT bot FROM playerbots_random_bots WHERE event = ? AND value = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_RANDOM_BOTS, "INSERT INTO playerbots_random_bots (owner, bot, `time`, validIn, event, `value`, `data`) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_RANDOM_BOTS, "DELETE FROM playerbots_random_bots", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_RANDOM_BOTS_BY_OWNER, "DELETE FROM playerbots_random_bots WHERE owner = ? AND bot = ?", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_RANDOM_BOTS_BY_OWNER_AND_EVENT, "DELETE FROM playerbots_random_bots WHERE owner = ? AND bot = ? AND event = ?", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_UPD_RANDOM_BOTS, "UPDATE playerbots_random_bots SET validIn = ? WHERE event = ? AND bot = ?", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_RARITY_CACHE, "SELECT item, rarity FROM playerbots_rarity_cache", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_RARITY_CACHE, "INSERT INTO playerbots_rarity_cache (item, rarity) VALUES (?, ?)", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_RNDITEM_CACHE, "SELECT lvl, type, item FROM playerbots_rnditem_cache", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_RNDITEM_CACHE, "INSERT INTO playerbots_rnditem_cache (lvl, type, item) VALUES (?, ?, ?)", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_TELE_CACHE, "SELECT map_id, x, y, z, level FROM playerbots_tele_cache", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_TELE_CACHE, "INSERT INTO playerbots_tele_cache (level, map_id, x, y, z) VALUES (?, ?, ?, ?, ?)", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_TRAVELNODE, "SELECT id, name, map_id, x, y, z, linked FROM playerbots_travelnode", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_TRAVELNODE, "INSERT INTO `playerbots_travelnode` (`id`, `name`, `map_id`, `x`, `y`, `z`, `linked`) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_TRAVELNODE, "DELETE FROM playerbots_travelnode", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_TRAVELNODE_LINK, "SELECT node_id, to_node_id,type,object,distance,swim_distance, extra_cost,calculated FROM playerbots_travelnode_link", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_TRAVELNODE_LINK, "INSERT INTO `playerbots_travelnode_link` (`node_id`, `to_node_id`,`type`,`object`,`distance`,`swim_distance`, `extra_cost`,`calculated`) VALUES (?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_TRAVELNODE_LINK, "DELETE FROM playerbots_travelnode_link", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_TRAVELNODE_PATH, "SELECT node_id, to_node_id, nr, map_id, x, y, z FROM playerbots_travelnode_path order by node_id, to_node_id, nr", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_TRAVELNODE_PATH, "INSERT INTO `playerbots_travelnode_path` (`node_id`, `to_node_id`, `nr`, `map_id`, `x`, `y`, `z`) VALUES (?, ?, ?, ?, ?, ?, ?)", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_TRAVELNODE_PATH, "DELETE FROM playerbots_travelnode_path", CONNECTION_BOTH);

    PrepareStatement(
        PLAYERBOTS_SEL_DUNGEON_SUGGESTION,
        "SELECT"
        "   d.`name`, "
        "   d.`difficulty`, "
        "   d.`min_level`, "
        "   d.`max_level`, "
        "   a.`abbrevation`, "
        "   s.`strategy` "
        "FROM playerbots_dungeon_suggestion_definition d "
        "LEFT OUTER JOIN playerbots_dungeon_suggestion_abbrevation a "
        "   ON d.slug = a.definition_slug "
        "LEFT OUTER JOIN playerbots_dungeon_suggestion_strategy s "
        "   ON d.slug = s.definition_slug "
        "   AND d.difficulty = s.difficulty "
        "WHERE d.expansion <= ?;",
        CONNECTION_SYNCH
    );

    PrepareStatement(PLAYERBOTS_SEL_WEIGHTSCALES, "SELECT id, name, class FROM playerbots_weightscales", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_WEIGHTSCALE_DATA, "SELECT id, field, val FROM playerbots_weightscale_data", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_INS_EQUIP_CACHE_NEW, "INSERT INTO playerbots_item_info_cache (id, quality, slot, source, sourceId, team, faction, factionRepRank, minLevel, "
            "scale_1, scale_2, scale_3, scale_4, scale_5, scale_6, scale_7, scale_8, scale_9, scale_10, scale_11, scale_12, scale_13, scale_14, scale_15, "
            "scale_16, scale_17, scale_18, scale_19, scale_20, scale_21, scale_22, scale_23, scale_24, scale_25, scale_26, scale_27, scale_28, scale_29, scale_30, scale_31, scale_32) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_DEL_EQUIP_CACHE_NEW, "DELETE FROM playerbots_item_info_cache WHERE id = ?", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_KEY, "SELECT security_key FROM playerbots_account_keys WHERE account_id = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_ACCOUNT_KEY, "REPLACE INTO playerbots_account_keys (account_id, security_key) VALUES (?, ?)", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_LINK, "SELECT 1 FROM playerbots_account_links WHERE account_id = ? AND linked_account_id = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_LINKS_BY_ACCOUNT, "SELECT linked_account_id FROM playerbots_account_links WHERE account_id = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_ACCOUNT_LINK, "INSERT IGNORE INTO playerbots_account_links (account_id, linked_account_id) VALUES (?, ?)", CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_ACCOUNT_LINK, "DELETE FROM playerbots_account_links WHERE (account_id = ? AND linked_account_id = ?) OR (account_id = ? AND linked_account_id = ?)", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE, "SELECT account_id, account_type FROM playerbots_account_type", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE_BY_ACCOUNT_AND_TYPE, "SELECT 1 FROM playerbots_account_type WHERE account_id = ? AND account_type = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE_COUNT_BY_TYPE, "SELECT account_type, COUNT(*) FROM playerbots_account_type GROUP BY account_type", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_ACCOUNT_TYPE_COUNT_BY_TYPES, "SELECT COUNT(*) FROM playerbots_account_type WHERE account_type IN (?, ?)", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_ACCOUNT_TYPE, "INSERT INTO playerbots_account_type (account_id, account_type) VALUES (?, ?) ON DUPLICATE KEY UPDATE account_type = account_type", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_UPD_ACCOUNT_TYPE, "UPDATE playerbots_account_type SET account_type = ?, assignment_date = NOW() WHERE account_id = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_UPD_ACCOUNT_TYPE_UNASSIGN, "UPDATE playerbots_account_type SET account_type = 0 WHERE account_type = ?", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_DEL_ACCOUNT_TYPE, "DELETE FROM playerbots_account_type", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_BIS_GEAR, "SELECT class, tab, slot, faction, auto_gear_score_limit, item_id FROM playerbots_bis_gear", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_DEL_GUILD_TASKS_ALL, "DELETE FROM playerbots_guild_tasks", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_PREFERRED_MOUNTS, "SELECT guid, spellid, type FROM playerbots_preferred_mounts", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_DEL_RANDOM_BOTS_BY_EVENT, "DELETE FROM playerbots_random_bots WHERE event = ?", CONNECTION_SYNCH);

    PrepareStatement(PLAYERBOTS_SEL_TEXT_CHANCE, "SELECT name, probability FROM ai_playerbot_texts_chance", CONNECTION_SYNCH);
    // WT33b, from PR #3031 (head 52a77ddc): the baked floors of quest POI points, read once at startup
    PrepareStatement(PLAYERBOTS_SEL_QUEST_POI_Z,
                     "SELECT `QuestId`, `PoiIdx`, `PointIdx`, `Rank`, `Z`, `Confidence`, `NavmeshOk`, `MapId`, "
                     "`Evidence` FROM `playerbots_quest_poi_z` ORDER BY `QuestId`, `PoiIdx`, `Rank`",
                     CONNECTION_SYNCH);
    // Questing WQ38: the quests known to be impossible, read once at startup with the quest index
    PrepareStatement(PLAYERBOTS_SEL_QUEST_IMPOSSIBLE, "SELECT `Quest`, `Cause` FROM `playerbots_quest_impossible`",
                     CONNECTION_SYNCH);
    // Dungeons WD5b: the dungeon catalogue, read once at startup
    PrepareStatement(PLAYERBOTS_SEL_DUNGEON_CATALOGUE,
                     "SELECT `id`, `wing`, `area_trigger`, `run_minutes`, `wipes_per_run`, `reach_alliance`, "
                     "`reach_horde`, `offered` FROM `playerbots_dungeon_catalogue`",
                     CONNECTION_SYNCH);
    // Dungeons WD5d: the dungeons each bot finished, read once at startup, a new pair written at a run's end
    PrepareStatement(PLAYERBOTS_SEL_BOT_DUNGEON_ALL, "SELECT `guid`, `dungeon` FROM `playerbots_bot_dungeon`",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_BOT_DUNGEON,
                     "INSERT IGNORE INTO `playerbots_bot_dungeon` (`guid`, `dungeon`) VALUES (?, ?)", CONNECTION_ASYNC);
    // WA1d: the auction index's trade history, read once at startup, rewritten by the world thread's asynchronous save
    PrepareStatement(PLAYERBOTS_SEL_AUCTION_HISTORY,
                     "SELECT `Item`, `Kind`, `Time`, `UnitPrice`, `Count`, `AuctionId` "
                     "FROM `playerbots_auction_history`",
                     CONNECTION_SYNCH);
    // WA2a: always one row when the query ran (the pool gives null for an empty and a failed SELECT alike)
    PrepareStatement(PLAYERBOTS_SEL_AUCTION_HISTORY_COUNT, "SELECT COUNT(*) FROM `playerbots_auction_history`",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_AUCTION_HISTORY,
                     "INSERT INTO `playerbots_auction_history` (`Item`, `Kind`, `Time`, `UnitPrice`, `Count`, "
                     "`AuctionId`) VALUES (?, ?, ?, ?, ?, ?)",
                     CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_AUCTION_HISTORY, "DELETE FROM `playerbots_auction_history`", CONNECTION_BOTH);
    // AH6: the auction index's sale records, read once at startup, rewritten with the history
    PrepareStatement(PLAYERBOTS_SEL_AUCTION_RECORD,
                     "SELECT `Scope`, `Id`, `Sales`, `Hours`, `Time` FROM `playerbots_auction_record`",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_AUCTION_RECORD_COUNT, "SELECT COUNT(*) FROM `playerbots_auction_record`",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_AUCTION_RECORD,
                     "INSERT INTO `playerbots_auction_record` (`Scope`, `Id`, `Sales`, `Hours`, `Time`) "
                     "VALUES (?, ?, ?, ?, ?)",
                     CONNECTION_BOTH);
    PrepareStatement(PLAYERBOTS_DEL_AUCTION_RECORD, "DELETE FROM `playerbots_auction_record`", CONNECTION_BOTH);

    PrepareStatement(PLAYERBOTS_SEL_BOT_PROFILE_ALL, "SELECT guid, pvp_skill, percentile FROM playerbots_bot_profile",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_BOT_PROFILE,
                     "INSERT INTO playerbots_bot_profile (guid, pvp_skill, percentile) VALUES (?, ?, ?) "
                     "ON DUPLICATE KEY UPDATE pvp_skill = ?, percentile = ?",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_ACQUAINTANCE_ALL,
                     "SELECT player_guid, bot_guid, first_met, last_met, score, flags, group_seconds, guild_seconds, "
                     "nearby_seconds, direct_events, event_points FROM playerbots_acquaintance",
                     CONNECTION_SYNCH);
    PrepareStatement(
        PLAYERBOTS_INS_ACQUAINTANCE,
        "INSERT INTO playerbots_acquaintance (player_guid, bot_guid, first_met, last_met, score, flags, "
        "group_seconds, guild_seconds, nearby_seconds, direct_events, event_points) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        // Every value but the score only grows: a row written late by an older transaction cannot undo a newer one
        // (the score is recomputed from the others at the next load)
        "ON DUPLICATE KEY UPDATE last_met = GREATEST(last_met, ?), score = ?, flags = flags | ?, "
        "group_seconds = GREATEST(group_seconds, ?), guild_seconds = GREATEST(guild_seconds, ?), "
        "nearby_seconds = GREATEST(nearby_seconds, ?), direct_events = GREATEST(direct_events, ?), "
        "event_points = GREATEST(event_points, ?)",
        CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_GROUP_PURPOSE_ALL,
                     "SELECT asker, group_id, kind, target, map, x, y, z, state, deadline, needs, step, origin "
                     "FROM playerbots_group_purpose",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_GROUP_PURPOSE,
                     "REPLACE INTO playerbots_group_purpose (asker, group_id, kind, target, map, x, y, z, state, "
                     "deadline, needs, step, origin) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_GROUP_PURPOSE, "DELETE FROM playerbots_group_purpose WHERE asker = ?",
                     CONNECTION_ASYNC);
    // Dungeons WD9c: the runs saved at a stop, read once at startup; written and deleted synchronously by the world
    // thread (the save is one transaction, the console's `saved` follows it; rare: a stop, a verdict, a purpose end)
    PrepareStatement(PLAYERBOTS_SEL_DUNGEON_RUN_ALL,
                     "SELECT asker, kind, reason, map, instance_id, kill_mask, members, version, progress "
                     "FROM playerbots_dungeon_run",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_DEL_DUNGEON_RUN, "DELETE FROM playerbots_dungeon_run WHERE asker = ?",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_INS_DUNGEON_RUN,
                     "INSERT INTO playerbots_dungeon_run (asker, kind, reason, map, instance_id, kill_mask, members, "
                     "version, progress) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_SEL_FRIENDSHIP_ALL,
                     "SELECT bot_a, bot_b, first_met, last_met, group_seconds, goals, score FROM playerbots_friendship",
                     CONNECTION_SYNCH);
    // The score can fall (fading), so the row is replaced whole: no GREATEST as in the acquaintance upsert
    PrepareStatement(PLAYERBOTS_REP_FRIENDSHIP,
                     "REPLACE INTO playerbots_friendship (bot_a, bot_b, first_met, last_met, group_seconds, goals, "
                     "score) VALUES (?, ?, ?, ?, ?, ?, ?)",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_FRIENDSHIP, "DELETE FROM playerbots_friendship WHERE bot_a = ? AND bot_b = ?",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_BOOK_ALL,
                     "SELECT guild_id, aim, founder, founded, target, alone_for, event_kind, next_event, event_end, "
                     "event_area, event_map, event_x, event_y, event_z FROM playerbots_guild_book",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_GUILD_BOOK,
                     "REPLACE INTO playerbots_guild_book (guild_id, aim, founder, founded, target, alone_for, "
                     "event_kind, next_event, event_end, event_area, event_map, event_x, event_y, event_z) "
                     "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_GUILD_BOOK, "DELETE FROM playerbots_guild_book WHERE guild_id = ?",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_CHARTER_ALL,
                     "SELECT owner, petition, name, stage, since FROM playerbots_guild_charter", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_GUILD_CHARTER,
                     "REPLACE INTO playerbots_guild_charter (owner, petition, name, stage, since) "
                     "VALUES (?, ?, ?, ?, ?)",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_GUILD_CHARTER, "DELETE FROM playerbots_guild_charter WHERE owner = ?",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_GUILD_MEMBER_ALL,
                     "SELECT guid, guild_id, joined, joined_played, judged_played, absent FROM playerbots_guild_member",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_GUILD_MEMBER,
                     "REPLACE INTO playerbots_guild_member (guid, guild_id, joined, joined_played, judged_played, "
                     "absent) VALUES (?, ?, ?, ?, ?, ?)",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_GUILD_MEMBER,
                     "DELETE FROM playerbots_guild_member WHERE guid = ? AND guild_id = ?", CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_GUILD_MEMBERS, "DELETE FROM playerbots_guild_member WHERE guild_id = ?",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_LADDER_ROSTER_ALL, "SELECT guid, team_id, state FROM playerbots_ladder_roster",
                     CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_LADDER_ROSTER,
                     "REPLACE INTO playerbots_ladder_roster (guid, team_id, state) VALUES (?, ?, ?)", CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_LADDER_ROSTER_TEAM, "DELETE FROM playerbots_ladder_roster WHERE team_id = ?",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_SEL_LOADOUT_STORE_ALL,
                     "SELECT guid, set_no, slot, item_guid FROM playerbots_loadout_store", CONNECTION_SYNCH);
    PrepareStatement(PLAYERBOTS_REP_LOADOUT_STORE,
                     "REPLACE INTO playerbots_loadout_store (guid, set_no, slot, item_guid) VALUES (?, ?, ?, ?)",
                     CONNECTION_ASYNC);
    PrepareStatement(PLAYERBOTS_DEL_LOADOUT_STORE,
                     "DELETE FROM playerbots_loadout_store WHERE guid = ? AND set_no = ? AND slot = ?",
                     CONNECTION_ASYNC);
}
PlayerbotsDatabaseConnection::PlayerbotsDatabaseConnection(MySQLConnectionInfo& connInfo) : MySQLConnection(connInfo)
{
}

PlayerbotsDatabaseConnection::PlayerbotsDatabaseConnection(ProducerConsumerQueue<SQLOperation*>* queue,
    MySQLConnectionInfo& connInfo) : MySQLConnection(queue, connInfo)
{
}

PlayerbotsDatabaseConnection::~PlayerbotsDatabaseConnection()
{
}
