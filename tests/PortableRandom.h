/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright information; released
 * under GNU GPL v2 license, you may redistribute it and/or modify it under version 2 of the License, or (at your
 * option), any later version.
 */

#ifndef _PLAYERBOT_TESTS_PORTABLERANDOM_H
#define _PLAYERBOT_TESTS_PORTABLERANDOM_H

// The standard leaves to each library how std::shuffle uses a generator's draws: libstdc++ takes two positions from one
// draw, the Microsoft library one. Selftests whose generated cases carry pinned counts (made with the Microsoft
// library) shuffle through this instead, so the cases are the same with every compiler. (uniform_int_distribution and
// uniform_real_distribution over a std::mt19937 give the same values with both libraries.)

#include <algorithm>
#include <random>

namespace PortableRandom
{
template <class Iterator>
void Shuffle(Iterator first, Iterator last, std::mt19937& random)
{
#ifdef _MSC_VER
    std::shuffle(first, last, random);
#else
    int count = 2;
    for (Iterator at = first == last ? last : first + 1; at != last; ++at, ++count)
        std::iter_swap(at, first + std::uniform_int_distribution<int>(0, count - 1)(random));
#endif
}
}  // namespace PortableRandom

#endif
