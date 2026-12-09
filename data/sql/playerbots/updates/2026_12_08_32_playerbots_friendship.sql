-- Groups and guilds WS11a: the friendship of two random bots (FriendRules.h). One row per pair, the smaller guid in
-- bot_a; written asynchronously by FriendMgr, loaded at startup, the row deleted when the pair fades out or leaves a
-- bot's cap. first_met and last_met are unix seconds in game time (the hub's lab-clock shifts them with the frozen
-- clock); score is the score as of last_met, which fades with the running time since.
CREATE TABLE IF NOT EXISTS `playerbots_friendship` (
  `bot_a` INT UNSIGNED NOT NULL COMMENT 'the bot with the smaller guid (characters.guid)',
  `bot_b` INT UNSIGNED NOT NULL COMMENT 'the other bot (characters.guid)',
  `first_met` INT UNSIGNED NOT NULL COMMENT 'unix seconds',
  `last_met` INT UNSIGNED NOT NULL COMMENT 'unix seconds',
  `group_seconds` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'seconds in the same group',
  `goals` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'purposes finished together',
  `score` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'as of last_met',
  PRIMARY KEY (`bot_a`, `bot_b`),
  KEY `idx_bot_b` (`bot_b`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
