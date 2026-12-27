/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ERRANDRULES_H
#define _PLAYERBOT_ERRANDRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "AuctionBuyList.h"
#include "CraftLineTypes.h"
#include "ItemWorthRules.h"
#include "MailRules.h"
#include "SessionRules.h"

// Trips and errands (travel plan WT15, PLAN 3.11, WT.6): providers say what an errand needs (a service), where it can
// be done and what it is worth now; PlanTrip puts every errand on a stop of the trip and opens a detour only when the
// errands done there are worth more than the detour costs. Player-free: the server fills the ErrandSnapshot on the
// bot's map thread, tests/errand-trips-selftest.cpp runs the same code.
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

inline char const* ErrandKindName(ErrandKind kind)
{
    switch (kind)
    {
        case ErrandKind::TurnIn:
            return "turn_in";
        case ErrandKind::Sell:
            return "sell";
        case ErrandKind::Repair:
            return "repair";
        case ErrandKind::BuyBag:
            return "buy_bag";
        case ErrandKind::BindHearth:
            return "bind_hearth";
        case ErrandKind::LearnFlight:
            return "learn_flight";
        case ErrandKind::Shop:
            return "shop";
        case ErrandKind::Train:
            return "train";
        case ErrandKind::Ride:
            return "ride";
        case ErrandKind::Weapon:
            return "weapon";
        case ErrandKind::Mail:
            return "mail";
        case ErrandKind::BankWithdraw:
            return "bank_withdraw";
        case ErrandKind::BankDeposit:
            return "bank_deposit";
        case ErrandKind::Tame:
            return "tame";
        case ErrandKind::Stable:
            return "stable";
        case ErrandKind::Profession:
            return "profession";
        case ErrandKind::Craft:
            return "craft";
        case ErrandKind::Auction:
            return "auction";
        case ErrandKind::PvpGear:
            return "pvp_gear";
        case ErrandKind::Charter:
            return "charter";
        case ErrandKind::GuildBank:
            return "guild_bank";
    }
    return "other";
}

// What a stop offers (bits, append-only)
constexpr uint32_t SERVICE_QUEST_ENDER = 1u << 0;
constexpr uint32_t SERVICE_VENDOR = 1u << 1;
constexpr uint32_t SERVICE_REPAIR = 1u << 2;
constexpr uint32_t SERVICE_INNKEEPER = 1u << 3;
constexpr uint32_t SERVICE_FLIGHT_MASTER = 1u << 4;
// The upkeep needs' services are the bot's own: the errand check marks the stops that answer its needs
constexpr uint32_t SERVICE_TRAINER = 1u << 5;         // teaches the bot's class spells
constexpr uint32_t SERVICE_RIDING_TRAINER = 1u << 6;  // teaches the riding rank the bot buys
constexpr uint32_t SERVICE_MOUNT_VENDOR = 1u << 7;    // sells that rank's mount for the bot's race
constexpr uint32_t SERVICE_WEAPON_MASTER = 1u << 10;  // teaches the weapon skill the bot learns (WU15a)
// A stop has one trainer to visit: a stop with any of these keeps its own
constexpr uint32_t SERVICE_PROFESSION_TRAINER = 1u << 12;  // teaches the bot's professions (professions plan)
constexpr uint32_t TRAINER_SERVICES =
    SERVICE_TRAINER | SERVICE_RIDING_TRAINER | SERVICE_WEAPON_MASTER | SERVICE_PROFESSION_TRAINER;
// A vendor that sells the bot a stock kind: the kind's bit (Planner::StockBit) from this bit on; 13 bits are left
// for the kinds (9 used), the services below take bits 0 to 18
constexpr uint32_t SERVICE_STOCK_SHIFT = 19;

constexpr uint32_t StockServices(uint16_t stockKinds)
{
    return static_cast<uint32_t>(stockKinds) << SERVICE_STOCK_SHIFT;
}
constexpr uint32_t SERVICE_MAILBOX = 1u << 8;
constexpr uint32_t SERVICE_BANKER = 1u << 9;
constexpr uint32_t SERVICE_STABLE_MASTER = 1u << 11;  // keeps a hunter's pets (WU21c)
constexpr uint32_t SERVICE_STATION = 1u << 13;        // a crafting station the bot's craft needs (professions plan)
constexpr uint32_t SERVICE_AUCTIONEER = 1u << 14;     // an auctioneer: the one house every auctioneer serves (WA.9)
constexpr uint32_t SERVICE_PVP_VENDOR = 1u << 15;     // sells the PvP item the bot buys (loadouts WLO6b)
constexpr uint32_t SERVICE_SUPPLY_VENDOR = 1u << 16;  // sells a lagging craft's vendor-sold reagents (economy EC15a)
constexpr uint32_t SERVICE_GUILD_MASTER = 1u << 17;   // sells guild charters and emblems (guilds WGU1c)
constexpr uint32_t SERVICE_GUILD_BANK = 1u << 18;     // a guild vault (guilds WGU2b)
// Every service has a bit of its own: two services merged onto one bit fail here
constexpr uint32_t SERVICE_BITS[] = {
    SERVICE_QUEST_ENDER,        SERVICE_VENDOR,       SERVICE_REPAIR,         SERVICE_INNKEEPER,
    SERVICE_FLIGHT_MASTER,      SERVICE_TRAINER,      SERVICE_RIDING_TRAINER, SERVICE_MOUNT_VENDOR,
    SERVICE_WEAPON_MASTER,      SERVICE_MAILBOX,      SERVICE_BANKER,         SERVICE_STABLE_MASTER,
    SERVICE_PROFESSION_TRAINER, SERVICE_STATION,      SERVICE_AUCTIONEER,     SERVICE_PVP_VENDOR,
    SERVICE_SUPPLY_VENDOR,      SERVICE_GUILD_MASTER, SERVICE_GUILD_BANK};
constexpr bool ServiceBitsDistinct()
{
    uint32_t seen = 0;
    for (uint32_t const bit : SERVICE_BITS)
    {
        if ((seen & bit) || bit >= (1u << SERVICE_STOCK_SHIFT))
            return false;
        seen |= bit;
    }
    return true;
}
static_assert(ServiceBitsDistinct(), "two errand services share a bit");
// A craft's town (economy EC15a, EC.12): one stop with an auctioneer and a mailbox, where a purchase is made and its
// mail taken in the same visit (a won auction's mail is sent at once)
constexpr uint32_t SERVICE_TOWN = SERVICE_AUCTIONEER | SERVICE_MAILBOX;
// Unopened mail alone is worth at most this share of a stop's visit minutes at the earning rate, so it never pays a
// detour (the cheapest, a stop at hand, costs its visit since NQ8) yet still joins any stop with a mailbox (WB.4)
constexpr float UNOPENED_MAIL_VISIT_SHARE = 0.5f;

// An errand place this close to a stop is done at that stop (a town square; quest camps cluster at 25 to 70 yd)
constexpr float STOP_JOIN_YARDS = 40.0f;
// A ready hand-in is a stop of a trip when passing its ender adds no more walk than this, about one stop's visit; one
// within twice this that the trip does not take is named in its rows (PN5, PN.10)
constexpr float HAND_IN_DETOUR_MINUTES = 1.0f;
// A need that is not due joins a stop the trip makes anyway and never pays a detour
constexpr float JOIN_WORTH = 1.0f;  // copper

