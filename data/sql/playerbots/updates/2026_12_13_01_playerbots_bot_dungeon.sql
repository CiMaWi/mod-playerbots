-- Dungeons WD5d: the dungeons each bot has finished (DungeonVisits.h). One row per bot and dungeon, written
-- asynchronously by the world thread at a run's `end done`, loaded at startup; a dungeon not listed is the bot's first
-- visit, a reason to take a dungeon offer. Deleted with the bot (BotStores.h, BotRows).
CREATE TABLE IF NOT EXISTS `playerbots_bot_dungeon` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'the bot (characters.guid)',
  `dungeon` INT UNSIGNED NOT NULL COMMENT 'the dungeon (playerbots_dungeon_catalogue.id, LFGDungeons.dbc ID)',
  PRIMARY KEY (`guid`, `dungeon`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
