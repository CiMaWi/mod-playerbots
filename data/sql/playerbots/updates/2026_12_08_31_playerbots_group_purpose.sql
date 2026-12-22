-- Groups and guilds WS10: a bot-led group's purpose, why it exists and when it ends (GroupPurposeRules.h). One live
-- row per asking bot, written asynchronously by GroupPurposeMgr and deleted at the purpose's end; loaded at startup.
-- deadline is absolute unix seconds in game time (the hub's lab-clock shifts it with the frozen clock).
CREATE TABLE IF NOT EXISTS `playerbots_group_purpose` (
  `asker` INT UNSIGNED NOT NULL COMMENT 'the bot that asked (characters.guid)',
  `group_id` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the core group id, 0 until a group exists',
  `kind` TINYINT UNSIGNED NOT NULL COMMENT 'GroupPurposeRules::Kind, append only: 0 meet',
  `target` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the kind target id (assembly)',
  `map` SMALLINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the meeting place',
  `x` FLOAT NOT NULL DEFAULT 0,
  `y` FLOAT NOT NULL DEFAULT 0,
  `z` FLOAT NOT NULL DEFAULT 0,
  `state` TINYINT UNSIGNED NOT NULL COMMENT '0 assembling, 1 gathering, 2 ready',
  `deadline` INT UNSIGNED NOT NULL COMMENT 'unix seconds, never 0',
  `needs` VARCHAR(255) NOT NULL DEFAULT '' COMMENT 'an assembly needs',
  `step` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the assembly step',
  PRIMARY KEY (`asker`),
  KEY `idx_group` (`group_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
