/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UPKEEPNEEDRULES_H
#define _PLAYERBOT_UPKEEPNEEDRULES_H

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ContentLocks.h"
#include "ItemWorthRules.h"
#include "PlannerPool.h"
#include "ProfessionRules.h"
#include "RecipeTerms.h"
#include "TraitRules.h"
#include "UpkeepIndex.h"
#include "UpkeepRules.h"

// The needs of a persistent bot (upkeep plan WU3, §3.3): one list of what it must or wants to pay for - repair,
// consumables, trainer spells and riding - read by errands, the gold reserve and the planner. A pure function of the
// planner snapshot, the upkeep index and a few rates; std only for tests/upkeep-needs-selftest.cpp. Computed at
// snapshot time or on a timer, never per tick. The rules only list needs: going without never stops a bot.
namespace UpkeepNeeds
{
using Planner::Snapshot;
using Planner::TameableSpawn;
using Planner::TrainerList;
using Planner::TrainerSpell;
using Planner::UpkeepIndex;
using Planner::UpkeepStock;
using Planner::VendorOffer;
using WorldTravel::NeedLevel;

// The tuning table [E]: defaults until measured numbers exist; TuningLines prints it
constexpr std::uint8_t REPAIR_WANTED_PERCENT = 50;  // repair is wanted below this durability of the most worn piece
constexpr std::uint8_t REPAIR_DUE_PERCENT = 30;     // repair is pressing below this, blocking with a broken item
constexpr float STOCK_TARGET_HOURS = 3.0f;          // a stock target is what the bot uses in this many hours
constexpr std::uint32_t STOCK_MAX_STACKS = 2;       // a stock is never more than this many stacks (NE.6; the backpack
                                                    // alone holds 16 slots)
constexpr float STOCK_LOW_SHARE = 0.25f;            // a stock below this share of its target is due
constexpr float THRIFT_STOCK_SCALE = 0.5f;          // target x (1 + this x thrift): frugal 1.5x, spendthrift 0.5x
constexpr float THRIFT_RESERVE_SCALE = 0.5f;        // reserve x (1 + this x thrift)
constexpr std::uint32_t TRAIN_PRESSING = 4;         // training presses with this many abilities waiting ...
constexpr std::uint32_t TRAIN_PRESSING_LEVELS = 2;  // ... or with one waiting this many levels (NQ.20)
constexpr std::uint32_t RIDING_REACH_LEVELS = 2;    // a riding rank joins the reserve this many levels before its level

// A consumable stock's level (food, water, ammunition, reagents; NQ29): wanted below STOCK_LOW_SHARE of its target,
// pressing when out; a hunter out of ammunition is blocking (it cannot fight as its class does). No target: none
constexpr NeedLevel StockLevel(std::uint32_t held, std::uint32_t target, bool hunterAmmo)
{
    if (!target)
        return NeedLevel::None;
    if (!held)
        return hunterAmmo ? NeedLevel::Blocking : NeedLevel::Pressing;
    return static_cast<float>(held) < static_cast<float>(target) * STOCK_LOW_SHARE ? NeedLevel::Wanted
                                                                                   : NeedLevel::None;
}
// No profession below this level (the user, 2026-11-30, QS32): no learn, rank, recipe or tool need, so no trainer
// errand and no learn in passing; the bot quests first
constexpr std::uint32_t PROFESSION_MIN_LEVEL = 6;
constexpr float DEFAULT_WALK_MINUTES_PER_HOUR = 30.0f;  // the walk share until WU14 measures it
constexpr float MAX_LEVEL_HORIZON_HOURS = 100.0f;       // a rank pays off over this many hours at the level cap
// Play hours per level by level band (WorldTravel::LevelBand): a riding rank is never replaced (later ranks build on
// it), so it pays off over the rest of the levelling plus MAX_LEVEL_HORIZON_HOURS
constexpr std::array<float, WorldTravel::LEVEL_BAND_COUNT> HOURS_PER_LEVEL = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
constexpr float COLLECTOR_WANT_SHARE = 0.5f;    // a collector adds this share of its free gold to a rank's worth
constexpr float SPENDTHRIFT_WANT_SHARE = 0.5f;  // a spendthrift adds this share x -thrift
// Use per hour by class and level band, until a bot has measured its own
constexpr float FOOD_PER_HOUR = 4.0f;   // a meal after about every third fight; mages conjure theirs
constexpr float WATER_PER_HOUR = 4.0f;  // the mana classes but mages
constexpr std::array<float, WorldTravel::LEVEL_BAND_COUNT> AMMO_PER_HOUR = {200.0f, 400.0f, 600.0f, 600.0f,
                                                                            600.0f};  // hunters
constexpr float NON_HUNTER_AMMO_PER_HOUR = 20.0f;  // warriors and rogues with a bow, crossbow or gun (WU28)
constexpr float REAGENT_PER_HOUR = 1.0f;           // casts of a bought reagent's dearest spell (ReagentTarget)
constexpr float POISON_PER_HOUR = 2.0f;            // rogues: an application per weapon lasts an hour
constexpr float PET_FOOD_PER_HOUR = 2.0f;          // hunters whose pet's diet is known

// The game's riding speeds, times running speed
constexpr float RUN_SPEED = 1.0f;
constexpr std::uint8_t LEVEL_CAP = 80;
constexpr std::uint16_t SKILL_RIDING = 762;
constexpr std::uint32_t COPPER_PER_GOLD = 10000;
constexpr std::uint32_t COPPER_PER_SILVER = 100;

constexpr std::uint8_t CLASS_WARRIOR = 1;
constexpr std::uint8_t CLASS_PALADIN = 2;
constexpr std::uint8_t CLASS_HUNTER = 3;
constexpr std::uint8_t CLASS_ROGUE = 4;
constexpr std::uint8_t CLASS_PRIEST = 5;
constexpr std::uint8_t CLASS_SHAMAN = 7;
constexpr std::uint8_t CLASS_MAGE = 8;
constexpr std::uint8_t CLASS_WARLOCK = 9;
constexpr std::uint8_t CLASS_DRUID = 11;

enum class RideKind : std::uint8_t
{
    Ground,
    Air,
    ColdWeather  // flying in Northrend
};

struct RidingRank
{
    std::uint32_t spellId;
    std::uint16_t skill;  // the riding skill it gives; mounts need it
    RideKind kind;
    float speed;  // times running speed
    char const* name;
};

constexpr std::array<RidingRank, 5> RIDING_RANKS = {{
    {33388, 75, RideKind::Ground, 1.6f, "apprentice riding"},
    {33391, 150, RideKind::Ground, 2.0f, "journeyman riding"},
    {34090, 225, RideKind::Air, 2.5f, "expert riding"},
    {34091, 300, RideKind::Air, 3.8f, "artisan riding"},
    {54197, 0, RideKind::ColdWeather, 0.0f, "cold weather flying"},
}};

// The fixed order in which short gold is spent (§3.3; PN.34: the class training and the weapon skills a bot knows it
// must pay come before the vendor buys)
enum class NeedOrder : std::uint8_t
{
    Repair,
    Training,  // class training, then the weapon skills (WU15a)
    Ammo,
    FoodWater,
    ReagentPoison,
    Riding,
    Pet,  // a hunter's pet (WU21b) and its stable (WU21c)
    Use,  // item use WI9b: the potions, elixirs, scrolls and bandages demand wants, from the gold above the reserve
    Profession,  // professions WR4a: learn, rank and tools
    Market,      // auction house WA4a: the buy list's lines, from the gold above the reserve the use items leave
    PvpGear      // loadouts WLO6a: the PvP item to buy next, last, from the gold above the reserve (honor, arena points
                 // and marks are the bot's own and not funded here)
};

// What a profession need asks for
enum class ProfessionStep : std::uint8_t
{
    Learn,
    Rank,
    Tool,
    Recipe  // a recipe the skill path asks for (WR11), last
};

// A recipe or rank the bot's skill path buys (WR11, SkillPath::Path::needs with the chosen stretch's skill)
struct PathPurchase
{
    std::uint32_t spell{0};
    std::uint16_t skill{0};
    std::uint32_t copper{0};
    bool rank{false};
    std::uint32_t item{0};  // a recipe a vendor sells (WR14b): its recipe item; 0: a trainer's
};

// One thing the bot must or wants to pay for
struct Need
{
    NeedOrder order{NeedOrder::Repair};
    UpkeepKind kind{UpkeepKind::Repair};
    UpkeepStock stock{UpkeepStock::Count};  // consumables: which stock
    std::uint64_t copper{0};                // the price, the game's
    std::uint64_t funded{0};                // what the bot's gold pays now, spent in the fixed order
    bool due{false};                        // worth its own trip; else it joins a trip that passes
    std::uint32_t units{0};                 // items to buy, spells to learn
    bool refused{false};                    // consumables: a vendor refused the kind with the bags full (ED12)
    std::uint32_t item{0};                  // the item or the rank's spell
    std::uint32_t vendor{0};                // a vendor entry that sells it (0 = any repairer)
    std::uint32_t trainer{0};               // a trainer key that teaches it
    std::uint32_t levelsBehind{0};          // training: levels since the oldest waiting spell
    std::uint64_t cheapest{0};              // training: the cheapest waiting spell with no waiting prerequisite
    std::uint32_t lastSpell{0};             // training: the waiting spell of the highest level (its trainers teach)
    std::uint32_t target{0};                // consumables: the stock target
    std::uint32_t lotSize{1};               // consumables: the best offer's lot (buyCount) ...
    std::uint32_t lotPrice{0};              // ... and its price
    std::uint32_t keptGrade{0};             // ammo: the grade the bot keeps (KeptGrade)
    std::uint32_t beast{0};                 // pet: the creature entry to tame, 0 = no spawn on the bot's map
    std::uint8_t beastFamily{0};
    std::uint8_t beastLevel{0};  // its template's highest level
    Planner::Place beastAt;      // the spawn
    bool swap{false};            // pet: the old pet goes into the stable first (WU21c); copper the slot to buy
    char const* without{""};     // what going without costs the bot
    // use items: demand's slot (ItemUse::DemandSlot); use items, tools and demand's food, water and poison (NamedNeed):
    // the items it would buy, the strongest first (`item` the first sold); demand's: each item's units (UnitsOf)
    std::uint8_t useSlot{0};
    std::vector<std::uint32_t> useItems;
    std::vector<std::uint32_t> useUnits;
    // professions: the skill line, and whether the spell is a first learn, a rank or (item) a tool
    std::uint16_t skill{0};
    ProfessionStep step{ProfessionStep::Learn};
    // PvP gear: the currencies the item costs besides the gold (`copper`), the equipment slot it goes to, the score it
    // gains over the set's item
    std::uint32_t honor{0};
    std::uint32_t arenaPoints{0};
    std::uint32_t marks{0};
    std::uint8_t gearSlot{0};
    float gain{0.0f};
};

// What a riding rank is worth to the bot now
struct RankValue
{
    RidingRank rank{};
    std::size_t position{TrainerList::NOT_FOUND};  // in the riding list
    std::uint64_t training{0};
    std::uint64_t mount{0};  // the cheapest mount of its skill payable in gold; 0 for cold weather flying
    std::uint32_t mountItem{0};
    std::uint32_t mountVendor{0};
    std::uint32_t currencyMounts{0};  // mounts of its skill that also cost currency: never the bot's price
    std::uint8_t reqLevel{0};
    bool known{false};         // the rank is known, its mount is missing: the price is the mount alone
    bool eligible{false};      // the level and the riding skill allow it now
    float savedMinutes{0.0f};  // per hour of play
    float worth{0.0f};         // savedMinutes x e x horizon, copper
    float want{0.0f};          // collector and spendthrift, copper; decides a purchase, never the reserve
    std::uint64_t savings{0};  // the copper the bot has for it: beyond the scaled reserve for nearer needs
    bool reserved{false};      // the rank within reach whose worth alone pays for it: in the reserve
    bool wanted{false};        // the price is at most worth and want
    bool affordable{false};    // the free gold pays it and leaves the scaled reserve with it
    bool bought{false};

