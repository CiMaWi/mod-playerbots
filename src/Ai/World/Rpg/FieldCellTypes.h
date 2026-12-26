/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIELDCELLTYPES_H
#define _PLAYERBOT_FIELDCELLTYPES_H

#include <cmath>
#include <cstdint>

namespace Planner
{
// The 100 yd square of a point and its key: what an order's `cell` and its rows hold
constexpr float FIELD_CELL_YARDS = 100.0f;
constexpr std::int32_t FIELD_CELL_BITS = 24;
constexpr std::uint64_t FIELD_CELL_MASK = (std::uint64_t{1} << FIELD_CELL_BITS) - 1;
constexpr std::uint64_t FIELD_MAP_MASK = 0xFFFF;

// The square's index of one coordinate; floor, so 100.0 is square 1 and -0.01 is square -1
inline std::int32_t FieldCellOf(float coordinate)
{
    return static_cast<std::int32_t>(std::floor(coordinate / FIELD_CELL_YARDS));
}

// Map and the two signed square indices in 64 bits (16 + 24 + 24)
inline std::uint64_t FieldCellKey(std::uint32_t mapId, std::int32_t cellX, std::int32_t cellY)
{
    return ((static_cast<std::uint64_t>(mapId) & FIELD_MAP_MASK) << (2 * FIELD_CELL_BITS)) |
           ((static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellX)) & FIELD_CELL_MASK) << FIELD_CELL_BITS) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellY)) & FIELD_CELL_MASK);
}

inline std::uint64_t FieldCellKeyAt(std::uint32_t mapId, float x, float y)
{
    return FieldCellKey(mapId, FieldCellOf(x), FieldCellOf(y));
}

inline std::uint32_t FieldMapOf(std::uint64_t key) { return static_cast<std::uint32_t>(key >> (2 * FIELD_CELL_BITS)); }

inline std::int32_t FieldSignExtend(std::uint64_t bits)
{
    constexpr std::uint64_t SIGN = std::uint64_t{1} << (FIELD_CELL_BITS - 1);
    return static_cast<std::int32_t>(static_cast<std::int64_t>((bits ^ SIGN)) - static_cast<std::int64_t>(SIGN));
}

inline std::int32_t FieldCellXOf(std::uint64_t key)
{
    return FieldSignExtend((key >> FIELD_CELL_BITS) & FIELD_CELL_MASK);
}

inline std::int32_t FieldCellYOf(std::uint64_t key) { return FieldSignExtend(key & FIELD_CELL_MASK); }
}  // namespace Planner

#endif
