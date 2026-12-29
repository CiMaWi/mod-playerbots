-- PvE development WPE43: a raid's run across a server stop. The run's row names up to 40 members (guids of up to 10
-- digits, space separated: DungeonRunRules::MAX_MEMBERS_CHARS); it held five.
ALTER TABLE `playerbots_dungeon_run`
  MODIFY COLUMN `members` VARCHAR(440) NOT NULL COMMENT 'the members'' guids, space separated';