struct ErrandPlace
{
    uint32_t MapId = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

// Questing-4 QU50 (QU.38): a place that serves an errand the bot wants done, which the route's tie reads
struct WantedService
{
    ErrandKind Kind = ErrandKind::Sell;
    ErrandPlace Place;
    uint32_t Entry = 0;  // needs and errands 4's NQ32: the creature entry, the target of the errand at hand
};

inline float Yards(ErrandPlace const& a, ErrandPlace const& b)
{
    if (a.MapId != b.MapId)
        return std::numeric_limits<float>::infinity();

    float const dx = a.X - b.X;
    float const dy = a.Y - b.Y;
    float const dz = a.Z - b.Z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// A provider's answer: what the errand needs, where it can be done and what it is worth right now (copper)
struct ErrandOffer
{
    ErrandKind Kind = ErrandKind::Sell;
    uint32_t Service = 0;
    bool Placed = false;  // done at Place only (a quest's ender, a vendor's bag); else at any stop with the service
    ErrandPlace Place;
    float WorthCopper = 0.0f;
    uint32_t Id = 0;      // the quest, the bag item, the inn or node; 0 for selling and repairing
    uint32_t Target = 0;  // the creature or object entry the errand talks to at Place; 0 = any with the service
    bool TargetIsObject = false;
    bool Due = false;  // an upkeep need due now: worth a trip of its own, also for a questing bot
    // Economy EC15a: the trip's craft needs it done first (its purchase, the mail, the vendor's reagents, the bank's
    // units); it rides along once the craft is on the trip, on a stop before the craft's (SupplyBeforeCraft)
    bool Supply = false;
    // Economy EC15a: the queued craft the bags allow beside a town run, its fallback: it takes no detour; only when the
    // run's craft stays off the trip does it join a stop the trip makes anyway, and it makes no row of its own
    bool Held = false;
    // Economy EC45: a town run's craft whose recipe the trip's profession stop teaches (that trainer spell): after it
    uint32_t Learns = 0;
};

// A place near the bot that offers services: a vendor (that may repair), an innkeeper, a flight master
struct ServiceStop
{
    uint32_t Id = 0;  // the creature entry
    ErrandPlace Place;
    uint32_t Services = 0;
    uint32_t Trainer = 0;  // the class trainer's entry when this stop takes training because the trainer stands within
                           // STOP_JOIN_YARDS (a vendor stop); 0 = none, or the stop is the trainer's own (Id)
};

struct CompletedQuest
{
    uint32_t QuestId = 0;
    uint32_t Ender = 0;  // creature or object entry
    bool EnderIsObject = false;
    ErrandPlace Place;  // the ender's nearest spawn
};

struct BagOfferAt
{
    uint32_t Item = 0;
    uint32_t Vendor = 0;
    ErrandPlace Place;
    uint32_t Price = 0;
    uint32_t Slots = 0;
    uint32_t ReplacedSlots = 0;  // the bag it replaces; 0 for an empty bag slot
};

struct PlaceOffer
{
    uint32_t Id = 0;
    uint32_t Target = 0;
    ErrandPlace Place;
    float WorthCopper = 0.0f;
};

// The class trainer's spells the bot may learn now (UpkeepNeeds' training need); Units 0 = none
struct TrainingAt
{
    uint32_t Units = 0;
    uint32_t LevelsBehind = 0;
    bool Due = false;  // training presses (UpkeepNeeds::TrainingLevel, NQ.20): a trip of its own
    uint32_t Spell = 0;
};

// The riding rank the bot buys (UpkeepNeeds' riding need, always due); Spell 0 = none
struct RidingAt
{
    uint32_t Spell = 0;
    uint32_t MountVendor = 0;  // the vendor entry of the race's cheapest mount; 0 for cold weather flying
    bool Learn = true;         // the rank is to learn; false: the rank is known, only its mount is missing
};

// The weapon skill the bot learns (UpkeepNeeds' weapon need whose funded gold pays it, WU15a); Spell 0 = none
struct WeaponAt
{
    uint32_t Spell = 0;
};

// The profession learn or rank the bot buys (UpkeepNeeds' profession need, WR4b); Spell 0 = none. Due once the funded
// gold pays the price; else the trainer joins a trip that passes it
struct ProfessionAt
{
    uint32_t Spell = 0;
    bool Due = false;
};

// Economy EC15a: the line that lags and its next craft, also with nothing for it in the bags: the inputs of its town
// run's worth (CraftTownOf); LagPoints 0 = no lag, no town run
struct CraftLine
{
    uint32_t Recipe = 0;    // the craft's spell; 0 = the line has no craft to make
    bool Known = false;     // the bot knows it
    uint32_t TaughtBy = 0;  // economy EC45: the trainer spell that teaches it, when the bot does not know it yet
    uint32_t Focus = 0;     // its station's spell focus; 0 = none
    bool Carried = false;   // the bot lights the station itself
    bool Cooling = false;   // economy EC60: but not now, its spell cools: no run
    uint32_t Skill = 0;     // economy EC61: the line's skill value
    uint32_t Cap = 0;       // economy ED11a: the skill cap of the run, with the trip's rank (LimitToCap)
    uint32_t RankBy = 0;    // the trainer spell of the rank the run needs for its points; 0 = none
    uint32_t Slots = 0;     // bag slots its first cast takes beyond what its reagents free
    uint32_t LagPoints = 0;
    float PointsPerCast = 0.0f;  // the points its first cast is expected to give at the craft's colour (SetPoints)
    uint32_t Yellow = 0;         // economy ED5c: the skills its colour turns at; Grey 0 = every cast as the first
    uint32_t Grey = 0;
    uint32_t Step = 1;          // the points a skill-up gives
    float PointMinutes = 0.0f;  // the minutes of play a point is worth (Planner::Goals::SKILLUP_MINUTES)
    uint64_t SpendCopper = 0;   // what the buy list's rule lets the run spend
    std::vector<CraftReagent> Reagents{};
    CraftPart Part{};  // economy ED5a: the line makes a part of the path's next craft (RunCraftOf)
};

// The skill path's craft queue (professions WR14): its first craft the bags allow now, the station it needs and the
// queue's net worth in copper
struct CraftAt
{
    uint32_t Spell = 0;  // 0 = no craft
    uint32_t Focus = 0;  // the spell focus of its station; 0 = none (done at any stop)
    float WorthCopper = 0.0f;
    bool Carried = false;  // the bot lights the station itself (a cook's campfire, WR15): done at any stop too
    uint32_t Slots = 0;    // bag slots its first cast takes beyond what its reagents free
    CraftLine Line{};      // economy EC15a: the lagging line's town run; its offer takes the queued craft's place
};

// The pet need's beast (WU21b): the nearest tameable spawn of a wanted family; Beast 0 = no pet need
struct PetAt
{
    uint32_t Beast = 0;  // the creature entry
    ErrandPlace Place;
};

// The pet need's swap form (WU21c): the old pet into the stable, then the tame of the wanted beast; Beast 0 = none
struct StableAt
{
    uint32_t Beast = 0;  // the wanted beast the tame after the stable goes for
    ErrandPlace Place;   // its spawn
};

// The PvP item the bot buys (UpkeepNeeds' PvP gear need, PvpErrandDue: loadouts WLO6b); Item 0 = none
struct PvpAt
{
    uint32_t Item = 0;
    uint32_t Vendor = 0;  // the vendor entry that sells it at its price, the nearest in reach
};

// What the providers read: filled on the bot's map thread, never a Player
struct ErrandSnapshot
{
    uint32_t Level = 1;
    uint64_t Money = 0;
    SlotRates Rates;
    uint32_t BagHorizonHours = 0;
    uint32_t FreeSlots = 0;
    uint32_t SellableSlots = 0;
    float MinutesToNextStop = 0.0f;     // until the bot passes a vendor anyway
    uint64_t Reserve = 0;               // ShouldBuyBag's reserve
    AuctionRules::CopperWeight Weight;  // the need factor a bag's price is paid at (AH.5); {} unknown: the reserve's
    uint32_t ThriftPercent = PERCENT;
    uint32_t BagBudgetPercent = PERCENT;
    std::vector<ServiceStop> Stops;
    std::vector<CompletedQuest> Completed;
    std::vector<BagOfferAt> Bags;
    std::vector<PlaceOffer> Inns;         // an inn worth binding at
    std::vector<PlaceOffer> FlightNodes;  // an undiscovered node worth learning
    // Bank and mail (WB8): only for a bot the bank rule governs (a persistent bot without a master)
    bool Governed = false;
    float Orderliness = 0.0f;         // the trait, a unit in -1..1
    uint32_t MailWaiting = 0;         // unopened mails
    uint32_t MailDefaultWorth = 100;  // copper per unopened mail (the config's MailDefaultWorthCopper)
    uint32_t MailSeenCopper = 0;      // what the bot saw and left in the mail
    uint32_t MailExpectedCopper = 0;  // what it expects from its own sales
    bool OrderMail = false;           // a guildmate waits for a mail, or one of an order lies unopened (guilds WGU4c)
    uint32_t BankDueCount = 0;        // kept items that have come due
    uint32_t BankDueWorth = 0;        // their worth
    uint32_t BankDepositSlots = 0;    // bag slots kept items hold that a deposit would free
    // The upkeep needs (UpkeepNeedRules.h): the stops that answer them carry the services above
    NeedLevel Repair = NeedLevel::None;  // UpkeepNeeds::RepairLevel, with a repairer within the walk limit
    uint16_t DueStock = 0;               // the stock kinds due whose lot the gold pays
    uint16_t OtherStock = 0;             // the stock kinds below their target whose lot the gold pays
    TrainingAt Training;
    RidingAt Riding;          // one rank per trip, the lowest
    WeaponAt Weapon;          // one weapon skill per trip
    ProfessionAt Profession;  // one profession learn or rank per trip
    CraftAt Craft;            // one station per trip
    PetAt Pet;
    StableAt Stable;
    PvpAt Pvp;  // one PvP item per trip, the pick of the largest gain
    // What the bot has to do at a guild master and can pay (GuildRules::MasterTask, guilds WGU1c); 0 = nothing
    uint8_t MasterTask = 0;
    // The guild's bank has a tab open to the bot, and it has something to put in or has not looked into it today
    // (guilds WGU2b)
    bool GuildBankOpen = false;
    // And it is worth going there for itself: not only for a thing to put in on a day it was there (guilds WGU4e)
    bool GuildBankTrip = false;
    // The auction plan (WA3b fills the stock, WA4b the wanted lines)
    uint32_t AuctionStockWorth = 0;   // copper listing the bag stock fetches above a vendor's payout (CarriedKeeps)
    uint32_t AuctionWantedWorth = 0;  // copper the wanted lines of its buy list are worth to it
    // Strength SG7: the planner's buy trip claims the auctioneer stop at a typical upgrade's price (Strength::
    // TypicalGearPrice), so the stop joins with no stock or wanted line
    uint32_t AuctionGearWorth = 0;
    // Needs and errands NR12b: copper listing the banked sale stock fetches above a vendor's payout
    // (BankKnowledge::stockGain): the auction offer counts it, and a banker before the auction stop withdraws it
    uint32_t BankStockWorth = 0;
    CraftTried Tried{};  // economy EC61: the line the last town run that made nothing was planned from
};

using ErrandProvider = void (*)(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers);

struct ProviderRow
{
    ErrandKind Kind;
    char const* Name;
    ErrandProvider Provide;
};

// Selling frees the slots for the time until the next natural stop (WT3's TripWorthIt counts the same worth)
inline float SaleWorth(SlotRates const& rates, uint32_t freeSlots, uint32_t sellableSlots, float minutesToNextStop)
{
    return SlotsWorthPerHour(rates, freeSlots, sellableSlots) * minutesToNextStop / MINUTES_PER_HOUR;
}

// A detour that opens a trip costs a usual trip's minutes (t) plus the walk it adds, at the earning rate (TripWorthIt's
// cost). A stop that opens none (NQ8: within STOP_JOIN_YARDS of the bot or of a planned stop, or one after the stop
// that opened the trip) costs its walk and its visit: the usual trip's minutes are paid once. CurrentRates reads t as
// at least a visit, so opening a trip never costs less than joining one
inline float DetourCost(SlotRates const& rates, float walkMinutes, bool opensTrip)
{
    float const fixed = opensTrip ? rates.TripMinutes : STOP_VISIT_MINUTES;
    return (fixed + walkMinutes) * rates.EarnCopperPerMinute;
}

// The most a trip of its own to a stop this walk away costs: there and back to the bot's work (QS5; CostMinutes adds
// at most the walk there again, as the way back to the work is never longer than the way there and on)
inline float RoundTripCost(SlotRates const& rates, float walkMinutes)
{
    return DetourCost(rates, 2.0f * walkMinutes, true);
}

// A due need is worth a trip of its own: more than the round trip to any stop within the walk limit
inline float DueWorth(SlotRates const& rates) { return RoundTripCost(rates, ERRAND_MAX_WALK_MINUTES) + 1.0f; }

// What a guildmate waits for (an order's mail or craft, guilds WGU4c; what the guild's bank is for, WGU4e) earns the
// bot nothing: worth a stop a few minutes away, a trip of its own too
constexpr float FAVOUR_WALK_MINUTES = 5.0f;
inline float FavourWorth(SlotRates const& rates) { return DetourCost(rates, FAVOUR_WALK_MINUTES, true) + JOIN_WORTH; }

// The services of a vendor stop: repairing, the stock kinds it sells the bot (UpkeepNeeds::VendorCover), the mount
inline uint32_t VendorServices(ErrandSnapshot const& snapshot, uint32_t vendorEntry, bool repairs, uint16_t stockKinds)
{
    uint32_t services = SERVICE_VENDOR | StockServices(stockKinds);
    if (repairs)
        services |= SERVICE_REPAIR;
    if (snapshot.Riding.MountVendor && vendorEntry == snapshot.Riding.MountVendor)
        services |= SERVICE_MOUNT_VENDOR;
    if (snapshot.Pvp.Vendor && vendorEntry == snapshot.Pvp.Vendor)
        services |= SERVICE_PVP_VENDOR;
    return services;
}

// Without a worth (NQ.2): the route owns hand-ins, a trip takes the ones on its way (PN5): at a stop it makes anyway or
// within HAND_IN_DETOUR_MINUTES off its legs
inline void ProvideTurnIns(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    for (CompletedQuest const& quest : snapshot.Completed)
        offers.push_back({ErrandKind::TurnIn, SERVICE_QUEST_ENDER, true, quest.Place, 0.0f, quest.QuestId, quest.Ender,
                          quest.EnderIsObject});
}

inline void ProvideSale(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.SellableSlots)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Sell;
    offer.Service = SERVICE_VENDOR;
    offer.WorthCopper =
        SaleWorth(snapshot.Rates, snapshot.FreeSlots, snapshot.SellableSlots, snapshot.MinutesToNextStop);
    offers.push_back(offer);
}

// The repair need (§3.5) at any vendor that repairs, while the gold pays an item: a trip of its own from pressing, a
// stop the trip makes anyway when wanted (NQ29)
inline void ProvideRepair(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (snapshot.Repair == NeedLevel::None)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Repair;
    offer.Service = SERVICE_REPAIR;
    offer.Due = snapshot.Repair >= NeedLevel::Pressing;
    offer.WorthCopper = offer.Due ? DueWorth(snapshot.Rates) : JOIN_WORTH;
    offers.push_back(offer);
}

// One offer per stock kind (§3.6) at any vendor that sells it: the vendor covering the most due kinds gains most, then
// the one covering more other kinds, then the nearest; the vendor visit's shopping list buys there (ShopAtVendor)
inline void ProvideShopping(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    for (uint32_t bit = 1; bit <= UINT16_MAX; bit <<= 1)
    {
        bool const due = (snapshot.DueStock & bit) != 0;
        if (!due && !(snapshot.OtherStock & bit))
            continue;

        ErrandOffer offer;
        offer.Kind = ErrandKind::Shop;
        offer.Service = SERVICE_VENDOR | StockServices(static_cast<uint16_t>(bit));
        offer.WorthCopper = due ? DueWorth(snapshot.Rates) : JOIN_WORTH;
        offer.Id = bit;
        offer.Due = due;
        offers.push_back(offer);
    }
}

// Training (§3.7) at any of the class's trainers: it joins a trip that passes one, its own trip once enough levels wait
inline void ProvideTraining(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Training.Units)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Train;
    offer.Service = SERVICE_TRAINER;
    offer.WorthCopper = snapshot.Training.Due ? DueWorth(snapshot.Rates) : JOIN_WORTH;
    offer.Id = snapshot.Training.Spell;
    offer.Due = snapshot.Training.Due;
    offers.push_back(offer);
}

// A riding rank bought (§3.8): one trip to the riding trainer and the race's mount vendor; a known rank whose mount
// is missing (WU14) goes to the mount vendor alone
inline void ProvideRiding(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Riding.Spell)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Ride;
    offer.Service = SERVICE_RIDING_TRAINER;
    offer.WorthCopper = DueWorth(snapshot.Rates);
    offer.Id = snapshot.Riding.Spell;
    offer.Due = true;
    if (snapshot.Riding.Learn)
        offers.push_back(offer);
    if (!snapshot.Riding.MountVendor)
        return;

    offer.Service = SERVICE_MOUNT_VENDOR;
    offer.Target = snapshot.Riding.MountVendor;
    offers.push_back(offer);
}

// A PvP item (loadouts WLO6b, PLAN 3.5): due once the bot holds its honor, arena points and the funded gold, one trip
// to the vendor that sells it; the visit buys it into the PvP set
inline void ProvidePvpGear(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Pvp.Item || !snapshot.Pvp.Vendor)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::PvpGear;
    offer.Service = SERVICE_PVP_VENDOR;
    offer.WorthCopper = DueWorth(snapshot.Rates);
    offer.Id = snapshot.Pvp.Item;
    offer.Target = snapshot.Pvp.Vendor;
    offer.Due = true;
    offers.push_back(offer);
}

// The guild master (guilds WGU1c): a founder buys its charter or turns in the full one, a guild's leader buys its
// emblem; due, the guild book granted it and the gold pays it
inline void ProvideGuildMaster(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.MasterTask)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Charter;
    offer.Service = SERVICE_GUILD_MASTER;
    offer.WorthCopper = DueWorth(snapshot.Rates);
    offer.Id = snapshot.MasterTask;
    offer.Due = true;
    offers.push_back(offer);
}

// A weapon skill (§3.7, WU15a): one trip to a weapon master that teaches it; due once the gold pays it
inline void ProvideWeaponMaster(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Weapon.Spell)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Weapon;
    offer.Service = SERVICE_WEAPON_MASTER;
    offer.WorthCopper = DueWorth(snapshot.Rates);
    offer.Id = snapshot.Weapon.Spell;
    offer.Due = true;
    offers.push_back(offer);
}

// A profession learned or ranked (§3.3, WR4b) at a trainer of it: due once the funded gold pays the price, else it
// joins a trip that passes one
inline void ProvideProfession(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Profession.Spell)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Profession;
    offer.Service = SERVICE_PROFESSION_TRAINER;
    offer.WorthCopper = snapshot.Profession.Due ? DueWorth(snapshot.Rates) : JOIN_WORTH;
    offer.Id = snapshot.Profession.Spell;
    offer.Due = snapshot.Profession.Due;
    offers.push_back(offer);
}

// Economy EC15a (EC.12): a lagging line's town run, the craft's worth, its supply errands and why none is planned. The
// supply vendor's shop errand carries an id above the stock kinds' bits (ProvideShopping's ids); the bank's units
// for the craft are a withdrawal of their own (STOCK_WITHDRAW_ID is 1)
constexpr uint32_t CRAFT_SUPPLY_ID = 1u << 16;
constexpr uint32_t CRAFT_WITHDRAW_ID = 2;

// Why a lagging line opens no town run: the refusal's word (EC15b writes it on its row)
enum class CraftCause : uint8_t
{
    None,
    NoRecipe,        // the line has no craft the bot knows that gives a point
    NothingBuyable,  // what the bot holds and what is offered within the ceilings make no cast
    NoGold,          // the offers would make one, the gold the run may spend buys none
    NoTown,          // the run needs a stop with an auctioneer and a mailbox and none is in reach
    FireCooling,     // economy EC60: the bot lights the station itself and the spell cools
    Tried            // economy EC61: the last run from this line made nothing
};

