-- Questing-coverage (item_after_activation): the bots now bring out the hidden source of a quest item: a creature or a
-- container that only a click, a kill, a walk near, the accept or the quest's own item brings. These quests waited for
-- that alone.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (105, 211, 778, 851, 1027, 1126, 1150, 4291, 5216, 5219, 5222, 5225, 5229, 5231, 5233, 5235, 5781, 5803, 5804, 7840, 10111, 10278, 10526, 10971, 10976, 10996, 10997, 10998, 11329, 12622, 11798, 11909);
