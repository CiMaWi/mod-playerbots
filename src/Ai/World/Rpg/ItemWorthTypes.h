/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMWORTHTYPES_H
#define _PLAYERBOT_ITEMWORTHTYPES_H

#include <array>
#include <cstdint>

// The level bands' slot worth defaults (ItemWorthRules.h), the part WorldTravelConfig.h holds.
namespace WorldTravel
{
constexpr uint32_t LEVEL_BAND_COUNT = 5;
// A bot's own earning rate counts within these percents of its band's e. The floor carries a bot over hours of rest.
// The ceiling is there for a broken record only: no real income comes near it, a rich bot's included. An hour of the
// income record weighs half after EARN_HALF_LIFE_HOURS [E]
constexpr uint32_t EARN_FLOOR_PERCENT = 50;
constexpr uint32_t EARN_CEILING_PERCENT = 1000;
constexpr uint32_t EARN_HALF_LIFE_HOURS = 4;

// The defaults of one level band, used until a bot has measured its own numbers
struct SlotBand
{
    uint32_t LootSlotsPerHour = 0;     // r: looted items per hour that need a new slot
    uint32_t TripMinutes = 0;          // t: minutes per inventory trip
    uint32_t EarnCopperPerMinute = 0;  // e: what a minute of the bot's time is worth
    uint32_t BagHorizonHours = 0;      // the hours before the bot would replace a bag it buys now
    uint32_t EarnFloorPercent = EARN_FLOOR_PERCENT;
    uint32_t EarnCeilingPercent = EARN_CEILING_PERCENT;
    uint32_t EarnHalfLifeHours = EARN_HALF_LIFE_HOURS;
};

using SlotBandTable = std::array<SlotBand, LEVEL_BAND_COUNT>;

// e of bands 1-19 and 20-39 from the worlds' measure (w7/w8 earned 71-89 and 250-270 copper a minute: the midpoints,
// economy EC4). Band 40-59 from w7 too (economy 2 ED1): its median is about 2,200, but the value stays below it, so
// that its floor (750) is what the poorest tenth earns at 40-42. No bot was at
// 60 to 80 yet: they take the last measured value, since no one earns less after level 60 than before
constexpr SlotBandTable DEFAULT_SLOT_BANDS = {{
    {15, 10, 80, 20, EARN_FLOOR_PERCENT, EARN_CEILING_PERCENT, EARN_HALF_LIFE_HOURS},
    {20, 10, 260, 30, EARN_FLOOR_PERCENT, EARN_CEILING_PERCENT, EARN_HALF_LIFE_HOURS},
    {25, 8, 1500, 40, EARN_FLOOR_PERCENT, EARN_CEILING_PERCENT, EARN_HALF_LIFE_HOURS},
    {25, 8, 1500, 40, EARN_FLOOR_PERCENT, EARN_CEILING_PERCENT, EARN_HALF_LIFE_HOURS},
    {30, 6, 1500, 100, EARN_FLOOR_PERCENT, EARN_CEILING_PERCENT, EARN_HALF_LIFE_HOURS},
}};
}  // namespace WorldTravel

#endif
