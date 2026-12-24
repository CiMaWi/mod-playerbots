-- Guilds WGU2b: what a bot answers its master about the guild bank (chat command gb)
DELETE FROM ai_playerbot_texts WHERE name IN ('guild_bank_put', 'guild_bank_bound', 'guild_bank_full', 'guild_bank_no_right', 'guild_bank_refused', 'guild_bank_no_tab', 'guild_bank_not_yours', 'guild_bank_not_near', 'guild_bank_busy');
DELETE FROM ai_playerbot_texts_chance WHERE name IN ('guild_bank_put', 'guild_bank_bound', 'guild_bank_full', 'guild_bank_no_right', 'guild_bank_refused', 'guild_bank_no_tab', 'guild_bank_not_yours', 'guild_bank_not_near', 'guild_bank_busy');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2131, 'guild_bank_put', 'I put %item into the guild bank.', 0, 0, '%item을(를) 길드 은행에 넣었습니다.', 'J''ai déposé %item dans la banque de guilde.', 'Ich habe %item in die Gildenbank gelegt.', '我把%item放进公会银行了。', '我把%item放進公會銀行了。', 'He metido %item en el banco de hermandad.', 'Puse %item en el banco de hermandad.', 'Я положил %item в банк гильдии.'),
    (2132, 'guild_bank_bound', 'I can''t put %item into the guild bank, it is bound to me.', 0, 0, '%item은(는) 저에게 귀속되어 길드 은행에 넣을 수 없습니다.', 'Je ne peux pas déposer %item dans la banque de guilde, c''est lié à moi.', 'Ich kann %item nicht in die Gildenbank legen, es ist an mich gebunden.', '我不能把%item放进公会银行，它已经和我绑定了。', '我不能把%item放進公會銀行，它已經和我綁定了。', 'No puedo meter %item en el banco de hermandad, está ligado a mí.', 'No puedo poner %item en el banco de hermandad, está ligado a mí.', 'Я не могу положить %item в банк гильдии: предмет персональный.'),
    (2133, 'guild_bank_full', 'I can''t put %item into the guild bank, there is no room for it.', 0, 0, '길드 은행에 자리가 없어 %item을(를) 넣을 수 없습니다.', 'Je ne peux pas déposer %item dans la banque de guilde, il n''y a plus de place.', 'Ich kann %item nicht in die Gildenbank legen, dort ist kein Platz mehr.', '公会银行没有空位，放不下%item。', '公會銀行沒有空位，放不下%item。', 'No puedo meter %item en el banco de hermandad, no queda sitio.', 'No puedo poner %item en el banco de hermandad, no hay espacio.', 'Я не могу положить %item в банк гильдии: там нет места.'),
    (2134, 'guild_bank_no_right', 'I can''t put %item into the guild bank, my rank may not put anything in.', 0, 0, '제 등급으로는 길드 은행에 %item을(를) 넣을 수 없습니다.', 'Je ne peux pas déposer %item dans la banque de guilde, mon rang ne le permet pas.', 'Ich kann %item nicht in die Gildenbank legen, mein Rang darf nichts einlagern.', '我的会阶不能存放物品，没法把%item放进公会银行。', '我的會階不能存放物品，沒法把%item放進公會銀行。', 'No puedo meter %item en el banco de hermandad, mi rango no lo permite.', 'No puedo poner %item en el banco de hermandad, mi rango no lo permite.', 'Я не могу положить %item в банк гильдии: моё звание этого не позволяет.'),
    (2135, 'guild_bank_refused', 'The guild bank did not take %item.', 0, 0, '길드 은행에 %item이(가) 들어가지 않았습니다.', 'La banque de guilde n''a pas accepté %item.', 'Die Gildenbank hat %item nicht angenommen.', '公会银行没有收下%item。', '公會銀行沒有收下%item。', 'El banco de hermandad no ha aceptado %item.', 'El banco de hermandad no aceptó %item.', 'Банк гильдии не принял %item.'),
    (2136, 'guild_bank_no_tab', 'Our guild bank has no tab I may look into.', 0, 0, '우리 길드 은행에는 제가 볼 수 있는 칸이 없습니다.', 'Notre banque de guilde n''a aucun onglet que je puisse consulter.', 'Unsere Gildenbank hat kein Fach, in das ich schauen darf.', '我们的公会银行没有我能查看的标签页。', '我們的公會銀行沒有我能查看的標籤頁。', 'Nuestro banco de hermandad no tiene ninguna pestaña que pueda ver.', 'Nuestro banco de hermandad no tiene ninguna pestaña que pueda ver.', 'В банке нашей гильдии нет вкладки, которую мне можно открыть.'),
    (2137, 'guild_bank_not_yours', 'I''m not in your guild!', 0, 0, '저는 당신의 길드원이 아닙니다!', 'Je ne suis pas dans ta guilde !', 'Ich bin nicht in deiner Gilde!', '我不在你的公会里！', '我不在你的公會裡！', '¡No estoy en tu hermandad!', '¡No estoy en tu hermandad!', 'Я не в твоей гильдии!'),
    (2138, 'guild_bank_not_near', 'I see no guild bank near me.', 0, 0, '근처에 길드 은행이 보이지 않습니다.', 'Je ne vois pas de banque de guilde près de moi.', 'Ich sehe hier keine Gildenbank.', '我附近没有公会银行。', '我附近沒有公會銀行。', 'No veo ningún banco de hermandad cerca.', 'No veo ningún banco de hermandad cerca.', 'Я не вижу рядом банка гильдии.'),
    (2139, 'guild_bank_busy', 'Ask me again in a moment, I''m busy here.', 0, 0, '지금 바쁘니 잠시 후 다시 말해 주세요.', 'Redemande-moi dans un instant, je suis occupé.', 'Frag mich gleich noch mal, ich bin hier gerade beschäftigt.', '我正忙着，过一会儿再叫我。', '我正忙著，過一會兒再叫我。', 'Pídemelo otra vez en un momento, estoy ocupado.', 'Pídemelo otra vez en un momento, estoy ocupado.', 'Спроси чуть позже, я сейчас занят.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('guild_bank_put', 100),
    ('guild_bank_bound', 100),
    ('guild_bank_full', 100),
    ('guild_bank_no_right', 100),
    ('guild_bank_refused', 100),
    ('guild_bank_no_tab', 100),
    ('guild_bank_not_yours', 100),
    ('guild_bank_not_near', 100),
    ('guild_bank_busy', 100);