constexpr char const* CraftCauseWord(CraftCause cause)
{
    switch (cause)
    {
        case CraftCause::None:
            return "none";
        case CraftCause::NoRecipe:
            return "no_recipe";
        case CraftCause::NothingBuyable:
            return "nothing_buyable";
        case CraftCause::NoGold:
            return "no_gold";
        case CraftCause::NoTown:
            return "no_town";
        case CraftCause::FireCooling:
            return "fire_cooling";
        case CraftCause::Tried:
            return "tried";
    }
    return "none";
}

// What a town run makes, what it costs and which supply it takes; Casts 0 = no town run
struct CraftTown
{
    CraftCause Cause = CraftCause::None;
    uint32_t Casts = 0;
    float Points = 0.0f;
    float WorthCopper = 0.0f;
    uint64_t BuyCopper = 0;
    bool Bank = false;                                         // units from the bank: withdrawn before the craft
    bool Mail = false;                                         // units from the mail, waiting or bought at the house
    bool Auction = false;                                      // units bought at the house
    bool Vendor = false;                                       // units bought at a supply vendor
    std::vector<std::pair<uint32_t, uint32_t>> VendorUnits{};  // per reagent: the units bought at a supply vendor
};

// The sources a town run may take a lacking unit from, after the bags
struct CraftSources
{
    bool Bank = false;
    bool Mail = false;
    bool House = false;
    bool Vendor = false;
};

// Economy EC61 (EC.12): a town run that made nothing leaves the line it was planned from, and no run starts from that
// line again. Any difference lifts it: the skill, the recipe known, the station carried, a reagent's units in the bags,
// the bank, the mail or the house, a vendor that sells it, and after a bags_full end more free slots. Never a clock
inline CraftTried CraftTriedOf(ErrandSnapshot const& snapshot)
{
    CraftLine const& line = snapshot.Craft.Line;
    return {line.Recipe, line.Skill, line.Known, line.Carried, false, snapshot.FreeSlots, line.Reagents, line.RankBy};
}

inline bool SameCraftLine(CraftTried const& tried, ErrandSnapshot const& now)
{
    CraftLine const& line = now.Craft.Line;
    return tried.Recipe && tried.Recipe == line.Recipe && tried.Skill == line.Skill && tried.Known == line.Known &&
           tried.Carried == line.Carried && tried.RankBy == line.RankBy &&
           (!tried.BagsFull || now.FreeSlots <= tried.FreeSlots) &&
           std::equal(tried.Reagents.begin(), tried.Reagents.end(), line.Reagents.begin(), line.Reagents.end(),
                      [](CraftReagent const& a, CraftReagent const& b)
                      {
                          return a.Item == b.Item && a.Bags == b.Bags && a.Bank == b.Bank && a.Mail == b.Mail &&
                                 a.HouseUnits == b.HouseUnits && !a.VendorCopper == !b.VendorCopper;
                      });
}

// The end of a town run planned from `planned`: made something clears the record, an interrupted one leaves it as it is
inline void NoteRunEnd(CraftTried& record, CraftTried const& planned, bool made, bool bagsFull, bool interrupted)
{
    if (made)
        record = {};
    else if (!interrupted)
    {
        record = planned;
        record.BagsFull = bagsFull;
    }
}

// The colour of the line's craft and the points of its first cast, at the line's skill and cap
inline void SetPoints(CraftLine& line, uint32_t yellow, uint32_t grey, uint32_t step)
{
    line.Yellow = yellow;
    line.Grey = grey;
    line.Step = step;
    line.PointsPerCast = SessionRules::CraftPoints(line.Skill, line.Cap, yellow, grey, 1, step);
}

// The casts a town run wants: those that close the lag at the first cast's points
inline uint32_t RunCasts(CraftLine const& line)
{
    if (!(line.PointsPerCast > 0.0f))
        return 0;
    double const casts = std::ceil(static_cast<double>(line.LagPoints) / line.PointsPerCast);
    return casts < static_cast<double>(UINT32_MAX) ? static_cast<uint32_t>(casts) : UINT32_MAX;
}

// Economy ED5c: the points `casts` casts are expected to give, each at the skill the casts before it reached, since the
// colour fades on the way; at most the lag
inline float RunPoints(CraftLine const& line, uint32_t casts)
{
    float const lag = static_cast<float>(line.LagPoints);
    if (!line.Grey)
        return std::min(static_cast<float>(casts) * line.PointsPerCast, lag);
    float points = 0.0f;
    for (uint32_t cast = 0; cast < casts && points < lag; ++cast)
    {
        uint32_t const skill = line.Skill + static_cast<uint32_t>(std::lround(points));
        float const gain = SessionRules::CraftPoints(skill, line.Cap, line.Yellow, line.Grey, 1, line.Step);
        if (!(gain > 0.0f))
            break;
        points += gain;
    }
    return std::min(points, lag);
}

// Economy ED5c: what the house lists of a reagent for the run, within the path line's ceiling: the units the run's
// casts need (RunUnits), at the dearest unit price taken. The path line's own units are its short stretch's and bound
// nothing
inline void FillHouse(CraftLine const& line, CraftReagent& unit, AuctionRules::BuyLine const& want,
                      AuctionIndex::CurrentOffers const& offers, uint8_t houseId)
{
    uint32_t const most = RunUnits(RunCasts(line), unit);
    uint64_t const ceiling = AuctionRules::CeilingOf(want);
    uint64_t units = 0;
    for (AuctionIndex::OfferLine const& offer : offers.cheapest)
    {
        if (offer.houseId != houseId || !offer.buyout || !offer.count || units >= most)
            continue;
        uint64_t const each = (static_cast<uint64_t>(offer.buyout) + offer.count - 1) / offer.count;
        if (each > ceiling)
            continue;
        units += offer.count;
        unit.HouseCopper = std::max(unit.HouseCopper, static_cast<uint32_t>(each));
    }
    unit.HouseUnits = static_cast<uint32_t>(std::min<uint64_t>(units, most));
}

// Whether `casts` casts find their reagents: the bags first, then the bank, the mail, then the cheaper seller (economy
// EC21, as the path's materials take their cheapest source): the house up to its listed units where it lists them
// below a supply vendor's price, the vendor for the rest. `copper` is what the purchases cost, `town` notes the sources
// taken and the units bought at a vendor
inline bool CraftCastsFit(CraftLine const& line, uint32_t casts, CraftSources const& from, uint64_t& copper,
                          CraftTown& town)
{
    copper = 0;
    town.VendorUnits.clear();
    for (CraftReagent const& reagent : line.Reagents)
    {
        uint64_t lack = RunUnits(casts, reagent);
        auto const take = [&lack](bool allowed, uint64_t units)
        {
            uint64_t const used = allowed ? std::min(lack, units) : 0;
            lack -= used;
            return used > 0;
        };
        take(true, reagent.Bags);
        town.Bank = take(from.Bank, reagent.Bank) || town.Bank;
        town.Mail = take(from.Mail, reagent.Mail) || town.Mail;
        if (!lack)
            continue;
        bool const vendor = from.Vendor && reagent.VendorCopper;
        if (from.House && reagent.HouseUnits && (!vendor || reagent.HouseCopper < reagent.VendorCopper))
        {
            uint64_t const bought = std::min<uint64_t>(lack, reagent.HouseUnits);
            copper += bought * reagent.HouseCopper;
            lack -= bought;
            town.Auction = true;
            town.Mail = true;
        }
        if (!lack)
            continue;
        if (!vendor)
            return false;
        copper += lack * reagent.VendorCopper;
        town.Vendor = true;
        town.VendorUnits.emplace_back(reagent.Item, static_cast<uint32_t>(std::min<uint64_t>(lack, UINT32_MAX)));
    }
    return true;
}

// The most casts up to `most` the sources give for at most `spend` copper (more casts never cost less)
inline uint32_t CraftCastsWithin(CraftLine const& line, uint32_t most, CraftSources const& from, uint64_t spend)
{
    uint32_t low = 0;
    uint32_t high = most;
    while (low < high)
    {
        uint32_t const mid = low + (high - low + 1) / 2;
        uint64_t copper = 0;
        CraftTown unused;
        if (CraftCastsFit(line, mid, from, copper, unused) && copper <= spend)
            low = mid;
        else
            high = mid - 1;
    }
    return low;
}

// Economy ED5d: a pigment nobody offers is wanted as the herbs that give it. While no source gives a cast of the path's
// next craft: of `milled` (the same craft with one reagent as a herb of it, CraftReagent::Pigment) the one that finds
// its reagents for the most casts of the run within its gold, at equal casts the cheapest, by its position; none finds
// them for one: milled.size()
inline std::size_t MilledCraftOf(CraftLine const& next, std::vector<CraftLine> const& milled)
{
    CraftSources const every{true, true, true, true};
    if (CraftCastsWithin(next, 1, every, UINT64_MAX))
        return milled.size();
    std::size_t best = milled.size();
    uint32_t most = 0;
    uint64_t least = 0;
    for (std::size_t at = 0; at < milled.size(); ++at)
    {
        if (!CraftCastsWithin(milled[at], 1, every, UINT64_MAX))
            continue;
        uint32_t const casts = CraftCastsWithin(milled[at], RunCasts(milled[at]), every, milled[at].SpendCopper);
        uint64_t copper = 0;
        CraftTown unused;
        CraftCastsFit(milled[at], casts, every, copper, unused);
        if (best < milled.size() && (casts < most || (casts == most && copper >= least)))
            continue;
        best = at;
        most = casts;
        least = copper;
    }
    return best;
}

// Economy ED5a: the craft a town run makes. The path's next craft while the bags, the bank, the mail, a vendor and the
// house together give a cast of it, whatever it costs; else the first of `parts` that makes a reagent the next craft
// lacks: known, still giving a point, a cast of it to be had. No such part: the next craft, whose cause the row names.
// `parts` holds the lines of the known recipes for its reagents, each with its product as Part.Item; `nextCasts` the
// casts the path plans of the next craft
inline CraftLine RunCraftOf(CraftLine const& next, uint32_t nextCasts, std::vector<CraftLine> const& parts)
{
    CraftSources const every{true, true, true, true};
    if (CraftCastsWithin(next, 1, every, UINT64_MAX))
        return next;
    for (CraftLine const& part : parts)
    {
        auto const wanted =
            std::find_if(next.Reagents.begin(), next.Reagents.end(),
                         [&part](CraftReagent const& reagent) { return reagent.Item == part.Part.Item; });
        if (wanted == next.Reagents.end() || !part.Known || part.Cooling || !(part.PointsPerCast > 0.0f) ||
            !CraftCastsWithin(part, 1, every, UINT64_MAX))
            continue;
        CraftLine alone;
        alone.Reagents.push_back(*wanted);
        if (CraftCastsWithin(alone, 1, every, UINT64_MAX))
            continue;
        CraftLine chosen = part;
        chosen.Part = {next.Recipe, wanted->Item, wanted->PerCast * std::max(nextCasts, 1u)};
        return chosen;
    }
    return next;
}

// Economy ED5a: the part whose units stay claimed from the sale after a trip's plan: the planned run's own, else the
// one made before while the path's next craft is still the one it was made for
inline CraftPart KeptPart(CraftPart const& before, CraftLine const& line, bool planned)
{
    if (planned)
        return line.Part;
    uint32_t const next = line.Part.For ? line.Part.For : line.Recipe;
    return before.For && before.For == next ? before : CraftPart{};
}

// The profession rank the trip's profession learn gives; Spell 0 = none
struct TripRank
{
    uint32_t Spell = 0;  // the trainer spell (ErrandSnapshot::Profession)
    uint32_t Cap = 0;    // the skill cap it gives
};

// Economy ED11a: a craft gains no point past the skill cap, so the run's lag ends at the cap: the bot's own (`max`),
// or that of the rank the trip learns. At the cap without a rank the lag stays, and no cast gives a point (no_recipe)
inline void LimitToCap(CraftLine& line, uint32_t max, TripRank const& rank)
{
    line.Cap = std::max(max, rank.Cap);
    if (line.Cap > line.Skill)
        line.LagPoints = std::min(line.LagPoints, line.Cap - line.Skill);
    line.RankBy = rank.Cap > max && line.Skill + line.LagPoints > max ? rank.Spell : 0;
}

// One of the snapshot's stops offers all of `services`
inline bool HasServices(std::vector<ServiceStop> const& stops, uint32_t services)
{
    return std::any_of(stops.begin(), stops.end(),
                       [services](ServiceStop const& stop) { return (stop.Services & services) == services; });
}

// Economy EC45: the line's recipe is known for its town run when the bot knows it or the trip's profession learn is
// that recipe's trainer spell: its trainer stop comes before the craft (LearnBeforeCraft)
inline bool KnownOnTrip(ErrandSnapshot const& snapshot)
{
    CraftLine const& line = snapshot.Craft.Line;
    return line.Known || (line.TaughtBy && line.TaughtBy == snapshot.Profession.Spell);
}

// The town run of the line that lags: the casts that close the lag, at most what the bags, the bank, the mail, a supply
// vendor and the house within its ceilings give for the gold the run may spend; worth their points at the trip rules'
// price of a point (its minutes of play at the earning rate), never the sale of what it makes. The bank, the mail and
// the house count only for a bot the bank rule governs; the house and the mail need the town (SERVICE_TOWN), and so
// does a craft without a station, whose stop the town is. Without a town a station craft makes what needs none. A
// bot the bank rule does not govern takes nothing at the town, so a craft of its without a station plans no run and
// has no cause (its queued craft stays as before). A product that finds no room after the trip's sale plans no run
// and has no cause (ProvideCraft's rule)
// EC18: a craft's product finds room when its bag slots fit the free slots and the slots the trip's sale frees; a craft
// whose product takes none always does. The town line, the queued craft and the errand trigger ask this one rule
inline bool CraftFindsRoom(std::uint64_t productSlots, std::uint32_t freeSlots, std::uint32_t sellableSlots)
{
    return productSlots <= static_cast<std::uint64_t>(freeSlots) + sellableSlots;
}

