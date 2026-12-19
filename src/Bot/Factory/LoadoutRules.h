/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTRULES_H
#define _PLAYERBOT_LOADOUTRULES_H

#include <cstdint>
#include <string>
#include <vector>

// Loadout rules (R4, game-free): which "pvp" premade a bot's PvE premade pairs with. The server
// (PlayerbotFactory::PairedPvpSpecNo) and tests/loadout-pairing-selftest.cpp run the same code.
namespace LoadoutRules
{
enum class Role : uint8_t
{
    Healer,
    Tank,
    Melee,
    Ranged
};

enum class PairKind : uint8_t
{
    None,  // the class has no "pvp" premade: no PvP build, the PvE build is used
    Self,  // the PvE premade is itself a "pvp" one
    Tree,  // a "pvp" premade of the same main talent tree
    Role,  // none of that tree: a "pvp" premade of the same role
    Draw   // neither: drawn from the bot's seed
};

// One premade of a class: its name, the talent tree its link spends in first (-1 when unknown), its role
struct Premade
{
    std::string name;
    int32_t tree = -1;
    Role role = Role::Melee;
};

struct Pairing
{
    int32_t index = -1;  // the paired premade's 0-based index in the table, -1 for none
    PairKind kind = PairKind::None;
};

inline bool IsPvpName(std::string const& name) { return name.find("pvp") != std::string::npos; }

// The role of a class's talent tree (cls: the class id, tree: 0-2); a druid's feral tree splits by the premade's name
inline Role RoleOf(uint8_t cls, int32_t tree, std::string const& name)
{
    switch (cls)
    {
        case 1:  // warrior
            return tree == 2 ? Role::Tank : Role::Melee;
        case 2:  // paladin
            return tree == 0 ? Role::Healer : (tree == 1 ? Role::Tank : Role::Melee);
        case 3:  // hunter
        case 8:  // mage
        case 9:  // warlock
            return Role::Ranged;
        case 4:  // rogue
            return Role::Melee;
        case 5:  // priest
            return tree == 2 ? Role::Ranged : Role::Healer;
        case 6:  // death knight
            return tree == 0 ? Role::Tank : Role::Melee;
        case 7:  // shaman
            return tree == 0 ? Role::Ranged : (tree == 1 ? Role::Melee : Role::Healer);
        case 11:  // druid
            if (tree == 0)
                return Role::Ranged;
            if (tree == 2)
                return Role::Healer;
            return name.find("bear") != std::string::npos ? Role::Tank : Role::Melee;
        default:
            return Role::Melee;
    }
}

// The "pvp" premade paired with premade pveIndex: the one of the same main tree (the same role first among those);
// else the one of the same role; else one drawn from the seed (the same seed, the same pick). No "pvp" premade
// at all: none. Pure: the same inputs give the same answer.
inline Pairing PairPvpSpec(std::vector<Premade> const& premades, uint32_t pveIndex, uint32_t seed)
{
    Pairing result;
    if (pveIndex >= premades.size())
        return result;

    Premade const& pve = premades[pveIndex];
    if (IsPvpName(pve.name))
    {
        result.index = int32_t(pveIndex);
        result.kind = PairKind::Self;
        return result;
    }

    std::vector<uint32_t> pvp;
    for (uint32_t i = 0; i < premades.size(); ++i)
        if (!premades[i].name.empty() && IsPvpName(premades[i].name))
            pvp.push_back(i);
    if (pvp.empty())
        return result;

    int32_t byTree = -1;
    int32_t byRole = -1;
    for (uint32_t i : pvp)
    {
        bool const sameRole = premades[i].role == pve.role;
        if (pve.tree >= 0 && premades[i].tree == pve.tree && (byTree < 0 || sameRole))
        {
            if (byTree < 0 || premades[byTree].role != pve.role)
                byTree = int32_t(i);
        }
        if (sameRole && byRole < 0)
            byRole = int32_t(i);
    }
    if (byTree >= 0)
    {
        result.index = byTree;
        result.kind = PairKind::Tree;
    }
    else if (byRole >= 0)
    {
        result.index = byRole;
        result.kind = PairKind::Role;
    }
    else
    {
        uint32_t const mixed = (seed + pveIndex) * 2654435761u;
        result.index = int32_t(pvp[(mixed >> 16) % pvp.size()]);
        result.kind = PairKind::Draw;
    }
    return result;
}

// The lasting per-bot event a random bot's two-group setup leaves (WLO1b), set once at its creation or first login
constexpr char const* SecondGroupEvent = "dual_spec";

// Whether a bot's login sets up its second talent group: a random bot not stamped yet, or with fewer than two groups
inline bool SecondGroupSetupDue(bool randomBot, uint32_t stamp, uint8_t groups)
{
    return randomBot && (stamp == 0 || groups < 2);
}

// The 0-based premade a talent group learns: index 0 the PvE spec (specNo, 0-based), index 1 the paired "pvp" premade
// (pvpSpecNo, 1-based as stored; 0 when the class has none, then the PvE spec)
inline uint32_t GroupSpecNo(uint8_t group, uint32_t specNo, uint32_t pvpSpecNo)
{
    return group == 1 && pvpSpecNo ? pvpSpecNo - 1 : specNo;
}
}  // namespace LoadoutRules

#endif
