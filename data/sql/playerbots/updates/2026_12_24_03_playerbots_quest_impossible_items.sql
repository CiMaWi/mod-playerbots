-- Profession coverage WPC44b: a quest that waits for nothing but item_trade or item_buy takes the cause `items`. It
-- stays listed, and is open to a bot that holds its items. No row is deleted: the accept asks only the list.
UPDATE `playerbots_quest_impossible` SET `Cause` = 'items' WHERE `Quest` IN (
    90, 288, 375, 384, 515, 565, 713, 714, 715, 716, 769, 1073, 1141, 1371, 1578,
    1581, 1582, 1618, 1796, 1838, 2609, 2751, 2752, 2753, 2754, 2756, 2758, 2761, 2762, 2763,
    2771, 2772, 2773, 2848, 2849, 2850, 2851, 2852, 2856, 2857, 2858, 2859, 3639, 3641, 3643,
    3842, 4107, 5124, 5141, 5143, 5145, 5148, 5283, 5284, 5301, 5302, 5886, 6026, 6032, 7626,
    7627, 7630, 7645, 7653, 7654, 7655, 7656, 7657, 7658, 7659, 8317, 8728, 8804, 8806, 8921,
    8928, 8947, 9067, 9121, 9122, 9563, 10664, 10757, 10763, 10899, 11029, 11309, 11990, 11998, 12177,
    12648, 12649);
