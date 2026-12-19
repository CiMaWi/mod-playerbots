/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the PvE-to-PvP premade pairing (src/Bot/Factory/LoadoutRules.h): over the conf.dist premade
// table of every class every non-pvp premade gets a "pvp" premade; the table prints per class which pairs came by
// tree, by role or by draw; synthetic tables prove each branch (role, draw, none); the same inputs, the same answer.
#include <iostream>
#include <string>
#include <vector>

#include "LoadoutRules.h"

using LoadoutRules::PairKind;
using LoadoutRules::Premade;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

struct Entry
{
    char const* name;
    int tree;
};

struct ClassTable
{
    char const* cls;
    uint8_t id;
    std::vector<Entry> entries;
};

std::vector<Premade> Build(ClassTable const& t)
{
    std::vector<Premade> out;
    for (Entry const& e : t.entries)
        out.push_back({e.name, e.tree, LoadoutRules::RoleOf(t.id, e.tree, e.name)});
    return out;
}

char const* KindName(PairKind k)
{
    switch (k)
    {
        case PairKind::None:
            return "none";
        case PairKind::Self:
            return "self";
        case PairKind::Tree:
            return "tree";
        case PairKind::Role:
            return "role";
        case PairKind::Draw:
            return "draw";
    }
    return "?";
}

// conf.dist's premade tables (names in table order, main tree of each premade's link)
std::vector<ClassTable> const tables = {
    {"warrior", 1, {{"arms", 0}, {"fury", 1}, {"prot", 2}, {"arms pvp", 0}, {"fury pvp", 1}, {"prot pvp", 2}}},
    {"paladin", 2, {{"holy", 0}, {"prot", 1}, {"ret", 2}, {"holy pvp", 0}, {"prot pvp", 1}, {"ret pvp", 2}}},
    {"hunter", 3, {{"bm", 0}, {"mm", 1}, {"surv", 2}, {"bm pvp", 0}, {"mm pvp", 1}, {"surv pvp", 2}}},
    {"rogue", 4, {{"as", 0}, {"combat", 1}, {"subtlety", 2}, {"as pvp", 0}, {"combat pvp", 1}, {"sub pvp", 2}}},
    {"priest", 5, {{"disc", 0}, {"holy", 1}, {"shadow", 2}, {"disc pvp", 0}, {"holy pvp", 1}, {"shadow pvp", 2}}},
    {"death knight",
     6,
     {{"blood", 0},
      {"frost", 1},
      {"unholy", 2},
      {"double aura blood", 0},
      {"blood pvp", 0},
      {"frost pvp", 1},
      {"unholy pvp", 2}}},
    {"shaman", 7, {{"ele", 0}, {"enh", 1}, {"resto", 2}, {"ele pvp", 0}, {"enh pvp", 1}, {"resto pvp", 2}}},
    {"mage",
     8,
     {{"arcane", 0},
      {"fire", 1},
      {"frost", 2},
      {"frostfire", 2},
      {"arcane pvp", 0},
      {"fire pvp", 1},
      {"frost pvp", 2}}},
    {"warlock", 9, {{"affli", 0}, {"demo", 1}, {"destro", 2}, {"affli pvp", 0}, {"demo pvp", 1}, {"destro pvp", 2}}},
    {"druid",
     11,
     {{"balance", 0}, {"bear", 1}, {"resto", 2}, {"cat", 1}, {"balance pvp", 0}, {"cat pvp", 1}, {"resto pvp", 2}}},
};

void ProveConfTable()
{
    for (ClassTable const& t : tables)
    {
        std::vector<Premade> const premades = Build(t);
        std::string row = std::string(t.cls) + ":";
        for (uint32_t i = 0; i < premades.size(); ++i)
        {
            if (LoadoutRules::IsPvpName(premades[i].name))
                continue;
            LoadoutRules::Pairing const p = LoadoutRules::PairPvpSpec(premades, i, 12345);
            bool const ok = p.index >= 0 && LoadoutRules::IsPvpName(premades[p.index].name);
            Check(ok, std::string(t.cls) + " " + premades[i].name + " gets a pvp premade");
            Check(p.kind == PairKind::Tree, std::string(t.cls) + " " + premades[i].name + " pairs by tree");
            Check(p.index == LoadoutRules::PairPvpSpec(premades, i, 12345).index,
                  std::string(t.cls) + " " + premades[i].name + " is stable");
            row += " " + premades[i].name + "->" + (ok ? premades[p.index].name : "-") + "(" + KindName(p.kind) + ")";
        }
        std::cout << row << "\n";
    }
}

