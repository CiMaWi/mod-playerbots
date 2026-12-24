-- PvE development WPE32: a raiding guild's message of the day for its next raid (GuildBook.cpp, NoticeOf). One row per
-- name, so the text is the same at each look; at most 128 characters with the place's name.
DELETE FROM ai_playerbot_texts WHERE name IN ('guild_meeting_raid');

DELETE FROM ai_playerbot_texts_chance WHERE name IN ('guild_meeting_raid');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2144, 'guild_meeting_raid', 'Raid on %month/%day at %time server time. Meet in %place, bring food and potions.', 0, 0, '공격대: %month월 %day일 %time(서버 시간). %place에서 모입니다. 음식과 물약을 챙겨 오세요.', 'Raid le %day/%month à %time (heure du serveur). Rendez-vous : %place, apportez nourriture et potions.', 'Schlachtzug am %day.%month. um %time Uhr (Serverzeit). Treffpunkt: %place, bringt Essen und Tränke mit.', '团队活动：%month月%day日%time（服务器时间），在%place集合，请带好食物和药水。', '團隊活動：%month月%day日%time（伺服器時間），在%place集合，請帶好食物和藥水。', 'Banda el %day/%month a las %time (hora del servidor). Quedamos en %place, traed comida y pociones.', 'Banda el %day/%month a las %time (hora del servidor). Nos vemos en %place, traigan comida y pociones.', 'Рейд %day.%month в %time (серверное время). Сбор: %place, берите еду и зелья.');
