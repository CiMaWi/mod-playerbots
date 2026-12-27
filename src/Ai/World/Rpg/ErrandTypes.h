/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDTYPES_H
#define _PLAYERBOT_ERRANDTYPES_H

#include <cstdint>

// The errands' plain types, light enough for a bot's state to hold; the rules over them are ErrandRules.h's
namespace WorldTravel
{
// Append-only: the upkeep needs (WU) shop, train and ride; later plans add mail and the bank (WB), the auction house
// (WA) and town visits (WC)
enum class ErrandKind : uint8_t
{
    TurnIn,
    Sell,
    Repair,
    BuyBag,
    BindHearth,
    LearnFlight,
    Shop,
    Train,
    Ride,
    Weapon,        // a weapon skill at a weapon master (WU15a)
    Mail,          // the bank-mail plan (WB8)
    BankWithdraw,  // due items from the bank
    BankDeposit,   // kept items into the bank
    Tame,          // a hunter without a pet tames a beast at its spawn (upkeep WU21b)
    Stable,        // a hunter stores an unwanted pet at a stable master, then tames a wanted one (upkeep WU21c)
    Profession,    // a profession, its next rank or a recipe at a profession trainer (professions plan)
    Craft,         // a craft at a station: an anvil, a forge or a fire (professions plan)
    Auction,       // listing and buying at an auctioneer (auction plan)
    PvpGear,       // a PvP item bought at a PvP vendor into the PvP set (loadouts WLO6b)
    Charter,       // a guild charter bought or turned in, or an emblem bought, at a guild master (guilds WGU1c)
    GuildBank      // things into and out of the guild's bank (guilds WGU2b)
};
constexpr uint8_t ERRAND_KIND_COUNT = 21;
static_assert(static_cast<uint8_t>(ErrandKind::GuildBank) + 1 == ERRAND_KIND_COUNT, "a count for every errand kind");

struct ErrandPlace
{
    uint32_t MapId = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};
}  // namespace WorldTravel

#endif
