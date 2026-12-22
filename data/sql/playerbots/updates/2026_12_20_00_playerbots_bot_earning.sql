-- #########################################################
-- Playerbots - Bot earning (economy EC4, EarnFeed.cpp, EarnRecord.h)
-- One row per bot: its income record (EC.7), so a restart changes nobody's earning rate. record_copper and
-- record_minutes: the closed hours' copper received and online minutes, each weighed down by its age; window_copper
-- and window_ms: the open hour's copper and the milliseconds it has run. Written when an hour closes and at logout.
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_bot_earning` (
  `guid` int unsigned NOT NULL,
  `record_copper` float NOT NULL DEFAULT 0,
  `record_minutes` float NOT NULL DEFAULT 0,
  `window_copper` float NOT NULL DEFAULT 0,
  `window_ms` int unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
