/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMWORTHRULES_H
#define _PLAYERBOT_ITEMWORTHRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "ItemWorthTypes.h"

// The Player-free rules of item worth, slot worth, destroying for space, buying bags and inventory errands for
// persistent bots. All worth is in copper. Header-only so tests/item-worth-selftest.cpp checks the same code the server
// runs.
namespace WorldTravel
{
// The highest level of each band: 1-19, 20-39, 40-59, 60-69, 70-80
constexpr std::array<uint32_t, LEVEL_BAND_COUNT> LEVEL_BAND_TOP = {19, 39, 59, 69, 80};
// The worth of an item that is never destroyed for space
constexpr uint32_t WORTH_PRICELESS = std::numeric_limits<uint32_t>::max();
// What the bot saves by having an item it uses, when the item has no buy price: vendors sell at about four times
// what they pay
constexpr uint32_t BUY_PER_SELL_PRICE = 4;
constexpr float MINUTES_PER_HOUR = 60.0f;
constexpr uint32_t MS_PER_HOUR = 3600000;
// A bot's own loot and loss rates are measured over windows of this length
constexpr uint32_t MEASURE_WINDOW_MS = MS_PER_HOUR;
constexpr uint32_t PERCENT = 100;

inline uint32_t LevelBand(uint32_t level)
{
    for (uint32_t band = 0; band < LEVEL_BAND_COUNT; ++band)
        if (level <= LEVEL_BAND_TOP[band])
            return band;

    return LEVEL_BAND_COUNT - 1;
}

// How an item counts when space runs short
enum class SpaceClass : uint8_t
{
    Sell,      // worth what a vendor pays now (later the auction or disenchant value)
    Use,       // an upgrade, consumable, reagent or ammo the bot uses: worth what it saves the bot
    Kept,      // gear the bank rule keeps for a later level (BankRules.h): worth its later worth
    Priceless  // quest and kept items, upgrades, the hearthstone: never destroyed
};

struct ItemFacts
{
    bool Quest = false;  // a quest item or a quest starter
    bool Kept = false;   // kept on purpose (exact quest amount, stock to keep), or banked with its later worth unknown
    bool Hearthstone = false;
    bool Upgrade = false;         // an equipment upgrade
    bool Used = false;            // a consumable, reagent, tradeskill item or ammo the bot uses
    uint32_t LaterWorthEach = 0;  // kept by the bank rule for a later level: one item's later worth; 0 = not
};

inline SpaceClass ClassifyForSpace(ItemFacts const& facts)
{
    if (facts.Quest || facts.Kept || facts.Hearthstone || facts.Upgrade)
        return SpaceClass::Priceless;
    if (facts.LaterWorthEach)
        return SpaceClass::Kept;

    return facts.Used ? SpaceClass::Use : SpaceClass::Sell;
}

// The kept stock (planner PN49, PN.53): what a full bag gives up last. The hearthstone stays whole; usable ammunition
// up to what upkeep's stock rule keeps of it (UpkeepNeeds::KeepOf), food and water up to what item use's demand keeps
// (its wanted stock, at least the grouped amount: DemandKeep's keepUnits). Every destroy for space passes kept units
// over; the units beyond them, and ammunition the bot does not shoot, are ordinary items
struct KeptStockFacts
{
    bool Hearthstone = false;
    bool UsableAmmo = false;  // ammunition the stock rule decides (it keeps none the ranged weapon does not shoot)
    bool Provision = false;   // food or water demand keeps
};

inline uint32_t KeptUnits(KeptStockFacts const& facts, uint32_t stockKeep, uint32_t held)
{
    if (facts.Hearthstone)
        return held;

    return facts.UsableAmmo || facts.Provision ? std::min(stockKeep, held) : 0;
}

// One item's stacks in the bags' order: a stack the kept units not yet met reach into stays whole (true), the later
// stacks may go; keptLeft falls by the stack
inline bool TakeKeptStack(uint32_t& keptLeft, uint32_t stack)
{
    bool const kept = keptLeft > 0;
    keptLeft -= std::min(keptLeft, stack);
    return kept;
}

// sellMultiplier: what a vendor pays this bot per copper of the item's sell price; laterWorthEach: one Kept item's
// later worth; useWorthEach: one Use item's worth to this bot (item use WI9a, demand's worth per unit), 0: the buy
// price or the sell price times BUY_PER_SELL_PRICE; outletWorthEach: what one Sell item's best buyer other than the
// vendor brings (an enchanter's disenchant, DisenchantWorth, or a listing's expected proceeds, dungeons WF12a), counted
// when it beats the vendor
inline uint32_t ItemWorth(SpaceClass spaceClass, uint32_t sellPrice, uint32_t buyPrice, uint32_t count,
                          float sellMultiplier, uint32_t laterWorthEach = 0, uint32_t useWorthEach = 0,
                          uint32_t outletWorthEach = 0)
{
    if (spaceClass == SpaceClass::Priceless)
        return WORTH_PRICELESS;

    double each = std::max(sellPrice * static_cast<double>(std::max(sellMultiplier, 0.0f)),
                           static_cast<double>(spaceClass == SpaceClass::Sell ? outletWorthEach : 0));
    if (spaceClass == SpaceClass::Use)
        each = useWorthEach ? static_cast<double>(useWorthEach)
                            : std::max<double>(buyPrice, static_cast<double>(sellPrice) * BUY_PER_SELL_PRICE);
    else if (spaceClass == SpaceClass::Kept)
        each = laterWorthEach;

    double const total = each * std::max<uint32_t>(count, 1);
    return static_cast<uint32_t>(std::min(total, static_cast<double>(WORTH_PRICELESS - 1)));
}

// The disenchant outlet (professions WR12): one expected yield of a disenchant and one unit's worth to the bot
struct OutletYield
{
    double expected = 0.0;  // units one cast is expected to give
    uint32_t worthEach = 0;
};

// One yield unit's worth to the bot: what its own use of it saves (the skill path's material cost), what a vendor
// pays, or what a listing at the auction is expected to bring (Market::View::ProceedsOf, auction house WA7a: 0
// without a typical price, so a bot without a market values as before)
inline uint32_t YieldWorthEach(uint32_t useCopper, uint32_t vendorCopper, uint32_t otherBuyerCopper)
{
    return std::max({useCopper, vendorCopper, otherBuyerCopper});
}

// What disenchanting one item is worth: its expected yields at their worth to the bot
inline uint32_t DisenchantWorth(std::span<OutletYield const> yields)
{
    double worth = 0.0;
    for (OutletYield const& yield : yields)
        worth += std::max(yield.expected, 0.0) * yield.worthEach;
    return static_cast<uint32_t>(std::min(worth, static_cast<double>(WORTH_PRICELESS - 1)));
}

// An enchanter disenchants an item only when its materials are worth more than the item sells for now
inline bool DisenchantPays(uint32_t disenchantWorth, uint32_t sellNow) { return disenchantWorth > sellNow; }

// What a carried item is, for whether full bags may give it up at all, whatever it is worth
struct RoomFacts
{
    bool OwnedQuestItem = false;  // a quest item the bot owns (OwnedQuestItem)
    bool QuestItem = false;       // a quest item by its template; one the bot does not own is an ordinary item
    bool Tool = false;            // a profession's tool
    bool Bag = false;             // a bag or a quiver
    bool Key = false;
    bool Hearthstone = false;
    bool Charter = false;  // a guild charter: the founder's guild hangs on it (guilds WGU1c)
    bool Conjured = false;
    bool Usable = false;
    bool VendorPrice = false;
};

// An item no destroy for room takes. A usable conjured one is worth nothing at a vendor and would go first, and its
// caster conjures it again as soon as a slot is free (NR6); an unusable one may go. Any other thing without a vendor
// price is often one the bot cannot get back
constexpr bool StaysInBags(RoomFacts const& facts)
{
    if (facts.OwnedQuestItem || facts.Tool || facts.Bag || facts.Key || facts.Hearthstone || facts.Charter)
        return true;
    if (facts.Conjured)
        return facts.Usable;

    return !facts.VendorPrice && !facts.QuestItem;
}

struct SpaceCandidate
{
    uint32_t Worth = 0;
    bool Protected = false;  // an item that stays (StaysInBags, the kept stock) or a slot that cannot take the loot
    bool ForLater = false;   // gear the bank rule keeps for a later level: its worth is its later worth
};

// A quest's reward pushes out no upgrade and no gear for a later level; better loot may push out the latter
constexpr bool StaysAtHandIn(SpaceCandidate const& candidate)
{
    return candidate.Protected || candidate.ForLater || candidate.Worth == WORTH_PRICELESS;
}

constexpr int32_t NO_VICTIM = -1;

// ITEM_CLASS_KEY (RoomCandidates.cpp asserts the match; this header is free of the core)
constexpr uint32_t KEY_ITEM_CLASS = 13;

// A key outside the keyring has no vendor price, and nothing gets it back
constexpr bool KeptFromRoom(uint32_t itemClass) { return itemClass == KEY_ITEM_CLASS; }

// The index of the lowest-worth item that may be destroyed (the first of equal ones), or NO_VICTIM
inline int32_t LowestWorthVictim(std::vector<SpaceCandidate> const& candidates)
{
    int32_t victim = NO_VICTIM;
    for (size_t index = 0; index < candidates.size(); ++index)
    {
        SpaceCandidate const& candidate = candidates[index];
        if (candidate.Protected || candidate.Worth == WORTH_PRICELESS)
            continue;

        if (victim == NO_VICTIM || candidate.Worth < candidates[victim].Worth)
            victim = static_cast<int32_t>(index);
    }

    return victim;
}

struct DestroyForSpaceInput
{
    bool InInstance = false;   // no outlet in a dungeon, raid or battleground
    bool TripWorthIt = false;  // in the world, an inventory trip is worth more than destroying (WT3 decides)
    uint32_t LootWorth = 0;
    uint32_t VictimWorth = 0;
    uint32_t MarginPercent = 0;  // in the world the loot must beat the victim by this much
};

// A full bot destroys its lowest-worth item for better loot when no outlet is near: always in an instance, in the
// world only when no trip is worth it and the loot beats the victim by the margin
inline bool ShouldDestroyFor(DestroyForSpaceInput const& in)
{
    if (in.VictimWorth == WORTH_PRICELESS || in.LootWorth == 0)
        return false;

    if (in.InInstance)
        return in.LootWorth > in.VictimWorth;

    if (in.TripWorthIt)
        return false;

    uint64_t const needed = static_cast<uint64_t>(in.VictimWorth) * (PERCENT + in.MarginPercent);
    return static_cast<uint64_t>(in.LootWorth) * PERCENT > needed;
}

// The bot's travel shares (upkeep plan WU14, §3.8): the minutes per hour of play on route legs that a riding rank
// shortens. A walk leg counts whole, mounted or not (a rank saves its ratio of the time at the bot's best speed now);
// transport and taxi legs count nothing (no mount shortens them). The flight shares count where a flying mount would
// fly: fly legs, and walk legs in an open flying area, ridden on the ground until the bot flies there
enum TravelShare : uint8_t
{
    TRAVEL_WALK,       // every walk leg: the ground ranks shorten it
    TRAVEL_FLIGHT,     // fly legs; walk legs in an open flying area outside Northrend (inside it with cold weather)
    TRAVEL_NORTHREND,  // fly and walk legs in Northrend's open flying areas: cold weather flying flies the walked ones
    TRAVEL_SHARES
};
constexpr uint32_t TRAVEL_MAP_NORTHREND = 571;

enum class LegKind : uint8_t
{
    Other,  // a transport, a taxi or a no-op leg
    Walk,
    Fly
};

// The shares a done or failed leg counts towards, as bits (1 << TravelShare). openFlying: the leg ended in an area
// where flying mounts fly (FlightMap's open areas); coldWeather: the bot knows cold weather flying
constexpr uint8_t LegShares(LegKind kind, uint32_t mapId, bool openFlying, bool coldWeather)
{
    constexpr uint32_t walk = 1u << TRAVEL_WALK;
    constexpr uint32_t flight = 1u << TRAVEL_FLIGHT;
    constexpr uint32_t northrend = 1u << TRAVEL_NORTHREND;
    bool const inNorthrend = mapId == TRAVEL_MAP_NORTHREND;
    uint32_t shares = 0;
    if (kind == LegKind::Fly)
        shares = inNorthrend ? flight | northrend : flight;
    else if (kind == LegKind::Walk && !openFlying)
        shares = walk;
    else if (kind == LegKind::Walk && !inNorthrend)
        shares = walk | flight;
    else if (kind == LegKind::Walk)
        shares = coldWeather ? walk | flight | northrend : walk | northrend;
    return static_cast<uint8_t>(shares);
}

// A bot's rolling measurements (in memory, per login). Until the first window closes the band defaults apply.
struct SlotMeasure
{
    bool WindowStarted = false;
    uint32_t WindowStartMs = 0;
    float WindowSlots = 0.0f;
    float WindowLostCopper = 0.0f;
    bool HasOwn = false;
    float LootSlotsPerHour = 0.0f;   // r
    float LostCopperPerHour = 0.0f;  // d: destroyed or left behind for lack of space
    bool HasTrip = false;
    float TripMinutes = 0.0f;  // t: from the start of an errand to the end of its vendor visit
    // The needs' levels the trigger last spoke (NeedLevel, LevelRose) and its last look at the gear and the needs
    uint8_t BagsSpoken = 0;
    uint8_t RepairSpoken = 0;
    uint8_t NeedsSpoken = 0;
    uint8_t BankMailSpoken = 0;
    uint8_t MasterSpoken = 0;  // the guild master's task (GuildRules::MasterTask, its order is its level)
    uint8_t FavourSpoken = 0;  // what a guildmate waits for (guilds WGU4c): the last look's step of it
    bool Looked = false;
    uint32_t LookMs = 0;
    uint8_t BagsWantedPercent = 0;  // the bot's own pressure share, set at each look (Goals::ErrandPressurePercent)
    // The vendor of the last errand check, for TripWorthIt while looting
    bool HasVendor = false;
    uint32_t VendorMapId = 0;
    float VendorX = 0.0f;
    float VendorY = 0.0f;
    float VendorZ = 0.0f;
    // Consumable use per upkeep stock kind (upkeep plan WU6, UpkeepNeeds::SampleUse): the stock the last vendor visit
    // ended with, what it was counted by (the pet's diet, the ammo type and grade; 0 = unknown) and the use per hour
    // measured from its falls since; 0 = not measured yet (the default applies)
    static constexpr std::size_t USE_KINDS = 9;  // Planner::UPKEEP_STOCK_COUNT
    bool UseNoted = false;
    uint32_t UseNotedMs = 0;
    std::array<uint32_t, USE_KINDS> UseStock{};
    std::array<uint32_t, USE_KINDS> UseBasis{};
    std::array<float, USE_KINDS> UsePerHour{};
    // The travel shares (NoteTravelLeg): the leg milliseconds of the open window per share and the measured minutes
    // per hour; until the first window closes the needs read the default walk share and no flight
    bool TravelStarted = false;
    uint32_t TravelStartMs = 0;
    std::array<float, TRAVEL_SHARES> TravelWindowMs{};
    bool HasTravel = false;
    std::array<float, TRAVEL_SHARES> TravelMinutesPerHour{};
    // The income record (AddIncome): the open window's copper, and the copper and online minutes of the closed windows,
    // each window weighed down by its age; until the first window closes e is the band's
    bool IncomeStarted = false;
    uint32_t IncomeStartMs = 0;
    float IncomeWindowCopper = 0.0f;
    bool HasIncome = false;
    float IncomeCopper = 0.0f;
    float IncomeMinutes = 0.0f;
    // The auction sales whose money a queued mail take will pay (NoteSale, TakeSale): the money hook sees no mail, so
    // the take notes a sale's copper and the hook counts the next mail money of that amount as income
    static constexpr std::size_t SALE_NOTES = 4;
    std::array<uint32_t, SALE_NOTES> SaleCopper{};
    std::array<uint32_t, SALE_NOTES> SaleDeposit{};  // of it the returned deposit, no income (EC.7)
    uint8_t SaleNext = 0;
};

// Closes a window that is at least MEASURE_WINDOW_MS old; the new rates are the average of the old ones and the
// window's (nowMs from a wrapping millisecond clock)
inline void RollWindow(SlotMeasure& measure, uint32_t nowMs)
{
    if (!measure.WindowStarted)
    {
        measure.WindowStarted = true;
        measure.WindowStartMs = nowMs;
        return;
    }

    uint32_t const elapsed = nowMs - measure.WindowStartMs;
    if (elapsed < MEASURE_WINDOW_MS)
        return;

    float const hours = static_cast<float>(elapsed) / MS_PER_HOUR;
    float const slots = measure.WindowSlots / hours;
    float const lost = measure.WindowLostCopper / hours;
    if (measure.HasOwn)
    {
        measure.LootSlotsPerHour = (measure.LootSlotsPerHour + slots) / 2.0f;
        measure.LostCopperPerHour = (measure.LostCopperPerHour + lost) / 2.0f;
    }
    else
    {
        measure.HasOwn = true;
        measure.LootSlotsPerHour = slots;
        measure.LostCopperPerHour = lost;
    }

    measure.WindowStartMs = nowMs;
    measure.WindowSlots = 0.0f;
    measure.WindowLostCopper = 0.0f;
}

inline void AddLootSlots(SlotMeasure& measure, uint32_t nowMs, float slots)
{
    RollWindow(measure, nowMs);
    measure.WindowSlots += slots;
}

// The slots a stored loot stack adds to the loot rate: a grey is sold and destroyed at once (mod-junk-to-gold), so it
// fills none
inline float LootSlotsFilled(bool grey, float newSlots) { return grey ? 0.0f : newSlots; }

inline void AddLostWorth(SlotMeasure& measure, uint32_t nowMs, uint32_t copper)
{
    RollWindow(measure, nowMs);
    if (copper != WORTH_PRICELESS)
        measure.WindowLostCopper += static_cast<float>(copper);
}

// The worth an open leaves for lack of room (upkeep WU36): counted at the open that first leaves its target, not at the
// later ones (the target stays in the bot's loot list as left, LootInteraction::LeftForRoom)
inline void AddLeftWorth(SlotMeasure& measure, uint32_t nowMs, uint32_t copper, bool alreadyLeft)
{
    if (!alreadyLeft)
        AddLostWorth(measure, nowMs, copper);
}

// A done or failed leg's time (shares: LegShares' bits). The first window starts where the first leg started, so
// that leg lies inside it; a leg ending at least MEASURE_WINDOW_MS after the window's start closes it, and the new
// shares are the average of the old ones and the window's (at most the whole hour; nowMs from a wrapping clock)
inline void NoteTravelLeg(SlotMeasure& measure, uint8_t shares, uint32_t legMs, uint32_t nowMs)
{
    if (!measure.TravelStarted)
    {
        measure.TravelStarted = true;
        measure.TravelStartMs = nowMs - legMs;
    }
    for (std::size_t share = 0; share < TRAVEL_SHARES; ++share)
        if (shares & (1u << share))
            measure.TravelWindowMs[share] += static_cast<float>(legMs);

    uint32_t const elapsed = nowMs - measure.TravelStartMs;
    if (elapsed < MEASURE_WINDOW_MS)
        return;

    for (std::size_t share = 0; share < TRAVEL_SHARES; ++share)
    {
        float const minutes =
            std::min(measure.TravelWindowMs[share] / static_cast<float>(elapsed) * MINUTES_PER_HOUR, MINUTES_PER_HOUR);
        float& rate = measure.TravelMinutesPerHour[share];
        rate = measure.HasTravel ? (rate + minutes) / 2.0f : minutes;
        measure.TravelWindowMs[share] = 0.0f;
    }
    measure.HasTravel = true;
    measure.TravelStartMs = nowMs;
}

struct SlotRates
{
    float LootSlotsPerHour = 0.0f;     // r
    float TripMinutes = 0.0f;          // t
    float LostCopperPerHour = 0.0f;    // d
    float EarnCopperPerMinute = 0.0f;  // e
};

// The minutes of a finished errand; t is the average of the old value and the new trip
inline void AddTripMinutes(SlotMeasure& measure, float minutes)
{
    measure.TripMinutes = measure.HasTrip ? (measure.TripMinutes + minutes) / 2.0f : minutes;
    measure.HasTrip = true;
}

// The minutes a stop takes at its place (NQ8): the planner's visit too (Planner::Goals::VISIT_MINUTES)
constexpr float STOP_VISIT_MINUTES = 1.0f;

// Every copper the bot receives (economy EC.7: loot, vendor, quest, the auction after its cut; money that only comes
// back, a returned bid or a refunded deposit, is none) over its online minutes, rest and travel included. A window
// closes at the first call at least MEASURE_WINDOW_MS after its start; the closed windows weigh half per
// EarnHalfLifeHours of age, so recent hours weigh more. A call with no copper starts or closes the clock (nowMs from a
// wrapping millisecond clock). True when the call closed a window (the record changed)
inline bool AddIncome(SlotMeasure& measure, SlotBand const& band, uint32_t nowMs, uint32_t copper)
{
    bool closed = false;
    if (!measure.IncomeStarted)
    {
        measure.IncomeStarted = true;
        measure.IncomeStartMs = nowMs;
    }
    else if (uint32_t const elapsed = nowMs - measure.IncomeStartMs; elapsed >= MEASURE_WINDOW_MS)
    {
        float const hours = static_cast<float>(elapsed) / MS_PER_HOUR;
        float const halfLife = static_cast<float>(band.EarnHalfLifeHours);
        float const keep = halfLife > 0.0f ? std::exp2(-hours / halfLife) : 0.0f;
        measure.IncomeCopper = measure.IncomeCopper * keep + measure.IncomeWindowCopper;
        measure.IncomeMinutes = measure.IncomeMinutes * keep + hours * MINUTES_PER_HOUR;
        measure.HasIncome = true;
        measure.IncomeStartMs = nowMs;
        measure.IncomeWindowCopper = 0.0f;
        closed = true;
    }
    measure.IncomeWindowCopper += static_cast<float>(copper);
    return closed;
}

// A queued take of an auction sale's mail money: the next mail money of that amount is income (TakeSale); the oldest
// note gives way when more sales wait than SALE_NOTES
inline void NoteSale(SlotMeasure& measure, uint32_t copper, uint32_t deposit = 0)
{
    if (!copper)
        return;
    measure.SaleCopper[measure.SaleNext] = copper;
    measure.SaleDeposit[measure.SaleNext] = std::min(deposit, copper);
    measure.SaleNext = static_cast<uint8_t>((measure.SaleNext + 1) % SlotMeasure::SALE_NOTES);
}

// Money that arrived outside the income sources: the income of a noted sale of that amount, taken once; else 0
inline uint32_t TakeSale(SlotMeasure& measure, uint32_t copper)
{
    for (std::size_t i = 0; i < SlotMeasure::SALE_NOTES; ++i)
        if (copper && measure.SaleCopper[i] == copper)
        {
            measure.SaleCopper[i] = 0;
            return copper - measure.SaleDeposit[i];
        }
    return 0;
}

// The lowest e any reader gets: a floor or band value configured 0 must not make a minute worth nothing (the goal
// model divides by e)
constexpr float MIN_EARN_COPPER_PER_MINUTE = 1.0f;

// The bot's own r and d once measured and its own t after its first errand, else the band's. A trip holds at least one
// visit, so t is read as at least a visit: a shorter measured t would price a freed slot below the visit its sale costs
// (NQ8). e is the one earning rate every reader takes (EC.2): the bot's own income per online minute once its record
// holds a window, within the band's floor and ceiling percents of the band's e; the band's e without a record; never
// below MIN_EARN_COPPER_PER_MINUTE
inline SlotRates CurrentRates(SlotMeasure const& measure, SlotBand const& band)
{
    SlotRates rates;
    rates.LootSlotsPerHour = measure.HasOwn ? measure.LootSlotsPerHour : static_cast<float>(band.LootSlotsPerHour);
    rates.TripMinutes =
        std::max(measure.HasTrip ? measure.TripMinutes : static_cast<float>(band.TripMinutes), STOP_VISIT_MINUTES);
    rates.LostCopperPerHour = measure.HasOwn ? measure.LostCopperPerHour : 0.0f;
    float const bandEarn = static_cast<float>(band.EarnCopperPerMinute);
    if (!measure.HasIncome || !(measure.IncomeMinutes > 0.0f))
    {
        rates.EarnCopperPerMinute = std::max(bandEarn, MIN_EARN_COPPER_PER_MINUTE);
        return rates;
    }
    float const own = measure.IncomeCopper / measure.IncomeMinutes;
    float const lowest = bandEarn * static_cast<float>(band.EarnFloorPercent) / static_cast<float>(PERCENT);
    float const highest =
        std::max(bandEarn * static_cast<float>(band.EarnCeilingPercent) / static_cast<float>(PERCENT), lowest);
    float const bounded = own >= lowest ? std::min(own, highest) : lowest;  // a broken record reads the floor
    rates.EarnCopperPerMinute = std::max(bounded, MIN_EARN_COPPER_PER_MINUTE);
    return rates;
}

// With F free slots after an emptying trip the bot makes about r / F trips of t minutes per hour, at most the hour
inline float TripMinutesPerHour(SlotRates const& rates, uint32_t freeSlots)
{
    float const slots = static_cast<float>(std::max<uint32_t>(freeSlots, 1));
    return std::min(MINUTES_PER_HOUR, rates.TripMinutes * rates.LootSlotsPerHour / slots);
}

// What `added` more slots are worth per hour: the trip minutes they save times e, plus the share added / (F + added)
// of what the bot loses for lack of space
inline float SlotsWorthPerHour(SlotRates const& rates, uint32_t freeSlots, uint32_t added)
{
    if (!added)
        return 0.0f;

    uint32_t const free = std::max<uint32_t>(freeSlots, 1);  // a full bot counts as one free slot
    float const saved = TripMinutesPerHour(rates, free) - TripMinutesPerHour(rates, free + added);
    float const share = static_cast<float>(added) / static_cast<float>(free + added);
    return saved * rates.EarnCopperPerMinute + rates.LostCopperPerHour * share;
}

// What one more free slot is worth to the bot per hour
inline float SlotWorthPerHour(SlotRates const& rates, uint32_t freeSlots)
{
    return SlotsWorthPerHour(rates, freeSlots, 1);
}

// A bag is worth the slots it adds over the bag it replaces (0 for an empty bag slot) over the horizon
inline uint32_t BagWorth(SlotRates const& rates, uint32_t freeSlots, uint32_t bagSlots, uint32_t replacedSlots,
                         uint32_t horizonHours)
{
    if (bagSlots <= replacedSlots)
        return 0;

    double const worth =
        static_cast<double>(SlotsWorthPerHour(rates, freeSlots, bagSlots - replacedSlots)) * horizonHours;
    return static_cast<uint32_t>(std::min(worth, static_cast<double>(WORTH_PRICELESS - 1)));
}

struct BagBuyInput
{
    uint32_t Price = 0;
    uint32_t Worth = 0;
    uint64_t Gold = 0;
    uint64_t Reserve = 0;          // what the bot soon needs: repairs, training, travel, ammo, guild
    uint32_t ThriftPercent = 100;  // scales the reserve
    uint32_t BudgetPercent = 100;  // the share of the money above the reserve one bag may cost
};

// A bag is bought when its price is at most its worth and fits the budget left after the reserve
inline bool ShouldBuyBag(BagBuyInput const& in)
{
    if (!in.Worth || in.Price > in.Worth)
        return false;

    uint64_t const reserve = in.Reserve * in.ThriftPercent / PERCENT;
    if (in.Gold <= reserve)
        return false;

    return static_cast<uint64_t>(in.Price) * PERCENT <= (in.Gold - reserve) * in.BudgetPercent;
}

// Inventory errands: a trip to a vendor to sell, repair and maybe buy a bag. A bot whose general bags are this full
// wants a sale (BagsLevel; a bot's orderliness shifts it, Goals::ErrandPressurePercent)
constexpr uint32_t ERRAND_PRESSURE_PERCENT = 80;
// A vendor farther than this walk is never chosen; the deadline leaves room for the walk, fights and the visit
constexpr float ERRAND_MAX_WALK_MINUTES = 10.0f;
constexpr uint32_t ERRAND_DEADLINE_MS = 20 * 60 * 1000;
constexpr float SECONDS_PER_MINUTE = 60.0f;

// Needs-and-errands-4 NQ29 (NQ.17, plan 3.7 rule 1): how much a need asks for. Wanted rides on a stop the bot makes
// anyway; pressing is taken at the next checkpoint and ends an order under way unless little of its quest is left;
// blocking ends the order now. One function per need gives it (BagsLevel, UpkeepNeeds::RepairLevel, StockLevel ...)
enum class NeedLevel : uint8_t
{
    None,
    Wanted,
    Pressing,
    Blocking
};

inline char const* NeedLevelWord(NeedLevel level)
{
    constexpr char const* WORDS[] = {"none", "wanted", "pressing", "blocking"};
    return WORDS[static_cast<uint8_t>(level) <= static_cast<uint8_t>(NeedLevel::Blocking) ? static_cast<uint8_t>(level)
                                                                                          : 0];
}

// The bags: wanted from `wantedPercent` used, pressing when full; never blocking, since a full bag makes room by the
// items' worth (MakeRoomForLoot)
constexpr NeedLevel BagsLevel(uint32_t usedPercent, uint32_t wantedPercent)
{
    if (usedPercent >= PERCENT)
        return NeedLevel::Pressing;
    return usedPercent >= wantedPercent ? NeedLevel::Wanted : NeedLevel::None;
}

// NQ29 (plan 3.7 rule 2): a need speaks when its level rises, once. `spoken` is the level it last spoke; a level that
// falls is taken silently, so the next rise speaks again. No clock: a level that did not rise never asks
inline bool LevelRose(uint8_t& spoken, NeedLevel now)
{
    uint8_t const level = static_cast<uint8_t>(now);
    bool const rose = level > spoken;
    spoken = level;
    return rose;
}

// The trigger's look at the gear and the needs that cost more than a cached value (the repair's price pass, a needs
// list): every LOOK_MS (wear comes in fights; a death is the planner's state-key edge)
constexpr uint32_t LOOK_MS = 30 * 1000;
inline bool LookDue(SlotMeasure& measure, uint32_t nowMs)
{
    if (measure.Looked && nowMs - measure.LookMs < LOOK_MS)
        return false;
    measure.Looked = true;
    measure.LookMs = nowMs;
    return true;
}

// A released hold forgets the spoken levels and the last look: the bot's next look speaks at once (352e6467)
inline void ForgetSpokenLevels(SlotMeasure& measure)
{
    measure.BagsSpoken = 0;
    measure.RepairSpoken = 0;
    measure.NeedsSpoken = 0;
    measure.FavourSpoken = 0;
    measure.BankMailSpoken = 0;
    measure.MasterSpoken = 0;
    measure.Looked = false;
}

// Straight-line minutes at the bot's run speed
inline float WalkMinutes(float yards, float yardsPerSecond)
{
    if (yardsPerSecond <= 0.0f)
        return std::numeric_limits<float>::max();

    return yards / yardsPerSecond / SECONDS_PER_MINUTE;
}

// Whether a stack counts as stock a selling trip would sell: a vendor or auction-house usage, and no grey (greys are
// no stock: the module sells them at the loot)
inline bool CountsAsSellable(bool grey, bool vendorOrAuction) { return vendorOrAuction && !grey; }

// Why a vendor visit keeps units of a stack marked for sale. SaleOf is the one answer to what is sold (NQ23): the sale
// sells by it and every count of sellable stacks counts by it
enum class SaleKeep : uint8_t
{
    None,
    Quest,
    Reagent,
    Stock,
    Marked,
    Ordered,
    // The item answer's claims the words above do not name (ItemAnswerRules.h)
    Plan,        // the profession path, the crafts for sale, a town run
    Later,       // a piece, a recipe or a weapon for later
    Own,         // about to be worn or socketed, a glyph, a token, a tool
    Untouchable  // by what the item is, whatever claims it
};

// What the bot keeps of an item: the most of the units its quests ask for, its spells' reagents, its stock and
// what it took from the guild bank, held over all bag stacks of the item. What it holds for a guild order is not its
// own: it is kept on top of its own keeps
struct SaleKeeps
{
    uint32_t Quest = 0;
    uint32_t Reagent = 0;
    uint32_t Stock = 0;
    uint32_t Marked = 0;   // units taken from the guild bank (GuildBankRules.h), never sold
    uint32_t Ordered = 0;  // units held for guild orders (GuildOrderAsk.h HeldUnits)
    // A persistent bot's keep comes whole from the item answer, with its word; the counts above then stay 0
    uint32_t Answered = 0;
    SaleKeep AnsweredWhy = SaleKeep::None;