inline CraftTown CraftTownOf(ErrandSnapshot const& snapshot)
{
    CraftTown town;
    CraftLine const& line = snapshot.Craft.Line;
    bool const station = line.Focus && !line.Carried;
    if (!line.LagPoints || (!station && !snapshot.Governed))
        return town;
    if (!line.Recipe || !KnownOnTrip(snapshot) || !(line.PointsPerCast > 0.0f))
    {
        town.Cause = CraftCause::NoRecipe;
        return town;
    }
    if (line.Focus && line.Cooling)
    {
        town.Cause = CraftCause::FireCooling;
        return town;
    }
    if (SameCraftLine(snapshot.Tried, snapshot))
    {
        town.Cause = CraftCause::Tried;
        return town;
    }

    uint32_t const most = RunCasts(line);
    CraftSources any;
    any.Bank = snapshot.Governed && HasServices(snapshot.Stops, SERVICE_BANKER);
    any.Mail = snapshot.Governed;
    any.House = snapshot.Governed;
    any.Vendor = HasServices(snapshot.Stops, SERVICE_VENDOR | SERVICE_SUPPLY_VENDOR);
    if (!CraftCastsWithin(line, most, any, UINT64_MAX))
    {
        town.Cause = CraftCause::NothingBuyable;
        return town;
    }
    if (!CraftCastsWithin(line, most, any, line.SpendCopper))
    {
        town.Cause = CraftCause::NoGold;
        return town;
    }

    CraftSources from = any;
    if (!HasServices(snapshot.Stops, SERVICE_TOWN))
    {
        from.Mail = false;
        from.House = false;
    }
    town.Casts = station || from.House ? CraftCastsWithin(line, most, from, line.SpendCopper) : 0;
    if (!town.Casts)
    {
        town.Cause = CraftCause::NoTown;
        return town;
    }
    if (!CraftFindsRoom(line.Slots, snapshot.FreeSlots, snapshot.SellableSlots))
    {
        town.Casts = 0;
        return town;
    }

    CraftCastsFit(line, town.Casts, from, town.BuyCopper, town);
    town.Points = RunPoints(line, town.Casts);
    town.WorthCopper = town.Points * std::max(line.PointMinutes, 0.0f) * snapshot.Rates.EarnCopperPerMinute;
    return town;
}

// The skill path's crafts (§3.10, WR14). A line that lags opens its town run by the points it can make (economy EC15a,
// CraftTownOf): at the town without a station, at its station with one; its supply rides along before it, the vendor's
// reagents as a shop errand. Beside it the queued craft is its fallback (Held): when the run does not pay, the casts
// the bags allow still join a stop the trip makes anyway. Else the queued craft: at a stop with the station, worth the
// queue's net worth, so a queue worth more than the walk opens a trip of its own; without a station it joins any stop
// of a trip and opens none. A station the bot lights itself (WR15) needs no station stop: any stop takes the craft, and
// its worth may open a trip. No session crafts (economy EC42): no craft opens a stop where the bot stands
inline void ProvideCraft(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    CraftTown const town = CraftTownOf(snapshot);
    if (town.Casts)
    {
        CraftLine const& line = snapshot.Craft.Line;
        if (town.Vendor)
        {
            ErrandOffer shop;
            shop.Kind = ErrandKind::Shop;
            shop.Service = SERVICE_VENDOR | SERVICE_SUPPLY_VENDOR;
            shop.Id = CRAFT_SUPPLY_ID;
            shop.Supply = true;
            offers.push_back(shop);
        }
        ErrandOffer craft;
        craft.Kind = ErrandKind::Craft;
        craft.Service = line.Focus && !line.Carried ? SERVICE_STATION : SERVICE_TOWN;
        craft.WorthCopper = town.WorthCopper;
        craft.Id = line.Recipe;
        craft.Learns = line.Known ? line.RankBy : line.TaughtBy;
        offers.push_back(craft);
    }
    // A product that finds no room even after the trip's sale is not planned
    if (!snapshot.Craft.Spell || !CraftFindsRoom(snapshot.Craft.Slots, snapshot.FreeSlots, snapshot.SellableSlots))
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Craft;
    offer.Held = town.Casts > 0;
    offer.Service = snapshot.Craft.Focus && !snapshot.Craft.Carried ? SERVICE_STATION : 0;
    float const worth = std::isfinite(snapshot.Craft.WorthCopper) ? std::max(snapshot.Craft.WorthCopper, 0.0f) : 0.0f;
    offer.WorthCopper = snapshot.Craft.Focus ? worth : 0.0f;  // worth 0 pays no detour: it only joins
    offer.Id = snapshot.Craft.Spell;
    offers.push_back(offer);
}

// A hunter without a pet (§3.11, WU21b): a trip to the beast's spawn, due at once; no service, the place is the beast's
inline void ProvideTame(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Pet.Beast)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Tame;
    offer.Placed = true;
    offer.Place = snapshot.Pet.Place;
    offer.WorthCopper = DueWorth(snapshot.Rates);
    offer.Id = snapshot.Pet.Beast;
    offer.Target = snapshot.Pet.Beast;
    offer.Due = true;
    offers.push_back(offer);
}

// A hunter with an unwanted pet (§3.11, WU21c): a trip to a stable master, due once the slot is paid (the need's
// rule); the stop's visit stores the pet and puts the tame of the wanted beast after it on the trip. The offer is not
// placed (any stable master takes it); its Place is the beast's spawn, which PlanTrip holds to the tame's walk limit
inline void ProvideStable(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Stable.Beast)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Stable;
    offer.Service = SERVICE_STABLE_MASTER;
    offer.Place = snapshot.Stable.Place;
    offer.WorthCopper = DueWorth(snapshot.Rates);
    offer.Id = snapshot.Stable.Beast;
    offer.Target = snapshot.Stable.Beast;
    offer.Due = true;
    offers.push_back(offer);
}

// The errand check on a map without a vendor that trades with the bot (WU12 NOTE 4): a trainer need still plans its
// trip (class training or a riding rank, their trainers are stops of their own); without one it is skipped
constexpr bool ErrandCheckPlans(bool vendorOnMap, bool trainerWanted) { return vendorOnMap || trainerWanted; }

// A bag ShouldBuyBag takes; buying it now gains its slots until the next vendor stop (as the goal model's bag offer)
inline void ProvideBags(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    for (BagOfferAt const& bag : snapshot.Bags)
    {
        if (bag.Slots <= bag.ReplacedSlots)
            continue;

        BagBuyInput in;
        in.Price = bag.Price;
        in.Worth = AuctionRules::BagCeiling(
            BagWorth(snapshot.Rates, snapshot.FreeSlots, bag.Slots, bag.ReplacedSlots, snapshot.BagHorizonHours), 0,
            snapshot.Weight);
        in.Gold = snapshot.Money;
        in.Reserve = snapshot.Reserve;
        in.ThriftPercent = snapshot.ThriftPercent;
        in.BudgetPercent = snapshot.BagBudgetPercent;
        if (!ShouldBuyBag(in))
            continue;

        float const worth =
            SaleWorth(snapshot.Rates, snapshot.FreeSlots, bag.Slots - bag.ReplacedSlots, snapshot.MinutesToNextStop);
        offers.push_back({ErrandKind::BuyBag, SERVICE_VENDOR, true, bag.Place, worth, bag.Item, bag.Vendor, false});
    }
}

inline void ProvideHearth(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    for (PlaceOffer const& inn : snapshot.Inns)
        offers.push_back(
            {ErrandKind::BindHearth, SERVICE_INNKEEPER, true, inn.Place, inn.WorthCopper, inn.Id, inn.Target, false});
}

inline void ProvideFlightNodes(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    for (PlaceOffer const& node : snapshot.FlightNodes)
        offers.push_back({ErrandKind::LearnFlight, SERVICE_FLIGHT_MASTER, true, node.Place, node.WorthCopper, node.Id,
                          node.Target, false});
}

// The mail errand (WB8): the worth of MailErrandWorth with the bot's orderliness as weight. The unopened part
// (waiting x default) is capped below a detour's least cost, so it joins a stop that has a mailbox but never opens one;
// what the bot saw or expects counts in full and can pay a detour. Placed nowhere: any stop with a mailbox takes it
inline float MailWorth(ErrandSnapshot const& snapshot)
{
    float const weight = BankMail::OrderlinessWeight(snapshot.Orderliness);
    double const full = BankMail::MailErrandWorth(snapshot.MailWaiting, snapshot.MailDefaultWorth,
                                                  snapshot.MailSeenCopper, snapshot.MailExpectedCopper, weight);
    double const unopened = BankMail::MailErrandWorth(snapshot.MailWaiting, snapshot.MailDefaultWorth, 0, 0, weight);
    double const cap =
        static_cast<double>(UNOPENED_MAIL_VISIT_SHARE) * STOP_VISIT_MINUTES * snapshot.Rates.EarnCopperPerMinute;
    double const worth = full - unopened + std::min(unopened, std::max(cap, 0.0));
    return static_cast<float>(std::min(std::max(worth, 0.0), 4.0e9));
}

// EC15a: also for a town run whose purchase or waiting units come by mail (a won auction's mail is sent at once): taken
// before the craft
inline void ProvideMail(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    bool const supply = snapshot.Governed && CraftTownOf(snapshot).Mail;
    if (!supply && (!snapshot.Governed || (!snapshot.MailWaiting && !snapshot.MailSeenCopper &&
                                           !snapshot.MailExpectedCopper && !snapshot.OrderMail)))
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Mail;
    offer.Service = SERVICE_MAILBOX;
    offer.WorthCopper = MailWorth(snapshot) + (snapshot.OrderMail ? FavourWorth(snapshot.Rates) : 0.0f);
    offer.Supply = supply;
    offers.push_back(offer);
}

// The withdrawal of the banked sale stock (NR12b): worth the stock's gain over the vendor, which PlanTrip counts only
// with an auction stop after it, so the stock is never fetched without its auction nor its auction drawn without it
constexpr uint32_t STOCK_WITHDRAW_ID = 1;

// Due items waiting in the bank, weighted by orderliness; and the banked sale stock's withdrawal for an auction
inline void ProvideBankWithdraw(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Governed)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::BankWithdraw;
    offer.Service = SERVICE_BANKER;
    if (snapshot.BankDueCount)
    {
        offer.WorthCopper =
            static_cast<float>(snapshot.BankDueWorth) * BankMail::OrderlinessWeight(snapshot.Orderliness);
        offers.push_back(offer);
    }
    if (snapshot.BankStockWorth)
    {
        offer.Id = STOCK_WITHDRAW_ID;
        offer.WorthCopper = static_cast<float>(snapshot.BankStockWorth);
        offers.push_back(offer);
    }
    // EC15a: a town run's units in the bank, so the craft finds in the bags what its worth counted; worth nothing of
    // its own, it rides along with the craft
    if (CraftTownOf(snapshot).Bank)
    {
        offer.Id = CRAFT_WITHDRAW_ID;
        offer.WorthCopper = 0.0f;
        offer.Supply = true;
        offers.push_back(offer);
    }
}

// Kept items out of the bags: the slots they free are worth the same as a sale's until the next stop, unweighted.
// BankDepositSlots counts kept stacks, one slot each. The trip's sale frees its slots first, so the deposit's slots
// are priced as added past the free ones and the sellable ones
inline void ProvideBankDeposit(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Governed || !snapshot.BankDepositSlots)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::BankDeposit;
    offer.Service = SERVICE_BANKER;
    uint32_t const afterSale = snapshot.FreeSlots > UINT32_MAX - snapshot.SellableSlots
                                   ? UINT32_MAX
                                   : snapshot.FreeSlots + snapshot.SellableSlots;
    offer.WorthCopper = SaleWorth(snapshot.Rates, afterSale, snapshot.BankDepositSlots, snapshot.MinutesToNextStop);
    offers.push_back(offer);
}

// The guild's bank (guilds WGU2b): what a guildmate could use goes there instead of to the vendor, so the bot earns
// nothing by it. It joins a stop the trip makes anyway and pays no detour; as a favour it is worth a trip to a vault
// within a few minutes (WGU4e), once a day for what the bot has to put in
inline void ProvideGuildBank(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    if (!snapshot.Governed || !snapshot.GuildBankOpen)
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::GuildBank;
    offer.Service = SERVICE_GUILD_BANK;
    offer.WorthCopper = snapshot.GuildBankTrip ? FavourWorth(snapshot.Rates) : JOIN_WORTH;
    offers.push_back(offer);
}

// Auction stock in the bags (WA3b) and the buy list's wanted lines (WA4b): worth what listing the stock fetches above
// a vendor's payout plus what the wanted lines save under their ceilings at their typical prices, against the detour
// like any errand (selling and buying share one stop); an auctioneer beside a stop the bot makes anyway joins it. It
// comes before the deposit, which would bank the stock, and the mailbox, where a sale's money arrives later. Banked
// sale stock (NR12b) makes the offer too, worth nothing of its own: its gain is the withdrawal's (PlanTrip); so does a
// town run that buys at the house (EC15a): the purchase is the craft's supply
inline void ProvideAuction(ErrandSnapshot const& snapshot, std::vector<ErrandOffer>& offers)
{
    uint64_t const worth =
        static_cast<uint64_t>(snapshot.AuctionStockWorth) + snapshot.AuctionWantedWorth + snapshot.AuctionGearWorth;
    bool const supply = snapshot.Governed && CraftTownOf(snapshot).Auction;
    if (!snapshot.Governed || (!worth && !snapshot.BankStockWorth && !supply))
        return;

    ErrandOffer offer;
    offer.Kind = ErrandKind::Auction;
    offer.Service = SERVICE_AUCTIONEER;
    offer.WorthCopper = static_cast<float>(worth);
    offer.Supply = supply;
    offers.push_back(offer);
}

