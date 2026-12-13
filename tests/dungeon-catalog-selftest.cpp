/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the dungeon catalogue's rules (src/Ai/World/Rpg/DungeonCatalogRules.h, dungeons WD5b). The
// invariants of plan section 3.3 are written first, apart from the rules they check; table cases and a search over
// generated rows, facts and vendors (the seed is printed; argv[1] replays it) then look for a counterexample to each:
// 1. an accepted offered entry has run minutes above 0, so it is never without minutes for a faction that walks or
//    has the finder;
// 2. no accepted row outside the Classic five-player finder dungeons, with a trigger to another map, a reach word
//    out of range or a number that is negative or not finite;
// 3. no provisions place beyond the bound, of the other side, or whose food needs reputation, currency or a level
//    above the band's lowest; and the nearest such vendor within the bound is never missed;
// 4. the wish's facts carry the entry's map, band, offer and figures; the finder only for the finder's reach.

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "DungeonCatalogRules.h"
#include "DungeonWishRules.h"

using namespace DungeonCatalog;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

constexpr float NOT_A_NUMBER = std::numeric_limits<float>::quiet_NaN();
constexpr float ENDLESS = std::numeric_limits<float>::infinity();
constexpr std::uint64_t SEED = 0x5D0C47A1u;

// ---- The invariants, written apart from the rules they check ----

bool FiniteNonNegative(float value) { return std::isfinite(value) && value >= 0.0f; }

// Invariant 2: what an accepted row must satisfy
bool RowSound(Row const& row, FinderFacts const& finder, TriggerFacts const& trigger)
{
    return finder.found && finder.typeId == 1 && finder.difficulty == 0 && finder.expansion == 0 &&
           finder.groupId == 1 && finder.minLevel > 0 && finder.minLevel <= finder.maxLevel && finder.maxLevel <= 255 &&
           trigger.found && trigger.targetMapId == finder.mapId && row.reach[0] <= 2 && row.reach[1] <= 2 &&
           FiniteNonNegative(row.runMinutes) && FiniteNonNegative(row.wipeRate) &&
           (!row.offered || row.runMinutes > 0.0f);
}

// Invariant 1: an offered entry has minutes for a faction with a way in
bool OfferedHasMinutes(Entry const& entry, Team team, float walkMinutes)
{
    DungeonWish::Dungeon const dungeon = ToWish(entry, team, true, walkMinutes);
    bool const way = (std::isfinite(walkMinutes) && walkMinutes >= 0.0f) || entry.ReachOf(team) == Reach::Finder;
    return !entry.row.offered || !way || DungeonWish::Minutes(dungeon, DungeonWish::Tuning{}).has_value();
}

// A generated vendor for invariant 3: its food offers and its side
struct FoodOffer
{
    bool goldOnly = true;
    std::uint32_t requiredFaction = 0;
    std::uint32_t requiredLevel = 0;
};

enum class Side : std::uint8_t
{
    None,
    Neutral,
    Alliance,
    Horde
};

struct Vendor
{
    std::uint32_t entry = 0;
    Side side = Side::Neutral;
    float distance = 0.0f;
    std::vector<FoodOffer> offers;
};

bool ServesModel(Side side, Team team)
{
    return side == Side::Neutral || (team == Team::Alliance ? side == Side::Alliance : side == Side::Horde);
}

bool HasUsableFood(Vendor const& vendor, std::uint32_t bandMinLevel)
{
    for (FoodOffer const& offer : vendor.offers)
        if (offer.goldOnly && offer.requiredFaction == 0 && offer.requiredLevel <= bandMinLevel)
            return true;
    return false;
}

