-- #########################################################
-- Playerbots - Bot arena teams (arena-ladder VL4, BotArenaTeams.cpp)
-- playerbots_arena_team: what a team is for: 1 the ladder (rotates between servers, answers the players' queues),
-- 2 a team living in the world. A team without a row is none of the bots' own. Filled once at the first start.
-- playerbots_bot_arena: what the partner rule knows of a bot while it is offline: its spec as the match records name
-- it, and its losses in its team since it joined.
-- #########################################################

CREATE TABLE IF NOT EXISTS `playerbots_arena_team` (
  `team_id` int unsigned NOT NULL,
  `type` tinyint unsigned NOT NULL,
  `purpose` tinyint unsigned NOT NULL,
  PRIMARY KEY (`team_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `playerbots_bot_arena` (
  `guid` int unsigned NOT NULL,
  `spec` varchar(24) NOT NULL DEFAULT '',
  `team_id` int unsigned NOT NULL DEFAULT 0,
  `loss_streak` smallint unsigned NOT NULL DEFAULT 0,
  `losses` smallint unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
