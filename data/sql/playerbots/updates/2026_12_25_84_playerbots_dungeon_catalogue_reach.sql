-- Pathing-2 PB42c: the catalogue's way in per faction on the graph of pathing-2, from scenario wd-entrance (lab6,
-- 2026-12-25): a lone bot, not fighting, walked in through the portal. Two entrances whose travel link was missing
-- turn to 1 walk for both factions. Three more were walked too but stay 2 finder: an invisible model barrier stands
-- between the floor and their gathering place (the trigger's centre), where a walking party would gather.
UPDATE `playerbots_dungeon_catalogue` SET `reach_alliance` = 1, `reach_horde` = 1 WHERE `id` IN (8, 32);
UPDATE `playerbots_dungeon_catalogue` SET `reach_alliance` = 2, `reach_horde` = 2 WHERE `id` IN (6, 20, 36);