// The loader's choice composed of the rules, as DungeonCatalog.cpp composes it with the vendor index's nearest
std::optional<Vendor> PickByRules(std::vector<Vendor> const& vendors, Team team, std::uint32_t bandMinLevel)
{
    std::optional<Vendor> best;
    for (Vendor const& vendor : vendors)
    {
        bool sellsFood = false;
        for (FoodOffer const& offer : vendor.offers)
            sellsFood =
                sellsFood || FoodOfferCounts(offer.goldOnly, offer.requiredFaction, offer.requiredLevel, bandMinLevel);
        if (!KeepsVendor(sellsFood, ServesModel(vendor.side, team)) || !WithinBound(vendor.distance))
            continue;
        if (!best || vendor.distance < best->distance)
            best = vendor;
    }
    return best;
}

// ---- Table cases ----

FinderFacts BaseFinder()
{
    FinderFacts finder;
    finder.found = true;
    finder.name = "test dungeon";
    finder.mapId = 389;
    finder.minLevel = 13;
    finder.maxLevel = 18;
    finder.typeId = FINDER_TYPE_DUNGEON;
    finder.difficulty = FINDER_DIFFICULTY_NORMAL;
    finder.expansion = FINDER_EXPANSION_CLASSIC;
    finder.groupId = FINDER_GROUP_CLASSIC;
    return finder;
}

TriggerFacts BaseTrigger()
{
    TriggerFacts trigger;
    trigger.found = true;
    trigger.mapId = 1;
    trigger.x = 1811.0f;
    trigger.y = -4410.0f;
    trigger.z = -18.0f;
    trigger.targetMapId = 389;
    trigger.targetX = 3.8f;
    trigger.targetY = -14.8f;
    trigger.targetZ = -17.8f;
    return trigger;
}

Row BaseRow()
{
    Row row;
    row.id = 4;
    row.trigger = 2230;
    row.runMinutes = 23.0f;
    row.wipeRate = 0.0f;
    row.offered = true;
    return row;
}

void Refusals()
{
    FinderFacts const finder = BaseFinder();
    TriggerFacts const trigger = BaseTrigger();
    Row const row = BaseRow();
    Check(CheckRow(row, finder, trigger) == RowRefusal::None, "a sound row is accepted");

    FinderFacts missing = finder;
    missing.found = false;
    Check(CheckRow(row, missing, trigger) == RowRefusal::UnknownId, "an unknown finder id is refused");

    for (int field = 0; field < 6; ++field)
    {
        FinderFacts other = finder;
        if (field == 0)
            other.typeId = 2;  // a raid
        else if (field == 1)
            other.difficulty = 1;  // heroic
        else if (field == 2)
            other.expansion = 1;  // Outland
        else if (field == 3)
            other.groupId = 2;
        else if (field == 4)
            other.minLevel = 0;
        else
            other.minLevel = other.maxLevel + 1;
        Check(CheckRow(row, other, trigger) == RowRefusal::NotClassicParty,
              "not a Classic five-player dungeon: field " + std::to_string(field));
    }

    TriggerFacts noTrigger = trigger;
    noTrigger.found = false;
    Check(CheckRow(row, finder, noTrigger) == RowRefusal::UnknownTrigger, "an unknown trigger is refused");
    TriggerFacts elsewhere = trigger;
    elsewhere.targetMapId = 43;
    Check(CheckRow(row, finder, elsewhere) == RowRefusal::TriggerElsewhere, "a trigger to another map is refused");
    TriggerFacts badPlace = trigger;
    badPlace.z = NOT_A_NUMBER;
    Check(CheckRow(row, finder, badPlace) == RowRefusal::TriggerElsewhere, "a trigger without a place is refused");

    Row badReach = row;
    badReach.reach[1] = 3;
    Check(CheckRow(badReach, finder, trigger) == RowRefusal::BadReach, "a reach word out of range is refused");

    for (float const bad : {-1.0f, NOT_A_NUMBER, ENDLESS})
    {
        Row minutes = row;
        minutes.runMinutes = bad;
        Check(CheckRow(minutes, finder, trigger) == RowRefusal::BadNumber, "bad run minutes are refused");
        Row wipes = row;
        wipes.wipeRate = bad;
        Check(CheckRow(wipes, finder, trigger) == RowRefusal::BadNumber, "a bad wipe rate is refused");
    }

    Row unmeasured = row;
    unmeasured.runMinutes = 0.0f;
    Check(CheckRow(unmeasured, finder, trigger) == RowRefusal::OfferedUnmeasured,
          "an offered row without run minutes is refused");
    unmeasured.offered = false;
    Check(CheckRow(unmeasured, finder, trigger) == RowRefusal::None, "an unoffered unmeasured row is kept");

    for (std::size_t word = 0; word < ROW_REFUSAL_WORDS.size(); ++word)
        Check(word == 0 ? ROW_REFUSAL_WORDS[word].empty() : !ROW_REFUSAL_WORDS[word].empty(),
              "every refusal has a word");
}

