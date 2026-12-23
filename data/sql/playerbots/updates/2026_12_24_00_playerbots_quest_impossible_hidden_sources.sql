-- Questing-coverage (item_after_activation): the bots now bring out the hidden source of a quest item: a creature or a
-- container that only a click, a kill, a walk near, the accept or the quest's own item brings. A bot completed the
-- objectives of each of these on a test server; the others that need the same keep their rows until one has.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (
    105, 778, 1027, 1126, 1150, 4291, 5088, 5216, 5222, 5231, 5235, 5781, 7840, 9467, 10111,
    10278, 10526, 10996, 10998, 11798, 11909);
