/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PIECEWORTHRULES_H
#define _PLAYERBOT_PIECEWORTHRULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// A piece is worth what it is (item-use WI22a, WI.17). An owned piece counts its template, its permanent enchant, the
// gems in its sockets and its socket bonus when they activate it; a socket without a gem keeps the flat factor the
// template score gives every socket. A piece with no gem in any socket keeps the template's whole socket treatment
// (bonus and flat factor), so a piece as it comes from a vendor or a loot table scores as its template does, and an
// unadorned owned piece scores exactly as before. No credit for an enchant or gem the bot might add later. Pure and
// std only: StatsWeightCalculator reads the counts, tests/piece-worth-selftest.cpp checks the rule and the compare
namespace PieceWorth
{
constexpr std::size_t SOCKETS = 3;      // MAX_GEM_SOCKETS
constexpr float SOCKET_FACTOR = 0.03f;  // each socket without a gem raises a positive score by 3 %

// A piece's sockets and what sits in them, as the calculator reads them off an item
struct Sockets
{
    std::array<bool, SOCKETS> socket{};  // the template has a socket in that place
    std::array<bool, SOCKETS> gem{};     // a gem sits in that place's enchant slot (a prismatic socket's too)
    bool gemsFit = false;                // Item::GemsFitSockets: every socket holds a gem of a fitting colour
};

// What of the sockets the score counts
struct Counted
{
    bool bonus = true;              // the template's socket bonus
    std::uint32_t flatSockets = 0;  // sockets valued by the flat factor
};

inline Counted CountOf(Sockets const& sockets)
{
    Counted counted;
    bool anyGem = false;
    for (std::size_t i = 0; i < SOCKETS; ++i)
    {
        anyGem = anyGem || sockets.gem[i];
        if (sockets.socket[i] && !sockets.gem[i])
            ++counted.flatSockets;
    }
    counted.bonus = !anyGem || sockets.gemsFit;
    return counted;
}

inline float FlatFactor(Counted const& counted) { return 1.0f + SOCKET_FACTOR * counted.flatSockets; }

// The parts of a piece's score, each as the spec's weights value it alone
struct Parts
{
    float stats = 0.0f;                 // the template's stats (random property included), no socket bonus
    float enchant = 0.0f;               // the permanent enchant
    std::array<float, SOCKETS> gems{};  // the gem in each place
    float bonus = 0.0f;                 // the template's socket bonus
};

// The piece's score as the calculator builds it when no cap bends the weights: the counted parts summed, then the flat
// factor on the sockets without a gem; a score at or below 0 takes no factor (StatsWeightCalculator::CalculateItem)
inline float ScoreOf(Sockets const& sockets, Parts const& parts)
{
    Counted const counted = CountOf(sockets);
    float sum = parts.stats + parts.enchant + (counted.bonus ? parts.bonus : 0.0f);
    for (std::size_t i = 0; i < SOCKETS; ++i)
        if (sockets.gem[i])
            sum += parts.gems[i];
    return sum > 0.0f ? sum * FlatFactor(counted) : sum;
}
}  // namespace PieceWorth

#endif
