-- Groups-4 GD11: two bot lines that had no row, and translations whose placeholders differ from the English text
-- (the bot said the raw placeholder, or dropped the name it stands for).
DELETE FROM ai_playerbot_texts WHERE name IN ('upkeep_command_refused', 'bis_pvp_gear_worn_error');

DELETE FROM ai_playerbot_texts_chance WHERE name IN ('upkeep_command_refused', 'bis_pvp_gear_worn_error');

INSERT INTO ai_playerbot_texts
    (id, name, text, say_type, reply_type, text_loc1, text_loc2, text_loc3, text_loc4, text_loc5, text_loc6, text_loc7, text_loc8)
VALUES
    (2147, 'upkeep_command_refused', 'I earn my own supplies and gear.', 0, 0, '필요한 물품과 장비는 직접 벌어서 마련해요.', 'Je gagne moi-même mes fournitures et mon équipement.', 'Vorräte und Ausrüstung verdiene ich mir selbst.', '我的补给和装备靠自己挣。', '我的補給和裝備靠自己賺。', 'Mis provisiones y mi equipo me los gano yo.', 'Mis provisiones y mi equipo me los gano yo.', 'Припасы и снаряжение я зарабатываю сам.'),
    (2148, 'bis_pvp_gear_worn_error', 'I wear my PvP gear; use bis after the match.', 0, 0, '지금은 PvP 장비를 착용 중이에요. bis는 전투가 끝난 뒤에 써 주세요.', 'Je porte mon équipement JcJ ; utilisez bis après le match.', 'Ich trage meine PvP-Ausrüstung; nutze bis nach dem Kampf.', '我正穿着PvP装备，比赛结束后再用bis。', '我正穿著PvP裝備，比賽結束後再用bis。', 'Llevo mi equipo JcJ; usa bis después de la partida.', 'Llevo mi equipo JcJ; usa bis después de la partida.', 'На мне PvP-снаряжение; используй bis после боя.');

INSERT INTO ai_playerbot_texts_chance (name, probability) VALUES
    ('upkeep_command_refused', 100),
    ('bis_pvp_gear_worn_error', 100);

UPDATE ai_playerbot_texts SET text_loc1 = '이거 냥꾼이 쓰기에 좋음?' WHERE id = 782;
UPDATE ai_playerbot_texts SET text_loc1 = '어제 %item_formatted_links(을)를 샀는데 이제 필요 없네요. %cost_gold에 가져가실 분?' WHERE id = 1051;

