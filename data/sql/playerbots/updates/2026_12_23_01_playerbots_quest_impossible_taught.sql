-- Quest coverage WQC1-WQC3: bots do these quests since they use an item where each objective wants it, talk where the
-- talk's script credits, guard and lead the givers of escorts and wait out the scenes a taken quest starts.
-- Each was done by a bot on a test server; a quest that needs the same but was not done yet keeps its row.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (
    219, 309, 434, 435, 648, 660, 665, 667, 836, 863, 898, 938, 945, 994, 1090,
    1222, 1273, 1393, 1440, 1560, 1651, 1955, 2608, 2742, 2744, 2767, 2784, 2801, 3141, 3367,
    3377, 3441, 3453, 3702, 4770, 4904, 4941, 5126, 5163, 5203, 5713, 5727, 5742, 5929, 5930,
    6132, 6482, 6523, 6627, 6628, 8304, 8447, 9066, 9212, 9375, 9446, 9528, 9720, 9756, 9759,
    9805, 9868, 9879, 9910, 9991, 10044, 10107, 10108, 10172, 10191, 10240, 10310, 10335, 10519, 10646,
    10913, 10922, 11150, 11205, 11232, 11241, 11247, 11258, 11285, 11570, 11592, 11656, 11664, 11673, 11684,
    11708, 11713, 11796, 12027, 12247, 12473, 12688, 12807, 12864, 12957, 12988, 13064, 13228, 13320, 13355,
    14444);
