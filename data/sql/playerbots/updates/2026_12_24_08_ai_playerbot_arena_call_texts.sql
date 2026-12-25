-- #########################################################
-- Playerbots - what a bot tells a person in its arena team (arena team play VA10)
-- Localized for all WotLK locales (koKR, frFR, deDE, zhCN,
-- zhTW, esES, esMX, ruRU). %name is filled in.
-- Ids 30080-30086: away from upstream's sequential ids.
-- #########################################################

DELETE FROM `ai_playerbot_texts` WHERE `name` IN
 ('arena_call_push',
  'arena_call_target',
  'arena_call_help',
  'arena_call_help_me',
  'arena_call_careful');

DELETE FROM `ai_playerbot_texts_chance` WHERE `name` IN
 ('arena_call_push',
  'arena_call_target',
  'arena_call_help',
  'arena_call_help_me',
  'arena_call_careful');

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30080, 'arena_call_push', 'now, all on %name', 0, 0,
 '지금, 모두 %name 공격', 'maintenant, tous sur %name', 'jetzt, alle auf %name', '现在,全打%name',
 '現在,全打%name', 'ahora, todos a %name', 'ahora, todos a %name', 'сейчас, все на %name'),
(30081, 'arena_call_push', '%name is almost down, go', 0, 0,
 '%name 거의 죽었어요, 가요', '%name est presque mort, allez', '%name fällt gleich, los', '%name快死了,上',
 '%name快死了,上', '%name está casi muerto, vamos', '%name está casi muerto, vamos', '%name почти готов, давай'),
(30082, 'arena_call_target', 'on %name', 0, 0,
 '%name 공격', 'sur %name', 'auf %name', '打%name',
 '打%name', 'a %name', 'a %name', 'бьём %name'),
(30083, 'arena_call_target', 'switching to %name', 0, 0,
 '%name 쪽으로 바꿔요', 'je passe sur %name', 'wechsle auf %name', '转火%name',
 '轉火%name', 'cambio a %name', 'cambio a %name', 'перехожу на %name'),
(30084, 'arena_call_help', 'help %name', 0, 0,
 '%name 도와줘요', 'aidez %name', 'helft %name', '救%name',
 '救%name', 'ayuda a %name', 'ayuda a %name', 'помогите %name'),
(30085, 'arena_call_help_me', 'help me', 0, 0,
 '도와줘요', 'aidez-moi', 'helft mir', '救我',
 '救我', 'ayuda', 'ayuda', 'помогите мне'),
(30086, 'arena_call_careful', '%name, careful, get back', 0, 0,
 '%name, 조심해요, 물러나요', '%name, attention, recule', '%name, Vorsicht, komm zurück', '%name小心,退回来',
 '%name小心,退回來', '%name, cuidado, vuelve atrás', '%name, cuidado, vuelve atrás', '%name, осторожно, отойди');

INSERT INTO `ai_playerbot_texts_chance` (`name`, `probability`)
VALUES
('arena_call_push', 100),
('arena_call_target', 100),
('arena_call_help', 100),
('arena_call_help_me', 100),
('arena_call_careful', 100);
