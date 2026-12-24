-- Guilds WGU3a: a bot guild's message of the day for its next meeting (GuildBook.cpp, NoticeOf). One row per name, so
-- the text is the same at each look; at most 128 characters with the place's name, which the core's column holds.
DELETE FROM ai_playerbot_texts WHERE name IN ('guild_meeting_dungeon_run');

DELETE FROM ai_playerbot_texts_chance WHERE name IN ('guild_meeting_dungeon_run');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2130, 'guild_meeting_dungeon_run', 'Dungeon run on %month/%day at %time server time. Meet in %place, we go in parties of five.', 0, 0, '던전 탐험: %month월 %day일 %time(서버 시간). %place에서 모여 5인 파티로 출발합니다.', 'Sortie donjon le %day/%month à %time (heure du serveur). Rendez-vous : %place, départ par groupes de cinq.', 'Dungeonlauf am %day.%month. um %time Uhr (Serverzeit). Treffpunkt: %place, los geht es in Fünfergruppen.', '地下城活动：%month月%day日%time（服务器时间），在%place集合，五人一队出发。', '地城活動：%month月%day日%time（伺服器時間），在%place集合，五人一隊出發。', 'Mazmorras el %day/%month a las %time (hora del servidor). Quedamos en %place y salimos en grupos de cinco.', 'Calabozos el %day/%month a las %time (hora del servidor). Nos vemos en %place y salimos en grupos de cinco.', 'Подземелья %day.%month в %time (серверное время). Сбор: %place, идём группами по пять человек.');
