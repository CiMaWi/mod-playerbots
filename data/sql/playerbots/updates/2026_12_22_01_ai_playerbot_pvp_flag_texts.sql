-- #########################################################
-- Playerbots - PvP flag command texts (chat "flag pvp")
-- Localized for all WotLK locales (koKR, frFR, deDE, zhCN,
-- zhTW, esES, esMX, ruRU)
-- Ids 30004-30005: after the block of 2026_10_25_01, away
-- from upstream's sequential ids.
-- #########################################################

DELETE FROM ai_playerbot_texts
WHERE name IN ('pvp_flag_switched_off', 'pvp_flag_waits_clear');

DELETE FROM ai_playerbot_texts_chance
WHERE name IN ('pvp_flag_switched_off', 'pvp_flag_waits_clear');

INSERT INTO `ai_playerbot_texts`
(`id`, `name`, `text`, `say_type`, `reply_type`,
 `text_loc1`, `text_loc2`, `text_loc3`, `text_loc4`,
 `text_loc5`, `text_loc6`, `text_loc7`, `text_loc8`)
VALUES
(30004, 'pvp_flag_switched_off', 'World PvP is off on this server.', 0, 0,
 '이 서버에서는 야외 PvP가 꺼져 있습니다.',
 'Le JcJ sauvage est désactivé sur ce serveur.',
 'Welt-PvP ist auf diesem Server ausgeschaltet.',
 '本服务器已关闭野外PvP。',
 '本伺服器已關閉野外PvP。',
 'El JcJ en el mundo está desactivado en este servidor.',
 'El JcJ en el mundo está desactivado en este servidor.',
 'Мировое PvP на этом сервере отключено.'),
(30005, 'pvp_flag_waits_clear', 'I will turn my PvP flag off once no enemy is near.', 0, 0,
 '근처에 적이 없으면 PvP 상태를 끄겠습니다.',
 'Je désactiverai mon mode JcJ dès qu''aucun ennemi ne sera proche.',
 'Ich schalte mein PvP aus, sobald kein Feind mehr in der Nähe ist.',
 '附近没有敌人时，我会关闭PvP状态。',
 '附近沒有敵人時，我會關閉PvP狀態。',
 'Desactivaré mi JcJ en cuanto no haya enemigos cerca.',
 'Desactivaré mi JcJ en cuanto no haya enemigos cerca.',
 'Я выключу режим PvP, как только рядом не будет врагов.');

INSERT INTO ai_playerbot_texts_chance (name, probability)
VALUES
('pvp_flag_switched_off', 100),
('pvp_flag_waits_clear', 100);
