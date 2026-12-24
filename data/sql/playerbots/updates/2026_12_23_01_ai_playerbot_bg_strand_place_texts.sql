-- #########################################################
-- Playerbots - Strand of the Ancients' places in battleground
-- chat (battlegrounds VB25). Localized for all WotLK locales
-- (koKR, frFR, deDE, zhCN, zhTW, esES, esMX, ruRU).
-- Ids 30054-30059: after 2026_12_23_00.
-- #########################################################

DELETE FROM `ai_playerbot_texts` WHERE `name` IN
 ('bg_place_green_gate', 'bg_place_blue_gate', 'bg_place_purple_gate', 'bg_place_red_gate',
  'bg_place_yellow_gate', 'bg_place_relic');

DELETE FROM `ai_playerbot_texts_chance` WHERE `name` IN
 ('bg_place_green_gate', 'bg_place_blue_gate', 'bg_place_purple_gate', 'bg_place_red_gate',
  'bg_place_yellow_gate', 'bg_place_relic');

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30054, 'bg_place_green_gate', 'green gate', 0, 0,
 '녹색 문', 'porte verte', 'grünes Tor', '绿色大门',
 '綠色大門', 'puerta verde', 'puerta verde', 'зелёные ворота'),
(30055, 'bg_place_blue_gate', 'blue gate', 0, 0,
 '푸른 문', 'porte bleue', 'blaues Tor', '蓝色大门',
 '藍色大門', 'puerta azul', 'puerta azul', 'синие ворота'),
(30056, 'bg_place_purple_gate', 'purple gate', 0, 0,
 '보라색 문', 'porte violette', 'violettes Tor', '紫色大门',
 '紫色大門', 'puerta morada', 'puerta morada', 'пурпурные ворота'),
(30057, 'bg_place_red_gate', 'red gate', 0, 0,
 '붉은 문', 'porte rouge', 'rotes Tor', '红色大门',
 '紅色大門', 'puerta roja', 'puerta roja', 'красные ворота'),
(30058, 'bg_place_yellow_gate', 'yellow gate', 0, 0,
 '노란 문', 'porte jaune', 'gelbes Tor', '黄色大门',
 '黃色大門', 'puerta amarilla', 'puerta amarilla', 'жёлтые ворота'),
(30059, 'bg_place_relic', 'relic', 0, 0,
 '유물', 'relique', 'Relikt', '圣物',
 '聖物', 'reliquia', 'reliquia', 'реликвия');

INSERT INTO `ai_playerbot_texts_chance` (`name`, `probability`)
VALUES
('bg_place_green_gate', 100),
('bg_place_blue_gate', 100),
('bg_place_purple_gate', 100),
('bg_place_red_gate', 100),
('bg_place_yellow_gate', 100),
('bg_place_relic', 100);
