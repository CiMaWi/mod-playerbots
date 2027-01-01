-- The catalogue's run lengths are the measured ones (dungeons-5 DN10, D1): run_minutes is the median minutes of all
-- ended runs (done or not), wipes_per_run the wipe rows per ended run, over the world session
-- lab30-20261230-132721 (session A).
-- Query: node tools/lab-tests/dungeon-figures.js --sessions lab30-20261230-132721 (tools/lab-tests/dungeon-figures.js).
-- RUN_QUERY: select 'R|' || id || '|' || src || '|' || amount from event where type = 'DungeonRun'
--   and (src like 'end %' or src like 'wipe %')   (minutes = amount % 100000, no restore echoes)
-- Rule: a dungeon with 5 or more ended runs in A whose stored run_minutes is off by more than a quarter of the stored
-- value gets its measured median and wipes per run. Dungeons with fewer runs, or within a quarter, keep their figures.
-- Not updated: id 22 (Uldaman, 35 against stored 46: 24 %, within a quarter); id 189's wings 18/163/164/165 (all within
-- a quarter); map 349's wings 26/272/273 (10 runs, measured 56 against stored 35/41/47; the query cannot split the
-- wings, so they keep their figures); id 28 (3 runs).
-- `offered` is not touched. Hand-written from the query's output, not with --update (that header is fixed to WE11).

UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 49, `wipes_per_run` = 0.18 WHERE `id` = 6;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 58, `wipes_per_run` = 0.00 WHERE `id` = 1;
UPDATE `playerbots_dungeon_catalogue` SET `run_minutes` = 48, `wipes_per_run` = 0.00 WHERE `id` = 20;
