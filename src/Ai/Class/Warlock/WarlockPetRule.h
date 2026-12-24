/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WARLOCKPETRULE_H
#define _PLAYERBOT_WARLOCKPETRULE_H

#include <array>
#include <cstdint>

// The warlock's pet rule (class combat KC11d-1, KC11d-2, KC.34): which pet a warlock wants by band, spec and group,
// and which pet may be summoned now. Pure functions: the callers pass what they read.
namespace WarlockPetRule
{
// A pet is summonable when its spell is known, a shard is held where the spell takes one, and the mana pays the cast
constexpr bool Summonable(bool spellKnown, bool spellTakesShard, uint32_t shards, uint32_t mana, uint32_t manaCost)
{
    return spellKnown && (!spellTakesShard || shards > 0) && mana >= manaCost;
}

enum class Pet : uint8_t
{
    None,
    Imp,
    Voidwalker,
    Succubus,
    Felhunter,
    Felguard
};
inline constexpr size_t PET_COUNT = 6;

// The talent tab the bot plays (the factory's WARLOCK_TAB_* order)
enum class Tab : uint8_t
{
    Affliction,
    Demonology,
    Destruction
};

// The level each summon is learned at (the Felguard is a 41-point talent, so 50 at the earliest): a pool bot lowered
// below it keeps the spell, and the band still decides
constexpr uint32_t LearnLevel(Pet pet)
{
    switch (pet)
    {
        case Pet::Imp:
            return 1;
        case Pet::Voidwalker:
            return 10;
        case Pet::Succubus:
            return 20;
        case Pet::Felhunter:
            return 30;
        case Pet::Felguard:
            return 50;
        default:
            return UINT32_MAX;
    }
}

struct Facts
{
    uint32_t level = 1;
    Tab tab = Tab::Affliction;
    bool grouped = false;
    bool amongPlayers = false;            // a battleground or an arena
    std::array<bool, PET_COUNT> knows{};  // by Pet: the summon spell is known
    Pet handSet = Pet::None;              // a hand-set pet strategy (`nc +voidwalker`)
};

constexpr bool Has(Facts const& facts, Pet pet)
{
    return facts.knows[static_cast<size_t>(pet)] && facts.level >= LearnLevel(pet);
}

// The pet the bot wants (KC.34): a hand-set pet wins; solo the Voidwalker from 10, for Demonology the Felguard once it
// has it; in a group (the Voidwalker's Torment would pull from the tank) Affliction the Felhunter, Destruction the
// Imp, Demonology the Felguard, else the Felhunter; the Imp below every other choice. In a battleground or an arena
// Destruction brings the Felhunter too, grouped or not (class matchups VM10): it silences a cast and takes magic off
constexpr Pet PetFor(Facts const& facts)
{
    if (facts.handSet != Pet::None)
        return facts.handSet;
    if (facts.amongPlayers && facts.tab == Tab::Destruction && Has(facts, Pet::Felhunter))
        return Pet::Felhunter;
    if (!facts.grouped)
    {
        if (facts.tab == Tab::Demonology && Has(facts, Pet::Felguard))
            return Pet::Felguard;
        if (Has(facts, Pet::Voidwalker))
            return Pet::Voidwalker;
    }
    else if (facts.tab == Tab::Affliction && Has(facts, Pet::Felhunter))
        return Pet::Felhunter;
    else if (facts.tab == Tab::Demonology)
    {
        if (Has(facts, Pet::Felguard))
            return Pet::Felguard;
        if (Has(facts, Pet::Felhunter))
            return Pet::Felhunter;
    }
    return Has(facts, Pet::Imp) ? Pet::Imp : Pet::None;
}

// The summon to cast now: none while the wanted pet is out; the wanted pet when it is summonable; without any pet the
// Imp, which takes no shard; else the pet out stays (a pet changes only when the wanted one can be summoned)
constexpr Pet SummonFor(Pet wanted, Pet out, bool anyPetOut, bool wantedSummonable, bool impSummonable)
{
    if (wanted == Pet::None || (anyPetOut && out == wanted))
        return Pet::None;
    if (wantedSummonable)
        return wanted;
    if (!anyPetOut && impSummonable)
        return Pet::Imp;
    return Pet::None;
}
}  // namespace WarlockPetRule

#endif
