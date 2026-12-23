/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTHANDBRINGS_H
#define _PLAYERBOT_QUESTHANDBRINGS_H

#include <cstdint>
#include <vector>

// Questing-coverage: a kill objective whose creature is a marker that no player fights. The quest's item is set down at
// a place; what it brings there gives the credit, by itself or by the death of foes beside it. No fact of the gather
// ties the item to the credit, so the rows are written by hand
namespace Planner
{
struct HandBring
{
    std::uint32_t quest{0};
    std::uint32_t goal{0};              // the kill objective's creature
    std::uint32_t item{0};              // set down first, before any foe is fought
    std::vector<std::uint32_t> foes{};  // whose deaths beside it count; empty: it gives the credit by itself
    // The creature at whose spawns it is set down, without a spawn the goal's place; 0: at the foes'
    std::uint32_t anchor{0};
};

namespace HandBrings
{
inline std::vector<HandBring> Rows()
{
    return {
        // The totems that catch the spirits of the dying elementals
        {10458, 21092, 30094, {21050}},
        {10458, 21094, 30094, {21061}},
        {10480, 21095, 30094, {21059}},
        {10481, 21096, 30094, {21060}},
        {11169, 23811, 33101, {4344, 4345}, 23811},  // the game takes the totem only inside the quest's own area
        // The crystal that banishes the demons killed beside it
        {11026, 23327, 32696, {19973, 20557, 22195, 22202, 22204, 22286, 22291, 22327}},
        // A keg, a meal and charges, which others come to or which go off
        {10512, 21241, 30353, {}, 19995},
        {10545, 21241, 30353, {}, 19995},
        {11280, 24170, 33441, {}, 23689},
        {11608, 25402, 34710},
        {11608, 25403, 34710},
        {11608, 25404, 34710},
        {11608, 25405, 34710},
        {12652, 28591, 38701, {}, 28565},
        {13239, 31364, 43608},
    };
}
}  // namespace HandBrings
}  // namespace Planner

#endif
