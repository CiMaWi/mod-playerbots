/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveTokenRules.h (outdoor-pvp-objectives WOP26, WOP26b)

#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "ObjectiveTokenRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}
}  // namespace

using namespace Objectives;

int main()
{
    constexpr std::uint32_t MARK = 24579;
    constexpr std::uint32_t OTHER = 26044;
    std::map<std::uint32_t, std::uint32_t> bags;
    auto const held = [&bags](std::uint32_t item) { return bags.count(item) ? bags.at(item) : 0u; };
    auto const near = [](float a, float b) { return std::abs(a - b) < 0.01f; };

    std::vector<TokenWant> wants;
    TokenGain gain;
    gain.Add(MARK, 2);
    gain.Add(MARK, 1);
    Check(gain.items.size() == 1 && gain.Of(MARK) == 3 && !gain.Of(OTHER), "a visit's gains add up");
    Check(CurrencyMinutes(wants, gain, held, 0) == 0.0f, "with nothing to buy a token is worth nothing");

    TokenWant ring{1, {}, 60.0f, 5, 0};
    ring.price.parts[0] = {MARK, 15};
    wants.push_back(ring);
    float const none = CurrencyMinutes(wants, gain, held, 0);
    bags[MARK] = 9;
    float const some = CurrencyMinutes(wants, gain, held, 0);
    bags[MARK] = 12;
    float const last = CurrencyMinutes(wants, gain, held, 0);
    Check(near(none, 12.0f) && near(some, 30.0f) && near(last, 60.0f), "the fewer tokens lack, the more one is worth");
    bags[MARK] = 14;
    Check(near(CurrencyMinutes(wants, gain, held, 0), 60.0f), "more than it lacks is worth no more than the piece");
    bags[MARK] = 15;
    Check(CurrencyMinutes(wants, gain, held, 0) == 0.0f, "a piece it can pay is bought, not earned");

    // Honor goes through the same function
    std::vector<TokenWant> const honor = {{2, {.honor = 1000}, 50.0f, 5}};
    TokenGain battle;
    battle.honor = 100;
    Check(near(CurrencyMinutes(honor, battle, held, 0), 5.0f) && near(CurrencyMinutes(honor, battle, held, 900), 50.0f),
          "honor counts like a token");
    Check(CurrencyMinutes(honor, gain, held, 0) == 0.0f, "a token the piece does not cost brings nothing");

    // Two parts: the visit brings one of them
    TokenWant belt{3, {}, 40.0f, 0, 0};
    belt.price.parts[0] = {MARK, 20};
    belt.price.parts[1] = {OTHER, 1};
    bags[MARK] = 10;
    std::vector<TokenWant> const both = {belt};
    float const half = CurrencyMinutes(both, gain, held, 0);
    bags[OTHER] = 1;
    Check(half > 0.0f && half < CurrencyMinutes(both, gain, held, 0), "a part it cannot earn there lowers the worth");

    // The choice at the vendor
    bags = {{MARK, 14}};
    Check(!ToBuy(wants, held, 0, true), "one short buys nothing");
    bags[MARK] = 30;
    TokenWant trinket{4, {}, 90.0f, 5, 0};
    trinket.price.parts[0] = {MARK, 30};
    wants.push_back(trinket);
    Check(ToBuy(wants, held, 0, true) == std::optional<std::size_t>(1), "the better of two it can pay");
    bags[MARK] = 29;
    Check(ToBuy(wants, held, 0, true) == std::optional<std::size_t>(0), "the one it can pay");
    Check(!ToBuy(honor, held, 5000, true), "honor's goods are the loadouts' business");
    wants[1].price.honor = 10;
    bags[MARK] = 30;
    Check(ToBuy(wants, held, 0, true) == std::optional<std::size_t>(0) &&
              ToBuy(wants, held, 10, true) == std::optional<std::size_t>(1),
          "a price in both needs both");

    wants[0].inTown = true;
    Check(!ToBuy(wants, held, 0, false) && ToBuy(wants, held, 0, true), "a town's vendor serves its holders only");
    wants[0].inTown = false;
    wants[1].price.honor = 0;
    wants[1].vendor = 0;
    Check(ToBuy(wants, held, 0, true) == std::optional<std::size_t>(0), "a piece without a vendor blocks no other");
    Check(Saves(wants, MARK) && !Saves(wants, OTHER) && !Saves(std::vector<TokenWant>{}, MARK),
          "it saves the tokens of the pieces it wants");
    wants[0].worthMinutes = wants[1].worthMinutes = 0.0f;
    Check(!Saves(wants, MARK), "not those of a piece without worth");

    Check(KillToken(Area::HellfirePeninsula, SIDE_ALLIANCE) != KillToken(Area::HellfirePeninsula, SIDE_HORDE) &&
              KillToken(Area::Halaa, SIDE_HORDE) && !KillToken(Area::Silithus, SIDE_HORDE),
          "the kills' tokens by area and side");

    std::cout << "objective-token: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
