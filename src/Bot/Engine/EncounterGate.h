/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENCOUNTERGATE_H
#define PLAYERBOTS_ENCOUNTERGATE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "EncounterBookRules.h"

// Which rules of an instance strategy a bot plays with (living-world pve-development WPE22): the rules of an encounter
// that nobody cleared stay out of the engine. The table beside a strategy (Strategy::GetEncounterTable) names the
// encounter of each rule. Game-free, so an offline selftest can feed it
namespace EncounterGate
{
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

// The rows of one strategy against what one bot knows
struct Gate
{
    Table Rows;
    bool InstanceKnown;  // every encounter of the instance is opened: decides for a rule that has no row
    EncounterBookRules::View const& Knowledge;

    bool Installs(Kind what, std::string_view name) const
    {
        return Decide([&](Row const& row) { return row.What == what && row.Name == name; });
    }

    // Whether any rule of the kind is installed
    bool InstallsAny(Kind what) const
    {
        return Decide([&](Row const& row) { return row.What == what; });
    }

private:
    template <class Match>
    bool Decide(Match const& match) const
    {
        if (Knowledge.All)
            return true;

        bool listed = false;
        for (Row const& row : Rows)
        {
            if (!match(row))
                continue;
            if (row.Encounter == GENERAL || Knowledge.Knows(row.Encounter))
                return true;
            listed = true;
        }
        return !listed && InstanceKnown;
    }
};

// Deletes the nodes from `first` on that the gate holds back; the others keep their order
template <class Node>
void DropHeld(std::vector<Node*>& nodes, std::size_t first, Kind what, Gate const& gate)
{
    auto const held = std::stable_partition(nodes.begin() + first, nodes.end(),
                                            [&](Node* node) { return gate.Installs(what, node->getName()); });
    for (auto node = held; node != nodes.end(); ++node)
        delete *node;
    nodes.erase(held, nodes.end());
}
}  // namespace EncounterGate

#endif
