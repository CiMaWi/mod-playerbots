-- Profession coverage: off the list again. The item buffs leave the armor kits this quest wants in the bags
-- (UseBuffsStrategy.cpp), so the quest completes.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` = 2848;