    std::uint64_t Price() const { return training + mount; }
};

// What demand would buy for one of its slots (item use WI9b, ItemUse::DemandLine): units up to its wanted stock,
// the usable items vendors sell the bot, the strongest first. Filled for persistent bots not granted consumables
struct UseWant
{
    std::vector<std::uint32_t> items;
    std::uint32_t units{0};
    std::uint32_t target{0};
    std::uint8_t slot{0};
};

// A buy list line the market prices under its ceiling (auction house WA4a, AuctionBuyList.h TypicalCopper)
struct MarketWant
{
    std::uint32_t item{0};
    std::uint32_t units{0};
    std::uint64_t copper{0};  // at the typical unit price
};

// The PvP item a bot buys next (loadouts WLO6a, LoadoutRules::PickBuys): what it costs and where it goes. The bot holds
// the honor, arena points and marks (the pick checked); the gold is funded last
struct PvpWant
{
    std::uint32_t item{0};
    std::uint64_t copper{0};  // the gold the vendor charges
    std::uint32_t honor{0};
    std::uint32_t arenaPoints{0};
    std::uint32_t marks{0};
    std::uint32_t vendor{0};  // 0 unknown (WLO6b)
    std::uint8_t slot{0};
    float gain{0.0f};
};

// Demand's food, water or poison (WU37a, WU.27, ItemUse::StockWantOf): the items a persistent bot buys of the kind,
// the strongest first, each with the units it may buy (a rogue's poison: its hand's share of the one stock), and the
// usable units demand counts held. The need keeps the urgency, the reserve and the funding. Not answered: the kind's
// best offer by level (AddStockNeed)
struct StockWant
{
    bool answered{false};
    std::uint32_t target{0};  // demand's wanted stock: upkeep's formula
    std::uint32_t held{0};
    std::uint32_t units{0};  // to buy, never past the target
    std::vector<std::uint32_t> items;
    std::vector<std::uint32_t> itemUnits;  // per item
    std::uint8_t slot{0};                  // demand's slot (poison: the main hand's)
};

// The rates the rules read beside the snapshot; the caller passes WorldTravel's earning rate
struct NeedRates
{
    float earnCopperPerMinute{0.0f};  // e (WorldTravel::SlotRates)
    float ridingHorizonHours{0.0f};   // 0 = RidingHorizonHours(level)
    // The travel shares (FillTravel, the slot measure's TravelShare): the default walk share until measured
    float walkMinutesPerHour{DEFAULT_WALK_MINUTES_PER_HOUR};
    float flightMinutesPerHour{0.0f};  // legs where a flying mount flies (fly legs, walk legs in open flying areas)
    float northrendFlightMinutesPerHour{0.0f};
    std::array<float, Planner::UPKEEP_STOCK_COUNT> usePerHour{};      // a bot's measured use; 0 = the default
    std::uint32_t trainingReserveLevels{2};                           // UpkeepConfig::TrainingReserveLevels
    std::uint32_t gathererLevel{5};                                   // ProfessionConfig::GathererLevel
    std::vector<UseWant> useWants;                                    // demand's buys (AddUseNeeds)
    std::array<StockWant, Planner::UPKEEP_STOCK_COUNT> stockWants{};  // demand's food, water, poison (by kind)
    // The bot's skill path (WR11): known once a plan brought one. Its recipes become needs, last; a crafter's next
    // rank is a need only when the path's stretch passes the cap. Unknown: a crafter's rank as a gatherer's
    bool pathKnown{false};
    std::vector<PathPurchase> pathPurchases;
    std::uint16_t secondWaits{0};  // the path's second choice holds this craft's learn back; 0: none
    std::uint32_t pathFood{0};     // units of food the path's queue cooks from what the bot holds (WR15): food stock
    std::vector<MarketWant> marketWants;  // the buy list's priced lines, in owner order (AddMarketNeeds)
    std::vector<PvpWant> pvpWants;        // the PvP items to buy, largest gain first (AddPvpGearNeeds)
};

struct NeedList
{
    std::vector<Need> needs;  // in the fixed order
    std::uint64_t money{0};
    std::uint64_t reserve{0};    // gold kept back for the needs due within the horizon, thrift-scaled
    std::uint64_t shortfall{0};  // reserve minus gold, never below 0: what the planner reads
    std::uint64_t reserveRepair{0};
    std::uint64_t reserveStock{0};
    std::uint64_t reserveTraining{0};    // this level's spells and the next trainingReserveLevels levels'
    std::uint64_t reserveRiding{0};      // the next rank, when within reach and worth it
    std::uint64_t reserveProfession{0};  // the professions' learns, ranks and tools
    float reserveScale{1.0f};
    float horizonHours{0.0f};
    std::vector<RankValue> ranks;  // the riding ranks the bot does not know yet
    // Gold guildmates gave for the first rank and its mount goes to them before any other need, until the bot has both.
    // Part of `money`: what of the gift they still cost, and what no other need may take (the whole price once bought)
    std::uint64_t gifted{0};
    std::uint64_t heldForRiding{0};
};

inline float TraitUnit(Snapshot const& snapshot, TraitRules::Trait trait)
{
    return snapshot.traits ? TraitRules::Unit(*snapshot.traits, trait) : 0.0f;
}

inline bool HasInterest(Snapshot const& snapshot, TraitRules::Interest interest)
{
    if (!snapshot.traits)
        return false;
    for (std::uint8_t const packed : snapshot.traits->Interests)
        if (packed == static_cast<std::uint8_t>(interest) + 1)
            return true;
    return false;
}

constexpr std::uint32_t RaceBit(std::uint8_t race) { return race ? 1u << (race - 1) : 0; }

inline std::uint32_t SkillValue(Snapshot const& snapshot, std::uint32_t skill)
{
    for (Planner::Skill const& entry : snapshot.skills)
        if (entry.id == skill)
            return entry.value;
    return 0;
}

// Riding, the professions and lockpicking: every snapshot carries them, so one it lacks is at 0
inline bool SnapshotCarries(std::uint32_t skill)
{
    return std::find(Planner::SNAPSHOT_SKILLS.begin(), Planner::SNAPSHOT_SKILLS.end(), skill) !=
           Planner::SNAPSHOT_SKILLS.end();
}

inline bool UsesWater(std::uint8_t cls)
{
    return cls == CLASS_PALADIN || cls == CLASS_HUNTER || cls == CLASS_PRIEST || cls == CLASS_SHAMAN ||
           cls == CLASS_WARLOCK || cls == CLASS_DRUID;
}

// The reagents have no rate as a kind: each has its own target (ReagentTarget)
inline float DefaultUsePerHour(std::uint8_t cls, std::uint8_t level, UpkeepStock kind)
{
    switch (kind)
    {
        case UpkeepStock::Food:
            return cls == CLASS_MAGE ? 0.0f : FOOD_PER_HOUR;
        case UpkeepStock::Water:
            return UsesWater(cls) ? WATER_PER_HOUR : 0.0f;
        case UpkeepStock::Ammo:
            if (cls == CLASS_HUNTER)
                return AMMO_PER_HOUR[WorldTravel::LevelBand(level)];
            return cls == CLASS_WARRIOR || cls == CLASS_ROGUE ? NON_HUNTER_AMMO_PER_HOUR : 0.0f;
        case UpkeepStock::Poison:
            return cls == CLASS_ROGUE ? POISON_PER_HOUR : 0.0f;
        case UpkeepStock::PetFood:
            return cls == CLASS_HUNTER ? PET_FOOD_PER_HOUR : 0.0f;
        default:
            return 0.0f;
    }
}

// The hours a riding rank bought at this level pays off over: the rest of the levelling and the level cap's horizon
inline float RidingHorizonHours(std::uint8_t level)
{
    float hours = MAX_LEVEL_HORIZON_HOURS;
    for (std::uint32_t at = std::max<std::uint32_t>(level, 1); at < LEVEL_CAP; ++at)
        hours += HOURS_PER_LEVEL[WorldTravel::LevelBand(at)];
    return hours;
}

// The vendor offers a bot may buy for a stock kind: gold only, its level, class, race, skill; no reputation rows but a
// recipe item's whose standing the bot has (WPC41, the skill path's own rule: RecipeTerms.h);
// ammo of the ranged weapon's type (arrows for bows and crossbows, bullets for guns) and at least as good as the
// equipped ammo (the item usage sells worse ammo: ItemUsageValue::QueryItemUsageForAmmo)
inline bool OfferFits(VendorOffer const& offer, Snapshot const& snapshot, UpkeepStock kind)
{
    if (!offer.GoldOnly() || offer.requiredLevel > snapshot.level)
        return false;
    if (offer.requiredFaction &&
        (kind != UpkeepStock::Tool || !offer.recipe ||
         !Recipes::HoldsStanding(offer.requiredFaction, offer.requiredFactionRank, [&snapshot](std::uint32_t faction)
                                 { return Recipes::RankIn(snapshot.standings, faction); })))
        return false;
    if (kind == UpkeepStock::Ammo &&
        (!snapshot.ammoSubClass || offer.subClass != snapshot.ammoSubClass || offer.damage < snapshot.ammoDamage))
        return false;
    if (offer.requiredSkill && SkillValue(snapshot, offer.requiredSkill) < offer.requiredSkillRank)
        return false;
    if (offer.classMask && !(offer.classMask & UpkeepIndex::ClassBit(snapshot.cls)))
        return false;
    if (offer.raceMask && !(offer.raceMask & RaceBit(snapshot.race)))
        return false;
    return kind != UpkeepStock::PetFood || (offer.diet & snapshot.petDiet);
}

// The snapshot's bit sets align to this index
inline bool BitsAlign(UpkeepIndex const& index, Snapshot const& snapshot)
{
    return snapshot.upkeepVersion && snapshot.upkeepVersion == index.version;
}

// A reagent of a class spell the bot knows and pays for (Snapshot::knownReagents, ItemUsageValue::ClassSpellReagents).
// The generic sell keeps only those: one for a spell not learned yet, or one a glyph makes free, would be sold at the
// next visit
inline bool ReagentKnown(Snapshot const& snapshot, std::uint32_t item)
{
    return std::binary_search(snapshot.knownReagents.begin(), snapshot.knownReagents.end(), item);
}

// Whether a material on a vendor's shelf is the profession's to buy: the trip's needs buy the reagents of the class
// spells the bot knows; knownReagents is sorted
inline bool ShelfSellsMaterial(std::vector<std::uint32_t> const& knownReagents, std::uint32_t item)
{
    return !std::binary_search(knownReagents.begin(), knownReagents.end(), item);
}

// The bot's entry for a class reagent it buys (Snapshot::boughtReagents); null for any other item
inline ClassReagents::Purchase const* ReagentBought(Snapshot const& snapshot, std::uint32_t item)
{
    auto const at =
        std::lower_bound(snapshot.boughtReagents.begin(), snapshot.boughtReagents.end(), item,
                         [](ClassReagents::Purchase const& purchase, std::uint32_t id) { return purchase.item < id; });
    return at != snapshot.boughtReagents.end() && at->item == item ? &*at : nullptr;
}

// The better offer for the bot's level: the higher required level, then the cheaper per unit
inline bool BetterOffer(VendorOffer const& offer, VendorOffer const* best)
{
    if (!best || offer.requiredLevel > best->requiredLevel)
        return true;
    // Cheaper per unit: price / count below the best's, cross-multiplied
    return offer.requiredLevel == best->requiredLevel &&
           static_cast<std::uint64_t>(offer.buyPrice) * best->buyCount <
               static_cast<std::uint64_t>(best->buyPrice) * offer.buyCount;
}

// The best item for the bot's level (BetterOffer) among the fitting offers; at one vendor entry when vendorEntry is
// set. Not for reagents, whose needs name their item
inline VendorOffer const* BestOffer(UpkeepIndex const& index, Snapshot const& snapshot, UpkeepStock kind,
                                    std::uint32_t vendorEntry = 0)
{
    VendorOffer const* best = nullptr;
    for (VendorOffer const& offer : index.Offers(kind))
        if ((!vendorEntry || offer.vendorEntry == vendorEntry) && BetterOffer(offer, best) &&
            OfferFits(offer, snapshot, kind))
            best = &offer;
    return best;
}

// The grade the stock rule keeps by (WU28): ammo's damage; the other kinds have none (item use's demand names the
// food, water and poison, WU37b)
inline std::uint32_t OfferGrade(VendorOffer const& offer, UpkeepStock kind)
{
    return kind == UpkeepStock::Ammo ? offer.damage : 0;
}

inline std::uint32_t StockGrade(Planner::StockItem const& entry, UpkeepStock kind)
{
    return kind == UpkeepStock::Ammo ? entry.damage : 0;
}

// The ammo grade the bot keeps (the stock rule, WU28): only ammo of at least this damage counts as stock, is bought
// and kept; below it ammo is surplus. The equipped ammo's damage (the item usage sells worse ammo; OfferFits refuses
// worse offers, so equipped ammo better than every offer leaves no need), with none equipped the best offer's (the
// item usage equips it). Without an index every grade counts
inline std::uint32_t KeptGrade(UpkeepIndex const* index, Snapshot const& snapshot)
{
    if (snapshot.ammoDamage)
        return snapshot.ammoDamage;
    VendorOffer const* best = index ? BestOffer(*index, snapshot, UpkeepStock::Ammo) : nullptr;
    return best ? best->damage : 0;
}

// The kind's kept grade: ammo's (KeptGrade), 0 for the others
inline std::uint32_t GradeOf(UpkeepIndex const* index, Snapshot const& snapshot, UpkeepStock kind)
{
    return kind == UpkeepStock::Ammo ? KeptGrade(index, snapshot) : 0;
}

// The units of one reagent in the bags
inline std::uint32_t ReagentHeld(Snapshot const& snapshot, std::uint32_t item)
{
    auto const at = std::find_if(snapshot.stock.begin(), snapshot.stock.end(),
                                 [item](Planner::StockItem const& entry) { return entry.item == item; });
    return at != snapshot.stock.end() ? at->count : 0;
}

// A carried item counts for the kind: pet food what the pet eats, ammo only what the ranged weapon fires, nothing
// below minGrade (KeptGrade)
inline bool Counts(Snapshot const& snapshot, Planner::StockItem const& entry, UpkeepStock kind, std::uint32_t minGrade)
{
    return (entry.kinds & Planner::StockBit(kind)) && StockGrade(entry, kind) >= minGrade &&
           (kind != UpkeepStock::PetFood || (entry.diet & snapshot.petDiet)) &&
           (kind != UpkeepStock::Ammo || (snapshot.ammoSubClass && entry.subClass == snapshot.ammoSubClass));
}

inline std::uint32_t Stock(Snapshot const& snapshot, UpkeepStock kind, std::uint32_t minGrade = 0)
{
    std::uint32_t total = 0;
    for (Planner::StockItem const& entry : snapshot.stock)
        if (Counts(snapshot, entry, kind, minGrade))
            total += entry.count;
    return total;
}

// A stack of a stock kind, the one source of the cap (NE8a): food, water, poisons, pet food, reagents and use items
// stack by 20 at the vendors; the vendors' arrows and shot by 1000 (item_template.stackable, 2026-11-25)
constexpr std::uint32_t STOCK_STACK = 20;
constexpr std::uint32_t AMMO_STACK = 1000;

constexpr std::uint32_t StockStackOf(UpkeepStock kind) { return kind == UpkeepStock::Ammo ? AMMO_STACK : STOCK_STACK; }

// The most a stock of the kind holds (NE.6): STOCK_MAX_STACKS stacks
constexpr std::uint32_t StockCap(UpkeepStock kind) { return STOCK_MAX_STACKS * StockStackOf(kind); }

// The one stock formula (R2), demand's Stock and upkeep's StockTarget: what the bot uses in STOCK_TARGET_HOURS,
// scaled by thrift, never more than capUnits (NE.6: a burst the use measure turns into a large hourly rate stays
// within the bags); a rate that is not finite or not positive wants nothing
inline std::uint32_t StockUnits(float usePerHour, float thrift, std::uint32_t capUnits)
{
    float const use = std::isfinite(usePerHour) && usePerHour > 0.0f ? usePerHour : 0.0f;
    float const unit = std::isfinite(thrift) ? std::clamp(thrift, -1.0f, 1.0f) : 0.0f;
    float const units = std::ceil(use * STOCK_TARGET_HOURS * (1.0f + THRIFT_STOCK_SCALE * unit));
    return units >= static_cast<float>(capUnits) ? capUnits : static_cast<std::uint32_t>(units);
}

inline std::uint32_t StockTarget(Snapshot const& snapshot, NeedRates const& rates, UpkeepStock kind)
{
    std::size_t const slot = static_cast<std::size_t>(kind);
    float const use =
        rates.usePerHour[slot] > 0.0f ? rates.usePerHour[slot] : DefaultUsePerHour(snapshot.cls, snapshot.level, kind);
    return StockUnits(use, TraitUnit(snapshot, TraitRules::Trait::Thrift), StockCap(kind));
}

// A bought reagent's own target: REAGENT_PER_HOUR casts an hour of the units its dearest cast takes
inline std::uint32_t ReagentTarget(Snapshot const& snapshot, ClassReagents::Purchase const& purchase)
{
    return StockUnits(REAGENT_PER_HOUR * static_cast<float>(purchase.units),
                      TraitUnit(snapshot, TraitRules::Trait::Thrift), StockCap(UpkeepStock::Reagent));
}

// Food and water in a group (NQ27, NQ.8): a group rests far more often than a bot alone, so a grouped bot wants the cap
// of each kind its class uses: food for all but the mage, water for the mana classes but the mage (it conjures both)
inline bool ProvidesFor(std::uint8_t cls, UpkeepStock kind)
{
    return cls != CLASS_MAGE && (kind == UpkeepStock::Food || (kind == UpkeepStock::Water && UsesWater(cls)));
}

// The grouped amount: the cap of a kind the bot provides for, else none
inline std::uint32_t ProvisionAmount(UpkeepStock kind, std::uint8_t cls)
{
    return ProvidesFor(cls, kind) ? StockCap(kind) : 0;
}

// Below half of the grouped amount: the bot fills up at a vendor the group is at
inline bool ProvisionShort(UpkeepStock kind, std::uint8_t cls, std::uint32_t held)
{
    return static_cast<std::uint64_t>(held) * 2 < ProvisionAmount(kind, cls);
}

// Half of the grouped amount of food and of water or more (for the gathering of a dungeon party)
inline bool ProvisionedOf(std::uint8_t cls, std::uint32_t food, std::uint32_t water)
{
    return !ProvisionShort(UpkeepStock::Food, cls, food) && !ProvisionShort(UpkeepStock::Water, cls, water);
}

// A mage's hand-over (NQ28): it keeps a stack of each kind for itself, so it gives only while it holds two
constexpr std::uint32_t HANDOUT_STACKS = 2;

struct HandoutMember
{
    std::uint8_t cls{0};
    std::uint32_t held{0};  // level-usable food or water of the kind in its bags
    bool bot{false};        // a real player asks or trades
    bool reach{false};      // alive, within spell range and standing
    bool takes{false};      // can use the mage's item and has room for it
    bool healer{false};
};

// Short of the kind (NQ27's half of the grouped amount) and a hand-over would reach it
inline bool HandoutShort(UpkeepStock kind, HandoutMember const& member)
{
    return member.bot && member.reach && member.takes && ProvisionShort(kind, member.cls, member.held);
}

// Whom the mage serves next: a healer first (it drinks after most fights), else who holds the least, else the first;
// members.size() when nobody is short
inline std::size_t NextHandout(UpkeepStock kind, std::vector<HandoutMember> const& members)
{
    std::size_t next = members.size();
    for (std::size_t at = 0; at < members.size(); ++at)
    {
        HandoutMember const& member = members[at];
        if (!HandoutShort(kind, member))
            continue;
        if (next == members.size() || (member.healer && !members[next].healer) ||
            (member.healer == members[next].healer && member.held < members[next].held))
            next = at;
    }
    return next;
}

// Whether the mage conjures a kind: its own stock first (none under the food cheat), then, while a member near it is
// short, until it holds a stack to give. No free bag slot: no conjuring
inline bool ConjureWanted(std::uint32_t stacks, bool freeSlot, bool foodCheat, bool memberShort)
{
    if (!freeSlot)
        return false;
    if (!stacks && !foodCheat)
        return true;
    return memberShort && stacks < HANDOUT_STACKS;
}

struct ProvisionBot
{
    std::uint8_t cls{0};
    std::uint8_t race{0};
    std::uint8_t level{1};
    bool grouped{false};  // a group with another member
    bool inCombat{false};
    std::uint64_t money{0};
    std::uint32_t food{0};  // level-usable food and water in the bags
    std::uint32_t water{0};
    Planner::StockMask refusedStock{0};  // kinds the bags refused (BankMail::RefusedKinds): no line for them
};

struct ProvisionLine
{
    UpkeepStock kind{UpkeepStock::Food};
    VendorOffer const* offer{nullptr};  // none: the vendor sells no fitting item of the kind
    std::uint32_t lots{0};              // 0 with an offer: the money pays no lot
    std::uint32_t lotSize{1};
    std::uint32_t units{0};  // wanted: up to the grouped amount
    std::uint32_t target{0};
    std::uint64_t copper{0};
};

// A grouped bot outside combat at a vendor (NQ27, NQ.15: the vendor is where the group stands; nothing else is bought
// there): each kind it is short of, food first, at the vendor's best fitting offer (BestOffer's rule), whole lots
// within the grouped amount, paid from its own money. offers: the vendor's offers of the kind
inline std::vector<ProvisionLine> PlanProvisions(ProvisionBot const& bot, std::vector<VendorOffer> const& foodOffers,
                                                 std::vector<VendorOffer> const& waterOffers)
{
    std::vector<ProvisionLine> lines;
    if (!bot.grouped || bot.inCombat)
        return lines;
    Snapshot snapshot;
    snapshot.cls = bot.cls;
    snapshot.race = bot.race;
    snapshot.level = bot.level;
    std::uint64_t money = bot.money;
    for (UpkeepStock const kind : {UpkeepStock::Food, UpkeepStock::Water})
    {
        std::uint32_t const held = kind == UpkeepStock::Food ? bot.food : bot.water;
        if ((bot.refusedStock & Planner::StockBit(kind)) || !ProvisionShort(kind, bot.cls, held))
            continue;
        ProvisionLine line;
        line.kind = kind;
        line.target = ProvisionAmount(kind, bot.cls);
        line.units = line.target - held;
        for (VendorOffer const& offer : kind == UpkeepStock::Food ? foodOffers : waterOffers)
            if (BetterOffer(offer, line.offer) && OfferFits(offer, snapshot, kind))
                line.offer = &offer;
        if (line.offer)
        {
            line.lotSize = std::max<std::uint32_t>(line.offer->buyCount, 1);
            std::uint64_t lots = line.units / line.lotSize;
            if (line.offer->buyPrice)
                lots = std::min<std::uint64_t>(lots, money / line.offer->buyPrice);
            line.lots = static_cast<std::uint32_t>(std::min<std::uint64_t>(lots, 255));
            line.copper = static_cast<std::uint64_t>(line.lots) * line.offer->buyPrice;
            money -= line.copper;
        }
        lines.push_back(line);
    }
    return lines;
}

// The stock rule's verdict on a carried item (WU28), one rule for the shopping list and the sell: below the target the
// bot buys more and keeps all; at it, the kind keeps its target and one lot less one (the list buys whole lots), the
// better grade first, then the lower item id; the rest is surplus and sold
enum class StockVerdict : std::uint8_t
{
    None,  // no stock kind of the bot's decides the item: the generic rules do
    Surplus,
    Keep,
    Buy
};

struct StockKeep
{
    StockVerdict verdict{StockVerdict::None};
    std::uint32_t keep{0};  // how many of the item the bot keeps
    std::uint32_t lack{0};  // units missing to the target (Buy)
};

// The kinds item use's demand keeps (upkeep WU37b, WU.27): its verdict alone decides what of them stays in the bags,
// the stock rule (KeepOf) never; it keeps ammo, reagents and pet food
constexpr Planner::StockMask DEMAND_KINDS = Planner::StockBit(UpkeepStock::Food) |
                                            Planner::StockBit(UpkeepStock::Water) |
                                            Planner::StockBit(UpkeepStock::Poison);

// A carried reagent's verdict: a bought one to its own target and a lot less one, counting only that item; one of a
// spell the bot knows and no bot casts is no stock (the generic rules keep it); any other is surplus
inline StockKeep KeepOfReagent(Snapshot const& snapshot, Planner::StockItem const& entry)
{
    ClassReagents::Purchase const* const purchase = ReagentBought(snapshot, entry.item);
    if (!purchase)
        return {ReagentKnown(snapshot, entry.item) ? StockVerdict::None : StockVerdict::Surplus, 0};
    std::uint32_t const target = ReagentTarget(snapshot, *purchase);
    // A spare one is bought from spare gold only, by its need: the verdict asks no other buyer for it
    if (entry.count < target)
        return {purchase->spare ? StockVerdict::Keep : StockVerdict::Buy, entry.count,
                purchase->spare ? 0 : target - entry.count};
    std::uint32_t const limit = target + std::max<std::uint32_t>(entry.lot, 1) - 1;
    return {entry.count <= limit ? StockVerdict::Keep : StockVerdict::Surplus, std::min(entry.count, limit)};
}

// Per stock kind of the item, merged by the highest verdict and keep; demand's kinds are not decided here (meat that
// is food and pet food keeps its pet food verdict here beside demand's food verdict: one item, two uses)
inline StockKeep KeepOf(UpkeepIndex const* index, Snapshot const& snapshot, NeedRates const& rates,
                        Planner::StockItem const& entry)
{
    StockKeep result;
    for (std::size_t slot = 0; slot < Planner::UPKEEP_STOCK_COUNT; ++slot)
    {
        UpkeepStock const kind = static_cast<UpkeepStock>(slot);
        if (kind == UpkeepStock::Mount || !(entry.kinds & Planner::StockBit(kind)) ||
            (Planner::StockBit(kind) & DEMAND_KINDS) || (kind == UpkeepStock::PetFood && !snapshot.petDiet) ||
            (kind == UpkeepStock::Ammo && !snapshot.ammoSubClass))
            continue;
        if (kind == UpkeepStock::Reagent)
        {
            StockKeep const reagent = KeepOfReagent(snapshot, entry);
            result.verdict = std::max(result.verdict, reagent.verdict);
            result.keep = std::max(result.keep, reagent.keep);
            result.lack = std::max(result.lack, reagent.lack);
            continue;
        }
        std::uint32_t const target = StockTarget(snapshot, rates, kind);
        if (!target)
            continue;
        std::uint32_t const grade = GradeOf(index, snapshot, kind);
        StockKeep here{StockVerdict::Surplus, 0};
        if (Counts(snapshot, entry, kind, grade))
        {
            std::uint32_t const own = StockGrade(entry, kind);
            std::uint32_t total = entry.count;
            std::uint32_t ahead = 0;
            std::uint32_t lot = std::max<std::uint32_t>(entry.lot, 1);
            for (Planner::StockItem const& owned : snapshot.stock)
            {
                if (owned.item == entry.item || !Counts(snapshot, owned, kind, grade))
                    continue;
                total += owned.count;
                lot = std::max(lot, owned.lot);
                std::uint32_t const grade2 = StockGrade(owned, kind);
                if (grade2 > own || (grade2 == own && owned.item < entry.item))
                    ahead += owned.count;
            }
            std::uint32_t const limit = target + lot - 1;
            std::uint32_t const room = limit > ahead ? limit - ahead : 0;
            if (total < target)
            {
                here = {StockVerdict::Buy, entry.count};
                result.lack = std::max(result.lack, target - total);
            }
            else
                here = {room && room >= entry.count ? StockVerdict::Keep : StockVerdict::Surplus,
                        std::min(entry.count, room)};
        }
        result.verdict = std::max(result.verdict, here.verdict);
        result.keep = std::max(result.keep, here.keep);
    }
    return result;
}

inline char const* WithoutWord(UpkeepStock kind)
{
    switch (kind)
    {
        case UpkeepStock::Ammo:
            return "fights in melee";
        case UpkeepStock::Food:
        case UpkeepStock::Water:
            return "rests without eating or drinking";
        case UpkeepStock::PetFood:
            return "the pet goes unhappy";
        default:
            return "the spell or poison is skipped";
    }
}

inline NeedOrder OrderOf(UpkeepStock kind)
{
    switch (kind)
    {
        case UpkeepStock::Ammo:
            return NeedOrder::Ammo;
        case UpkeepStock::Food:
        case UpkeepStock::Water:
        case UpkeepStock::PetFood:
            return NeedOrder::FoodWater;
        default:
            return NeedOrder::ReagentPoison;
    }
}

inline UpkeepKind KindOf(UpkeepStock kind)
{
    switch (kind)
    {
        case UpkeepStock::Ammo:
            return UpkeepKind::Ammo;
        case UpkeepStock::Reagent:
            return UpkeepKind::Reagent;
        case UpkeepStock::Poison:
            return UpkeepKind::Poison;
        default:
            return UpkeepKind::Food;  // food, water and pet food
    }
}

// A consumable the bot is below its target on; a pet's diet of 0 is unknown, never "eats nothing"; a hunter without
// a bow, crossbow or gun needs no ammo; the reagents are AddReagentNeeds'; what counts is KeepOf's (Counts).
// Food, water and poison come here only when demand does not answer the kind (a granted kind, a bot in item use's
// control or before its index): the best offer by level, every carried item of the kind counted
inline void AddStockNeed(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, NeedRates const& rates,
                         UpkeepStock kind)
{
    if ((kind == UpkeepStock::PetFood && !snapshot.petDiet) || (kind == UpkeepStock::Ammo && !snapshot.ammoSubClass))
        return;
    std::uint32_t const target = StockTarget(snapshot, rates, kind);
    if (!target)
        return;
    // The kept grade decides what counts (KeepOf's rule)
    std::uint32_t const keptGrade = GradeOf(&index, snapshot, kind);
    // A cook's food from its own meat and fish counts as carried (professions WR15, PLAN 3.11)
    std::uint32_t const stock = Stock(snapshot, kind, keptGrade) + (kind == UpkeepStock::Food ? rates.pathFood : 0);
    if (stock >= target)
        return;
    VendorOffer const* offer = BestOffer(index, snapshot, kind);
    if (!offer)
        return;  // nothing the bot may buy: no need it could meet
    Need need;
    need.order = OrderOf(kind);
    need.kind = KindOf(kind);
    need.stock = kind;
    need.units = target - stock;
    need.copper = offer->PriceFor(need.units);
    need.due =
        StockLevel(stock, target, kind == UpkeepStock::Ammo && snapshot.cls == CLASS_HUNTER) >= NeedLevel::Wanted;
    need.item = offer->item;
    need.vendor = offer->vendorEntry;  // trusted for stock needs only (a riding need's mount vendor ignores the race)
    need.target = target;
    need.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
    need.lotPrice = offer->buyPrice;
    need.keptGrade = keptGrade;
    need.without = WithoutWord(kind);
    list.needs.push_back(need);
}

// The stock kinds whose need names the items it buys (useItems): a use item (demand's choice) and a profession tool;
// the other kinds buy the best offer of the kind
constexpr bool NamesItems(UpkeepStock kind) { return kind == UpkeepStock::Use || kind == UpkeepStock::Tool; }

// The cheapest fitting offer of one item of a named need (NamedNeed); at one vendor entry when vendorEntry is set
inline VendorOffer const* NamedOffer(UpkeepIndex const& index, Snapshot const& snapshot, UpkeepStock kind,
                                     std::uint32_t item, std::uint32_t vendorEntry = 0)
{
    VendorOffer const* best = nullptr;
    for (VendorOffer const& offer : index.Offers(kind))
        if (offer.item == item && (!vendorEntry || offer.vendorEntry == vendorEntry) &&
            OfferFits(offer, snapshot, kind) &&
            (!best || static_cast<std::uint64_t>(offer.buyPrice) * best->buyCount <
                          static_cast<std::uint64_t>(best->buyPrice) * offer.buyCount))
            best = &offer;
    return best;
}

// The first of a need's items (the strongest first) with a fitting offer; at one vendor entry when vendorEntry is set
inline VendorOffer const* NamedOfferOf(UpkeepIndex const& index, Snapshot const& snapshot, UpkeepStock kind,
                                       std::vector<std::uint32_t> const& items, std::uint32_t vendorEntry = 0)
{
    for (std::uint32_t const item : items)
        if (VendorOffer const* offer = NamedOffer(index, snapshot, kind, item, vendorEntry))
            return offer;
    return nullptr;
}

// A need that names the items it buys: a use item, a tool, demand's food, water and poison (WU37a), a class reagent
inline bool NamedNeed(Need const& need) { return NamesItems(need.stock) || !need.useItems.empty(); }

// The units the need buys of one of its items: the item's own where demand split them (a rogue's hands)
inline std::uint32_t UnitsOf(Need const& need, std::uint32_t item)
{
    for (std::size_t i = 0; i < need.useItems.size() && i < need.useUnits.size(); ++i)
        if (need.useItems[i] == item)
            return need.useUnits[i];
    return need.units;
}

// Food, water or poison from demand's want (WU37a, WU.27): the item the first of demand's a vendor offer fits; the
// order, the due share, the reserve and the funding are AddStockNeed's (a bot must eat, so not paid last as use items)
inline void AddDemandStockNeed(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot,
                               NeedRates const& rates, StockWant const& want, UpkeepStock kind)
{
    // A cook's food from its own meat and fish counts as held here as in AddStockNeed (EC44)
    std::uint32_t const cooked = kind == UpkeepStock::Food ? rates.pathFood : 0;
    std::uint32_t const held = want.held + cooked;
    std::uint32_t const units = held >= want.target ? 0 : std::min(want.units, want.target - held);
    VendorOffer const* offer = units ? NamedOfferOf(index, snapshot, kind, want.items) : nullptr;
    if (!offer)
        return;  // nothing demand would use is sold to the bot: no need it could meet
    Need need;
    need.order = OrderOf(kind);
    need.kind = KindOf(kind);
    need.stock = kind;
    need.units = units;
    need.copper = offer->PriceFor(need.units);
    need.due = StockLevel(held, want.target, false) >= NeedLevel::Wanted;
    need.item = offer->item;
    need.vendor = offer->vendorEntry;
    need.target = want.target;
    need.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
    need.lotPrice = offer->buyPrice;
    need.without = WithoutWord(kind);
    need.useSlot = want.slot;
    need.useItems = want.items;
    // Each item's units never past what is left to buy (a cook's path food lowers it, EC44)
    for (std::uint32_t const itemUnits : want.itemUnits)
        need.useUnits.push_back(std::min(itemUnits, units));
    list.needs.push_back(need);
}

// A need per class reagent the bot buys and holds below its own target (economy EC64b), so one reagent never answers
// another. The spare ones (a way of travel) are the use items' kind of need: never due, never in the reserve, paid from
// the gold above it
inline void AddReagentNeeds(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, bool spare)
{
    for (ClassReagents::Purchase const& purchase : snapshot.boughtReagents)
    {
        if (purchase.spare != spare)
            continue;
        std::uint32_t const target = ReagentTarget(snapshot, purchase);
        std::uint32_t const held = ReagentHeld(snapshot, purchase.item);
        VendorOffer const* offer =
            held < target ? NamedOffer(index, snapshot, UpkeepStock::Reagent, purchase.item) : nullptr;
        if (!offer)
            continue;
        Need need;
        need.order = spare ? NeedOrder::Use : NeedOrder::ReagentPoison;
        need.kind = UpkeepKind::Reagent;
        need.stock = UpkeepStock::Reagent;
        need.units = target - held;
        need.copper = offer->PriceFor(need.units);
        need.due = !spare && StockLevel(held, target, false) >= NeedLevel::Wanted;
        need.item = offer->item;
        need.vendor = offer->vendorEntry;
        need.target = target;
        need.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
        need.lotPrice = offer->buyPrice;
        need.without = spare ? "travels another way" : WithoutWord(UpkeepStock::Reagent);
        need.useItems = {purchase.item};
        list.needs.push_back(need);
    }
}

// Demand's buys (item use WI9b, NeedRates::useWants), one need per want an offer fits. Never due: no trip of its own,
// it joins a vendor trip that happens anyway. Never in the reserve or the shortfall: Fund pays it last and only from
// the gold above the reserve, so the planner's gold seeking is unchanged
inline void AddUseNeeds(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, NeedRates const& rates)
{
    for (UseWant const& want : rates.useWants)
    {
        VendorOffer const* offer = want.units ? NamedOfferOf(index, snapshot, UpkeepStock::Use, want.items) : nullptr;
        if (!offer)
            continue;
        Need need;
        need.order = NeedOrder::Use;
        need.kind = UpkeepKind::Consumable;
        need.stock = UpkeepStock::Use;
        need.units = want.units;
        need.copper = offer->PriceFor(want.units);
        need.item = offer->item;
        need.vendor = offer->vendorEntry;
        need.target = want.target;
        need.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
        need.lotPrice = offer->buyPrice;
        need.without = "fights without it";
        need.useSlot = want.slot;
        need.useItems = want.items;
        list.needs.push_back(need);
    }
}

// A class spell's skill and ability requirements against what the bot knows. A skill the snapshot carries (riding,
// the professions) and lacks is at 0; any other skill counts as met. A required ability on the class list, or taught
// by a class list spell (Dreadsteed needs Felsteed 5784, taught by list spell 1710), is known or already counted, one
// on the riding list (class mounts need a riding rank) is a known rank, and the others (talents, racials, quest spells
// such as Summon Warhorse) are in the snapshot's off-list bit, filled with HasSpell
inline bool RequirementsMet(TrainerList const& list, TrainerList const* riding, std::size_t position,
                            Snapshot const& snapshot, std::vector<std::uint64_t> const& have)
{
    TrainerSpell const& spell = list.spells[position];
    if (spell.reqSkillLine && SnapshotCarries(spell.reqSkillLine) &&
        SkillValue(snapshot, spell.reqSkillLine) < spell.reqSkillRank)
        return false;
    bool offList = false;
    for (std::uint32_t const ability : spell.Required())
    {
        if (!ability)
            continue;
        std::size_t const found = list.Find(ability);
        std::size_t const onClass = found != TrainerList::NOT_FOUND ? found : list.Teacher(ability);
        if (onClass != TrainerList::NOT_FOUND)
        {
            if (!Planner::HasSpellBit(have, onClass))
                return false;
            continue;
        }
        std::size_t const onRiding = riding ? riding->Find(ability) : TrainerList::NOT_FOUND;
        if (onRiding != TrainerList::NOT_FOUND)
        {
            if (!Planner::HasSpellBit(snapshot.knownRidingSpells, onRiding))
                return false;
            continue;
        }
        offList = true;
    }
    return !offList || Planner::HasSpellBit(snapshot.offListMetClassSpells, position);
}

// The class trainer spells the bot may learn up to this level: known bits plus the spells already counted, until no
// new spell joins (ranks chain through Required)
inline std::vector<std::size_t> Learnable(TrainerList const& list, TrainerList const* riding, Snapshot const& snapshot,
                                          std::vector<std::uint64_t> const& known,
                                          std::vector<std::uint64_t> const& canLearn, std::uint32_t upToLevel)
{
    std::vector<std::uint64_t> have = known;
    have.resize(std::max(have.size(), Planner::SpellBits(list.spells.size()).size()));
    std::vector<std::size_t> result;
    for (bool grew = true; grew;)
    {
        grew = false;
        for (std::size_t position = 0; position < list.spells.size(); ++position)
        {
            TrainerSpell const& spell = list.spells[position];
            if (Planner::HasSpellBit(have, position) || !Planner::HasSpellBit(canLearn, position) ||
                spell.reqLevel > upToLevel || !RequirementsMet(list, riding, position, snapshot, have))
                continue;
            Planner::SetSpellBit(have, position);
            result.push_back(position);
            grew = true;
        }
    }
    return result;
}

// The trainer teaches the spell (its positions on its list)
inline bool Teaches(UpkeepIndex const& index, Planner::UpkeepTrainer const& trainer, std::uint32_t spellId)
{
    if (trainer.list >= index.lists.size())
        return false;
    std::size_t const position = index.lists[trainer.list].Find(spellId);
    return position != TrainerList::NOT_FOUND &&
           std::binary_search(trainer.spells.begin(), trainer.spells.end(), static_cast<std::uint16_t>(position));
}

// The first trainer of the kind and requirement; with a spell, the first that teaches it: each race's riding trainer
// is a trainer of its own, and only the flying trainers teach expert riding and Cold Weather Flying
inline std::uint32_t TrainerFor(UpkeepIndex const& index, Planner::TrainerKind kind, std::uint32_t requirement,
                                std::uint32_t spellId = 0)
{
    for (Planner::UpkeepTrainer const& trainer : index.trainers)
        if (trainer.kind == kind && trainer.requirement == requirement &&
            (!spellId || Teaches(index, trainer, spellId)))
            return trainer.key;
    return 0;
}

// A required ability of the spell is another waiting spell (on the list, or taught by one), so the core's trainer
// refuses the spell until that one is bought (TrainingPurchase skips it the same way)
inline bool NeedsWaitingSpell(TrainerList const& trainer, std::vector<std::size_t> const& spells,
                              TrainerSpell const& spell)
{
    for (std::uint32_t const ability : spell.Required())
    {
        if (!ability)
            continue;
        std::size_t const found = trainer.Find(ability);
        std::size_t const onClass = found != TrainerList::NOT_FOUND ? found : trainer.Teacher(ability);
        if (onClass != TrainerList::NOT_FOUND && std::find(spells.begin(), spells.end(), onClass) != spells.end())
            return true;
    }
    return false;
}

// The lesson a class training need waits for: its trainer (Need::trainer) and its waiting spell of the highest level
// (Need::lastSpell); both 0: none known
struct Lesson
{
    std::uint32_t trainer{0};
    std::uint32_t lastSpell{0};
};

// Whether a trainer sells the class's lesson: a class trainer of the class that is the need's own, or one that teaches
// its last spell. The one rule of the solo trip, the group's service and the planner's places (planner-9 PR2)
inline bool Serves(UpkeepIndex const& index, Planner::UpkeepTrainer const& trainer, std::uint8_t cls,
                   Lesson const& lesson)
{
    return trainer.kind == Planner::TrainerKind::Class && trainer.requirement == cls &&
           (trainer.key == lesson.trainer || Teaches(index, trainer, lesson.lastSpell));
}

// Whether the creature of this entry sells the class's lesson (Serves)
inline bool EntryServes(UpkeepIndex const& index, std::uint32_t entry, std::uint8_t cls, Lesson const& lesson)
{
    return std::any_of(index.trainers.begin(), index.trainers.end(),
                       [&](Planner::UpkeepTrainer const& trainer)
                       {
                           return Serves(index, trainer, cls, lesson) &&
                                  std::binary_search(trainer.entries.begin(), trainer.entries.end(), entry);
                       });
}

// The class trainer that teaches the most of the spells waiting at this level, the first on a tie; none when no
// trainer teaches one. A starter trainer teaches only the first levels and a mage's portal trainer a teleport or two,
// so neither is the trip's trainer while the class trainer teaches more
inline Planner::UpkeepTrainer const* WaitingTeacher(UpkeepIndex const& index, TrainerList const& list,
                                                    std::vector<std::size_t> const& spells, Snapshot const& snapshot)
{
    Planner::UpkeepTrainer const* best = nullptr;
    std::size_t most = 0;
    for (Planner::UpkeepTrainer const& trainer : index.trainers)
    {
        if (trainer.kind != Planner::TrainerKind::Class || trainer.requirement != snapshot.cls)
            continue;
        std::size_t taught = 0;
        for (std::size_t const position : spells)
            if (list.spells[position].reqLevel <= snapshot.level &&
                Teaches(index, trainer, list.spells[position].spellId))
                ++taught;
        if (taught > most)
        {
            best = &trainer;
            most = taught;
        }
    }
    return best;
}

// Training presses (NQ.20): TRAIN_PRESSING abilities wait at the bot's trainer, or one has waited
// TRAIN_PRESSING_LEVELS levels. AddTraining sets Need::due by it
constexpr bool TrainingPresses(Need const& need)
{
    return need.units >= TRAIN_PRESSING || (need.units && need.levelsBehind >= TRAIN_PRESSING_LEVELS);
}

// Training: the spells of this level are a need, due when it presses (TrainingPresses); the reserve holds
// them and the next trainingReserveLevels levels' spells. The need counts the spells its trainer (WaitingTeacher)
// teaches, one visit's worth: a spell only another trainer teaches (a mage's teleport at the portal trainer) is the
// next need once these are bought; as the highest waiting spell it sent the whole need to that trainer alone. The
// cheapest price is taken over the spells that need no other waiting spell first: only those can be bought at once
inline void AddTraining(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, NeedRates const& rates)
{
    TrainerList const* trainer = index.ClassList(snapshot.cls);
    if (!trainer || !BitsAlign(index, snapshot))
        return;
    std::vector<std::size_t> const spells = Learnable(
        *trainer, index.RidingList(snapshot.race), snapshot, snapshot.knownClassSpells, snapshot.canLearnClassSpells,
        static_cast<std::uint32_t>(snapshot.level) + rates.trainingReserveLevels);
    for (std::size_t const position : spells)
        list.reserveTraining += trainer->spells[position].moneyCost;
    Planner::UpkeepTrainer const* const teacher = WaitingTeacher(index, *trainer, spells, snapshot);
    if (!teacher)
        return;
    Need need;
    need.order = NeedOrder::Training;
    need.kind = UpkeepKind::TrainerSpell;
    need.without = "the spells wait";
    std::uint8_t oldest = snapshot.level;
    std::uint8_t last = 0;
    for (std::size_t const position : spells)
    {
        TrainerSpell const& spell = trainer->spells[position];
        if (spell.reqLevel > snapshot.level || !Teaches(index, *teacher, spell.spellId))
            continue;
        need.copper += spell.moneyCost;
        if ((!need.cheapest || spell.moneyCost < need.cheapest) && !NeedsWaitingSpell(*trainer, spells, spell))
            need.cheapest = spell.moneyCost;
        ++need.units;
        oldest = std::min(oldest, spell.reqLevel);
        if (!need.item)
            need.item = spell.spellId;
        if (!need.lastSpell || spell.reqLevel > last)
        {
            need.lastSpell = spell.spellId;
            last = spell.reqLevel;
        }
    }
    if (!need.units)
        return;
    need.trainer = teacher->key;
    need.levelsBehind = snapshot.level - oldest;
    need.due = TrainingPresses(need);
    list.needs.push_back(need);
}

// A bot's profession slot in the held skills: the skill line's row, null when the bot lacks the skill
inline Planner::Skill const* HeldSkill(Snapshot const& snapshot, std::uint16_t skill)
{
    for (Planner::Skill const& held : snapshot.skills)
        if (held.id == skill)
            return &held;
    return nullptr;
}

// The professions (§3.3, WR4a): per main of the person in learning order, learn the profession (the gatherer from the
// level the trainer asks and the config's GathererLevel; a craft once the bot holds the gold for it), its next rank
// when the skill is at its cap and the bot has the level and skill the trainer asks (the crafter's own look at its
// stretch comes with WR11), and the tools the held profession wants that the bags lack: a stock need of kind Tool at
// the cheapest vendor offer the bot may buy, due (its own trip once the funded gold pays it, WR5b), none when no vendor
// sells it to the bot (WR.12: never handed out). With a known skill path (WR11) a crafter's rank waits for a stretch
// that passes the cap, and the path's recipes follow every learn, rank and tool, each at the trainer that teaches it
// (a recipe item has none: it counts in the reserve, no errand buys it yet).
// `may` is the lock seam (WR.11): every spell chosen passes it. The bot buys at the lowest tradeskill trainer that
// teaches the rung. The person's slots are what it learns: the path's second choice (WR11) holds a craft in the
// unlearned second slot back while no stretch of it is worth it and paid for, and stores a second gatherer in its place
// for a bot short of gold when that brings more. None of it below PROFESSION_MIN_LEVEL
template <class May>
void AddProfessions(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, NeedRates const& rates,
                    May const& may)
{
    if (!snapshot.person || snapshot.level < PROFESSION_MIN_LEVEL)
        return;
    ProfessionRules::BotProfessions const& person = *snapshot.person;
    auto const push = [&list](Need& need)
    {
        need.order = NeedOrder::Profession;
        need.kind = UpkeepKind::Profession;
        need.units = 1;
        need.cheapest = need.copper;
        list.reserveProfession += need.copper;
        list.needs.push_back(need);
    };
    auto const addTool = [&](ProfessionRules::Skill skill)
    {
        for (ProfessionRules::ToolRow const& row : ProfessionRules::TOOLS)
        {
            if (!row.Vendor || row.Which != skill ||
                std::binary_search(snapshot.toolsHeld.begin(), snapshot.toolsHeld.end(), row.Item))
                continue;
            VendorOffer const* offer = NamedOffer(index, snapshot, UpkeepStock::Tool, row.Item);
            if (!offer || !offer->buyPrice)
                continue;
            Need need;
            need.step = ProfessionStep::Tool;
            need.skill = static_cast<std::uint16_t>(skill);
            need.stock = UpkeepStock::Tool;
            need.item = row.Item;
            need.vendor = offer->vendorEntry;
            need.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
            need.lotPrice = offer->buyPrice;
            need.copper = offer->buyPrice;
            need.target = need.lotSize;
            need.useItems = {row.Item};
            need.due = true;
            need.without = "the profession goes without its tool";
            push(need);
        }
    };

    // The mains, then the secondary professions the person has (WR5: learned like a main once the grant is off)
    std::array<ProfessionRules::Skill, ProfessionRules::MAX_MAINS + 3> learned{};
    std::size_t count = 0;
    for (ProfessionRules::Skill const main : person.Mains)
        if (main != ProfessionRules::Skill::None)
            learned[count++] = main;
    for (ProfessionRules::Skill const secondary :
         {ProfessionRules::Skill::FirstAid, ProfessionRules::Skill::Fishing, ProfessionRules::Skill::Cooking})
        if (ProfessionRules::Has(person, secondary))
            learned[count++] = secondary;

    for (std::size_t i = 0; i < count; ++i)
    {
        ProfessionRules::Skill const main = learned[i];
        std::uint16_t const id = static_cast<std::uint16_t>(main);
        bool const gatherer = ProfessionRules::Is(main, ProfessionRules::Kind::Gatherer);
        Planner::Skill const* const held = HeldSkill(snapshot, id);
        Planner::ProfessionRung const* next = nullptr;
        for (Planner::ProfessionRung const& rung : snapshot.ladders)
            if (rung.skill == id && (!held || rung.cap > held->max) && (!next || rung.cap < next->cap))
                next = &rung;
        if (held)
            addTool(main);
        if (!held && id == rates.secondWaits)
            continue;
        if (!next || !may(next->spell))
            continue;
        if (held && held->value < held->max)
            continue;  // not at its cap: the skill still grows
        if (held && held->value < next->reqSkill)
            continue;
        if (held && !gatherer && rates.pathKnown &&
            std::none_of(rates.pathPurchases.begin(), rates.pathPurchases.end(),
                         [id](PathPurchase const& purchase) { return purchase.rank && purchase.skill == id; }))
            continue;  // the chosen stretch stays below the cap
        std::uint32_t const level = std::max(next->reqLevel, held || !gatherer ? 0u : rates.gathererLevel);
        if (snapshot.level < level || (!held && !gatherer && snapshot.money < next->copper))
            continue;
        // The spell the trainer sells: a rank is listed as the learn spell that teaches it
        std::uint32_t const sold = index.TradeskillSpell(next->spell);
        std::uint32_t const trainer = sold ? index.TradeskillTrainer(sold) : 0;
        if (!trainer)
            continue;
        Need need;
        need.step = held ? ProfessionStep::Rank : ProfessionStep::Learn;
        need.skill = id;
        need.item = sold;
        need.trainer = trainer;
        need.copper = next->copper;
        need.due = true;
        need.without = held ? "the skill stays at its cap" : "the profession is not learned";
        push(need);
    }

    // A path's recipe only for a skill the bot holds: a path kept from before the bot dropped the craft names
    // recipes no trainer teaches it (NQ35)
    for (PathPurchase const& purchase : rates.pathPurchases)
    {
        if (purchase.rank || !purchase.copper || !may(purchase.spell) || !HeldSkill(snapshot, purchase.skill) ||
            std::binary_search(snapshot.knownRecipes.begin(), snapshot.knownRecipes.end(), purchase.spell))
            continue;
        std::uint32_t const sold = index.TradeskillSpell(purchase.spell);
        if (purchase.item && !sold)
        {
            // A recipe a vendor sells (WR14b): a stock need of its recipe item that the shop buys as it buys a tool;
            // the maintenance's recipe use learns it once it is in the bags (held: no need)
            bool const held = std::any_of(snapshot.materials.begin(), snapshot.materials.end(),
                                          [&purchase](Planner::MaterialHeld const& entry)
                                          { return entry.item == purchase.item && entry.bags + entry.bank > 0; });
            VendorOffer const* offer = held ? nullptr : NamedOffer(index, snapshot, UpkeepStock::Tool, purchase.item);
            if (!offer || !offer->buyPrice)
                continue;
            Need need;
            need.step = ProfessionStep::Recipe;
            need.skill = purchase.skill;
            need.stock = UpkeepStock::Tool;
            need.item = purchase.item;
            need.vendor = offer->vendorEntry;
            need.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
            need.lotPrice = offer->buyPrice;
            need.copper = offer->buyPrice;
            need.target = need.lotSize;
            need.useItems = {purchase.item};
            need.due = true;
            need.without = "the skill path waits for the recipe";
            push(need);
            continue;
        }
        Need need;
        need.step = ProfessionStep::Recipe;
        need.skill = purchase.skill;
        need.item = sold ? sold : purchase.spell;
        need.trainer = sold ? index.TradeskillTrainer(sold) : 0;
        need.copper = purchase.copper;
        // Due only once the bot's skill meets the trainer row's ReqSkillRank, as a class spell's gate asks
        // (RequirementsMet). The path lists a recipe from the skill at which it pays for it (LearnOf offers
        // max(stretch start, recipe.trainerRank)) while the bot still holds the line below that rank, so the trainer
        // would refuse and the visit taught nothing (w6 lab29: 4,761 empty visits, WPC27)
        need.due = need.trainer != 0 && SkillValue(snapshot, purchase.skill) >= index.TradeskillRank(sold);
        need.without = "the skill path waits for the recipe";
        push(need);
    }
}

// The lock seam (WR.11): every rank, recipe or learn the professions choose passes this one function. False for the
// spells the server's tier locks (ContentLocks.h, GP41); without global progression the set is empty. Planner workers
// ask it in loops: the set is taken once (it is immutable from its first read on)
inline bool MayLearn(std::uint32_t spell)
{
    static ContentLocks::LockSet const& locks = ContentLocks::Current();
    return locks.SpellOpen(spell);
}

inline void AddProfessions(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, NeedRates const& rates)
{
    AddProfessions(list, index, snapshot, rates, [](std::uint32_t spell) { return MayLearn(spell); });
}

// Weapon skills (§3.7, WU15a): a weapon the bot wields or carries whose skill it lacks is a need when its class and
// race may learn the skill from a weapon master (a mage's mace is none) and its level allows the spell; one need per
// skill, training's order, due at once (a weapon it cannot use is no matter of levels), its price in the training
// reserve. Weapon skills rise by use, as the core does for any player
inline void AddWeaponSkills(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot)
{
    for (Planner::OwnedWeapon const& owned : snapshot.ownedWeaponSkills)
    {
        Planner::WeaponSkill const* weapon = owned.known ? nullptr : index.Weapon(owned.skill);
        if (!weapon || !weapon->Fits(snapshot.cls, snapshot.race) || weapon->reqLevel > snapshot.level)
            continue;
        Need need;
        need.order = NeedOrder::Training;
        need.kind = UpkeepKind::WeaponSkill;
        need.copper = weapon->moneyCost;
        need.cheapest = weapon->moneyCost;
        need.due = true;
        need.units = 1;
        need.item = weapon->spellId;
        need.trainer = weapon->trainers.front();
        need.without = "the weapon stays unused";
        list.reserveTraining += weapon->moneyCost;
        list.needs.push_back(need);
    }
}

// A mount of the riding skill the bot's race and class may ride, with no reputation asked
inline bool MountFits(VendorOffer const& offer, std::uint8_t race, std::uint8_t cls, std::uint16_t skill)
{
    return offer.requiredSkillRank == skill && !offer.requiredFaction &&
           (!offer.raceMask || (offer.raceMask & RaceBit(race))) &&
           (!offer.classMask || (offer.classMask & UpkeepIndex::ClassBit(cls)));
}

// The cheapest mount of a riding skill the bot's race may ride, payable in gold; gold+currency mounts are counted
// apart and never priced as the bot's mount
inline void PriceMount(UpkeepIndex const& index, Snapshot const& snapshot, RankValue& value)
{
    if (value.rank.kind == RideKind::ColdWeather)
        return;
    for (VendorOffer const& offer : index.Offers(UpkeepStock::Mount))
    {
        if (!MountFits(offer, snapshot.race, snapshot.cls, value.rank.skill))
            continue;
        if (!offer.GoldOnly())
        {
            ++value.currencyMounts;
            continue;
        }
        if (!value.mountItem || offer.buyPrice < value.mount)
        {
            value.mount = offer.buyPrice;
            value.mountItem = offer.item;
            value.mountVendor = offer.vendorEntry;
        }
    }
}

// The mount a vendor sells for the rank at no more than its price, payable in gold; 0 when it sells none. Every race's
// mount vendor sells its own mounts at the one price, so the errand takes the nearest such vendor, not only the one
// PriceMount met first
inline std::uint32_t MountSoldBy(UpkeepIndex const& index, std::uint8_t race, std::uint8_t cls, RankValue const& value,
                                 std::uint32_t vendorEntry)
{
    if (!value.mountItem)
        return 0;
    for (VendorOffer const& offer : index.Offers(UpkeepStock::Mount))
        if (offer.vendorEntry == vendorEntry && offer.GoldOnly() && offer.buyPrice <= value.mount &&
            MountFits(offer, race, cls, value.rank.skill))
            return offer.item;
    return 0;
}

// The rank the need list bought, by its spell; nullptr when none
inline RankValue const* BoughtRank(NeedList const& list, std::uint32_t spellId)
{
    for (RankValue const& value : list.ranks)
        if (value.bought && value.rank.spellId == spellId)
            return &value;
    return nullptr;
}

// A rank the bot lacks (not known, or known without its mount) by its spell; nullptr once it has both
inline RankValue const* RankOf(NeedList const& list, std::uint32_t spellId)
{
    for (RankValue const& value : list.ranks)
        if (value.rank.spellId == spellId)
            return &value;
    return nullptr;
}

// The first riding rank while the bot wants it now and its gold does not pay it, else nullptr: guildmates may help
inline RankValue const* UnpaidFirstRank(NeedList const& list)
{
    RankValue const* const rank = RankOf(list, RIDING_RANKS.front().spellId);
    return rank && rank->eligible && rank->wanted && !rank->bought ? rank : nullptr;
}

// Why the stop the trip planned for a rank's mount buys none when the needs, read after the stop's earlier purchases,
// hold no purchase this vendor makes. sold: the vendor sells a mount of the rank; price: the mount's at this vendor
inline char const* MountStopEnd(RankValue const& rank, bool sold, std::uint64_t price, std::uint64_t money)
{
    if (!rank.known)
        return "mount_no_rank";
    if (!sold)
        return "not_sold";
    return money < price ? "money" : "not_due";
}

// The reserve's thrift scale applied to a sum of prices
inline std::uint64_t Scaled(NeedList const& list, std::uint64_t copper)
{
    return static_cast<std::uint64_t>(std::llround(static_cast<double>(copper) * list.reserveScale));
}

// The reserve for a sum of prices, riding's among them: the gift of guildmates is kept whole at any thrift
inline std::uint64_t ReserveFor(NeedList const& list, std::uint64_t copper)
{
    return Scaled(list, copper - list.gifted) + list.gifted;
}

// Riding ranks by worth (WU.5): the travel minutes a rank saves per hour of play, times e, times the horizon; a
// collector or a spendthrift wants it on top. Bought (a need) when its price is at most worth plus want and the gold
// covers it beside the thrift-scaled reserve for nearer needs with this rank in it. The next rank within reach joins
// the reserve when its worth alone pays for it: the want grows with free gold, so it never moves the reserve (WU.4).
// A rank is done when the bot has it and a mount of its skill or better (WU14): a known rank without its mount stays
// the need, priced at the mount alone, and carries nobody (a mount bought late is worth what the rank and mount were)
inline bool RankMounted(Snapshot const& snapshot, RidingRank const& rank)
{
    if (rank.kind == RideKind::Ground)
        return snapshot.groundMountSkill >= rank.skill;
    if (rank.kind == RideKind::Air)
        return snapshot.flyingMountSkill >= rank.skill;
    return true;  // cold weather flying needs no mount of its own
}

inline void AddRiding(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot, NeedRates const& rates,
                      std::uint64_t nearer)
{
    TrainerList const* riding = index.RidingList(snapshot.race);
    if (!riding || !BitsAlign(index, snapshot))
        return;
    float ground = RUN_SPEED;
    float air = 0.0f;
    for (RidingRank const& rank : RIDING_RANKS)
    {
        std::size_t const position = riding->Find(rank.spellId);
        if (position == TrainerList::NOT_FOUND || !Planner::HasSpellBit(snapshot.knownRidingSpells, position) ||
            !RankMounted(snapshot, rank))
            continue;
        if (rank.kind == RideKind::Ground)
            ground = std::max(ground, rank.speed);
        else if (rank.kind == RideKind::Air)
            air = std::max(air, rank.speed);
    }
    std::uint64_t const kept = Scaled(list, nearer);
    std::uint64_t free = snapshot.money > kept ? snapshot.money - kept : 0;
    std::uint64_t spent = 0;  // the ranks bought here, unscaled
    float const thrift = TraitUnit(snapshot, TraitRules::Trait::Thrift);
    float wantShare = HasInterest(snapshot, TraitRules::Interest::Collecting) ? COLLECTOR_WANT_SHARE : 0.0f;
    if (thrift < 0.0f)
        wantShare += SPENDTHRIFT_WANT_SHARE * -thrift;
    float const e = rates.earnCopperPerMinute;
    float const horizon = list.horizonHours;
    std::array<bool, 3> nextSeen{};  // the lowest unknown rank of each kind is the one evaluated for buying
    bool reserved = false;
    for (RidingRank const& rank : RIDING_RANKS)
    {
        std::size_t const position = riding->Find(rank.spellId);
        if (position == TrainerList::NOT_FOUND || !Planner::HasSpellBit(snapshot.canLearnRidingSpells, position))
            continue;
        bool const known = Planner::HasSpellBit(snapshot.knownRidingSpells, position);
        bool const mounted = RankMounted(snapshot, rank);
        if (known && mounted)
            continue;
        TrainerSpell const& spell = riding->spells[position];
        RankValue value;
        value.rank = rank;
        value.position = position;
        value.known = known;
        value.training = known ? 0 : spell.moneyCost;
        value.reqLevel = spell.reqLevel;
        if (!mounted)
            PriceMount(index, snapshot, value);
        // A known rank whose mount no vendor sells for gold leaves nothing to buy
        if (known && !value.mountItem)
            continue;
        bool const skillMet = !spell.reqSkillLine || SkillValue(snapshot, spell.reqSkillLine) >= spell.reqSkillRank;
        value.eligible = spell.reqLevel <= snapshot.level && skillMet;
        if (rank.kind == RideKind::Ground)
            value.savedMinutes = rates.walkMinutesPerHour * (1.0f - ground / rank.speed);
        else if (rank.kind == RideKind::Air)
            value.savedMinutes = rates.flightMinutesPerHour * (1.0f - std::max(ground, air) / rank.speed);
        else if (air > 0.0f)
            value.savedMinutes = rates.northrendFlightMinutesPerHour * (1.0f - ground / air);
        value.savedMinutes = std::max(value.savedMinutes, 0.0f);
        if (rank.spellId == RIDING_RANKS.front().spellId && value.eligible)
        {
            list.gifted = std::min<std::uint64_t>({snapshot.mountGold, snapshot.money, value.Price()});
            std::uint64_t const own = snapshot.money - list.gifted;
            free = (own > kept ? own - kept : 0) + list.gifted;
        }
        bool const gifted = list.gifted && rank.spellId == RIDING_RANKS.front().spellId;
        value.savings = free;
        value.worth = value.savedMinutes * e * horizon;
        value.want = wantShare * static_cast<float>(free);
        // It wanted the rank when it was given the gold
        bool const worthIt = gifted || static_cast<float>(value.Price()) <= value.worth;
        bool const wanted = gifted || static_cast<float>(value.Price()) <= value.worth + value.want;
        // The purchase leaves the scaled reserve with this rank in it: a frugal bot never buys and falls short at once.
        // A gifted rank is bought once the purse pays it: guildmates give what is missing to its price and no more, so
        // a fare or new wear on the way would else stop it
        bool const affordable =
            gifted ? value.Price() <= snapshot.money
                   : value.Price() <= free && Scaled(list, nearer + spent + value.Price()) <= snapshot.money;
        std::size_t const kind = static_cast<std::size_t>(rank.kind);
        bool const next = !nextSeen[kind];
        nextSeen[kind] = true;
        value.wanted = wanted;
        value.affordable = affordable;
        value.bought = next && value.eligible && wanted && affordable;
        if (value.bought)
        {
            free -= std::min(free, value.Price());  // two ranks bought at once share the budget
            spent += value.Price();
            Need need;
            need.order = NeedOrder::Riding;
            need.kind = UpkeepKind::Riding;
            need.copper = value.Price();
            need.due = true;
            need.units = 1;
            need.item = rank.spellId;
            need.vendor = value.mountVendor;
            need.trainer =
                known ? 0 : TrainerFor(index, Planner::TrainerKind::Mount, riding->requirement, rank.spellId);
            need.without = "walks the long legs";
            list.needs.push_back(need);
        }
        if (gifted)
            list.heldForRiding = value.bought ? value.Price() : list.gifted;
        // Within reach: the lowest such rank, when its worth alone pays for it
        if (next && !reserved && worthIt && snapshot.level + RIDING_REACH_LEVELS >= spell.reqLevel && skillMet)
        {
            list.reserveRiding = value.Price();
            reserved = true;
            value.reserved = true;
        }
        list.ranks.push_back(value);
    }
}

// The repair need's level by the wear alone (§3.5, NQ29): blocking with a broken piece, pressing below
// REPAIR_DUE_PERCENT durability of the most worn one, wanted below REPAIR_WANTED_PERCENT
constexpr NeedLevel RepairWear(std::uint8_t brokenItems, std::uint8_t lowestDurabilityPercent)
{
    if (brokenItems > 0)
        return NeedLevel::Blocking;
    if (lowestDurabilityPercent < REPAIR_DUE_PERCENT)
        return NeedLevel::Pressing;
    return lowestDurabilityPercent < REPAIR_WANTED_PERCENT ? NeedLevel::Wanted : NeedLevel::None;
}

// The repair need's level: its wear's while the bot's gold pays at least one worn item, else none. Repair is first in
// Fund's order, so it gets all the gold; Player::DurabilityRepair repairs an item only when the gold pays it whole, so
// gold below the cheapest worn item would buy a stop for nothing. After the visit every item left worn costs more than
// the gold left, so the need does not send the bot again
constexpr NeedLevel RepairLevel(std::uint8_t brokenItems, std::uint8_t lowestDurabilityPercent,
                                std::uint64_t cheapestItemCopper, std::uint64_t money)
{
    return cheapestItemCopper > 0 && money >= cheapestItemCopper ? RepairWear(brokenItems, lowestDurabilityPercent)
                                                                 : NeedLevel::None;
}

// Training's level (NQ29, NQ.20): none unless the funded gold pays the cheapest waiting spell that needs no other
// waiting one (as RepairLevel; the core's trainer path sells a spell for its whole price, and refuses a rank before its
// prerequisite, so a cheap rank behind a dearer one does not count). After the visit every spell left that can be
// bought costs more than the gold left, so the rule does not send the bot again. A reputation discount only makes the
// spells cheaper. Wanted with one ability waiting (it rides on a stop in a town with the trainer); pressing when it
// presses (TrainingPresses): a trip of its own at the next checkpoint, however far; never blocking
constexpr NeedLevel TrainingLevel(Need const& need)
{
    if (need.kind != UpkeepKind::TrainerSpell || !need.units || !need.cheapest || need.funded < need.cheapest)
        return NeedLevel::None;
    return TrainingPresses(need) ? NeedLevel::Pressing : NeedLevel::Wanted;
}

// The riding need makes an errand worth a trip of its own only when its funded share pays it whole (the rank and its
// mount, or the mount alone). The purchase is judged against the thrift-scaled reserve, Fund pays the unscaled needs
// before riding, so a spendthrift's rank can show BUY with a funded share below its price; the trainer and the vendor
// refuse that, the gold does not change, and the trip would repeat. The visit's reputation price is never above copper
constexpr bool RidingErrandDue(Need const& need)
{
    return need.kind == UpkeepKind::Riding && need.due && need.copper > 0 && need.funded >= need.copper;
}

// The pet need (§3.11, WU21b): a hunter of PET_MIN_LEVEL or above that knows Tame Beast and has no pet (a dismissed
// or dead one counts as a pet: the core's Tame Beast tames nothing then) wants the nearest spawn of a wanted family at
// or below its level on its map. Due at once, price 0 (taming costs nothing). A wanted family, for now (WU21b's brief,
// Unclear 1): any tameable one, an exotic one only with Beast Mastery's aura (the core refuses it otherwise); WU21c's
// wanted-family list by spec replaces WantedBeast. Without a spawn on the map the need stays, no trip (the bot plays
// on)
constexpr std::uint32_t SPELL_TAME_BEAST = 1515;
constexpr std::uint8_t PET_MIN_LEVEL = 10;    // Tame Beast and pets from 10 (the class quest)
constexpr std::uint8_t PET_CLASS_HUNTER = 3;  // the core's CLASS_HUNTER

constexpr bool WantedBeast(TameableSpawn const& spawn, std::uint8_t level, bool tamesExotic)
{
    return spawn.maxLevel <= level && (!spawn.exotic || tamesExotic);
}

// The families a hunter wants as its pet (§3.11, WU21c), by spec as the core marks it: Beast Mastery's talent (its
// aura, Player::CanTameExoticPets) opens the exotic families, and a Beast Mastery hunter wants one of them; a hunter of
// another spec wants any family it can tame, so it never swaps. A pet of an unknown family (0) is wanted. The list is
// data (the core's CreatureFamily numbers)
constexpr std::array<std::uint8_t, 7> BEAST_MASTERY_FAMILIES = {38 /*chimaera*/,
                                                                39 /*devilsaur*/,
                                                                41 /*silithid*/,
                                                                42 /*worm*/,
                                                                43 /*rhino*/,
                                                                45 /*core hound*/,
                                                                46 /*spirit beast*/};

constexpr bool WantedFamily(std::uint8_t family, bool tamesExotic)
{
    if (!tamesExotic || !family)
        return true;
    for (std::uint8_t const wanted : BEAST_MASTERY_FAMILIES)
        if (wanted == family)
            return true;
    return false;
}

// The nearest wanted spawn on the snapshot's map, or none; familyRule: only the families WantedFamily names (the swap)
inline TameableSpawn const* NearestBeast(UpkeepIndex const& index, Snapshot const& snapshot, bool familyRule = false)
{
    TameableSpawn const* nearest = nullptr;
    float best = std::numeric_limits<float>::max();
    auto const [first, last] = index.TameableOn(snapshot.position.map);
    for (auto it = first; it != last; ++it)
    {
        if (!WantedBeast(*it, snapshot.level, snapshot.tamesExotic) ||
            (familyRule && !WantedFamily(it->family, snapshot.tamesExotic)))
            continue;
        float const dx = it->x - snapshot.position.x;
        float const dy = it->y - snapshot.position.y;
        float const dz = it->z - snapshot.position.z;
        float const yards = dx * dx + dy * dy + dz * dz;
        if (yards < best)
        {
            best = yards;
            nearest = &*it;
        }
    }
    return nearest;
}

// The swap form (WU21c): a hunter whose pet is of no wanted family stores it at a stable master and tames a wanted
// beast. Only with a wanted spawn on the map (else the hunter keeps its pet: it never stands without one for a beast
// it cannot reach; a spawn beyond the tame's walk limit is refused too_far by the trip, WorldTravel::PlanTrip) and a
// slot for the old pet: an empty bought one (copper 0) or the next one to buy (copper its
// price, due only when the gold above the reserve pays it: PetSwapPayable, read once the reserve is known). With every
// slot full the hunter keeps its pet
inline void AddPet(NeedList& list, UpkeepIndex const& index, Snapshot const& snapshot)
{
    if (snapshot.cls != PET_CLASS_HUNTER || snapshot.level < PET_MIN_LEVEL || !snapshot.knowsTameBeast)
        return;

    bool const swap = snapshot.hasPet;
    if (swap &&
        (WantedFamily(snapshot.petFamily, snapshot.tamesExotic) || (!snapshot.stableFree && !snapshot.stableSlotPrice)))
        return;
    TameableSpawn const* beast = NearestBeast(index, snapshot, swap);
    if (swap && !beast)
        return;

    Need need;
    need.order = NeedOrder::Pet;
    need.kind = UpkeepKind::Pet;
    need.units = 1;
    need.item = SPELL_TAME_BEAST;
    need.swap = swap;
    need.copper = swap && !snapshot.stableFree ? snapshot.stableSlotPrice : 0;
    need.without = swap ? "keeps the wrong pet" : "no pet";
    if (beast)
    {
        need.due = true;
        need.beast = beast->entry;
        need.beastFamily = beast->family;
        need.beastLevel = beast->maxLevel;
        need.beastAt = {beast->map, beast->x, beast->y, beast->z};
    }
    list.needs.push_back(need);
}

// A slot is bought only from the gold above the reserve (WU.16 point 7); an empty bought slot costs nothing
constexpr bool PetSwapPayable(std::uint64_t money, std::uint64_t reserve, std::uint64_t price)
{
    return !price || (money > reserve && money - reserve >= price);
}

// At the stable master the pet must be out and alive: a trip arrives mounted, and the core brings the pet back after
// the dismount (a DB load); the visit waits this long for it, then gives the swap up (the hunter keeps its pet)
constexpr std::uint32_t STABLE_PET_WAIT_MS = 10 * 1000;

// The pet need makes a trip of its own when it names a spawn: the tame's (price 0) or the swap's that the gold above
// the reserve pays (ComputeNeeds clears due otherwise)
constexpr bool PetErrandDue(Need const& need) { return need.kind == UpkeepKind::Pet && need.due && need.beast; }

// The tame at the beast's spawn (§3.11, WU21b-2): the hunter casts Tame Beast from TAME_CAST_YARDS and channels while
// the beast fights it; below TAME_BREAK_OFF_HEALTH_PCT it breaks the channel off and fights the beast. A new try waits
// until the health is back to TAME_START_HEALTH_PCT, for TAME_REST_MS at most (a bot never stalls), and a stop casts
// TAME_MAX_TRIES times at most; then it is given up and the need plans a new trip after the failed errand's pause
// (GoalApply::ErrandWaits). Tuning values, read from the nights
constexpr float TAME_CAST_YARDS = 20.0f;
constexpr float TAME_BREAK_OFF_HEALTH_PCT = 35.0f;
constexpr float TAME_START_HEALTH_PCT = 60.0f;
constexpr std::uint32_t TAME_REST_MS = 60 * 1000;
constexpr std::uint8_t TAME_MAX_TRIES = 3;
// A pick that gets no cast within this time (the walk to the beast, the dismount) gives the stop up: every wait ends
constexpr std::uint32_t TAME_REACH_MS = 60 * 1000;
// The reach bound's start (0 = not started): the first tick past the stop's rest starts it (the arrival, a channel's
// end, any fight at the stop (a clear's, an attacker's), a respawn wait reset it to 0), and a new pick of a beast
// keeps it (WU21e run 2: re-picks of
// wandering Frostwing Chimaeras restarted it, the chase on the Isle of Spears cliffs never ended)
constexpr std::uint32_t TameReachStartMs(std::uint32_t startMs, std::uint32_t nowMs)
{
    return startMs ? startMs : nowMs;
}
// The stop looks for a beast as far as a player sees one on a continent (Visibility.Distance.Continents' default): a
// hunter arrives up to 30 yards short of the spawn, and when another hunter or a fight took the beasts there, the next
// spawns of the entry stand 70-100 yards on (WU21b-4: Borean wolves 25675, the nearest left 92 yards from the bot)
constexpr float TAME_SEARCH_YARDS = 100.0f;

constexpr bool TameBreaksOff(float healthPct) { return healthPct < TAME_BREAK_OFF_HEALTH_PCT; }

enum class TameNext : std::uint8_t
{
    Cast,
    Rest,
    GiveUp
};

// The step at the stop before a cast: the casts made there, the bot's health and the ms since the bot arrived or its
// last channel ended
constexpr TameNext TameNextStep(std::uint8_t tries, float healthPct, std::uint32_t sinceMs)
{
    if (tries >= TAME_MAX_TRIES)
        return TameNext::GiveUp;
    if (healthPct < TAME_START_HEALTH_PCT && sinceMs < TAME_REST_MS)
        return TameNext::Rest;
    return TameNext::Cast;
}

// A channel the beast broke while its fight goes on (its stun or knockback: Swoop, Wing Buffet; damage only pushes a
// channel back) is cast again at once on the same beast, as a player tames: the ability is spent for a while (once
// per fight, or on a timer longer than the channel). Only with tries left and the start health, and within
// TAME_RECAST_MS of the channel's end (the stun, the fall of a knockback); else the bot fights the beast and the
// stop's rest and next try follow
constexpr std::uint32_t TAME_RECAST_MS = 6 * 1000;

constexpr bool TameRecastsInFight(std::uint8_t tries, float healthPct, std::uint32_t sinceEndMs)
{
    return tries < TAME_MAX_TRIES && healthPct >= TAME_START_HEALTH_PCT && sinceEndMs <= TAME_RECAST_MS;
}

// A cast the core refuses (economy-3 EF6a). The questions of the core's own checks in their order: first the target
// (result BAD_TARGETS), then the script of Tame Beast (ALREADY_HAVE_SUMMON, DONT_REPORT). Any other result (a move, the
// global cooldown, reach, sight, mana) is a state that passes
enum class TameWhy : std::uint8_t
{
    None,          // no refusal yet
    Passing,       // another result, or one that no question below explains
    Hidden,        // the bot does not see the beast
    Unattackable,  // friendly, protected or evading
    Target,        // a bad target for another cause
    Level,
    Exotic,
    Untameable,
    Pet,        // the hunter's pet, out or put away for a ride
    StoredPet,  // the hunter's dismissed pet
    Charm,      // the hunter holds another creature: a taming quest's beast, for up to 15 minutes
    Owned
};

enum class TameResult : std::uint8_t
{
    Other,
    BadTarget,
    Script
};

struct TameAsk
{
    TameResult result{TameResult::Other};
    bool seen{true};
    bool attackable{true};
    std::uint8_t beastLevel{1};
    std::uint8_t botLevel{1};
    bool exotic{false};
    bool tamesExotic{false};
    bool tameable{true};
    bool pet{false};
    bool storedPet{false};
    bool charm{false};
    bool owned{false};
};

constexpr TameWhy TameWhyOf(TameAsk const& ask)
{
    if (ask.result == TameResult::BadTarget)
        return !ask.seen ? TameWhy::Hidden : (!ask.attackable ? TameWhy::Unattackable : TameWhy::Target);
    if (ask.result != TameResult::Script)
        return TameWhy::Passing;
    if (ask.beastLevel > ask.botLevel)
        return TameWhy::Level;
    if (ask.exotic && !ask.tamesExotic)
        return TameWhy::Exotic;
    if (!ask.tameable)
        return TameWhy::Untameable;
    if (ask.pet)
        return TameWhy::Pet;
    if (ask.storedPet)
        return TameWhy::StoredPet;
    if (ask.charm)
        return TameWhy::Charm;
    return ask.owned ? TameWhy::Owned : TameWhy::Passing;
}

// The word of the row tame/refused:<word>
constexpr char const* TameWhyWord(TameWhy why)
{
    switch (why)
    {
        case TameWhy::Hidden:
            return "refused:hidden";
        case TameWhy::Unattackable:
            return "refused:unattackable";
        case TameWhy::Target:
            return "refused:target";
        case TameWhy::Level:
            return "refused:level";
        case TameWhy::Exotic:
            return "refused:exotic";
        case TameWhy::Untameable:
            return "refused:untameable";
        case TameWhy::Pet:
            return "refused:pet";
        case TameWhy::StoredPet:
            return "refused:stored_pet";
        case TameWhy::Charm:
            return "refused:charm";
        case TameWhy::Owned:
            return "refused:owned";
        case TameWhy::None:
        case TameWhy::Passing:
            break;
    }
    return "refused:passing";
}

enum class TameRefused : std::uint8_t
{
    Again,         // the reason can pass: the same beast again, until TAME_REACH_MS
    AnotherBeast,  // the reason holds for this beast
    End            // the reason holds for the hunter: the stop's tame ends
};

constexpr TameRefused TameAfterRefusal(TameWhy why)
{
    switch (why)
    {
        case TameWhy::Hidden:
        case TameWhy::Unattackable:
        case TameWhy::Target:
        case TameWhy::Level:
        case TameWhy::Exotic:
        case TameWhy::Untameable:
        case TameWhy::Owned:
            return TameRefused::AnotherBeast;
        case TameWhy::Pet:
        case TameWhy::StoredPet:
            return TameRefused::End;
        case TameWhy::None:
        case TameWhy::Passing:
        case TameWhy::Charm:  // the caller lets a quest's beast go
            break;
    }
    return TameRefused::Again;
}

// A beast whose own spells break the channel is no tame target (WU.4; WU21b-2 round 4: the Bonestripper Buzzard's
// Swoop stuns every 10 s, so the 20 s channel never ends): a spell effect that knocks back or interrupts a cast, or
// an aura that stuns, fears, confuses or silences. One rule over the beast's spells (its creature_template_spell
// spells and its SmartAI's casts, Planner::BreaksTameChannel), read where the index gathers the tameable spawns and
// where the stop searches for a beast. The core's numbers (SharedDefines.h SpellEffects, SpellAuraDefines.h AuraType;
// PlannerUpkeep.cpp asserts them)
constexpr std::uint32_t EFFECT_INTERRUPT_CAST = 68;
constexpr std::uint32_t EFFECT_KNOCK_BACK = 98;
constexpr std::uint32_t EFFECT_KNOCK_BACK_DEST = 144;
constexpr std::uint32_t AURA_MOD_CONFUSE = 5;
constexpr std::uint32_t AURA_MOD_FEAR = 7;
constexpr std::uint32_t AURA_MOD_STUN = 12;
constexpr std::uint32_t AURA_MOD_SILENCE = 27;

constexpr bool BreaksTameChannel(std::uint32_t effect, std::uint32_t aura)
{
    return effect == EFFECT_INTERRUPT_CAST || effect == EFFECT_KNOCK_BACK || effect == EFFECT_KNOCK_BACK_DEST ||
           aura == AURA_MOD_CONFUSE || aura == AURA_MOD_FEAR || aura == AURA_MOD_STUN || aura == AURA_MOD_SILENCE;
}

// A tame target has TAME_MIN_SPAWNS spawns at least (WU21b-2 round 5): a single named spawn (Ripp 19458, Aspatha
// 25498) is gone for its respawn once one hunter tames or kills it (its pack fights every bot that arrives), and the
// next hunter the need sends finds none at the stop; of an entry with several spawns the stop takes the next one
constexpr std::uint32_t TAME_MIN_SPAWNS = 2;

constexpr bool TameTargetSpawns(std::uint32_t spawns) { return spawns >= TAME_MIN_SPAWNS; }

// A patrolling spawn is no tame target (WU.23; WU21d: the Vilewing Chimaera's five spawns walk waypoint paths and the
// stop found none to cast at): the index counts and places only standing spawns, and the stop's search skips a
// patrolling beast. The core's MovementGeneratorType WAYPOINT_MOTION_TYPE (PlannerUpkeep.cpp asserts it)
constexpr std::uint8_t MOVEMENT_WAYPOINT = 2;

// A spawn in a place the server's tier keeps closed is no tame target (GP43), by the one rule of every place a bot may
// choose (LockSet::PlaceOpen); asked before the spawns are counted, so only open spawns make a target. zoneOf is asked
// only on a map with a closed zone. The empty set keeps every spawn
template <class ZoneOf>
bool TameSpawnOpen(Planner::TameableSpawn const& spawn, ContentLocks::LockSet const& locks, ZoneOf const& zoneOf)
{
    std::uint32_t const zone = locks.HasClosedZones(spawn.map) ? zoneOf(spawn) : 0;
    return locks.PlaceOpen(spawn.map, zone, spawn.x, spawn.y);
}

constexpr bool TameSpawnStands(std::uint8_t movementType) { return movementType != MOVEMENT_WAYPOINT; }

// The tame's site (WU.23): before the 20 s channel the hunter looks at the creatures that would join its fight. A
// creature is a threat when it answers the beast's call for help (Awareness::JoinersIn: the engine's calls and the
// beast's formation, CN23b; or beside the beast's run to the hunter), when it is hostile and its aggro reach covers the
// hunter's spot, or when it fights the hunter already (WU21e run 1: a cast amid a clear's fight lost its beast to that
// fight). TAME_SITE_MARGIN_YARDS covers where the hunter stands at the cast; TAME_SITE_YARDS is the search around it
// (the widest aggro reach and the margin)
constexpr float TAME_SITE_MARGIN_YARDS = 5.0f;
constexpr float TAME_SITE_YARDS = 50.0f;

// The threats of a site the hunter's picture does not show whole: the pick takes such a beast last, and the site is
// read again before the cast
constexpr std::uint32_t TAME_SITE_UNSEEN = std::numeric_limits<std::uint32_t>::max();

// The stop's pick among the beasts it may tame (WU.23): the fewest threats first (an edge member of a pack, a beast
// away from hostiles: the hunter goes where nothing joins, and a second hunter at the pack takes another member), then
// one of the stop's entry (the planned spawn), then the nearest
struct TamePick
{
    std::uint32_t threats{0};
    bool otherEntry{false};
    float yards{0.0f};
};

constexpr bool TameBetter(TamePick const& a, TamePick const& b)
{
    if (a.threats != b.threats)
        return a.threats < b.threats;
    if (a.otherEntry != b.otherEntry)
        return !a.otherEntry;
    return a.yards < b.yards;
}

// At the cast the site is read again from the hunter's spot: with no threat it casts, else it fights the nearest
// threat first (an ordinary fight clears it) and looks again, TAME_MAX_CLEARS times at most; a site that stays busy
// gives the stop up (the need plans a new trip after the missed goal's wait)
constexpr std::uint8_t TAME_MAX_CLEARS = 4;

enum class TameSite : std::uint8_t
{
    Cast,
    Clear,
    GiveUp
};

constexpr TameSite TameSiteNext(std::uint32_t threats, std::uint8_t clears)
{
    if (!threats)
        return TameSite::Cast;
    return clears < TAME_MAX_CLEARS ? TameSite::Clear : TameSite::GiveUp;
}

// No beast to tame at the stop (WU.23): the hunter waits for the soonest respawn of a standing spawn of the stop's
// entry near it, read from the spawn's own respawn time, when the wait fits its budget, counted from the stop's first
// wait (every wait ends): a hunter that wants one beast (the stable swap's family, an exotic) waits up to
// TAME_WAIT_WANTED_MS, one that needs any pet TAME_WAIT_ANY_MS (the world's common respawn of 5 min: WU21e run 1, a
// second hunter at the Hellfire worgs gave up and tamed one at its next trip 6 min later); else it takes another
// target at the need's next trip
constexpr std::uint32_t TAME_WAIT_ANY_MS = 5 * 60 * 1000;
constexpr std::uint32_t TAME_WAIT_WANTED_MS = 15 * 60 * 1000;
constexpr std::uint32_t TAME_RESPAWN_GRACE_MS = 5 * 1000;  // the beast shows after its grid's next update

// The ms to wait from now (0 = no wait): respawnInMs the soonest respawn, waitedMs since the stop's first wait
constexpr std::uint32_t TameWaitMs(std::uint32_t respawnInMs, std::uint32_t waitedMs, bool wanted)
{
    std::uint32_t const budget = wanted ? TAME_WAIT_WANTED_MS : TAME_WAIT_ANY_MS;
    if (respawnInMs > budget || waitedMs > budget)
        return 0;
    std::uint32_t const wait = respawnInMs + TAME_RESPAWN_GRACE_MS;
    return waitedMs + wait <= budget + TAME_RESPAWN_GRACE_MS ? wait : 0;
}

// When the next beast of the stop's entry near the hunter is free to tame, in seconds from now, folded over what the
// wait reads (WU21f): a beast in another's fight at once (the fight ends in its death, its reset or another hunter's
// tame, then the wait reads again), a corpse or a spawn the core removed after its corpse at its respawn time (the
// core's spawn-group respawn mode keeps no creature until the respawn, only the map's record: lab7 at 2000 bots, the
// Mulgore plainstriders all killed, no wait armed). TAME_FREE_NONE: nothing near will be free
constexpr std::uint32_t TAME_FREE_NONE = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint32_t TameFreeInS(std::uint32_t soonestS, bool othersFight, std::int64_t respawnAt, std::int64_t now)
{
    std::uint32_t const eachS =
        othersFight || respawnAt <= now
            ? 0
            : static_cast<std::uint32_t>(std::min<std::int64_t>(respawnAt - now, TAME_FREE_NONE - 1));
    return std::min(soonestS, eachS);
}

// A weapon skill makes a trip of its own once its funded gold pays its price (WU15a); a bot without the gold keeps
// playing, the need stays. The visit's reputation price is never above copper
constexpr bool WeaponErrandDue(Need const& need)
{
    return need.kind == UpkeepKind::WeaponSkill && need.due && need.copper > 0 && need.funded >= need.copper;
}

// A profession's learn or rank makes a trip of its own once its funded gold pays the price (WR4b runs the visit). A
// tool is a stock need (WR5b): StockPayable decides, the shop errand buys it
constexpr bool ProfessionErrandDue(Need const& need)
{
    return need.kind == UpkeepKind::Profession && need.step != ProfessionStep::Tool && need.due && need.trainer &&
           need.copper > 0 && need.funded >= need.copper;
}

// The game's price of a trainer spell for a bot whose reputation gives this price factor (Trainer::TeachSpell:
// int32(MoneyCost * reputationDiscount))
constexpr std::uint32_t TrainerPrice(std::uint32_t moneyCost, float discount)
{
    return static_cast<std::uint32_t>(static_cast<float>(moneyCost) * discount);
}

// What a trainer visit learns: the positions, in the order they are taught, and the gold they cost
struct TrainingBuy
{
    std::vector<std::size_t> positions;
    std::uint64_t total{0};
};

// The spells a visit buys (§3.7): of the learnable class spells up to the bot's level, in level order (stable by list
// position), each one the gold left pays, at the game's price. A spell the gold does not pay is skipped and the cheaper
// later ones are still bought; it stays a need. A spell whose required ability on the list is learnable but was not
// bought is skipped too (the core's trainer refuses it)
inline TrainingBuy TrainingPurchase(TrainerList const& list, std::vector<std::size_t> const& learnable,
                                    std::uint32_t level, std::uint64_t money, float discount)
{
    std::vector<std::size_t> order;
    for (std::size_t const position : learnable)
        if (position < list.spells.size() && list.spells[position].reqLevel <= level)
            order.push_back(position);
    std::stable_sort(order.begin(), order.end(), [&list](std::size_t a, std::size_t b)
                     { return list.spells[a].reqLevel < list.spells[b].reqLevel; });

    TrainingBuy buy;
    std::vector<std::uint64_t> bought(Planner::SpellBits(list.spells.size()).size(), 0);
    for (std::size_t const position : order)
    {
        TrainerSpell const& spell = list.spells[position];
        std::uint64_t const price = TrainerPrice(spell.moneyCost, discount);
        if (price > money - buy.total)
            continue;

        bool chained = true;
        for (std::uint32_t const ability : spell.Required())
        {
            if (!ability)
                continue;
            std::size_t const found = list.Find(ability);
            std::size_t const onClass = found != TrainerList::NOT_FOUND ? found : list.Teacher(ability);
            if (onClass != TrainerList::NOT_FOUND &&
                std::find(learnable.begin(), learnable.end(), onClass) != learnable.end() &&
                !Planner::HasSpellBit(bought, onClass))
                chained = false;
        }
        if (!chained)
            continue;

        Planner::SetSpellBit(bought, position);
        buy.positions.push_back(position);
        buy.total += price;
    }
    return buy;
}

// The buy list's lines (auction house WA4a, NeedRates::marketWants), one need each. Like the use items: never due,
// never in the reserve or the shortfall; Fund pays them after every other need and only from the gold above the
// reserve the use items leave, so a purchase never takes what upkeep or a use item needs
inline void AddMarketNeeds(NeedList& list, NeedRates const& rates)
{
    for (MarketWant const& want : rates.marketWants)
    {
        if (!want.item || !want.units || !want.copper)
            continue;
        Need need;
        need.order = NeedOrder::Market;
        need.kind = UpkeepKind::Gold;
        need.units = want.units;
        need.copper = want.copper;
        need.item = want.item;
        need.without = "goes without it";
        list.needs.push_back(need);
    }
}

// The PvP picks (loadouts WLO6a, NeedRates::pvpWants), one need each: never in the reserve or the shortfall, funded
// after the market from the gold above the reserve. The vendor decides whether it is worth a trip of its own: with a
// known vendor the need is due (PvpErrandDue), without one it joins a trip that passes
inline void AddPvpGearNeeds(NeedList& list, NeedRates const& rates)
{
    for (PvpWant const& want : rates.pvpWants)
    {
        if (!want.item)
            continue;
        Need need;
        need.order = NeedOrder::PvpGear;
        need.kind = UpkeepKind::Gold;
        need.units = 1;
        need.copper = want.copper;
        need.item = want.item;
        need.vendor = want.vendor;
        need.honor = want.honor;
        need.arenaPoints = want.arenaPoints;
        need.marks = want.marks;
        need.gearSlot = want.slot;
        need.gain = want.gain;
        need.due = want.vendor != 0;
        need.without = "keeps its gear";
        list.needs.push_back(need);
    }
}

// A PvP purchase worth a trip of its own: a known vendor and its gold funded whole (the currencies are held)
constexpr bool PvpErrandDue(Need const& need)
{
    return need.order == NeedOrder::PvpGear && need.due && need.vendor && need.funded >= need.copper;
}

// A share buys something of its need (PN32): class training the cheapest waiting spell, a weapon skill its whole
// price; the other needs buy what a share pays (a repair in part, stocks by the lot; their stops judge the rest)
inline bool ShareBuys(Need const& need, std::uint64_t share)
{
    if (need.kind == UpkeepKind::TrainerSpell)
        return share >= need.cheapest;
    if (need.kind == UpkeepKind::WeaponSkill)
        return share >= need.copper;
    return true;
}

// Short gold is spent in the fixed order (PN.34: repair, class training, the weapon skills, then the vendor buys from
// what is left): each need takes what is left (a bot repairs what it can, learns what it can); a training or weapon
// share that buys nothing (ShareBuys) takes nothing, so it leaves the gold to the needs after it; the use items and the
// market's lines take only the gold above the reserve. Before them all, a gift for riding (NeedList::heldForRiding)
inline void Fund(NeedList& list)
{
    std::stable_sort(list.needs.begin(), list.needs.end(),
                     [](Need const& a, Need const& b) { return a.order < b.order; });
    std::uint64_t held = std::min(list.heldForRiding, list.money);
    std::uint64_t left = list.money - held;
    std::uint64_t above = list.money > list.reserve ? list.money - list.reserve : 0;
    for (Need& need : list.needs)
    {
        if (need.kind == UpkeepKind::Riding)
            left += std::exchange(held, 0);
        bool const aboveOnly =
            need.order == NeedOrder::Use || need.order == NeedOrder::Market || need.order == NeedOrder::PvpGear;
        std::uint64_t const share = std::min(need.copper, aboveOnly ? std::min(left, above) : left);
        need.funded = ShareBuys(need, share) ? share : 0;
        left -= need.funded;
        if (aboveOnly)
            above -= need.funded;
    }
}

// The trip's plan (PN32, PN.34): the bot knows its expenses ahead, so the trip's start funds its needs once (Fund) and
// every stop spends only what that gave its need, less what earlier stops paid for it. A need the plan did not fund
// (a spell waiting since a level-up on the way) gets nothing on this trip; a repair grown on the way still comes
// first. The plan ends with the trip
struct TripFund
{
    UpkeepKind kind{UpkeepKind::Repair};
    UpkeepStock stock{UpkeepStock::Count};
    std::uint8_t useSlot{0};
    std::uint32_t item{0};
    std::uint64_t copper{0};  // what is left of the plan's share
};

struct TripFunds
{
    std::vector<TripFund> funds;
};

// The need a plan's share belongs to: the class training and the pet one each, a consumable stock or use slot one
// each (its item is the offer the gold reaches, which may change on the way); a weapon skill, riding rank, profession
// step, tool, reagent or market line by its item
inline bool FundIsFor(TripFund const& fund, Need const& need)
{
    bool const byItem =
        need.kind != UpkeepKind::TrainerSpell && need.kind != UpkeepKind::Pet &&
        (need.stock == UpkeepStock::Count || need.stock == UpkeepStock::Tool || need.stock == UpkeepStock::Reagent);
    return fund.kind == need.kind && fund.stock == need.stock && fund.useSlot == need.useSlot &&
           (!byItem || fund.item == need.item);
}

// The plan's shares: each funded need but the repair, which the gold pays first at every stop
inline TripFunds PlanFunds(NeedList const& list)
{
    TripFunds plan;
    for (Need const& need : list.needs)
        if (need.order != NeedOrder::Repair && need.funded)
            plan.funds.push_back({need.kind, need.stock, need.useSlot, need.item, need.funded});
    return plan;
}

// A stop's funding (the list after Fund, in its order): the repair what the gold pays, every other need the least of
// its price, what is left of its share and the gold left, by ShareBuys as Fund does. The repair takes nothing of a
// gift for riding
inline void ApplyTripFunds(NeedList& list, TripFunds const& plan)
{
    std::uint64_t held = std::min(list.heldForRiding, list.money);
    std::uint64_t left = list.money - held;
    for (Need& need : list.needs)
    {
        if (need.kind == UpkeepKind::Riding)
            left += std::exchange(held, 0);
        std::uint64_t planned = need.copper;
        if (need.order != NeedOrder::Repair)
        {
            auto const fund = std::find_if(plan.funds.begin(), plan.funds.end(),
                                           [&need](TripFund const& each) { return FundIsFor(each, need); });
            planned = fund != plan.funds.end() ? fund->copper : 0;
        }
        std::uint64_t const share = std::min({need.copper, planned, left});
        need.funded = ShareBuys(need, share) ? share : 0;
        left -= need.funded;
    }
}

// Why a needs list makes the riding rank an errand or not (PV10), for the trip start's riding row and the riding
// trainer's skip row: the first riding need, else the lowest rank the bot lacks. Words: ride_due (funded whole, with
// its trainer), ride_mount (the rank is known, its mount is what is left), ride_no_trainer (funded whole, no trainer
// teaches the rank), ride_unfunded (bought, the list's funding pays less than its price; plain: what a plain Fund of
// the same list gives it, the trip's plan left out), ride_not_eligible (level or riding skill), ride_not_wanted (the
// price above worth and want), ride_unaffordable (wanted: the free gold or the scaled reserve refuses it), ride_had
// (no rank left to buy). numbers: the row's alternatives by word, at most four
struct RidingWhy
{
    char const* word{"ride_had"};
    Need const* need{nullptr};
    RankValue const* rank{nullptr};
    std::uint64_t price{0};
    std::uint64_t before{0};  // what the needs before the riding need were funded
    std::uint64_t plain{0};
    std::array<std::pair<char const*, float>, 4> numbers{};
    std::size_t count{0};

