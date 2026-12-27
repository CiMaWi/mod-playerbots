-- Questing coverage: on the list. The item that opens the quest holds wands now read as the quest's own, but each use
-- takes another item that only creatures drop and no quest field names, so nothing makes the bot fetch it.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 10566;
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(10566, 'ours', 'The bot does not fetch the item its wands use up');