void FoodRules()
{
    Check(FoodOfferCounts(true, 0, 0, 13), "plain food counts");
    Check(FoodOfferCounts(true, 0, 13, 13), "food for the band's lowest level counts");
    Check(!FoodOfferCounts(true, 0, 14, 13), "food above the band's lowest level does not count");
    Check(!FoodOfferCounts(false, 0, 0, 13), "food for currency does not count");
    Check(!FoodOfferCounts(true, 72, 0, 13), "food behind a reputation does not count");
    Check(KeepsVendor(true, true) && !KeepsVendor(true, false) && !KeepsVendor(false, true), "the vendor's keep");
    Check(WithinBound(0.0f) && WithinBound(PROVISIONS_BOUND), "the bound holds its edge");
    Check(!WithinBound(PROVISIONS_BOUND + 0.5f) && !WithinBound(-1.0f) && !WithinBound(NOT_A_NUMBER) &&
              !WithinBound(ENDLESS),
          "beyond the bound or no distance");

    // The nearest vendor of the other side or with only reputation food loses to a farther one that serves
    std::vector<Vendor> vendors = {
        {1, Side::Horde, 50.0f, {{true, 0, 0}}},
        {2, Side::Alliance, 80.0f, {{true, 529, 0}}},
        {3, Side::Neutral, 300.0f, {{true, 0, 5}}},
        {4, Side::Alliance, 200.0f, {{true, 0, 0}}},
    };
    std::optional<Vendor> const alliance = PickByRules(vendors, Team::Alliance, 13);
    Check(alliance && alliance->entry == 4, "the alliance's place is its own nearest with plain food");
    std::optional<Vendor> const horde = PickByRules(vendors, Team::Horde, 13);
    Check(horde && horde->entry == 1, "the horde's place is its own vendor");
    vendors = {{5, Side::Neutral, PROVISIONS_BOUND + 1.0f, {{true, 0, 0}}}};
    Check(!PickByRules(vendors, Team::Alliance, 13), "no place just beyond the bound");
}

Entry BaseEntry() { return EntryOf(BaseRow(), BaseFinder(), BaseTrigger()); }

