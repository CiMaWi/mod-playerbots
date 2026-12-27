/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the item and slot worth rules (src/Ai/World/Rpg/ItemWorthRules.h): level bands, item worth and
// the never-destroy classes, the lowest-worth victim and what may replace it, the rolling measurements, slot worth with
// its falling margin, bag worth and the bag purchase against price, reserve, thrift and budget, and the errand rule:
// when bags are full enough to check, when a trip to a vendor is worth it, and the measured trip minutes.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "ItemWorthRules.h"
#include "LootInteraction.h"
#include "QuestItemRules.h"

using WorldTravel::OutletYield;

using WorldTravel::BagBuyInput;
using WorldTravel::DestroyForSpaceInput;
using WorldTravel::ItemFacts;
using WorldTravel::SlotMeasure;
using WorldTravel::SlotRates;
using WorldTravel::SpaceCandidate;
using WorldTravel::SpaceClass;
using WorldTravel::TripInput;

namespace
{
constexpr uint32_t BAND_LEVEL_30 = 1;
// The 20-39 band with the e its worked examples were written for (100 copper a minute, the estimate before economy EC4
// set the measured 260): the checks below prove the rules, not the table's tuning
constexpr WorldTravel::SlotBand RuleBand()
{
    WorldTravel::SlotBand band = WorldTravel::DEFAULT_SLOT_BANDS[BAND_LEVEL_30];
    band.EarnCopperPerMinute = 100;
    return band;
}
constexpr WorldTravel::SlotBand RULE_BAND = RuleBand();
// Heavy Brown Bag: a 10-slot vendor bag for 2 gold
constexpr uint32_t BAG_SLOTS = 10;
constexpr uint32_t FAIR_PRICE = 20000;
constexpr uint32_t GOLD = 10000;
constexpr uint32_t TRAINING_RESERVE = 10 * GOLD;
constexpr uint32_t HIGH_LOOT_SLOTS_PER_HOUR = 40;
constexpr uint32_t FREE_SLOTS = 4;
constexpr uint32_t BUDGET_PERCENT = 50;
constexpr uint32_t NEXT_STOP_MINUTES = 30;

int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

void CheckBands()
{
    Check(WorldTravel::LevelBand(0) == 0, "level 0 in the first band");
    Check(WorldTravel::LevelBand(1) == 0, "level 1 in band 1-19");
    Check(WorldTravel::LevelBand(19) == 0, "level 19 in band 1-19");
    Check(WorldTravel::LevelBand(20) == 1, "level 20 in band 20-39");
    Check(WorldTravel::LevelBand(39) == 1, "level 39 in band 20-39");
    Check(WorldTravel::LevelBand(40) == 2, "level 40 in band 40-59");
    Check(WorldTravel::LevelBand(60) == 3, "level 60 in band 60-69");
    Check(WorldTravel::LevelBand(70) == 4, "level 70 in band 70-80");
    Check(WorldTravel::LevelBand(80) == 4, "level 80 in band 70-80");
    Check(WorldTravel::LevelBand(255) == 4, "levels above 80 in the last band");

    SlotMeasure const fresh;
    SlotRates const rates = WorldTravel::CurrentRates(fresh, WorldTravel::DEFAULT_SLOT_BANDS[BAND_LEVEL_30]);
    Check(rates.LootSlotsPerHour == 20.0f && rates.TripMinutes == 10.0f &&
              rates.EarnCopperPerMinute ==
                  static_cast<float>(WorldTravel::DEFAULT_SLOT_BANDS[BAND_LEVEL_30].EarnCopperPerMinute) &&
              rates.LostCopperPerHour == 0.0f,
          "a bot without its own numbers uses its band's defaults");
    // Bands up to 40-59 hold the worlds' measure (EC4, ED1); 60-80, not measured yet, take the last measured value
    for (uint32_t band = 1; band < WorldTravel::LEVEL_BAND_COUNT; ++band)
        Check(WorldTravel::DEFAULT_SLOT_BANDS[band].EarnCopperPerMinute >=
                  WorldTravel::DEFAULT_SLOT_BANDS[band - 1].EarnCopperPerMinute,
              "no band earns less per minute than the one before (band " + std::to_string(band) + ")");
}

// The rate a bot of `level` reads from one closed hour at `copperPerMinute`
float RateRead(uint32_t level, float copperPerMinute)
{
    SlotMeasure record;
    record.HasIncome = true;
    record.IncomeMinutes = WorldTravel::MINUTES_PER_HOUR;
    record.IncomeCopper = copperPerMinute * WorldTravel::MINUTES_PER_HOUR;
    return WorldTravel::CurrentRates(record, WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)])
        .EarnCopperPerMinute;
}

// ED1: the ceiling holds a broken record and no rich bot
void CheckEarnBounds()
{
    constexpr uint32_t RICH_LEVEL = 45;
    constexpr float FLOOR = 750.0f;
    Check(RateRead(RICH_LEVEL, 3500.0f) == 3500.0f, "a record of 3,500 copper a minute at level 45 reads as that");
    Check(RateRead(RICH_LEVEL, 1.0e7f) == 15000.0f, "a record of 10 million a minute is held at 15,000");
    Check(RateRead(RICH_LEVEL, std::numeric_limits<float>::quiet_NaN()) == FLOOR, "a broken record reads the floor");
    Check(RateRead(RICH_LEVEL, 0.0f) == FLOOR, "an hour without income reads the floor");
    Check(RateRead(10, 30.0f) == 40.0f && RateRead(30, 30.0f) == 130.0f, "the floors below level 40 stay");
}

