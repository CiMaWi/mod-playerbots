-- #########################################################
-- Playerbots - Loadout store (loadouts WLO4, LoadoutStore.cpp)
-- One row per stored item: an equipped item a random bot took off into its store (set_no, equipment slot 0-18).
-- The item keeps its item_instance row (owner_guid = the bot) and has no character_inventory row while it is stored;
-- the bot's delete removes both (BotStores::Delete, Player::DeleteFromDB).
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_loadout_store` (
  `guid` int unsigned NOT NULL COMMENT 'the bot (characters.guid)',
  `set_no` tinyint unsigned NOT NULL COMMENT 'the stored set',
  `slot` tinyint unsigned NOT NULL COMMENT 'the equipment slot it came from and returns to (0-18)',
  `item_guid` int unsigned NOT NULL COMMENT 'item_instance.guid',
  PRIMARY KEY (`guid`, `set_no`, `slot`),
  UNIQUE KEY `item_guid` (`item_guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
