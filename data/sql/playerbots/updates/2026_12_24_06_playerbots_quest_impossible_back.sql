-- Questing-coverage: back on the list. The bot buys the armor kits this quest wants and puts them on its own gear, so
-- the quest never completes on a planner's order.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 2848;
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(2848, 'ours', 'The bot uses up the items the quest wants (item buffs)');
