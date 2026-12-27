-- Guilds WGU6g: what a bot says of a person's order with no reader of the starters
DELETE FROM ai_playerbot_texts WHERE name IN ('guild_order_short', 'guild_order_sent', 'guild_order_back');
DELETE FROM ai_playerbot_texts_chance WHERE name IN ('guild_order_short', 'guild_order_sent', 'guild_order_back');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2973, 'guild_order_short', 'Your materials were not all there, so I sent them back. Missing: %missing', 0, 0, '재료가 다 안 와서 돌려보냈어. 빠진 것: %missing', 'Il manquait des composants, je te les ai renvoyés. Manque : %missing', 'Es waren nicht alle Materialien dabei, ich habe sie zurückgeschickt. Es fehlt: %missing', '材料不齐，我寄回给你了。缺少：%missing', '材料不齊，我寄回給你了。缺少：%missing', 'No estaban todos los materiales, así que te los he devuelto. Falta: %missing', 'No estaban todos los materiales, así que te los devolví. Falta: %missing', 'Материалы пришли не все, я отправил их обратно. Не хватает: %missing'),
    (2974, 'guild_order_sent', 'Your order is in the mail to you.', 0, 0, '주문한 건 우편으로 보냈어.', 'Ta commande est partie par la poste.', 'Deine Bestellung ist mit der Post unterwegs.', '你订的东西我寄出去了。', '你訂的東西我寄出去了。', 'Tu encargo va en el correo.', 'Tu pedido va por correo.', 'Твой заказ уже в почте.'),
    (2975, 'guild_order_back', 'I sent your things back to you by mail.', 0, 0, '네 물건은 우편으로 돌려보냈어.', 'Je t’ai renvoyé tes affaires par la poste.', 'Ich habe dir deine Sachen per Post zurückgeschickt.', '你的东西我寄回给你了。', '你的東西我寄回給你了。', 'Te he devuelto tus cosas por correo.', 'Te devolví tus cosas por correo.', 'Я отправил твои вещи обратно по почте.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES ('guild_order_short', 100), ('guild_order_sent', 100), ('guild_order_back', 100);
