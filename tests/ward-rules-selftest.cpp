/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR15 (WardRules.h): whom the enemies go for, and how long the ward stays on a member.

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "WardRules.h"

using namespace WardRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL: " << what << "\n";
}

Member Of(std::uint32_t enemies, float toughness)
{
    Member member;
    member.enemies = enemies;
    member.toughness = toughness;
    return member;
}

Member Ward(std::uint32_t enemies, float toughness, std::uint32_t aloneMs)
{
    Member member = Of(enemies, toughness);
    member.ward = true;
    member.aloneMs = aloneMs;
    return member;
}

std::size_t PickOf(std::vector<Member> const& members) { return Pick(members); }
}  // namespace

int main()
{
    constexpr float CLOTH = 20000.0f;
    constexpr float PLATE = 45000.0f;

    Check(PickOf({}) == 0, "nobody there");
    Check(PickOf({Of(0, PLATE), Of(0, CLOTH)}) == 1, "before the fight who falls first");
    Check(PickOf({Of(2, PLATE), Of(1, CLOTH)}) == 0, "whom most enemies aim at");
    Check(PickOf({Of(1, PLATE), Of(1, CLOTH)}) == 1, "as many on both: who falls first");

    Check(PickOf({Ward(0, PLATE, LEFT_ALONE_MS), Of(1, CLOTH)}) == 1, "left alone: the ward goes on");
    Check(PickOf({Ward(0, PLATE, LEFT_ALONE_MS - 1), Of(1, CLOTH)}) == 0, "a short look away changes nothing");
    Check(PickOf({Ward(0, PLATE, LEFT_ALONE_MS), Of(0, CLOTH)}) == 0, "nobody in trouble: it stays");
    Check(PickOf({Ward(1, PLATE, 0), Of(2, CLOTH)}) == 0, "one more enemy on the other: it stays");
    Check(PickOf({Ward(1, PLATE, 0), Of(1 + MANY_MORE, CLOTH)}) == 1, "many more: it goes");
    Check(PickOf({Of(3, PLATE), Ward(1, CLOTH, 0), Of(1, CLOTH)}) == 0, "the order of the members does not matter");

    Member hidden = Of(3, CLOTH);
    hidden.seen = false;
    Check(PickOf({hidden, Of(0, PLATE)}) == 1, "a member out of sight is not picked");
    Check(PickOf({hidden}) == 1, "all out of sight: nobody");
    Member lost = Ward(0, PLATE, LEFT_ALONE_MS - 1);
    lost.seen = false;
    Check(PickOf({lost, Of(3, CLOTH)}) == 0, "a ward behind a corner for a moment stays the ward");
    lost.aloneMs = LEFT_ALONE_MS;
    Check(PickOf({lost, Of(1, CLOTH)}) == 1, "out of sight for longer: the next one");

    std::cout << "ward-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
