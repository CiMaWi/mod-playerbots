-- #########################################################
-- Playerbots - Encounters a person has cleared (living-world pve-development WPE21, EncounterBook.cpp)
-- playerbots_encounter_clears: one row per opened encounter: the DungeonEncounter id as credited at the first clear
-- (one id per difficulty; the row opens the encounter at all of them), its map and the time in Unix seconds.
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_encounter_clears` (
  `encounter` int unsigned NOT NULL,
  `map` int unsigned NOT NULL,
  `time` int unsigned NOT NULL,
  PRIMARY KEY (`encounter`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8;
