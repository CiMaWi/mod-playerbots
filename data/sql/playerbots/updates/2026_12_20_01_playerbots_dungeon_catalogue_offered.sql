-- Dungeons WD25-iii (DECISIONS WD.30, WD.34, WD.14): offer the five rows 41-60 whose every section passed in the
-- WD25 exit reading of the section matrix (lab18, session scn-261220085158, three parties per section side by side;
-- a section passes when a party passes it, WD.14: no success rate is asked for). Ids checked against the catalogue
-- and areatrigger_teleport: 30 Blackrock Depths prison (brd-db, trigger 1466), 276 Blackrock Depths upper city
-- (brd-uc, 1466), 34 Dire Maul east (3183), 36 Dire Maul west (3186), 2 Scholomance (2567). run_minutes is the sum of
-- the passed sections' minutes in that reading (per section the median of its passing leaders' start row to section
-- row, the last section to its party's leave); wipes_per_run is 0 as row 10's offer (2026_12_15_02).
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 107, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 30;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 76, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 276;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 71, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 34;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 72, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 36;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 162, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 2;
