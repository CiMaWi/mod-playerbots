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

namespace AwarenessRules
{
struct TargetAnswer;
}

class GrindTargetValue : public TargetValue
{
public:
    GrindTargetValue(PlayerbotAI* botAI, std::string const name = "grind target") : TargetValue(botAI, name) {}

    Unit* Calculate() override;
    // Awareness-supervised AV8: the latest calculation picked `unit` to be drawn out of its group
    bool Pulls(Unit const* unit) const { return unit && _pulled == unit->GetGUID(); }

private:
    // Logic cost LG6b: the possible-targets list of one calculation (GrindTargetValue.cpp)
    struct Listed;

    uint32 GetTargetingPlayerCount(Unit* unit);
    // picked: the awareness pick was asked (AW54), so the caller asks no other assist count; listed: the calculation's
    // list, shared by its passes
    Unit* FindTargetForGrinding(uint32 assistCount, bool& picked, Listed& listed);
    void NoteLeft(uint64 guid, AwarenessRules::TargetAnswer const& answer, std::uint32_t worth, bool careful);
    void KeepValues();

    ObjectGuid _pulled;  // AV8, Pulls

    // AW14: when each left candidate's `target` row was written (raw guid -> time()), pruned when a row is written
    std::unordered_map<uint64, std::time_t> _leftRows;
    // Questing-2 QS25b: the signature the bot's kill values were last checked against, and when
    std::uint64_t _valuesLog{0};
    uint32 _valuesCheckMs{0};
};

#endif
