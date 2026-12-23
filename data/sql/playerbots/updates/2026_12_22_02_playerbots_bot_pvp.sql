-- #########################################################
-- Playerbots - What a bot keeps of world PvP (WP60, PvpKeep.cpp, PvpKeepRules.h)
-- kind 0: the bot's enthusiasm in value, time when it was saved (other 0). kind 1: a player who killed the bot in
-- other, time when the bot forgets it; at most four per bot. Times are unix seconds. A save replaces all rows of a bot.
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_bot_pvp` (
  `guid` int unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `other` int unsigned NOT NULL DEFAULT 0,
  `value` double NOT NULL DEFAULT 0,
  `time` int unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`, `kind`, `other`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
