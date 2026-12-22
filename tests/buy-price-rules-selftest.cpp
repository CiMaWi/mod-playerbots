/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the gold an offer charges (src/Ai/Base/Actions/BuyPriceRules.h, content treadmill WCT4): a gold-only
// offer charges the discounted buy price, a token-only offer no gold, a token offer whose item asks for gold both.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Actions tests/buy-price-rules-selftest.cpp

#include <cstdio>

#include "BuyPriceRules.h"

namespace
{
using namespace BuyPriceRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAIL: %s\n", what);
}

void TestGoldOnly()
{
    Check(GoldCharged(800, 1.0f, false, false) == 800, "gold only: the buy price");
    Check(GoldCharged(800, 0.9f, false, false) == 720, "gold only: the discounted price");
    Check(GoldCharged(801, 0.9f, false, false) == 720, "gold only: rounded down");
    Check(GoldCharged(800, 1.0f, false, true) == 800, "gold only: the flag changes nothing");
}

void TestTokenOnly()
{
    Check(GoldCharged(1000, 1.0f, true, false) == 0, "token only: no gold budgeted");
    Check(GoldCharged(1000, 0.9f, true, false) == 0, "token only: the discount changes nothing");
}

void TestTokenAndGold()
{
    Check(GoldCharged(1000, 1.0f, true, true) == 1000, "token plus gold by the flag: the buy price");
    Check(GoldCharged(1000, 0.9f, true, true) == 900, "token plus gold by the flag: the discounted price");
}

void TestFree()
{
    Check(GoldCharged(0, 1.0f, false, false) == 0, "no buy price: no gold");
    Check(GoldCharged(0, 0.9f, true, true) == 0, "no buy price with a token and the flag: no gold");
}

void TestPvpCurrency()
{
    Check(!ShopMaySpend(true, 15000, 0), "keeper shop: an honor offer is refused");
    Check(!ShopMaySpend(true, 0, 1200), "keeper shop: an arena point offer is refused");
    Check(!ShopMaySpend(true, 9000, 600), "keeper shop: honor and arena points together are refused");
    Check(ShopMaySpend(true, 0, 0), "keeper shop: a token or rating offer stays the core's test");
    Check(ShopMaySpend(false, 15000, 1200), "a named command or a led bot's shop may spend both");
}
}  // namespace

int main()
{
    TestGoldOnly();
    TestTokenOnly();
    TestTokenAndGold();
    TestFree();
    TestPvpCurrency();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
