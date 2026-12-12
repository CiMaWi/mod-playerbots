-- Questing-4 QU28 (QU.11): quests the bots cannot finish today. The log's one accept refuses a listed quest until
-- quest coverage repairs it and removes its row; the cause words are in the table's update file.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (310, 5621, 5624, 5625, 5648, 5650, 6661, 9066, 9283, 9531,
    9586, 11129);
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(310, 'ours', 'questing, quest coverage input 2026-12-11: its ender is out only after the event of quest 308 starts'),
(5621, 'ours', 'questing, quest coverage input 2026-12-11: credit only from the creature''s C++ SpellHit, use rules read SmartAI only; two casts in order'),
(5624, 'ours', 'questing, quest coverage input 2026-12-11: credit only from the creature''s C++ SpellHit, use rules read SmartAI only; two casts in order'),
(5625, 'ours', 'questing, quest coverage input 2026-12-11: credit only from the creature''s C++ SpellHit, use rules read SmartAI only; two casts in order'),
(5648, 'ours', 'questing, quest coverage input 2026-12-11: credit only from the creature''s C++ SpellHit, use rules read SmartAI only; two casts in order'),
(5650, 'ours', 'questing, quest coverage input 2026-12-11: credit only from the creature''s C++ SpellHit, use rules read SmartAI only; two casts in order'),
(6661, 'ours', 'questing, quest coverage input 2026-12-11: an item used on a friendly creature is never ordered (no executor row; cause not traced)'),
(9066, 'ours', 'questing, quest coverage input 2026-12-11: hardly ever finished (timed uses; cause not traced)'),
(9283, 'ours', 'questing, quest coverage input 2026-12-11: credit only from the creature''s C++ SpellHit, use rules read SmartAI only; needs a racial spell'),
(9531, 'ours', 'questing, quest coverage input 2026-12-11: an item used on a friendly creature is never ordered (no executor row; cause not traced)'),
(9586, 'ours', 'questing, quest coverage input 2026-12-11: QuestFail no_spell, the rule''s rank is not the bot''s (cause not traced)'),
(11129, 'ours', 'questing, quest coverage input 2026-12-11: QuestFail no_item (cause not traced)');
