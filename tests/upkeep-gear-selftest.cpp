/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of which gear a bot's enchants and gems are for (PvP arena ladder VL22,
// src/Mgr/Item/UpkeepGearRules.h), over a bot's slots as the two readers walk them: a stored PvP set is listed, every
// worn piece before it; a bot without one, or that wears it, reads the worn pieces as before; the PvP weights go with
// the set. Controls: the old reading (worn pieces only) misses the set. Exit code 1 on a failed check
#include <array>
#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "UpkeepGearRules.h"

namespace
{
using UpkeepGear::Body;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL " << what << "\n";
}

struct Piece
{
    int id;
};

constexpr std::size_t SLOTS = 19;
constexpr std::size_t HEAD = 0;
constexpr std::size_t CHEST = 4;
constexpr std::size_t HANDS = 9;
constexpr std::size_t MAIN_HAND = 15;

struct Bot
{
    std::array<Piece*, SLOTS> worn{};
    std::array<Piece*, SLOTS> stored{};
    bool setWorn = false;

    UpkeepGear::Bodies Bodies() const
    {
        bool any = false;
        for (Piece const* piece : stored)
            any = any || piece;
        return UpkeepGear::InOrder(any, setWorn);
    }
};

// The pieces in the readers' order
std::vector<int> Read(Bot const& bot)
{
    std::vector<int> ids;
    for (Body const body : bot.Bodies())
        for (std::size_t slot = 0; slot < SLOTS; ++slot)
            if (Piece const* piece = UpkeepGear::Listed(body, bot.worn[slot], bot.stored[slot]))
                ids.push_back(piece->id);
    return ids;
}

std::vector<int> ReadBeside(Bot const& bot, Body body)
{
    std::vector<int> ids;
    for (std::size_t slot = 0; slot < SLOTS; ++slot)
        if (Piece const* piece = UpkeepGear::Beside(body, bot.worn[slot], bot.stored[slot]))
            ids.push_back(piece->id);
    return ids;
}
}  // namespace

int main()
{
    std::array<Piece, 6> pieces{{{1}, {2}, {3}, {11}, {12}, {13}}};
    Bot bot;
    bot.worn[HEAD] = &pieces[0];
    bot.worn[CHEST] = &pieces[1];
    bot.worn[MAIN_HAND] = &pieces[2];
    std::vector<int> const wornOnly{1, 2, 3};

    Check(Read(bot) == wornOnly, "no set: the worn pieces, as before");
    Check(ReadBeside(bot, Body::Worn) == wornOnly, "no set: the worn pieces count for a gem's condition");

    bot.stored[HEAD] = &pieces[3];
    bot.stored[HANDS] = &pieces[4];
    Check(Read(bot) == std::vector<int>({1, 2, 3, 11, 12}), "a stored set is listed, every worn piece before it");
    Check(Read(bot) != wornOnly, "control: the worn pieces alone miss the set");
    Check(ReadBeside(bot, Body::Worn) == wornOnly, "a worn piece's gem counts the worn pieces only");
    Check(ReadBeside(bot, Body::PvpSet) == std::vector<int>({11, 2, 12, 3}),
          "a set piece's gem counts the set, and the worn piece of a slot the set leaves");

    // The set is put on: its pieces are the worn ones, what is left in the store waits
    bot.setWorn = true;
    Check(Read(bot) == wornOnly, "a worn set: the worn pieces once, no second body");

    Check(!UpkeepGear::PvpWeights(Body::Worn, false), "weights: the PvE gear by the bot's own");
    Check(UpkeepGear::PvpWeights(Body::PvpSet, false), "weights: the stored set by PvP's");
    Check(UpkeepGear::PvpWeights(Body::Worn, true), "weights: the set while it is worn, by PvP's");

    std::cout << "upkeep-gear: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
