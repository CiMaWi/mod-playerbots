-- Water movement WM14: quest 3741's objects lie under water that the water boxes reach (10 of 10), so the quest leaves
-- the list of impossible ones. Goes with the graph of WM15c.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 3741 AND `Cause` = 'under_water';
