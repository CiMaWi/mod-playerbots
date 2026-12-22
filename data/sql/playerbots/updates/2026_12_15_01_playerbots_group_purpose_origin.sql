-- Dungeons WD26 (WD.32): a questing group's purpose reopened as a request remembers the kind it came from and returns
-- to it at the request's end (GroupPurposeRules::ReturnsAs): 0 none, 1 questing. Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_group_purpose' AND `COLUMN_NAME` = 'origin');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_group_purpose` ADD COLUMN `origin` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''the kind a reopened purpose came from and returns to: 0 none, 1 questing''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
