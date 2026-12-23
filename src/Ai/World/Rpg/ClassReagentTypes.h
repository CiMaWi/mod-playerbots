/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CLASSREAGENTTYPES_H
#define _PLAYERBOT_CLASSREAGENTTYPES_H

#include <cstdint>

// The type a snapshot carries of the class reagents (Snapshot::boughtReagents); the rule is ClassReagents.h
namespace ClassReagents
{
// A reagent the bot buys
struct Purchase
{
    std::uint32_t item{0};
    std::uint32_t units{0};  // what the dearest cast takes
    bool spare{false};       // only spare spells take it
};
}  // namespace ClassReagents

#endif