    uint32_t Most() const { return std::max({std::max({Quest, Reagent, Stock}) + Ordered, Marked, Answered}); }
};

struct SaleAnswer
{
    uint32_t Sell = 0;              // units of the stack the visit sells
    SaleKeep Why = SaleKeep::None;  // set when units of the stack stay
};

// A stack of `stack` units while the bags carry `carried` of the item: only the excess over the keep is sold
inline SaleAnswer SaleOf(SaleKeeps const& keeps, uint32_t stack, uint32_t carried)
{
    uint32_t const keep = keeps.Most();
    uint32_t const sell = std::min(stack, carried > keep ? carried - keep : 0);
    if (sell == stack)
        return {sell, SaleKeep::None};

    if (keeps.Answered)
        return {sell, keeps.AnsweredWhy};
    if (keeps.Ordered && keep > keeps.Marked)
        return {sell, SaleKeep::Ordered};
    return {sell, keep == keeps.Quest     ? SaleKeep::Quest
                  : keep == keeps.Reagent ? SaleKeep::Reagent
                  : keep == keeps.Stock   ? SaleKeep::Stock
                                          : SaleKeep::Marked};
}

// A count's walk over an item's stacks in the sale's order: what is carried falls by each sale before, as the bags do
struct SaleWalk
{
    SaleKeeps Keeps;
    uint32_t Carried = 0;

