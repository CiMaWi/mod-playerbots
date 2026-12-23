/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVETOKENRULES_H
#define _PLAYERBOT_OBJECTIVETOKENRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ObjectiveTable.h"

// What honor and the areas' tokens are worth to a bot (outdoor-pvp-objectives WOP26, WOP26b): the pieces they buy that
// it would wear, and how much nearer a visit brings it to one. Plain data; tests/objective-token-selftest.cpp
namespace Objectives
{
inline constexpr std::size_t TOKEN_PARTS = 5;  // the core's MAX_ITEM_EXTENDED_COST_REQUIREMENTS

struct TokenPart
{
    std::uint32_t item{0};
    std::uint32_t count{0};
};
struct TokenPrice
{
    std::array<TokenPart, TOKEN_PARTS> parts{};
    std::uint32_t honor{0};

    bool AsksTokens() const
    {
        return std::any_of(parts.begin(), parts.end(), [](TokenPart const& part) { return part.item && part.count; });
    }
};
// A piece the bot would wear, for its price
struct TokenWant
{
    std::uint32_t item{0};
    TokenPrice price;
    float worthMinutes{0.0f};  // the upgrade in minutes of play
    std::uint32_t vendor{0};   // the nearest one on the bot's map that trades with it; 0: none
    std::uint32_t copper{0};
    bool inTown{false};  // the vendor stands in a town that changes hands and serves its holders only
};
// What one visit brings in
struct TokenGain
{
    std::vector<TokenPart> items;
    std::uint32_t honor{0};

    void Add(std::uint32_t item, std::uint32_t count)
    {
        for (TokenPart& part : items)
            if (part.item == item)
            {
                part.count += count;
                return;
            }
        items.push_back({item, count});
    }
    std::uint32_t Of(std::uint32_t item) const
    {
        for (TokenPart const& part : items)
            if (part.item == item)
                return part.count;
        return 0;
    }
};

// Kills of enemy players a visit counts on: few, most visits meet no one
inline constexpr std::uint32_t KILLS_PER_VISIT = 1;

// The token a killed enemy player gives in the area (the core's OutdoorPvP scripts); 0: honor alone
constexpr std::uint32_t KillToken(Area area, std::uint8_t side)
{
    switch (area)
    {
        case Area::HellfirePeninsula:
        case Area::Zangarmarsh:
            return side == SIDE_ALLIANCE ? 24579 : 24581;  // Marks of Honor Hold, of Thrallmar
        case Area::Halaa:
            return 26045;  // Halaa Battle Token
        default:
            return 0;
    }
}

// The share of what is still missing for the piece that the gain brings, 0 to 1; 0 when nothing is missing: that piece
// is bought, not earned. `held`: the units of a token the bot carries
template <class Held>
float ShareEarned(TokenPrice const& price, TokenGain const& gain, Held const& held, std::uint32_t honorHeld)
{
    float missing = 0.0f;
    float earned = 0.0f;
    auto const count = [&missing, &earned](std::uint32_t need, std::uint32_t has, std::uint32_t gained)
    {
        if (!need || has >= need)
            return;
        std::uint32_t const lacks = need - has;
        missing += static_cast<float>(lacks) / static_cast<float>(need);
        earned += static_cast<float>(std::min(lacks, gained)) / static_cast<float>(need);
    };
    for (TokenPart const& part : price.parts)
        if (part.item)
            count(part.count, held(part.item), gain.Of(part.item));
    count(price.honor, honorHeld, gain.honor);
    return missing > 0.0f ? earned / missing : 0.0f;
}

// WishFacts::currencyMinutes: the piece the visit brings nearest, by its worth
template <class Held>
float CurrencyMinutes(std::span<TokenWant const> wants, TokenGain const& gain, Held const& held,
                      std::uint32_t honorHeld)
{
    float best = 0.0f;
    for (TokenWant const& want : wants)
        best = std::max(best, std::max(want.worthMinutes, 0.0f) * ShareEarned(want.price, gain, held, honorHeld));
    return best;
}

template <class Held>
bool Affords(TokenPrice const& price, Held const& held, std::uint32_t honorHeld)
{
    return honorHeld >= price.honor && std::all_of(price.parts.begin(), price.parts.end(), [&](TokenPart const& part)
                                                   { return !part.item || held(part.item) >= part.count; });
}

// The piece the bot buys next with its tokens: the best it can pay and has a vendor for. A price in honor alone is the
// loadouts' business. `townHeld`: the bot's side holds the town, as far as the bot knows
template <class Held>
std::optional<std::size_t> ToBuy(std::span<TokenWant const> wants, Held const& held, std::uint32_t honorHeld,
                                 bool townHeld)
{
    std::optional<std::size_t> best;
    for (std::size_t at = 0; at < wants.size(); ++at)
        if (wants[at].worthMinutes > 0.0f && wants[at].vendor && (townHeld || !wants[at].inTown) &&
            wants[at].price.AsksTokens() && Affords(wants[at].price, held, honorHeld) &&
            (!best || wants[at].worthMinutes > wants[*best].worthMinutes))
            best = at;
    return best;
}

// Whether the bot saves the token up: a piece it wants costs it
inline bool Saves(std::span<TokenWant const> wants, std::uint32_t token)
{
    return std::any_of(wants.begin(), wants.end(),
                       [token](TokenWant const& want)
                       {
                           return want.worthMinutes > 0.0f &&
                                  std::any_of(want.price.parts.begin(), want.price.parts.end(),
                                              [token](TokenPart const& part) { return part.item == token; });
                       });
}
}  // namespace Objectives

#endif
