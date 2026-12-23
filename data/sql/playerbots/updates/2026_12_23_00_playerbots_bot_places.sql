-- #########################################################
-- Playerbots - Bot places (economy EC36b, PlaceFeed.cpp, PlaceMemoryText.h)
-- One row per greedy bot: its memory of the places it gathered and farmed at (EC.24), so a restart does not take it.
-- places: at most 8 entries <zone>:<way>:<creature>:<minutes>:<coins>:<copper>:<units>:<settled>:<found>:<last>;
-- waiting: at most 64 unsold lots <zone>:<way>:<creature>:<item>:<units>:<weight>:<taken>; oldest first
-- (way 0 herbalism, 1 mining, 2 creatures; times in the bot's played minutes). Written when a session ends and
-- when goods of a place are sold or used.
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_bot_places` (
  `guid` int unsigned NOT NULL,
  `places` text NOT NULL,
  `waiting` text NOT NULL,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
