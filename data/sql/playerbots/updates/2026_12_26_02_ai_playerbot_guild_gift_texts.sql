-- Guilds WGU6h: what a bot says of a gift it mailed to a person, with no reader of the starters
DELETE FROM ai_playerbot_texts WHERE name = 'guild_gift_sent';
DELETE FROM ai_playerbot_texts_chance WHERE name = 'guild_gift_sent';

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (3100, 'guild_gift_sent', 'I sent you a little something by mail.', 0, 0, '작은 선물을 우편으로 보냈어.', 'Je t’ai envoyé un petit quelque chose par la poste.', 'Ich habe dir eine Kleinigkeit mit der Post geschickt.', '我给你寄了个小礼物。', '我寄了個小禮物給你。', 'Te he mandado una cosita por correo.', 'Te mandé una cosita por correo.', 'Я отправил тебе по почте небольшой подарок.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES ('guild_gift_sent', 100);