void CheckItemWorth()
{
    ItemFacts none;
    Check(WorldTravel::ClassifyForSpace(none) == SpaceClass::Sell, "plain loot sells");
    ItemFacts used;
    used.Used = true;
    Check(WorldTravel::ClassifyForSpace(used) == SpaceClass::Use, "a consumable the bot uses");

    ItemFacts quest;
    quest.Quest = true;
    ItemFacts kept;
    kept.Kept = true;
    ItemFacts hearth;
    hearth.Hearthstone = true;
    ItemFacts upgrade;
    upgrade.Upgrade = true;
    upgrade.Used = true;
    Check(WorldTravel::ClassifyForSpace(quest) == SpaceClass::Priceless, "never destroy: quest items");
    Check(WorldTravel::ClassifyForSpace(kept) == SpaceClass::Priceless, "never destroy: kept or banked items");
    Check(WorldTravel::ClassifyForSpace(hearth) == SpaceClass::Priceless, "never destroy: the hearthstone");
    Check(WorldTravel::ClassifyForSpace(upgrade) == SpaceClass::Priceless, "never destroy: upgrades");

    Check(WorldTravel::ItemWorth(SpaceClass::Sell, 125, 500, 3) == 375, "sell worth: vendor price x count");
    Check(WorldTravel::ItemWorth(SpaceClass::Use, 25, 100, 5) == 500, "use worth: buy price x count");
    Check(WorldTravel::ItemWorth(SpaceClass::Use, 100, 0, 1) == 400, "use worth without a buy price");
    Check(WorldTravel::ItemWorth(SpaceClass::Priceless, 0, 0, 1) == WorldTravel::WORTH_PRICELESS, "priceless worth");
    Check(WorldTravel::ItemWorth(SpaceClass::Sell, 0, 0, 1) == 0, "an item without a price is worth 0");

    // Item use WI9a: a Use item's worth to the bot (demand's worth per unit) replaces the price formula
    Check(WorldTravel::ItemWorth(SpaceClass::Use, 25, 100, 5, 0, 300) == 1500, "use worth: demand's worth x count");
    Check(WorldTravel::ItemWorth(SpaceClass::Use, 25, 100, 5, 0, 0) == 500, "use worth 0: the old formula");
    Check(WorldTravel::ItemWorth(SpaceClass::Use, 25, 100, 3, 0, WorldTravel::WORTH_PRICELESS) ==
              WorldTravel::WORTH_PRICELESS - 1,
          "use worth: capped below priceless");
    Check(WorldTravel::ItemWorth(SpaceClass::Sell, 125, 500, 3, 0, 300) == 375, "use worth: Sell unchanged");
    Check(WorldTravel::ItemWorth(SpaceClass::Kept, 100, 0, 2, 400, 300) == 800, "use worth: Kept unchanged");
    Check(WorldTravel::ItemWorth(SpaceClass::Priceless, 0, 0, 1, 0, 300) == WorldTravel::WORTH_PRICELESS,
          "use worth: Priceless unchanged");

    // Dungeons WF12a: a listing is a buyer. Cloth with a market price outlasts a soulbound green (no listing) worth
    // less; without a market the vendor price decides
    uint32_t const green = WorldTravel::ItemWorth(SpaceClass::Sell, 300, 1500, 1);
    uint32_t const cloth = WorldTravel::ItemWorth(SpaceClass::Sell, 10, 40, 5, 0, 0, 200);
    uint32_t const clothNoMarket = WorldTravel::ItemWorth(SpaceClass::Sell, 10, 40, 5);
    Check(WorldTravel::LowestWorthVictim({{cloth, false}, {green, false}}) == 1, "listed cloth outlasts the green");
    Check(clothNoMarket == 50 && WorldTravel::LowestWorthVictim({{clothNoMarket, false}, {green, false}}) == 0,
          "no market: the vendor price decides");
    Check(WorldTravel::ItemWorth(SpaceClass::Sell, 250, 500, 1, 0, 0, 200) == 250,
          "the vendor where it pays more than the listing");

    // The kept stock never goes; a stack above it may
    uint32_t keptLeft = WorldTravel::KeptUnits({false, false, true}, 20, 40);
    bool const firstKept = WorldTravel::TakeKeptStack(keptLeft, 20);
    bool const secondKept = WorldTravel::TakeKeptStack(keptLeft, 20);
    Check(firstKept && !secondKept && WorldTravel::LowestWorthVictim({{1, firstKept}, {100, secondKept}}) == 1,
          "consumables up to the kept stock stay, the stack above may go");

    // Gear the bank rule keeps for a later level (WB9): worth its later worth, finite, so it competes for space
    ItemFacts later;
    later.LaterWorthEach = 400;
    Check(WorldTravel::ClassifyForSpace(later) == SpaceClass::Kept, "kept for a later level: its own class");
    Check(WorldTravel::ItemWorth(SpaceClass::Kept, 100, 0, 1, 400) == 400, "kept worth: the later worth");
    Check(WorldTravel::ItemWorth(SpaceClass::Kept, 100, 0, 2, 400) == 800, "kept worth x count");
    ItemFacts laterQuest = later;
    laterQuest.Quest = true;
    Check(WorldTravel::ClassifyForSpace(laterQuest) == SpaceClass::Priceless, "a kept item a quest needs: priceless");
    ItemFacts laterUnknown;
    laterUnknown.Kept = true;
    Check(WorldTravel::ClassifyForSpace(laterUnknown) == SpaceClass::Priceless,
          "a banked item whose later worth is unknown stays priceless");
    std::vector<SpaceCandidate> const full = {{400, false}, {900, false}, {50, false}};
    Check(WorldTravel::LowestWorthVictim(full) == 2, "full bags: junk goes before a kept item");
    Check(WorldTravel::LowestWorthVictim({{400, false}, {900, false}}) == 0,
          "full bags: the kept item goes only when everything else is worth more");

    // Questing QU14 (QU.3): a quest item the bot owns is kept as one; an unowned one is an ordinary item. Its usage
    // carries the answer into the facts (ItemUsageValue::ItemWorth)
    auto const factsOf = [](WorldTravel::QuestItemTie const& tie)
    {
        ItemFacts facts;
        facts.Kept = WorldTravel::OwnedQuestItem(tie);
        return facts;
    };
    WorldTravel::QuestItemTie held;
    held.wantedByLog = true;
    Check(WorldTravel::ClassifyForSpace(factsOf(held)) == SpaceClass::Priceless,
          "owned: an item a held quest wants stays priceless");
    // A held quest's source item has no price: the log wants it all the same
    WorldTravel::QuestItemTie source;
    source.wantedByLog = true;
    Check(
        WorldTravel::ItemWorth(WorldTravel::ClassifyForSpace(factsOf(source)), 0, 0, 1) == WorldTravel::WORTH_PRICELESS,
        "owned: a held quest's source item without a price is never destroyed");
    WorldTravel::QuestItemTie const loose;  // of the class "quest", wanted by no quest of the log, starts none
    SpaceClass const looseClass = WorldTravel::ClassifyForSpace(factsOf(loose));
    Check(looseClass == SpaceClass::Sell && WorldTravel::ItemWorth(looseClass, 125, 0, 2) == 250,
          "unowned: a quest item with a price sells");
    uint32_t const boundWorth = WorldTravel::ItemWorth(looseClass, 0, 0, 1);
    std::vector<SpaceCandidate> const laden = {
        {WorldTravel::WORTH_PRICELESS, false}, {250, false}, {boundWorth, false}, {40, false}};
    Check(boundWorth == 0 && WorldTravel::LowestWorthVictim(laden) == 2,
          "unowned: a bound quest item without a price goes first for space");

    WorldTravel::QuestItemTie starter;
    starter.startsQuest = true;
    Check(WorldTravel::OwnedQuestItem(starter),
          "a starter of a quest the bot could still take is owned (place, level, give-up do not count)");
    WorldTravel::QuestItemTie done = starter;
    done.starterDone = true;
    Check(!WorldTravel::OwnedQuestItem(done), "a starter of a quest the bot has done is unowned");
    WorldTravel::QuestItemTie barred = starter;
    barred.starterBarred = true;
    Check(!WorldTravel::OwnedQuestItem(barred), "a starter its class or race can never take is unowned");
    done.wantedByLog = true;
    Check(WorldTravel::OwnedQuestItem(done), "a done quest's starter a held quest wants stays owned");
    Check(!WorldTravel::StarterOwned(done), "the done starter itself counts as no starter");
}

