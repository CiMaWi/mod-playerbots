-- Questing-coverage (givers and enders in a phase, hostile, or without a spawn): the bots now take and hand in a quest
-- at a person whom only the quest's state shows, and call one whom an item or an object brings. These quests waited
-- for that alone, and a bot has met their objectives and handed them in.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (
    944, 3821, 5902, 5904, 9418, 10166, 10174, 10188, 10192, 10209, 10270, 10301, 10339, 10384, 10405,
    10750, 10751, 10765, 10768, 10772, 10774, 10990, 11013, 11014, 11019, 11053, 11063, 11075, 11083,
    11084, 11092, 11107, 11108, 11246, 11248, 11256, 11257, 11455, 11459, 11469, 11471, 11473, 11480,
    11509, 11620, 11625, 11946, 11951, 12537, 12538, 12667, 12672, 12823, 12879, 12880, 12891, 12900,
    12927, 12928, 12966, 12968, 12972, 12975, 12976, 12985, 12989, 13036, 13039, 13040, 13044, 13062,
    13063, 13104, 13110, 13118, 13122, 13125, 13135, 13139, 13226, 13227, 13257, 13258, 13259, 13262,
    13266, 13274, 13369, 13371, 13386, 13387, 13388);
