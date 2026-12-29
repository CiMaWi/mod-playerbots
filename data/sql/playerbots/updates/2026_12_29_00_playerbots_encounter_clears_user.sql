-- #########################################################
-- Playerbots - The places the user had cleared before the encounter book recorded (living-world pve-development WPEL3)
-- One line per place: its DungeonEncounter ids and map. A place named later is one such line in a new dated file
-- (an applied update is not run again). IGNORE keeps the time of a clear the server recorded itself.
-- #########################################################

SET @t := UNIX_TIMESTAMP();

INSERT IGNORE INTO `playerbots_encounter_clears` (`encounter`, `map`, `time`) VALUES
    -- The Deadmines
    (161,36,@t),(162,36,@t),(163,36,@t),(164,36,@t),(165,36,@t),(166,36,@t),(167,36,@t),
    -- The Stockade
    (536,34,@t),(537,34,@t),(538,34,@t),(539,34,@t),(540,34,@t),
    -- Blackfathom Deeps
    (219,48,@t),(220,48,@t),(221,48,@t),(222,48,@t),(224,48,@t),(225,48,@t),(226,48,@t),
    -- Gnomeregan
    (378,90,@t),(379,90,@t),(380,90,@t),(381,90,@t),(382,90,@t),
    -- Maraudon
    (422,349,@t),(423,349,@t),(424,349,@t),(425,349,@t),(426,349,@t),(427,349,@t),(428,349,@t),(429,349,@t);
