-- Guilds WGU6g: a person's order to a guildmate (GuildOrderRules.h). Its materials come by a mail without a mark, so the row
-- keeps the mail. A person's craft order that is over keeps its row for a while (state 3), so that a late mail of its
-- materials goes back. Idempotent.
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_guild_order' AND `COLUMN_NAME` = 'after_mail');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_guild_order` MODIFY COLUMN `state` TINYINT UNSIGNED NOT NULL COMMENT ''GuildOrderRules::State: 0 asked, 1 sent, 2 returning, 3 a person''''s that is over, 4 rest'', ADD COLUMN `person` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''the asker is a person'', ADD COLUMN `after_mail` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''mail.id, the highest in the crafter''''s mailbox at the ask; a person''''s craft order alone, as the next two'', ADD COLUMN `mail` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT ''mail.id of the materials'', ADD COLUMN `extra` VARCHAR(1024) NOT NULL DEFAULT '''' COMMENT ''entry:units,... beyond the materials, or in state 4 what is still owed''', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;