void CheckDestroy()
{
    std::vector<SpaceCandidate> const candidates = {
        {500, false}, {100, true}, {200, false}, {WorldTravel::WORTH_PRICELESS, false}, {200, false}};
    Check(WorldTravel::LowestWorthVictim(candidates) == 2, "victim: lowest worth, protected and priceless skipped");
    Check(
        WorldTravel::LowestWorthVictim({{100, true}, {WorldTravel::WORTH_PRICELESS, false}}) == WorldTravel::NO_VICTIM,
        "no victim when everything is protected");
    Check(WorldTravel::LowestWorthVictim({}) == WorldTravel::NO_VICTIM, "no victim in empty bags");

    // A key outside the keyring sells for nothing and would go first; a quest item no quest wants stays ordinary (QU14)
    constexpr uint32_t questClass = 12;
    constexpr uint32_t keyClass = WorldTravel::KEY_ITEM_CLASS;
    Check(WorldTravel::KeptFromRoom(keyClass), "destroy: a key is kept");
    Check(!WorldTravel::KeptFromRoom(questClass), "destroy: an unowned quest item is ordinary");
    Check(WorldTravel::LowestWorthVictim({{0, WorldTravel::KeptFromRoom(keyClass)}, {5, false}}) == 1,
          "destroy: a sellable grey goes before a key without a price");
    Check(WorldTravel::LowestWorthVictim({{5, false}, {0, WorldTravel::KeptFromRoom(questClass)}}) == 1,
          "destroy: an unowned quest item without a price goes first");

    DestroyForSpaceInput full;
    full.VictimWorth = 100;
    full.LootWorth = 101;
    Check(WorldTravel::ShouldDestroyFor(full), "destroy: loot worth one copper more replaces the item");
    full.LootWorth = 100;
    Check(!WorldTravel::ShouldDestroyFor(full), "destroy: equal loot does not");
    full.LootWorth = 99;
    Check(!WorldTravel::ShouldDestroyFor(full), "destroy: worse loot does not");
    full.LootWorth = WorldTravel::WORTH_PRICELESS;
    Check(WorldTravel::ShouldDestroyFor(full), "a quest item beats any priced victim");
    full.VictimWorth = WorldTravel::WORTH_PRICELESS;
    Check(!WorldTravel::ShouldDestroyFor(full), "a priceless victim is never destroyed");
    full.VictimWorth = 0;
    full.LootWorth = 0;
    Check(!WorldTravel::ShouldDestroyFor(full), "worthless loot destroys nothing");
}

// The bags after a corpse is weighed in the order: a free slot takes an item, then the cheapest thing carried gives way
// to one worth more. What the corpse gave cannot give way itself: its stores are still queued
std::vector<uint32_t> BagsAfter(std::vector<uint32_t> const& bags, std::size_t slots, std::vector<uint32_t> const& loot,
                                std::vector<std::size_t> const& order)
{
    std::vector<SpaceCandidate> held;
    for (uint32_t const worth : bags)
        held.push_back({worth, false});
    for (std::size_t const at : order)
    {
        if (held.size() < slots)
        {
            held.push_back({loot[at], true});
            continue;
        }
        int32_t const victim = WorldTravel::LowestWorthVictim(held);
        if (victim != WorldTravel::NO_VICTIM && WorldTravel::ShouldDestroyFor({loot[at], held[victim].Worth}))
            held[victim] = {loot[at], true};
    }
    std::vector<uint32_t> after;
    for (SpaceCandidate const& each : held)
        after.push_back(each.Worth);
    std::sort(after.begin(), after.end(), std::greater<>());
    return after;
}

// CN.105: with room for only some of a corpse's items, the most valuable is taken first
void CheckLootOrder()
{
    using WorldTravel::LootOrder;
    using WorldTravel::WORTH_PRICELESS;
    Check(LootOrder({}).empty(), "loot order: an empty corpse");
    Check(LootOrder({5, 40, 5, 30}) == std::vector<std::size_t>{1, 3, 0, 2},
          "loot order: the most valuable first, equal ones as they lie");
    Check(LootOrder({5, WORTH_PRICELESS, 40}) == std::vector<std::size_t>{1, 2, 0},
          "loot order: a priceless item before every priced one");

    // Drawn corpses: beside things worth more, the free slots take the best of the corpse; bags full of cheap things
    // end with the best of both
    std::mt19937 rng(105);
    bool best = true;
    bool gone = true;
    long corpseOrderWorse = 0;
    for (int round = 0; round < 20000; ++round)
    {
        std::vector<uint32_t> loot(1 + rng() % 6);
        for (uint32_t& worth : loot)
            worth = rng() % 50;
        std::vector<std::size_t> const order = LootOrder(loot);
        std::vector<std::size_t> asItLies(loot.size());
        std::iota(asItLies.begin(), asItLies.end(), std::size_t{0});

        std::size_t const room = rng() % (loot.size() + 1);
        std::vector<uint32_t> sorted = loot;
        std::sort(sorted.begin(), sorted.end(), std::greater<>());
        sorted.resize(room);
        // Things worth more than any loot fill the other slots: nothing gives way
        std::vector<uint32_t> const dear(3, 1000);
        std::vector<uint32_t> wanted = dear;
        wanted.insert(wanted.end(), sorted.begin(), sorted.end());
        best = best && BagsAfter(dear, dear.size() + room, loot, order) == wanted;
        corpseOrderWorse += BagsAfter(dear, dear.size() + room, loot, asItLies) != wanted;

        std::vector<uint32_t> cheap(1 + rng() % 4);
        for (uint32_t& worth : cheap)
            worth = rng() % 50;
        std::vector<uint32_t> all = cheap;
        all.insert(all.end(), loot.begin(), loot.end());
        std::sort(all.begin(), all.end(), std::greater<>());
        all.resize(cheap.size());
        gone = gone && BagsAfter(cheap, cheap.size(), loot, order) == all;
    }
    Check(best, "loot order: the free slots hold the most valuable items of the corpse");
    Check(gone, "loot order: full bags end with the most valuable of what they held and the corpse");
    Check(corpseOrderWorse > 1000, "loot order: control, the corpse's own order leaves better items");
}

