-- Dungeons WD6a: the catalogue's way in per faction, from scenario wd-entrance (lab18, 2026-12-14): a bot at its
-- faction's nearest flight master sent to the dungeon, one case per entrance trigger. Reach 1 walk: the bot walked
-- through the portal (its DungeonRun enter walk row); 2 finder: the trip ended before the entrance (no route over the
-- travel graph, or no safe way through hostile land), so the faction is offered the dungeon finder (WD.15).
UPDATE `playerbots_dungeon_catalogue` SET `reach_alliance` = 1, `reach_horde` = 1
    WHERE `id` IN (1, 2, 16, 22, 24, 26, 30, 34, 38, 40, 272, 273, 274, 276);
UPDATE `playerbots_dungeon_catalogue` SET `reach_alliance` = 2, `reach_horde` = 2
    WHERE `id` IN (6, 8, 10, 20, 28, 32, 36);
UPDATE `playerbots_dungeon_catalogue` SET `reach_alliance` = 2, `reach_horde` = 1 WHERE `id` IN (4, 18, 163, 164, 165);
UPDATE `playerbots_dungeon_catalogue` SET `reach_alliance` = 1, `reach_horde` = 2 WHERE `id` IN (12, 14);
