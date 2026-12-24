-- Guilds WGU1b: the guild book, one row per guild that a random bot leads (GuildBook.h). Name, members, ranks and bank
-- are the core's (characters DB). Written asynchronously when an entry changes, loaded at startup; the row is deleted
-- when the guild is gone or a person leads it. founded is the core's guild.createdate, which tells a guild from an
-- older one with the same id; neither is shifted by the hub's lab-clock.
CREATE TABLE IF NOT EXISTS `playerbots_guild_book` (
  `guild_id` INT UNSIGNED NOT NULL COMMENT 'guild.guildid',
  `aim` TINYINT UNSIGNED NOT NULL COMMENT 'GuildRules::Aim: 0 questing, 1 raiding, 2 professions, 3 social',
  `founder` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'characters.guid, 0 once the founder is deleted',
  `founded` INT UNSIGNED NOT NULL COMMENT 'guild.createdate, unix seconds',
  `target` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'members the guild wants',
  `next_event` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'unix seconds, 0 = none',
  PRIMARY KEY (`guild_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
