-- Guilds WGU1c: the guild charters of the bots (GuildBook.h), one row per founder: a place granted, a charter bought, or
-- a lapsed one whose founder waits. The petition, its item and its signatures are the core's (characters DB). Written
-- asynchronously when a charter changes, loaded at startup; the row goes with the founding, or once the wait is over.
-- since is game time and shifted by the hub's lab-clock.
CREATE TABLE IF NOT EXISTS `playerbots_guild_charter` (
  `owner` INT UNSIGNED NOT NULL COMMENT 'characters.guid of the founder',
  `petition` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'item guid of the charter, 0 until it is bought',
  `name` VARCHAR(24) NOT NULL COMMENT 'the guild name chosen for it',
  `stage` TINYINT UNSIGNED NOT NULL COMMENT 'GuildRules::CharterStage: 0 granted, 1 bought, 2 lapsed',
  `since` INT UNSIGNED NOT NULL COMMENT 'unix seconds, when the stage began',
  PRIMARY KEY (`owner`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