    void Add(char const* word, std::uint64_t copper) { numbers[count++] = {word, static_cast<float>(copper)}; }
};

// The riding need's funding by a plain Fund of a copy of the list (no trip's plan); 0 without a riding need
inline std::uint64_t PlainRidingFunded(NeedList list)
{
    Fund(list);
    for (Need const& need : list.needs)
        if (need.kind == UpkeepKind::Riding && need.due)
            return need.funded;
    return 0;
}

inline RidingWhy RidingReason(NeedList const& list)
{
    RidingWhy why;
    std::uint64_t before = 0;
    for (Need const& need : list.needs)
    {
        if (need.kind == UpkeepKind::Riding && need.due)
        {
            why.need = &need;
            break;
        }
        before += need.funded;
    }
    if (why.need)
    {
        Need const& need = *why.need;
        why.rank = RankOf(list, need.item);
        why.price = need.copper;
        if (!RidingErrandDue(need))
        {
            why.word = "ride_unfunded";
            why.before = before;
            why.plain = PlainRidingFunded(list);
            why.Add("funded", need.funded);
            why.Add("gold", list.money);
            why.Add("before", before);
            why.Add("plain", why.plain);
            return why;
        }
        why.word = need.trainer ? "ride_due" : why.rank && why.rank->known ? "ride_mount" : "ride_no_trainer";
        why.Add("funded", need.funded);
        why.Add("gold", list.money);
        return why;
    }
    if (list.ranks.empty())
    {
        why.Add("gold", list.money);
        return why;
    }
    RankValue const& rank = list.ranks.front();
    why.rank = &rank;
    why.price = rank.Price();
    if (!rank.eligible)
    {
        why.word = "ride_not_eligible";
        why.Add("req", rank.reqLevel);
        why.Add("gold", list.money);
    }
    else if (!rank.wanted)
    {
        why.word = "ride_not_wanted";
        why.Add("worth", static_cast<std::uint64_t>(rank.worth));
        why.Add("want", static_cast<std::uint64_t>(rank.want));
        why.Add("gold", list.money);
    }
    else
    {
        // Wanted and eligible but not bought: the free gold or the scaled reserve refuses it (a rank bought at once
        // writes its need, above)
        why.word = "ride_unaffordable";
        why.Add("gold", list.money);
        why.Add("reserve", list.reserve);
        why.Add("want", static_cast<std::uint64_t>(rank.want));
    }
    return why;
}

// What a stop paid for a need leaves its share
inline void SpendFund(TripFunds& plan, Need const& need, std::uint64_t paid)
{
    for (TripFund& fund : plan.funds)
        if (FundIsFor(fund, need))
        {
            fund.copper -= std::min(fund.copper, paid);
            return;
        }
}

// The copper the market leaves in the purse (auction house WA4b, PLAN 3.6), as Fund pays it: the market takes only
// what every need before it leaves and only the gold above the reserve the use items leave, so it keeps the larger of
// the two. A gift for riding stays kept while the bot saves the rest. A riding or training purchase beyond the reserve
// (a bot saving, a spendthrift's small reserve) stays kept
inline std::uint64_t MarketKept(NeedList const& list)
{
    std::uint64_t before = 0;
    std::uint64_t useFunded = 0;
    std::uint64_t riding = 0;
    for (Need const& need : list.needs)
    {
        if (need.order == NeedOrder::Market || need.order == NeedOrder::PvpGear)
            continue;
        before += need.funded;
        useFunded += need.order == NeedOrder::Use ? need.funded : 0;
        riding += need.kind == UpkeepKind::Riding ? need.funded : 0;
    }
    before += list.gifted > riding ? list.gifted - riding : 0;
    return std::max(list.reserve + useFunded, before);
}

// The needs list, the reserve and the shortfall
inline NeedList ComputeNeeds(Snapshot const& snapshot, UpkeepIndex const& index, NeedRates const& rates)
{
    NeedList list;
    list.money = snapshot.money;
    list.horizonHours = rates.ridingHorizonHours > 0.0f ? rates.ridingHorizonHours : RidingHorizonHours(snapshot.level);
    list.reserveScale = std::max(0.0f, 1.0f + THRIFT_RESERVE_SCALE * TraitUnit(snapshot, TraitRules::Trait::Thrift));

    if (snapshot.repairCost)
    {
        Need need;
        need.order = NeedOrder::Repair;
        need.kind = UpkeepKind::Repair;
        need.copper = snapshot.repairCost;
        need.due = RepairWear(snapshot.brokenItems, snapshot.lowestDurabilityPercent) >= NeedLevel::Pressing;
        need.units = 1;
        need.without = "fights with worn or broken gear";
        list.needs.push_back(need);
        list.reserveRepair = snapshot.repairCost;
    }
    for (UpkeepStock const kind : {UpkeepStock::Ammo, UpkeepStock::Food, UpkeepStock::Water, UpkeepStock::PetFood,
                                   UpkeepStock::Reagent, UpkeepStock::Poison})
        if (kind == UpkeepStock::Reagent)
            AddReagentNeeds(list, index, snapshot, false);
        else if (StockWant const& want = rates.stockWants[static_cast<std::size_t>(kind)]; want.answered)
            AddDemandStockNeed(list, index, snapshot, rates, want, kind);
        else
            AddStockNeed(list, index, snapshot, rates, kind);
    for (Need const& need : list.needs)
        if (need.order != NeedOrder::Repair)
            list.reserveStock += need.copper;
    AddTraining(list, index, snapshot, rates);
    AddWeaponSkills(list, index, snapshot);
    AddPet(list, index, snapshot);

    std::uint64_t const nearer = list.reserveRepair + list.reserveStock + list.reserveTraining;
    AddRiding(list, index, snapshot, rates, nearer);
    AddProfessions(list, index, snapshot, rates);
    list.reserve = ReserveFor(list, nearer + list.reserveRiding + list.reserveProfession);
    list.shortfall = list.reserve > list.money ? list.reserve - list.money : 0;
    for (Need& need : list.needs)
        if (need.kind == UpkeepKind::Pet && need.swap)
            need.due = need.due && PetSwapPayable(list.money, list.reserve, need.copper);
    AddReagentNeeds(list, index, snapshot, true);
    AddUseNeeds(list, index, snapshot, rates);
    AddMarketNeeds(list, rates);
    AddPvpGearNeeds(list, rates);
    for (Need& need : list.needs)
        need.refused = need.stock != UpkeepStock::Count && (snapshot.refusedStock & Planner::StockBit(need.stock)) != 0;
    Fund(list);
    return list;
}

inline std::string Money(std::uint64_t copper)
{
    std::string text;
    if (copper >= COPPER_PER_GOLD)
        text += std::to_string(copper / COPPER_PER_GOLD) + "g ";
    if (copper >= COPPER_PER_SILVER)
        text += std::to_string(copper / COPPER_PER_SILVER % COPPER_PER_SILVER) + "s ";
    return text + std::to_string(copper % COPPER_PER_SILVER) + "c";
}

inline char const* OrderWord(NeedOrder order)
{
    constexpr std::array<char const*, 11> WORDS = {"repair",     "training", "ammo",    "food and water",
                                                   "reagents",   "riding",   "pet",     "use",
                                                   "profession", "market",   "pvp gear"};
    return WORDS[static_cast<std::size_t>(order)];
}

inline std::string Describe(Need const& need)
{
    std::string text = OrderWord(need.order);
    if (need.stock != UpkeepStock::Count)
        text +=
            std::string(" (") + std::string(Planner::UPKEEP_STOCK_NAMES[static_cast<std::size_t>(need.stock)]) + ")";
    text += ": " + Money(need.copper) + ", funded " + Money(need.funded) + (need.due ? ", due" : ", when passing");
    if (need.units)
        text += ", " + std::to_string(need.units) + (need.order == NeedOrder::Training ? " spells" : " units");
    if (need.item)
        text += ", item/spell " + std::to_string(need.item);
    if (!NamesItems(need.stock) && need.stock != UpkeepStock::Reagent && !need.useItems.empty())
        for (std::size_t i = 0; i < need.useItems.size(); ++i)
            text += std::string(i ? ", " : ", demand's items ") + std::to_string(need.useItems[i]) + " x" +
                    std::to_string(i < need.useUnits.size() ? need.useUnits[i] : need.units);
    if (need.vendor)
        text += ", vendor " + std::to_string(need.vendor);
    if (need.order == NeedOrder::PvpGear)
        text += ", honor " + std::to_string(need.honor) + ", ap " + std::to_string(need.arenaPoints) + ", marks " +
                std::to_string(need.marks) + ", slot " + std::to_string(need.gearSlot) + ", gain " +
                std::to_string(need.gain);
    if (need.trainer)
        text += ", trainer " + std::to_string(need.trainer);
    if (need.order == NeedOrder::Training)
        text += ", " + std::to_string(need.levelsBehind) + " levels behind";
    if (need.order == NeedOrder::Profession)
        text += std::string(", ") +
                (need.step == ProfessionStep::Learn    ? "learn"
                 : need.step == ProfessionStep::Rank   ? "rank"
                 : need.step == ProfessionStep::Recipe ? "recipe"
                                                       : "tool") +
                " of skill " + std::to_string(need.skill);
    if (need.kind == UpkeepKind::Pet)
        text += need.beast
                    ? ", beast " + std::to_string(need.beast) + " family " + std::to_string(need.beastFamily) +
                          " level " + std::to_string(need.beastLevel) + " at map " + std::to_string(need.beastAt.map) +
                          " " + std::to_string(need.beastAt.x) + " " + std::to_string(need.beastAt.y)
                    : ", no tameable beast on the map";
    if (need.swap)
        text += ", the old pet into the stable first (slot " + Money(need.copper) + ")";
    return text + "; without: " + need.without;
}

inline std::string Describe(RankValue const& value)
{
    return std::string(value.rank.name) + ": price " + Money(value.Price()) + " (training " + Money(value.training) +
           ", mount " + Money(value.mount) + (value.currencyMounts ? ", currency mounts skipped" : "") + "), level " +
           std::to_string(value.reqLevel) + (value.known ? " (known, mount missing)" : "") +
           (value.eligible ? "" : " (not yet)") + ", saves " + std::to_string(value.savedMinutes) + " min/h, worth " +
           Money(static_cast<std::uint64_t>(value.worth)) + ", want " + Money(static_cast<std::uint64_t>(value.want)) +
           (value.reserved ? ", reserved" : "") + (value.bought ? ": BUY" : ": wait");
}

// The stock errand (WU6, §3.6): a consumable stock below a quarter of its target makes an errand worth a trip of its
// own when the gold Fund gives it pays at least one lot; else the trip would buy nothing (as RepairLevel)
inline bool StockPayable(Need const& need)
{
    return need.stock != UpkeepStock::Count && !need.refused && need.lotPrice > 0 && need.funded >= need.lotPrice;
}

// A trip's stop buys something for the need (PN32, PN.34): class training the cheapest waiting spell (TrainingLevel),
// a stock a lot (StockPayable), any other need its whole price (a tame's is 0). The trip leaves off a stop whose need's
// share buys nothing; the repair follows its wear (RepairLevel)
inline bool StopBuys(Need const& need)
{
    if (need.kind == UpkeepKind::TrainerSpell)
        return TrainingLevel(need) != NeedLevel::None;
    if (need.stock != UpkeepStock::Count)
        return StockPayable(need);
    return need.funded >= need.copper;
}

inline bool StockErrandDue(NeedList const& list)
{
    for (Need const& need : list.needs)
        if (need.due && StockPayable(need))
            return true;
    return false;
}

// The stock kinds (a bit per UpkeepStock) the gold pays a lot of: the due ones, or the others below their target
inline Planner::StockMask PayableKinds(NeedList const& list, bool due)
{
    Planner::StockMask kinds = 0;
    for (Need const& need : list.needs)
        if (StockPayable(need) && need.due == due)
            kinds |= Planner::StockBit(need.stock);
    return kinds;
}

// A vendor's best offer of the need's kind meets it: of the kept grade, and the funded share pays a lot of it
inline bool ShopPays(Need const& need, VendorOffer const& offer)
{
    return OfferGrade(offer, need.stock) >= need.keptGrade && need.funded >= offer.buyPrice;
}

// The stock kinds among `kinds` each vendor entry can sell the bot now: its best offer of the kind (the one
// PlanShopping buys there) meets the need (ShopPays), so a vendor chosen for a need never answers it with `budget`
// or `not_sold`. A kind with a due need the gold pays is covered by a due one only: a vendor with another item of the
// kind does not answer it
inline std::unordered_map<std::uint32_t, Planner::StockMask> VendorCover(UpkeepIndex const& index,
                                                                         Snapshot const& snapshot, NeedList const& list,
                                                                         Planner::StockMask kinds)
{
    std::unordered_map<std::uint32_t, Planner::StockMask> cover;
    std::unordered_map<std::uint32_t, VendorOffer const*> best;
    Planner::StockMask const due = PayableKinds(list, true);
    for (Need const& need : list.needs)
    {
        if (need.stock == UpkeepStock::Count || need.stock == UpkeepStock::Mount ||
            !(kinds & Planner::StockBit(need.stock)) || (!need.due && (due & Planner::StockBit(need.stock))))
            continue;
        if (NamedNeed(need))
        {
            // A vendor that sells one of the items, a lot of it paid (PlanShopping buys the first it sells)
            for (std::uint32_t const item : need.useItems)
                for (VendorOffer const& offer : index.Offers(need.stock))
                    if (offer.item == item && OfferFits(offer, snapshot, need.stock) && ShopPays(need, offer))
                        cover[offer.vendorEntry] |= Planner::StockBit(need.stock);
            continue;
        }
        best.clear();
        for (VendorOffer const& offer : index.Offers(need.stock))
        {
            VendorOffer const*& at = best[offer.vendorEntry];
            if (BetterOffer(offer, at) && OfferFits(offer, snapshot, need.stock))
                at = &offer;
        }
        for (auto const& [entry, offer] : best)
            if (offer && ShopPays(need, *offer))
                cover[entry] |= Planner::StockBit(need.stock);
    }
    return cover;
}

// A vendor the errand may choose: one that trades with the bot, its walk and what it covers (VendorCover)
struct VendorCandidate
{
    std::uint32_t entry{0};
    float walkMinutes{0.0f};
    bool repairer{false};
    Planner::StockMask covers{0};
};

constexpr std::size_t NO_VENDOR = std::numeric_limits<std::size_t>::max();

// The errand's vendor (§3.6): among the candidates within maxWalkMinutes (repairers only when the repair is wanted),
// the one covering the most due kinds, then the most other payable kinds, then the nearest. With no kinds and no walk
// limit it is the nearest vendor. NO_VENDOR when none qualifies
inline std::size_t PickVendor(std::vector<VendorCandidate> const& candidates, bool repairerOnly,
                              Planner::StockMask dueKinds, Planner::StockMask unmetKinds, float maxWalkMinutes)
{
    std::size_t best = NO_VENDOR;
    int bestDue = 0;
    int bestUnmet = 0;
    for (std::size_t at = 0; at < candidates.size(); ++at)
    {
        VendorCandidate const& candidate = candidates[at];
        if (candidate.walkMinutes > maxWalkMinutes || (repairerOnly && !candidate.repairer))
            continue;
        int const due = std::popcount(static_cast<unsigned>(candidate.covers & dueKinds));
        int const unmet = std::popcount(static_cast<unsigned>(candidate.covers & unmetKinds));
        if (best != NO_VENDOR)
        {
            bool const better = due != bestDue       ? due > bestDue
                                : unmet != bestUnmet ? unmet > bestUnmet
                                                     : candidate.walkMinutes < candidates[best].walkMinutes;
            if (!better)
                continue;
        }
        best = at;
        bestDue = due;
        bestUnmet = unmet;
    }
    return best;
}

enum class ShopOutcome : std::uint8_t
{
    Buy,
    Budget,  // the gold Fund left the need pays less than one lot
    NotSold  // the vendor has no offer of the kind the bot may buy
};

// One line of the shopping list at one vendor
struct ShopLine
{
    UpkeepStock kind{UpkeepStock::Count};
    ShopOutcome outcome{ShopOutcome::NotSold};
    bool due{false};
    std::uint32_t item{0};
    std::uint32_t lots{0};  // to buy: Player::BuyItemFromVendorSlot's count
    std::uint32_t lotSize{1};
    std::uint32_t lotPrice{0};
    std::uint32_t units{0};  // wanted: up to the target
    std::uint32_t target{0};
    std::uint64_t funded{0};
    std::uint64_t copper{0};  // lots x lotPrice, never above funded
    std::uint64_t wanted{0};  // the price up to the target: this vendor's, the best offer's when it sells none
    std::uint8_t useSlot{0};  // use items: demand's slot (the rows' word) ...
    std::uint64_t above{0};   // ... and the gold above the reserve
    std::size_t need{0};      // its need's position in the list (what the purchase spends leaves the trip's plan)
};

constexpr std::uint32_t MAX_LOTS_PER_PURCHASE = 255;  // BuyItemFromVendorSlot's count is a uint8

// The shopping list at a vendor (§3.6, §3.3): each stock need in Fund's order, the vendor's best offer of its kind
// (BestOffer at this vendor: a lower level item it sells is fine, but ammo of the kept grade only; a use
// item, a tool, a reagent, demand's food, water and poison: the first of the need's items this vendor sells, never
// another, its units), whole lots up to the target and within the need's funded share. Training and riding are not
// bought here
inline std::vector<ShopLine> PlanShopping(NeedList const& list, UpkeepIndex const& index, Snapshot const& snapshot,
                                          std::uint32_t vendorEntry)
{
    std::vector<ShopLine> lines;
    for (Need const& need : list.needs)
    {
        if (need.stock == UpkeepStock::Count || need.stock == UpkeepStock::Mount)
            continue;
        ShopLine line;
        line.kind = need.stock;
        line.due = need.due;
        line.units = need.units;
        line.target = need.target;
        line.funded = need.funded;
        line.item = need.item;
        line.wanted = need.copper;
        line.useSlot = need.useSlot;
        line.need = static_cast<std::size_t>(&need - list.needs.data());
        line.above = list.money > list.reserve ? list.money - list.reserve : 0;
        VendorOffer const* offer = NamedNeed(need)
                                       ? NamedOfferOf(index, snapshot, need.stock, need.useItems, vendorEntry)
                                       : BestOffer(index, snapshot, need.stock, vendorEntry);
        if (!offer || OfferGrade(*offer, need.stock) < need.keptGrade)
        {
            lines.push_back(line);
            continue;
        }
        line.item = offer->item;
        line.units = UnitsOf(need, offer->item);
        line.lotSize = std::max<std::uint32_t>(offer->buyCount, 1);
        line.lotPrice = offer->buyPrice;
        line.wanted = offer->PriceFor(line.units);
        std::uint64_t lots = (line.units + line.lotSize - 1) / line.lotSize;
        if (line.lotPrice)
            lots = std::min<std::uint64_t>(lots, need.funded / line.lotPrice);
        line.lots = static_cast<std::uint32_t>(std::min<std::uint64_t>(lots, MAX_LOTS_PER_PURCHASE));
        line.copper = static_cast<std::uint64_t>(line.lots) * line.lotPrice;
        line.outcome = line.lots ? ShopOutcome::Buy : ShopOutcome::Budget;
        lines.push_back(line);
    }
    return lines;
}

// A vendor visit does not ask for a kind the full bags refused (BankMail::RefusedNow). The visit's needs can be older
// than the refusal, so the lines are filtered when the vendor is read
inline void DropRefused(std::vector<ShopLine>& lines, Planner::StockMask refused)
{
    std::erase_if(lines, [refused](ShopLine const& line) { return (refused & Planner::StockBit(line.kind)) != 0; });
}

// The world log's word for a stock kind (upkeep decision rows)
inline char const* ShopWord(UpkeepStock kind)
{
    constexpr std::array<char const*, Planner::UPKEEP_STOCK_COUNT> WORDS = {
        "food", "water", "ammo", "reagent", "poison", "pet_food", "mount", "use", "tool"};
    return kind == UpkeepStock::Count ? "none" : WORDS[static_cast<std::size_t>(kind)];
}

inline char const* OutcomeWord(ShopOutcome outcome)
{
    switch (outcome)
    {
        case ShopOutcome::Buy:
            return "buy";
        case ShopOutcome::Budget:
            return "budget";
        default:
            return "not_sold";
    }
}

inline std::string Describe(ShopLine const& line)
{
    std::string text = std::string(ShopWord(line.kind)) + ": " + OutcomeWord(line.outcome) +
                       (line.due ? " (stock low)" : " (top up)") + ", item " + std::to_string(line.item);
    if (line.outcome != ShopOutcome::NotSold)
        text += ", " + std::to_string(line.lots) + " lots of " + std::to_string(line.lotSize) + " at " +
                Money(line.lotPrice) + " = " + Money(line.copper);
    return text + ", wants " + std::to_string(line.units) + " to target " + std::to_string(line.target) + ", funded " +
           Money(line.funded);
}

// The measured use (WU6): between two vendor visits nothing but loot and handouts adds stock, so a fall over the
// elapsed time is the bot's use; a rise gives no sample. Only the kinds the bot's class uses by default are measured
// (a mage's conjured food falls too, but a mage never buys food)
constexpr std::uint32_t USE_WINDOW_MS = 10 * 60 * 1000;  // a shorter span between visits gives no sample [E]
constexpr float USE_MS_PER_HOUR = 3600000.0f;
static_assert(WorldTravel::SlotMeasure::USE_KINDS == Planner::UPKEEP_STOCK_COUNT, "the slot measure's use slots");

// The stock per kind as the needs count it, and what it was counted by: a fall is use only when both ends share the
// basis (a pet out of sight reads no pet food, a gun no arrows, new equipped ammo none of the old)
struct StockLevels
{
    std::array<std::uint32_t, Planner::UPKEEP_STOCK_COUNT> count{};
    std::array<std::uint32_t, Planner::UPKEEP_STOCK_COUNT> basis{};  // 0 = unknown: no sample
};

// The pet's diet, the ammo type and kept grade (the equipped ammo's damage); 1 for the kinds counted the same way
// always. A damage x 1000 below 2^24 fits beside the subclass
inline std::uint32_t StockBasis(Snapshot const& snapshot, UpkeepStock kind, std::uint32_t keptGrade)
{
    switch (kind)
    {
        case UpkeepStock::PetFood:
            return snapshot.petDiet;
        case UpkeepStock::Ammo:
            return snapshot.ammoSubClass ? snapshot.ammoSubClass | keptGrade << 8 : 0;
        case UpkeepStock::Mount:
        case UpkeepStock::Use:  // demand counts the use items, never upkeep
            return 0;
        default:
            return 1;
    }
}

// Without an index every grade counts (KeptGrade)
inline StockLevels LevelsOf(UpkeepIndex const* index, Snapshot const& snapshot)
{
    StockLevels levels;
    for (std::size_t slot = 0; slot < Planner::UPKEEP_STOCK_COUNT; ++slot)
    {
        UpkeepStock const kind = static_cast<UpkeepStock>(slot);
        if (kind == UpkeepStock::Mount)
            continue;
        std::uint32_t const keptGrade = GradeOf(index, snapshot, kind);
        levels.count[slot] = Stock(snapshot, kind, keptGrade);
        levels.basis[slot] = StockBasis(snapshot, kind, keptGrade);
    }
    return levels;
}

// Demand's food, water and poison (WU37a): the use measure counts what demand counts held, on a basis of its own (a
// kind that changes owner gives no sample)
constexpr std::uint32_t DEMAND_STOCK_BASIS = 2;

inline void DemandLevels(StockLevels& levels, NeedRates const& rates)
{
    for (std::size_t slot = 0; slot < Planner::UPKEEP_STOCK_COUNT; ++slot)
        if (rates.stockWants[slot].answered)
        {
            levels.count[slot] = rates.stockWants[slot].held;
            levels.basis[slot] = DEMAND_STOCK_BASIS;
        }
}

inline bool UseMeasured(std::uint8_t cls, std::uint8_t level, UpkeepStock kind)
{
    return kind != UpkeepStock::Mount && DefaultUsePerHour(cls, level, kind) > 0.0f;
}

// At a visit, before anything is sold or bought: each measured kind whose stock fell since the last visit's end, on
// the same non-zero basis, gives a sample, fall / hours, averaged with the old value as RollWindow does
inline void SampleUse(WorldTravel::SlotMeasure& measure, StockLevels const& now, std::uint8_t cls, std::uint8_t level,
                      std::uint32_t nowMs)
{
    if (!measure.UseNoted)
        return;
    std::uint32_t const elapsed = nowMs - measure.UseNotedMs;
    if (elapsed < USE_WINDOW_MS)
        return;
    float const hours = static_cast<float>(elapsed) / USE_MS_PER_HOUR;
    for (std::size_t slot = 0; slot < Planner::UPKEEP_STOCK_COUNT; ++slot)
    {
        if (!UseMeasured(cls, level, static_cast<UpkeepStock>(slot)) || !now.basis[slot] ||
            now.basis[slot] != measure.UseBasis[slot] || now.count[slot] >= measure.UseStock[slot])
            continue;
        float const sample = static_cast<float>(measure.UseStock[slot] - now.count[slot]) / hours;
        float& use = measure.UsePerHour[slot];
        use = use > 0.0f ? (use + sample) / 2.0f : sample;
    }
}

// Units that left the bags without being eaten or drunk (NE8a): destroyed for loot room or deposited in the bank, they
// come off the noted stock, so the next sample does not count them as use. Only these two; a withdrawal or a loot
// hides some use instead (accepted), a sale falls outside the window (sold after SampleUse, before NoteStock)
inline void NoteNonUse(WorldTravel::SlotMeasure& measure, UpkeepStock kind, std::uint32_t units)
{
    if (!measure.UseNoted)
        return;
    std::uint32_t& noted = measure.UseStock[static_cast<std::size_t>(kind)];
    noted -= std::min(noted, units);
}

// At the visit's end: the stock the next sample starts from
inline void NoteStock(WorldTravel::SlotMeasure& measure, StockLevels const& now, std::uint32_t nowMs)
{
    measure.UseNoted = true;
    measure.UseNotedMs = nowMs;
    measure.UseStock = now.count;
    measure.UseBasis = now.basis;
}

inline void FillUse(NeedRates& rates, WorldTravel::SlotMeasure const& measure)
{
    for (std::size_t slot = 0; slot < Planner::UPKEEP_STOCK_COUNT; ++slot)
        rates.usePerHour[slot] = measure.UsePerHour[slot];
}

// The measured travel shares (WU14); before the first window closes the defaults stay (walk 30 min/h, no flight)
inline void FillTravel(NeedRates& rates, WorldTravel::SlotMeasure const& measure)
{
    if (!measure.HasTravel)
        return;
    rates.walkMinutesPerHour = measure.TravelMinutesPerHour[WorldTravel::TRAVEL_WALK];
    rates.flightMinutesPerHour = measure.TravelMinutesPerHour[WorldTravel::TRAVEL_FLIGHT];
    rates.northrendFlightMinutesPerHour = measure.TravelMinutesPerHour[WorldTravel::TRAVEL_NORTHREND];
}

// An errand trip's needs (upkeep WU27): computed once and read by the trip's steps while the state they depend on is
// the same. The key is what a step changes: the gold (every purchase, sale and repair), the level, the known spells
// (a rank, a class spell, a weapon skill, a mount learned from the bags for free), the pet and the stable (a pet
// stored or tamed), the measured rates (SampleUse at a vendor) and the index. A walk to the next stop changes what the
// key does not hold (stock used, gear worn): the trip forgets the list when it walks
struct VisitKey
{
    std::uint32_t money{0};
    std::uint32_t mountGold{0};  // Snapshot::mountGold
    std::uint8_t level{0};
    std::uint32_t spells{0};  // the known spell count
    std::uint32_t pet{0};     // the current pet's number; 0 = none
    std::uint8_t stableSlots{0};
    std::array<float, Planner::UPKEEP_STOCK_COUNT> usePerHour{};
    float walkMinutesPerHour{0.0f};
    float flightMinutesPerHour{0.0f};
    float northrendFlightMinutesPerHour{0.0f};
    UpkeepIndex const* index{nullptr};