void CheckMeasure()
{
    SlotMeasure measure;
    WorldTravel::AddLootSlots(measure, 1000, 10.0f);
    WorldTravel::AddLootSlots(measure, 1000 + WorldTravel::MS_PER_HOUR / 2, 20.0f);
    WorldTravel::AddLostWorth(measure, 1000 + WorldTravel::MS_PER_HOUR / 2, 600);
    Check(!measure.HasOwn, "no own numbers inside the first window");
    WorldTravel::AddLootSlots(measure, 1000 + WorldTravel::MS_PER_HOUR, 5.0f);
    Check(measure.HasOwn && measure.LootSlotsPerHour == 30.0f && measure.LostCopperPerHour == 600.0f,
          "the first closed window sets r and d");
    WorldTravel::RollWindow(measure, 1000 + 3 * WorldTravel::MS_PER_HOUR);
    Check(measure.LootSlotsPerHour == 16.25f, "a long window averages per hour, then blends with the old rate");

    SlotMeasure wrapped;
    uint32_t const start = UINT32_MAX - 1000;
    WorldTravel::AddLootSlots(wrapped, start, 12.0f);
    WorldTravel::RollWindow(wrapped, start + WorldTravel::MS_PER_HOUR);
    Check(wrapped.HasOwn && wrapped.LootSlotsPerHour == 12.0f, "the window survives the millisecond clock wrapping");

    WorldTravel::AddLostWorth(wrapped, start + WorldTravel::MS_PER_HOUR, WorldTravel::WORTH_PRICELESS);
    Check(wrapped.WindowLostCopper == 0.0f, "a priceless loss is not counted");

    // Upkeep WU36: every scan of a corpse the bot cannot loot used to open it again and count its item once more
    SlotMeasure left;
    LootInteraction::LeftForRoom corpse;
    for (uint32_t scan = 0; scan < 3; ++scan)
    {
        WorldTravel::AddLeftWorth(left, 1000 + scan * 10000, 600, corpse.Left);
        corpse.Leave(0);
    }
    Check(left.WindowLostCopper == 600.0f, "three scans of one left corpse add its worth once");

    SlotRates const own = WorldTravel::CurrentRates(measure, RULE_BAND);
    Check(own.LootSlotsPerHour == 16.25f && own.TripMinutes == 10.0f, "own r once measured, t from the band");
}

// The travel shares (upkeep WU14): leg time per hour by the shares a leg counts towards
void CheckTravel()
{
    using WorldTravel::LegKind;
    using WorldTravel::LegShares;
    constexpr uint32_t MAP_KALIMDOR = 1;
    constexpr uint32_t MAP_OUTLAND = 530;
    constexpr uint32_t MINUTE = 60000;
    constexpr uint8_t WALK = 1u << WorldTravel::TRAVEL_WALK;
    constexpr uint8_t FLIGHT = 1u << WorldTravel::TRAVEL_FLIGHT;
    constexpr uint8_t NORTH = 1u << WorldTravel::TRAVEL_NORTHREND;
    Check(LegShares(LegKind::Walk, MAP_KALIMDOR, false, false) == WALK, "a walk leg counts as walking");
    Check(LegShares(LegKind::Other, MAP_KALIMDOR, true, true) == 0, "a transport or taxi leg counts nothing");
    Check(LegShares(LegKind::Walk, MAP_OUTLAND, true, false) == (WALK | FLIGHT),
          "a walk leg in an open flying area of Outland also counts where a flyer would fly");
    Check(LegShares(LegKind::Fly, MAP_OUTLAND, true, false) == FLIGHT, "a fly leg counts as flight, not walking");
    Check(LegShares(LegKind::Walk, WorldTravel::TRAVEL_MAP_NORTHREND, true, false) == (WALK | NORTH),
          "a walk leg in Northrend's open sky without cold weather flying: walking and the northrend share");
    Check(LegShares(LegKind::Walk, WorldTravel::TRAVEL_MAP_NORTHREND, true, true) == (WALK | FLIGHT | NORTH),
          "with cold weather flying it counts as flight too");
    Check(LegShares(LegKind::Fly, WorldTravel::TRAVEL_MAP_NORTHREND, true, true) == (FLIGHT | NORTH),
          "a fly leg in Northrend: flight and the northrend share");

    SlotMeasure measure;
    uint32_t const start = 5000;
    WorldTravel::NoteTravelLeg(measure, WALK, 10 * MINUTE, start + 10 * MINUTE);
    WorldTravel::NoteTravelLeg(measure, 0, 5 * MINUTE, start + 20 * MINUTE);
    WorldTravel::NoteTravelLeg(measure, WALK | FLIGHT, 20 * MINUTE, start + 50 * MINUTE);
    Check(!measure.HasTravel && measure.TravelStartMs == start,
          "no share inside the first window, which starts where the first leg started");
    WorldTravel::NoteTravelLeg(measure, WALK, 0, start + 60 * MINUTE);
    Check(measure.HasTravel && measure.TravelMinutesPerHour[WorldTravel::TRAVEL_WALK] == 30.0f &&
              measure.TravelMinutesPerHour[WorldTravel::TRAVEL_FLIGHT] == 20.0f &&
              measure.TravelMinutesPerHour[WorldTravel::TRAVEL_NORTHREND] == 0.0f,
          "the first closed hour: 30 min/h walked (10 + 20), 20 of them where a flyer flies; the transport adds none");
    WorldTravel::NoteTravelLeg(measure, WALK, 20 * MINUTE, start + 180 * MINUTE);
    Check(measure.TravelMinutesPerHour[WorldTravel::TRAVEL_WALK] == 20.0f &&
              measure.TravelMinutesPerHour[WorldTravel::TRAVEL_FLIGHT] == 10.0f,
          "a two-hour window of 20 minutes (10 min/h) averages with the old share");
    SlotMeasure wrapped;
    uint32_t const late = UINT32_MAX - 1000;
    WorldTravel::NoteTravelLeg(wrapped, WALK, 0, late);
    WorldTravel::NoteTravelLeg(wrapped, WALK, 90 * MINUTE, late + 60 * MINUTE);
    Check(wrapped.HasTravel && wrapped.TravelMinutesPerHour[WorldTravel::TRAVEL_WALK] == 60.0f,
          "the clock may wrap; a leg longer than the window counts at most the whole hour");
}

SlotRates HighLootRates()
{
    SlotMeasure measure;
    measure.HasOwn = true;
    measure.LootSlotsPerHour = static_cast<float>(HIGH_LOOT_SLOTS_PER_HOUR);
    return WorldTravel::CurrentRates(measure, RULE_BAND);
}

