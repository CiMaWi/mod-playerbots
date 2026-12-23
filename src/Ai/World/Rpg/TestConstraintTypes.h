/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TESTCONSTRAINTTYPES_H
#define _PLAYERBOT_TESTCONSTRAINTTYPES_H

#include <bit>
#include <cstdint>

namespace TestConstraints
{
// A set of constraints, one bit per row (TestConstraints.h), in two 64-bit words. There is no conversion back to an
// integer, so a narrower store of a set does not compile
struct Set
{
    std::uint64_t low{0};   // bits 0 to 63
    std::uint64_t high{0};  // bits 64 to 127

    constexpr Set() = default;
    constexpr Set(std::uint64_t word) : low(word) {}  // the literal 0
    constexpr Set(std::uint64_t lowWord, std::uint64_t highWord) : low(lowWord), high(highWord) {}

    constexpr explicit operator bool() const { return (low | high) != 0; }
    friend constexpr bool operator==(Set const&, Set const&) = default;
    friend constexpr Set operator|(Set a, Set b) { return {a.low | b.low, a.high | b.high}; }
    friend constexpr Set operator&(Set a, Set b) { return {a.low & b.low, a.high & b.high}; }
    friend constexpr Set operator~(Set a) { return {~a.low, ~a.high}; }
    constexpr Set& operator|=(Set other) { return *this = *this | other; }
    constexpr Set& operator&=(Set other) { return *this = *this & other; }
};

constexpr int SET_BITS = 128;
constexpr Set Bit(int bit)
{
    return bit < 64 ? Set{std::uint64_t{1} << bit, 0} : Set{0, std::uint64_t{1} << (bit - 64)};
}
constexpr int Count(Set set) { return std::popcount(set.low) + std::popcount(set.high); }
}  // namespace TestConstraints

#endif
