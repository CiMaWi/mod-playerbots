-- venomhide-policy (content-treadmill WCT.3): the eight Venomhide quests give 2 Venomhide Fangs instead of 1.
-- Guarded on the old value (RewardAmount1 = 1) so a re-run changes 0 rows.
UPDATE `quest_template` SET `RewardAmount1` = 2
WHERE `ID` IN (13889, 13903, 13904, 13905, 13914, 13915, 13916, 13917) AND `RewardItem1` = 47196 AND `RewardAmount1` = 1;
