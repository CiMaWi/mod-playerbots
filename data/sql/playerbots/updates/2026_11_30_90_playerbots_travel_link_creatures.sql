-- The travel link table loses the legacy creature levels (pathing PA117g): max_creature_0..2 held the highest creature
-- levels near a link for the old annoyance cost, which no search reads since the danger term (awareness AW37a). Graph
-- rounds built after this update write the link table's eight remaining columns.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_travelnode_link' AND `COLUMN_NAME` = 'max_creature_0');
SET @ddl := IF(@have = 1, 'ALTER TABLE `playerbots_travelnode_link` DROP COLUMN `max_creature_0`', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;

SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_travelnode_link' AND `COLUMN_NAME` = 'max_creature_1');
SET @ddl := IF(@have = 1, 'ALTER TABLE `playerbots_travelnode_link` DROP COLUMN `max_creature_1`', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;

SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_travelnode_link' AND `COLUMN_NAME` = 'max_creature_2');
SET @ddl := IF(@have = 1, 'ALTER TABLE `playerbots_travelnode_link` DROP COLUMN `max_creature_2`', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