void CheckSlotWorth()
{
    SlotRates const rates = WorldTravel::CurrentRates(SlotMeasure{}, RULE_BAND);
    float const at4 = WorldTravel::SlotWorthPerHour(rates, 4);
    float const at8 = WorldTravel::SlotWorthPerHour(rates, 8);
    float const at20 = WorldTravel::SlotWorthPerHour(rates, 20);
    Check(at4 > at8 && at8 > at20 && at20 > 0.0f, "more free slots: a lower marginal slot worth");
    Check(at4 == 1000.0f, "slot worth at 4 free: (50 - 40) minutes x 100 copper");
    Check(WorldTravel::TripMinutesPerHour(HighLootRates(), 1) == WorldTravel::MINUTES_PER_HOUR,
          "trip minutes never exceed the hour");
    Check(WorldTravel::SlotWorthPerHour(rates, 0) == WorldTravel::SlotWorthPerHour(rates, 1), "0 free counts as 1");

    SlotRates lossy = rates;
    lossy.LostCopperPerHour = 1000.0f;
    Check(std::fabs(WorldTravel::SlotWorthPerHour(lossy, 4) - 1200.0f) < 0.01f,
          "a fifth of the losses counts for one slot at 4 free");

    Check(WorldTravel::BagWorth(rates, 4, 10, 10, 30) == 0, "a bag adding no slots is worth nothing");
    Check(WorldTravel::BagWorth(rates, 4, 8, 10, 30) == 0, "a smaller bag is worth nothing");
    Check(WorldTravel::BagWorth(rates, 4, 10, 6, 30) < WorldTravel::BagWorth(rates, 4, 10, 0, 30),
          "replacing a bag adds fewer slots than an empty bag slot");
}

void CheckBagPurchase()
{
    SlotRates const rates = HighLootRates();
    uint32_t const worth = WorldTravel::BagWorth(rates, FREE_SLOTS, BAG_SLOTS, 0, RULE_BAND.BagHorizonHours);

    BagBuyInput fair;
    fair.Price = FAIR_PRICE;
    fair.Worth = worth;
    fair.Gold = 30 * GOLD;
    fair.Reserve = TRAINING_RESERVE;
    fair.BudgetPercent = BUDGET_PERCENT;
    Check(WorldTravel::ShouldBuyBag(fair), "exit: 4 free slots, high loot rate: the 10-slot bag at a fair price");

    BagBuyInput dear = fair;
    dear.Price = 10 * FAIR_PRICE;
    Check(!WorldTravel::ShouldBuyBag(dear), "exit: refused at ten times the price");

    BagBuyInput poor = fair;
    poor.Gold = TRAINING_RESERVE + GOLD;
    Check(!WorldTravel::ShouldBuyBag(poor), "exit: refused when it would eat the training reserve");
    BagBuyInput noReserve = poor;
    noReserve.Reserve = 0;
    Check(WorldTravel::ShouldBuyBag(noReserve), "the same gold buys it without the reserve");

    BagBuyInput thrifty = poor;
    thrifty.ThriftPercent = 50;
    Check(WorldTravel::ShouldBuyBag(thrifty), "low thrift halves the reserve");
    thrifty.ThriftPercent = 150;
    thrifty.Gold = 14 * GOLD;
    Check(!WorldTravel::ShouldBuyBag(thrifty), "high thrift raises the reserve above the gold");

    BagBuyInput budget = fair;
    budget.Gold = TRAINING_RESERVE + 3 * GOLD;
    Check(!WorldTravel::ShouldBuyBag(budget), "one bag takes at most the budget share above the reserve");

    BagBuyInput noSlots = fair;
    noSlots.Worth = WorldTravel::BagWorth(rates, FREE_SLOTS, BAG_SLOTS, BAG_SLOTS, 30);
    noSlots.Price = 0;
    Check(!WorldTravel::ShouldBuyBag(noSlots), "a bag adding no slots is refused even for free");

    uint32_t const roomy = WorldTravel::BagWorth(rates, 30, BAG_SLOTS, 0, 30);
    Check(roomy < worth, "a bot with room values the same bag less");
}

TripInput FullBotTrip(uint32_t sellableSlots, float walkMinutes)
{
    TripInput in;
    in.Rates = WorldTravel::CurrentRates(SlotMeasure{}, RULE_BAND);
    in.SellableSlots = sellableSlots;
    in.WalkMinutes = walkMinutes;
    in.MinutesToNextStop = static_cast<float>(NEXT_STOP_MINUTES);
    return in;
}

