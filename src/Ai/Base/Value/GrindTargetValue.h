/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_GRINDTARGETVALUE_H
#define PLAYERBOTS_GRINDTARGETVALUE_H

#include <cstdint>
#include <ctime>
#include <unordered_map>

#include "TargetValue.h"

class PlayerbotAI;
class Unit;

class GrindTargetValue : public TargetValue
{
public:
    GrindTargetValue(PlayerbotAI* botAI, std::string const name = "grind target") : TargetValue(botAI, name) {}

    Unit* Calculate() override;

private:
    uint32 GetTargetingPlayerCount(Unit* unit);
    Unit* FindTargetForGrinding(uint32 assistCount);
    bool Takes(Unit* unit);
    void KeepValues();
    void NotePick(Unit* unit, bool valued);

    // AW14: when each left candidate's `target` row was written (raw guid -> time()), pruned when a row is written
    std::unordered_map<uint64, std::time_t> _leftRows;
    // Questing-2 QS25b: the signature the bot's kill values were last checked against, and when
    std::uint64_t _valuesLog{0};
    uint32 _valuesCheckMs{0};
    uint64 _pickRow{0};  // the raw guid of the target the last `target grind` row named
};

#endif
