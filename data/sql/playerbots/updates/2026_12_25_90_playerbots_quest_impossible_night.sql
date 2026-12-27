-- Quest coverage WQC16: three quests that no bot can finish.
-- The step that teaches the act deletes the quest's row.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (8867, 9433, 11470);
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(8867, 'ours', 'The bot does not buy the fireworks and set them off'),
(9433, 'ours', 'The bot cannot steer the creature its item calls'),
(11470, 'ours', 'The bot cannot steer the creature its item calls');
