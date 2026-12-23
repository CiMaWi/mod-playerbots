/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYKINDS_H
#define PLAYERBOTS_ENEMYKINDS_H

#include <cstddef>
#include <cstdint>

// The words for what an enemy player can do and how it fights: the enemy picture answers in them (EnemyPictureRules.h)
// and the spec tables' terms ask in them (SpecTable.h). Pure
namespace EnemyPictureRules
{
// A kind of tool, one bit each
enum Tool : std::uint32_t
{
    Interrupt = 1u << 0,
    Silence = 1u << 1,
    Stun = 1u << 2,
    Fear = 1u << 3,  // what a fear ward stops, a tremor ends
    Disorient = 1u << 4,
    Root = 1u << 5,
    Snare = 1u << 6,
    Closer = 1u << 7,  // brings the enemy into its reach
    Escape = 1u << 8,  // takes it out of the other's reach, or out of a snare
    Stealth = 1u << 9,
    Immunity = 1u << 10,
    Defence = 1u << 11,
    BreakControl = 1u << 12,  // ends a control on it, or keeps one off
    Burst = 1u << 13,
    Disarm = 1u << 14,
    StopSpell = 1u << 15,  // takes a spell away: reflection, grounding, the shell
    ManaAttack = 1u << 16,
    Reset = 1u << 17,   // clears the clocks of other tools
    Horror = 1u << 18,  // no ward and no tremor
    Charm = 1u << 19,   // charm and sleep: a tremor ends them, a ward does not stop them
    BigHeal = 1u << 20  // a heal, or what makes one instant, that turns a fight and has a clock
};
constexpr std::size_t TOOL_KINDS = 21;

// How the enemy fights, as seen
enum class Style : std::uint8_t
{
    Unknown,
    Melee,
    Ranged,
    Healer
};

// A mask of styles, for a question that takes several
constexpr std::uint32_t StyleBit(Style style) { return 1u << static_cast<std::uint8_t>(style); }
}  // namespace EnemyPictureRules

#endif
