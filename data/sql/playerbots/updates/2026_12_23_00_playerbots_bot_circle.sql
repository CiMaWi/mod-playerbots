-- #########################################################
-- Playerbots - Who knew whom before they set out (living-conversation LC20d, BotCircleMgr.cpp, BotCircleRules.h)
-- playerbots_bot_circle: one row per bot that is in a circle: the circle's id, which its members share and which is
-- also the shared_id of the statements they hold together (playerbots_bot_background), and its kind (0 siblings,
-- 1 cousins, 2 couple, 3 friends, 4 rivals), the same in every row of a circle.
-- A deleted bot's row goes with BotStores::Delete (BotStores.h), a bot left alone loses its row (BotCircleMgr.cpp).
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_bot_circle` (
  `guid` int unsigned NOT NULL,
  `circle_id` int unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8;
