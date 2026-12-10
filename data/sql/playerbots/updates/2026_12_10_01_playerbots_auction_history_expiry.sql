-- The auction price index's trade history keeps no expiries any more (auction-house-2 plan AH12): the sale chance
-- reads lots sold and lot hours listed (playerbots_auction_record), a seller's own memory steps its next ask, and no
-- rule reads a count of stored expiries. The kind-1 rows go and the column comment names the kinds left: 0 a sale,
-- 2 an item's standing price (AH8). Idempotent.
DELETE FROM `playerbots_auction_history` WHERE `Kind` = 1;

ALTER TABLE `playerbots_auction_history`
  MODIFY `Kind` TINYINT UNSIGNED NOT NULL COMMENT '0 sale, 2 standing';