void CheckErrands()
{
    // NQ29: the bags' level (BagsLevel) replaces the errand check's retry time; the trigger speaks at its crossings
    Check(WorldTravel::BagsLevel(WorldTravel::ERRAND_PRESSURE_PERCENT - 1, WorldTravel::ERRAND_PRESSURE_PERCENT) ==
                  WorldTravel::NeedLevel::None &&
              WorldTravel::BagsLevel(WorldTravel::ERRAND_PRESSURE_PERCENT, WorldTravel::ERRAND_PRESSURE_PERCENT) ==
                  WorldTravel::NeedLevel::Wanted &&
              WorldTravel::BagsLevel(100, WorldTravel::ERRAND_PRESSURE_PERCENT) == WorldTravel::NeedLevel::Pressing,
          "bags: none below the pressure, wanted at it, pressing when full");

    // Band 20-39 defaults: r 20, t 10, e 100; a full bot freeing 10 slots saves (60 - 200 / 11) minutes an hour
    Check(WorldTravel::TripWorthIt(FullBotTrip(10, 5.0f)),
          "exit: a full bot with many sellable stacks and a close vendor makes the trip");
    TripInput roomy = FullBotTrip(10, 1.0f);
    roomy.FreeSlots = 30;
    Check(!WorldTravel::TripWorthIt(roomy), "exit: plenty of free slots: no trip");
    Check(!WorldTravel::TripWorthIt(FullBotTrip(2, 1.0f)), "exit: two sellable stacks are not worth a trip");
    Check(WorldTravel::TripWorthIt(FullBotTrip(5, 2.0f)) && !WorldTravel::TripWorthIt(FullBotTrip(5, 5.0f)),
          "exit: five stacks are worth a 2-minute walk but not a 5-minute one (the trip cost beats the saving)");
    Check(!WorldTravel::TripWorthIt(FullBotTrip(10, WorldTravel::ERRAND_MAX_WALK_MINUTES + 0.5f)),
          "exit: no vendor beyond the longest walk");
    Check(!WorldTravel::TripWorthIt(FullBotTrip(0, 0.5f)), "nothing to sell: no trip");
    TripInput noStop = FullBotTrip(10, 1.0f);
    noStop.MinutesToNextStop = 0.0f;
    Check(!WorldTravel::TripWorthIt(noStop), "a next stop of 0 minutes: no trip just for selling");

    TripInput lossy = FullBotTrip(3, 1.0f);
    Check(!WorldTravel::TripWorthIt(lossy), "three stacks alone are not worth the trip");
    lossy.Rates.LostCopperPerHour = 2000.0f;
    Check(WorldTravel::TripWorthIt(lossy), "with loot lost for lack of space the same trip is worth it");

    Check(std::fabs(WorldTravel::WalkMinutes(420.0f, 7.0f) - 1.0f) < 0.001f, "420 yards at 7 yards a second: 1 minute");
    Check(!WorldTravel::TripWorthIt(FullBotTrip(10, WorldTravel::WalkMinutes(100.0f, 0.0f))),
          "a bot that cannot move makes no trip");

    SlotMeasure trips;
    WorldTravel::AddTripMinutes(trips, 6.0f);
    Check(trips.HasTrip && trips.TripMinutes == 6.0f, "the first errand sets t");
    WorldTravel::AddTripMinutes(trips, 4.0f);
    Check(trips.TripMinutes == 5.0f, "t is the average of the old value and the new trip");
    Check(WorldTravel::CurrentRates(trips, RULE_BAND).TripMinutes == 5.0f, "own t once measured");
    TripInput quick = FullBotTrip(5, 5.0f);
    quick.Rates = WorldTravel::CurrentRates(trips, RULE_BAND);
    Check(WorldTravel::TripWorthIt(quick), "a bot with short trips makes one the band's t refused");
}
// Greys are no stock (upkeep WU31, CS.15): mod-junk-to-gold sells and destroys a looted grey at once, so it fills no
// slot of the loot rate and no stack counts for a selling trip; a kept item is never destroyed for one
void CheckGreys()
{
    Check(WorldTravel::LootSlotsFilled(true, 1.0f) == 0.0f, "grey: a grey loot fills no slot");
    Check(WorldTravel::LootSlotsFilled(false, 1.0f) == 1.0f, "grey: a stored white loot fills its slot");
    Check(WorldTravel::LootSlotsFilled(false, 2.0f) == 2.0f, "grey: a white stack in two slots keeps its count");

    uint32_t const start = 1000;
    SlotMeasure greys;
    for (int loot = 0; loot < 12; ++loot)
        WorldTravel::AddLootSlots(greys, start, WorldTravel::LootSlotsFilled(true, 1.0f));
    WorldTravel::AddLootSlots(greys, start + WorldTravel::MS_PER_HOUR, 0.0f);
    Check(greys.HasOwn && greys.LootSlotsPerHour == 0.0f, "grey: a window of grey loots leaves the loot rate at 0");

    SlotMeasure mixed;
    for (int loot = 0; loot < 12; ++loot)
        WorldTravel::AddLootSlots(mixed, start, WorldTravel::LootSlotsFilled(loot % 3 == 0, 1.0f));
    WorldTravel::AddLootSlots(mixed, start + WorldTravel::MS_PER_HOUR, 0.0f);
    Check(mixed.HasOwn && mixed.LootSlotsPerHour == 8.0f, "grey: only the white loots of a window set the rate");

    Check(!WorldTravel::CountsAsSellable(true, true), "grey: a grey stack is no sellable stock");
    Check(WorldTravel::CountsAsSellable(false, true), "grey: a white vendor stack is sellable stock");
    Check(!WorldTravel::CountsAsSellable(false, false), "grey: a stack no vendor takes is not sellable");

    // A bag of ten stacks, nine of them grey: only the white one counts, so no trip for the greys alone
    uint32_t greyOnly = 0;
    uint32_t oneWhite = 0;
    uint32_t allWhite = 0;
    for (int stack = 0; stack < 10; ++stack)
    {
        greyOnly += WorldTravel::CountsAsSellable(true, true) ? 1 : 0;
        oneWhite += WorldTravel::CountsAsSellable(stack != 0, true) ? 1 : 0;
        allWhite += WorldTravel::CountsAsSellable(false, true) ? 1 : 0;
    }
    Check(greyOnly == 0 && oneWhite == 1, "grey: nine grey stacks and one white count one sellable stack");
    Check(!WorldTravel::TripWorthIt(FullBotTrip(greyOnly, 1.0f)), "grey: a bag of greys alone makes no trip");
    Check(WorldTravel::TripWorthIt(FullBotTrip(allWhite, 1.0f)), "grey: the same bag of white stacks opens the trip");

    // A grey loot into a full bag destroys nothing kept: a priceless or protected item is no victim, a lower-worth
    // item is one, and the loot must beat it
    uint32_t const greyWorth = 602;
    std::vector<SpaceCandidate> const kept = {{WorldTravel::WORTH_PRICELESS, false}, {5000, true}};
    Check(WorldTravel::LowestWorthVictim(kept) == WorldTravel::NO_VICTIM, "grey loot: no victim among kept items");
    std::vector<SpaceCandidate> const withJunk = {{WorldTravel::WORTH_PRICELESS, false}, {100, false}, {5000, false}};
    int32_t const victim = WorldTravel::LowestWorthVictim(withJunk);
    DestroyForSpaceInput world;
    world.LootWorth = greyWorth;
    world.VictimWorth = victim == WorldTravel::NO_VICTIM ? 0 : withJunk[victim].Worth;
    Check(victim == 1 && WorldTravel::ShouldDestroyFor(world), "grey loot: only the lower-worth item is destroyed");
    world.VictimWorth = 5000;
    Check(!WorldTravel::ShouldDestroyFor(world), "grey loot: a worthier item is not destroyed for it");
    world.VictimWorth = WorldTravel::WORTH_PRICELESS;
    Check(!WorldTravel::ShouldDestroyFor(world), "grey loot: a priceless item is not destroyed for it");
}
// Professions WR12: a material the bot's skill path uses counts at its use worth, above junk; an enchanter disenchants
// only when the materials are worth more than the item sells for; the outlet raises a sold item's worth for space
void CheckProfessionMaterials()
{
    uint32_t const junk = WorldTravel::ItemWorth(SpaceClass::Sell, 50, 0, 1);
    ItemFacts material;
    material.Used = true;
    uint32_t const wanted = WorldTravel::ItemWorth(WorldTravel::ClassifyForSpace(material), 5, 0, 10, 0, 40);
    Check(WorldTravel::ClassifyForSpace(material) == SpaceClass::Use && wanted == 400 && wanted > junk,
          "a wanted material is a use item at its path worth and outranks junk for space");
    Check(WorldTravel::ItemWorth(SpaceClass::Sell, 5, 0, 10) == 50, "an unwanted material sells at the vendor's price");

    std::vector<OutletYield> const dust = {{1.5, 120}, {0.25, 400}};
    uint32_t const worth = WorldTravel::DisenchantWorth(dust);
    Check(worth == 280, "a disenchant is worth its expected yields at their worth (1.5 x 120 + 0.25 x 400)");
    Check(WorldTravel::DisenchantPays(worth, 200) && !WorldTravel::DisenchantPays(worth, 280) &&
              !WorldTravel::DisenchantPays(worth, 500),
          "disenchant only when the materials are worth more than the item sells for (an equal worth sells)");
    Check(WorldTravel::ItemWorth(SpaceClass::Sell, 200, 0, 1, 0, 0, worth) == 280 &&
              WorldTravel::ItemWorth(SpaceClass::Sell, 500, 0, 1, 0, 0, worth) == 500 &&
              WorldTravel::ItemWorth(SpaceClass::Use, 200, 0, 1, 0, 300, worth) == 300,
          "the outlet raises only a sold item's worth, and only when it beats the vendor");
    Check(WorldTravel::YieldWorthEach(0, 30, 0) == 30 && WorldTravel::YieldWorthEach(90, 30, 0) == 90 &&
              WorldTravel::YieldWorthEach(0, 30, 500) == 500 && WorldTravel::YieldWorthEach(900, 30, 500) == 900,
          "a yield is worth the bot's use, the vendor's price or a listing's proceeds (WA7a), the most of them");

    // seeded search: the decision is exactly "materials worth more", and the outlet never lowers a worth
    uint32_t state = 20261120;
    auto next = [&state](uint32_t range)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return range ? state % range : 0;
    };
    uint32_t violations = 0;
    uint32_t paid = 0;
    constexpr uint32_t ROUNDS = 5000;
    for (uint32_t round = 0; round < ROUNDS; ++round)
    {
        std::vector<OutletYield> yields;
        uint32_t const count = next(4);
        double expected = 0.0;
        for (uint32_t i = 0; i < count; ++i)
        {
            OutletYield const yield{static_cast<double>(next(400)) / 100.0, next(2000)};
            expected += yield.expected * yield.worthEach;
            yields.push_back(yield);
        }
        uint32_t const sell = next(3000);
        uint32_t const each = WorldTravel::DisenchantWorth(yields);
        bool const pays = WorldTravel::DisenchantPays(each, sell);
        paid += pays ? 1 : 0;
        uint32_t const space = WorldTravel::ItemWorth(SpaceClass::Sell, sell, 0, 1, 0, 0, each);
        violations += (std::fabs(each - expected) > 1.0 || pays != (each > sell) || space != std::max(each, sell));
    }
    std::cout << "disenchant search (seed 20261120, " << ROUNDS << " items): " << paid << " disenchanted, "
              << violations << " violations\n";
    Check(violations == 0 && paid > 0 && paid < ROUNDS, "search: disenchant exactly when the materials are worth more");

    // WA7a (PLAN 3.7): the auction's proceeds as the outlet's other buyer. Without a market price (0) a yield's worth
    // is the vendor-only one (the larger of the use and the vendor); a market price never lowers the outlet's worth.
    // Control: the proceeds replacing the other prices instead of competing with them
    auto const replacing = [](uint32_t use, uint32_t vendor, uint32_t other)
    { return other ? other : std::max(use, vendor); };
    uint32_t changed = 0;
    uint32_t lowered = 0;
    uint32_t raised = 0;
    uint32_t caught = 0;
    for (uint32_t round = 0; round < ROUNDS; ++round)
    {
        std::vector<OutletYield> plain;
        std::vector<OutletYield> priced;
        std::vector<OutletYield> control;
        uint32_t const count = 1 + next(3);
        for (uint32_t i = 0; i < count; ++i)
        {
            double const expected = static_cast<double>(next(400)) / 100.0;
            uint32_t const use = next(2) ? next(800) : 0;
            uint32_t const vendor = next(300);
            uint32_t const other = next(3) ? 0 : next(1500);
            changed += WorldTravel::YieldWorthEach(use, vendor, 0) != std::max(use, vendor) ? 1 : 0;
            plain.push_back({expected, WorldTravel::YieldWorthEach(use, vendor, 0)});
            priced.push_back({expected, WorldTravel::YieldWorthEach(use, vendor, other)});
            control.push_back({expected, replacing(use, vendor, other)});
        }
        uint32_t const before = WorldTravel::DisenchantWorth(plain);
        uint32_t const after = WorldTravel::DisenchantWorth(priced);
        lowered += after < before ? 1 : 0;
        raised += after > before ? 1 : 0;
        caught += WorldTravel::DisenchantWorth(control) < before ? 1 : 0;
    }
    std::cout << "outlet market search (" << ROUNDS << " items): " << raised << " raised by a market price, " << changed
              << " changed without one, " << lowered << " lowered; control replacing: " << caught << " lowered\n";
    Check(changed == 0 && lowered == 0 && raised > 0,
          "search: a market price never lowers the disenchant outlet, and without one it is the vendor-only worth");
    Check(caught > 0, "control replacing: proceeds that replace the other prices lower an outlet");
}
}  // namespace

