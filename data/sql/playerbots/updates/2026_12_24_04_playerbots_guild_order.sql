-- Guilds WGU4b: the open guild orders (GuildOrderBoard.h), one row per order; an ended order has none. `seconds` is running
-- time, counted while the server runs, so the table holds no date for the hub's lab-clock. Written asynchronously, loaded
-- at startup; the row goes with either bot.
CREATE TABLE IF NOT EXISTS `playerbots_guild_order` (
  `id` INT UNSIGNED NOT NULL COMMENT 'named by the order''s mails, not used again',
  `guild_id` INT UNSIGNED NOT NULL COMMENT 'guild.guildid',
  `kind` TINYINT UNSIGNED NOT NULL COMMENT 'GuildOrderRules::Kind: 0 craft, 1 gather',
  `asker` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `crafter` INT UNSIGNED NOT NULL COMMENT 'characters.guid, or the gatherer',
  `item` INT UNSIGNED NOT NULL COMMENT 'item_template.entry',
  `units` INT UNSIGNED NOT NULL,
  `spell` INT UNSIGNED NOT NULL COMMENT 'the recipe, 0 of a gather order',
  `materials` TEXT NOT NULL COMMENT 'entry:units,...',
  `state` TINYINT UNSIGNED NOT NULL COMMENT 'GuildOrderRules::State: 0 asked, 1 sent, 2 returning',
  `seconds` INT UNSIGNED NOT NULL COMMENT 'running time in the state',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