UPDATE ai_playerbot_texts SET text_loc2 = '%quest_link acceptée dans %zone_name. Voyons ce que cela nous réserve !' WHERE id = 135;
UPDATE ai_playerbot_texts SET text_loc2 = 'Je suis toujours en train de travailler sur %quest_link (%quest_obj_full_formatted), ça prend un peu de temps mais je vais y arriver.' WHERE id = 153;
UPDATE ai_playerbot_texts SET text_loc2 = 'J’ai fait des progrès sur l’objectif %quest_obj_name, j’ai terminé %quest_obj_available/%quest_obj_required pour %quest_link.' WHERE id = 161;
UPDATE ai_playerbot_texts SET text_loc2 = 'Objectif accompli ! J’ai rempli %quest_obj_full_formatted pour la quête « %quest_link ». Passons à la suivante !' WHERE id = 174;
UPDATE ai_playerbot_texts SET text_loc2 = '%quest_obj_full_formatted : la quête est enfin terminée pour %quest_link.' WHERE id = 177;
UPDATE ai_playerbot_texts SET text_loc2 = 'Désolé, je suis toujours en train de travailler sur %quest_link (%quest_obj_full_formatted).' WHERE id = 180;
UPDATE ai_playerbot_texts SET text_loc2 = 'Une victime %victim_name en moins dans %zone_name.' WHERE id = 240;
UPDATE ai_playerbot_texts SET text_loc2 = 'Il y a une victime %victim_name de moins dans la zone %zone_name.' WHERE id = 254;
UPDATE ai_playerbot_texts SET text_loc2 = 'Besoin d’aide (%my_role) avec %instance_name? Je peux t’aider avec ça?' WHERE id = 397;
UPDATE ai_playerbot_texts SET text_loc2 = 'J’ai besoin de %my_role pour %instance_name!' WHERE id = 456;
UPDATE ai_playerbot_texts SET text_loc2 = 'La catégorie %category est une super affaire !' WHERE id = 562;
UPDATE ai_playerbot_texts SET text_loc2 = 'J’adore augmenter ma réputation auprès de la faction %faction !' WHERE id = 671;
UPDATE ai_playerbot_texts SET text_loc2 = 'Il ne me reste que quelques niveaux de réputation à faire avec %faction pour atteindre %rep_level !' WHERE id = 673;
UPDATE ai_playerbot_texts SET text_loc2 = 'Aide-moi à terminer ma réputation de faction %faction !' WHERE id = 679;
UPDATE ai_playerbot_texts SET text_loc2 = 'Il ne me manque plus que %rndK pour augmenter ma réputation auprès de la faction %faction !' WHERE id = 680;
UPDATE ai_playerbot_texts SET text_loc2 = 'À farmer la réputation de la faction %faction toute la journée !' WHERE id = 681;
UPDATE ai_playerbot_texts SET text_loc2 = 'La réputation de la faction %faction, c’est jamais fini !' WHERE id = 683;
UPDATE ai_playerbot_texts SET text_loc2 = 'Faisons des quêtes de la faction %faction ensemble!' WHERE id = 686;
UPDATE ai_playerbot_texts SET text_loc2 = 'Besoin d’aide pour la réputation de %faction : %rep_level !' WHERE id = 688;
UPDATE ai_playerbot_texts SET text_loc2 = 'Qui est intéressé par des boosts pour monter sa réputation auprès de la faction %faction ?' WHERE id = 692;
UPDATE ai_playerbot_texts SET text_loc2 = 'La faction %faction est tellement proche du niveau de réputation %rep_level, aidez-moi !' WHERE id = 694;
UPDATE ai_playerbot_texts SET text_loc2 = 'Quelqu’un pour faire des quêtes de la faction %faction avec moi ?' WHERE id = 699;
UPDATE ai_playerbot_texts SET text_loc2 = 'La course à la réputation %faction est intense!' WHERE id = 702;
UPDATE ai_playerbot_texts SET text_loc2 = 'Est-ce que quelqu’un fait de l’agriculture de réputation de la faction %faction pour atteindre le niveau de réputation %rep_level?' WHERE id = 703;
UPDATE ai_playerbot_texts SET text_loc2 = 'Plus de réputation auprès de la faction %faction, plus de récompenses !' WHERE id = 705;
UPDATE ai_playerbot_texts SET text_loc2 = 'Je monte ma réputation avec la faction agricole %faction en jouant avec ma classe %my_class.' WHERE id = 706;
UPDATE ai_playerbot_texts SET text_loc2 = 'À enchaîner les quêtes pour ma réputation auprès de la faction %faction toute la nuit !' WHERE id = 708;
UPDATE ai_playerbot_texts SET text_loc2 = 'Viens faire de l’agriculture avec moi pour gagner de la réputation auprès de la faction %faction!' WHERE id = 714;
UPDATE ai_playerbot_texts SET text_loc2 = 'Moi, %my_role, je veux rejoindre une bonne guilde.' WHERE id = 743;
UPDATE ai_playerbot_texts SET text_loc2 = 'Qu’est-ce que vous pensez de mon build? %my_role' WHERE id = 780;
UPDATE ai_playerbot_texts SET text_loc2 = '%prefix %random_taken_quest_or_item_link' WHERE id = 975;
UPDATE ai_playerbot_texts SET text_loc2 = '%thunderfury_link' WHERE id = 977;
UPDATE ai_playerbot_texts SET text_loc2 = '%item_formatted_link à %cost_gold, ça vous tente ? Envoyez-moi un message en privé !' WHERE id = 1065;
UPDATE ai_playerbot_texts SET text_loc2 = 'Oh %other_name, j’ai aussi %quest_links' WHERE id = 1095;
UPDATE ai_playerbot_texts SET text_loc2 = '%other_name, je suis prêt pour %quest_links, je suis actuellement à %zone_name' WHERE id = 1099;
UPDATE ai_playerbot_texts SET text_loc2 = '%other_name, je suis partant pour %quest_links, je suis %my_role' WHERE id = 1100;
UPDATE ai_playerbot_texts SET text_loc2 = '%my_role : je cherche un groupe pour terminer %quest_links dans la zone %zone_name. Qui est partant?' WHERE id = 1108;
UPDATE ai_playerbot_texts SET text_loc2 = 'Besoin d’aide avec %quest_links dans %zone_name, quelqu’un en %my_role?' WHERE id = 1142;
UPDATE ai_playerbot_texts SET text_loc2 = 'Je cherche à faire des %quest_links avec un %my_role.' WHERE id = 1185;
UPDATE ai_playerbot_texts SET text_loc2 = 'Ah %other_name, %formatted_item_links, je pourrais vous les vendre.' WHERE id = 1217;
UPDATE ai_playerbot_texts SET text_loc2 = 'Hé %other_name, je pourrais potentiellement te vendre %formatted_item_links' WHERE id = 1220;
UPDATE ai_playerbot_texts SET text_loc2 = 'J’ai déjà accompli %quest' WHERE id = 1289;
UPDATE ai_playerbot_texts SET text_loc2 = 'J’ai accepté la quête %quest.' WHERE id = 1294;
UPDATE ai_playerbot_texts SET text_loc2 = 'La quête %quest est disponible.' WHERE id = 1296;
UPDATE ai_playerbot_texts SET text_loc2 = '%s, oh ça, ça me rappelle une chanson de Slayer... tout ce carnage' WHERE id = 1413;
UPDATE ai_playerbot_texts SET text_loc2 = 'Je n’en peux plus! Roi des Gobelins! Roi des Gobelins! Où que tu sois! Emmène cette <target> loin de moi!' WHERE id = 1539;
UPDATE ai_playerbot_texts SET text_loc2 = 'Et vous avez mon arc... Oops, pas de <ammo> !' WHERE id = 1597;