void ProveBranches()
{
    // A pvp premade of the same tree is preferred; the role breaks a tie among several of that tree
    std::vector<Premade> tie = {{"a", 1, LoadoutRules::Role::Melee},
                                {"x pvp", 1, LoadoutRules::Role::Tank},
                                {"y pvp", 1, LoadoutRules::Role::Melee}};
    LoadoutRules::Pairing p = LoadoutRules::PairPvpSpec(tie, 0, 1);
    Check(p.kind == PairKind::Tree && p.index == 2, "tree tie: the same role wins");

    // No pvp premade of the tree: the same role
    std::vector<Premade> role = {{"a", 0, LoadoutRules::Role::Healer},
                                 {"b pvp", 1, LoadoutRules::Role::Melee},
                                 {"c pvp", 2, LoadoutRules::Role::Healer}};
    p = LoadoutRules::PairPvpSpec(role, 0, 1);
    Check(p.kind == PairKind::Role && p.index == 2, "no tree match: the pvp premade of the same role");

    // Neither tree nor role: a draw from the seed, stable, and varying over seeds
    std::vector<Premade> draw = {{"a", 0, LoadoutRules::Role::Healer},
                                 {"b pvp", 1, LoadoutRules::Role::Melee},
                                 {"c pvp", 2, LoadoutRules::Role::Ranged},
                                 {"d pvp", 1, LoadoutRules::Role::Tank}};
    bool seen[4] = {false, false, false, false};
    bool stable = true;
    bool allDraw = true;
    for (uint32_t seed = 0; seed < 200; ++seed)
    {
        p = LoadoutRules::PairPvpSpec(draw, 0, seed);
        allDraw = allDraw && p.kind == PairKind::Draw && p.index >= 1;
        stable = stable && p.index == LoadoutRules::PairPvpSpec(draw, 0, seed).index;
        if (p.index >= 0 && p.index < 4)
            seen[p.index] = true;
    }
    Check(allDraw, "no tree or role match: a draw, always a pvp premade");
    Check(stable, "the draw is the same for the same seed");
    Check(!seen[0] && seen[1] && seen[2] && seen[3], "the draw reaches every pvp premade over the seeds");

    // No pvp premade: none; an unknown index: none; a pvp premade pairs with itself
    std::vector<Premade> none = {{"a", 0, LoadoutRules::Role::Melee}, {"b", 1, LoadoutRules::Role::Melee}};
    p = LoadoutRules::PairPvpSpec(none, 0, 1);
    Check(p.kind == PairKind::None && p.index == -1, "a class without a pvp premade has none");
    p = LoadoutRules::PairPvpSpec(none, 9, 1);
    Check(p.kind == PairKind::None && p.index == -1, "an index outside the table has none");
    p = LoadoutRules::PairPvpSpec(tie, 1, 1);
    Check(p.kind == PairKind::Self && p.index == 1, "a pvp premade pairs with itself");

    // A premade whose tree is unknown still pairs by role
    std::vector<Premade> unknown = {{"a", -1, LoadoutRules::Role::Ranged}, {"b pvp", 0, LoadoutRules::Role::Ranged}};
    p = LoadoutRules::PairPvpSpec(unknown, 0, 1);
    Check(p.kind == PairKind::Role && p.index == 1, "an unknown tree pairs by role");

    // Druid feral splits by name
    Check(LoadoutRules::RoleOf(11, 1, "bear") == LoadoutRules::Role::Tank, "druid bear is a tank");
    Check(LoadoutRules::RoleOf(11, 1, "cat") == LoadoutRules::Role::Melee, "druid cat is melee");
}

// WLO1b: when a login sets up the second group, and which premade each group learns
void ProveSecondGroup()
{
    Check(LoadoutRules::SecondGroupSetupDue(true, 0, 1), "an unstamped random bot with one group is set up");
    Check(LoadoutRules::SecondGroupSetupDue(true, 0, 2), "an unstamped random bot with two groups is set up");
    Check(LoadoutRules::SecondGroupSetupDue(true, 1, 1), "a stamped random bot back on one group is set up again");
    Check(!LoadoutRules::SecondGroupSetupDue(true, 1, 2), "a stamped random bot with two groups is left alone");
    Check(!LoadoutRules::SecondGroupSetupDue(false, 0, 1), "another bot keeps the server's rule");
    Check(LoadoutRules::GroupSpecNo(0, 2, 5) == 2, "group index 0 learns the PvE spec");
    Check(LoadoutRules::GroupSpecNo(1, 2, 5) == 4, "group index 1 learns the paired pvp premade (stored 1-based)");
    Check(LoadoutRules::GroupSpecNo(1, 2, 0) == 2, "without a pvp premade group index 1 copies the PvE spec");
}
}  // namespace

int main()
{
    ProveConfTable();
    ProveBranches();
    ProveSecondGroup();
    std::cout << "loadout-pairing: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
