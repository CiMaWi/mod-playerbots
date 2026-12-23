-- Ebon Hold (map 0), the two pads between its levels (class combat 2 KD4a). Each pad carries whoever stands on it: the
-- lower one (object 191538) to the runeforges' level, the upper one (191539) down again. The graph gets both as portal
-- object links, the upper landing and a node before the upper pad, and the probed walks that join them. Nothing where
-- the graph lacks Ebon Hold's nodes. The next graph round holds the same from the hub's
-- config/nav/places/kd4a-ebon-hold-pads.json and replaces these rows.
SET @landing := (SELECT `id` FROM `playerbots_travelnode` WHERE `name` = 'Ebon Hold upper landing' LIMIT 1);
SET @pad := (SELECT `id` FROM `playerbots_travelnode` WHERE `name` = 'Ebon Hold upper pad' LIMIT 1);
DELETE FROM `playerbots_travelnode_path` WHERE `node_id` IN (@landing, @pad) OR `to_node_id` IN (@landing, @pad);
DELETE FROM `playerbots_travelnode_link` WHERE `node_id` IN (@landing, @pad) OR `to_node_id` IN (@landing, @pad);
DELETE FROM `playerbots_travelnode` WHERE `id` IN (@landing, @pad);

SET @hall := (SELECT `id` FROM `playerbots_travelnode` WHERE `map_id` = 0 AND ABS(`x` - 2402.6) < 2 AND ABS(`y` + 5633.3) < 2 AND ABS(`z` - 377) < 2 LIMIT 1);
SET @deck := (SELECT `id` FROM `playerbots_travelnode` WHERE `map_id` = 0 AND ABS(`x` - 2397.4) < 2 AND ABS(`y` + 5581.1) < 2 AND ABS(`z` - 420.6) < 2 LIMIT 1);
SET @south := (SELECT `id` FROM `playerbots_travelnode` WHERE `map_id` = 0 AND ABS(`x` - 2448) < 2 AND ABS(`y` + 5655.8) < 2 AND ABS(`z` - 420.6) < 2 LIMIT 1);
SET @have := @hall IS NOT NULL AND @deck IS NOT NULL AND @south IS NOT NULL;
SET @landing := (SELECT MAX(`id`) + 1 FROM `playerbots_travelnode`);
SET @pad := @landing + 1;

INSERT INTO `playerbots_travelnode` (`id`, `name`, `map_id`, `x`, `y`, `z`, `linked`, `outdoor`, `kind`)
SELECT @landing, 'Ebon Hold upper landing', 0, 2418.7, -5621.4, 420.6, 1, 0, 'old' FROM DUAL WHERE @have
UNION ALL SELECT @pad, 'Ebon Hold upper pad', 0, 2392.8, -5633.8, 420.9, 1, 0, 'old' FROM DUAL WHERE @have;

INSERT INTO `playerbots_travelnode_link` (`node_id`, `to_node_id`, `type`, `object`, `distance`, `swim_distance`, `extra_cost`, `calculated`)
SELECT @hall, @landing, 6, 191538, 0.1, 0, 3, 1 FROM DUAL WHERE @have
UNION ALL SELECT @pad, @hall, 6, 191539, 0.1, 0, 3, 1 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 1, 0, 46.0, 0, 0, 1 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 1, 0, 45.2, 0, 0, 1 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 1, 0, 29.2, 0, 0, 1 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 1, 0, 65.6, 0, 0, 1 FROM DUAL WHERE @have;

INSERT INTO `playerbots_travelnode_path` (`node_id`, `to_node_id`, `nr`, `map_id`, `x`, `y`, `z`)
SELECT @hall, @landing, 0, 0, 2402.6, -5633.3, 377 FROM DUAL WHERE @have
UNION ALL SELECT @hall, @landing, 1, 0, 2418.7, -5621.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @pad, @hall, 0, 0, 2392.8, -5633.8, 420.9 FROM DUAL WHERE @have
UNION ALL SELECT @pad, @hall, 1, 0, 2402.6, -5633.3, 377 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 0, 0, 2418.7, -5621.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 1, 0, 2417.5, -5617.9, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 2, 0, 2416.4, -5614.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 3, 0, 2415.2, -5610.9, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 4, 0, 2414.0, -5607.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 5, 0, 2412.5, -5604.1, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 6, 0, 2410.9, -5600.9, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 7, 0, 2409.3, -5597.6, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 8, 0, 2407.7, -5595.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 9, 0, 2406.1, -5592.5, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 10, 0, 2404.4, -5590.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 11, 0, 2402.8, -5587.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 12, 0, 2401.0, -5585.3, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 13, 0, 2399.2, -5583.2, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @deck, 14, 0, 2397.4, -5581.1, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 0, 0, 2418.7, -5621.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 1, 0, 2421.3, -5624.3, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 2, 0, 2423.8, -5627.2, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 3, 0, 2426.4, -5630.1, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 4, 0, 2429.0, -5633.1, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 5, 0, 2431.5, -5636.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 6, 0, 2434.1, -5638.9, 421.0 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 7, 0, 2436.4, -5641.7, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 8, 0, 2438.7, -5644.5, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 9, 0, 2441.1, -5647.3, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 10, 0, 2443.4, -5650.2, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 11, 0, 2445.7, -5653.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @south, 12, 0, 2448.0, -5655.8, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 0, 0, 2418.7, -5621.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 1, 0, 2415.3, -5623.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 2, 0, 2411.9, -5625.4, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 3, 0, 2408.6, -5627.4, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 4, 0, 2405.2, -5629.4, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 5, 0, 2401.8, -5631.4, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 6, 0, 2398.4, -5633.4, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @landing, @pad, 7, 0, 2392.8, -5633.8, 420.9 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 0, 0, 2397.4, -5581.1, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 1, 0, 2399.2, -5583.2, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 2, 0, 2401.0, -5585.3, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 3, 0, 2402.8, -5587.4, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 4, 0, 2404.4, -5590.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 5, 0, 2406.1, -5592.5, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 6, 0, 2407.7, -5595.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 7, 0, 2406.8, -5598.3, 421.4 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 8, 0, 2406.6, -5599.8, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 9, 0, 2406.6, -5602.9, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 10, 0, 2406.6, -5606.0, 420.6 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 11, 0, 2406.6, -5609.1, 421.7 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 12, 0, 2409.5, -5611.0, 421.8 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 13, 0, 2409.9, -5613.2, 421.8 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 14, 0, 2410.3, -5615.3, 421.8 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 15, 0, 2408.5, -5618.5, 421.5 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 16, 0, 2405.9, -5621.1, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 17, 0, 2403.3, -5623.6, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 18, 0, 2400.6, -5626.2, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 19, 0, 2398.0, -5628.7, 420.7 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 20, 0, 2395.4, -5631.2, 420.8 FROM DUAL WHERE @have
UNION ALL SELECT @deck, @pad, 21, 0, 2392.8, -5633.8, 420.9 FROM DUAL WHERE @have;
