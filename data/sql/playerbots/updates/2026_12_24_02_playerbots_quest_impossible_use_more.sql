-- Questing-coverage (item_or_spell_on_unnamed_target): more quests whose objectives a bot has met in play since the
-- first update of this ability, two of them (3123, 11319) with an item that works on a slain creature. 5098 stayed
-- listed at that update's landing and was finished once an unreachable target no longer closed the quest.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (3123, 5097, 5098, 9927, 9931, 10723, 10802, 11319, 11352, 11982, 12821);
