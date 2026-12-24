-- Guilds WGU3a: how long a member has been offline and how long a guild has had one member, counted while the server runs
-- (GuildBook.cpp, TallyAbsence). They are spans, no dates: the hub's lab-clock shifts neither. alone_since, a date that
-- went on while the server was down, goes; a guild of one starts its wait again. Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_member' AND `COLUMN_NAME` = 'absent');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_guild_member` ADD COLUMN `absent` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''seconds of running time offline without a break, 0 = online''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;

SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_book' AND `COLUMN_NAME` = 'alone_for');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_guild_book` ADD COLUMN `alone_for` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''seconds of running time with one member, 0 = it has more''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;

SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_book' AND `COLUMN_NAME` = 'alone_since');
SET @ddl := IF(@have = 1, 'ALTER TABLE `playerbots_guild_book` DROP COLUMN `alone_since`', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