void Wish()
{
    Entry entry = BaseEntry();
    // Dungeons WD6a: the entry keeps the outside point and the teleport's arrival point, the end of a trip in
    Check(entry.outsideMapId == 1 && entry.x == 1811.0f && entry.z == -18.0f && entry.mapId == 389 &&
              entry.insideX == 3.8f && entry.insideY == -14.8f && entry.insideZ == -17.8f,
          "the entry keeps the trigger's outside point and its arrival point inside");
    entry.row.reach = {static_cast<std::uint8_t>(Reach::Walk), static_cast<std::uint8_t>(Reach::Finder)};
    DungeonWish::Dungeon const alliance = ToWish(entry, Team::Alliance, true, 12.0f);
    Check(alliance.map == 389 && alliance.minLevel == 13 && alliance.maxLevel == 18 && alliance.offered &&
              alliance.tierOpen && alliance.walkMinutes == 12.0f && !alliance.finder && alliance.runMinutes == 23.0f &&
              alliance.wipeRate == 0.0f,
          "the wish carries the entry's facts");
    DungeonWish::Dungeon const horde = ToWish(entry, Team::Horde, false, -1.0f);
    Check(horde.finder && !horde.tierOpen && horde.walkMinutes < 0.0f, "the horde has the finder, no walk");
    Check(DungeonWish::Minutes(horde, DungeonWish::Tuning{}).has_value(), "the finder gives minutes");

    // Dungeons WD6c: a finder row's party meets in the capital nearest to the asker, a walk row's as before
    entry.provisions[static_cast<std::size_t>(Team::Horde)] = Provisions{};
    entry.provisions[static_cast<std::size_t>(Team::Horde)].found = true;
    entry.provisions[static_cast<std::size_t>(Team::Horde)].mapId = 1;
    entry.provisions[static_cast<std::size_t>(Team::Horde)].x = 1700.0f;
    std::vector<Meeting> const capitals = {
        {0, 1500.0f, 200.0f, 10.0f}, {1, 1600.0f, -4400.0f, 10.0f}, {1, 9900.0f, 2300.0f, 1300.0f}};
    Meeting const near = MeetingOf(entry, Team::Horde, capitals, {1, 1800.0f, -4000.0f, 0.0f});
    Check(near.mapId == 1 && near.x == 1600.0f, "a finder row meets in the asker's nearest capital on its map");
    Meeting const away = MeetingOf(entry, Team::Horde, capitals, {530, 0.0f, 0.0f, 0.0f});
    Check(away.mapId == 0 && away.x == 1500.0f, "an asker on a map without a capital meets in the first capital");
    Meeting const none = MeetingOf(entry, Team::Horde, {}, {1, 1800.0f, -4000.0f, 0.0f});
    Check(none.mapId == 1 && none.x == 1700.0f, "no capitals: the finder row meets as before");
    Meeting const walk = MeetingOf(entry, Team::Alliance, capitals, {1, 1800.0f, -4000.0f, 0.0f});
    Check(walk.mapId == 1 && walk.x == 1811.0f, "a walk row meets at its provisions or entrance, not a capital");
    entry.row.reach = {9, 0};
    Check(entry.ReachOf(Team::Alliance) == Reach::Unknown, "a reach out of range reads as unknown");
    Check(entry.outsideMapId == 1 && entry.x == 1811.0f, "the entry keeps the outside position");
}

// ---- The search ----

struct Rng
{
    std::uint64_t state;
    std::uint64_t Next()
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    std::uint32_t Below(std::uint32_t n) { return static_cast<std::uint32_t>(Next() % n); }
    float Uniform(float low, float high) { return low + (high - low) * static_cast<float>(Next() % 10001) / 10000.0f; }
    bool Chance(std::uint32_t percent) { return Below(100) < percent; }
};

float NumberOf(Rng& rng)
{
    switch (rng.Below(8))
    {
        case 0:
            return 0.0f;
        case 1:
            return -rng.Uniform(0.1f, 10.0f);
        case 2:
            return NOT_A_NUMBER;
        case 3:
            return ENDLESS;
        default:
            return rng.Uniform(0.0f, 90.0f);
    }
}

