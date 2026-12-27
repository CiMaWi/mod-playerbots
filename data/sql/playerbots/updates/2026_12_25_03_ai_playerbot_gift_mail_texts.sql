-- Guilds WGU5c: the subjects of a gift's mail among guildmates (GuildOrderWork.cpp, SubjectOf); the order's mark follows
DELETE FROM ai_playerbot_texts WHERE name IN ('mail_order_gift', 'mail_order_mount');
DELETE FROM ai_playerbot_texts_chance WHERE name IN ('mail_order_gift', 'mail_order_mount');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2145, 'mail_order_gift', 'A gift for you', 0, 0, '선물입니다', 'Un cadeau pour toi', 'Ein Geschenk für dich', '送给你的礼物', '送給你的禮物', 'Un regalo para ti', 'Un regalo para ti', 'Подарок для тебя'),
    (2146, 'mail_order_mount', 'For your first mount', 0, 0, '첫 탈것을 위해', 'Pour ta première monture', 'Für dein erstes Reittier', '给你买第一匹坐骑', '給你買第一匹坐騎', 'Para tu primera montura', 'Para tu primera montura', 'На твоё первое верховое животное');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('mail_order_gift', 100), ('mail_order_mount', 100);
