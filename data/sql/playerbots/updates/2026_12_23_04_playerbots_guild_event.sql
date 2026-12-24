-- Guilds WGU3a: a bot guild's meeting (GuildBook.h, GuildMeeting). next_event is its start. The row keeps a meeting
-- after its end: the next one is planned from it. next_event and event_end are dates, shifted by the hub's lab-clock.
-- Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_book' AND `COLUMN_NAME` = 'event_end');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_guild_book` MODIFY COLUMN `next_event` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''start of the standing or last meeting, unix seconds, 0 = there was none'', ADD COLUMN `event_end` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''unix seconds, 0 = there was none'', ADD COLUMN `event_kind` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''GuildRules::MeetingKind: 0 dungeon run'', ADD COLUMN `event_area` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''AreaTable id that names the place'', ADD COLUMN `event_map` INT UNSIGNED NOT NULL DEFAULT 0, ADD COLUMN `event_x` FLOAT NOT NULL DEFAULT 0, ADD COLUMN `event_y` FLOAT NOT NULL DEFAULT 0, ADD COLUMN `event_z` FLOAT NOT NULL DEFAULT 0', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
