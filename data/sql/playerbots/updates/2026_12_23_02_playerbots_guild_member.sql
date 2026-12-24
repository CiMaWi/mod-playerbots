-- Guilds WGU1e: what the book keeps of a bot in one of its guilds (GuildBook.h), one row per member that is a bot; the
-- core stores no join date. joined is game time and shifted by the hub's lab-clock. The played times are seconds of the
-- bot's own playing (characters.totaltime), signed: a test ages a young bot by moving them back. Written asynchronously,
-- loaded at startup; the row goes with the leave, the guild or the bot.
CREATE TABLE IF NOT EXISTS `playerbots_guild_member` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `guild_id` INT UNSIGNED NOT NULL COMMENT 'guild.guildid',
  `joined` INT UNSIGNED NOT NULL COMMENT 'unix seconds',
  `joined_played` INT NOT NULL COMMENT 'played seconds when it joined',
  `judged_played` INT NOT NULL COMMENT 'played seconds when it last weighed another guild',
  PRIMARY KEY (`guid`),
  KEY `idx_guild_id` (`guild_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- Since when the guild has had one member. Game time, shifted by the lab-clock too. Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_book' AND `COLUMN_NAME` = 'alone_since');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_guild_book` ADD COLUMN `alone_since` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''unix seconds since the guild has had one member, 0 = it has more''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
