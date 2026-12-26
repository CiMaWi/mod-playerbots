-- Consolidation-4 CN25h2: what a bot answers to "rpg do quest <id>" (NewRpgCommands.cpp); %quest is the quest's title
DELETE FROM ai_playerbot_texts WHERE name IN (
    'rpg_do_quest_started', 'rpg_do_quest_not_led', 'rpg_do_quest_group', 'rpg_do_quest_not_taken', 'rpg_do_quest_refused');
DELETE FROM ai_playerbot_texts_chance WHERE name IN (
    'rpg_do_quest_started', 'rpg_do_quest_not_led', 'rpg_do_quest_group', 'rpg_do_quest_not_taken', 'rpg_do_quest_refused');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2980, 'rpg_do_quest_started', 'I''m on it: %quest.', 0, 0,
     '바로 시작할게요: %quest.', 'Je m''en occupe : %quest.', 'Ich kümmere mich darum: %quest.', '我这就去做：%quest。', '我這就去做：%quest。',
     'Me pongo con ello: %quest.', 'Me pongo con ello: %quest.', 'Уже занимаюсь: %quest.'),
    (2981, 'rpg_do_quest_not_led', 'I don''t go questing on my own, so I can''t do %quest for you.', 0, 0,
     '저는 혼자 퀘스트를 하지 않아서 %quest 퀘스트를 할 수 없어요.', 'Je ne fais pas de quêtes seul, je ne peux donc pas faire %quest pour toi.',
     'Ich queste nicht allein, daher kann ich %quest nicht für dich machen.', '我不会独自做任务，所以没法替你做%quest。', '我不會獨自做任務，所以沒法替你做%quest。',
     'No hago misiones por mi cuenta, así que no puedo hacer %quest por ti.', 'No hago misiones por mi cuenta, así que no puedo hacer %quest por ti.',
     'Я не выполняю задания в одиночку, поэтому не могу сделать %quest.'),
    (2982, 'rpg_do_quest_group', 'My group decides what we do next, so %quest has to wait.', 0, 0,
     '다음에 할 일은 우리 파티가 정해서 %quest 퀘스트는 기다려야 해요.', 'Mon groupe décide de la suite, %quest devra attendre.',
     'Meine Gruppe entscheidet, was wir als Nächstes tun, %quest muss also warten.', '接下来做什么由我的队伍决定，%quest得等一等。', '接下來做什麼由我的隊伍決定，%quest得等一等。',
     'Mi grupo decide lo que hacemos ahora, así que %quest tendrá que esperar.', 'Mi grupo decide lo que hacemos ahora, así que %quest tendrá que esperar.',
     'Что делать дальше, решает моя группа, так что %quest подождёт.'),
    (2983, 'rpg_do_quest_not_taken', 'I don''t have %quest in my quest log.', 0, 0,
     '제 퀘스트 목록에 %quest 퀘스트가 없어요.', 'Je n''ai pas %quest dans mon journal de quêtes.', 'Ich habe %quest nicht in meinem Questlog.',
     '我的任务日志里没有%quest。', '我的任務日誌裡沒有%quest。',
     'No tengo %quest en mi registro de misiones.', 'No tengo %quest en mi registro de misiones.', 'В моём журнале заданий нет %quest.'),
    (2984, 'rpg_do_quest_refused', 'I can''t do anything for %quest right now.', 0, 0,
     '지금은 %quest 퀘스트를 위해 할 수 있는 일이 없어요.', 'Je ne peux rien faire pour %quest en ce moment.', 'Ich kann gerade nichts für %quest tun.',
     '我现在没法推进%quest。', '我現在沒法推進%quest。',
     'Ahora mismo no puedo hacer nada por %quest.', 'Ahora mismo no puedo hacer nada por %quest.', 'Сейчас я ничего не могу сделать для %quest.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('rpg_do_quest_started', 100),
    ('rpg_do_quest_not_led', 100),
    ('rpg_do_quest_group', 100),
    ('rpg_do_quest_not_taken', 100),
    ('rpg_do_quest_refused', 100);

-- "rpg status do quest" is gone: the list of the statuses names it no more
UPDATE ai_playerbot_texts SET
    text = REPLACE(text, ' do quest [<id>],', ''),
    text_loc1 = REPLACE(text_loc1, ' do quest [<id>],', ''),
    text_loc2 = REPLACE(text_loc2, ' do quest [<id>],', ''),
    text_loc3 = REPLACE(text_loc3, ' do quest [<id>],', ''),
    text_loc4 = REPLACE(text_loc4, ' do quest [<id>],', ''),
    text_loc5 = REPLACE(text_loc5, ' do quest [<id>],', ''),
    text_loc6 = REPLACE(text_loc6, ' do quest [<id>],', ''),
    text_loc7 = REPLACE(text_loc7, ' do quest [<id>],', ''),
    text_loc8 = REPLACE(text_loc8, ' do quest [<id>],', '')
WHERE name = 'rpg_unknown_status_error';