    SaleAnswer Take(uint32_t stack)
    {
        SaleAnswer const answer = SaleOf(Keeps, stack, Carried);
        Carried -= std::min(answer.Sell, Carried);
        return answer;
    }
};

// The world log's reason word of a stack kept though marked for sale
inline char const* SaleKeepWord(SaleKeep keep)
{
    switch (keep)
    {
        case SaleKeep::Quest:
            return "kept_quest";
        case SaleKeep::Reagent:
            return "kept_reagent";
        case SaleKeep::Stock:
            return "kept_stock";
        case SaleKeep::Marked:
            return "kept_guild_bank";
        case SaleKeep::Ordered:
            return "kept_order";
        case SaleKeep::Plan:
            return "kept_plan";
        case SaleKeep::Later:
            return "kept_later";
        case SaleKeep::Own:
            return "kept_own";
        case SaleKeep::Untouchable:
            return "kept_untouchable";
        default:
            return "";
    }
}

struct TripInput
{
    SlotRates Rates;
    uint32_t FreeSlots = 0;          // free general slots now
    uint32_t SellableSlots = 0;      // stacks a vendor would take
    float WalkMinutes = 0.0f;        // to the vendor
    float MinutesToNextStop = 0.0f;  // until the bot passes a vendor anyway
};

inline TripInput MakeTripInput(SlotMeasure const& measure, SlotBand const& band, uint32_t freeSlots,
                               uint32_t sellableSlots, float walkMinutes, uint32_t minutesToNextStop)
{
    TripInput in;
    in.Rates = CurrentRates(measure, band);
    in.FreeSlots = freeSlots;
    in.SellableSlots = sellableSlots;
    in.WalkMinutes = walkMinutes;
    in.MinutesToNextStop = static_cast<float>(minutesToNextStop);
    return in;
}

// A trip just for selling is worth it when staying this full until the next natural stop loses more than the trip
// costs: the slots it frees are worth SlotsWorthPerHour until that stop; the trip takes a usual trip's minutes (t)
// plus the walk to this vendor (standing for the way back) at the earning rate
inline bool TripWorthIt(TripInput const& in)
{
    if (!in.SellableSlots || in.WalkMinutes > ERRAND_MAX_WALK_MINUTES)
        return false;

    float const saved =
        SlotsWorthPerHour(in.Rates, in.FreeSlots, in.SellableSlots) * in.MinutesToNextStop / MINUTES_PER_HOUR;
    float const cost = (in.Rates.TripMinutes + in.WalkMinutes) * in.Rates.EarnCopperPerMinute;
    return saved > cost;
}

// While looting, a full bot leaves loot for a trip only when the errand can start now: it may leave its RPG status (a
// questing or travelling bot may not) and its bags want a sale (BagsLevel). Otherwise the destroy rule without a trip
// holds, so a questing bot still makes room for a quest drop.
inline bool LootWaitsForTrip(bool mayLeaveStatus, uint32_t usedPercent, TripInput const& in)
{
    return mayLeaveStatus && BagsLevel(usedPercent, ERRAND_PRESSURE_PERCENT) >= NeedLevel::Wanted && TripWorthIt(in);
}
}  // namespace WorldTravel

#endif
