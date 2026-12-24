-- Guilds WGU4c: the subjects of a guild order's mails (GuildOrderWork.cpp, SubjectOf); the order's mark follows them
DELETE FROM ai_playerbot_texts WHERE name IN ('mail_order_materials', 'mail_order_product', 'mail_order_back');
DELETE FROM ai_playerbot_texts_chance WHERE name IN ('mail_order_materials', 'mail_order_product', 'mail_order_back');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2141, 'mail_order_materials', 'Materials for you', 0, 0, '재료를 보냅니다', 'Des matériaux pour toi', 'Material für dich', '给你的材料', '給你的材料', 'Materiales para ti', 'Materiales para ti', 'Материалы для тебя'),
    (2142, 'mail_order_product', 'Made for you', 0, 0, '만들어 드렸습니다', 'Fait pour toi', 'Für dich gemacht', '为你做好了', '為你做好了', 'Hecho para ti', 'Hecho para ti', 'Сделано для тебя'),
    (2143, 'mail_order_back', 'Your materials back', 0, 0, '재료를 돌려드립니다', 'Tes matériaux en retour', 'Dein Material zurück', '还给你的材料', '還給你的材料', 'Tus materiales de vuelta', 'Tus materiales de vuelta', 'Твои материалы обратно');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('mail_order_materials', 100), ('mail_order_product', 100), ('mail_order_back', 100);
