-- The quests a lone bot cannot do on today's build (questing-3 QT12): read from questing test T3
-- (lab3-20261130-091132) and lab5's night lab5-20261128-152113, with all lab3 and lab5 sessions, in none of which a bot
-- handed one in. The evidence per quest is in the hub's measurements/2026-11-30-questing-stalls.md.
DELETE FROM `playerbots_quest_impossible` WHERE `Quest` IN (2118, 11984);
INSERT INTO `playerbots_quest_impossible` (`Quest`, `Cause`, `Note`) VALUES
(2118, 'ours', 'questing, quest coverage: the trap Tharnariun''s Hope (7586) must catch a Rabid Thistle Bear; credit by spell, no creature 11836 spawns; the executor has no rule (no quest_exec row)'),
(11984, 'ours', 'questing, quest coverage: the Bounty Hunter''s Cage (spell 47042) needs the pet Budd (32663) near, summoned by gossip with Budd (26422) while the quest is held; the executor never takes that gossip: refused:engine');
