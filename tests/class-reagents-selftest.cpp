/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone harness of the class reagent rule (src/Ai/World/Rpg/ClassReagents.h): which reagents a bot keeps and
// which it buys, on the class spells of the server's Spell.dbc.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "ClassReagents.h"
#include "SpellIdRules.h"

namespace
{
using ClassReagents::Lists;
using ClassReagents::Purchase;
using ClassReagents::Spell;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::cout << "FAIL: " << what << "\n";
}

struct Row
{
    std::uint32_t spell;
    std::uint32_t first;
    std::uint8_t rank;
    int level;
    std::uint32_t item;
    std::uint32_t units;
};

std::vector<Row> const DRUID = {
    {20484, 20484, 1, 20, 17034, 1}, {20739, 20484, 2, 30, 17035, 1}, {20742, 20484, 3, 40, 17036, 1},
    {20747, 20484, 4, 50, 17037, 1}, {20748, 20484, 5, 60, 17038, 1}, {26994, 20484, 6, 69, 22147, 1},
    {48477, 20484, 7, 79, 44614, 1}, {21849, 21849, 1, 50, 17021, 1}, {21850, 21849, 2, 60, 17026, 1},
    {26991, 21849, 3, 70, 22148, 1}, {48470, 21849, 4, 80, 44605, 1},
};
std::vector<Row> const PRIEST = {
    {21562, 21562, 1, 48, 17028, 1}, {21564, 21562, 2, 60, 17029, 1}, {25392, 21562, 3, 70, 17029, 1},
    {48162, 21562, 4, 80, 44615, 1}, {27683, 27683, 1, 56, 17029, 1}, {39374, 27683, 2, 70, 17029, 1},
    {48170, 27683, 3, 77, 44615, 1}, {27681, 27681, 1, 60, 17029, 1}, {32999, 27681, 2, 70, 17029, 1},
    {48074, 27681, 3, 80, 44615, 1}, {1706, 1706, 0, 34, 17056, 1},
};
std::vector<Row> const MAGE = {
    {23028, 23028, 1, 56, 17020, 1}, {27127, 23028, 2, 70, 17020, 1}, {43002, 23028, 3, 80, 17020, 1},
    {43987, 43987, 1, 70, 17020, 2}, {58659, 43987, 2, 80, 17020, 5}, {3561, 3561, 0, 20, 17031, 1},
    {10059, 10059, 0, 40, 17032, 1},
};
std::vector<Row> const PALADIN = {
    {25782, 25782, 1, 52, 21177, 1},
    {19752, 19752, 0, 30, 17033, 1},
};
std::vector<Row> const WARLOCK = {{18540, 18540, 0, 60, 16583, 1}};
std::vector<Row> const SHAMAN = {{20608, 20608, 0, 30, 17030, 1}, {546, 546, 0, 28, 17058, 1}};
std::vector<Row> const DEATH_KNIGHT = {{46584, 46584, 0, 56, 37201, 1}};

Spell Make(Row const& row, bool usable = true, bool free = false)
{
    Spell spell{row.spell, row.first, row.rank, usable, free};
    spell.costs[0] = {row.item, row.units};
    return spell;
}

std::vector<Spell> Book(std::vector<Row> const& rows, int level)
{
    std::vector<Spell> book;
    for (Row const& row : rows)
        if (row.level <= level)
            book.push_back(Make(row));
    return book;
}

std::vector<std::uint32_t> Items(std::vector<Purchase> const& bought)
{
    std::vector<std::uint32_t> items;
    for (Purchase const& purchase : bought)
        items.push_back(purchase.item);
    return items;
}

Purchase Of(Lists const& lists, std::uint32_t item)
{
    for (Purchase const& purchase : lists.bought)
        if (purchase.item == item)
            return purchase;
    return {};
}

using Ids = std::vector<std::uint32_t>;

void Expect(std::string const& who, std::vector<Spell> const& book, Ids const& kept, Ids const& bought)
{
    Lists const lists = ClassReagents::Read(book);
    Check(lists.kept == kept, who + ": kept");
    Check(Items(lists.bought) == bought, who + ": bought");
}

void Druid()
{
    Ids const at69{17026, 22147};  // Wild Thornroot, Flintweed Seed
    Expect("druid 69", Book(DRUID, 69), at69, at69);
    Expect("druid 68 (control)", Book(DRUID, 68), {17026, 17038}, {17026, 17038});
}

void Priest()
{
    // Levitate (Light Feather 17056, from 34) is kept and never bought
    Expect("priest 58", Book(PRIEST, 58), {17028, 17029, 17056}, {17028, 17029});
    Expect("priest 60", Book(PRIEST, 60), {17029, 17056}, {17029});
    Expect("priest 78", Book(PRIEST, 78), {17029, 17056, 44615}, {17029, 44615});
    Expect("priest 80", Book(PRIEST, 80), {17056, 44615}, {44615});
}

