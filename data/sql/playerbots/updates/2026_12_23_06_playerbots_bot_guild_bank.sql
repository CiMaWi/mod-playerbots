-- Guilds WGU2b: what a bot took out of its guild's bank (GuildBankStore.h), one row per bot that ever took something. The
-- marks are the units it must not sell, "entry:units,...". The stacks count until day_ends, the core's next guild reset:
-- game time, shifted by the hub's lab-clock. Written asynchronously, loaded at startup; the row goes with the bot.
CREATE TABLE IF NOT EXISTS `playerbots_bot_guild_bank` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `day_ends` INT UNSIGNED NOT NULL COMMENT 'unix seconds',
  `stacks` INT UNSIGNED NOT NULL COMMENT 'stacks taken that day',
  `marks` TEXT NOT NULL COMMENT 'entry:units,...',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
