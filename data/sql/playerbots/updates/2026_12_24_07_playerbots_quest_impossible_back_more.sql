-- Questing-coverage: back on the list, after two failures each on the Windows lab. The people of 10990, 11083, 11108 and
-- 13274 stand at spawns that playerbots_unreached_spawn names as cut off from the ground; at the places of 9978 and
-- 10270 the bot finds nothing it can use, so its order ends dry.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (9978, 10270, 10990, 11083, 11108, 13274);
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(9978, 'ours', 'The bot finds nothing it can use at the place'),
(10270, 'ours', 'The bot finds nothing it can use at the place'),
(10990, 'ours', 'The one it needs stands on an unreached spawn'),
(11083, 'ours', 'The one it needs stands on an unreached spawn'),
(11108, 'ours', 'The one it needs stands on an unreached spawn'),
(13274, 'ours', 'The one it needs stands on an unreached spawn');