void Mage()
{
    Lists const at60 = ClassReagents::Read(Book(MAGE, 60));
    Expect("mage 60", Book(MAGE, 60), {17020, 17031, 17032}, {17020, 17031});
    Check(Of(at60, 17031).spare, "mage 60: the teleport rune is spare");
    Check(!Of(at60, 17020).spare, "mage 60: arcane powder is not spare (control)");
    Check(Of(ClassReagents::Read(Book(MAGE, 70)), 17020).units == 2, "mage 70: 2 powders a cast (control)");
    Check(Of(ClassReagents::Read(Book(MAGE, 80)), 17020).units == 5, "mage 80: 5 powders a cast");
}

void Others()
{
    Expect("paladin 40", Book(PALADIN, 40), {17033}, {});
    Expect("paladin 52 (control)", Book(PALADIN, 52), {17033, 21177}, {21177});
    Expect("warlock, Ritual of Doom", Book(WARLOCK, 60), {16583}, {});
    Expect("shaman 30, the passive Reincarnation and water walking", Book(SHAMAN, 30), {17030, 17058}, {17030, 17058});
    Expect("death knight, Raise Dead", Book(DEATH_KNIGHT, 56), {37201}, {37201});
    Check(ClassReagents::PaidBy(ClassReagents::RAISE_DEAD) == ClassReagents::RAISE_DEAD_COST &&
              ClassReagents::PaidBy(20484) == 20484,
          "Raise Dead pays what its cost spell costs");
}

void SpecAndGlyph()
{
    Row const rank5{20748, 20484, 5, 60, 17038, 1};
    Row const rank6{26994, 20484, 6, 69, 22147, 1};
    for (std::uint8_t const specMask : {std::uint8_t(2), std::uint8_t(1)})
    {
        bool const usable = SpellIdRules::Usable(false, true, specMask, 0);
        Ids const items{specMask == 1 ? 22147u : 17038u};
        Expect(specMask == 1 ? "rank of the active spec (control)" : "rank of the other spec",
               {Make(rank5), Make(rank6, usable)}, items, items);
    }
    // A glyph makes the highest rank free: the lower one is not cast either
    Expect("free highest rank", {Make(rank5), Make(rank6, true, true)}, {}, {});
    Expect("no glyph (control)", {Make(rank5), Make(rank6)}, {22147}, {22147});
}

// The rule without the rank test: every spell's reagents
Ids EveryRank(std::vector<Spell> const& book)
{
    Ids items;
    for (Spell const& spell : book)
        if (spell.usable && !spell.free)
            items.push_back(spell.costs[0].item);
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    return items;
}

// Every item bought is kept, and no kept item belongs only to a rank below the highest usable one of its chain
bool Holds(std::vector<Spell> const& book, Ids const& kept, Ids const& bought)
{
    std::map<std::uint32_t, std::uint8_t> top;
    for (Spell const& spell : book)
        if (spell.usable)
            top[spell.first] = std::max(top[spell.first], spell.rank);

    for (std::uint32_t const item : bought)
        if (!std::binary_search(kept.begin(), kept.end(), item))
            return false;

    return std::all_of(kept.begin(), kept.end(),
                       [&](std::uint32_t item)
                       {
                           return std::any_of(book.begin(), book.end(),
                                              [&](Spell const& spell)
                                              {
                                                  return spell.usable && !spell.free &&
                                                         spell.rank == top[spell.first] && spell.costs[0].item == item;
                                              });
                       });
}

void RandomBooks()
{
    std::mt19937 rng(64);
    auto const roll = [&rng](std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); };
    std::uint32_t const firsts[] = {20484, 21849, 23028, 3561, 18540, 1706};
    int broken = 0;
    int brokenEveryRank = 0;
    for (int round = 0; round < 2000; ++round)
    {
        std::vector<Spell> book;
        for (std::uint32_t const first : firsts)
        {
            std::uint32_t const ranks = roll(4);
            for (std::uint32_t rank = 1; rank <= ranks; ++rank)
                book.push_back(Make({first + rank - 1, first, static_cast<std::uint8_t>(rank), 0, 100 + roll(12), 1},
                                    roll(4) != 0, roll(6) == 0));
        }
        std::shuffle(book.begin(), book.end(), rng);
        Lists const lists = ClassReagents::Read(book);
        broken += !Holds(book, lists.kept, Items(lists.bought));
        brokenEveryRank += !Holds(book, EveryRank(book), {});
    }
    Check(broken == 0, "random books: the invariants hold (" + std::to_string(broken) + " broken)");
    Check(brokenEveryRank > 0, "random books: the rule without the rank test fails them (control)");
}
}  // namespace

int main()
{
    Druid();
    Priest();
    Mage();
    Others();
    SpecAndGlyph();
    RandomBooks();
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
