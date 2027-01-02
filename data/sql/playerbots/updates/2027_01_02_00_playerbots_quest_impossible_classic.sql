-- Questing classic QC7: the list of impossible quests follows what bots did and cannot do.
-- Done by a bot's own play on lab8 (one pass each): 1957, 5219, 5229, 5804, 6981, 10879. They leave the list.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (1957, 5219, 5229, 5804, 6981, 10879);
-- Bots handed these in only with items they held from before (world logs of lab30). They ask for items alone, so the
-- cause is `items`: still listed, open to a bot that holds the items.
UPDATE `playerbots_quest_impossible` SET `Cause` = 'items' WHERE `Quest` IN (338, 339, 340, 341, 342, 1858, 6543, 14100,
    14111);
-- Seen not to work: 1149's area trigger is in no quest node row; 48's one object is not reached by any walk.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (48, 1149);
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(48, 'ours', 'WQC waits for: walk_to_object; the walk to object 759 ends about 4.3 yd from it, outside the 3.96 yd it may stand at, so it is refused'),
(1149, 'ours', 'WQC waits for: area_trigger_node; no quest node row holds area trigger 246 (order refused), leap untested');
