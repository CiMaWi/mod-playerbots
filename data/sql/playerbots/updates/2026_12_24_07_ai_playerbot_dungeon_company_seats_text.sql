-- #########################################################
-- Playerbots - what the asker says when nobody takes the open
-- seats of the dungeon its company's person named (groups-3
-- GC10)
-- Localized for all WotLK locales (koKR, frFR, deDE, zhCN,
-- zhTW, esES, esMX, ruRU)
-- Id 30073: after 2026_12_24_06's.
-- #########################################################

DELETE FROM ai_playerbot_texts WHERE name = 'dungeon_company_seats';

DELETE FROM ai_playerbot_texts_chance WHERE name = 'dungeon_company_seats';

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30073, 'dungeon_company_seats', 'I can''t find anyone else for it. We can go in as we are, your call.', 0, 0,
 '더 갈 사람을 못 찾겠어요. 이대로 들어가도 돼요. 결정해 주세요.',
 'Je ne trouve personne d''autre. On peut y aller comme ça, à toi de voir.',
 'Ich finde sonst niemanden dafür. Wir können so hineingehen, du entscheidest.',
 '我找不到其他人了。我们可以就这样进去，你来决定。',
 '我找不到其他人了。我們可以就這樣進去，你來決定。',
 'No encuentro a nadie más. Podemos entrar así, tú decides.',
 'No encuentro a nadie más. Podemos entrar así, tú decides.',
 'Больше никого не нахожу. Можем идти и так, решать тебе.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES ('dungeon_company_seats', 100);
