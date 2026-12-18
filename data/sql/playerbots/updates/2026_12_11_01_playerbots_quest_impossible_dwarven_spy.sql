-- Questing-4 (QU.11), the user 2026-12-11: The Dwarven Spy joins the quests the bots cannot finish today. On the world
-- run of 2026-12-10 26 bots took it and none finished it; quest coverage removes the row when it repairs the quest.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 8483;
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(8483, 'ours', 'questing, quest coverage input 2026-12-11: its item drops from a creature that is friendly until talked to; the field''s looks find no target (cause not traced)');
