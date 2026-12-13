-- Pathing PA199e: the spawns no bot walks to (PA199d's list), one row per spawn: kind 0 a creature, 1 a game object;
-- guid the world database's spawn id; map the spawn's map; cause island, no_floor or water. The rows come from the
-- hub's tools/nav (quest-node-rows.js writeUnreachedSql), a dataset applied to each database as the quest node targets'
-- rows are; the definition here and that tool's UNREACHED_TABLE stay identical. The server reads the table once at
-- startup (UnreachedSpawns.cpp); an empty table refuses no approach.
CREATE TABLE IF NOT EXISTS `playerbots_unreached_spawn` (
    `kind` TINYINT UNSIGNED NOT NULL,
    `guid` INT UNSIGNED NOT NULL,
    `map` SMALLINT UNSIGNED NOT NULL,
    `cause` VARCHAR(16) NOT NULL,
    PRIMARY KEY (`kind`, `guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
