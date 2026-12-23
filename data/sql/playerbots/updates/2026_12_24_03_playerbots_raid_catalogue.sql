-- PvE development WPE30: raid rows in the dungeon catalogue (DungeonCatalogRules.h). A raid row names a Classic raid
-- by its dungeon finder id; the map's size comes from MapDifficulty.dbc, the level band from the finder. It adds the
-- progression tier, the seats by role as ranges (the rest of the size deals damage) and, where the entrance lies inside
-- another instance, the trigger of the outer door the raid gathers at. Party rows keep 0 in the new columns.
-- Idempotent: one ALTER adds all six columns, so the first one tells whether it ran.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_dungeon_catalogue' AND `COLUMN_NAME` = 'tier');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_dungeon_catalogue` ADD COLUMN `tier` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''raid rows: the progression tier'', ADD COLUMN `tanks_min` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''raid rows: fewest tank seats'', ADD COLUMN `tanks_max` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''raid rows: most tank seats'', ADD COLUMN `healers_min` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''raid rows: fewest healer seats'', ADD COLUMN `healers_max` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''raid rows: most healer seats'', ADD COLUMN `door_trigger` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''raid rows: outer door gathered at, 0 = none''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;

DELETE FROM `playerbots_dungeon_catalogue` WHERE `id` IN (42, 48, 50, 160, 161);
INSERT INTO `playerbots_dungeon_catalogue` (`id`, `wing`, `area_trigger`, `run_minutes`, `wipes_per_run`,
    `reach_alliance`, `reach_horde`, `offered`, `tier`, `tanks_min`, `tanks_max`, `healers_min`, `healers_max`,
    `door_trigger`) VALUES
(48, '', 3528, 0, 0, 0, 0, 0, 1, 3, 5, 8, 12, 0),
(50, '', 3726, 0, 0, 0, 0, 0, 2, 3, 5, 8, 12, 1468),
(42, '', 3928, 0, 0, 0, 0, 0, 3, 2, 3, 4, 6, 0),
(160, '', 4008, 0, 0, 0, 0, 0, 3, 2, 3, 4, 6, 0),
(161, '', 4010, 0, 0, 0, 0, 0, 3, 3, 5, 8, 12, 0);
