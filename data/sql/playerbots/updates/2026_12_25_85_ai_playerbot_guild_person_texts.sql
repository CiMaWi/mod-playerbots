-- Guilds WGU6b: a random bot's plain answer to a person's guild invitation or charter while no model words it
DELETE FROM ai_playerbot_texts WHERE name IN ('guild_person_join', 'guild_person_stranger');
DELETE FROM ai_playerbot_texts_chance WHERE name IN ('guild_person_join', 'guild_person_stranger');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2970, 'guild_person_join', 'Sure, count me in!', 0, 0, '좋아, 나도 끼워 줘!', 'Bien sûr, comptez sur moi !', 'Klar, ich bin dabei!', '好啊，算我一个！', '好啊，算我一個！', '¡Claro, cuenta conmigo!', '¡Claro, cuenta conmigo!', 'Конечно, я в деле!'),
    (2971, 'guild_person_stranger', 'Sorry, I don''t know you well enough for that.', 0, 0, '미안, 그러기엔 아직 널 잘 몰라.', 'Désolé, je ne te connais pas assez pour ça.', 'Tut mir leid, dafür kenne ich dich nicht gut genug.', '抱歉，我和你还不够熟。', '抱歉，我和你還不夠熟。', 'Lo siento, no te conozco lo suficiente para eso.', 'Lo siento, no te conozco lo suficiente para eso.', 'Извини, я недостаточно хорошо тебя знаю для этого.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('guild_person_join', 100), ('guild_person_stranger', 100);
