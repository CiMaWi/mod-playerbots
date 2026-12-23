-- Questing-coverage (item_or_spell_on_unnamed_target): the bots now use a quest's item or spell on a target that only
-- a script or the spell itself names. These quests waited for that alone, and a bot has met their objectives in play.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (5098, 5621, 5624, 5625, 5648, 5650, 8346, 9283, 9440, 9538, 9666, 10233, 10422, 10427, 10488, 10637, 10688, 11429, 11637, 11959, 12415, 12645, 12821, 12861, 12920);
