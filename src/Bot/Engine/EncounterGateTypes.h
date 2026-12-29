/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENCOUNTERGATETYPES_H
#define PLAYERBOTS_ENCOUNTERGATETYPES_H

#include <cstdint>
#include <span>
#include <string_view>

namespace EncounterBookRules
{
struct View;  // EncounterBookRules.h
}

// The table of an instance strategy (Strategy::GetEncounterTable), apart from the gate's rules (EncounterGate.h), so
// that Strategy.h and PlayerbotAI.h include types only. Game-free
namespace EncounterGate
{
struct Gate;  // EncounterGate.h

enum class Kind : uint8_t
{
    Trigger,     // by TriggerNode::getName
    Multiplier,  // by Multiplier::getName
    Exclusion    // by the name the strategy gives to Strategy::Exclude
};

// The encounter of a rule that is never held back: ground danger, devices on the way, creatures of no encounter
constexpr uint32_t GENERAL = 0;

struct Row
{
    Kind What;
    std::string_view Name;
    uint32_t Encounter;  // a DungeonEncounter id; a rule of several encounters has a row for each
};

using Table = std::span<Row const>;
}  // namespace EncounterGate

#endif
