-- Guilds WGU6c: a bot that may not invite names the member of its guild that may
DELETE FROM ai_playerbot_texts WHERE name = 'guild_person_ask_officer';
DELETE FROM ai_playerbot_texts_chance WHERE name = 'guild_person_ask_officer';

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2972, 'guild_person_ask_officer', 'I can''t invite anyone. Ask %name, they can.', 0, 0, '나는 초대할 권한이 없어. %name에게 물어봐, 거기선 할 수 있어.', 'Je ne peux inviter personne. Demande à %name, c''est possible de ce côté-là.', 'Ich darf niemanden einladen. Frag %name, da geht das.', '我没有邀请的权限。去问%name吧，那边可以。', '我沒有邀請的權限。去問%name吧，那邊可以。', 'Yo no puedo invitar a nadie. Pregunta a %name, que sí puede.', 'Yo no puedo invitar a nadie. Pregunta a %name, que sí puede.', 'Я не могу никого приглашать. Спроси у %name, там могут.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES ('guild_person_ask_officer', 100);
