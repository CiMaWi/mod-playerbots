-- Quest node targets (questing-2 QS23): per travel graph node the quest targets that stand there, a spawn within
-- 100 walked yd (creature or object by guid), a quest areatrigger or an objective floor, and the one build row naming
-- the graph and world the dataset was built for. The rows are generated (the hub's tools/nav/quest-nodes.js,
-- *_playerbots_quest_node_rows.sql) and applied apart; the server refuses a dataset built for another graph
CREATE TABLE IF NOT EXISTS `playerbots_quest_node_target` (
    `node` INT UNSIGNED NOT NULL,
    `kind` TINYINT UNSIGNED NOT NULL,
    `target_key` BIGINT UNSIGNED NOT NULL,
    `walked_yards` SMALLINT UNSIGNED NOT NULL,
    PRIMARY KEY (`node`, `kind`, `target_key`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `playerbots_quest_node_build` (
    `build` VARCHAR(64) NOT NULL,
    `navmesh` VARCHAR(64) NOT NULL,
    `graph_tag` VARCHAR(64) NOT NULL,
    `graph_nodes` INT UNSIGNED NOT NULL,
    `world_fingerprint` VARCHAR(128) NOT NULL,
    `reach_yards` SMALLINT UNSIGNED NOT NULL,
    `row_count` INT UNSIGNED NOT NULL,
    `creature_rows` INT UNSIGNED NOT NULL,
    `object_rows` INT UNSIGNED NOT NULL,
    `areatrigger_rows` INT UNSIGNED NOT NULL,
    `floor_rows` INT UNSIGNED NOT NULL,
    PRIMARY KEY (`build`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
