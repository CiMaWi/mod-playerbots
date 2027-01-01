-- #########################################################
-- Playerbots - Vessel crossings: places in DOUBLE (pathing 4, PF14).
-- MySQL prints a FLOAT with six digits, in a text query and in a dump. A place beyond 10,000 yd was so read up to
-- 0.05 yd off. The leaving dock of zeppelin 175080 at stop 0 (-12451.6508) was read as -12451.7, under the hull's edge,
-- and every passenger there counted as still aboard after its first step off.
-- The columns print all digits in DOUBLE. The updates give a database that was loaded from a dump the built values back
-- (rows of graph merged-wm15-ps8), each only where the stored value is that value's six-digit print (0.001: a FLOAT's
-- step at this size). A value with more digits, of this graph or another, stays as it is. Idempotent.
-- #########################################################

ALTER TABLE `playerbots_travelnode_crossing`
    MODIFY COLUMN `pose_x` DOUBLE NOT NULL,
    MODIFY COLUMN `pose_y` DOUBLE NOT NULL,
    MODIFY COLUMN `pose_z` DOUBLE NOT NULL,
    MODIFY COLUMN `pose_o` DOUBLE NOT NULL,
    MODIFY COLUMN `dock_x` DOUBLE NOT NULL,
    MODIFY COLUMN `dock_y` DOUBLE NOT NULL,
    MODIFY COLUMN `dock_z` DOUBLE NOT NULL,
    MODIFY COLUMN `deck_x` DOUBLE NOT NULL,
    MODIFY COLUMN `deck_y` DOUBLE NOT NULL,
    MODIFY COLUMN `deck_z` DOUBLE NOT NULL,
    MODIFY COLUMN `gap` DOUBLE NOT NULL,
    MODIFY COLUMN `rise` DOUBLE NOT NULL;

UPDATE `playerbots_travelnode_crossing` SET `pose_x` = -14277.7451 WHERE `entry` = 20808 AND `guid` = 0 AND `stop` = 1 AND ABS(`pose_x` - (-14277.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `pose_x` = -12464.0088 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND ABS(`pose_x` - (-12464.0)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `pose_x` = -12406.8906 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND ABS(`pose_x` - (-12406.9)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `pose_y` = -11317.2012 WHERE `entry` = 181646 AND `guid` = 0 AND `stop` = 0 AND ABS(`pose_y` - (-11317.2)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -14278.1867 WHERE `entry` = 20808 AND `guid` = 0 AND `stop` = 1 AND `direction` = 0 AND `seq` = 0 AND ABS(`dock_x` - (-14278.2)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -14279.7441 WHERE `entry` = 20808 AND `guid` = 0 AND `stop` = 1 AND `direction` = 0 AND `seq` = 1 AND ABS(`dock_x` - (-14279.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -14278.5507 WHERE `entry` = 20808 AND `guid` = 0 AND `stop` = 1 AND `direction` = 1 AND `seq` = 0 AND ABS(`dock_x` - (-14278.6)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12453.1878 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 0 AND ABS(`dock_x` - (-12453.2)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12456.7335 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 1 AND ABS(`dock_x` - (-12456.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12453.6934 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 2 AND ABS(`dock_x` - (-12453.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12451.6508 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 0 AND ABS(`dock_x` - (-12451.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12456.7335 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 1 AND ABS(`dock_x` - (-12456.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12447.9551 WHERE `entry` = 175080 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 2 AND ABS(`dock_x` - (-12448.0)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12406.4054 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 0 AND ABS(`dock_x` - (-12406.4)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12406.6367 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 1 AND ABS(`dock_x` - (-12406.6)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12407.1036 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 2 AND ABS(`dock_x` - (-12407.1)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12407.2568 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 0 AND ABS(`dock_x` - (-12407.3)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12406.6367 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 1 AND ABS(`dock_x` - (-12406.6)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_x` = -12407.1460 WHERE `entry` = 176495 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 2 AND ABS(`dock_x` - (-12407.1)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_y` = -11327.7354 WHERE `entry` = 181646 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 0 AND ABS(`dock_y` - (-11327.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_y` = -11327.7793 WHERE `entry` = 181646 AND `guid` = 0 AND `stop` = 0 AND `direction` = 0 AND `seq` = 1 AND ABS(`dock_y` - (-11327.8)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_y` = -11327.7354 WHERE `entry` = 181646 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 0 AND ABS(`dock_y` - (-11327.7)) < 0.001;
UPDATE `playerbots_travelnode_crossing` SET `dock_y` = -11327.7793 WHERE `entry` = 181646 AND `guid` = 0 AND `stop` = 0 AND `direction` = 1 AND `seq` = 1 AND ABS(`dock_y` - (-11327.8)) < 0.001;
