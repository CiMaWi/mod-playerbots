-- Groups-3 GC13: what the person of a dungeon's party said about its run, kept with the purpose over a restart
-- (DungeonCompanyRules::Packed): who goes first + 3 * whether it goes + 9 * whether to leave; 0 nothing. Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_group_purpose' AND `COLUMN_NAME` = 'word');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_group_purpose` ADD COLUMN `word` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''what the person of a dungeon party said about the run, 0 nothing (DungeonCompanyRules::Packed)''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
