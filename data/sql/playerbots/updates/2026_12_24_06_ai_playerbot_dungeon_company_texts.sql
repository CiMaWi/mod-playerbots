-- #########################################################
-- Playerbots - what a bot says that stays outside the dungeon
-- its company's person walked into (groups-3 GC9)
-- Localized for all WotLK locales (koKR, frFR, deDE, zhCN,
-- zhTW, esES, esMX, ruRU)
-- Ids 30070-30072: after the block of other plans, away
-- from upstream's sequential ids.
-- #########################################################

DELETE FROM ai_playerbot_texts
WHERE name IN ('dungeon_company_level', 'dungeon_company_no_way', 'dungeon_company_not_there');

DELETE FROM ai_playerbot_texts_chance
WHERE name IN ('dungeon_company_level', 'dungeon_company_no_way', 'dungeon_company_not_there');

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30070, 'dungeon_company_level', 'That one is not for my level. I''ll wait outside.', 0, 0,
 '거긴 제 레벨에 맞지 않아요. 밖에서 기다릴게요.',
 'Ce n''est pas de mon niveau. J''attends dehors.',
 'Das ist nichts für meine Stufe. Ich warte draußen.',
 '那里不适合我的等级。我在外面等。',
 '那裡不適合我的等級。我在外面等。',
 'Eso no es para mi nivel. Espero fuera.',
 'Eso no es para mi nivel. Espero afuera.',
 'Это не для моего уровня. Я подожду снаружи.'),
(30071, 'dungeon_company_no_way', 'I don''t find a way in there on foot. I''ll wait outside.', 0, 0,
 '걸어서 들어가는 길을 못 찾겠어요. 밖에서 기다릴게요.',
 'Je ne trouve pas de chemin à pied pour y entrer. J''attends dehors.',
 'Ich finde zu Fuß keinen Weg hinein. Ich warte draußen.',
 '我找不到走进去的路。我在外面等。',
 '我找不到走進去的路。我在外面等。',
 'No encuentro cómo entrar a pie. Espero fuera.',
 'No encuentro cómo entrar a pie. Espero afuera.',
 'Я не нахожу туда пешего пути. Я подожду снаружи.'),
(30072, 'dungeon_company_not_there', 'We can''t take that place on. I''ll wait outside.', 0, 0,
 '거긴 우리가 할 수 없어요. 밖에서 기다릴게요.',
 'Nous ne pouvons pas nous attaquer à cet endroit. J''attends dehors.',
 'Dort können wir nicht antreten. Ich warte draußen.',
 '那个地方我们应付不了。我在外面等。',
 '那個地方我們應付不了。我在外面等。',
 'No podemos con ese lugar. Espero fuera.',
 'No podemos con ese lugar. Espero afuera.',
 'Нам это место не по силам. Я подожду снаружи.');

INSERT INTO ai_playerbot_texts_chance (name, probability)
VALUES
('dungeon_company_level', 100),
('dungeon_company_no_way', 100),
('dungeon_company_not_there', 100);