// noauction (AH20): the auction offers and the banked stock's withdrawal (which PlanTrip counts only with its
// auctioneer) leave the plan; the other errands stay
inline void DropAuctionOffers(std::vector<ErrandOffer>& offers)
{
    std::erase_if(offers,
                  [](ErrandOffer const& offer)
                  {
                      return offer.Kind == ErrandKind::Auction ||
                             (offer.Kind == ErrandKind::BankWithdraw && offer.Id == STOCK_WITHDRAW_ID);
                  });
}

// A mailbox or banker near a stop is done at that stop (STOP_JOIN_YARDS): its service bit goes onto the nearest stop
// within that distance, else it stands as a stop of its own. PlanTrip joins an unplaced errand only to a stop whose
// Services carry the bit, so the snapshot's stops come through here (WB8)
inline void MergeServiceStops(std::vector<ServiceStop>& stops, std::vector<ServiceStop> const& extras)
{
    for (ServiceStop const& extra : extras)
    {
        ServiceStop* nearest = nullptr;
        float best = STOP_JOIN_YARDS;
        for (ServiceStop& stop : stops)
        {
            float const yards = Yards(stop.Place, extra.Place);
            if (yards <= best)
            {
                best = yards;
                nearest = &stop;
            }
        }
        if (nearest)
            nearest->Services |= extra.Services;
        else
            stops.push_back(extra);
    }
}

// NR12b: an auction errand is still ahead of a running trip from stop `from` on (that stop's own while its flag
// stands): the bank visit there finds the sale stock due for it. A stop's flag drops once its errand ran, so an
// auction stop before the bank's makes nothing due
template <typename Stop>
inline bool AuctionAhead(std::vector<Stop> const& stops, std::size_t from)
{
    for (std::size_t s = from; s < stops.size(); ++s)
        if (stops[s].auction)
            return true;
    return false;
}

// The travel plan's providers; a later plan adds its row to its own copy of this table, PlanTrip stays as it is
inline std::vector<ProviderRow> const& TravelProviders()
{
    static std::vector<ProviderRow> const rows = {
        {ErrandKind::TurnIn, "turn_in", &ProvideTurnIns},
        {ErrandKind::Sell, "sell", &ProvideSale},
        {ErrandKind::Repair, "repair", &ProvideRepair},
        {ErrandKind::BuyBag, "buy_bag", &ProvideBags},
        {ErrandKind::BindHearth, "bind_hearth", &ProvideHearth},
        {ErrandKind::LearnFlight, "learn_flight", &ProvideFlightNodes},
        {ErrandKind::Shop, "shop", &ProvideShopping},
        {ErrandKind::Train, "train", &ProvideTraining},
        {ErrandKind::Ride, "ride", &ProvideRiding},
        {ErrandKind::PvpGear, "pvp_gear", &ProvidePvpGear},
        {ErrandKind::Weapon, "weapon", &ProvideWeaponMaster},
        {ErrandKind::Profession, "profession", &ProvideProfession},
        {ErrandKind::Tame, "tame", &ProvideTame},
        {ErrandKind::Stable, "stable", &ProvideStable},
        {ErrandKind::Charter, "charter", &ProvideGuildMaster},
    };
    return rows;
}

// The trip's providers with the bank and mail rows. A stop does its errands in the order the offers come, the town
// run's order (economy EC15a, EC.12): a banker's withdrawal first (it may bring gear, sellable items or a craft's
// units), the guild's bank before the vendor gets what a guildmate could use, then selling and the rest, the auction
// (listing and buying), the mailbox (where a purchase arrives at once), the supply vendor's reagents and the craft,
// then the deposit, which would bank the stock and may bank the products. A craft at a stop with an auctioneer posts
// what it made after it (PostsAfterCraft)
inline std::vector<ProviderRow> const& TripProviders()
{
    static std::vector<ProviderRow> const rows = []
    {
        std::vector<ProviderRow> all = {{ErrandKind::BankWithdraw, "bank_withdraw", &ProvideBankWithdraw},
                                        {ErrandKind::GuildBank, "guild_bank", &ProvideGuildBank}};
        all.insert(all.end(), TravelProviders().begin(), TravelProviders().end());
        all.push_back({ErrandKind::Auction, "auction", &ProvideAuction});
        all.push_back({ErrandKind::Mail, "mail", &ProvideMail});
        all.push_back({ErrandKind::Craft, "craft", &ProvideCraft});
        all.push_back({ErrandKind::BankDeposit, "bank_deposit", &ProvideBankDeposit});
        return all;
    }();
    return rows;
}

inline std::vector<ErrandOffer> CollectOffers(ErrandSnapshot const& snapshot, std::vector<ProviderRow> const& rows)
{
    std::vector<ErrandOffer> offers;
    for (ProviderRow const& row : rows)
        row.Provide(snapshot, offers);
    return offers;
}

// NR3 (NR.4): the errands that start a fight: the tame (it clears the site and fights the beast through the channel)
// and the stable's swap (it tames the wanted pet after storing the old one)
constexpr bool ErrandStartsFight(ErrandKind kind) { return kind == ErrandKind::Tame || kind == ErrandKind::Stable; }

// A sick bot's trip (NR.4): no errand that starts a fight, no service stop and no placed errand outside the safe area
// the bot stands in. `safeAt(place)` answers whether the walk from the bot to the place stays in that area
// (Upkeep::SafeLeg on foot); the healthy bot's trip never calls this
template <typename SafeAt>
inline void KeepSickErrands(std::vector<ServiceStop>& stops, std::vector<ErrandOffer>& offers, SafeAt const& safeAt)
{
    stops.erase(
        std::remove_if(stops.begin(), stops.end(), [&safeAt](ServiceStop const& stop) { return !safeAt(stop.Place); }),
        stops.end());
    offers.erase(std::remove_if(offers.begin(), offers.end(), [&safeAt](ErrandOffer const& offer)
                                { return ErrandStartsFight(offer.Kind) || (offer.Placed && !safeAt(offer.Place)); }),
                 offers.end());
}

struct TripStop
{
    ErrandPlace Place;
    uint32_t Services = 0;
    uint32_t Id = 0;       // the service stop's entry; 0 for a placed errand's own place
    uint32_t Trainer = 0;  // the trainer to visit at this stop when it is not the stop's own entry (ServiceStop)
    bool OnRoute = false;  // a stop the bot makes anyway
    float DetourMinutes = 0.0f;
    std::vector<ErrandOffer> Errands;
    float CostMinutes = 0.0f;  // the minutes its detour is priced by (CostMinutes: with the way back to the work)
    bool OpensTrip = false;    // its detour paid the usual trip's minutes (DetourCost, NQ8)
};

struct TripRequest
{
    ErrandPlace Start;
    std::vector<TripStop> Route;  // the stops the bot makes anyway, in order; may be empty
    float YardsPerSecond = 0.0f;
    SlotRates Rates;
    // The bot's work, where it goes on after the trip (its route's next stop, QS5); none: no route, a test
    bool HasWork = false;
    ErrandPlace Work;
    // The order's vendor or trainer and its spawn: the trip's first stop, the plan's own or one the errand start adds.
    // Hand-ins are placed on the trip as it will be walked (PN5). 0: an unordered trip
    std::uint32_t OrderedEntry = 0;
    ErrandPlace OrderedPlace;
};

struct Refusal
{
    ErrandOffer Offer;
    char const* Reason = "";  // detour_not_worth, too_far, no_stop; place_refused (KeepUnrefusedErrands)
    float CostCopper = 0.0f;  // the cheapest detour it would need (detour_not_worth)
    float WalkMinutes = 0.0f;
    float BackMinutes = 0.0f;  // what the way back to the work adds to WalkMinutes in the cost (CostMinutes)
};

// A ready hand-in the trip passes without taking it, within twice HAND_IN_DETOUR_MINUTES (PN5)
struct PassedHandIn
{
    ErrandOffer Offer;
    float DetourMinutes = 0.0f;  // the walk passing its ender would add (InsertYards)
};

struct TripPlan
{
    std::vector<TripStop> Stops;
    std::vector<Refusal> Refused;
    std::vector<PassedHandIn> Passed;
    std::size_t BeforeOrdered = 0;  // the hand-in stops walked before the ordered one (PN5)
};

inline bool StopTakes(TripStop const& stop, ErrandOffer const& offer)
{
    if (offer.Placed)
        return Yards(stop.Place, offer.Place) <= STOP_JOIN_YARDS;
    // A craft without a station (or with one the bot lights itself) is done wherever the trip stops
    if (!offer.Service)
        return offer.Kind == ErrandKind::Craft;

    return (stop.Services & offer.Service) == offer.Service;
}

// The word of an errand left out because the record of failed attempts refuses its place (KeepUnrefusedErrands): its
// own (R4), neither the entry's cause nor no_stop
constexpr char const* PLACE_REFUSED = "place_refused";

// NR9 (NR8: trips planned to a place where a trip had just died three times): no stop and no placed errand at a place
// the record of failed attempts refuses (`refusedAt(place)`: a live entry there, FailedAttempts::IsPlaceRefused), so
// the planner takes the next stop that serves; an errand that only refused stops took is left out too. What it leaves
// out comes back as refusals with the word PLACE_REFUSED; a hand-in is left out without one (the route owns it). The
// ordered stop never passes through it (an order names its vendor); refusedAt is asked once per stop and placed errand
template <typename RefusedAt>
inline std::vector<Refusal> KeepUnrefusedErrands(std::vector<ServiceStop>& stops, std::vector<ErrandOffer>& offers,
                                                 RefusedAt const& refusedAt)
{
    std::vector<ServiceStop> keptStops;
    std::vector<TripStop> kept;  // the places left: the kept stops and the kept placed errands' own places
    std::vector<TripStop> refused;
    for (ServiceStop const& stop : stops)
    {
        TripStop const place{stop.Place, stop.Services, stop.Id, stop.Trainer, false, 0.0f, {}};
        if (refusedAt(stop.Place))
            refused.push_back(place);
        else
        {
            kept.push_back(place);
            keptStops.push_back(stop);
        }
    }
    stops = std::move(keptStops);
    std::vector<bool> placeRefused(offers.size(), false);
    for (std::size_t i = 0; i < offers.size(); ++i)
        if (offers[i].Placed)
        {
            placeRefused[i] = refusedAt(offers[i].Place);
            if (!placeRefused[i] && offers[i].Kind != ErrandKind::TurnIn)
                kept.push_back({offers[i].Place, offers[i].Service, offers[i].Target, 0, false, 0.0f, {}});
        }
    auto const takenAt = [](std::vector<TripStop> const& places, ErrandOffer const& offer)
    {
        return std::any_of(places.begin(), places.end(),
                           [&offer](TripStop const& place) { return StopTakes(place, offer); });
    };
    std::vector<Refusal> out;
    std::vector<ErrandOffer> keptOffers;
    for (std::size_t i = 0; i < offers.size(); ++i)
    {
        ErrandOffer const& offer = offers[i];
        bool const left = offer.Placed ? placeRefused[i] : takenAt(refused, offer) && !takenAt(kept, offer);
        if (!left)
            keptOffers.push_back(offer);
        else if (offer.Kind != ErrandKind::TurnIn)
            out.push_back({offer, PLACE_REFUSED, 0.0f, 0.0f});
    }
    offers = std::move(keptOffers);
    return out;
}

// NR9: the vendor part of a stop passed without a sale, by what stopped it: its vendor found neither near the stop nor
// by its spawn (no_vendor), or the vendor found gone or dead before the bot stood at it (vendor_gone); nullptr while
// it serves. The word of the `decision errand vendor` row (the skip row's no_vendor is the trip start's: no vendor in
// reach at all)
inline char const* VendorPassedWord(bool found, bool serving)
{
    return !found ? "no_vendor" : !serving ? "vendor_gone" : nullptr;
}

// A stop with a trainer within STOP_JOIN_YARDS takes the training of that trainer, as an errand place within that
// distance is done at the stop: the stop gets the trainer service and the trainer's entry (the bot walks the few yards
// on arrival). The first trainer in the order given wins; a stop that already has one, or is a trainer's own (of any
// trainer service), keeps it
inline void JoinTrainers(std::vector<ServiceStop>& stops, std::vector<ServiceStop> const& trainers, uint32_t service)
{
    for (ServiceStop& stop : stops)
    {
        if (stop.Trainer || (stop.Services & (service | TRAINER_SERVICES)))
            continue;

        for (ServiceStop const& trainer : trainers)
            if (Yards(stop.Place, trainer.Place) <= STOP_JOIN_YARDS)
            {
                stop.Services |= service;
                stop.Trainer = trainer.Id;
                break;
            }
    }
}

// The yards that passing `place` adds at the best point of the route, and that point. After the last stop the walk
// there counts once, standing for the way back (as TripWorthIt)
inline float InsertYards(ErrandPlace const& start, std::vector<TripStop> const& stops, ErrandPlace const& place,
                         std::size_t& index)
{
    index = stops.size();
    float best = Yards(stops.empty() ? start : stops.back().Place, place);
    for (std::size_t i = 0; i < stops.size(); ++i)
    {
        ErrandPlace const& from = i ? stops[i - 1].Place : start;
        float const extra = Yards(from, place) + Yards(place, stops[i].Place) - Yards(from, stops[i].Place);
        if (extra < best)
        {
            best = extra;
            index = i;
        }
    }
    return best;
}

