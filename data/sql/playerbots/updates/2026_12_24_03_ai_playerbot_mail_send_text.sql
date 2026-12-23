-- Guilds WGU4a: the subject of a mail a bot sends when nothing gave it one (MailVisit.cpp, QueueSend)
DELETE FROM ai_playerbot_texts WHERE name IN ('mail_send_subject');
DELETE FROM ai_playerbot_texts_chance WHERE name IN ('mail_send_subject');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2140, 'mail_send_subject', 'For you', 0, 0, '받아 주세요', 'Pour toi', 'Für dich', '给你的', '給你的', 'Para ti', 'Para ti', 'Для тебя');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('mail_send_subject', 100);
