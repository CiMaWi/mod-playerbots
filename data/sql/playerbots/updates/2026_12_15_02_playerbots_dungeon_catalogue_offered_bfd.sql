-- Dungeons WD26-ii (DECISIONS WD.37): offer Blackfathom Deeps (row 10, map 48), whose every section passed in the
-- WD31 reading of the section matrix (lab18, session scn-261215010440); replaces WD.14's exclusion. run_minutes is
-- the sum of the passed sections' minutes in that reading (each leader's start row to its section row, the last
-- section to its party's leave); wipes_per_run is 0 (no section wiped).
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 60, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 10;