// The minutes a detour is priced by (QS5, an errand trip is a round trip): passing `place` at `index` of `stops`
// (InsertYards' point, `minutes` its walk). After the last stop, with the bot's work on the same map, the way on to
// the work replaces the way from the last stop to it: a stop on the way back costs about nothing, one behind the bot
// up to twice its walk. Between two stops, or without work (none known, another map), the walk as InsertYards counts
// it. The walk limit keeps the walk there (`minutes`)
inline float CostMinutes(TripRequest const& request, std::vector<TripStop> const& stops, ErrandPlace const& place,
                         std::size_t index, float minutes)
{
    if (index < stops.size() || !request.HasWork || !std::isfinite(minutes) || request.YardsPerSecond <= 0.0f)
        return minutes;

    ErrandPlace const& last = stops.empty() ? request.Start : stops.back().Place;
    float const back = Yards(place, request.Work) - Yards(last, request.Work);
    if (!std::isfinite(back))
        return minutes;
    return std::max(0.0f, minutes + WalkMinutes(back, request.YardsPerSecond));
}

// The tame that follows a pet swap at the stable (WU21c, WUL11): the beast joins the rest of the trip (the stops after
// `here`) at the point where it adds the fewest yards, the index into `rest`; next (0) when nothing is left or no
// point is on the beast's map
inline std::size_t TameInsertAt(ErrandPlace const& here, std::vector<TripStop> const& rest, ErrandPlace const& beast)
{
    std::size_t index = 0;
    float const yards = InsertYards(here, rest, beast, index);
    return std::isfinite(yards) ? index : 0;
}

// The stop of a trip that holds the riding errand on `service`, or the trip's size when none does
inline std::size_t RideStop(std::vector<TripStop> const& stops, uint32_t service)
{
    for (std::size_t i = 0; i < stops.size(); ++i)
        for (ErrandOffer const& errand : stops[i].Errands)
            if (errand.Kind == ErrandKind::Ride && errand.Service == service)
                return i;
    return stops.size();
}

// A rank and its mount on one trip (WU26c): the vendor sells the mount only to a bot that knows the rank, so the riding
// trainer's stop comes before the mount vendor's when the detour order put it after
inline void RankBeforeMount(std::vector<TripStop>& stops)
{
    std::size_t const trainer = RideStop(stops, SERVICE_RIDING_TRAINER);
    std::size_t const vendor = RideStop(stops, SERVICE_MOUNT_VENDOR);
    if (trainer < stops.size() && vendor < trainer)
        std::rotate(stops.begin() + static_cast<std::ptrdiff_t>(vendor),
                    stops.begin() + static_cast<std::ptrdiff_t>(trainer),
                    stops.begin() + static_cast<std::ptrdiff_t>(trainer) + 1);
}

// The first errand of a kind at a stop, or its errands' end
inline std::vector<ErrandOffer>::iterator FindErrand(TripStop& stop, ErrandKind kind)
{
    return std::find_if(stop.Errands.begin(), stop.Errands.end(),
                        [kind](ErrandOffer const& errand) { return errand.Kind == kind; });
}

// A stop the trip has vendor business at: the bot sells there, whatever else it came for
inline bool SellsAt(TripStop const& stop)
{
    return (stop.Services & SERVICE_VENDOR) &&
           std::any_of(stop.Errands.begin(), stop.Errands.end(), [](ErrandOffer const& errand)
                       { return (errand.Service & (SERVICE_VENDOR | SERVICE_REPAIR)) != 0; });
}

// Economy EC45: a craft whose recipe or skill rank (ED11a) the trip learns comes after the profession stop that teaches
// it (at that stop the trainer comes before the craft): its station's stop moves behind it or, without a station, the
// errand alone. Without that stop on the trip the craft is left out, as the bot could not cast it
inline void LearnBeforeCraft(std::vector<TripStop>& stops)
{
    auto const at = [&stops](std::size_t i) { return stops.begin() + static_cast<std::ptrdiff_t>(i); };
    for (std::size_t i = 0; i < stops.size(); ++i)
    {
        auto const craft = std::find_if(stops[i].Errands.begin(), stops[i].Errands.end(), [](ErrandOffer const& errand)
                                        { return errand.Kind == ErrandKind::Craft && errand.Learns; });
        if (craft == stops[i].Errands.end())
            continue;

        uint32_t const learns = craft->Learns;
        std::size_t teach = stops.size();
        for (std::size_t j = 0; j < stops.size() && teach == stops.size(); ++j)
            if (std::any_of(stops[j].Errands.begin(), stops[j].Errands.end(), [learns](ErrandOffer const& errand)
                            { return errand.Kind == ErrandKind::Profession && errand.Id == learns; }))
                teach = j;
        if (teach <= i)
            return;

        if (teach < stops.size() && craft->Service)
        {
            std::rotate(at(i), at(i + 1), at(teach + 1));
            return;
        }
        ErrandOffer const moved = *craft;
        stops[i].Errands.erase(craft);
        if (teach < stops.size())
            stops[teach].Errands.push_back(moved);
        if (stops[i].Errands.empty() && !stops[i].OnRoute)
            stops.erase(at(i));
        return;
    }
}

// Full bags sell before they craft (NR22): a bank stop that withdraws comes before the trip's last vendor stop, and the
// craft after it, its station's stop moved or, without a station, the errand alone
inline void SellBeforeCraft(std::vector<TripStop>& stops)
{
    std::size_t sale = stops.size();
    for (std::size_t i = 0; i < stops.size(); ++i)
        if (SellsAt(stops[i]))
            sale = i;
    if (sale == stops.size())
        return;

    auto const at = [&stops](std::size_t i) { return stops.begin() + static_cast<std::ptrdiff_t>(i); };
    for (std::size_t i = sale + 1; i < stops.size(); ++i)
        if (FindErrand(stops[i], ErrandKind::BankWithdraw) != stops[i].Errands.end())
        {
            std::rotate(at(sale), at(i), at(i + 1));
            ++sale;
        }
    // A trip holds one craft
    for (std::size_t i = 0; i < sale; ++i)
    {
        auto const craft = FindErrand(stops[i], ErrandKind::Craft);
        if (craft == stops[i].Errands.end())
            continue;

        if (craft->Service)
            std::rotate(at(i), at(i + 1), at(sale + 1));
        else
        {
            stops[sale].Errands.push_back(*craft);
            stops[i].Errands.erase(craft);
            if (stops[i].Errands.empty() && !stops[i].OnRoute)
                stops.erase(at(i));
        }
        return;
    }
}

// Economy EC15a (EC.12): a craft after its supply. The purchase's mail after its auction (at the auction's stop when
// it has a mailbox, else that stop moves behind it); then the craft's stop (its station's, or the town's without one:
// a town run's craft always has one) after every later stop of its supply, as SellBeforeCraft moves it after the sale
inline void SupplyBeforeCraft(std::vector<TripStop>& stops)
{
    auto const at = [&stops](std::size_t i) { return stops.begin() + static_cast<std::ptrdiff_t>(i); };
    auto const first = [&stops](auto const& is)
    {
        for (std::size_t i = 0; i < stops.size(); ++i)
            if (std::any_of(stops[i].Errands.begin(), stops[i].Errands.end(), is))
                return i;
        return stops.size();
    };
    auto const purchase = [](ErrandOffer const& errand) { return errand.Supply && errand.Kind == ErrandKind::Auction; };
    auto const itsMail = [](ErrandOffer const& errand) { return errand.Supply && errand.Kind == ErrandKind::Mail; };
    std::size_t const auction = first(purchase);
    std::size_t const mail = first(itsMail);
    if (auction < stops.size() && mail < auction)
    {
        if (stops[auction].Services & SERVICE_MAILBOX)
        {
            auto const errand = std::find_if(stops[mail].Errands.begin(), stops[mail].Errands.end(), itsMail);
            ErrandOffer const moved = *errand;
            stops[mail].Errands.erase(errand);
            std::vector<ErrandOffer>& to = stops[auction].Errands;
            to.insert(std::find_if(to.begin(), to.end(), purchase) + 1, moved);
            if (stops[mail].Errands.empty() && !stops[mail].OnRoute)
                stops.erase(at(mail));
        }
        else
            std::rotate(at(mail), at(mail + 1), at(auction + 1));
    }

    std::size_t const craft = first([](ErrandOffer const& errand) { return errand.Kind == ErrandKind::Craft; });
    std::size_t last = craft;
    for (std::size_t i = craft + 1; i < stops.size(); ++i)
        if (std::any_of(stops[i].Errands.begin(), stops[i].Errands.end(),
                        [](ErrandOffer const& errand) { return errand.Supply; }))
            last = i;
    if (craft < stops.size() && last != craft)
        std::rotate(at(craft), at(craft + 1), at(last + 1));
}

// Economy EC15a: a craft done at a stop with an auctioneer posts what it made there after it (the run still stands at
// one); elsewhere its products wait for a later visit
inline bool PostsAfterCraft(TripStop const& stop)
{
    return (stop.Services & SERVICE_AUCTIONEER) &&
           std::any_of(stop.Errands.begin(), stop.Errands.end(),
                       [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::Craft; });
}

// What a town stop still has to do: the mail, the crafts, the post of what they made, the queued crafts tried
struct StopParts
{
    bool Mail = false;
    bool Craft = false;
    bool PostDue = false;
    uint8_t Tried = 0;
};

// Purchases that wait in the mail belong to the stop, whatever the trip planned there. A sale's inputs are crafted and
// posted; a green bought to disenchant is crafted (economy-2 ED4)
inline StopParts AfterPurchases(StopParts parts, bool saleCrafts, bool greenDue)
{
    if (saleCrafts)
    {
        parts.Mail = parts.Craft = parts.PostDue = true;
        parts.Tried = 0;
    }
    if (greenDue)
    {
        parts.Mail = parts.Craft = true;
        parts.Tried = 0;
    }
    return parts;
}