void Search(std::uint64_t seed)
{
    std::cout << "dungeon-catalog: seed " << seed << "\n";
    Rng rng{seed ? seed : 1};
    std::uint32_t accepted = 0;
    std::uint32_t withPlace = 0;
    for (int round = 0; round < 20000; ++round)
    {
        FinderFacts finder = BaseFinder();
        finder.found = rng.Chance(95);
        finder.typeId = rng.Chance(85) ? 1 : rng.Below(7);
        finder.difficulty = rng.Chance(85) ? 0 : rng.Below(3);
        finder.expansion = rng.Chance(85) ? 0 : rng.Below(3);
        finder.groupId = rng.Chance(85) ? 1 : rng.Below(5);
        finder.minLevel = rng.Below(70);
        finder.maxLevel = finder.minLevel + rng.Below(15) - (rng.Chance(10) ? 20 : 0);
        TriggerFacts trigger = BaseTrigger();
        trigger.found = rng.Chance(95);
        trigger.targetMapId = rng.Chance(90) ? finder.mapId : rng.Below(600);
        Row row = BaseRow();
        row.runMinutes = NumberOf(rng);
        row.wipeRate = NumberOf(rng);
        row.reach = {static_cast<std::uint8_t>(rng.Below(4)), static_cast<std::uint8_t>(rng.Below(4))};
        row.offered = rng.Chance(50);

        bool const accept = CheckRow(row, finder, trigger) == RowRefusal::None;
        Check(!accept || RowSound(row, finder, trigger),
              "invariant 2: an accepted row is sound (round " + std::to_string(round) + ")");
        Check(accept || !RowSound(row, finder, trigger),
              "a sound row is never refused (round " + std::to_string(round) + ")");
        if (!accept)
            continue;
        ++accepted;

        Entry const entry = EntryOf(row, finder, trigger);
        float const walk = rng.Chance(50) ? rng.Uniform(0.0f, 40.0f) : (rng.Chance(50) ? -1.0f : NOT_A_NUMBER);
        for (Team const team : {Team::Alliance, Team::Horde})
        {
            Check(OfferedHasMinutes(entry, team, walk),
                  "invariant 1: an offered entry has minutes (round " + std::to_string(round) + ")");
            DungeonWish::Dungeon const wish = ToWish(entry, team, true, walk);
            Check(wish.map == entry.mapId && wish.minLevel == entry.minLevel && wish.maxLevel == entry.maxLevel &&
                      wish.offered == row.offered && wish.finder == (entry.ReachOf(team) == Reach::Finder),
                  "invariant 4: the wish carries the entry (round " + std::to_string(round) + ")");
        }

        std::vector<Vendor> vendors(rng.Below(8));
        for (std::size_t i = 0; i < vendors.size(); ++i)
        {
            Vendor& vendor = vendors[i];
            vendor.entry = static_cast<std::uint32_t>(i + 1);
            vendor.side = static_cast<Side>(rng.Below(4));
            vendor.distance = rng.Chance(5) ? NOT_A_NUMBER : rng.Uniform(0.0f, 2.0f * PROVISIONS_BOUND);
            vendor.offers.resize(rng.Below(3));
            for (FoodOffer& offer : vendor.offers)
            {
                offer.goldOnly = rng.Chance(85);
                offer.requiredFaction = rng.Chance(85) ? 0 : 529;
                offer.requiredLevel = rng.Chance(60) ? 0 : rng.Below(70);
            }
        }
        for (Team const team : {Team::Alliance, Team::Horde})
        {
            std::optional<Vendor> const pick = PickByRules(vendors, team, finder.minLevel);
            if (pick)
            {
                ++withPlace;
                Check(pick->distance >= 0.0f && pick->distance <= PROVISIONS_BOUND,
                      "invariant 3: the place is within the bound (round " + std::to_string(round) + ")");
                Check(ServesModel(pick->side, team),
                      "invariant 3: the place serves the faction (round " + std::to_string(round) + ")");
                Check(HasUsableFood(*pick, finder.minLevel),
                      "invariant 3: the place sells usable food (round " + std::to_string(round) + ")");
            }
            for (Vendor const& vendor : vendors)
            {
                bool const qualifies = ServesModel(vendor.side, team) && HasUsableFood(vendor, finder.minLevel) &&
                                       FiniteNonNegative(vendor.distance) && vendor.distance <= PROVISIONS_BOUND;
                Check(
                    !qualifies || (pick && pick->distance <= vendor.distance),
                    "invariant 3: the nearest qualifying vendor is never missed (round " + std::to_string(round) + ")");
            }
        }
    }
    Check(accepted > 1000 && withPlace > 1000, "the search reached accepted rows and places");
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint64_t seed = SEED;
    if (argc > 1)
        seed = std::strtoull(argv[1], nullptr, 0);

    Refusals();
    FoodRules();
    Wish();
    Search(seed);

    std::cout << "dungeon-catalog: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
