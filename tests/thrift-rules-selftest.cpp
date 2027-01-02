/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of a healer's thrift in arenas (class matchups VM25): the rule (ThriftRules.h) before and after the
// gates, by size, health and place, and the rows of the healers' tables that ask it through "mana to spare" or "mana to
// strike"

#include <algorithm>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "DruidRestoTable.h"
#include "ElementalTable.h"
#include "HolyTable.h"
#include "RestoTable.h"
#include "ThriftRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL " << what << "\n";
}

bool Asks(spec::Row const& row)
{
    for (std::size_t term = 0; term < row.whenCount; ++term)
        if (row.when[term].atom == spec::Atom::Trigger &&
            (row.when[term].name == "mana to spare" || row.when[term].name == "mana to strike"))
            return true;
    return false;
}

// Every row of the table with one of the actions asks, and no other row does
void CheckTable(spec::TableView const& table, std::string const& name, std::set<std::string> const& dear)
{
    std::set<std::string> asked;
    std::set<std::string> silent;
    for (std::size_t i = 0; i < table.count; ++i)
        (Asks(table.rows[i]) ? asked : silent).insert(std::string(table.rows[i].action));
    Check(asked == dear, name + ": the rows that ask are the dear ones");
    Check(std::none_of(dear.begin(), dear.end(), [&silent](std::string const& one) { return silent.count(one) != 0; }),
          name + ": no dear action has a row that does not ask");
}
}  // namespace

int main()
{
    using ThriftRules::Facts;
    using ThriftRules::Rolls;
    using ThriftRules::Spares;
    Facts const fight{true, true, true, 2};
    Check(Spares(fight), "a healer in an arena with open gates spares");
    Check(!Spares({true, true, false, 2}), "not before the gates open");
    Check(!Spares({false, true, true, 2}), "not a bot that does not heal");
    Check(!Spares({true, false, true, 2}), "not in a battleground");
    Check(!Spares({true, false, false, 0}), "not in the open world or against creatures");
    Check(Spares({true, true, true, 5}), "in 5v5 as well");

    Check(Rolls(fight, 84.0f) && Rolls(fight, 85.0f) && !Rolls(fight, 86.0f), "2v2: Lifebloom at 85 % health or below");
    Check(Rolls({true, true, false, 2}, 100.0f), "2v2 before the gates: on anyone");
    Check(Rolls({true, true, true, 5}, 100.0f) && Rolls({true, true, true, 3}, 100.0f), "3v3 and 5v5: on anyone");
    Check(Rolls({true, false, true, 0}, 100.0f) && Rolls({true, false, false, 0}, 100.0f),
          "a battleground, a creature fight: on anyone");

    CheckTable(paladin::HolyTable.View(), "holy", {"beacon of light on main tank", "exorcism"});
    CheckTable(druid::RestoTable.View(), "restoration druid", {"moonfire", "moonfire on attacker"});
    std::set<std::string> const totems = {"stoneskin totem", "strength of earth totem", "searing totem",
                                          "magma totem",     "flametongue totem",       "wrath of air totem",
                                          "windfury totem"};
    CheckTable(shaman::ElementalTable.View(), "elemental (the shared totem rows; the trigger holds for it)", totems);
    std::set<std::string> resto = totems;
    resto.insert({"purge", "call of the elements", "flame shock", "lightning bolt"});
    CheckTable(shaman::RestoTable.View(), "restoration shaman", resto);

    std::cout << "thrift-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
