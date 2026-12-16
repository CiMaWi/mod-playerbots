-- Dungeons WD31: offer the two not-offered rows up to level 40 whose every section passed in one reading of the
-- section matrix (WD.34; lab18, scenario wd-sections, session scn-261215010440): 6 (map 36, seven sections) and
-- 16 (map 47, six sections). run_minutes is the sum of the passed sections' minutes in that reading (each leader's
-- start row to its section row, the last section to its party's leave); wipes_per_run is 0 (no section wiped).
-- Blackfathom Deeps (10) passed too and stays not offered until water movement (WD.14).
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 46, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 6;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 48, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 16;