// The detour rule: an errand joins a stop already on the trip when one can take it; a new stop opens only when the
// pending errands it takes are worth more than its detour, the best gain first, until no detour pays. A detour is
// within ERRAND_MAX_WALK_MINUTES; the trip's own length is bounded by nothing else. Deterministic: candidates in the
// order given, strict comparisons.
inline TripPlan PlanTrip(TripRequest const& request, std::vector<ServiceStop> const& known,
                         std::vector<ErrandOffer> const& offers)
{
    TripPlan plan;
    plan.Stops = request.Route;
    for (TripStop& stop : plan.Stops)
        stop.OnRoute = true;

    std::vector<bool> done(offers.size(), false);
    // EC15a: a town run's fallback craft takes no part in the detour rule; it may join below, without a row
    for (std::size_t i = 0; i < offers.size(); ++i)
        done[i] = offers[i].Held;
    // The swap's beast (WU21d): the stable stores the pet only for a beast the tame offer would reach, the same walk
    // limit from the start as the tame's own trip; else the swap is refused too_far and the hunter keeps its pet
    for (std::size_t i = 0; i < offers.size(); ++i)
    {
        if (offers[i].Kind != ErrandKind::Stable)
            continue;

        float const minutes = WalkMinutes(Yards(request.Start, offers[i].Place), request.YardsPerSecond);
        if (minutes <= ERRAND_MAX_WALK_MINUTES)
            continue;

        done[i] = true;
        plan.Refused.push_back({offers[i], "too_far", 0.0f, minutes});
    }
    // NR12b: the banked sale stock is one errand of two stops, its withdrawal at a banker and its listing at an
    // auctioneer after it (or at the same stop, the withdrawal first). The withdrawal carries the stock's gain, the
    // auction offer only what the bags' stock and the wanted lines are worth; the gain counts only for a stop that
    // completes the pair, against its own detour and that of a banker stop it still needs, each new stop a detour as
    // for any errand. A bank stop past the auction would fetch the stock for nothing
    std::size_t stock = offers.size();
    std::size_t auction = offers.size();
    for (std::size_t i = 0; i < offers.size(); ++i)
    {
        if (offers[i].Kind == ErrandKind::BankWithdraw && offers[i].Id == STOCK_WITHDRAW_ID)
            stock = i;
        else if (offers[i].Kind == ErrandKind::Auction)
            auction = i;
    }
    auto const join = [&plan, &offers, &done, stock]()
    {
        for (std::size_t i = 0; i < offers.size(); ++i)
            for (TripStop& stop : plan.Stops)
                if (!done[i] && i != stock && StopTakes(stop, offers[i]))
                {
                    stop.Errands.push_back(offers[i]);
                    done[i] = true;
                }
    };
    // The candidate places: the known service stops, then each errand's own place. An ender is none: a hand-in is worth
    // nothing to the detour rule and gets its stop below (PN5), where no craft joins it
    std::vector<TripStop> candidates;
    for (ServiceStop const& service : known)
        candidates.push_back({service.Place, service.Services, service.Id, service.Trainer, false, 0.0f, {}});
    for (ErrandOffer const& offer : offers)
        if (offer.Placed && offer.Kind != ErrandKind::TurnIn)
            candidates.push_back({offer.Place, offer.Service, offer.Target, 0, false, 0.0f, {}});

    // A riding rank and its mount are one errand (WUL11): while the rank is pending, its stop counts both worths and
    // the mount alone counts nothing (the vendor sells it only to a bot that knows the rank); once the rank is on the
    // trip, the mount vendor's cheapest stop rides along without using a detour
    std::size_t rank = offers.size();
    std::size_t mount = offers.size();
    for (std::size_t i = 0; i < offers.size(); ++i)
        if (offers[i].Kind == ErrandKind::Ride)
            (offers[i].Service == SERVICE_RIDING_TRAINER ? rank : mount) = i;
    auto const rideAlong = [&plan, &offers, &done, &candidates, &request, &join, rank, mount]()
    {
        if (rank == offers.size() || !done[rank] || mount == offers.size() || done[mount])
            return;

        bool found = false;
        std::size_t bestCandidate = 0;
        std::size_t bestIndex = 0;
        float bestMinutes = 0.0f;
        for (std::size_t c = 0; c < candidates.size(); ++c)
        {
            if (!StopTakes(candidates[c], offers[mount]))
                continue;

            std::size_t index = 0;
            float const minutes =
                WalkMinutes(InsertYards(request.Start, plan.Stops, candidates[c].Place, index), request.YardsPerSecond);
            if (!(minutes <= ERRAND_MAX_WALK_MINUTES) || (found && !(minutes < bestMinutes)))
                continue;

            found = true;
            bestCandidate = c;
            bestIndex = index;
            bestMinutes = minutes;
        }
        if (!found)
            return;

        TripStop stop = candidates[bestCandidate];
        stop.DetourMinutes = bestMinutes;
        stop.CostMinutes = CostMinutes(request, plan.Stops, stop.Place, bestIndex, bestMinutes);
        plan.Stops.insert(plan.Stops.begin() + static_cast<std::ptrdiff_t>(bestIndex), std::move(stop));
        join();
    };
    // Economy EC15a: once the town run's craft is on the trip, its supply rides along without using a detour, as the
    // mount does: each pending supply errand at the candidate within the walk limit that adds the fewest minutes, the
    // purchase at the town while its mail is pending too. SupplyBeforeCraft orders them before the craft
    std::size_t craft = offers.size();
    for (std::size_t i = 0; i < offers.size(); ++i)
        if (offers[i].Kind == ErrandKind::Craft && !offers[i].Held)
            craft = i;
    auto const supplyAlong = [&plan, &offers, &done, &candidates, &request, &join, craft]()
    {
        if (craft == offers.size() || !done[craft])
            return;

        for (std::size_t i = 0; i < offers.size(); ++i)
        {
            if (done[i] || !offers[i].Supply)
                continue;

            ErrandOffer wanted = offers[i];
            if (wanted.Kind == ErrandKind::Auction)
                for (std::size_t m = 0; m < offers.size(); ++m)
                    if (!done[m] && offers[m].Supply && offers[m].Kind == ErrandKind::Mail)
                        wanted.Service |= SERVICE_MAILBOX;
            bool found = false;
            std::size_t bestCandidate = 0;
            std::size_t bestIndex = 0;
            float bestMinutes = 0.0f;
            for (std::size_t c = 0; c < candidates.size(); ++c)
            {
                if (!StopTakes(candidates[c], wanted))
                    continue;

                std::size_t index = 0;
                float const minutes = WalkMinutes(InsertYards(request.Start, plan.Stops, candidates[c].Place, index),
                                                  request.YardsPerSecond);
                if (!(minutes <= ERRAND_MAX_WALK_MINUTES) || (found && !(minutes < bestMinutes)))
                    continue;

                found = true;
                bestCandidate = c;
                bestIndex = index;
                bestMinutes = minutes;
            }
            if (!found)
                continue;

            TripStop stop = candidates[bestCandidate];
            stop.DetourMinutes = bestMinutes;
            stop.CostMinutes = CostMinutes(request, plan.Stops, stop.Place, bestIndex, bestMinutes);
            plan.Stops.insert(plan.Stops.begin() + static_cast<std::ptrdiff_t>(bestIndex), std::move(stop));
            join();
        }
    };

    // The first stop of `stops` that holds the auction errand, or that takes it while it is pending; the size if none
    auto const auctionAt = [&offers, &done, auction](std::vector<TripStop> const& stops)
    {
        if (auction == offers.size())
            return stops.size();

        std::size_t at = 0;
        auto const holds = [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::Auction; };
        while (at < stops.size() &&
               !(done[auction] ? std::any_of(stops[at].Errands.begin(), stops[at].Errands.end(), holds)
                               : StopTakes(stops[at], offers[auction])))
            ++at;
        return at;
    };
    // The banker in front of stop `before` of `stops`: of the candidates [first, last) with one, the place and index
    // that add the fewest minutes; false when none takes the withdrawal. The walk limit is the caller's. A banker that
    // takes the pending auction too is no second stop: the auction would join it and leave its own stop empty; it is
    // weighed as a stop of its own
    struct StockInsert
    {
        std::size_t Candidate = 0;
        std::size_t Index = 0;
        float Minutes = 0.0f;
    };
    auto const inFront = [&candidates, &offers, &done, &request, stock, auction](std::vector<TripStop> const& stops,
                                                                                 std::size_t before, std::size_t first,
                                                                                 std::size_t last, StockInsert& best)
    {
        bool found = false;
        for (std::size_t c = first; c < last; ++c)
        {
            if (!StopTakes(candidates[c], offers[stock]) ||
                (auction < offers.size() && !done[auction] && StopTakes(candidates[c], offers[auction])))
                continue;

            ErrandPlace const& place = candidates[c].Place;
            for (std::size_t s = 0; s <= before; ++s)
            {
                ErrandPlace const& from = s ? stops[s - 1].Place : request.Start;
                float const minutes =
                    WalkMinutes(Yards(from, place) + Yards(place, stops[s].Place) - Yards(from, stops[s].Place),
                                request.YardsPerSecond);
                if (!std::isfinite(minutes) || (found && !(minutes < best.Minutes)))
                    continue;

                found = true;
                best = {c, s, minutes};
            }
        }
        return found;
    };
    // NQ8: the usual trip's minutes are paid once, by the first stop farther than STOP_JOIN_YARDS from the bot and from
    // every stop of `stops` (the route's too); a stop beside one, and every stop after the trip opened, costs its walk
    // and visit. A stop that paid nothing (the mount riding along) opens no trip, so a far stop after it still pays
    bool opened = false;
    auto const opensTrip = [&request, &opened](std::vector<TripStop> const& stops, ErrandPlace const& place)
    {
        if (opened || Yards(request.Start, place) <= STOP_JOIN_YARDS)
            return false;
        return std::none_of(stops.begin(), stops.end(),
                            [&place](TripStop const& stop) { return Yards(stop.Place, place) <= STOP_JOIN_YARDS; });
    };
    // Candidate `c`, inserted at `index` with `minutes` of its own and taking the pending auction, completes the pair
    // when a banker comes before it: a stop of the trip (no further minutes) or a stop of its own in front (Banker).
    // Each new stop is a detour of its own, as for any errand
    struct StockPair
    {
        bool Found = false;
        bool Banker = false;
        StockInsert Insert;
        float Cost = 0.0f;
    };
    auto const pairWith = [&plan, &candidates, &offers, &request, &auctionAt, &inFront, &opensTrip, stock](
                              std::size_t c, std::size_t index, float minutes)
    {
        StockPair pair;
        std::vector<TripStop> stops = plan.Stops;
        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(index), candidates[c]);
        std::size_t const at = auctionAt(stops);
        if (at == stops.size())
            return pair;

        bool const opens = opensTrip(plan.Stops, candidates[c].Place);
        pair.Cost = DetourCost(request.Rates, minutes, opens);
        for (std::size_t s = 0; s <= at; ++s)
            if (StopTakes(stops[s], offers[stock]))
            {
                pair.Found = true;
                return pair;
            }
        if (!inFront(stops, at, 0, candidates.size(), pair.Insert))
            return pair;

        pair.Found = true;
        pair.Banker = true;
        pair.Cost += DetourCost(request.Rates, pair.Insert.Minutes,
                                !opens && opensTrip(stops, candidates[pair.Insert.Candidate].Place));
        return pair;
    };
    // The pair on stops the trip makes anyway: the withdrawal goes first at the first stop with a banker up to the
    // auction's
    auto const stockJoin = [&plan, &offers, &done, &auctionAt, stock]()
    {
        if (stock == offers.size() || done[stock])
            return;

        std::size_t const at = auctionAt(plan.Stops);
        if (at == plan.Stops.size())
            return;

        for (std::size_t s = 0; s <= at; ++s)
            if (StopTakes(plan.Stops[s], offers[stock]))
            {
                plan.Stops[s].Errands.insert(plan.Stops[s].Errands.begin(), offers[stock]);
                done[stock] = true;
                return;
            }
    };

    join();
    rideAlong();
    stockJoin();
    supplyAlong();
    for (;;)
    {
        bool found = false;
        float bestGain = 0.0f;
        std::size_t bestCandidate = 0;
        std::size_t bestIndex = 0;
        float bestMinutes = 0.0f;
        StockPair bestPair;
        bool const rankPending = rank < offers.size() && !done[rank];
        auto const consider =
            [&](std::size_t c, std::size_t index, float minutes, float worth, float cost, StockPair const& pair)
        {
            if (!(worth > cost))
                return;
            if (found && !(worth - cost > bestGain))
                return;

            found = true;
            bestGain = worth - cost;
            bestCandidate = c;
            bestIndex = index;
            bestMinutes = minutes;
            bestPair = pair;
        };
        bool const stockPending = stock < offers.size() && !done[stock];
        std::size_t const auctionStop = auctionAt(plan.Stops);
        for (std::size_t c = 0; c < candidates.size(); ++c)
        {
            float worth = 0.0f;
            bool takes = false;
            for (std::size_t i = 0; i < offers.size(); ++i)
                if (!done[i] && i != stock && StopTakes(candidates[c], offers[i]))
                {
                    if (i == rank && mount < offers.size() && !done[mount])
                        worth += offers[mount].WorthCopper;
                    if (!(i == mount && rankPending))
                        worth += offers[i].WorthCopper;
                    takes = true;
                }

            std::size_t index = 0;
            float const minutes =
                WalkMinutes(InsertYards(request.Start, plan.Stops, candidates[c].Place, index), request.YardsPerSecond);
            bool const inReach = minutes <= ERRAND_MAX_WALK_MINUTES;
            float const priced = CostMinutes(request, plan.Stops, candidates[c].Place, index, minutes);
            if (takes && inReach)
                consider(c, index, minutes, worth,
                         DetourCost(request.Rates, priced, opensTrip(plan.Stops, candidates[c].Place)), StockPair());
            if (!stockPending)
                continue;

            float const withStock = worth + offers[stock].WorthCopper;
            // The stop takes the pending auction: the banker before it comes too (a second stop when of its own)
            if (inReach && auction < offers.size() && !done[auction] && StopTakes(candidates[c], offers[auction]))
            {
                StockPair const pair = pairWith(c, index, priced);
                if (pair.Found && (!pair.Banker || pair.Insert.Minutes <= ERRAND_MAX_WALK_MINUTES))
                    consider(c, index, minutes, withStock, pair.Cost, pair);
            }
            // A banker in front of the trip's auction stop
            StockInsert front;
            if (auctionStop < plan.Stops.size() && inFront(plan.Stops, auctionStop, c, c + 1, front) &&
                front.Minutes <= ERRAND_MAX_WALK_MINUTES)
                consider(c, front.Index, front.Minutes, withStock,
                         DetourCost(request.Rates, front.Minutes, opensTrip(plan.Stops, candidates[c].Place)),
                         StockPair());
        }
        if (!found)
            break;

        TripStop stop = candidates[bestCandidate];
        stop.DetourMinutes = bestMinutes;
        stop.CostMinutes = CostMinutes(request, plan.Stops, stop.Place, bestIndex, bestMinutes);
        stop.OpensTrip = opensTrip(plan.Stops, stop.Place);
        opened = opened || stop.OpensTrip;
        plan.Stops.insert(plan.Stops.begin() + static_cast<std::ptrdiff_t>(bestIndex), std::move(stop));
        if (bestPair.Banker)
        {
            TripStop banker = candidates[bestPair.Insert.Candidate];
            banker.DetourMinutes = bestPair.Insert.Minutes;
            banker.CostMinutes = bestPair.Insert.Minutes;
            banker.OpensTrip = opensTrip(plan.Stops, banker.Place);
            opened = opened || banker.OpensTrip;
            plan.Stops.insert(plan.Stops.begin() + static_cast<std::ptrdiff_t>(bestPair.Insert.Index),
                              std::move(banker));
        }
        join();
        rideAlong();
        stockJoin();
        supplyAlong();
    }

    // EC15a: without its craft a supply errand worth nothing of its own comes off the trip and makes no row (an auction
    // that banked stock offers too stays the stock's)
    bool const crafting = craft < offers.size() && done[craft];
    auto const idleSupply = [&offers, crafting, stock](std::size_t i)
    {
        return !crafting && offers[i].Supply && !(offers[i].WorthCopper > 0.0f) &&
               !(offers[i].Kind == ErrandKind::Auction && stock < offers.size());
    };
    for (std::size_t i = 0; i < offers.size(); ++i)
    {
        if (!done[i] || !idleSupply(i))
            continue;

        done[i] = false;
        for (TripStop& stop : plan.Stops)
            std::erase_if(stop.Errands, [&offers, i](ErrandOffer const& errand)
                          { return errand.Supply && errand.Kind == offers[i].Kind && errand.Id == offers[i].Id; });
    }
    // What is left: no place takes it, every place is beyond the walk limit, or no detour pays. Banked stock left
    // without its withdrawal leaves the trip whole: an auction errand that holds nothing else (no worth, no craft's
    // purchase) comes off its stop, and the auction's refusal carries the stock's gain and the pair's cost (the
    // withdrawal makes no row of its own)
    bool const stockLeft =
        stock < offers.size() && !done[stock] &&
        (auction == offers.size() || !done[auction] || !(offers[auction].WorthCopper > 0.0f || offers[auction].Supply));
    if (stockLeft)
    {
        done[stock] = true;
        if (auction < offers.size() && done[auction])
        {
            for (TripStop& stop : plan.Stops)
                stop.Errands.erase(
                    std::remove_if(stop.Errands.begin(), stop.Errands.end(),
                                   [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::Auction; }),
                    stop.Errands.end());
            done[auction] = false;
        }
    }
    // EC15a: a town run whose craft stays off the trip falls back to the casts the bags allow: they join the first stop
    // of the trip (the route's, or one with errands left) that takes them, as the queued craft does without a run, and
    // the run's craft then makes no refusal
    bool heldJoined = false;
    for (std::size_t i = 0; !crafting && !heldJoined && i < offers.size(); ++i)
    {
        if (!offers[i].Held)
            continue;

        for (TripStop& stop : plan.Stops)
            if ((stop.OnRoute || !stop.Errands.empty()) && StopTakes(stop, offers[i]))
            {
                stop.Errands.push_back(offers[i]);
                heldJoined = true;
                break;
            }
    }
    for (std::size_t i = 0; i < offers.size(); ++i)
    {
        // A hand-in makes no refusal: it gets a stop below or stays the route's
        if (done[i] || offers[i].Kind == ErrandKind::TurnIn || idleSupply(i) || (heldJoined && i == craft))
            continue;

        Refusal refusal;
        refusal.Offer = offers[i];
        refusal.Reason = "no_stop";
        bool const paired = stockLeft && i == auction;
        if (paired)
            refusal.Offer.WorthCopper += offers[stock].WorthCopper;
        bool reachable = false;
        for (std::size_t c = 0; c < candidates.size(); ++c)
        {
            if (!StopTakes(candidates[c], offers[i]))
                continue;

            std::size_t index = 0;
            float minutes =
                WalkMinutes(InsertYards(request.Start, plan.Stops, candidates[c].Place, index), request.YardsPerSecond);
            float const priced = CostMinutes(request, plan.Stops, candidates[c].Place, index, minutes);
            float const back = priced - minutes;
            float cost = DetourCost(request.Rates, priced, opensTrip(plan.Stops, candidates[c].Place));
            // Banked stock alone: the pair's banker must be in reach too, and its detour adds to the cost
            StockPair const pair =
                paired && minutes <= ERRAND_MAX_WALK_MINUTES ? pairWith(c, index, priced) : StockPair();
            if (paired && minutes <= ERRAND_MAX_WALK_MINUTES && !pair.Found)
                continue;
            if (!(minutes <= ERRAND_MAX_WALK_MINUTES) ||
                (pair.Banker && !(pair.Insert.Minutes <= ERRAND_MAX_WALK_MINUTES)))
            {
                if (!reachable)
                    refusal.Reason = "too_far";
                continue;
            }
            if (pair.Found)
            {
                cost = pair.Cost;
                minutes += pair.Banker ? pair.Insert.Minutes : 0.0f;
            }
            if (!reachable || cost < refusal.CostCopper)
            {
                refusal.CostCopper = cost;
                refusal.WalkMinutes = minutes;
                refusal.BackMinutes = back;
            }
            reachable = true;
        }
        if (reachable)
            refusal.Reason = "detour_not_worth";
        plan.Refused.push_back(refusal);
    }
    // PN5: the trip as it will be walked. The ordered stop comes first, a stand-in where the errand start adds it
    bool standIn = false;
    if (request.OrderedEntry)
    {
        auto const named =
            std::find_if(plan.Stops.begin(), plan.Stops.end(), [&request](TripStop const& stop)
                         { return stop.Id == request.OrderedEntry || stop.Trainer == request.OrderedEntry; });
        standIn = named == plan.Stops.end();
        if (standIn)
            plan.Stops.insert(plan.Stops.begin(),
                              TripStop{request.OrderedPlace, 0, request.OrderedEntry, 0, false, 0.0f, {}});
        else
            std::rotate(plan.Stops.begin(), named, named + 1);
    }
    // A hand-in still pending whose ender lies within HAND_IN_DETOUR_MINUTES off the trip's legs is a stop, the
    // smallest detour first, with the other hand-ins at that place. It makes no trip of its own, changes no other stop
    // or refusal and counts against no cap
    auto const handInMinutes = [&plan, &offers, &request](std::size_t i, std::size_t& index)
    { return WalkMinutes(InsertYards(request.Start, plan.Stops, offers[i].Place, index), request.YardsPerSecond); };
    while (!plan.Stops.empty())
    {
        std::size_t best = offers.size();
        std::size_t bestIndex = 0;
        float bestMinutes = 0.0f;
        for (std::size_t i = 0; i < offers.size(); ++i)
        {
            if (done[i] || offers[i].Kind != ErrandKind::TurnIn)
                continue;

            std::size_t index = 0;
            float const minutes = handInMinutes(i, index);
            if (!(minutes <= HAND_IN_DETOUR_MINUTES) || (best < offers.size() && !(minutes < bestMinutes)))
                continue;

            best = i;
            bestIndex = index;
            bestMinutes = minutes;
        }
        if (best == offers.size())
            break;

        TripStop stop{offers[best].Place, offers[best].Service, offers[best].Target, 0, false, bestMinutes, {}};
        stop.CostMinutes = bestMinutes;
        for (std::size_t i = 0; i < offers.size(); ++i)
            if (!done[i] && offers[i].Kind == ErrandKind::TurnIn && StopTakes(stop, offers[i]))
            {
                stop.Errands.push_back(offers[i]);
                done[i] = true;
            }
        plan.Stops.insert(plan.Stops.begin() + static_cast<std::ptrdiff_t>(bestIndex), std::move(stop));
    }
    RankBeforeMount(plan.Stops);
    LearnBeforeCraft(plan.Stops);
    SellBeforeCraft(plan.Stops);
    SupplyBeforeCraft(plan.Stops);
    for (std::size_t i = 0; !plan.Stops.empty() && i < offers.size(); ++i)
    {
        if (done[i] || offers[i].Kind != ErrandKind::TurnIn)
            continue;

        std::size_t index = 0;
        float const minutes = handInMinutes(i, index);
        if (minutes <= 2.0f * HAND_IN_DETOUR_MINUTES)
            plan.Passed.push_back({offers[i], minutes});
    }
    if (standIn)
        std::erase_if(plan.Stops, [&request](TripStop const& stop)
                      { return !stop.OnRoute && stop.Errands.empty() && stop.Id == request.OrderedEntry; });
    auto const handInsOnly = [](TripStop const& stop)
    {
        return !stop.Errands.empty() &&
               std::all_of(stop.Errands.begin(), stop.Errands.end(),
                           [](ErrandOffer const& errand) { return errand.Kind == ErrandKind::TurnIn; });
    };
    if (request.OrderedEntry)
        while (plan.BeforeOrdered < plan.Stops.size() && handInsOnly(plan.Stops[plan.BeforeOrdered]))
            ++plan.BeforeOrdered;
    return plan;
}

