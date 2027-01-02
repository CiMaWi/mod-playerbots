-- Questing classic QC9: quests whose use or escort does not finish on lab8, each with its cause. 5096 and 11169 keep their
-- rows with the cause now known; 4245 and 10052 return.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (11169, 5096, 4245, 10052);
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(5096, 'ours', 'WQC waits for: prior_act; the banner is refused while the Command Tent 176210 within 20 yd stands; the tent must first be burnt with item 12814, which drops at the camp'),
(11169, 'ours', 'WQC waits for: kills_beside_item; a crocolisk counts only where the totem set down reaches it; bots set it down and kill 30 to 90 yd off: 2 of 10 credits in 20 minutes'),
(4245, 'ours', 'WQC waits for: escort_keeps_up; the scene is lost with the bot 95 yd behind the walking giver after its fights; why it falls behind is not traced'),
(10052, 'ours', 'WQC waits for: escort_giver_dies; the giver is killed on the way while the bot fights 22 yd off, and no second try follows');
