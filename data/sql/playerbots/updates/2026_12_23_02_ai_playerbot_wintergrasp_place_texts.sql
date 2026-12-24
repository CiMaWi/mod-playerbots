-- #########################################################
-- Playerbots - Wintergrasp's places in raid chat
-- (battlegrounds VB28). Localized for all WotLK locales
-- (koKR, frFR, deDE, zhCN, zhTW, esES, esMX, ruRU).
-- Ids 30060-30065: after 2026_12_23_01.
-- #########################################################

DELETE FROM `ai_playerbot_texts` WHERE `name` IN
 ('wg_place_ne_workshop', 'wg_place_nw_workshop', 'wg_place_se_workshop', 'wg_place_sw_workshop',
  'wg_place_front_gate', 'wg_place_fortress');

DELETE FROM `ai_playerbot_texts_chance` WHERE `name` IN
 ('wg_place_ne_workshop', 'wg_place_nw_workshop', 'wg_place_se_workshop', 'wg_place_sw_workshop',
  'wg_place_front_gate', 'wg_place_fortress');

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30060, 'wg_place_ne_workshop', 'north-east workshop', 0, 0,
 '북동쪽 작업장', 'atelier nord-est', 'nordöstliche Werkstatt', '东北车间',
 '東北工坊', 'taller noreste', 'taller noreste', 'северо-восточная мастерская'),
(30061, 'wg_place_nw_workshop', 'north-west workshop', 0, 0,
 '북서쪽 작업장', 'atelier nord-ouest', 'nordwestliche Werkstatt', '西北车间',
 '西北工坊', 'taller noroeste', 'taller noroeste', 'северо-западная мастерская'),
(30062, 'wg_place_se_workshop', 'south-east workshop', 0, 0,
 '남동쪽 작업장', 'atelier sud-est', 'südöstliche Werkstatt', '东南车间',
 '東南工坊', 'taller sureste', 'taller sureste', 'юго-восточная мастерская'),
(30063, 'wg_place_sw_workshop', 'south-west workshop', 0, 0,
 '남서쪽 작업장', 'atelier sud-ouest', 'südwestliche Werkstatt', '西南车间',
 '西南工坊', 'taller suroeste', 'taller suroeste', 'юго-западная мастерская'),
(30064, 'wg_place_front_gate', 'front gate', 0, 0,
 '정문', 'porte principale', 'Haupttor', '正门',
 '正門', 'puerta principal', 'puerta principal', 'главные ворота'),
(30065, 'wg_place_fortress', 'fortress', 0, 0,
 '요새', 'forteresse', 'Festung', '要塞',
 '要塞', 'fortaleza', 'fortaleza', 'крепость');

INSERT INTO `ai_playerbot_texts_chance` (`name`, `probability`)
VALUES
('wg_place_ne_workshop', 100),
('wg_place_nw_workshop', 100),
('wg_place_se_workshop', 100),
('wg_place_sw_workshop', 100),
('wg_place_front_gate', 100),
('wg_place_fortress', 100);
