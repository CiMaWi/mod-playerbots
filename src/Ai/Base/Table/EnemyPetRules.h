/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENEMYPETRULES_H
#define PLAYERBOTS_ENEMYPETRULES_H

#include <cstdint>

// PvP targets VG25 (VG.17): what an enemy player's pet is worth to a control, on the scale of the control plan (an
// enemy healer 3, another caster 1). Bots do not attack pets: as targets beside players these lost in every trial.
// Pure: the caller reads the facts, all of them visible to a player.
namespace EnemyPetRules
{
constexpr float LOW_HEALTH = 0.35f;  // [E] a pet below this that a mate attacks dies soon

enum class Kind : std::uint8_t
{
    Other,
    Hunter,
    Imp,
    Voidwalker,
    Succubus,
    Felhunter,
    Felguard,
    WaterElemental,
    Ghoul
};

struct Facts
{
    Kind kind = Kind::Other;
    float health = 1.0f;    // share of its maximum
    bool attacked = false;  // the bot or a mate attacks it
    bool fights = false;    // it has a victim
};

// By the creature's entry; a hunter's pet has the entry of the beast it was
constexpr Kind KindOf(std::uint32_t entry, bool hunters)
{
    switch (entry)
    {
        case 416:
            return Kind::Imp;
        case 1860:
            return Kind::Voidwalker;
        case 1863:
            return Kind::Succubus;
        case 417:
            return Kind::Felhunter;
        case 17252:
            return Kind::Felguard;
        case 510:
        case 37994:
            return Kind::WaterElemental;
        case 26125:
            return Kind::Ghoul;
        default:
            return hunters ? Kind::Hunter : Kind::Other;
    }
}

// Damage would end the control, or the pet is gone before it pays
constexpr bool DiesSoon(Facts const& facts) { return facts.attacked && facts.health < LOW_HEALTH; }

// 0: not worth a control
constexpr float ControlWorth(Facts const& facts)
{
    if (facts.attacked || !facts.fights)
        return 0.0f;
    switch (facts.kind)
    {
        case Kind::Felguard:
            return 0.8f;
        case Kind::Felhunter:
        case Kind::WaterElemental:
            return 0.6f;
        case Kind::Hunter:
        case Kind::Succubus:
            return 0.5f;
        case Kind::Ghoul:
        case Kind::Imp:
            return 0.3f;
        default:
            return 0.0f;
    }
}
}  // namespace EnemyPetRules

#endif
