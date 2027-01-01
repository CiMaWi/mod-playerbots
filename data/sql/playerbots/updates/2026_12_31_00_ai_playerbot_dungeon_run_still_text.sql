-- Dungeons-5 DN20b: the leader of a run with a person in the party tells it that the party gets no further.
DELETE FROM ai_playerbot_texts WHERE name = 'dungeon_run_still';

DELETE FROM ai_playerbot_texts_chance WHERE name = 'dungeon_run_still';

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (30074, 'dungeon_run_still', 'We haven''t got any further for a good while. I don''t see how to go on from here.', 0, 0, '한참 동안 조금도 나아가지 못했어요. 여기서 어떻게 더 가야 할지 모르겠네요.', 'Nous n''avançons plus depuis un bon moment. Je ne vois pas comment continuer d''ici.', 'Wir kommen schon eine ganze Weile nicht mehr weiter. Ich weiß nicht, wie es von hier aus weitergehen soll.', '我们已经好一阵子没有进展了。我不知道从这里该怎么继续。', '我們已經好一陣子沒有進展了。我不知道從這裡該怎麼繼續。', 'Llevamos un buen rato sin avanzar. No veo cómo seguir desde aquí.', 'Llevamos un buen rato sin avanzar. No veo cómo seguir desde aquí.', 'Мы уже давно не продвигаемся. Не вижу, как идти отсюда дальше.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('dungeon_run_still', 100);
