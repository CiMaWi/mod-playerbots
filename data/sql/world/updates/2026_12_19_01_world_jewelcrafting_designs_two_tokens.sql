-- jewelcrafting-policy (content-treadmill WCT.3): the design offers of vendors 28721 and 33602 cost 2 x token 41596
-- (ExtendedCost 2434, stock client data) instead of 3 (2429). Guarded on the old cost (2429) so a re-run changes 0 rows.
UPDATE `npc_vendor` SET `ExtendedCost` = 2434
WHERE `entry` IN (28721, 33602) AND `ExtendedCost` = 2429 AND `item` IN (
    41576, 41577, 41578, 41579, 41580, 41581, 41582, 41686, 41687, 41688, 41689, 41690, 41692, 41693, 41694, 41696,
    41697, 41698, 41699, 41701, 41702, 41703, 41719, 41747, 42138);