// NQ23: one answer to what a vendor visit sells. The count (one walk, SaleWalk) and the sale (which counts the bags
// again at each stack) free the same stacks, whatever is kept
void CheckSaleKeeps()
{
    using WorldTravel::SaleKeep;
    using WorldTravel::SaleKeeps;
    struct Result
    {
        uint32_t counted = 0;  // the stacks the count calls sold whole
        uint32_t freed = 0;    // the stacks the sale leaves empty
        uint32_t sold = 0;     // units sold
        SaleKeep why = SaleKeep::None;
    };
    auto const run = [](SaleKeeps const& keeps, std::vector<uint32_t> bags)
    {
        Result result;
        uint32_t carried = 0;
        for (uint32_t stack : bags)
            carried += stack;
        WorldTravel::SaleWalk walk{keeps, carried};
        for (uint32_t stack : bags)
        {
            WorldTravel::SaleAnswer const answer = walk.Take(stack);
            result.counted += answer.Sell == stack;
            if (answer.Why != SaleKeep::None)
                result.why = answer.Why;
        }
        for (uint32_t& stack : bags)
        {
            uint32_t now = 0;
            for (uint32_t other : bags)
                now += other;
            uint32_t const sell = WorldTravel::SaleOf(keeps, stack, now).Sell;
            stack -= sell;
            result.sold += sell;
            result.freed += sell && !stack;
        }
        return result;
    };
    auto const is = [](Result const& result, uint32_t stacks, uint32_t units, SaleKeep why)
    { return result.counted == stacks && result.freed == stacks && result.sold == units && result.why == why; };

    SaleKeeps quest;
    quest.Quest = 40;
    SaleKeeps reagent;
    reagent.Reagent = 40;
    SaleKeeps stock;
    stock.Stock = 40;
    SaleKeeps marked;
    marked.Marked = 40;
    SaleKeeps ordered;
    ordered.Ordered = 40;
    std::vector<std::pair<SaleKeeps, SaleKeep>> const kinds = {{quest, SaleKeep::Quest},
                                                               {reagent, SaleKeep::Reagent},
                                                               {stock, SaleKeep::Stock},
                                                               {marked, SaleKeep::Marked},
                                                               {ordered, SaleKeep::Ordered}};
    for (auto const& [keeps, why] : kinds)
    {
        std::string const name = WorldTravel::SaleKeepWord(why);
        Check(is(run(keeps, {20, 20}), 0, 0, why), "sale " + name + ": all kept sells and counts nothing");
        Check(is(run(keeps, {20, 20, 5}), 0, 5, why),
              "sale " + name + ": an excess below one stack sells part and frees no slot");
        Check(is(run(keeps, {5, 20, 20}), 1, 5, why), "sale " + name + ": a stack that is the excess is sold whole");
        Check(is(run(keeps, {20, 20, 20, 7}), 1, 27, why),
              "sale " + name + ": several stacks, one whole and one partly, by a running total");
    }
    Check(is(run(SaleKeeps{}, {20, 7}), 2, 27, SaleKeep::None), "sale: nothing kept sells every stack whole");
    SaleKeeps most;
    most.Quest = 5;
    most.Reagent = 40;
    most.Stock = 10;
    Check(is(run(most, {20, 20, 20}), 1, 20, SaleKeep::Reagent), "sale: the largest keep holds and names the reason");
    most.Marked = 60;
    Check(is(run(most, {20, 20, 20}), 0, 0, SaleKeep::Marked),
          "sale: what came from the guild bank is first what the bot keeps anyway, then kept beyond it");
    most.Marked = 0;
    most.Ordered = 10;
    Check(is(run(most, {20, 20, 20}), 0, 10, SaleKeep::Ordered),
          "sale: what is held for a guild order is kept on top of the bot's own");
}