    bool operator==(VisitKey const&) const = default;
};

// The key's measured rates, as BotNeedRates reads them
inline void KeyRates(VisitKey& key, WorldTravel::SlotMeasure const& measure)
{
    NeedRates rates;
    FillTravel(rates, measure);
    FillUse(rates, measure);
    key.usePerHour = rates.usePerHour;
    key.walkMinutesPerHour = rates.walkMinutesPerHour;
    key.flightMinutesPerHour = rates.flightMinutesPerHour;
    key.northrendFlightMinutesPerHour = rates.northrendFlightMinutesPerHour;
}

struct VisitNeeds
{
    VisitKey key;
    std::shared_ptr<UpkeepIndex const> index;  // held, so that the key's index cannot be a new one at the same address
    Snapshot snapshot;
    NeedList needs;
};

// The cached list when its key is the state's, else nullptr
inline VisitNeeds const* VisitNeedsKept(std::shared_ptr<VisitNeeds const> const& cache, VisitKey const& key)
{
    return cache && cache->key == key ? cache.get() : nullptr;
}

// The cached list, or one computed by fill (the snapshot and the needs) and kept when the key changed
template <class Fill>
std::shared_ptr<VisitNeeds const> VisitNeedsFor(std::shared_ptr<VisitNeeds const>& cache, VisitKey const& key,
                                                Fill&& fill)
{
    if (VisitNeedsKept(cache, key))
        return cache;
    std::shared_ptr<VisitNeeds> fresh = std::make_shared<VisitNeeds>();
    fresh->key = key;
    fill(*fresh);
    cache = fresh;
    return cache;
}

inline std::vector<std::string> DescribeAll(NeedList const& list)
{
    std::vector<std::string> lines;
    for (Need const& need : list.needs)
        lines.push_back(Describe(need));
    for (RankValue const& value : list.ranks)
        lines.push_back(Describe(value));
    lines.push_back("gold " + Money(list.money) + ", reserve " + Money(list.reserve) + " (repair " +
                    Money(list.reserveRepair) + ", stock " + Money(list.reserveStock) + ", training " +
                    Money(list.reserveTraining) + ", riding " + Money(list.reserveRiding) + ", profession " +
                    Money(list.reserveProfession) + ", x" + std::to_string(list.reserveScale) + "), shortfall " +
                    Money(list.shortfall) + ", riding horizon " + std::to_string(list.horizonHours) + " h");
    return lines;
}

// The [E] defaults, for the harness and the record
inline std::vector<std::string> TuningLines()
{
    auto const f = [](float value) { return std::to_string(value); };
    return {
        "repair wanted below " + std::to_string(REPAIR_WANTED_PERCENT) + "% durability, pressing below " +
            std::to_string(REPAIR_DUE_PERCENT) + "%, blocking with a broken item",
        "bags wanted from " + std::to_string(WorldTravel::ERRAND_PRESSURE_PERCENT) +
            "% used (orderliness shifts it), pressing when full, never blocking",
        "stock wanted below " + f(STOCK_LOW_SHARE) +
            " of its target, pressing when out, blocking for a hunter out of ammo; training wanted with a spell "
            "waiting, pressing with enough waiting or waiting long; mail, auction and bank wanted only",
        "stock target " + f(STOCK_TARGET_HOURS) + " h of use, at most " + std::to_string(STOCK_MAX_STACKS) +
            " stacks, due below " + f(STOCK_LOW_SHARE) + " of it; thrift scales targets by 1 + " +
            f(THRIFT_STOCK_SCALE) + " x thrift and the reserve by 1 + " + f(THRIFT_RESERVE_SCALE) + " x thrift",
        "use per hour: food " + f(FOOD_PER_HOUR) + ", water " + f(WATER_PER_HOUR) + ", ammo by band " +
            f(AMMO_PER_HOUR[0]) + "/" + f(AMMO_PER_HOUR[1]) + "/" + f(AMMO_PER_HOUR[2]) + "/" + f(AMMO_PER_HOUR[3]) +
            "/" + f(AMMO_PER_HOUR[4]) + " (warriors and rogues " + f(NON_HUNTER_AMMO_PER_HOUR) +
            "), casts of each bought reagent " + f(REAGENT_PER_HOUR) + ", poisons " + f(POISON_PER_HOUR) +
            ", pet food " + f(PET_FOOD_PER_HOUR),
        "training pressing with " + std::to_string(TRAIN_PRESSING) + " abilities waiting or one waiting " +
            std::to_string(TRAIN_PRESSING_LEVELS) + " levels, a trip of its own at the next checkpoint however far",
        "riding: reach " + std::to_string(RIDING_REACH_LEVELS) + " levels, walk share " +
            f(DEFAULT_WALK_MINUTES_PER_HOUR) + " min/h until measured, hours per level by band " +
            f(HOURS_PER_LEVEL[0]) + "/" + f(HOURS_PER_LEVEL[1]) + "/" + f(HOURS_PER_LEVEL[2]) + "/" +
            f(HOURS_PER_LEVEL[3]) + "/" + f(HOURS_PER_LEVEL[4]) + " plus " + f(MAX_LEVEL_HORIZON_HOURS) +
            " h at the cap; want: collector " + f(COLLECTOR_WANT_SHARE) + ", spendthrift " + f(SPENDTHRIFT_WANT_SHARE) +
            " x -thrift of the free gold, for purchases only (worth alone decides the reserve)",
        "use measured from stock falls between vendor visits at least " + std::to_string(USE_WINDOW_MS / 60000) +
            " min apart, averaged with the old value; a stock errand when a due stock's gold pays a lot",
    };
}
}  // namespace UpkeepNeeds

#endif
