-- All outfits of a bot, and each of its strategy lists, share one value: 255 characters were too few, and a longer value
-- made the whole save fail.
ALTER TABLE `playerbots_db_store`
    MODIFY COLUMN `value` TEXT DEFAULT NULL;