// NR13: the vendor stops of a trip keep the errand walk limit by their route, not only the straight line: why a route
// refuses a vendor (the words of its errand vendor_drop row)
constexpr char const* VENDOR_NO_ROUTE = "no_route";
constexpr char const* VENDOR_ROUTE_TOO_FAR = "route_too_far";
// The route searches one errand start runs at most (a map thread); past them a vendor stands by its straight distance
constexpr std::size_t VENDOR_ROUTE_SEARCHES = 8;

struct DroppedVendor
{
    uint32_t Entry = 0;
    ErrandPlace Place;
    float RouteSeconds = 0.0f;  // 0 for no route
    char const* Reason = "";
};

// A stop the bot opens to use its vendor: not one for its mailbox, banker or auctioneer alone
inline bool UsesVendor(TripStop const& stop)
{
    return !stop.OnRoute && (stop.Services & SERVICE_VENDOR) &&
           std::any_of(stop.Errands.begin(), stop.Errands.end(),
                       [](ErrandOffer const& errand)
                       {
                           return errand.Kind != ErrandKind::Mail && errand.Kind != ErrandKind::BankWithdraw &&
                                  errand.Kind != ErrandKind::BankDeposit && errand.Kind != ErrandKind::Auction &&
                                  errand.Kind != ErrandKind::GuildBank;
                       });
}

// PlanTrip, then the vendor stops it chose asked for their route's seconds from the start (`routeSeconds(place)`,
// negative when there is none), in the trip's order. A vendor with no route or over the limit leaves the known stops,
// with the vendors within STOP_JOIN_YARDS of it (the same walk), and the trip is planned again; an errand placed at
// that vendor is left out with the same word
template <typename RouteSeconds>
inline TripPlan PlanTripByRoute(TripRequest const& request, std::vector<ServiceStop> stops,
                                std::vector<ErrandOffer> offers, RouteSeconds const& routeSeconds,
                                std::vector<DroppedVendor>& dropped)
{
    std::vector<ErrandPlace> fits;
    std::vector<Refusal> leftOut;
    std::size_t searches = 0;
    for (;;)
    {
        TripPlan plan = PlanTrip(request, stops, offers);
        bool replan = false;
        for (TripStop const& stop : plan.Stops)
        {
            auto const here = [&stop](ErrandPlace const& place) { return Yards(place, stop.Place) <= STOP_JOIN_YARDS; };
            if (searches >= VENDOR_ROUTE_SEARCHES || !UsesVendor(stop) || std::any_of(fits.begin(), fits.end(), here))
                continue;

            ++searches;
            float const seconds = routeSeconds(stop.Place);
            if (seconds >= 0.0f && seconds <= ERRAND_MAX_WALK_MINUTES * 60.0f)
            {
                fits.push_back(stop.Place);
                continue;
            }

            char const* const reason = seconds < 0.0f ? VENDOR_NO_ROUTE : VENDOR_ROUTE_TOO_FAR;
            dropped.push_back({stop.Id, stop.Place, std::max(seconds, 0.0f), reason});
            stops.erase(std::remove_if(stops.begin(), stops.end(), [&here](ServiceStop const& service)
                                       { return (service.Services & SERVICE_VENDOR) && here(service.Place); }),
                        stops.end());
            for (auto offer = offers.begin(); offer != offers.end();)
            {
                if (offer->Placed && (offer->Service & SERVICE_VENDOR) && here(offer->Place))
                {
                    leftOut.push_back({*offer, reason, 0.0f, 0.0f});
                    offer = offers.erase(offer);
                }
                else
                    ++offer;
            }
            replan = true;
            break;
        }
        if (replan)
            continue;

        plan.Refused.insert(plan.Refused.end(), leftOut.begin(), leftOut.end());
        return plan;
    }
}

// How an errand trip's end is recorded (the status core's errand clean-up, CS14)
enum class ErrandEndRow : uint8_t
{
    Run,    // errand_run: a stop was visited; the minutes of a trip that opened one count for t (ErrandEnd)
    Abort,  // errand_abort: no stop was visited
    Cut,    // errand_cut: no stop was visited when something outside the trip ended it (StatusEnd::Cut)
    Sick    // errand_sick: resurrection sickness ended the trip; its minutes do not count
};

// An ordered bag is bought only when the money left after its price still covers the visit's upkeep reserve (NR21)
inline bool BagBuyAllowed(uint64_t money, uint64_t price, uint64_t reserve) { return money >= price + reserve; }

// A trip of its own: one of its stops paid the usual trip's minutes (TripStop::OpensTrip, NQ8)
inline bool TripOpened(TripPlan const& plan)
{
    return std::any_of(plan.Stops.begin(), plan.Stops.end(), [](TripStop const& stop) { return stop.OpensTrip; });
}

// Only a healthy trip with a visited stop that opened a trip (TripOpened) adds its
// minutes to t, the usual trip's minutes. A trip of stops at hand opened none: its seconds as t would pull t down to a
// visit (the floor CurrentRates reads it at), and the bot would price a trip of its own as one stop (NQ8 review)
inline ErrandEndRow ErrandEnd(SlotMeasure& measure, float minutes, bool visited, bool opened, bool sick, bool cut)
{
    if (sick)
        return ErrandEndRow::Sick;
    if (!visited)
        return cut ? ErrandEndRow::Cut : ErrandEndRow::Abort;
    if (opened)
        AddTripMinutes(measure, minutes);
    return ErrandEndRow::Run;
}

constexpr char const* ErrandEndWord(ErrandEndRow row)
{
    switch (row)
    {
        case ErrandEndRow::Run:
            return "errand_run";
        case ErrandEndRow::Abort:
            return "errand_abort";
        case ErrandEndRow::Cut:
            return "errand_cut";
        case ErrandEndRow::Sick:
            return "errand_sick";
    }
    return "";
}

// NQ25: the trainer the planner ordered is the trip's first stop behind the `lead` hand-in stops (PN5), wherever it
// stands: no walk limit, no route limit, no worth test (the planner priced its journey, NQ.4 NQ.20). A stop of the trip
// that already has the trainer's entry is moved to the front; else `ordered` is put there. No entry (an unordered
// trip), or none to add (`ordered` null: its spawn refused, NQ20) leaves the stops as they are. One class trainer a
// trip (NQL4a): the ordered one trains, so every other stop gives up its class trainer, and a stop that `bare` then
// finds without a part is left out (goal-train60-A: Stormwind's 914 trained, then the trip's own stop at 5480 beside it
// skipped train_short). A riding trainer, a weapon master and a profession trainer keep their stops. True when the
// trainer is the first stop afterwards. Stop needs `trainerEntry`, `trainerRiding`, `trainerWeapon` and
// `trainerProfession`
template <typename Stop, typename Bare>
bool PutOrderedTrainerFirst(std::vector<Stop>& stops, std::uint32_t entry, Stop const* ordered, Bare const& bare,
                            std::size_t lead = 0)
{
    if (!entry)
        return false;
    std::size_t at = std::min(lead, stops.size());
    auto const named =
        std::find_if(stops.begin(), stops.end(), [entry](Stop const& stop) { return stop.trainerEntry == entry; });
    if (named != stops.end())
    {
        at = std::min(at, static_cast<std::size_t>(named - stops.begin()));
        std::rotate(stops.begin() + static_cast<std::ptrdiff_t>(at), named, named + 1);
    }
    else if (ordered)
        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(at), *ordered);
    else
        return false;
    auto kept = stops.begin() + static_cast<std::ptrdiff_t>(at) + 1;
    for (auto stop = kept; stop != stops.end(); ++stop)
    {
        bool const classTrainer =
            stop->trainerEntry && !stop->trainerRiding && !stop->trainerWeapon && !stop->trainerProfession;
        if (classTrainer)
            stop->trainerEntry = 0;
        if (classTrainer && bare(*stop))
            continue;
        if (kept != stop)
            *kept = std::move(*stop);
        ++kept;
    }
    stops.erase(kept, stops.end());
    return true;
}
}  // namespace WorldTravel

#endif
