-- Guilds WGU5c: the gold a guildmate gave a bot for its first riding rank and mount (GuildOrderBoard.h). One row per bot,
-- once in its life, and kept after the bot bought them. Written asynchronously, loaded at startup; the row goes with the
-- bot. No date in it for the hub's lab-clock. Idempotent.
CREATE TABLE IF NOT EXISTS `playerbots_guild_mount_gift` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `copper` INT UNSIGNED NOT NULL,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