UPDATE ai_playerbot_texts SET text_loc3 = 'Hab gestern erst %item_formatted_links gekauft, brauch es aber nicht mehr. Will wer für %cost_gold?' WHERE id = 1051;
UPDATE ai_playerbot_texts SET text_loc3 = 'Brauche Munition!' WHERE id = 1598;

UPDATE ai_playerbot_texts SET text_loc8 = 'Гордость предвещает конец вашего мира! Идите, смертные! Столкнитесь с гневом <randomfaction>!' WHERE id = 1499;
UPDATE ai_playerbot_texts SET text_loc8 = 'Оставьте все надежды! <randomfaction> вернулся, чтобы завершить то, что было начато много лет назад. На этот раз не будет побега!' WHERE id = 1508;
UPDATE ai_playerbot_texts SET text_loc8 = '<subzone> предназначена только для гостей...' WHERE id = 1510;
UPDATE ai_playerbot_texts SET text_loc8 = 'Я больше не могу это терпеть! Король гоблинов! Король гоблинов! Где бы ты ни был! Унеси этого <target> далеко от меня!' WHERE id = 1539;
UPDATE ai_playerbot_texts SET text_loc8 = 'У меня осталось немного <ammo>!' WHERE id = 1593;
UPDATE ai_playerbot_texts SET text_loc8 = 'Мне нужно больше <ammo>!' WHERE id = 1594;
UPDATE ai_playerbot_texts SET text_loc8 = '100 <ammo> осталось!' WHERE id = 1595;
UPDATE ai_playerbot_texts SET text_loc8 = 'И у тебя есть мой лук... Ой, нет <ammo>!' WHERE id = 1597;
