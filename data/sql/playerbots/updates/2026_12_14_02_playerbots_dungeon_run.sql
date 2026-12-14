-- Dungeons WD9c: a dungeon run across a server stop (DungeonRunMgr.h, rules DungeonRunRules.h). One row per run,
-- keyed by its purpose's asker, written in one synchronous transaction by the world thread when a preparation
-- (`playerbots dungeon prepare`) ends, read once at the next start before any bot logs in, deleted at the restore's
-- verdict, at the purpose's end and at a cancel. Deleted with the bot (BotStores.h, BotRows).
CREATE TABLE IF NOT EXISTS `playerbots_dungeon_run` (
  `asker` INT UNSIGNED NOT NULL COMMENT 'the purpose''s asker (characters.guid): one run per purpose',
  `kind` TINYINT UNSIGNED NOT NULL COMMENT '0 settled, 1 unsettled, 2 leaving (DungeonRunRules::SaveKind)',
  `reason` VARCHAR(32) NOT NULL DEFAULT '' COMMENT 'unsettled: what was unsettled; leaving: the held purpose end',
  `map` SMALLINT UNSIGNED NOT NULL COMMENT 'the dungeon''s map',
  `instance_id` INT UNSIGNED NOT NULL COMMENT 'the run''s instance (instance.id)',
  `kill_mask` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the instance''s completed-encounter mask at the save',
  `members` VARCHAR(80) NOT NULL COMMENT 'the members'' guids, space separated',
  `version` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the driver''s progress format (0: no driver)',
  `progress` TEXT NOT NULL COMMENT 'the driver''s export, stored and passed back unread',
  PRIMARY KEY (`asker`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
