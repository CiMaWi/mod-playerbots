/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TOTEMRULES_H
#define PLAYERBOTS_TOTEMRULES_H

#include <cstdint>

// PvP targets VG24 (VG.17): what an enemy player's totem is worth to a bot that has an instant strike to spare. Pure:
// the caller reads the facts, all of them visible to a player.
namespace TotemRules
{
constexpr std::uint32_t ONE_HIT_HEALTH = 200;  // [E] a totem with more health than this takes more than one strike
constexpr float OWN_HURT_HEALTH_PCT = 60.0f;   // [E] a priest with less does not pay for a strike with health
constexpr float NEAR_YD = 8.0f;                // [E] a totem that burns its surroundings counts more within this
constexpr float MELEE_REACH_YD = 8.0f;         // [E] a melee bot is busy with a target within this
constexpr float RANGED_REACH_YD = 44.0f;       // [E] and any other bot within this, the longest range

struct Sides
{
    bool ownFear = false;    // a class of the bot's side makes enemies flee
    bool ownPoison = false;  // or puts poisons or diseases on them
    bool ownMelee = false;   // damage dealers of either side
    bool ownCaster = false;
    bool enemyMelee = false;
    bool enemyCaster = false;
};

enum class Worth : std::uint8_t
{
    None,
    Little,
    Some,
    Much
};

// By the first rank of the spell that set it. Mana Tide is not here: it takes more than one strike
constexpr Worth WorthOf(std::uint32_t firstRank, Sides const& sides, float distance)
{
    switch (firstRank)
    {
        case 30706:  // Totem of Wrath
            return Worth::Much;
        case 8177:  // Grounding
            return sides.ownCaster ? Worth::Much : Worth::None;
        case 8143:  // Tremor
            return sides.ownFear ? Worth::Much : Worth::None;
        case 2484:  // Earthbind
            return sides.ownMelee ? Worth::Much : Worth::None;
        case 8170:  // Cleansing
            return sides.ownPoison ? Worth::Much : Worth::Little;
        case 8512:  // Windfury
            return sides.enemyMelee ? Worth::Much : Worth::None;
        case 8075:  // Strength of Earth
            return sides.enemyMelee ? Worth::Some : Worth::None;
        case 3738:  // Wrath of Air
        case 8227:  // Flametongue
            return sides.enemyCaster ? Worth::Some : Worth::None;
        case 5394:  // Healing Stream
            return Worth::Some;
        case 8190:  // Magma
            return distance < NEAR_YD ? Worth::Some : Worth::Little;
        case 5675:  // Mana Spring
        case 3599:  // Searing
            return Worth::Little;
        default:
            return Worth::None;
    }
}

// A strike costs a global cooldown, so it is made only while the bot can do nothing to its own target
constexpr bool Spare(bool target, bool inSight, float distance, bool melee)
{
    return !target || !inSight || distance >= (melee ? MELEE_REACH_YD : RANGED_REACH_YD);
}
}  // namespace TotemRules

#endif
