-- Dungeons WD5b: the dungeon catalogue (DungeonCatalogRules.h). One row per Classic five-player dungeon and wing, keyed
-- by its dungeon finder id (LFGDungeons.dbc), which gives the name, map and level band; read once at startup. The run
-- minutes and wipes come from the plan's clear runs (0 = unmeasured), refreshed by later steps; offered only once the
-- dungeon's clear case passed. Reach per faction: 0 unknown, 1 walk, 2 finder.
CREATE TABLE IF NOT EXISTS `playerbots_dungeon_catalogue` (
  `id` INT UNSIGNED NOT NULL COMMENT 'LFGDungeons.dbc ID',
  `wing` VARCHAR(16) NOT NULL DEFAULT '' COMMENT 'the dungeon-clear driver''s wing token, empty where it needs none',
  `area_trigger` INT UNSIGNED NOT NULL COMMENT 'the entrance (areatrigger_teleport.ID)',
  `run_minutes` FLOAT NOT NULL DEFAULT 0 COMMENT 'one clear, 0 = unmeasured',
  `wipes_per_run` FLOAT NOT NULL DEFAULT 0 COMMENT 'wipes per clear',
  `reach_alliance` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 unknown, 1 walk, 2 finder',
  `reach_horde` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 unknown, 1 walk, 2 finder',
  `offered` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '1 once the clear case passed',
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

DELETE FROM `playerbots_dungeon_catalogue` WHERE `id` IN (1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32,
    34, 36, 38, 40, 163, 164, 165, 272, 273, 274, 276);
INSERT INTO `playerbots_dungeon_catalogue` (`id`, `wing`, `area_trigger`, `run_minutes`, `wipes_per_run`,
    `reach_alliance`, `reach_horde`, `offered`) VALUES
(4, '', 2230, 23, 0, 0, 0, 1),
(1, '', 228, 57, 0, 0, 0, 1),
(6, '', 78, 0, 0, 0, 0, 0),
(8, '', 145, 35, 0, 0, 0, 1),
(10, '', 257, 0, 0, 0, 0, 0),
(12, '', 101, 26, 0, 0, 0, 1),
(14, '', 324, 0, 1, 0, 0, 0),
(16, '', 244, 0, 0, 0, 0, 0),
(18, '', 45, 21, 0, 0, 0, 1),
(165, '', 614, 18, 0, 0, 0, 1),
(163, '', 612, 17, 0, 0, 0, 1),
(164, '', 610, 0, 1, 0, 0, 0),
(20, '', 442, 0, 0, 0, 0, 0),
(22, '', 286, 46, 0, 0, 0, 1),
(24, '', 924, 53, 0, 0, 0, 1),
(26, 'mara-orange', 3133, 35, 0, 0, 0, 1),
(272, 'mara-purple', 3134, 0, 0, 0, 0, 0),
(273, 'mara-pw', 3133, 47, 0, 0, 0, 1),
(28, '', 446, 0, 1, 0, 0, 0),
(30, 'brd-db', 1466, 0, 0, 0, 0, 0),
(276, 'brd-uc', 1466, 0, 0, 0, 0, 0),
(32, 'lbrs', 1468, 0, 0, 0, 0, 0),
(34, '', 3183, 0, 1, 0, 0, 0),
(36, '', 3186, 0, 0, 0, 0, 0),
(38, '', 3189, 0, 0, 0, 0, 0),
(2, '', 2567, 0, 1, 0, 0, 0),
(40, '', 2216, 64, 0, 0, 0, 1),
(274, '', 2214, 64, 0, 0, 0, 1);