// Planner PN49 (PN.53): the kept stock is what a full bag gives up last; the units beyond it are ordinary items
void CheckKeptStock()
{
    using WorldTravel::KeptStockFacts;
    using WorldTravel::KeptUnits;
    KeptStockFacts stone;
    stone.Hearthstone = true;
    Check(KeptUnits(stone, 0, 1) == 1, "kept stock: the hearthstone, with no stock to keep");

    KeptStockFacts ammo;
    ammo.UsableAmmo = true;
    Check(KeptUnits(ammo, 1000, 600) == 600, "kept stock: usable ammunition below the stock is kept whole");
    Check(KeptUnits(ammo, 1000, 1400) == 1000, "kept stock: usable ammunition beyond the stock keeps the stock");
    Check(KeptUnits(KeptStockFacts{}, 1000, 600) == 0, "kept stock: ammunition the bot does not shoot is not kept");

    KeptStockFacts water;
    water.Provision = true;
    Check(KeptUnits(water, 40, 5) == 5, "kept stock: water within the stock is kept");
    Check(KeptUnits(water, 40, 55) == 40, "kept stock: water above the stock keeps the stock, the rest may go");
    Check(KeptUnits(water, 0, 5) == 0, "kept stock: water demand keeps none of is not kept");
    Check(KeptUnits(KeptStockFacts{}, 40, 5) == 0, "kept stock: an item no keeper decides is not kept");

    // The loot destroy's walk (LootAction DestroyForLoot): a stack the kept units reach into stays whole, the later
    // stacks of the item may go; space then passes over every kept stack and takes the junk
    uint32_t left = KeptUnits(water, 40, 20 + 20 + 15);
    std::vector<bool> keptStacks;
    for (uint32_t const stack : {20u, 20u, 15u})
        keptStacks.push_back(WorldTravel::TakeKeptStack(left, stack));
    Check(keptStacks == std::vector<bool>{true, true, false}, "kept stock: the stacks beyond the stock may go");
    left = KeptUnits(water, 30, 20 + 20);
    keptStacks.clear();
    for (uint32_t const stack : {20u, 20u})
        keptStacks.push_back(WorldTravel::TakeKeptStack(left, stack));
    Check(keptStacks == std::vector<bool>{true, true}, "kept stock: a stack the kept units reach into stays whole");

    std::vector<SpaceCandidate> bags = {{5, true}, {30, false}, {1, true}};  // water kept, junk, the stone
    Check(WorldTravel::LowestWorthVictim(bags) == 1, "kept stock: a full bag's destroy takes the junk, not the water");
}

// What no full bag of a bot without possessions gives up, by what the item is
void CheckWhatStays()
{
    using WorldTravel::RoomFacts;
    using WorldTravel::StaysInBags;
    RoomFacts sold;
    sold.Usable = true;
    sold.VendorPrice = true;
    auto const with = [&sold](bool RoomFacts::* fact)
    {
        RoomFacts facts = sold;
        facts.*fact = true;
        return facts;
    };
    Check(!StaysInBags(sold), "a thing a vendor buys may go");
    Check(StaysInBags(with(&RoomFacts::OwnedQuestItem)), "an owned quest item stays");
    Check(!StaysInBags(with(&RoomFacts::QuestItem)), "a quest item the bot does not own may go");
    Check(StaysInBags(with(&RoomFacts::Tool)), "a profession's tool stays");
    Check(StaysInBags(with(&RoomFacts::Bag)), "a bag stays");
    Check(StaysInBags(with(&RoomFacts::Key)), "a key stays");
    Check(StaysInBags(with(&RoomFacts::Hearthstone)), "the hearthstone stays");
    Check(StaysInBags(with(&RoomFacts::Charter)), "a guild charter stays");
    Check(StaysInBags(with(&RoomFacts::Conjured)), "a conjured thing the bot uses stays");
    RoomFacts priceless = sold;
    priceless.VendorPrice = false;
    Check(StaysInBags(priceless), "a thing no vendor buys stays");
    priceless.QuestItem = true;
    Check(!StaysInBags(priceless), "an unowned quest item without a price may go");
    RoomFacts conjured;
    conjured.Conjured = true;
    Check(!StaysInBags(conjured), "a conjured thing the bot cannot use may go, though no vendor buys it");
}

int main()
{
    CheckWhatStays();
    CheckBands();
    CheckEarnBounds();
    CheckItemWorth();
    CheckDestroy();
    CheckLootOrder();
    CheckMeasure();
    CheckTravel();
    CheckSlotWorth();
    CheckBagPurchase();
    CheckErrands();
    CheckGreys();
    CheckSaleKeeps();
    CheckKeptStock();
    CheckProfessionMaterials();

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
