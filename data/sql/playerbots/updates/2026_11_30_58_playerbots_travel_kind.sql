-- A travel node's kind and the graph round's name (pathing PA117b, PA.26 item 1). The graph build's node file fills both.
-- kind: what the node is (old, quest, hub, npc, natural, road, flight, transport, lift); `old` for every node the
-- build gives no other kind. The graph round: one row, the build recipe's name (the quest node dataset's graph_tag form).
SET @have := (SELECT COUNT(*) FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'playerbots_travelnode' AND `COLUMN_NAME` = 'kind');
SET @ddl := IF(@have = 0, 'ALTER TABLE `playerbots_travelnode` ADD COLUMN `kind` VARCHAR(16) NOT NULL DEFAULT ''old'' AFTER `outdoor`', 'DO 0');
PREPARE `stmt` FROM @ddl;
EXECUTE `stmt`;
DEALLOCATE PREPARE `stmt`;

CREATE TABLE IF NOT EXISTS `playerbots_travelnode_round` (
    `name` VARCHAR(64) NOT NULL,
    PRIMARY KEY (`name`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
