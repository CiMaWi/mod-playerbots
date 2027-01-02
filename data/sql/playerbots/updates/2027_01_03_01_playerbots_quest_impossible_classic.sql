-- Questing classic, review of batch B. 8921 leaves the list: on lab8 bots bought its three traded goods at the auction
-- house (trade-q8921) and gathered the last of its ash to a complete quest (3 of 3).
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 8921;
-- 1149 stays; since QC10 its order is taken, but the nearest graph node lies 127 yd below its area trigger.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 1149;
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(1149, 'ours', 'WQC waits for: leap; area trigger 246 hangs beside a mesa, 127 yd above the canyon floor where the order leads; no walk reaches it (refused:no_walk, 3 of 3)');
