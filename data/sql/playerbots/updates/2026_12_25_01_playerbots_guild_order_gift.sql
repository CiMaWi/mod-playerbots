-- Guilds WGU5a: a gift is an order of a third kind (GuildOrderRules.h). `auction` and `money` are a gift's alone.
-- Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_order' AND `COLUMN_NAME` = 'money');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_guild_order` MODIFY COLUMN `kind` TINYINT UNSIGNED NOT NULL COMMENT ''GuildOrderRules::Kind: 0 craft, 1 gather, 2 gift'', MODIFY COLUMN `crafter` INT UNSIGNED NOT NULL COMMENT ''characters.guid, or the gatherer, or the sponsor'', MODIFY COLUMN `item` INT UNSIGNED NOT NULL COMMENT ''item_template.entry, 0 of a gift of gold'', ADD COLUMN `auction` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''a gift: the auction its item was seen at'', ADD COLUMN `money` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''a gift, copper: the most the item may cost, or without an item the gold to mail''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
