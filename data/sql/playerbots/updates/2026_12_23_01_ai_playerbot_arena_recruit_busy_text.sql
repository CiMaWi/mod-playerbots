-- #########################################################
-- Playerbots - A bot declines a real player's arena team invite while its own bot team plays (ArenaRecruit.cpp)
-- Localized for all WotLK locales (koKR, frFR, deDE, zhCN,
-- zhTW, esES, esMX, ruRU)
-- #########################################################

DELETE FROM ai_playerbot_texts WHERE name = 'arena_team_recruit_busy';

DELETE FROM ai_playerbot_texts_chance WHERE name = 'arena_team_recruit_busy';

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30006, 'arena_team_recruit_busy', 'My team is in the middle of a match. Ask me again afterwards.', 0, 0,
'우리 팀이 지금 경기 중이에요. 끝나면 다시 물어봐 주세요.',
'Mon équipe est en plein match. Redemandez-moi après.',
'Mein Team steckt gerade mitten in einem Kampf. Frag mich danach noch einmal.',
'我的队伍正在比赛中。结束后再来问我吧。',
'我的隊伍正在比賽中。結束後再來問我吧。',
'Mi equipo está en pleno combate. Pregúntame de nuevo después.',
'Mi equipo está en pleno combate. Pregúntame de nuevo después.',
'Моя команда сейчас на матче. Спросите меня ещё раз после него.');

INSERT INTO ai_playerbot_texts_chance (name, probability)
VALUES
('arena_team_recruit_busy', 100);
