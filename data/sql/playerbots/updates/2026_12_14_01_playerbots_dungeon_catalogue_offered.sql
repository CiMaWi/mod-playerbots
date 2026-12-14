-- Dungeons WD16: offer every dungeon a wd-clear run completed once (WD.14). Seven rows: 14, 164, 20, 272, 28, 32, 38.
-- run_minutes is the minutes of the completed run (the loader leaves out an offered row with none); wipes_per_run is 0
-- as in every offered row (WD2b's one wipe on 14, 164 and 28 was a first run; the completed runs show none).
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 69, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 14;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 20, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 164;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 27, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 20;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 41, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 272;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 72, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 28;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 48, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 32;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 27, `wipes_per_run` = 0, `offered` = 1 WHERE `id` = 38;
