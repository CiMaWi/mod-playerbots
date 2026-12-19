-- seasonal-mount-policy (content-treadmill WCT.3): four seasonal mount drops get Chance 5 (percent).
-- 5 is an effective 10 % only at Rate.Drop.Item.Epic = 2. Guarded on `Chance` < 5 so a re-run changes 0 rows.
UPDATE `item_loot_template` SET `Chance` = 5
WHERE `Chance` < 5 AND `Reference` = 0 AND `GroupId` = 0
  AND (`Entry`, `Item`) IN ((54537, 50250), (54516, 37012), (54535, 33977), (54535, 37828));
