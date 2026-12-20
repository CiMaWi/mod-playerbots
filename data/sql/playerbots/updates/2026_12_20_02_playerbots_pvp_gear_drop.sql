-- #########################################################
-- Playerbots - the old per-match PvP gear path is gone (loadouts WLO8)
-- A bot's PvP set is real items in its loadout store (playerbots_loadout_store, set 1), worn by the loadout swap.
-- playerbots_pvp_worn (the items created and displaced for a match) and playerbots_pvp_loadout (the ladder's stored
-- loadouts; the loadout is memory only now) have no reader or writer. Rows of playerbots_pvp_worn exist only after a
-- stop during a match; no item is deleted here: a leftover created PvP item is worn or sold like any other item.
-- #########################################################

DROP TABLE IF EXISTS `playerbots_pvp_worn`;
DROP TABLE IF EXISTS `playerbots_pvp_loadout`;
