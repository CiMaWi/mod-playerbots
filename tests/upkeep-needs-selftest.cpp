/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone harness of the upkeep needs rules (src/Ai/World/Rpg/UpkeepNeedRules.h): bots on a synthetic upkeep
// index, each scenario printing its decisions - repair before food when gold is short, ammo for hunters and no water
// for mages, training due by levels behind and thoroughness, riding by worth at 20 and 40 and later for a bot that
// rarely travels, artisan riding for a rich level-80 collector only, the reserve growing towards an expensive level
// and the shortfall, the unknown pet diet, and gold+currency mounts never priced. Class mounts and Swift Flight Form
// come with training once the riding rank is known; a collector's want never moves the reserve; a frugal bot never
// buys a rank and reports a shortfall in the same list. The repair need (WU5): due below 30 % or with a broken item,
// an errand of its own when the gold pays a worn item, and short gold repairs first.
// Shopping (WU6): ammo of the ranged weapon's type only, a due stock as an errand of its own when the gold pays a lot,
// the shopping list in the fixed order within each need's funded share, the vendor covering the most due needs (the
// nearest on a tie, repairers only for a repair), and the use per hour measured from stock falls between visits.
#include <algorithm>
#include <cstdlib>
#include <functional>
#include <random>
#include <string_view>

#include "GuildGiftRules.h"
#include "NeedGoalBridge.h"
#include "SkillPathBridge.h"
#include "SkillPathTypes.h"
#include "StrengthRead.h"
#include "UnspentRules.h"
#include "upkeep-fixture.h"

namespace
{

Need const* Find(NeedList const& list, NeedOrder order, UpkeepStock stock = UpkeepStock::Count)
{
    for (Need const& need : list.needs)
        if (need.order == order && (stock == UpkeepStock::Count || need.stock == stock))
            return &need;
    return nullptr;
}

RankValue const* Rank(NeedList const& list, std::uint32_t spell)
{
    for (RankValue const& value : list.ranks)
        if (value.rank.spellId == spell)
            return &value;
    return nullptr;
}

bool Buys(NeedList const& list, std::uint32_t spell)
{
    RankValue const* value = Rank(list, spell);
    return value && value->bought && Find(list, NeedOrder::Riding);
}

void RepairBeforeFood(UpkeepIndex const& index)
{
    std::cout << "Scenario: broken gear and little gold\n";
    Snapshot bot = Bot(index, CLASS_WARRIOR, 30, 60, 30);
    bot.brokenItems = 1;
    bot.lowestDurabilityPercent = 0;
    bot.repairCost = 45;
    SetStock(bot, UpkeepStock::Food, 0);
    NeedList const list = Show("warrior, 60 copper, repair 45 copper, no food", bot, index, Rates(30));
    Need const* repair = Find(list, NeedOrder::Repair);
    Need const* food = Find(list, NeedOrder::FoodWater, UpkeepStock::Food);
    Check(repair && food && &list.needs.front() == repair, "repair is first in the list");
    Check(repair && repair->due && repair->funded == repair->copper, "the repair is due and paid in full");
    Check(food && food->due && food->funded == 15 && food->funded < food->copper,
          "food gets only what is left after the repair");
    Check(food && food->item == ITEM_GOOD_BREAD, "food is the best bread for the level");
}

// Professions WR15 (PLAN 3.11): the food a cook's path cooks from its own meat counts as carried
void CookedFood(UpkeepIndex const& index)
{
    std::cout << "Scenario: a cook with raw meat and no food\n";
    Snapshot bot = Bot(index, CLASS_WARRIOR, 30, 5000, 30);
    SetStock(bot, UpkeepStock::Food, 0);
    NeedRates rates = Rates(30);
    NeedList const none = Show("warrior, no food", bot, index, rates);
    Need const* hungry = Find(none, NeedOrder::FoodWater, UpkeepStock::Food);
    std::uint32_t const target = StockTarget(bot, rates, UpkeepStock::Food);
    Check(hungry && hungry->units == target, "without a path the food need is its whole target");
    rates.pathFood = target;
    NeedList const cooked = Show("warrior, no food, its path cooks the target", bot, index, rates);
    Check(!Find(cooked, NeedOrder::FoodWater, UpkeepStock::Food), "no food need while the cook makes its target");
    rates.pathFood = target / 2;
    NeedList const half = Show("warrior, no food, its path cooks half the target", bot, index, rates);
    Need const* rest = Find(half, NeedOrder::FoodWater, UpkeepStock::Food);
    Check(rest && rest->units == target - target / 2 && !rest->due,
          "the rest of the target is a need; not due while the cooked half covers the low share");
}

// NQ29 (NQ.17, plan 3.7 rule 1): the levels' table, each need's level from its one function
void NeedLevelsTable()
{
    std::cout << "Scenario: the needs' levels (none, wanted, pressing, blocking)\n";
    using WorldTravel::NeedLevel;
    using WorldTravel::NeedLevelWord;
    struct RepairCase
    {
        std::uint8_t broken;
        std::uint8_t lowest;
        std::uint64_t cheapest;
        std::uint64_t money;
        NeedLevel level;
        char const* what;
    };
    RepairCase const repairs[] = {
        {0, 60, 120, 5000, NeedLevel::None, "repair: 60 % is none"},
        {0, 50, 120, 5000, NeedLevel::None, "repair: 50 % is none"},
        {0, 49, 120, 5000, NeedLevel::Wanted, "repair: below half durability is wanted"},
        {0, 30, 120, 5000, NeedLevel::Wanted, "repair: 30 % is still wanted"},
        {0, 29, 120, 5000, NeedLevel::Pressing, "repair: below 30 % is pressing"},
        {1, 100, 120, 5000, NeedLevel::Blocking, "repair: a broken piece is blocking"},
        {1, 0, 120, 120, NeedLevel::Blocking, "repair: gold for exactly the cheapest item keeps the level"},
        {1, 0, 120, 119, NeedLevel::None, "repair: gold below the cheapest worn item is none (a stop for nothing)"},
        {1, 0, 120, 0, NeedLevel::None, "repair: no gold is none, the bot keeps playing"},
        {1, 0, 0, 5000, NeedLevel::None, "repair: nothing priced is none"},
    };
    for (RepairCase const& c : repairs)
    {
        NeedLevel const level = RepairLevel(c.broken, c.lowest, c.cheapest, c.money);
        std::cout << "    repair: broken " << int(c.broken) << ", lowest " << int(c.lowest) << " %, cheapest "
                  << c.cheapest << " c, gold " << c.money << " c: " << NeedLevelWord(level) << "\n";
        Check(level == c.level, c.what);
    }
    Check(RepairWear(0, 29) == NeedLevel::Pressing && RepairWear(1, 0) == NeedLevel::Blocking &&
              RepairWear(0, 100) == NeedLevel::None,
          "repair: the wear alone gives the level before the price pass");

    struct BagsCase
    {
        std::uint32_t used;
        std::uint32_t wanted;
        NeedLevel level;
    };
    BagsCase const bags[] = {{70, 80, NeedLevel::None},      {80, 80, NeedLevel::Wanted}, {99, 80, NeedLevel::Wanted},
                             {100, 80, NeedLevel::Pressing}, {70, 65, NeedLevel::Wanted}, {94, 95, NeedLevel::None}};
    bool bagsHold = true;
    for (BagsCase const& c : bags)
    {
        NeedLevel const level = WorldTravel::BagsLevel(c.used, c.wanted);
        std::cout << "    bags: " << c.used << " % used, wanted from " << c.wanted << " %: " << NeedLevelWord(level)
                  << "\n";
        bagsHold = bagsHold && level == c.level && level != NeedLevel::Blocking;
    }
    Check(bagsHold, "bags: wanted from the bot's pressure share, pressing when full, never blocking");

    struct StockCase
    {
        std::uint32_t held;
        std::uint32_t target;
        bool hunterAmmo;
        NeedLevel level;
        char const* what;
    };
    StockCase const stocks[] = {
        {3, 10, false, NeedLevel::None, "stock: 0.3 of the target is none"},
        {2, 10, false, NeedLevel::Wanted, "stock: 0.2 of the target (below a quarter) is wanted"},
        {0, 10, false, NeedLevel::Pressing, "stock: out of it is pressing"},
        {0, 10, true, NeedLevel::Blocking, "stock: a hunter out of ammunition is blocking"},
        {2, 10, true, NeedLevel::Wanted, "stock: a hunter low on ammunition is wanted"},
        {0, 0, true, NeedLevel::None, "stock: no target is none"},
    };
    for (StockCase const& c : stocks)
    {
        NeedLevel const level = StockLevel(c.held, c.target, c.hunterAmmo);
        std::cout << "    stock: " << c.held << " of " << c.target << (c.hunterAmmo ? " (hunter ammo)" : "") << ": "
                  << NeedLevelWord(level) << "\n";
        Check(level == c.level, c.what);
    }

    // NQ7 (NQ.20): training by the abilities waiting (Need::units) and the levels the oldest waited
    struct TrainingCase
    {
        std::uint32_t units;
        std::uint32_t levelsBehind;
        std::uint64_t funded;
        NeedLevel level;
        char const* what;
    };
    TrainingCase const trainings[] = {
        {1, 0, 100, NeedLevel::Wanted, "training: one ability waiting is wanted"},
        {3, 1, 100, NeedLevel::Wanted, "training: three waiting one level are wanted"},
        {TRAIN_PRESSING, 0, 100, NeedLevel::Pressing, "training: four abilities waiting press"},
        {1, TRAIN_PRESSING_LEVELS, 100, NeedLevel::Pressing, "training: one waiting two levels presses"},
        {TRAIN_PRESSING, TRAIN_PRESSING_LEVELS, 99, NeedLevel::None, "training: unpaid is none, never blocking"},
        {0, 0, 100, NeedLevel::None, "training: nothing waiting is none"},
    };
    for (TrainingCase const& c : trainings)
    {
        Need training;
        training.kind = UpkeepKind::TrainerSpell;
        training.cheapest = 100;
        training.units = c.units;
        training.levelsBehind = c.levelsBehind;
        training.funded = c.funded;
        NeedLevel const level = TrainingLevel(training);
        std::cout << "    training: " << c.units << " waiting, " << c.levelsBehind << " levels, funded " << c.funded
                  << ": " << NeedLevelWord(level) << "\n";
        Check(level == c.level, c.what);
    }
}

void PartialRepair(UpkeepIndex const& index)
{
    std::cout << "Scenario: a broken item, gold for a part of the repair, food and training waiting\n";
    Snapshot bot = Bot(index, CLASS_WARRIOR, 30, 30, 30);
    bot.brokenItems = 2;
    bot.lowestDurabilityPercent = 0;
    bot.repairCost = 450;
    SetStock(bot, UpkeepStock::Food, 0);
    NeedList const list = Show("warrior, 30 copper, repair 450 copper, no food", bot, index, Rates(30));
    Need const* repair = Find(list, NeedOrder::Repair);
    Need const* food = Find(list, NeedOrder::FoodWater, UpkeepStock::Food);
    Check(repair && &list.needs.front() == repair && repair->due, "repair is first and due");
    Check(repair && repair->funded == 30 && repair->funded < repair->copper, "all the gold goes to the repair");
    Check(food && food->funded == 0, "food waits until the repair is paid");
    Check(list.shortfall > 0, "the missing gold is a shortfall for the planner");

    bot.brokenItems = 0;
    bot.lowestDurabilityPercent = 30;
    NeedList const worn = ComputeNeeds(bot, index, Rates(30));
    Need const* wornRepair = Find(worn, NeedOrder::Repair);
    Check(wornRepair && !wornRepair->due && wornRepair->funded == 30,
          "worn gear at 30 % is a need, not due: it joins a trip that passes and is still funded first");
}

void AmmoAndWater(UpkeepIndex const& index)
{
    std::cout << "Scenario: a hunter low on ammo, a mage\n";
    Snapshot hunter = Bot(index, CLASS_HUNTER, 30, 100 * GOLD, 30);
    SetStock(hunter, UpkeepStock::Ammo, 50);
    NeedList const hunterNeeds = Show("hunter, 50 arrows", hunter, index, Rates(30));
    Need const* ammo = Find(hunterNeeds, NeedOrder::Ammo);
    Check(ammo && ammo->due && ammo->units == StockTarget(hunter, NeedRates{}, UpkeepStock::Ammo) - 50 &&
              ammo->vendor == VENDOR_ARMS,
          "the hunter gets a due ammo need up to its target");
    Snapshot mage = Bot(index, CLASS_MAGE, 30, 100 * GOLD, 30);
    mage.stock.clear();
    NeedList const mageNeeds = Show("mage, no food or water at all", mage, index, Rates(30));
    Check(!Find(mageNeeds, NeedOrder::FoodWater), "the mage has no food or water need: it conjures");
    Check(Find(mageNeeds, NeedOrder::ReagentPoison, UpkeepStock::Reagent) != nullptr, "the mage needs its reagent");
    Snapshot warrior = Bot(index, CLASS_WARRIOR, 30, 100 * GOLD, 30);
    warrior.stock.clear();
    NeedList const warriorNeeds = Show("warrior, empty bags", warrior, index, Rates(30));
    Check(Find(warriorNeeds, NeedOrder::FoodWater, UpkeepStock::Food) &&
              !Find(warriorNeeds, NeedOrder::FoodWater, UpkeepStock::Water) && !Find(warriorNeeds, NeedOrder::Ammo),
          "a warrior needs food, no water and no ammo");
}

void PetDiet(UpkeepIndex const& index)
{
    std::cout << "Scenario: a hunter's pet\n";
    Snapshot unknown = Bot(index, CLASS_HUNTER, 30, 100 * GOLD, 30);
    NeedList const without = Show("hunter, pet not summoned (diet 0 = unknown)", unknown, index, Rates(30));
    Check(!Find(without, NeedOrder::FoodWater, UpkeepStock::PetFood), "an unknown diet gives no pet food need");
    Snapshot known = unknown;
    known.petDiet = MEAT_DIET;
    NeedList const with = Show("hunter, meat-eating pet, no meat", known, index, Rates(30));
    Need const* petFood = Find(with, NeedOrder::FoodWater, UpkeepStock::PetFood);
    Check(petFood && petFood->due && petFood->item == ITEM_MEAT, "a known diet with no matching food is a need");
    known.stock.push_back({ITEM_MEAT, 50, StockBit(UpkeepStock::PetFood), MEAT_DIET, 0});
    Check(!Find(ComputeNeeds(known, index, Rates(30)), NeedOrder::FoodWater, UpkeepStock::PetFood),
          "enough food of the diet: no need");
}

void Training(UpkeepIndex const& index)
{
    std::cout << "Scenario: training\n";
    Snapshot behind = Bot(index, CLASS_MAGE, 12, 100 * GOLD, 9);
    NeedList const two = Show("mage two levels behind", behind, index, Rates(12));
    Need const* need = Find(two, NeedOrder::Training);
    Check(need && need->due && need->levelsBehind == 2 && need->trainer == TRAINER_MAGE,
          "two levels behind: training is due");
    Check(need && need->units == 3,
          "the level-10 and level-12 spells and the second rank of the first count; the talent rank does not");
    Snapshot one = Bot(index, CLASS_MAGE, 11, 100 * GOLD, 9);
    NeedList const neutral = Show("mage one level behind", one, index, Rates(11));
    Check(Find(neutral, NeedOrder::Training) && !Find(neutral, NeedOrder::Training)->due &&
              TrainingLevel(*Find(neutral, NeedOrder::Training)) == NeedLevel::Wanted,
          "one level behind with fewer than four waiting: wanted, it joins a passing trip");
    one.traits = Traits(0, TraitRules::MAX_VALUE, false);
    NeedList const thorough = Show("the same mage, thorough", one, index, Rates(11));
    Check(Find(thorough, NeedOrder::Training) && !Find(thorough, NeedOrder::Training)->due,
          "NQ.20: no trait moves the training rule (the old span by thoroughness is gone)");
}

void GroundRiding(UpkeepIndex const& index)
{
    std::cout << "Scenario: ground riding\n";
    NeedList const at20 =
        Show("human warrior at 20 with 100 gold", Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20), index, Rates(20));
    Check(Buys(at20, SPELL_APPRENTICE) && Rank(at20, SPELL_APPRENTICE)->mountItem == ITEM_HORSE,
          "buys apprentice riding and the human's horse at 20");
    Check(!Rank(at20, SPELL_JOURNEYMAN)->bought, "not journeyman at 20");
    NeedList const poor =
        Show("the same warrior with 2 gold", Bot(index, CLASS_WARRIOR, 20, 2 * GOLD, 20), index, Rates(20));
    Check(!Find(poor, NeedOrder::Riding) && poor.reserveRiding > 0 && poor.shortfall > 0,
          "without the gold: no purchase, the rank is in the reserve and a shortfall appears");

    Snapshot traveller = Bot(index, CLASS_WARRIOR, 40, 200 * GOLD, 40, {SPELL_APPRENTICE});
    NeedList const at40 = Show("warrior at 40 that walks 50 min/h, 200 gold", traveller, index, Rates(40, 50.0f));
    Check(Buys(at40, SPELL_JOURNEYMAN) && Rank(at40, SPELL_JOURNEYMAN)->mountItem == ITEM_FAST_HORSE,
          "a bot that travels a lot buys journeyman riding at 40");
    std::cout << "  the default walk share buys journeyman at level:";
    std::uint8_t defaultLevel = 0;
    for (std::uint8_t level = 40; level <= LEVEL_CAP && !defaultLevel; ++level)
        if (Buys(ComputeNeeds(Bot(index, CLASS_WARRIOR, level, 200 * GOLD, level, {SPELL_APPRENTICE}), index,
                              Rates(level)),
                 SPELL_JOURNEYMAN))
            defaultLevel = level;
    std::cout << " " << int(defaultLevel) << "\n";

    std::uint8_t rare = 0;
    for (std::uint8_t level = 20; level <= LEVEL_CAP && !rare; ++level)
        if (Buys(ComputeNeeds(Bot(index, CLASS_WARRIOR, level, 200 * GOLD, level), index, Rates(level, 3.0f)),
                 SPELL_APPRENTICE))
            rare = level;
    Show("a warrior that walks 3 min/h, at 20", Bot(index, CLASS_WARRIOR, 20, 200 * GOLD, 20), index, Rates(20, 3.0f));
    std::cout << "  it buys apprentice riding at level " << int(rare) << "\n";
    Check(rare > 20, "a bot that rarely travels buys apprentice riding later");
}

// Strength SG3: the training and riding parts of the bot's lag from its needs list (StrengthRead.h CompleteParts);
// the riding part reads the unfinished ranks, not the riding need, which is there only when the bot buys now
void StrengthParts(UpkeepIndex const& index)
{
    std::cout << "Scenario: strength parts from the needs list\n";
    Strength::Parts parts;
    Strength::CompleteParts(parts, ComputeNeeds(Bot(index, CLASS_MAGE, 12, 100 * GOLD, 9), index, Rates(12)));
    Check(parts.trainWaiting == 3 && parts.trainLag == 2, "training: the training need's spells and levels behind");
    Strength::CompleteParts(parts, ComputeNeeds(Bot(index, CLASS_WARRIOR, 19, 100 * GOLD, 19), index, Rates(19)));
    Check(!parts.trainWaiting && !parts.trainLag && !parts.rideRankLevel,
          "a trained warrior at 19: nothing waits, no rank is open yet, and the earlier values are cleared");
    parts.level = 23;
    NeedList const poor = ComputeNeeds(Bot(index, CLASS_WARRIOR, 23, 2 * GOLD, 23), index, Rates(23));
    Strength::CompleteParts(parts, poor);
    Check(!Find(poor, NeedOrder::Riding) && parts.rideRankLevel == 20 && Strength::RidingLag(parts) == 3 &&
              Strength::LevelOf(Strength::Part::Riding, parts) == Strength::PartLevel::FarBehind,
          "a poor warrior at 23 that buys nothing lags 3 levels behind apprentice riding: far behind");
    parts.level = 20;
    NeedList const buying = ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20), index, Rates(20));
    Strength::CompleteParts(parts, buying);
    Check(Find(buying, NeedOrder::Riding) && parts.rideRankLevel == 20 && !Strength::RidingLag(parts) &&
              Strength::LevelOf(Strength::Part::Riding, parts) == Strength::PartLevel::Behind,
          "a warrior at 20 about to buy: the rank is open until it is bought, behind at lag 0");
}

// Where the rank and its mount are bought (WU26c): the trainer that teaches the rank, and any vendor that sells a
// fitting mount at the price (each race's riding trainer and mount vendor are their own)
void RidingPlaces(UpkeepIndex const& index)
{
    std::cout << "Scenario: riding trainer and mount vendor\n";
    Check(TrainerFor(index, TrainerKind::Mount, 0, SPELL_EXPERT) == TRAINER_RIDING &&
              !TrainerFor(index, TrainerKind::Mount, 0, SPELL_FELSTEED) &&
              TrainerFor(index, TrainerKind::Mount, 0) == TRAINER_RIDING,
          "the riding trainer that teaches the rank; none for a spell no riding trainer teaches");
    NeedList const at20 = ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20), index, Rates(20));
    RankValue const* apprentice = BoughtRank(at20, SPELL_APPRENTICE);
    Check(apprentice && MountSoldBy(index, RACE_HUMAN, CLASS_WARRIOR, *apprentice, VENDOR_MOUNTS) == ITEM_HORSE &&
              !MountSoldBy(index, RACE_HUMAN, CLASS_WARRIOR, *apprentice, VENDOR_INN) &&
              !BoughtRank(at20, SPELL_JOURNEYMAN),
          "the vendor's own mount for the bought rank; none at a vendor without one");
}

void TrainingPlaces(UpkeepIndex const& index)
{
    std::cout << "Scenario: the class trainer that teaches the waiting spells\n";
    Check(TrainerFor(index, TrainerKind::Class, CLASS_WARRIOR) == TRAINER_WARRIOR_STARTER,
          "the fixture's first warrior trainer is the starter one");
    NeedList const level24 = ComputeNeeds(Bot(index, CLASS_WARRIOR, 24, 100 * GOLD, 20), index, Rates(24));
    Need const* at24 = Find(level24, NeedOrder::Training);
    Check(at24 && at24->lastSpell == 1024 && at24->trainer == TRAINER_WARRIOR,
          "a level-24 need goes to the trainer that teaches its level-24 spell, not the starter trainer");
    NeedList const level6 = ComputeNeeds(Bot(index, CLASS_WARRIOR, 6, 100 * GOLD, 2), index, Rates(6));
    Need const* at6 = Find(level6, NeedOrder::Training);
    Check(at6 && at6->lastSpell == 1006 && at6->trainer == TRAINER_WARRIOR_STARTER,
          "a level-6 need may go to the starter trainer, which teaches it");

    // acore_world's mage trainers (WU26c round 5): trainer 16 teaches 2121, 120 and 6127 at 24-30, the Darnassus
    // portal trainer 21 Teleport: Darnassus 3565 at 30, the level-30 spell with the lowest id
    constexpr std::uint32_t TRAINER_PORTAL = 105;
    UpkeepGather input;
    input.trainers.push_back({TRAINER_PORTAL, TrainerKind::Class, CLASS_MAGE, {Spell(3565, 8000, 30)}});
    input.trainers.push_back(
        {TRAINER_MAGE,
         TrainerKind::Class,
         CLASS_MAGE,
         {Spell(1953, 2000, 20), Spell(2121, 4000, 24), Spell(120, 5000, 26), Spell(6127, 8000, 30)}});
    input.trainers.push_back({TRAINER_RIDING, TrainerKind::Mount, 0, {RidingSpell(SPELL_APPRENTICE, 4 * GOLD, 20, 0)}});
    input.trainerEntries = {
        {TRAINER_PORTAL, TRAINER_PORTAL}, {TRAINER_MAGE, TRAINER_MAGE}, {TRAINER_RIDING, TRAINER_RIDING}};
    UpkeepIndex portals = UpkeepIndex::Build(std::move(input));
    portals.version = 7;
    NeedList const untrained = ComputeNeeds(Bot(portals, CLASS_MAGE, 30, 50 * GOLD, 22), portals, Rates(30));
    Need const* mage = Find(untrained, NeedOrder::Training);
    Check(mage && mage->trainer == TRAINER_MAGE && mage->lastSpell == 6127 && mage->units == 3 &&
              mage->copper == 17000 && mage->levelsBehind == 6 && mage->due &&
              TrainingLevel(*mage) == NeedLevel::Pressing,
          "a mage's need goes to the class trainer and counts its spells, not the portal trainer's teleport");
    Snapshot trained = Bot(portals, CLASS_MAGE, 30, 50 * GOLD, 22);
    for (std::uint32_t const spell : {2121u, 120u, 6127u})
        Mark(trained.knownClassSpells, *portals.ClassList(CLASS_MAGE), spell);
    NeedList const teleport = ComputeNeeds(trained, portals, Rates(30));
    Need const* portal = Find(teleport, NeedOrder::Training);
    Check(portal && portal->trainer == TRAINER_PORTAL && portal->lastSpell == 3565 && portal->units == 1,
          "after the class trainer's visit the teleport alone is a need at the portal trainer");
    Lesson const lesson{portal ? portal->trainer : 0, portal ? portal->lastSpell : 0};
    Check(EntryServes(portals, TRAINER_PORTAL, CLASS_MAGE, lesson) &&
              !EntryServes(portals, TRAINER_MAGE, CLASS_MAGE, lesson) &&
              !EntryServes(portals, TRAINER_RIDING, CLASS_MAGE, lesson) &&
              !EntryServes(portals, TRAINER_PORTAL, CLASS_WARRIOR, lesson) &&
              !EntryServes(portals, TRAINER_PORTAL, CLASS_MAGE, {}),
          "lesson (PR2): only the trainer that sells the waiting spell serves it (mutant: every trainer of the class)");
}

void FlyingRiding(UpkeepIndex const& index)
{
    std::cout << "Scenario: artisan riding\n";
    std::vector<std::uint32_t> const expert = {SPELL_APPRENTICE, SPELL_JOURNEYMAN, SPELL_EXPERT};
    NeedList const levelling = Show("warrior at 70 with expert riding and 1000 gold",
                                    Bot(index, CLASS_WARRIOR, 70, 1000 * GOLD, 70, expert), index, Rates(70));
    Check(!Rank(levelling, SPELL_ARTISAN)->bought, "a levelling bot at 70 does not buy artisan riding");
    Snapshot rich = Bot(index, CLASS_WARRIOR, 80, 12000 * GOLD, 80, expert);
    rich.traits = Traits(0, 0, true);
    NeedList const collector = Show("level-80 mount collector with 12000 gold", rich, index, Rates(80));
    RankValue const* artisan = Rank(collector, SPELL_ARTISAN);
    Check(Buys(collector, SPELL_ARTISAN), "a rich level-80 collector buys artisan riding");
    Check(artisan && artisan->mountItem == ITEM_FAST_GRYPHON && artisan->mount == 100 * GOLD &&
              artisan->currencyMounts == 1,
          "the gold+currency gryphon is never the price: the 100-gold one is");
    Snapshot plain = rich;
    plain.traits.reset();
    Check(!Rank(ComputeNeeds(plain, index, Rates(80)), SPELL_ARTISAN)->bought,
          "the same rich bot without the interest does not buy it while flying legs save nothing");
    Check(!Rank(collector, SPELL_COLD_WEATHER)->eligible || !Rank(collector, SPELL_COLD_WEATHER)->bought ||
              Rank(collector, SPELL_COLD_WEATHER)->want > 0,
          "cold weather flying is worth nothing without flying legs, only a want");
}

// The first level from 'from' on at which the bot buys the rank with these travel minutes (0 = never)
template <typename MakeBot, typename MakeRates>
std::uint8_t FirstBuy(UpkeepIndex const& index, std::uint8_t from, std::uint32_t spell, MakeBot makeBot,
                      MakeRates makeRates)
{
    for (std::uint8_t level = from; level <= LEVEL_CAP; ++level)
        if (Buys(ComputeNeeds(makeBot(level), index, makeRates(level)), spell))
            return level;
    return 0;
}

// The WU3 riding scenarios against the measured travel shares (WU14's exit), and where ranks show BUY with them
void MeasuredRiding(UpkeepIndex const& index)
{
    std::cout << "Scenario: riding by the measured travel shares\n";
    NeedRates unmeasured = Rates(40);
    unmeasured.walkMinutesPerHour = 0.0f;
    FillTravel(unmeasured, WorldTravel::SlotMeasure{});
    Check(unmeasured.walkMinutesPerHour == 0.0f && Rates(40).walkMinutesPerHour == DEFAULT_WALK_MINUTES_PER_HOUR,
          "without a closed window the measure changes nothing: the default walk share stays");
    NeedRates const half = Measured(40, 30.0f);
    Check(half.walkMinutesPerHour == 30.0f && half.flightMinutesPerHour == 0.0f, "30 minutes walked: 30 min/h");

    Snapshot const traveller = Bot(index, CLASS_WARRIOR, 40, 200 * GOLD, 40, {SPELL_APPRENTICE});
    Check(Buys(Show("warrior at 40 that walked 50 of the last 60 minutes", traveller, index, Measured(40, 50.0f)),
               SPELL_JOURNEYMAN),
          "a heavy walker buys journeyman riding at 40");
    Check(!Buys(ComputeNeeds(traveller, index, Measured(40, 30.0f)), SPELL_JOURNEYMAN),
          "one walking 30 min/h does not yet");
    std::cout << "  journeyman riding (200 gold, apprentice known) bought from level, by measured walk share:";
    for (float const walk : {20.0f, 30.0f, 40.0f, 48.0f, 50.0f, 60.0f})
        std::cout << " " << walk << " min/h -> "
                  << int(FirstBuy(
                         index, 40, SPELL_JOURNEYMAN, [&index](std::uint8_t level)
                         { return Bot(index, CLASS_WARRIOR, level, 200 * GOLD, level, {SPELL_APPRENTICE}); },
                         [walk](std::uint8_t level) { return Measured(level, walk); }));
    std::cout << " (0 = never)\n";
    std::cout << "  apprentice riding (200 gold) bought from level, by measured walk share:";
    std::uint8_t rare = 0;
    for (float const walk : {3.0f, 10.0f, 30.0f, 60.0f})
    {
        std::uint8_t const first = FirstBuy(
            index, 20, SPELL_APPRENTICE,
            [&index](std::uint8_t level) { return Bot(index, CLASS_WARRIOR, level, 200 * GOLD, level); },
            [walk](std::uint8_t level) { return Measured(level, walk); });
        std::cout << " " << walk << " min/h -> " << int(first);
        if (walk == 3.0f)
            rare = first;
    }
    std::cout << "\n";
    Check(
        Buys(ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20), index, Measured(20, 30.0f)), SPELL_APPRENTICE),
        "a bot walking 30 min/h buys apprentice riding at 20");
    Check(rare > 20, "one that rarely travels (3 min/h) buys it later");

    std::vector<std::uint32_t> const ground = {SPELL_APPRENTICE, SPELL_JOURNEYMAN};
    Snapshot const grounded = Bot(index, CLASS_WARRIOR, 60, 2000 * GOLD, 60, ground);
    NeedList const noSky =
        Show("warrior at 60, journeyman, never under open sky", grounded, index, Measured(60, 40.0f));
    Check(Rank(noSky, SPELL_EXPERT) && Rank(noSky, SPELL_EXPERT)->savedMinutes == 0.0f &&
              !Rank(noSky, SPELL_EXPERT)->bought,
          "no flight share: expert riding saves nothing");
    NeedList const sky = Show("the same warrior, 30 of 40 minutes walked in Outland's open sky", grounded, index,
                              Measured(60, 10.0f, 30.0f));
    Check(Rank(sky, SPELL_EXPERT) && Rank(sky, SPELL_EXPERT)->savedMinutes > 0.0f,
          "walks under open sky: expert riding saves the flight time");
    std::cout << "  expert riding (2000 gold, journeyman known) bought from level, by measured flight share:";
    for (float const flight : {10.0f, 30.0f, 50.0f})
        std::cout << " " << flight << " min/h -> "
                  << int(FirstBuy(
                         index, 60, SPELL_EXPERT, [&index, &ground](std::uint8_t level)
                         { return Bot(index, CLASS_WARRIOR, level, 2000 * GOLD, level, ground); },
                         [flight](std::uint8_t level) { return Measured(level, 0.0f, flight); }));
    std::cout << " (0 = never)\n";

    std::vector<std::uint32_t> const expert = {SPELL_APPRENTICE, SPELL_JOURNEYMAN, SPELL_EXPERT};
    NeedList const levelling =
        Show("warrior at 70 with expert riding, 6000 gold, flying 40 min/h",
             Bot(index, CLASS_WARRIOR, 70, 6000 * GOLD, 70, expert), index, Measured(70, 10.0f, 40.0f));
    Check(Rank(levelling, SPELL_ARTISAN) && Rank(levelling, SPELL_ARTISAN)->savedMinutes > 0.0f &&
              !Rank(levelling, SPELL_ARTISAN)->bought,
          "a levelling bot at 70 with 6000 gold does not buy artisan riding by its flight share");
    Snapshot const north = Bot(index, CLASS_WARRIOR, 77, 2000 * GOLD, 77, expert);
    NeedList const cold = Show("warrior at 77 with expert riding, 30 min/h under Northrend's sky", north, index,
                               Measured(77, 10.0f, 0.0f, 30.0f));
    Check(Rank(cold, SPELL_COLD_WEATHER) && Rank(cold, SPELL_COLD_WEATHER)->savedMinutes > 0.0f,
          "the Northrend share gives cold weather flying a worth");
    RankValue const* dry = Rank(ComputeNeeds(north, index, Measured(77, 40.0f)), SPELL_COLD_WEATHER);
    Check(dry && dry->savedMinutes == 0.0f, "without legs in Northrend it saves nothing");

    // WU3-fix reserve limits: with flight minutes the air rank waits for the ground rank below it, and two ranks of
    // one list share the gold
    Snapshot climber = Bot(index, CLASS_WARRIOR, 60, 2000 * GOLD, 60, {SPELL_APPRENTICE});
    climber.traits = Traits(0, 0, true);
    NeedList const both =
        Show("collector at 60 with apprentice riding, 2000 gold, walking 60 min/h (30 under open sky)", climber, index,
             Measured(60, 30.0f, 30.0f));
    Check(Buys(both, SPELL_JOURNEYMAN) && Rank(both, SPELL_EXPERT) && !Rank(both, SPELL_EXPERT)->bought,
          "journeyman first: expert riding needs its skill, whatever the flight share");
    Snapshot tight = climber;
    tight.money = static_cast<std::uint32_t>(Rank(both, SPELL_JOURNEYMAN)->Price()) + 1 * GOLD;
    NeedList const one =
        Show("the same collector with gold for journeyman alone", tight, index, Measured(60, 30.0f, 30.0f));
    std::uint64_t riding = 0;
    for (Need const& need : one.needs)
        if (need.order == NeedOrder::Riding)
            riding += need.copper;
    Check(Buys(one, SPELL_JOURNEYMAN) && riding <= tight.money, "only the nearer rank is bought, within the gold");
}

// The riding need stays until the bot has the rank and a mount for it (WU14): a known rank without its mount is the
// need, priced at the mount, with no trainer
void MountMissing(UpkeepIndex const& index)
{
    std::cout << "Scenario: a known rank without its mount\n";
    Snapshot walker = Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20, {SPELL_APPRENTICE});
    walker.groundMountSkill = 0;
    NeedList const horse = Show("warrior at 20 with apprentice riding, no mount", walker, index, Rates(20));
    Need const* need = Find(horse, NeedOrder::Riding);
    RankValue const* apprentice = Rank(horse, SPELL_APPRENTICE);
    Check(need && need->item == SPELL_APPRENTICE && need->copper == 1 * GOLD && need->trainer == 0 &&
              need->vendor == VENDOR_MOUNTS && apprentice && apprentice->known && apprentice->training == 0,
          "the rank known, the horse missing: the need is the horse alone, at the mount vendor");
    Check(apprentice && apprentice->savedMinutes == DEFAULT_WALK_MINUTES_PER_HOUR * (1.0f - 1.0f / 1.6f),
          "a rank without its mount carries nobody: the horse saves the rank's whole time");
    Check(!Find(ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20, {SPELL_APPRENTICE}), index, Rates(20)),
                NeedOrder::Riding),
          "with rank and mount the need is done");

    Snapshot slow = Bot(index, CLASS_WARRIOR, 40, 200 * GOLD, 40, {SPELL_APPRENTICE, SPELL_JOURNEYMAN});
    slow.groundMountSkill = 75;
    NeedList const fast =
        Show("warrior at 40 with journeyman riding and the slow horse only", slow, index, Measured(40, 50.0f));
    need = Find(fast, NeedOrder::Riding);
    Check(need && need->item == SPELL_JOURNEYMAN && need->copper == 10 * GOLD && need->trainer == 0,
          "journeyman known on a slow horse: the fast horse is the need");
    Snapshot poor = slow;
    poor.money = 1 * GOLD;
    NeedList const unfunded = ComputeNeeds(poor, index, Measured(40, 50.0f));
    Check(!Find(unfunded, NeedOrder::Riding) && unfunded.reserveRiding == 10 * GOLD,
          "without the gold the mount is no purchase: it waits in the reserve");

    Snapshot flyer = Bot(index, CLASS_WARRIOR, 70, 1000 * GOLD, 70, {SPELL_APPRENTICE, SPELL_JOURNEYMAN, SPELL_EXPERT});
    flyer.flyingMountSkill = 0;
    NeedList const wings = Show("warrior at 70 with expert riding, no flyer, 40 min/h under open sky", flyer, index,
                                Measured(70, 10.0f, 40.0f));
    RankValue const* gryphon = Rank(wings, SPELL_EXPERT);
    Check(gryphon && gryphon->known && gryphon->Price() == 50 * GOLD && Buys(wings, SPELL_EXPERT) &&
              Rank(wings, SPELL_ARTISAN) && !Rank(wings, SPELL_ARTISAN)->bought,
          "expert known without a flyer: the gryphon is the need, artisan waits for it");
}

void ReserveAndShortfall(UpkeepIndex const& index)
{
    std::cout << "Scenario: the reserve towards level 20 (a 3-gold rank and apprentice riding), 1 gold\n";
    std::uint64_t last = 0;
    bool grows = true;
    for (std::uint8_t level = 15; level <= 19; ++level)
    {
        NeedList const list = ComputeNeeds(Bot(index, CLASS_WARRIOR, level, 1 * GOLD, level), index, Rates(level));
        std::cout << "    level " << int(level) << ": reserve " << Money(list.reserve) << " (training "
                  << Money(list.reserveTraining) << ", riding " << Money(list.reserveRiding) << "), gold "
                  << Money(list.money) << ", shortfall " << Money(list.shortfall) << "\n";
        grows = grows && list.reserve >= last;
        if (level == 17)
            Check(list.reserveTraining < 30000 && list.reserveRiding == 0 && list.shortfall == 0,
                  "three levels before 20: neither the costly rank nor riding is in the reserve, no shortfall");
        if (level == 18)
            Check(list.reserveTraining >= 30000 && list.reserveRiding > 0,
                  "two levels before 20 (TrainingReserveLevels, RIDING_REACH_LEVELS) both join the reserve");
        if (level == 19)
            Check(list.shortfall == list.reserve - list.money, "below the reserve: the shortfall is the gap");
        last = list.reserve;
    }
    Check(grows, "the reserve grows as the expensive level approaches");
    NeedList const rich = ComputeNeeds(Bot(index, CLASS_WARRIOR, 19, 100 * GOLD, 19), index, Rates(19));
    Check(rich.shortfall == 0, "with gold above the reserve there is no shortfall");
    Snapshot frugal = Bot(index, CLASS_WARRIOR, 19, 1 * GOLD, 19);
    frugal.traits = Traits(TraitRules::MAX_VALUE, 0, false);
    Snapshot spendthrift = frugal;
    spendthrift.traits = Traits(TraitRules::MIN_VALUE, 0, false);
    NeedList const neutralList = ComputeNeeds(Bot(index, CLASS_WARRIOR, 19, 1 * GOLD, 19), index, Rates(19));
    NeedList const frugalList = Show("frugal warrior at 19", frugal, index, Rates(19));
    NeedList const spendList = Show("spendthrift warrior at 19", spendthrift, index, Rates(19));
    Check(frugalList.reserve > neutralList.reserve && spendList.reserve < neutralList.reserve,
          "thrift scales the reserve: frugal keeps more back, spendthrift less");
}

void ClassMounts(UpkeepIndex const& index)
{
    std::cout << "Scenario: class mounts come with training\n";
    Snapshot paladin = Bot(index, CLASS_PALADIN, 50, 100 * GOLD, 0, {SPELL_APPRENTICE});
    KnowsOffList(paladin, index, SPELL_CHARGER);
    NeedList const before = Show("paladin at 50 with Summon Warhorse, apprentice riding", paladin, index, Rates(50));
    Check(!Find(before, NeedOrder::Training), "without journeyman riding the charger is no need yet");
    Snapshot ridden = Bot(index, CLASS_PALADIN, 50, 100 * GOLD, 0, {SPELL_APPRENTICE, SPELL_JOURNEYMAN});
    Check(!Find(ComputeNeeds(ridden, index, Rates(50)), NeedOrder::Training),
          "without Summon Warhorse (on no list, not known) no charger");
    KnowsOffList(ridden, index, SPELL_CHARGER);
    NeedList const charger = Show("the paladin with Summon Warhorse and journeyman riding", ridden, index, Rates(50));
    Need const* need = Find(charger, NeedOrder::Training);
    Check(need && need->units == 1 && need->item == SPELL_CHARGER && need->copper == 3500 &&
              need->trainer == TRAINER_PALADIN,
          "with journeyman riding the charger is a training need; Holy Shield rank 2 waits for its talent");
    KnowsOffList(ridden, index, SPELL_HOLY_SHIELD_2);
    NeedList const talent = ComputeNeeds(ridden, index, Rates(50));
    need = Find(talent, NeedOrder::Training);
    Check(need && need->units == 2, "with the talent known its next rank counts too");

    Snapshot druid = Bot(index, CLASS_DRUID, 71, 1000 * GOLD, 0);
    KnowsOffList(druid, index, SPELL_SWIFT_FLIGHT_FORM);
    Check(!Find(Show("druid at 71 with Flight Form, no riding skill at all", druid, index, Rates(71)),
                NeedOrder::Training),
          "a riding skill the snapshot lacks is 0, not met: no Swift Flight Form");
    Snapshot expert = Bot(index, CLASS_DRUID, 71, 1000 * GOLD, 0, {SPELL_APPRENTICE, SPELL_JOURNEYMAN, SPELL_EXPERT});
    KnowsOffList(expert, index, SPELL_SWIFT_FLIGHT_FORM);
    Check(!Find(ComputeNeeds(expert, index, Rates(71)), NeedOrder::Training), "riding 225: no Swift Flight Form yet");
    Snapshot artisan =
        Bot(index, CLASS_DRUID, 71, 1000 * GOLD, 0, {SPELL_APPRENTICE, SPELL_JOURNEYMAN, SPELL_EXPERT, SPELL_ARTISAN});
    KnowsOffList(artisan, index, SPELL_SWIFT_FLIGHT_FORM);
    NeedList const flight = Show("the druid with artisan riding", artisan, index, Rates(71));
    need = Find(flight, NeedOrder::Training);
    Check(need && need->item == SPELL_SWIFT_FLIGHT_FORM, "riding 300 and Flight Form: Swift Flight Form is a need");
}

// Journeyman at 40 (60 gold) is worth about 37 gold to a bot walking 30 min/h: only a want buys it
// The spell Felsteed teaches is no off-list ability: the rules read Felsteed's bit (FillKnown sets it once 5784 is
// known), so a bot without Felsteed counts both and one with it only Dreadsteed
void LearnSpellMount(UpkeepIndex const& index)
{
    std::cout << "Scenario: a class mount needs what a learn spell teaches\n";
    Snapshot fresh = Bot(index, CLASS_WARLOCK, 40, 100 * GOLD, 0, {SPELL_APPRENTICE, SPELL_JOURNEYMAN});
    NeedList const both = Show("warlock at 40 without Felsteed", fresh, index, Rates(40));
    Need const* need = Find(both, NeedOrder::Training);
    Check(need && need->units == 2 && need->copper == 6000 && need->item == SPELL_FELSTEED &&
              need->trainer == TRAINER_WARLOCK,
          "Felsteed and Dreadsteed both count: Dreadsteed's ability is taught by a counted spell");
    Snapshot felsteed = Bot(index, CLASS_WARLOCK, 40, 100 * GOLD, 20, {SPELL_APPRENTICE, SPELL_JOURNEYMAN});
    NeedList const one = Show("warlock at 40 with Felsteed", felsteed, index, Rates(40));
    need = Find(one, NeedOrder::Training);
    Check(need && need->units == 1 && need->item == SPELL_DREADSTEED, "with Felsteed known only Dreadsteed counts");
    Snapshot apprentice = Bot(index, CLASS_WARLOCK, 40, 100 * GOLD, 20, {SPELL_APPRENTICE});
    Check(!Find(ComputeNeeds(apprentice, index, Rates(40)), NeedOrder::Training),
          "without journeyman riding no Dreadsteed");
}

// The snapshot's bits as FillUpkeep takes them, for a bot that has these spells and no other; `ranks` is one chain of
// spell ranks, lowest first (the server's GetNextSpellInChain)
Snapshot Pupil(UpkeepIndex const& index, std::uint8_t cls, std::uint8_t race, std::uint8_t level,
               std::vector<std::uint32_t> const& has, std::vector<std::uint32_t> const& ranks = {})
{
    TrainerList const& list = *index.ClassList(cls);
    auto const nextRank = [&ranks](std::uint32_t id) -> std::uint32_t
    {
        auto const at = std::find(ranks.begin(), ranks.end(), id);
        return at == ranks.end() || at + 1 == ranks.end() ? 0 : at[1];
    };
    auto const owns = [&has](std::uint32_t id) { return std::find(has.begin(), has.end(), id) != has.end(); };
    auto const hasSpell = [&](std::uint32_t id) { return HasSpellOrHigherRank(id, owns, nextRank); };
    Snapshot bot = Bot(index, cls, level, 100 * GOLD, 0, {SPELL_APPRENTICE});
    bot.race = race;
    bot.offListMetClassSpells = OffListMet(list, index.RidingList(race), hasSpell);
    bot.knownClassSpells = SpellBits(list.spells.size());
    bot.canLearnClassSpells = SpellBits(list.spells.size());
    for (std::size_t position = 0; position < list.spells.size(); ++position)
    {
        if (KnowsTrainerSpell(list.spells[position], hasSpell))
            SetSpellBit(bot.knownClassSpells, position);
        if (list.Fits(position, cls, race))
            SetSpellBit(bot.canLearnClassSpells, position);
    }
    return bot;
}

// The spells a visit with all the gold buys, in order
std::string Lessons(UpkeepIndex const& index, Snapshot const& bot)
{
    TrainerList const& list = *index.ClassList(bot.cls);
    TrainingBuy const buy = TrainingPurchase(
        list,
        Learnable(list, index.RidingList(bot.race), bot, bot.knownClassSpells, bot.canLearnClassSpells, bot.level),
        bot.level, bot.money, 1.0f);
    std::string text;
    for (std::size_t const position : buy.positions)
        text += std::to_string(list.spells[position].spellId) + " ";
    return text;
}

// The night lab30-20261226-144642: 26,960 visits of druids without Bear Form for spells the trainer refuses
// (spell_required), 761 of paladins for the class mount of another race
void TrainerRefusals()
{
    std::cout << "Scenario: lessons the trainer would refuse\n";
    constexpr std::uint32_t SPELL_BEAR_FORM = 5487;  // a class quest's, on no list
    constexpr std::uint32_t SPELL_CAT_FORM = 768;
    constexpr std::uint32_t SPELL_PROWL = 5215;
    constexpr std::uint32_t SPELL_LEARN_WARHORSE = 13820;
    constexpr std::uint32_t SPELL_LEARN_BLOOD_WARHORSE = 34768;
    constexpr std::uint32_t SPELL_BLOOD_WARHORSE = 34769;
    constexpr std::uint8_t RACE_BLOOD_ELF = 10;
    constexpr std::uint8_t RACE_TAUREN_ID = 6;

    TrainerSpell roar = Spell(99, 300, 10);
    roar.reqSpells[0] = SPELL_BEAR_FORM;
    TrainerSpell enrage = Spell(5229, 800, 12);
    enrage.reqSpells[0] = SPELL_BEAR_FORM;
    TrainerSpell prowl = Spell(SPELL_PROWL, 2000, 20);
    prowl.reqSpells[0] = SPELL_CAT_FORM;
    TrainerSpell warhorse = Spell(SPELL_LEARN_WARHORSE, 3500, 20);
    warhorse.teaches = {SPELL_WARHORSE, SPELL_APPRENTICE, 0};
    TrainerSpell bloodWarhorse = Spell(SPELL_LEARN_BLOOD_WARHORSE, 3500, 20);
    bloodWarhorse.teaches = {SPELL_BLOOD_WARHORSE, SPELL_APPRENTICE, 0};

    UpkeepGather input;
    input.trainers.push_back({TRAINER_DRUID,
                              TrainerKind::Class,
                              CLASS_DRUID,
                              {roar, enrage, prowl, Spell(SPELL_CAT_FORM, 2000, 20), Spell(8921, 100, 4)}});
    input.trainers.push_back({TRAINER_PALADIN, TrainerKind::Class, CLASS_PALADIN, {warhorse, bloodWarhorse}});
    input.trainers.push_back({TRAINER_RIDING, TrainerKind::Mount, 0, {RidingSpell(SPELL_APPRENTICE, 4 * GOLD, 20, 0)}});
    input.trainerEntries = {
        {TRAINER_DRUID, TRAINER_DRUID}, {TRAINER_PALADIN, TRAINER_PALADIN}, {TRAINER_RIDING, TRAINER_RIDING}};
    // SkillLineAbility's race masks: the mounts have one, their learn spells no row
    for (TrainerFacts const& facts : input.trainers)
        for (TrainerSpell const& spell : facts.spells)
        {
            SpellFit fit{facts.kind, facts.requirement, spell.spellId, {}};
            for (std::uint8_t race = 1; race < UPKEEP_RACE_SLOTS; ++race)
            {
                auto const fits = [race](std::uint32_t id)
                {
                    std::uint32_t const mask = id == SPELL_WARHORSE         ? 1029u
                                               : id == SPELL_BLOOD_WARHORSE ? 512u
                                                                            : ALL_RACES;
                    return ((mask >> (race - 1)) & 1u) != 0;
                };
                if (FitsTrainerSpell(spell, fits))
                    for (std::uint32_t& races : fit.races)
                        races |= 1u << (race - 1);
            }
            input.fits.push_back(fit);
        }
    UpkeepIndex index = UpkeepIndex::Build(std::move(input));
    index.version = 7;

    Snapshot const formless = Pupil(index, CLASS_DRUID, RACE_TAUREN_ID, 12, {8921});
    Check(!Find(ComputeNeeds(formless, index, Rates(12)), NeedOrder::Training) && Lessons(index, formless).empty(),
          "a druid without Bear Form needs no bear spell: " + Lessons(index, formless));
    Snapshot const bear = Pupil(index, CLASS_DRUID, RACE_TAUREN_ID, 12, {8921, SPELL_BEAR_FORM});
    NeedList const bearNeeds = ComputeNeeds(bear, index, Rates(12));
    Need const* need = Find(bearNeeds, NeedOrder::Training);
    Check(need && need->units == 2 && Lessons(index, bear) == "99 5229 ",
          "with Bear Form it learns both: " + Lessons(index, bear));
    Snapshot const untaught = Pupil(index, CLASS_DRUID, RACE_TAUREN_ID, 12, {});
    Check(Lessons(index, untaught) == "8921 ", "a spell without any requirement stays: " + Lessons(index, untaught));
    Snapshot const cat = Pupil(index, CLASS_DRUID, RACE_TAUREN_ID, 20, {8921});
    Check(Lessons(index, cat) == "768 5215 ",
          "Cat Form is on sale: one visit buys it and then Prowl: " + Lessons(index, cat));
    Snapshot poor = cat;
    poor.money = 1000;
    Check(Lessons(index, poor).empty(), "without the gold for Cat Form no Prowl either");
    TrainerList const& druids = *index.ClassList(CLASS_DRUID);
    Check(NeedsWaitingSpell(druids, {druids.Find(SPELL_CAT_FORM)}, druids.spells[druids.Find(SPELL_PROWL)]) &&
              !NeedsWaitingSpell(druids, {druids.Find(8921)}, druids.spells[druids.Find(99)]),
          "Prowl waits for Cat Form, a bear spell for nothing on the list");

    std::string const human = Lessons(index, Pupil(index, CLASS_PALADIN, RACE_HUMAN, 20, {}));
    std::string const elf = Lessons(index, Pupil(index, CLASS_PALADIN, RACE_BLOOD_ELF, 20, {}));
    Check(human == "13820 ", "a human paladin needs its own class mount only: " + human);
    Check(elf == "34768 ", "a blood elf paladin needs its own class mount only: " + elf);
    Check(!Find(ComputeNeeds(Pupil(index, CLASS_PALADIN, RACE_HUMAN, 20, {SPELL_WARHORSE, SPELL_APPRENTICE}), index,
                             Rates(20)),
                NeedOrder::Training),
          "a human paladin with its class mount has no lesson left");
}

// A talent ability (rank 1 off the list) whose later ranks a trainer sells: a random bot is given the top rank only,
// and the trainer counts every rank below it as known (WPE44 review: the ranks between stayed needed for good)
void TalentRanks()
{
    std::cout << "Scenario: ranks below one the bot has\n";
    constexpr std::uint32_t FIRST = 81001;
    constexpr std::uint32_t SECOND = 81002;
    constexpr std::uint32_t THIRD = 81003;
    constexpr std::uint32_t FOURTH = 81004;
    std::vector<std::uint32_t> const chain{FIRST, SECOND, THIRD, FOURTH};
    UpkeepGather input;
    TrainerSpell second = Spell(SECOND, 100, 20);
    second.reqAbility[0] = FIRST;
    TrainerSpell third = Spell(THIRD, 200, 30);
    third.reqAbility[0] = SECOND;
    TrainerSpell fourth = Spell(FOURTH, 300, 40);
    fourth.reqAbility[0] = THIRD;
    input.trainers.push_back({TRAINER_MAGE, TrainerKind::Class, CLASS_MAGE, {second, third, fourth}});
    input.trainers.push_back({TRAINER_RIDING, TrainerKind::Mount, 0, {RidingSpell(SPELL_APPRENTICE, 4 * GOLD, 20, 0)}});
    input.trainerEntries = {{TRAINER_MAGE, TRAINER_MAGE}, {TRAINER_RIDING, TRAINER_RIDING}};
    for (TrainerSpell const& spell : input.trainers.front().spells)
    {
        SpellFit fit{TrainerKind::Class, CLASS_MAGE, spell.spellId, {}};
        for (std::uint32_t& races : fit.races)
            races = ALL_RACES;
        input.fits.push_back(fit);
    }
    UpkeepIndex index = UpkeepIndex::Build(std::move(input));
    index.version = 7;

    auto const units = [&index](Snapshot const& bot) -> std::uint32_t
    {
        NeedList const needs = ComputeNeeds(bot, index, Rates(40));
        Need const* need = Find(needs, NeedOrder::Training);
        return need ? need->units : 0;
    };
    Snapshot const exact = Pupil(index, CLASS_MAGE, RACE_HUMAN, 40, {FIRST, FOURTH});
    Check(units(exact) == 2, "without the chain the two ranks between count: " + std::to_string(units(exact)));
    Snapshot const top = Pupil(index, CLASS_MAGE, RACE_HUMAN, 40, {FIRST, FOURTH}, chain);
    Check(units(top) == 0 && Lessons(index, top).empty(),
          "with the top rank no lower one is needed: " + Lessons(index, top));
    Snapshot const middle = Pupil(index, CLASS_MAGE, RACE_HUMAN, 40, {FIRST, SECOND}, chain);
    Check(units(middle) == 2 && Lessons(index, middle) == "81003 81004 ",
          "ranks above the bot's own are still bought: " + Lessons(index, middle));
}

void WantNoFlip(UpkeepIndex const& index)
{
    std::cout << "Scenario: a want and growing gold, journeyman riding at 40\n";
    for (bool const spendthrift : {false, true})
    {
        std::string const who = spendthrift ? "spendthrift" : "collector";
        bool steady = true;
        bool falls = true;
        bool stays = true;
        bool bought = false;
        std::uint64_t reserve = 0;
        std::uint64_t lastShortfall = 0;
        std::uint32_t buyAt = 0;
        for (std::uint32_t gold = 0; gold <= 200; ++gold)
        {
            Snapshot bot = Bot(index, CLASS_WARRIOR, 40, gold * GOLD, 40, {SPELL_APPRENTICE});
            bot.traits = spendthrift ? Traits(TraitRules::MIN_VALUE, 0, false) : Traits(0, 0, true);
            NeedList const list = ComputeNeeds(bot, index, Rates(40));
            if (!gold)
            {
                reserve = list.reserve;
                lastShortfall = list.shortfall;
            }
            steady = steady && list.reserve == reserve;
            falls = falls && list.shortfall <= lastShortfall;
            lastShortfall = list.shortfall;
            bool const buys = Buys(list, SPELL_JOURNEYMAN);
            stays = stays && (!bought || buys);
            if (buys && !bought)
                buyAt = gold;
            bought = bought || buys;
        }
        std::cout << "    " << who << ": reserve " << Money(reserve) << " at every gold from 0 to 200 g, buys "
                  << "journeyman from " << buyAt << " g\n";
        Snapshot at = Bot(index, CLASS_WARRIOR, 40, buyAt * GOLD, 40, {SPELL_APPRENTICE});
        at.traits = spendthrift ? Traits(TraitRules::MIN_VALUE, 0, false) : Traits(0, 0, true);
        Show(who + " at the gold it buys with", at, index, Rates(40));
        Check(steady, who + ": the want never moves the reserve");
        Check(bought && falls && stays, who + ": more gold never brings a shortfall back or undoes the purchase");
    }
}

void FrugalBuy(UpkeepIndex const& index)
{
    std::cout << "Scenario: a frugal bot at 20 (reserve x1.5) and apprentice riding\n";
    bool clean = true;
    bool stays = true;
    bool bought = false;
    std::uint32_t buyAt = 0;
    for (std::uint32_t copper = 0; copper <= 30 * GOLD; copper += 10 * COPPER_PER_SILVER)
    {
        Snapshot bot = Bot(index, CLASS_WARRIOR, 20, copper, 20);
        bot.traits = Traits(TraitRules::MAX_VALUE, 0, false);
        NeedList const list = ComputeNeeds(bot, index, Rates(20));
        bool const buys = Buys(list, SPELL_APPRENTICE);
        clean = clean && !(buys && list.shortfall > 0);
        stays = stays && (!bought || buys);
        if (buys && !bought)
            buyAt = copper;
        bought = bought || buys;
    }
    Snapshot at = Bot(index, CLASS_WARRIOR, 20, buyAt, 20);
    at.traits = Traits(TraitRules::MAX_VALUE, 0, false);
    NeedList const list = Show("frugal warrior at the gold it buys with", at, index, Rates(20));
    Check(bought && stays && list.money >= list.reserve, "it buys once its gold covers the scaled reserve");
    Check(clean, "it never buys the rank and reports a shortfall in the same list");
}

// Guilds WGU5c: the copper guildmates are asked for pays the first rank and its mount whole, whatever else the bot
// needs and however it keeps its gold
void MountGoldFromGuildmates(UpkeepIndex const& index, std::uint64_t seed)
{
    std::cout << "Scenario: gold from guildmates for the first mount\n";
    auto const missingFor = [](Snapshot const& bot, NeedList const& list) -> std::uint32_t
    {
        RankValue const* const rank = UnpaidFirstRank(list);
        return rank ? GuildGiftRules::MissingForMount({true, bot.mountGold > 0, bot.level, rank->reqLevel,
                                                       static_cast<std::uint32_t>(rank->Price()), rank->savings})
                    : 0;
    };
    auto const paid = [](NeedList const& list)
    {
        Need const* const riding = Find(list, NeedOrder::Riding);
        return Buys(list, SPELL_APPRENTICE) && RidingErrandDue(*riding) && MarketKept(list) >= riding->copper;
    };
    auto const same = [](NeedList const& a, NeedList const& b)
    {
        return a.reserve == b.reserve && a.shortfall == b.shortfall && MarketKept(a) == MarketKept(b) &&
               std::equal(a.needs.begin(), a.needs.end(), b.needs.begin(), b.needs.end(),
                          [](Need const& x, Need const& y) { return x.kind == y.kind && x.funded == y.funded; });
    };

    std::mt19937_64 random(seed);
    auto const roll = [&random](std::uint32_t below) { return static_cast<std::uint32_t>(random() % below); };
    std::uint32_t asked = 0;
    std::uint32_t mountOnly = 0;
    std::uint32_t failsUnheld = 0;
    std::string fault;
    auto const expect = [&fault](bool holds, char const* what)
    {
        if (!holds && fault.empty())
            fault = what;
    };
    for (std::uint32_t round = 0; round < 20000; ++round)
    {
        std::uint8_t const level = static_cast<std::uint8_t>(18 + roll(25));
        bool const known = roll(3) == 0;
        Snapshot bot = Bot(index, roll(2) ? CLASS_WARRIOR : CLASS_HUNTER, level, roll(12 * GOLD),
                           static_cast<std::uint8_t>(level - roll(6)),
                           known ? std::vector<std::uint32_t>{SPELL_APPRENTICE} : std::vector<std::uint32_t>{});
        if (known)
            bot.groundMountSkill = 0;
        bot.traits = Traits(static_cast<int>(roll(201)) - 100, 0, roll(4) == 0);
        if (roll(2))
        {
            bot.repairCost = roll(3 * GOLD);
            bot.lowestDurabilityPercent = static_cast<std::uint8_t>(roll(100));
        }
        if (roll(2))
            SetStock(bot, UpkeepStock::Food, 0);
        NeedRates const rates = Rates(level, static_cast<float>(5 + roll(40)));
        NeedList const before = ComputeNeeds(bot, index, rates);
        std::uint32_t const missing = missingFor(bot, before);
        if (!missing)
            continue;
        ++asked;
        mountOnly += known ? 1 : 0;
        RankValue const rank = *Rank(before, SPELL_APPRENTICE);
        expect(missing <= rank.Price(), "never more than the price");

        // On the way: it holds back what it has, and buys nothing yet
        Snapshot waiting = bot;
        waiting.mountGold = missing;
        NeedList const onTheWay = ComputeNeeds(waiting, index, rates);
        expect(MarketKept(onTheWay) >= std::min(missing, bot.money), "the market takes of the gold for the mount");
        expect(!missingFor(waiting, onTheWay), "asked for twice in a life");

        // It arrived
        Snapshot rich = waiting;
        rich.money += missing;
        NeedList const list = ComputeNeeds(rich, index, rates);
        expect(paid(list), "the gold given does not pay the rank and its mount");
        NeedList trip = list;
        ApplyTripFunds(trip, PlanFunds(list));
        expect(paid(trip), "the trip's plan does not pay it");
        Snapshot worn = rich;
        worn.repairCost += 5 * GOLD;
        NeedList repairs = ComputeNeeds(worn, index, rates);
        ApplyTripFunds(repairs, PlanFunds(list));
        Need const* const riding = Find(repairs, NeedOrder::Riding);
        expect(riding && RidingErrandDue(*riding), "a repair grown on the way takes of it");
        Snapshot fare = rich;
        fare.money =
            static_cast<std::uint32_t>(std::max<std::uint64_t>(rank.Price(), fare.money > 200 ? fare.money - 200 : 0));
        expect(paid(ComputeNeeds(fare, index, rates)), "a fare on the way stops it");

        Snapshot unheld = rich;
        unheld.mountGold = 0;
        NeedList const plain = ComputeNeeds(unheld, index, rates);
        failsUnheld += Find(plain, NeedOrder::Riding) && paid(plain) ? 0 : 1;

        // The rank is learned, the mount is left; then it has both
        Snapshot learned = Bot(index, bot.cls, level, 0, level, {SPELL_APPRENTICE});
        rich.knownRidingSpells = learned.knownRidingSpells;
        rich.skills = learned.skills;
        rich.groundMountSkill = 0;
        rich.money -= static_cast<std::uint32_t>(rank.training);
        expect(paid(ComputeNeeds(rich, index, rates)), "the rank learned, the mount is not paid");
        rich.money -= static_cast<std::uint32_t>(rank.mount);
        rich.groundMountSkill = learned.groundMountSkill;
        Snapshot never = rich;
        never.mountGold = 0;
        expect(same(ComputeNeeds(rich, index, rates), ComputeNeeds(never, index, rates)),
               "the gift outlives the mount");
    }
    std::cout << "    " << asked << " asks, " << mountOnly << " for the mount alone; without the rule " << failsUnheld
              << " would not pay it\n";
    Check(fault.empty() && asked > 1000 && mountOnly > 100, "the gold given pays the first mount: " + fault);
    Check(failsUnheld > asked / 20, "without holding the gift many would not");

    Snapshot poor = Bot(index, CLASS_WARRIOR, 40, 2 * GOLD, 40, {SPELL_APPRENTICE});
    Check(!missingFor(poor, ComputeNeeds(poor, index, Rates(40, 50.0f))), "no gold for the second rank");
    Snapshot enough = Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20);
    Check(!missingFor(enough, ComputeNeeds(enough, index, Rates(20))), "none for a bot that pays it itself");
    Snapshot rare = Bot(index, CLASS_WARRIOR, 20, 2 * GOLD, 20);
    Check(!missingFor(rare, ComputeNeeds(rare, index, Rates(20, 0.0f))), "none for one that does not want to ride");
    Snapshot young = Bot(index, CLASS_WARRIOR, 19, 2 * GOLD, 19);
    Check(!missingFor(young, ComputeNeeds(young, index, Rates(19))), "none below the rank's level");
}

void AmmoType(UpkeepIndex const& index)
{
    std::cout << "Scenario: the ammo of the ranged weapon (WU3 review NOTE 8)\n";
    Check(AmmoFor(UpkeepItem::SUBCLASS_WEAPON_BOW) == UpkeepItem::SUBCLASS_ARROW &&
              AmmoFor(UpkeepItem::SUBCLASS_WEAPON_CROSSBOW) == UpkeepItem::SUBCLASS_ARROW &&
              AmmoFor(UpkeepItem::SUBCLASS_WEAPON_GUN) == UpkeepItem::SUBCLASS_BULLET && AmmoFor(16) == 0 &&
              AmmoFor(0) == 0,
          "bows and crossbows fire arrows, guns bullets, thrown weapons and wands none");
    Snapshot bow = Bot(index, CLASS_HUNTER, 30, 100 * GOLD, 30);
    SetStock(bow, UpkeepStock::Ammo, 0);
    bow.stock.push_back({ITEM_BULLET, 2000, StockBit(UpkeepStock::Ammo), 0,
                         static_cast<std::uint8_t>(UpkeepItem::SUBCLASS_BULLET), DAMAGE_BULLET});
    NeedList const bowNeeds = Show("hunter with a bow, 2000 bullets and no arrows", bow, index, Rates(30));
    Need const* arrows = Find(bowNeeds, NeedOrder::Ammo);
    Check(Stock(bow, UpkeepStock::Ammo) == 0 && arrows && arrows->due && arrows->item == ITEM_RAZOR_ARROW,
          "the bullets do not count for a bow and the need buys arrows, not the cheaper bullets");
    bool bulletOffered = false;
    for (VendorOffer const& offer : index.Offers(UpkeepStock::Ammo))
        bulletOffered = bulletOffered || (offer.item == ITEM_BULLET && OfferFits(offer, bow, UpkeepStock::Ammo));
    Check(!bulletOffered, "no bullet offer fits a hunter with a bow");
    Snapshot gun = bow;
    gun.ammoSubClass = static_cast<std::uint8_t>(UpkeepItem::SUBCLASS_BULLET);
    gun.ammoDamage = DAMAGE_BULLET;
    Check(Stock(gun, UpkeepStock::Ammo) == 2000 && !Find(ComputeNeeds(gun, index, Rates(30)), NeedOrder::Ammo),
          "with a gun the bullets count: no ammo need");
    gun.stock.clear();
    NeedList const gunNeeds = ComputeNeeds(gun, index, Rates(30));
    Need const* bullets = Find(gunNeeds, NeedOrder::Ammo);
    Check(bullets && bullets->item == ITEM_BULLET, "an empty gun hunter buys bullets");
    Snapshot none = bow;
    none.ammoSubClass = 0;
    Check(!Find(ComputeNeeds(none, index, Rates(30)), NeedOrder::Ammo), "a hunter without a ranged weapon: no ammo");
}

void StockErrand(UpkeepIndex const& index)
{
    std::cout << "Scenario: a low stock makes the errand due (the same call as the repair)\n";
    Snapshot hunter = Bot(index, CLASS_HUNTER, 30, 100 * GOLD, 30);
    SetStock(hunter, UpkeepStock::Ammo, 50);
    NeedList const due = ComputeNeeds(hunter, index, Rates(30));
    Need const* ammo = Find(due, NeedOrder::Ammo);
    Check(ammo && ammo->lotSize == 200 && ammo->lotPrice == 10 && ammo->target > 0 && StockErrandDue(due) &&
              PayableKinds(due, true) == StockBit(UpkeepStock::Ammo),
          "ammo below a quarter of its target with gold for a lot: the errand is due");
    hunter.money = 5;
    NeedList const poor = ComputeNeeds(hunter, index, Rates(30));
    Check(!StockErrandDue(poor) && !PayableKinds(poor, true), "gold below one lot: no errand (it would buy nothing)");
    hunter.money = 100 * GOLD;
    SetStock(hunter, UpkeepStock::Ammo, StockTarget(hunter, NeedRates{}, UpkeepStock::Ammo) / 2);
    NeedList const half = ComputeNeeds(hunter, index, Rates(30));
    Check(Find(half, NeedOrder::Ammo) && !StockErrandDue(half) &&
              PayableKinds(half, false) == StockBit(UpkeepStock::Ammo),
          "half the target: a need that joins a trip, no errand of its own");
    SetStock(hunter, UpkeepStock::Ammo, 50);
    hunter.refusedStock = StockBit(UpkeepStock::Ammo);
    NeedList const full = ComputeNeeds(hunter, index, Rates(30));
    Need const* refused = Find(full, NeedOrder::Ammo);
    Check(refused && !StockPayable(*refused) && !StockErrandDue(full) && !PayableKinds(full, true),
          "a purchase refused with the bags full: the urgent need stays, no errand and no wanted kind (ED12)");
    hunter.refusedStock = StockBit(UpkeepStock::Water);
    NeedList const other = ComputeNeeds(hunter, index, Rates(30));
    Check(PayableKinds(other, true) == StockBit(UpkeepStock::Ammo), "another kind refused: the ammo errand stays");
}

bool CopperWithinFunded(std::vector<ShopLine> const& lines)
{
    bool within = true;
    for (ShopLine const& line : lines)
    {
        within = within && line.copper <= line.funded && line.copper == std::uint64_t(line.lots) * line.lotPrice;
        std::cout << "    " << Describe(line) << "\n";
    }
    return within;
}

ShopLine const* Line(std::vector<ShopLine> const& lines, UpkeepStock kind)
{
    for (ShopLine const& line : lines)
        if (line.kind == kind)
            return &line;
    return nullptr;
}

void ShoppingOrder(UpkeepIndex const& index)
{
    std::cout << "Scenario: two needs and gold for one buy by the order (ammo, food and water, reagents)\n";
    Snapshot hunter = Bot(index, CLASS_HUNTER, 10, 100 * GOLD, 10);
    SetStock(hunter, UpkeepStock::Ammo, 0);
    SetStock(hunter, UpkeepStock::Food, 0);
    NeedList const rich = ComputeNeeds(hunter, index, Rates(10));
    Need const* ammoNeed = Find(rich, NeedOrder::Ammo);
    hunter.money = static_cast<std::uint32_t>(ammoNeed ? ammoNeed->copper : 0) + 20;  // under one 25c bread
    NeedList const hunterNeeds = Show("hunter, no arrows, no food, gold for the arrows", hunter, index, Rates(10));
    std::cout << "   at the general goods vendor (bread and arrows):\n";
    std::vector<ShopLine> const general = PlanShopping(hunterNeeds, index, hunter, VENDOR_GENERAL);
    bool const within = CopperWithinFunded(general);
    ShopLine const* ammo = Line(general, UpkeepStock::Ammo);
    ShopLine const* food = Line(general, UpkeepStock::Food);
    Check(ammo && ammo->outcome == ShopOutcome::Buy && ammo->item == ITEM_ARROW &&
              std::uint64_t(ammo->lots) * ammo->lotSize >= ammo->units && food &&
              food->outcome == ShopOutcome::Budget && food->funded < food->lotPrice,
          "the hunter buys the arrows to the target; the food gets less than a lot and is skipped for the budget");
    Check(within, "every line spends at most its funded share, in whole lots");
    std::vector<ShopLine> const arms = PlanShopping(hunterNeeds, index, hunter, VENDOR_ARMS);
    Check(Line(arms, UpkeepStock::Food) && Line(arms, UpkeepStock::Food)->outcome == ShopOutcome::NotSold,
          "the weapon vendor sells no food: not sold");

    Snapshot mage = Bot(index, CLASS_MAGE, 12, 100 * GOLD, 12);
    mage.stock.clear();
    NeedRates measured = Rates(12);
    measured.usePerHour[static_cast<std::size_t>(UpkeepStock::Food)] = 4.0f;  // a mage that eats bought food
    NeedList const mageRich = ComputeNeeds(mage, index, measured);
    Need const* foodNeed = Find(mageRich, NeedOrder::FoodWater, UpkeepStock::Food);
    mage.money = static_cast<std::uint32_t>(foodNeed ? foodNeed->copper : 0) + 500;  // under one 10s powder
    NeedList const mageNeeds =
        Show("mage with a measured food use, no food, no powder, gold for the food", mage, index, measured);
    Need const* reagent = Find(mageNeeds, NeedOrder::ReagentPoison, UpkeepStock::Reagent);
    std::cout << "   at the inn, then at the reagent vendor:\n";
    std::vector<ShopLine> const inn = PlanShopping(mageNeeds, index, mage, VENDOR_INN);
    std::vector<ShopLine> const reagents = PlanShopping(mageNeeds, index, mage, VENDOR_REAGENT);
    bool const mageWithin = CopperWithinFunded(inn) && CopperWithinFunded(reagents);
    Check(foodNeed && foodNeed->target == 12 && Line(inn, UpkeepStock::Food) &&
              Line(inn, UpkeepStock::Food)->outcome == ShopOutcome::Buy && reagent && reagent->funded == 500 &&
              Line(reagents, UpkeepStock::Reagent) &&
              Line(reagents, UpkeepStock::Reagent)->outcome == ShopOutcome::Budget,
          "the measured use replaces the mage's default 0; food before reagents, the powder skipped for the budget");
    Check(mageWithin, "the mage's lines spend at most their funded shares");
}

Need const* ReagentNeed(NeedList const& list, std::uint32_t item)
{
    for (Need const& need : list.needs)
        if (need.stock == UpkeepStock::Reagent && need.item == item)
            return &need;
    return nullptr;
}

StockItem ReagentOf(std::uint32_t item, std::uint32_t count) { return {item, count, StockBit(UpkeepStock::Reagent)}; }

// Economy EC64b: a need per bought reagent, to its own target from its own count; the spare one from spare gold
void ReagentNeeds(UpkeepIndex const& index)
{
    std::cout << "Scenario: each class reagent is a need of its own (EC64b)\n";
    StockMask const reagentBit = StockBit(UpkeepStock::Reagent);
    std::vector<ClassReagents::Purchase> const mageBuys = {{ITEM_POWDER, 1, false}, {ITEM_RUNE, 1, true}};

    Snapshot druid = Bot(index, CLASS_DRUID, 60, 100 * GOLD, 60);
    ShopsReagents(druid, {{ITEM_THORNROOT, 1, false}, {ITEM_IRONWOOD, 1, false}});
    druid.stock.push_back(ReagentOf(ITEM_MAPLE, 3));
    NeedList const druidNeeds = Show("druid with 3 seeds of an old rank", druid, index, Rates(60));
    Need const* const seed = ReagentNeed(druidNeeds, ITEM_IRONWOOD);
    Need const* const root = ReagentNeed(druidNeeds, ITEM_THORNROOT);
    Check(seed && root && seed->due && root->due && seed->units == 3 && root->units == 3 &&
              !ReagentNeed(druidNeeds, ITEM_MAPLE),
          "the old seeds answer nothing: the seed and the root of the ranks it casts are due, 3 each");
    std::uint32_t bought = 0;
    for (ShopLine const& line : PlanShopping(druidNeeds, index, druid, VENDOR_REAGENT))
        bought += line.kind == UpkeepStock::Reagent && line.outcome == ShopOutcome::Buy &&
                  (line.item == ITEM_IRONWOOD || line.item == ITEM_THORNROOT) && line.lots == 3;
    Check(bought == 2, "one visit buys both");
    Check(KeepOf(&index, druid, Rates(60), ReagentOf(ITEM_MAPLE, 3)).verdict == StockVerdict::Surplus,
          "the old seeds are surplus");

    // Each reagent spends its own share of the trip's plan
    TripFunds plan = PlanFunds(druidNeeds);
    NeedList later = druidNeeds;
    if (seed)
        SpendFund(plan, *seed, seed->funded);
    ApplyTripFunds(later, plan);
    Need const* const seedLater = ReagentNeed(later, ITEM_IRONWOOD);
    Need const* const rootLater = ReagentNeed(later, ITEM_THORNROOT);
    Check(seedLater && rootLater && root && !seedLater->funded && root->funded == root->copper &&
              rootLater->funded == root->funded,
          "the seeds paid for, the root keeps its own share of the trip's gold");

    Snapshot mage = Bot(index, CLASS_MAGE, 60, 1000 * GOLD, 60);
    ShopsReagents(mage, mageBuys);
    NeedList const mageNeeds = Show("mage with 3 powders and no rune", mage, index, Rates(60));
    Need const* const rune = ReagentNeed(mageNeeds, ITEM_RUNE);
    Check(rune && rune->units == 3 && rune->order == NeedOrder::Use && !rune->due && rune->funded == rune->copper &&
              !ReagentNeed(mageNeeds, ITEM_POWDER),
          "the powders do not answer the runes: 3 wanted, never due, paid from the gold above the reserve");
    Check(VendorCover(index, mage, mageNeeds, reagentBit).count(VENDOR_RUNE), "a vendor with the rune covers it");

    Snapshot poor = Bot(index, CLASS_MAGE, 20, 2500, 20);
    ShopsReagents(poor, mageBuys);
    NeedList const poorNeeds = Show("mage at 20, 25 silver, the reserve above it", poor, index, Rates(20));
    Need const* const poorRune = ReagentNeed(poorNeeds, ITEM_RUNE);
    std::vector<ShopLine> const poorLines = PlanShopping(poorNeeds, index, poor, VENDOR_REAGENT);
    Check(poorNeeds.reserve > poor.money && poorRune && !poorRune->funded && !StockErrandDue(poorNeeds) &&
              Line(poorLines, UpkeepStock::Reagent) &&
              Line(poorLines, UpkeepStock::Reagent)->outcome == ShopOutcome::Budget,
          "no gold above the reserve: no rune and no trip");

    Snapshot dry = mage;
    dry.stock.clear();
    NeedList const dryNeeds = ComputeNeeds(dry, index, Rates(60));
    auto const dryCover = VendorCover(index, dry, dryNeeds, reagentBit);
    Check(ReagentNeed(dryNeeds, ITEM_POWDER) && ReagentNeed(dryNeeds, ITEM_POWDER)->due &&
              ReagentNeed(dryNeeds, ITEM_RUNE) && dryCover.count(VENDOR_REAGENT) && !dryCover.count(VENDOR_RUNE),
          "the powder due: the vendor with only the rune covers nothing");

    ShopsReagents(dry, {{ITEM_POWDER, 5, false}});
    NeedRates mixed = Rates(80);
    mixed.usePerHour[static_cast<std::size_t>(UpkeepStock::Reagent)] = 40.0f;
    NeedList const feast = ComputeNeeds(dry, index, mixed);
    Check(ReagentNeed(feast, ITEM_POWDER) && ReagentNeed(feast, ITEM_POWDER)->target == 15 &&
              !UseMeasured(CLASS_MAGE, 80, UpkeepStock::Reagent),
          "5 powders a cast: 15 wanted, whatever the kind's fall was measured at");

    dry.knownReagents = {ITEM_POWDER, ITEM_RUNE};
    Check(KeepOf(&index, dry, mixed, ReagentOf(ITEM_RUNE, 9)).verdict == StockVerdict::None &&
              KeepOf(&index, dry, mixed, ReagentOf(ITEM_POWDER, 20)).keep == 15,
          "a reagent kept and not bought is no stock; a bought one is kept to its target");
}

void KeptItems(UpkeepIndex const& index)
{
    std::cout << "Scenario: only what the generic sell keeps (WU6 review finding 1)\n";
    Snapshot novice = Bot(index, CLASS_MAGE, 9, 100 * GOLD, 9);
    novice.stock.clear();
    Snapshot adept = Bot(index, CLASS_MAGE, 12, 100 * GOLD, 12);
    adept.stock.clear();
    Snapshot warrior = Bot(index, CLASS_WARRIOR, 30, 100 * GOLD, 30);
    warrior.stock.clear();
    NeedList const noviceNeeds = Show("mage before the powder's spell, empty bags", novice, index, Rates(9));
    NeedList const adeptNeeds = ComputeNeeds(adept, index, Rates(12));
    NeedList const warriorNeeds = ComputeNeeds(warrior, index, Rates(30));
    Check(!ReagentKnown(novice, ITEM_POWDER) && !Find(noviceNeeds, NeedOrder::ReagentPoison) &&
              !StockErrandDue(noviceNeeds) &&
              !VendorCover(index, novice, noviceNeeds, StockBit(UpkeepStock::Reagent)).count(VENDOR_REAGENT),
          "a reagent of a spell the mage has not learned: no need, no errand, no vendor covers it");
    Check(ReagentKnown(adept, ITEM_POWDER) && Find(adeptNeeds, NeedOrder::ReagentPoison, UpkeepStock::Reagent),
          "the spell learned: the reagent need");
    Snapshot glyphed = adept;
    ShopsReagents(glyphed, {});  // the live reading drops a spell cast without its reagent
    NeedList const glyphedNeeds = ComputeNeeds(glyphed, index, Rates(12));
    Check(!ReagentKnown(glyphed, ITEM_POWDER) && !Find(glyphedNeeds, NeedOrder::ReagentPoison) &&
              !StockErrandDue(glyphedNeeds),
          "the spell cast without its reagent (a glyph): no need, no errand (WU26a-fix)");
    Check(!Find(warriorNeeds, NeedOrder::ReagentPoison), "a class no spell of which uses the powder: no need");

    // A warlock's reagent of a quest's spell (on no trainer list) no bot casts: the generic line leaves every class
    // reagent to the errand visit, whose list leaves this one out (EC.28). The line reads the bot's spells only, so
    // the index being ready or not changes nothing
    Snapshot warlock = Bot(index, CLASS_WARLOCK, 60, 100 * GOLD, 60);
    warlock.stock.clear();
    warlock.knownReagents = {ITEM_FIGURINE};
    for (bool const ready : {true, false})
    {
        Snapshot at = warlock;
        at.upkeepVersion = ready ? index.version : 0;
        Check(!ShelfSellsMaterial(at.knownReagents, ITEM_FIGURINE) && ShelfSellsMaterial(at.knownReagents, ITEM_POWDER),
              "the shelf line buys no reagent of a spell the bot knows, index ready or not");
    }
    NeedList const warlockNeeds = ComputeNeeds(warlock, index, Rates(60));
    std::vector<ShopLine> const warlockLines = PlanShopping(warlockNeeds, index, warlock, VENDOR_REAGENT);
    Check(!Find(warlockNeeds, NeedOrder::ReagentPoison, UpkeepStock::Reagent) &&
              !VendorCover(index, warlock, warlockNeeds, StockBit(UpkeepStock::Reagent)).count(VENDOR_REAGENT) &&
              !Line(warlockLines, UpkeepStock::Reagent),
          "the reagent of a spell no bot casts is kept and not bought");

    Snapshot hunter = Bot(index, CLASS_HUNTER, 30, 100 * GOLD, 30);
    SetStock(hunter, UpkeepStock::Ammo, 0);
    hunter.ammoDamage = 0;
    hunter.stock.push_back({ITEM_ARROW, 2000, StockBit(UpkeepStock::Ammo), 0, ARROWS, DAMAGE_ARROW});
    NeedList const hunterNeeds =
        Show("hunter at 30 with 2000 level 1 arrows, no ammo equipped", hunter, index, Rates(30));
    Need const* ammo = Find(hunterNeeds, NeedOrder::Ammo);
    std::vector<ShopLine> const general = PlanShopping(hunterNeeds, index, hunter, VENDOR_GENERAL);
    std::vector<ShopLine> const arms = PlanShopping(hunterNeeds, index, hunter, VENDOR_ARMS);
    std::unordered_map<std::uint32_t, StockMask> const ammoCover =
        VendorCover(index, hunter, hunterNeeds, StockBit(UpkeepStock::Ammo));
    std::cout << "   at the general goods vendor, then at the weapon vendor:\n";
    bool const within = CopperWithinFunded(general) && CopperWithinFunded(arms);
    Check(ammo && ammo->due && ammo->keptGrade == DAMAGE_RAZOR && ammo->item == ITEM_RAZOR_ARROW &&
              Stock(hunter, UpkeepStock::Ammo, ammo->keptGrade) == 0,
          "none equipped: the best offer's grade, the old arrows do not count, a due need of the new grade");
    Check(within && Line(general, UpkeepStock::Ammo) &&
              Line(general, UpkeepStock::Ammo)->outcome == ShopOutcome::NotSold && Line(arms, UpkeepStock::Ammo) &&
              Line(arms, UpkeepStock::Ammo)->outcome == ShopOutcome::Buy &&
              Line(arms, UpkeepStock::Ammo)->item == ITEM_RAZOR_ARROW && !ammoCover.count(VENDOR_GENERAL) &&
              ammoCover.count(VENDOR_ARMS),
          "the general vendor's old grade is not bought and does not cover the need; the weapon vendor's is");

    // Demand does not answer this rogue (no stock want, as a granted kind): the best offer by level, no grade (WU37b)
    Snapshot rogue = Bot(index, CLASS_ROGUE, 30, 300, 30);
    SetStock(rogue, UpkeepStock::Poison, 0);
    NeedList const rogueNeeds =
        Show("rogue at 30 without poison, 3 silver, demand not answering", rogue, index, Rates(30));
    Need const* poison = Find(rogueNeeds, NeedOrder::ReagentPoison, UpkeepStock::Poison);
    std::unordered_map<std::uint32_t, StockMask> const poisonCover =
        VendorCover(index, rogue, rogueNeeds, StockBit(UpkeepStock::Poison));
    std::vector<ShopLine> const stable = PlanShopping(rogueNeeds, index, rogue, VENDOR_STABLE);
    std::cout << "   at the stable (only the dearer lot of 5 for 6 silver):\n";
    CopperWithinFunded(stable);
    Check(poison && poison->item == ITEM_INSTANT_2 && poison->keptGrade == 0 && poison->lotPrice == 100 &&
              StockPayable(*poison) && poison->funded < 600,
          "the best offer by level, no kept grade; the gold pays the poison vendor's lot");
    Check(poisonCover.count(VENDOR_POISON) && !poisonCover.count(VENDOR_STABLE) && Line(stable, UpkeepStock::Poison) &&
              Line(stable, UpkeepStock::Poison)->outcome == ShopOutcome::Budget,
          "the stable's own lot is beyond the funded share: it covers nothing (a visit there would skip for budget)");
    rogue.stock.push_back({ITEM_INSTANT_1, 10, StockBit(UpkeepStock::Poison)});
    Check(!Find(ComputeNeeds(rogue, index, Rates(30)), NeedOrder::ReagentPoison, UpkeepStock::Poison),
          "10 of a lower rank count (no poison grade): no poison need");
}

void EquippedAmmo(UpkeepIndex const& index)
{
    std::cout << "Scenario: ammo judged against the equipped ammo's damage (WU6 review 2 finding 1)\n";
    Snapshot hunter = Bot(index, CLASS_HUNTER, 76, 1000 * GOLD, 76);
    SetStock(hunter, UpkeepStock::Ammo, 0);
    hunter.ammoDamage = DAMAGE_SARONITE;
    hunter.stock.push_back({ITEM_SARONITE, 6000, StockBit(UpkeepStock::Ammo), 0, ARROWS, DAMAGE_SARONITE});
    NeedList const needs =
        Show("hunter at 76 with 6000 equipped level 72 arrows (damage 67.5)", hunter, index, Rates(76));
    bool terrorshaftFits = false;
    for (VendorOffer const& offer : index.Offers(UpkeepStock::Ammo))
        terrorshaftFits =
            terrorshaftFits || (offer.item == ITEM_TERRORSHAFT && OfferFits(offer, hunter, UpkeepStock::Ammo));
    Check(!terrorshaftFits && !BestOffer(index, hunter, UpkeepStock::Ammo),
          "the vendor's level 75 arrows (damage 46.5) are worse than the equipped: no offer fits");
    Check(Stock(hunter, UpkeepStock::Ammo, KeptGrade(&index, hunter)) == 6000 && !Find(needs, NeedOrder::Ammo) &&
              !StockErrandDue(needs) &&
              !VendorCover(index, hunter, needs, StockBit(UpkeepStock::Ammo)).count(VENDOR_ARMS) &&
              !Line(PlanShopping(needs, index, hunter, VENDOR_ARMS), UpkeepStock::Ammo),
          "the 6000 count; no ammo need, no errand, no cover, nothing to buy at the weapon vendor");
    SetStock(hunter, UpkeepStock::Ammo, 0);
    NeedList const empty = ComputeNeeds(hunter, index, Rates(76));
    Check(!Find(empty, NeedOrder::Ammo) && !StockErrandDue(empty),
          "the equipped arrows used up: still no need (the item usage would sell every offer)");

    Snapshot worse = Bot(index, CLASS_HUNTER, 76, 1000 * GOLD, 76);
    SetStock(worse, UpkeepStock::Ammo, 100);
    NeedList const worseNeeds =
        Show("hunter at 76 with 100 equipped level 1 arrows (damage 2.5)", worse, index, Rates(76));
    Need const* ammo = Find(worseNeeds, NeedOrder::Ammo);
    std::vector<ShopLine> const arms = PlanShopping(worseNeeds, index, worse, VENDOR_ARMS);
    std::cout << "   at the weapon vendor:\n";
    bool const within = CopperWithinFunded(arms);
    ShopLine const* line = Line(arms, UpkeepStock::Ammo);
    Check(ammo && ammo->due && ammo->item == ITEM_TERRORSHAFT && ammo->keptGrade == DAMAGE_ARROW &&
              Stock(worse, UpkeepStock::Ammo, ammo->keptGrade) == 100 &&
              VendorCover(index, worse, worseNeeds, StockBit(UpkeepStock::Ammo)).count(VENDOR_ARMS) && within && line &&
              line->outcome == ShopOutcome::Buy && line->item == ITEM_TERRORSHAFT && line->lots > 0,
          "worse ammo equipped: the due need buys the vendor's better arrows (the item usage equips them)");
    SetStock(worse, UpkeepStock::Ammo, 6000);
    Check(!Find(ComputeNeeds(worse, index, Rates(76)), NeedOrder::Ammo),
          "6000 of the worse equipped arrows count: no need, the better grade waits for a low stock");
}

void VendorChoice(UpkeepIndex const& index)
{
    std::cout << "Scenario: the vendor that covers the due needs\n";
    Snapshot hunter = Bot(index, CLASS_HUNTER, 10, 100 * GOLD, 10);
    SetStock(hunter, UpkeepStock::Ammo, 0);
    SetStock(hunter, UpkeepStock::Food, 0);
    NeedList const needs = ComputeNeeds(hunter, index, Rates(10));
    StockMask const due = PayableKinds(needs, true);
    StockMask const unmet = PayableKinds(needs, false);
    std::unordered_map<std::uint32_t, StockMask> const cover =
        VendorCover(index, hunter, needs, static_cast<StockMask>(due | unmet));
    auto const covers = [&cover](std::uint32_t entry)
    {
        auto const found = cover.find(entry);
        return found == cover.end() ? StockMask(0) : found->second;
    };
    StockMask const ammo = StockBit(UpkeepStock::Ammo);
    StockMask const food = StockBit(UpkeepStock::Food);
    Check(due == (ammo | food) && covers(VENDOR_INN) == food && covers(VENDOR_ARMS) == ammo &&
              covers(VENDOR_GENERAL) == (ammo | food) && !covers(VENDOR_MOUNTS),
          "the cover: the inn food, the weapon vendor ammo, the general goods vendor both");
    constexpr float LIMIT = 10.0f;
    std::vector<VendorCandidate> near = {{VENDOR_INN, 2.0f, false, covers(VENDOR_INN)},
                                         {VENDOR_ARMS, 3.0f, true, covers(VENDOR_ARMS)},
                                         {VENDOR_GENERAL, 6.0f, false, covers(VENDOR_GENERAL)},
                                         {VENDOR_MOUNTS, 1.0f, false, covers(VENDOR_MOUNTS)}};
    auto const entry = [&near](std::size_t at) { return at == NO_VENDOR ? 0u : near[at].entry; };
    std::size_t const picked = PickVendor(near, false, due, unmet, LIMIT);
    std::cout << "    inn 2 min (food), weapons 3 min (ammo, repairs), general 6 min (both), mounts 1 min: "
              << entry(picked) << "\n";
    Check(entry(picked) == VENDOR_GENERAL, "the vendor covering both due needs wins over two nearer ones");
    Check(entry(PickVendor(near, true, due, unmet, LIMIT)) == VENDOR_ARMS,
          "a repair trip keeps to repairers (WU5), whatever the others cover");
    near[2].walkMinutes = 12.0f;
    Check(entry(PickVendor(near, false, due, unmet, LIMIT)) == VENDOR_INN,
          "the general vendor beyond the walk limit: a tie of one due need each goes to the nearest");
    Check(entry(PickVendor(near, false, 0, 0, std::numeric_limits<float>::max())) == VENDOR_MOUNTS,
          "no needs and no limit: the nearest vendor (the bags' errand)");
    std::vector<VendorCandidate> const far = {{VENDOR_INN, 11.0f, false, food}};
    Check(PickVendor(far, false, due, unmet, LIMIT) == NO_VENDOR, "nothing within the walk limit: no vendor");
}

void UseMeasure()
{
    std::cout << "Scenario: the use per hour from stock falls between visits\n";
    WorldTravel::SlotMeasure measure;
    StockLevels levels;
    levels.basis.fill(1);
    std::size_t const ammo = static_cast<std::size_t>(UpkeepStock::Ammo);
    std::size_t const food = static_cast<std::size_t>(UpkeepStock::Food);
    std::size_t const water = static_cast<std::size_t>(UpkeepStock::Water);
    std::size_t const petFood = static_cast<std::size_t>(UpkeepStock::PetFood);
    std::uint32_t const start = 0xFFFFFFFFu - 60000u;  // the millisecond clock wraps during the test
    constexpr std::uint32_t MINUTE_MS = 60000;
    levels.count[ammo] = 1000;
    levels.count[food] = 20;
    levels.count[water] = 20;
    levels.count[petFood] = 40;
    levels.basis[petFood] = MEAT_DIET;
    SampleUse(measure, levels, CLASS_HUNTER, 10, start);
    Check(measure.UsePerHour[ammo] == 0.0f, "no sample before the first visit's end");
    NoteStock(measure, levels, start);
    StockLevels later = levels;
    later.count[ammo] = 900;
    SampleUse(measure, later, CLASS_HUNTER, 10, start + 5 * MINUTE_MS);
    Check(measure.UsePerHour[ammo] == 0.0f, "5 minutes apart: no sample (window 10 min)");
    later.count[ammo] = 700;
    later.count[food] = 25;    // looted
    later.count[water] = 18;   // a mage would not count this
    later.count[petFood] = 0;  // the pet out of sight (mounted): no diet, no pet food counted
    later.basis[petFood] = 0;
    SampleUse(measure, later, CLASS_HUNTER, 10, start + 30 * MINUTE_MS);
    std::cout << "    after 30 min: ammo " << measure.UsePerHour[ammo] << "/h, food " << measure.UsePerHour[food]
              << "/h, water " << measure.UsePerHour[water] << "/h\n";
    Check(measure.UsePerHour[ammo] > 599.0f && measure.UsePerHour[ammo] < 601.0f,
          "300 arrows in 30 minutes across the clock wrap: 600 per hour");
    Check(measure.UsePerHour[food] == 0.0f && measure.UsePerHour[water] > 3.9f && measure.UsePerHour[water] < 4.1f,
          "the looted food gives no sample; 2 water in 30 minutes: 4 per hour");
    Check(measure.UsePerHour[petFood] == 0.0f, "the pet out of sight reads no pet food: no sample (basis 0)");
    NoteStock(measure, later, start + 30 * MINUTE_MS);
    StockLevels hour = later;
    hour.count[ammo] = 500;
    hour.count[petFood] = 30;
    hour.basis[petFood] = MEAT_DIET;
    SampleUse(measure, hour, CLASS_HUNTER, 10, start + 90 * MINUTE_MS);
    Check(measure.UsePerHour[ammo] > 399.0f && measure.UsePerHour[ammo] < 401.0f,
          "a second sample (200 per hour) averages with the first: 400 per hour");
    Check(measure.UsePerHour[petFood] == 0.0f, "the pet back: a rise from the noted 0 gives no sample either");
    NoteStock(measure, hour, start + 90 * MINUTE_MS);
    StockLevels gun = hour;
    gun.count[ammo] = 0;  // a gun now: the arrows no longer count
    gun.basis[ammo] = static_cast<std::uint32_t>(UpkeepItem::SUBCLASS_BULLET) | 1u << 8;
    SampleUse(measure, gun, CLASS_HUNTER, 10, start + 120 * MINUTE_MS);
    Check(measure.UsePerHour[ammo] > 399.0f && measure.UsePerHour[ammo] < 401.0f,
          "the ranged weapon changed type: the arrows' fall to 0 gives no sample");
    WorldTravel::SlotMeasure mage;
    NoteStock(mage, levels, start);
    SampleUse(mage, later, CLASS_MAGE, 10, start + 30 * MINUTE_MS);
    Check(mage.UsePerHour[water] == 0.0f && mage.UsePerHour[ammo] == 0.0f,
          "a mage's water and ammo are not measured (no default use)");
    Snapshot bot;
    bot.cls = CLASS_HUNTER;
    bot.level = 10;
    bot.ammoSubClass = static_cast<std::uint8_t>(UpkeepItem::SUBCLASS_ARROW);
    NeedRates rates;
    std::uint32_t const byDefault = StockTarget(bot, rates, UpkeepStock::Ammo);
    FillUse(rates, measure);
    std::uint32_t const byMeasure = StockTarget(bot, rates, UpkeepStock::Ammo);
    std::cout << "    ammo target: " << byDefault << " by default, " << byMeasure << " measured\n";
    Check(byDefault == 600 && byMeasure == 1200, "the measured use replaces the default in the target (3 h)");
}

void StaleBits(UpkeepIndex const& index)
{
    std::cout << "Scenario: a snapshot of an older index\n";
    Snapshot bot = Bot(index, CLASS_MAGE, 12, 100 * GOLD, 10);
    bot.upkeepVersion = index.version + 1;
    NeedList const list = ComputeNeeds(bot, index, Rates(12));
    Check(!Find(list, NeedOrder::Training) && list.ranks.empty(), "bit sets of another index version are not read");
}
}  // namespace

// Due training makes a trip only when the funded gold pays the cheapest waiting spell (WU13: RepairErrandDue's rule)
void TrainingGold(UpkeepIndex const& index)
{
    std::cout << "Scenario: the gold test of due training\n";
    // Mage level 12, trained to 9: 2010 (2000), 2012 (2400) and rank 2 (2100, 900) wait, and are due
    Snapshot poor = Bot(index, CLASS_MAGE, 12, 800, 9);
    NeedList const list = ComputeNeeds(poor, index, Rates(12));
    Need const* need = Find(list, NeedOrder::Training);
    Check(
        need && need->due && need->cheapest == 2000 && need->funded == 0,
        "the need is due, its cheapest buyable spell costs 2000 (rank 2 at 900 needs 2010): the gold's 800 buys none, "
        "so the need takes none of it (PN32)");
    Check(need && TrainingLevel(*need) < NeedLevel::Pressing, "gold below the cheapest spell: no errand");
    Snapshot rankOnly = Bot(index, CLASS_MAGE, 12, 900, 9);
    NeedList const behind = ComputeNeeds(rankOnly, index, Rates(12));
    need = Find(behind, NeedOrder::Training);
    Check(need && TrainingLevel(*need) < NeedLevel::Pressing,
          "gold for rank 2 only: no errand (the visit would buy nothing, so the trip would repeat)");
    Snapshot paying = Bot(index, CLASS_MAGE, 12, 2000, 9);
    NeedList const payable = ComputeNeeds(paying, index, Rates(12));
    need = Find(payable, NeedOrder::Training);
    Check(need && need->cheapest == 2000 && TrainingLevel(*need) == NeedLevel::Pressing,
          "gold for the first rank: the errand is due");
    Snapshot priest = Bot(index, CLASS_PRIEST, 58, 6500, 51);
    NeedList const priestPoor = ComputeNeeds(priest, index, Rates(58));
    need = Find(priestPoor, NeedOrder::Training);
    Check(need && need->due && need->cheapest == 42000 && TrainingLevel(*need) < NeedLevel::Pressing,
          "priest 25315 (6500) needs 10929 (42000): 6500 gold buys no trip");
    priest.money = 42000;
    NeedList const priestRich = ComputeNeeds(priest, index, Rates(58));
    need = Find(priestRich, NeedOrder::Training);
    Check(need && TrainingLevel(*need) == NeedLevel::Pressing, "42000 pays the prerequisite: the trip is due");
    Snapshot close = Bot(index, CLASS_MAGE, 11, 100 * GOLD, 9);
    NeedList const notDue = ComputeNeeds(close, index, Rates(11));
    need = Find(notDue, NeedOrder::Training);
    Check(need && !need->due && need->cheapest > 0 && TrainingLevel(*need) < NeedLevel::Pressing,
          "rich but not due: no errand of its own");
}

// What a visit buys: level order within the gold, at the game's price, a skipped spell stays a need
void TrainingBuying(UpkeepIndex const& index)
{
    std::cout << "Scenario: a trainer visit's purchase\n";
    Snapshot bot = Bot(index, CLASS_MAGE, 12, 0, 9);
    TrainerList const& list = *index.ClassList(CLASS_MAGE);
    std::vector<std::size_t> const learnable =
        Learnable(list, index.RidingList(bot.race), bot, bot.knownClassSpells, bot.canLearnClassSpells, 12);
    auto const spells = [&list](TrainingBuy const& buy)
    {
        std::string text;
        for (std::size_t const position : buy.positions)
            text += std::to_string(list.spells[position].spellId) + " ";
        return text;
    };
    Check(learnable.size() == 3, "three spells wait: 2010, 2012 and the second rank 2100");

    TrainingBuy buy = TrainingPurchase(list, learnable, 12, 100 * GOLD, 1.0f);
    Check(buy.positions.size() == 3 && buy.total == 5300 && spells(buy) == "2010 2012 2100 ",
          "rich: all three, in level order, at full price: " + spells(buy));

    buy = TrainingPurchase(list, learnable, 12, 2900, 1.0f);
    Check(
        spells(buy) == "2010 2100 " && buy.total == 2900 && learnable.size() - buy.positions.size() == 1,
        "gold for two of three: 2010 and rank 2 (2012 does not fit and is skipped), 2012 stays a need: " + spells(buy));

    buy = TrainingPurchase(list, learnable, 12, 1000, 1.0f);
    Check(buy.positions.empty() && buy.total == 0,
          "gold for rank 2 only: it is not bought without its first rank (the core would refuse it)");

    buy = TrainingPurchase(list, learnable, 12, 1500, 0.5f);
    Check(spells(buy) == "2010 2100 " && buy.total == 1450,
          "a reputation discount of half: 1000 + 450 fits 1500 where full price buys nothing: " + spells(buy));
    Check(TrainerPrice(901, 0.5f) == 450 && TrainerPrice(900, 1.0f) == 900,
          "the price rounds down, as the core's int32");

    buy = TrainingPurchase(list, learnable, 10, 100 * GOLD, 1.0f);
    Check(spells(buy) == "2010 ", "a spell above the bot's level is not bought");
    buy = TrainingPurchase(list, {}, 12, 100 * GOLD, 1.0f);
    Check(buy.positions.empty() && buy.total == 0, "nothing learnable: nothing bought");
}

void RidingFunded(UpkeepIndex const& index)
{
    std::cout << "Scenario: a riding rank bought against the scaled reserve but funded short is no errand\n";
    // A spendthrift's reserve is scaled down, Fund pays the unscaled needs first (a stock need that is not due
    // included): between the two the rank shows BUY with a funded share below its price
    std::uint64_t shortAt = 0;
    std::uint64_t paidAt = 0;
    bool consistent = true;
    for (std::uint64_t copper = 0; copper <= 300 * GOLD; copper += 50)
    {
        Snapshot bot = Bot(index, CLASS_WARRIOR, 40, static_cast<std::uint32_t>(copper), 40, {SPELL_APPRENTICE});
        bot.traits = Traits(TraitRules::MIN_VALUE, 0, false);
        SetStock(bot, UpkeepStock::Food, StockTarget(bot, NeedRates{}, UpkeepStock::Food) / 2);
        NeedList const list = ComputeNeeds(bot, index, Rates(40, 50.0f));
        Need const* riding = Find(list, NeedOrder::Riding);
        if (!riding)
            continue;
        bool const due = RidingErrandDue(*riding);
        consistent = consistent && due == (riding->funded >= riding->copper);
        if (!due && !shortAt)
            shortAt = copper;
        if (due && !paidAt)
            paidAt = copper;
    }
    std::cout << "    shows BUY but funded short from " << Money(shortAt) << ", errand due from " << Money(paidAt)
              << "\n";
    Check(shortAt && paidAt > shortAt && consistent,
          "the rank shows BUY with a funded share below its price: not an errand; once funded whole it is");
}

// The riding reason (PV10): one word per class the trip start's riding row and the riding trainer's skip row carry
void RidingReasons(UpkeepIndex const& index)
{
    std::cout << "Scenario: the riding reason word\n";
    auto const number = [](RidingWhy const& why, std::string const& word) -> float
    {
        for (std::size_t i = 0; i < why.count; ++i)
            if (word == why.numbers[i].first)
                return why.numbers[i].second;
        return -1.0f;
    };
    NeedList const at20 = ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 100 * GOLD, 20), index, Rates(20));
    RidingWhy const due = RidingReason(at20);
    Check(std::string(due.word) == "ride_due" && due.need && due.price == due.need->copper &&
              number(due, "funded") == static_cast<float>(due.need->copper),
          "a rank bought and funded whole: ride_due, value its price");

    RidingWhy const young = RidingReason(ComputeNeeds(Bot(index, CLASS_WARRIOR, 10, 100 * GOLD, 10), index, Rates(10)));
    Check(std::string(young.word) == "ride_not_eligible" && number(young, "req") == 20.0f,
          "a bot below the rank's level: ride_not_eligible with the required level");

    RidingWhy const rare =
        RidingReason(ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 200 * GOLD, 20), index, Rates(20, 3.0f)));
    Check(std::string(rare.word) == "ride_not_wanted" && number(rare, "worth") < static_cast<float>(rare.price),
          "a bot that rarely travels: ride_not_wanted, its worth below the price");

    NeedList const poor = ComputeNeeds(Bot(index, CLASS_WARRIOR, 20, 2 * GOLD, 20), index, Rates(20));
    RidingWhy const short2 = RidingReason(poor);
    Check(std::string(short2.word) == "ride_unaffordable" && number(short2, "gold") == static_cast<float>(2 * GOLD),
          "a wanted rank the gold does not pay: ride_unaffordable");

    Check(std::string(RidingReason(NeedList{}).word) == "ride_had", "no rank left to buy: ride_had");

    // H1's shape: the list kept from a trip whose plan did not fund riding reads it unfunded, while a plain Fund of
    // the same list (the start's own) pays it whole
    NeedList stale = at20;
    ApplyTripFunds(stale, TripFunds{});
    RidingWhy const kept = RidingReason(stale);
    Check(std::string(kept.word) == "ride_unfunded" && kept.plain >= kept.price && number(kept, "funded") == 0.0f,
          "a list funded by another trip's plan: ride_unfunded, its plain funding pays the rank whole");
    NeedList planned = at20;
    ApplyTripFunds(planned, PlanFunds(at20));
    Check(std::string(RidingReason(planned).word) == "ride_due", "the trip's own plan funds it: ride_due");

    // A mutant one copper short is unfunded, the whole price due
    NeedList oneShort = at20;
    for (Need& need : oneShort.needs)
        if (need.kind == UpkeepKind::Riding)
            need.funded = need.copper - 1;
    Check(std::string(RidingReason(oneShort).word) == "ride_unfunded", "one copper short of the price: ride_unfunded");

    // A spendthrift's rank bought against the scaled reserve, short after the needs before it: unfunded, and a plain
    // Fund pays it no more (the gold really went to the needs first)
    RidingWhy spent;
    NeedList spentList;  // the list spent's pointers read
    for (std::uint64_t copper = 0; copper <= 300 * GOLD && !spent.need; copper += 50)
    {
        Snapshot bot = Bot(index, CLASS_WARRIOR, 40, static_cast<std::uint32_t>(copper), 40, {SPELL_APPRENTICE});
        bot.traits = Traits(TraitRules::MIN_VALUE, 0, false);
        SetStock(bot, UpkeepStock::Food, StockTarget(bot, NeedRates{}, UpkeepStock::Food) / 2);
        spentList = ComputeNeeds(bot, index, Rates(40, 50.0f));
        RidingWhy const why = RidingReason(spentList);
        if (std::string(why.word) == "ride_unfunded")
            spent = why;
    }
    Check(spent.need && spent.plain < spent.price && spent.before > 0,
          "funded short by the needs before it: ride_unfunded, a plain Fund pays it no more");

    NeedList noTrainer = at20;
    for (Need& need : noTrainer.needs)
        if (need.kind == UpkeepKind::Riding)
            need.trainer = 0;
    Check(std::string(RidingReason(noTrainer).word) == "ride_no_trainer", "funded whole, no trainer: ride_no_trainer");
    for (RankValue& value : noTrainer.ranks)
        value.known = true;
    Check(std::string(RidingReason(noTrainer).word) == "ride_mount", "the rank known, the mount left: ride_mount");
}

// Weapon skills (WU15a): a weapon the bot carries whose skill it lacks and its class may learn, at the weapon master
void WeaponMasters()
{
    std::cout << "Scenario: weapon skills at the weapon master\n";
    UpkeepIndex const index = WeaponFixture();
    auto const weaponNeed = [](NeedList const& list) -> Need const*
    {
        for (Need const& need : list.needs)
            if (need.kind == UpkeepKind::WeaponSkill)
                return &need;
        return nullptr;
    };

    Snapshot warrior = Bot(index, CLASS_WARRIOR, 15, 20 * GOLD, 15);
    Carries(warrior, SKILL_MACES);
    NeedList const mace = ComputeNeeds(warrior, index, Rates(15));
    Need const* need = weaponNeed(mace);
    Check(need && need->order == NeedOrder::Training && need->item == SPELL_MACES &&
              need->trainer == TRAINER_WEAPON_MASTER && need->copper == WEAPON_PRICE && need->funded >= need->copper &&
              need->due && WeaponErrandDue(*need),
          "a warrior carrying a mace without Maces trips to its weapon master");
    Check(mace.reserveTraining >= WEAPON_PRICE && mace.reserve >= WEAPON_PRICE,
          "the skill's price joins the training reserve");

    Snapshot poor = warrior;
    poor.money = 500;
    NeedList const shortGold = ComputeNeeds(poor, index, Rates(15));
    Need const* unpaid = weaponNeed(shortGold);
    Check(unpaid && unpaid->funded < unpaid->copper && !WeaponErrandDue(*unpaid),
          "with 500 copper the need stays and makes no trip");

    Snapshot mage = Bot(index, CLASS_MAGE, 15, 20 * GOLD, 15);
    Carries(mage, SKILL_MACES);
    Check(!weaponNeed(ComputeNeeds(mage, index, Rates(15))),
          "a mage carrying a mace has no need: its class never learns");
    Carries(mage, SKILL_DAGGERS);
    Need const* dagger = nullptr;
    NeedList const daggers = ComputeNeeds(mage, index, Rates(15));
    dagger = weaponNeed(daggers);
    Check(dagger && dagger->item == SPELL_DAGGERS && dagger->trainer == TRAINER_WEAPON_MASTER,
          "a mage carrying a dagger without Daggers has the need");

    Snapshot unarmed = Bot(index, CLASS_WARRIOR, 15, 20 * GOLD, 15);
    Check(!weaponNeed(ComputeNeeds(unarmed, index, Rates(15))), "a bot without a weapon it cannot use has no need");
    Carries(unarmed, SKILL_MACES, true);
    Check(!weaponNeed(ComputeNeeds(unarmed, index, Rates(15))), "a bot that knows the skill has no need");
    Snapshot smith = Bot(index, CLASS_WARRIOR, 15, 20 * GOLD, 15);
    Carries(smith, SKILL_BLACKSMITHING);
    Check(!weaponNeed(ComputeNeeds(smith, index, Rates(15))),
          "a profession spell on the merged list is no weapon need");
}

// Profession needs (WR4a): learn, rank and tools of the person's professions, at the tradeskill trainers
void ProfessionNeeds()
{
    std::cout << "Scenario: profession needs (learn, rank, tools)\n";
    using ProfessionRules::Skill;
    constexpr std::uint32_t TRAINER_MINING = 501;
    constexpr std::uint32_t TRAINER_SMITH = 502;
    constexpr std::uint32_t MINING_APPRENTICE = 2575;
    constexpr std::uint32_t MINING_JOURNEYMAN = 2576;
    constexpr std::uint32_t SMITH_APPRENTICE = 2018;
    constexpr std::uint32_t SMITH_JOURNEYMAN = 3100;
    constexpr std::uint32_t SMITH_RECIPE = 2663;       // a recipe the smith trainer teaches (WR11)
    constexpr std::uint32_t SMITH_ITEM_RECIPE = 2667;  // a recipe only a recipe item teaches
    constexpr std::uint32_t SMITH_SOLD_RECIPE = 2668;  // a recipe whose item a vendor sells (WR14b)
    constexpr std::uint32_t SMITH_PLANS = 2881;        // its recipe item, at the smith's vendor
    constexpr std::uint32_t MINING_PICK = 2901;
    constexpr std::uint16_t MINING = 186;
    constexpr std::uint16_t SMITHING = 164;
    // A real trainer lists a rank as the learn spell that teaches it: Apprentice Cooking 2550 is sold as 2551
    constexpr std::uint32_t TRAINER_COOK = 503;
    constexpr std::uint32_t COOKING_APPRENTICE = 2550;
    constexpr std::uint32_t COOKING_SOLD = 2551;
    constexpr std::uint32_t FISHING_POLE = 6256;
    constexpr std::uint16_t COOKING = 185;
    constexpr std::uint16_t FISHING = 356;
    // Tool sellers (WR5b): the supplier sells the pick and the pole, the smith's vendor the pick; nobody the hammer
    constexpr std::uint32_t VENDOR_SUPPLIER = 601;
    constexpr std::uint32_t VENDOR_SMITH = 602;
    constexpr std::uint32_t VENDOR_INN = 603;
    constexpr std::uint32_t ITEM_BREAD = 604;
    // The jeweler's vendor sells its kit and grinder, which have no tool category (NR20: their TOOLS rows make them
    // tools)
    constexpr std::uint32_t VENDOR_JEWEL = 605;
    constexpr std::uint32_t JEWELER_KIT = 20815;
    constexpr std::uint32_t SIMPLE_GRINDER = 20824;
    constexpr std::uint16_t JEWELCRAFTING = 755;
    constexpr std::uint32_t WEAPON = 2;  // ITEM_CLASS_WEAPON
    UpkeepGather input;
    UpkeepItemFacts pickFacts = Item(MINING_PICK, WEAPON, 14, 90, 1, 1);
    pickFacts.tool = true;
    UpkeepItemFacts poleFacts = Item(FISHING_POLE, WEAPON, 20, 23, 1, 0);
    poleFacts.tool = true;
    UpkeepItemFacts bread = Item(ITEM_BREAD, UpkeepItem::CLASS_CONSUMABLE, UpkeepItem::SUBCLASS_FOOD, 25, 1, 1);
    bread.spellCategory = UpkeepItem::CATEGORY_FOOD;
    UpkeepItemFacts plansFacts = Item(SMITH_PLANS, 9, 4, 400, 1, 1);  // ITEM_CLASS_RECIPE, blacksmithing
    plansFacts.tool = true;
    plansFacts.recipe = true;
    UpkeepItemFacts kitFacts = Item(JEWELER_KIT, 7, 0, 60, 1, 1);  // ITEM_CLASS_TRADE_GOODS
    kitFacts.tool = true;
    UpkeepItemFacts grinderFacts = Item(SIMPLE_GRINDER, 7, 0, 40, 1, 1);
    grinderFacts.tool = true;
    input.items = {pickFacts, poleFacts, bread, plansFacts, kitFacts, grinderFacts};
    input.vendorItems = {{VENDOR_SUPPLIER, MINING_PICK}, {VENDOR_SUPPLIER, FISHING_POLE}, {VENDOR_SMITH, MINING_PICK},
                         {VENDOR_SMITH, SMITH_PLANS},    {VENDOR_INN, ITEM_BREAD},        {VENDOR_JEWEL, JEWELER_KIT},
                         {VENDOR_JEWEL, SIMPLE_GRINDER}};
    input.trainers.push_back({TRAINER_MINING,
                              TrainerKind::Tradeskill,
                              0,
                              {Spell(MINING_APPRENTICE, 10, 5), Spell(MINING_JOURNEYMAN, 100, 10)}});
    TrainerSpell smithRecipe = Spell(SMITH_RECIPE, 300, 5);
    smithRecipe.reqSkillLine = 164;  // blacksmithing: the row asks skill 75 of its learner (WPC27)
    smithRecipe.reqSkillRank = 75;
    input.trainers.push_back({TRAINER_SMITH,
                              TrainerKind::Tradeskill,
                              0,
                              {Spell(SMITH_APPRENTICE, 5 * GOLD, 5), Spell(SMITH_JOURNEYMAN, 500, 10), smithRecipe}});
    TrainerSpell cookingSold = Spell(COOKING_SOLD, 100, 0);
    cookingSold.teaches[0] = COOKING_APPRENTICE;
    input.trainers.push_back({TRAINER_COOK, TrainerKind::Tradeskill, 0, {cookingSold}});
    input.trainers.push_back({TRAINER_WARRIOR, TrainerKind::Class, CLASS_WARRIOR, {Spell(1002, 200, 2)}});
    input.trainers.push_back({TRAINER_RIDING, TrainerKind::Mount, 0, {RidingSpell(SPELL_APPRENTICE, 4 * GOLD, 20, 0)}});
    input.trainerEntries = {{TRAINER_MINING, TRAINER_MINING},
                            {TRAINER_SMITH, TRAINER_SMITH},
                            {TRAINER_COOK, TRAINER_COOK},
                            {TRAINER_WARRIOR, TRAINER_WARRIOR},
                            {TRAINER_RIDING, TRAINER_RIDING}};
    // WPC41: the same world where the smith's plans, a tool and the bread ask a standing
    constexpr std::uint32_t SMITHS_FACTION = 59;
    constexpr std::uint32_t HONORED = 5;
    UpkeepGather asking = input;
    for (UpkeepItemFacts& facts : asking.items)
        if (facts.item == SMITH_PLANS || facts.item == MINING_PICK || facts.item == ITEM_BREAD)
        {
            facts.requiredFaction = SMITHS_FACTION;
            facts.requiredFactionRank = HONORED;
        }
    UpkeepIndex const askingIndex = UpkeepIndex::Build(std::move(asking));
    UpkeepIndex index = UpkeepIndex::Build(std::move(input));
    index.version = 7;
    Check(index.TradeskillTrainer(MINING_JOURNEYMAN) == TRAINER_MINING &&
              index.TradeskillTrainer(SMITH_APPRENTICE) == TRAINER_SMITH && index.TradeskillTrainer(1) == 0,
          "the index finds the tradeskill trainer of a rank spell");
    Check(index.TradeskillSpell(COOKING_APPRENTICE) == COOKING_SOLD &&
              index.TradeskillSpell(SMITH_APPRENTICE) == SMITH_APPRENTICE && index.TradeskillSpell(1) == 0 &&
              index.TradeskillTrainer(COOKING_APPRENTICE) == 0,
          "a rank the trainer sells as a learn spell is found by the spell it teaches (2550 as 2551)");

    auto const person = [](Skill gatherer, Skill craft)
    {
        ProfessionRules::BotProfessions result;
        result.Mains = {gatherer, craft};
        return result;
    };
    auto const ladders = [&](Snapshot& bot)
    {
        bot.ladders = {{MINING, MINING_APPRENTICE, 75, 10, 0, 5},
                       {MINING, MINING_JOURNEYMAN, 150, 100, 50, 10},
                       {SMITHING, SMITH_APPRENTICE, 75, 5 * GOLD, 0, 5}};
    };
    auto const need = [](NeedList const& list, ProfessionStep step, std::uint16_t skill) -> Need const*
    {
        for (Need const& candidate : list.needs)
            if (candidate.order == NeedOrder::Profession && candidate.step == step && candidate.skill == skill)
                return &candidate;
        return nullptr;
    };
    auto const hold = [](Snapshot& bot, std::uint16_t skill, std::uint16_t value, std::uint16_t cap)
    { bot.skills.push_back({skill, value, cap}); };

    Snapshot bot = Bot(index, CLASS_WARRIOR, PROFESSION_MIN_LEVEL, 20 * GOLD, 5);
    bot.person = person(Skill::Mining, Skill::Blacksmithing);
    ladders(bot);
    NeedList const fresh = ComputeNeeds(bot, index, Rates(5));
    Need const* learn = need(fresh, ProfessionStep::Learn, MINING);
    Check(learn && learn->kind == UpkeepKind::Profession && learn->item == MINING_APPRENTICE &&
              learn->trainer == TRAINER_MINING && learn->due && ProfessionErrandDue(*learn),
          "a bot with a person and no professions has a learn need for its gatherer at level 6");
    Snapshot five = bot;
    five.level = PROFESSION_MIN_LEVEL - 1;
    hold(five, MINING, 75, 75);
    NeedList const atFive = ComputeNeeds(five, index, Rates(5));
    bool anyProfession = false;
    for (Need const& candidate : atFive.needs)
        anyProfession = anyProfession || candidate.kind == UpkeepKind::Profession;
    Check(!anyProfession && atFive.reserveProfession == 0,
          "at level 5 no profession need at all (no learn, rank or tool; the user, QS32), at level 6 the learn");
    Check(need(fresh, ProfessionStep::Learn, SMITHING), "its craft is a need once the bot can pay for it (20 g)");
    Check(fresh.reserveProfession == 10 + 5 * GOLD && fresh.reserve >= fresh.reserveProfession,
          "the professions' prices are in the reserve (" + Money(fresh.reserveProfession) + ")");

    Snapshot young = bot;
    young.level = 4;
    Check(!need(ComputeNeeds(young, index, Rates(4)), ProfessionStep::Learn, MINING),
          "below the level the trainer asks there is no learn need");
    NeedRates late = Rates(5);
    late.gathererLevel = 12;
    Check(!need(ComputeNeeds(bot, index, late), ProfessionStep::Learn, MINING),
          "the config's gatherer level holds the learn back");

    Snapshot poor = bot;
    poor.money = 2 * GOLD;
    NeedList const poorList = ComputeNeeds(poor, index, Rates(5));
    Check(need(poorList, ProfessionStep::Learn, MINING) && !need(poorList, ProfessionStep::Learn, SMITHING),
          "with 2 g the gatherer is a need and the craft is not (no second gatherer in its place)");

    Snapshot capped = bot;
    hold(capped, MINING, 75, 75);
    capped.level = 12;
    NeedList const rank = ComputeNeeds(capped, index, Rates(12));
    Need const* journeyman = need(rank, ProfessionStep::Rank, MINING);
    Check(journeyman && journeyman->item == MINING_JOURNEYMAN && journeyman->copper == 100 &&
              !need(rank, ProfessionStep::Learn, MINING),
          "a skill at its cap with the level and skill the trainer asks makes the rank a need");
    Snapshot growing = capped;
    growing.skills.clear();
    hold(growing, MINING, 60, 75);
    Check(!need(ComputeNeeds(growing, index, Rates(12)), ProfessionStep::Rank, MINING),
          "a skill below its cap has no rank need");
    Snapshot lowLevel = capped;
    lowLevel.level = 9;
    Check(!need(ComputeNeeds(lowLevel, index, Rates(9)), ProfessionStep::Rank, MINING),
          "without the level the trainer asks there is no rank need");
    Snapshot lowSkill = capped;
    lowSkill.ladders[1].reqSkill = 80;
    Check(!need(ComputeNeeds(lowSkill, index, Rates(12)), ProfessionStep::Rank, MINING),
          "without the skill the trainer asks there is no rank need");

    // Short of gold the professions are funded last: repair takes the gold first
    Snapshot broke = bot;
    broke.person = person(Skill::Mining, Skill::None);
    broke.money = 300;
    broke.repairCost = 300;
    broke.brokenItems = 2;
    NeedList const last = ComputeNeeds(broke, index, Rates(5));
    Need const* repair = Find(last, NeedOrder::Repair);
    Need const* wait = need(last, ProfessionStep::Learn, MINING);
    Check(repair && wait && repair->funded == 300 && wait->funded == 0 && NeedOrder::Profession > NeedOrder::Use,
          "short of gold the repair takes it first and the profession is funded last");

    NeedList locked;
    locked.money = bot.money;
    AddProfessions(locked, index, bot, Rates(5), [](std::uint32_t) { return false; });
    NeedList open;
    open.money = bot.money;
    AddProfessions(open, index, bot, Rates(5), [](std::uint32_t spell) { return MayLearn(spell); });
    Check(locked.needs.empty() && locked.reserveProfession == 0 && !open.needs.empty(),
          "a locked spell is no need (MayLearn is the seam, true with the empty lock set)");

    Snapshot miner = bot;
    hold(miner, MINING, 20, 75);
    NeedList const toolless = ComputeNeeds(miner, index, Rates(5));
    Need const* pick = need(toolless, ProfessionStep::Tool, MINING);
    Check(index.Offers(UpkeepStock::Tool).size() == 6 && index.Offers(UpkeepStock::Food).size() == 1,
          "the index's tool sellers: every vendor row of a tool or recipe item, nothing else");
    Check(pick && pick->item == MINING_PICK && pick->copper == 90 && pick->stock == UpkeepStock::Tool &&
              pick->lotPrice == 90 && pick->units == 1 && pick->due && pick->vendor != 0 && StockPayable(*pick) &&
              !ProfessionErrandDue(*pick) && (PayableKinds(toolless, true) & StockBit(UpkeepStock::Tool)),
          "a miner without a pick has a due tool need of the stock kind Tool, its own trip once funded (WR5b)");
    std::unordered_map<std::uint32_t, StockMask> const toolCover =
        VendorCover(index, miner, toolless, StockBit(UpkeepStock::Tool));
    auto const sellsPick = [&toolCover](std::uint32_t vendor)
    {
        auto const found = toolCover.find(vendor);
        return found != toolCover.end() && (found->second & StockBit(UpkeepStock::Tool));
    };
    Check(sellsPick(VENDOR_SUPPLIER) && sellsPick(VENDOR_SMITH) && !sellsPick(VENDOR_INN),
          "every vendor that sells the pick covers the tool need, the innkeeper does not");
    auto const toolLine = [](std::vector<ShopLine> const& lines) -> ShopLine const*
    {
        for (ShopLine const& line : lines)
            if (line.kind == UpkeepStock::Tool)
                return &line;
        return nullptr;
    };
    std::vector<ShopLine> const atSmith = PlanShopping(toolless, index, miner, VENDOR_SMITH);
    std::vector<ShopLine> const atInn = PlanShopping(toolless, index, miner, VENDOR_INN);
    ShopLine const* bought = toolLine(atSmith);
    ShopLine const* unsold = toolLine(atInn);
    Check(bought && bought->outcome == ShopOutcome::Buy && bought->item == MINING_PICK && bought->lots == 1 &&
              bought->copper == 90 && unsold && unsold->outcome == ShopOutcome::NotSold && unsold->item == MINING_PICK,
          "the stop buys one pick where it is sold; elsewhere the line is not sold");
    Snapshot poorMiner = miner;
    poorMiner.money = 50;
    NeedList const poorTools = ComputeNeeds(poorMiner, index, Rates(5));
    Need const* unpaid = need(poorTools, ProfessionStep::Tool, MINING);
    std::vector<ShopLine> const poorAtSmith = PlanShopping(poorTools, index, poorMiner, VENDOR_SMITH);
    ShopLine const* shortLine = toolLine(poorAtSmith);
    Check(unpaid && unpaid->funded < 90 && !StockPayable(*unpaid) && shortLine &&
              shortLine->outcome == ShopOutcome::Budget,
          "a miner short of the pick's price takes no trip for it; at a stop it is gold short");
    // A jeweler's kit and grinder are tools by their TOOLS rows (NR20): held, neither is a need; without them, a need
    Snapshot jeweler = bot;
    jeweler.person = person(Skill::Mining, Skill::Jewelcrafting);
    hold(jeweler, JEWELCRAFTING, 20, 75);
    Need const* kit = need(ComputeNeeds(jeweler, index, Rates(5)), ProfessionStep::Tool, JEWELCRAFTING);
    Check(kit && kit->item == JEWELER_KIT && kit->due,
          "a jeweler without its kit and grinder has a due tool need for the kit");
    Snapshot equipped = jeweler;
    equipped.toolsHeld = {JEWELER_KIT, SIMPLE_GRINDER};
    Check(!need(ComputeNeeds(equipped, index, Rates(5)), ProfessionStep::Tool, JEWELCRAFTING),
          "a jeweler holding both tools has no tool need: it buys neither again");
    Snapshot smith = bot;
    hold(smith, SMITHING, 20, 75);
    Check(!need(ComputeNeeds(smith, index, Rates(5)), ProfessionStep::Tool, SMITHING),
          "a tool no vendor sells to the bot is no need (never handed out)");
    miner.toolsHeld = {MINING_PICK};
    Check(!need(ComputeNeeds(miner, index, Rates(5)), ProfessionStep::Tool, MINING),
          "a tool is a need only when the bot lacks it: with the pick in the bags there is none");
    Check(!need(fresh, ProfessionStep::Tool, MINING), "no tool need for a profession the bot does not hold");

    Snapshot none = bot;
    none.person.reset();
    Check(!need(ComputeNeeds(none, index, Rates(5)), ProfessionStep::Learn, MINING), "a bot without a person has none");

    // Secondary professions (WR5): learned like a craft once the bot can pay, at the trainer's learn spell
    Snapshot cook = bot;
    cook.person = person(Skill::None, Skill::None);
    cook.person->Secondary = ProfessionRules::SECONDARY_COOKING | ProfessionRules::SECONDARY_FISHING;
    cook.ladders = {{COOKING, COOKING_APPRENTICE, 75, 100, 0, 0}};
    NeedList const cooking = ComputeNeeds(cook, index, Rates(5));
    Need const* learnCooking = need(cooking, ProfessionStep::Learn, COOKING);
    Check(learnCooking && learnCooking->item == COOKING_SOLD && learnCooking->trainer == TRAINER_COOK &&
              ProfessionErrandDue(*learnCooking),
          "a person's secondary profession is a learn need, bought as the trainer's learn spell");
    Check(!need(cooking, ProfessionStep::Learn, FISHING) && !need(cooking, ProfessionStep::Tool, FISHING),
          "no ladder, no learn need; no tool for a profession not held");
    Snapshot poorCook = cook;
    poorCook.money = 50;
    Check(!need(ComputeNeeds(poorCook, index, Rates(5)), ProfessionStep::Learn, COOKING),
          "short of the price a secondary profession is no need");
    Snapshot fisher = cook;
    hold(fisher, FISHING, 10, 75);
    NeedList const fishing = ComputeNeeds(fisher, index, Rates(5));
    Need const* pole = need(fishing, ProfessionStep::Tool, FISHING);
    Check(pole && pole->item == FISHING_POLE && pole->due && pole->vendor == VENDOR_SUPPLIER && pole->copper == 23,
          "a fisher without a pole has a due tool need at the vendor that sells it");

    // The skill path (WR11): a crafter's rank waits for a stretch past the cap; the path's recipes come last
    Snapshot crafter = bot;
    crafter.level = 12;
    crafter.ladders.push_back({SMITHING, SMITH_JOURNEYMAN, 150, 500, 50, 10});
    hold(crafter, SMITHING, 75, 75);
    hold(crafter, MINING, 20, 75);
    Check(need(ComputeNeeds(crafter, index, Rates(12)), ProfessionStep::Rank, SMITHING),
          "without a known path a crafter at its cap has its rank need, as before WR11");
    NeedRates below = Rates(12);
    below.pathKnown = true;
    NeedList const belowList = ComputeNeeds(crafter, index, below);
    Check(!need(belowList, ProfessionStep::Rank, SMITHING) && need(belowList, ProfessionStep::Tool, MINING) &&
              !need(belowList, ProfessionStep::Recipe, SMITHING),
          "a known path whose stretch stays below the cap: no rank for the crafter, no recipe; the tool stays");
    NeedRates past = below;
    past.pathPurchases = {{SMITH_JOURNEYMAN, SMITHING, 500, true},
                          {SMITH_RECIPE, SMITHING, 300, false},
                          {SMITH_ITEM_RECIPE, SMITHING, 150, false},
                          {SMITH_SOLD_RECIPE, SMITHING, 400, false, SMITH_PLANS}};
    NeedList const pathList = ComputeNeeds(crafter, index, past);
    Need const* pathRank = need(pathList, ProfessionStep::Rank, SMITHING);
    Need const* taught = nullptr;
    Need const* fromItem = nullptr;
    Need const* plans = nullptr;
    for (Need const& candidate : pathList.needs)
        if (candidate.step == ProfessionStep::Recipe && candidate.kind == UpkeepKind::Profession)
            (candidate.item == SMITH_RECIPE ? taught : candidate.item == SMITH_PLANS ? plans : fromItem) = &candidate;
    Check(plans && plans->stock == UpkeepStock::Tool && plans->vendor == VENDOR_SMITH && plans->copper == 400 &&
              plans->due && !plans->trainer && !ProfessionErrandDue(*plans) && plans->useItems.size() == 1 &&
              plans->useItems[0] == SMITH_PLANS,
          "a recipe the path buys from a vendor is a due stock need of its recipe item at that vendor (WR14b)");
    // WPC7b: a recipe of the path is a need at its trainer; taught by a quest, at its bill's price, it is none
    auto const recipeNeeded = [&](std::uint32_t quest)
    {
        SkillPath::Path path;
        path.weighed.emplace_back();
        path.chosen = 0;
        path.needs = {{SkillPath::StepKind::Learn, SMITH_RECIPE, 300, 0, SMITHING, quest}};
        NeedList const list = ComputeNeeds(crafter, index, SkillPathBridge::WithPath(below, path));
        return need(list, ProfessionStep::Recipe, SMITHING) != nullptr;
    };
    Check(recipeNeeded(0) && !recipeNeeded(2772), "WPC7b: a quest step of the path gives no need");
    auto const plansNeeded = [&](UpkeepIndex const& at, std::vector<Recipes::Standing> const& standings)
    {
        Snapshot asker = crafter;
        asker.standings = standings;
        for (Need const& candidate : ComputeNeeds(asker, at, past).needs)
            if (candidate.step == ProfessionStep::Recipe && candidate.item == SMITH_PLANS)
                return candidate.vendor == VENDOR_SMITH && candidate.copper == 400;
        return false;
    };
    Check(plansNeeded(askingIndex, {{SMITHS_FACTION, HONORED}}) && plansNeeded(askingIndex, {{SMITHS_FACTION, 7}}),
          "WPC41: with the standing its item asks, the path's recipe is a need at its vendor");
    Check(!plansNeeded(askingIndex, {{SMITHS_FACTION, HONORED - 1}}) && !plansNeeded(askingIndex, {}) &&
              !plansNeeded(askingIndex, {{SMITHS_FACTION + 1, 7}}) && plansNeeded(index, {}),
          "WPC41: without it, or with another faction's, it is no need; an item that asks nothing needs no standing");
    Snapshot exalted = crafter;
    exalted.standings = {{SMITHS_FACTION, 7}};
    Check(!BestOffer(askingIndex, exalted, UpkeepStock::Food) && BestOffer(index, exalted, UpkeepStock::Food) &&
              !NamedOffer(askingIndex, exalted, UpkeepStock::Tool, MINING_PICK) &&
              NamedOffer(index, exalted, UpkeepStock::Tool, MINING_PICK),
          "WPC41: any other item's faction offer stays refused, whatever the standing");
    Snapshot holdsPlans = crafter;
    holdsPlans.materials.push_back({SMITH_PLANS, 1, 0});
    bool plansAgain = false;
    for (Need const& candidate : ComputeNeeds(holdsPlans, index, past).needs)
        plansAgain = plansAgain || (candidate.step == ProfessionStep::Recipe && candidate.item == SMITH_PLANS);
    Check(!plansAgain, "a recipe item in the bags is no need: the recipe use learns it (WR14b)");
    Check(pathRank && pathRank->item == SMITH_JOURNEYMAN && pathRank->trainer == TRAINER_SMITH,
          "a path past the cap makes the crafter's rank a need");
    Check(taught && taught->trainer == TRAINER_SMITH && taught->copper == 300 && taught->due &&
              ProfessionErrandDue(*taught) && Describe(*taught).find("recipe of skill 164") != std::string::npos,
          "the path's trainer recipe is a due need at its trainer, the errand's to buy (" +
              (taught ? Describe(*taught) : std::string("none")) + ")");
    Check(fromItem && fromItem->item == SMITH_ITEM_RECIPE && !fromItem->trainer && !fromItem->due &&
              !ProfessionErrandDue(*fromItem) && pathList.reserveProfession >= 500 + 300 + 150,
          "a recipe only an item teaches counts in the reserve and starts no trainer errand");
    std::size_t firstRecipe = pathList.needs.size();
    bool recipesLast = true;
    for (std::size_t at = 0; at < pathList.needs.size(); ++at)
    {
        bool const recipe =
            pathList.needs[at].kind == UpkeepKind::Profession && pathList.needs[at].step == ProfessionStep::Recipe;
        if (recipe && firstRecipe == pathList.needs.size())
            firstRecipe = at;
        if (!recipe && firstRecipe < at)
            recipesLast = false;
    }
    Check(firstRecipe < pathList.needs.size() && recipesLast && Find(pathList, NeedOrder::Profession) &&
              NeedOrder::Profession > NeedOrder::Training && NeedOrder::Profession > NeedOrder::Riding,
          "the path's recipes are the last needs, after every learn, rank and tool (WR4a's order)");
    // The trainer's row asks skill 75: a bot holding the line below it has no due recipe need (WPC27)
    Snapshot low = crafter;
    for (Planner::Skill& entry : low.skills)
        if (entry.id == SMITHING)
            entry.value = 70;
    Need const* lowRecipe = nullptr;
    for (Need const& candidate : ComputeNeeds(low, index, past).needs)
        if (candidate.step == ProfessionStep::Recipe && candidate.item == SMITH_RECIPE)
            lowRecipe = &candidate;
    Check(lowRecipe && lowRecipe->trainer == TRAINER_SMITH && !lowRecipe->due && !ProfessionErrandDue(*lowRecipe) &&
              index.TradeskillRank(SMITH_RECIPE) == 75 && index.TradeskillRank(1) == 0,
          "a path recipe whose trainer row asks more skill than the bot holds is not due (WPC27)");
    Snapshot knows = crafter;
    knows.knownRecipes = {SMITH_RECIPE};
    NeedList const knownList = ComputeNeeds(knows, index, past);
    bool knownNeed = false;
    for (Need const& candidate : knownList.needs)
        knownNeed = knownNeed || (candidate.step == ProfessionStep::Recipe && candidate.item == SMITH_RECIPE);
    Check(!knownNeed, "a recipe the bot knows is no need");
    NeedList lockedRecipe;
    lockedRecipe.money = crafter.money;
    AddProfessions(lockedRecipe, index, crafter, past, [](std::uint32_t spell) { return spell != SMITH_RECIPE; });
    bool lockedNeed = false;
    bool itemNeed = false;
    for (Need const& candidate : lockedRecipe.needs)
    {
        lockedNeed = lockedNeed || (candidate.step == ProfessionStep::Recipe && candidate.item == SMITH_RECIPE);
        itemNeed = itemNeed || (candidate.step == ProfessionStep::Recipe && candidate.item == SMITH_ITEM_RECIPE);
    }
    Check(!lockedNeed && itemNeed, "MayLearn false removes the path's recipe need, the others stay (WR.11)");
    // A path kept from before the bot dropped the craft (NQ35: a miner whose smith's path still named its recipes)
    // buys none of them: a recipe of a skill the bot does not hold is no need, so no errand goes to that trainer
    Snapshot dropped = bot;
    dropped.level = 12;
    hold(dropped, MINING, 30, 75);
    NeedList const minerList = ComputeNeeds(dropped, index, past);
    bool foreignRecipe = false;
    for (Need const& candidate : minerList.needs)
        foreignRecipe = foreignRecipe || (candidate.step == ProfessionStep::Recipe && candidate.skill == SMITHING);
    Check(!foreignRecipe && need(minerList, ProfessionStep::Tool, MINING),
          "a path's recipe of a skill the bot does not hold is no need; the held skill's tool stays (NQ35)");
}

// The pet need (WU21b): a hunter of 10 or above with Tame Beast and no pet wants the nearest tameable spawn of a
// wanted family at or below its level on its map; an exotic one only with Beast Mastery's aura
constexpr std::uint32_t BEAST_WOLF = 299;     // family 1, levels 10-11, 100 yd
constexpr std::uint32_t BEAST_BOAR = 113;     // family 5, levels 8-9, 300 yd
constexpr std::uint32_t BEAST_BEAR = 1188;    // family 4, level 30, 20 yd
constexpr std::uint32_t BEAST_EXOTIC = 6498;  // family 39 (devilsaur), exotic, level 5, 50 yd
constexpr std::uint32_t BEAST_CAT = 2042;     // family 2, on another map, 5 yd

UpkeepIndex PetFixture()
{
    UpkeepGather input;
    input.trainers.push_back({TRAINER_RIDING, TrainerKind::Mount, 0, {RidingSpell(SPELL_APPRENTICE, 4 * GOLD, 20, 0)}});
    input.trainerEntries = {{TRAINER_RIDING, TRAINER_RIDING}};
    input.tameable = {{0, 100.0f, 0.0f, 0.0f, BEAST_WOLF, 1, 11, false},
                      {0, 300.0f, 0.0f, 0.0f, BEAST_BOAR, 5, 9, false},
                      {0, 0.0f, 20.0f, 0.0f, BEAST_BEAR, 4, 30, false},
                      {0, 0.0f, 50.0f, 0.0f, BEAST_EXOTIC, 39, 5, true},
                      {1, 5.0f, 0.0f, 0.0f, BEAST_CAT, 2, 6, false},
                      {0, 300.0f, 0.0f, 0.0f, BEAST_BOAR, 5, 9, false}};  // the same spawn twice: kept once
    UpkeepIndex index = UpkeepIndex::Build(std::move(input));
    index.version = 7;
    return index;
}

// GP43: a tame target's spawn in a closed map, zone or area is left out before the spawns are counted
void TameSpawnLocks()
{
    std::cout << "Scenario: tame targets and the tier's closed places\n";
    std::vector<TameableSpawn> const spawns = {{571, 0.0f, 0.0f, 0.0f, BEAST_WOLF, 1, 11, false},
                                               {530, -300.0f, 2000.0f, 0.0f, BEAST_WOLF, 1, 11, false},
                                               {1, -9000.0f, 2000.0f, 0.0f, BEAST_BOAR, 5, 9, false},
                                               {1, -8000.0f, 1500.0f, 0.0f, BEAST_BOAR, 5, 9, false},
                                               {530, -1900.0f, 5400.0f, 0.0f, BEAST_BEAR, 4, 30, false}};
    std::uint32_t asked = 0;
    auto const zoneOf = [&asked](TameableSpawn const& spawn)
    {
        ++asked;
        return spawn.x > -1000.0f ? 3483u : 3519u;
    };
    ContentLocks::LockSet const none;
    bool allOpen = true;
    for (TameableSpawn const& spawn : spawns)
        allOpen = allOpen && TameSpawnOpen(spawn, none, zoneOf);
    Check(allOpen && asked == 0, "the empty set keeps every tame spawn and asks no zone");

    ContentLocks::LockSet locks;
    locks.tier = 6;
    locks.maps.insert(571);
    locks.CloseZone(530, 3483);
    locks.areas.push_back({1, -9800.0f, -8130.0f, 1000.0f, 2600.0f});
    std::vector<bool> open;
    for (TameableSpawn const& spawn : spawns)
        open.push_back(TameSpawnOpen(spawn, locks, zoneOf));
    Check(open == std::vector<bool>{false, false, false, true, true} && asked == 2,
          "the closed map's, zone's and area's spawns go; a zone is asked only on a map with a closed one");
}

void PetNeed()
{
    std::cout << "Scenario: the pet need of a hunter without a pet\n";
    UpkeepIndex const index = PetFixture();
    Check(index.stats.tameableSpawns == 5 && index.stats.tameableEntries == 5 &&
              index.TameableOn(0).second - index.TameableOn(0).first == 4,
          "the index keeps each tameable spawn once, by map");
    Check(index.TameTarget(0, BEAST_WOLF) && index.TameTarget(0, BEAST_EXOTIC) && index.TameTarget(1, BEAST_CAT) &&
              !index.TameTarget(1, BEAST_WOLF) && !index.TameTarget(0, BEAST_CAT) && !index.TameTarget(2, BEAST_WOLF),
          "the tame stop's lookup: an entry is a tame target on the map the index keeps it on, nowhere else");
    auto const petNeed = [](NeedList const& list) { return Find(list, NeedOrder::Pet); };
    auto const hunter = [&index](std::uint8_t level)
    {
        Snapshot bot = Bot(index, PET_CLASS_HUNTER, level, 20 * GOLD, level);
        bot.knowsTameBeast = true;
        return bot;
    };

    Snapshot const lone = hunter(12);
    NeedList const lonely = Show("hunter 12, Tame Beast, no pet", lone, index, Rates(12));
    Need const* need = petNeed(lonely);
    Check(need && need->kind == UpkeepKind::Pet && need->beast == BEAST_WOLF && need->beastFamily == 1 &&
              need->copper == 0 && need->due && PetErrandDue(*need),
          "the nearest wanted spawn: the wolf at 100 yd (the bear is above the level, the devilsaur exotic, the cat "
          "on another map), due at once, price 0, a trip");
    Check(need && need->beastAt.map == 0 && need->beastAt.x == 100.0f, "the need names the spawn's place");
    Check(lonely.reserve == ComputeNeeds(
                                [&lone]
                                {
                                    Snapshot s = lone;
                                    s.hasPet = true;
                                    return s;
                                }(),
                                index, Rates(12))
                                .reserve,
          "the pet need adds nothing to the reserve");

    Snapshot pet = hunter(12);
    pet.hasPet = true;
    Check(!petNeed(ComputeNeeds(pet, index, Rates(12))), "a hunter with a pet (summoned or not) has no pet need");
    Snapshot untaught = hunter(12);
    untaught.knowsTameBeast = false;
    Check(!petNeed(ComputeNeeds(untaught, index, Rates(12))), "a hunter without Tame Beast has no pet need");
    Check(!petNeed(ComputeNeeds(hunter(9), index, Rates(9))), "a level 9 hunter (Tame Beast learned) has no pet need");
    Snapshot mage = Bot(index, CLASS_MAGE, 12, 20 * GOLD, 12);
    mage.knowsTameBeast = true;
    Check(!petNeed(ComputeNeeds(mage, index, Rates(12))), "a mage has no pet need");

    NeedList const ten = ComputeNeeds(hunter(10), index, Rates(10));
    Check(petNeed(ten) && petNeed(ten)->beast == BEAST_BOAR,
          "at 10 the wolf (up to 11) is above the level: the boar at 300 yd");
    Snapshot alone = hunter(12);
    alone.position = {2, 0.0f, 0.0f, 0.0f};
    NeedList const nothing = ComputeNeeds(alone, index, Rates(12));
    Check(petNeed(nothing) && !petNeed(nothing)->due && !petNeed(nothing)->beast,
          "no tameable spawn on the map: the need stays, no trip");
    Snapshot low = hunter(12);
    low.position = {0, 0.0f, 25.0f, 0.0f};
    Check(petNeed(ComputeNeeds(low, index, Rates(12)))->beast == BEAST_WOLF,
          "beside the level 30 bear only a beast at or below the level is named");

    Snapshot master = hunter(12);
    master.tamesExotic = true;
    Check(petNeed(ComputeNeeds(master, index, Rates(12)))->beast == BEAST_EXOTIC,
          "with Beast Mastery's aura the exotic beast at 50 yd is the nearest");
    std::cout << "  " << Describe(*need) << "\n";
}

// The swap form (WU21c): a Beast Mastery hunter (the exotic aura) with a pet of no wanted family stores it at a stable
// master and tames a wanted (exotic) beast; a slot is bought only from the gold above the reserve
void PetSwap()
{
    std::cout << "Scenario: the stable swap of an unwanted pet\n";
    UpkeepIndex const index = PetFixture();
    auto const petNeed = [](NeedList const& list) { return Find(list, NeedOrder::Pet); };
    auto const master = [&index](std::uint64_t money)
    {
        Snapshot bot = Bot(index, PET_CLASS_HUNTER, 60, money, 60);
        bot.knowsTameBeast = true;
        bot.tamesExotic = true;
        bot.hasPet = true;
        bot.petFamily = 1;  // a wolf
        bot.stableSlotPrice = 500;
        return bot;
    };
    Check(
        !WantedFamily(1, true) && WantedFamily(39, true) && WantedFamily(1, false) && WantedFamily(0, true),
        "Beast Mastery wants an exotic family, not a wolf; another spec wants any; an unknown family counts as wanted");

    NeedList const rich =
        Show("Beast Mastery 60 with a wolf, 20 g, no slot bought", master(20 * GOLD), index, Rates(60));
    Need const* swap = petNeed(rich);
    Check(swap && swap->swap && swap->beast == BEAST_EXOTIC && swap->copper == 500 && swap->due && PetErrandDue(*swap),
          "a Beast Mastery hunter at 60 swaps its wolf: the exotic beast named, the first slot's 500 c, due");
    Check(rich.reserve == ComputeNeeds(
                              [&]
                              {
                                  Snapshot s = master(20 * GOLD);
                                  s.petFamily = 39;
                                  return s;
                              }(),
                              index, Rates(60))
                              .reserve,
          "the slot adds nothing to the reserve (it is paid from the gold above it)");

    Snapshot wanted = master(20 * GOLD);
    wanted.petFamily = 39;  // a devilsaur
    Check(!petNeed(ComputeNeeds(wanted, index, Rates(60))), "a hunter with a wanted pet does not swap");
    Snapshot other = master(20 * GOLD);
    other.tamesExotic = false;
    Check(!petNeed(ComputeNeeds(other, index, Rates(60))), "a hunter of another spec keeps its wolf");

    std::uint64_t const reserve = rich.reserve;
    NeedList const poor = Show("the same, 499 c above the reserve", master(reserve + 499), index, Rates(60));
    Check(petNeed(poor) && !petNeed(poor)->due && !PetErrandDue(*petNeed(poor)),
          "a slot priced above the free gold (499 c above the reserve) means no swap");
    NeedList const exact = ComputeNeeds(master(reserve + 500), index, Rates(60));
    Check(petNeed(exact) && petNeed(exact)->due, "500 c above the reserve pays the slot");
    Check(!PetSwapPayable(400, 0, 500) && PetSwapPayable(500, 0, 500) && !PetSwapPayable(900, 500, 500) &&
              PetSwapPayable(0, 500, 0),
          "the gold above the reserve pays the slot; an empty bought slot costs nothing");

    Snapshot free = master(0);
    free.stableFree = true;
    NeedList const freeList = ComputeNeeds(free, index, Rates(60));
    Check(petNeed(freeList) && petNeed(freeList)->copper == 0 && petNeed(freeList)->due,
          "an empty bought slot: the swap costs nothing and is due without gold");
    Snapshot full = master(20 * GOLD);
    full.stableSlotPrice = 0;  // every slot bought and full
    Check(!petNeed(ComputeNeeds(full, index, Rates(60))), "every slot full: the hunter keeps its pet");
    Snapshot away = master(20 * GOLD);
    away.position = {1, 0.0f, 0.0f, 0.0f};  // only a cat (not wanted) on map 1
    Check(!petNeed(ComputeNeeds(away, index, Rates(60))),
          "no wanted beast on the map: no swap (the hunter keeps its pet)");
    Snapshot lone = master(20 * GOLD);
    lone.hasPet = false;
    Check(petNeed(ComputeNeeds(lone, index, Rates(60))) && !petNeed(ComputeNeeds(lone, index, Rates(60)))->swap,
          "without a pet the tame need of WU21b, no swap");
    if (swap)
        std::cout << "  " << Describe(*swap) << "\n";
}

void TameRefusals()
{
    std::cout << "Scenario: the core refuses the tame (again, another beast, or the stop's end)\n";
    auto const script = []
    {
        TameAsk ask;
        ask.result = TameResult::Script;
        ask.beastLevel = 10;
        ask.botLevel = 10;
        return ask;
    };
    auto const gives = [](TameAsk const& ask, TameWhy why, TameRefused next, std::string_view word, char const* text)
    { Check(TameWhyOf(ask) == why && TameAfterRefusal(why) == next && TameWhyWord(why) == word, text); };

    TameAsk ask;
    gives(ask, TameWhy::Passing, TameRefused::Again, "refused:passing", "a move, a cooldown, reach or mana: again");
    ask.charm = ask.pet = true;
    gives(ask, TameWhy::Passing, TameRefused::Again, "refused:passing",
          "another result asks no question of the script");
    gives(script(), TameWhy::Passing, TameRefused::Again, "refused:passing", "a refusal no question explains: again");

    ask = script();
    ask.charm = true;
    gives(ask, TameWhy::Charm, TameRefused::Again, "refused:charm", "a taming quest's beast still held: again");
    ask = script();
    ask.pet = true;
    gives(ask, TameWhy::Pet, TameRefused::End, "refused:pet", "a pet that is still there ends the stop");
    ask.charm = true;
    gives(ask, TameWhy::Pet, TameRefused::End, "refused:pet", "the pet counts before the charm");
    ask = script();
    ask.storedPet = true;
    gives(ask, TameWhy::StoredPet, TameRefused::End, "refused:stored_pet", "a dismissed pet ends the stop");

    ask = script();
    ask.beastLevel = 11;
    gives(ask, TameWhy::Level, TameRefused::AnotherBeast, "refused:level", "a beast above the hunter: another");
    ask = script();
    ask.exotic = true;
    gives(ask, TameWhy::Exotic, TameRefused::AnotherBeast, "refused:exotic", "an exotic beast: another");
    ask.tamesExotic = true;
    Check(TameWhyOf(ask) == TameWhy::Passing, "Beast Mastery tames the exotic beast");
    ask = script();
    ask.tameable = false;
    gives(ask, TameWhy::Untameable, TameRefused::AnotherBeast, "refused:untameable", "no tameable beast: another");
    ask = script();
    ask.owned = true;
    gives(ask, TameWhy::Owned, TameRefused::AnotherBeast, "refused:owned", "a beast with an owner: another");

    ask = {};
    ask.result = TameResult::BadTarget;
    gives(ask, TameWhy::Target, TameRefused::AnotherBeast, "refused:target", "a bad target: another");
    ask.attackable = false;
    gives(ask, TameWhy::Unattackable, TameRefused::AnotherBeast, "refused:unattackable",
          "a beast the bot may not attack: another");
    ask.seen = false;
    gives(ask, TameWhy::Hidden, TameRefused::AnotherBeast, "refused:hidden", "a beast the bot does not see: another");
}

void TameSteps()
{
    std::cout << "Scenario: the tame at the beast (break off, cast again in the fight, rest, bounded tries)\n";
    Check(!TameBreaksOff(100.0f) && !TameBreaksOff(TAME_BREAK_OFF_HEALTH_PCT) && TameBreaksOff(34.0f),
          "the channel holds down to the break-off health and breaks off below it");
    Check(TameNextStep(0, 100.0f, 0) == TameNext::Cast, "a healthy hunter casts at once on arrival");
    Check(TameNextStep(1, 40.0f, 1000) == TameNext::Rest && TameNextStep(0, 40.0f, 0) == TameNext::Rest,
          "a hurt hunter rests before a try (after a broken channel or on arrival)");
    Check(TameNextStep(1, 40.0f, TAME_REST_MS) == TameNext::Cast,
          "the rest ends after TAME_REST_MS whatever the health (a bot never stalls)");
    Check(TameNextStep(1, TAME_START_HEALTH_PCT, 0) == TameNext::Cast, "back to the start health: another try");
    Check(TameNextStep(TAME_MAX_TRIES - 1, 100.0f, 0) == TameNext::Cast &&
              TameNextStep(TAME_MAX_TRIES, 100.0f, 0) == TameNext::GiveUp,
          "the stop casts TAME_MAX_TRIES times at most, then gives up");
    Check(TAME_START_HEALTH_PCT > TAME_BREAK_OFF_HEALTH_PCT, "a try starts above the break-off health");
    {
        // The reach bound over a chase (WU21e run 2): a re-pick every 10 s keeps the start, the stop ends in time
        std::uint32_t start = 0;
        std::uint32_t stuckAt = 0;
        for (std::uint32_t now = 5000; now <= 400000 && !stuckAt; now += 1000)
        {
            start = TameReachStartMs(start, now);  // the pick of this tick, a new beast every 10 s
            if (now - start > TAME_REACH_MS)
                stuckAt = now;
        }
        Check(stuckAt == 5000 + TAME_REACH_MS + 1000, "re-picks keep the reach bound's start: a chase ends after it");
        Check(TameReachStartMs(0, 90000) == 90000 && TameReachStartMs(5000, 90000) == 5000,
              "a reset (a channel's end, a fight at the stop, a respawn wait) starts the bound anew at the next pick");
    }
    Check(TameRecastsInFight(1, 90.0f, 0) && TameRecastsInFight(1, TAME_START_HEALTH_PCT, TAME_RECAST_MS),
          "a channel the beast broke (stun, knockback) is cast again at once in its fight");
    Check(!TameRecastsInFight(TAME_MAX_TRIES, 90.0f, 0), "no cast again in the fight past the tries");
    Check(!TameRecastsInFight(1, TAME_START_HEALTH_PCT - 1.0f, 0),
          "a hurt hunter fights the beast instead (the stop's rest and next try follow)");
    Check(!TameRecastsInFight(1, 90.0f, TAME_RECAST_MS + 1), "the wait for a cast again ends (a bot never stalls)");

    // The beasts' spells, as Spell.dbc gives their effects (effect, aura): APPLY_AURA 6, SCHOOL_DAMAGE 2,
    // WEAPON_DAMAGE 58; MOD_ROOT 26, MOD_DECREASE_SPEED 33
    Check(!BreaksTameChannel(58, 0) && BreaksTameChannel(6, AURA_MOD_STUN),
          "Swoop (weapon damage, a stun) breaks the channel: the buzzard is no tame target");
    Check(BreaksTameChannel(EFFECT_KNOCK_BACK, 0), "Wing Buffet's knockback breaks the channel: the moth is none");
    Check(BreaksTameChannel(6, AURA_MOD_FEAR) && BreaksTameChannel(6, AURA_MOD_CONFUSE) &&
              BreaksTameChannel(6, AURA_MOD_SILENCE) && BreaksTameChannel(EFFECT_INTERRUPT_CAST, 0) &&
              BreaksTameChannel(EFFECT_KNOCK_BACK_DEST, 0),
          "a fear, a confuse, a silence or an interrupt breaks it too");
    Check(!BreaksTameChannel(2, 0) && !BreaksTameChannel(6, 26) && !BreaksTameChannel(6, 33),
          "a bite, a root or a slow only hurts: such a beast stays a tame target");
    Check(!TameTargetSpawns(1) && TameTargetSpawns(2) && TameTargetSpawns(40),
          "a single named spawn is no tame target (one tame or kill takes it); a beast with several spawns is");
}

void TameSiteRules()
{
    std::cout << "Scenario: the tame's site (WU.23: threats, the pick, clear or give up, the respawn wait, patrols)\n";
    Check(TameSpawnStands(0) && TameSpawnStands(1) && !TameSpawnStands(MOVEMENT_WAYPOINT),
          "a standing or wandering spawn is a tame target, a patrolling one (a waypoint path) is not");

    // Of a pack the edge member has no threat, the others one or more
    TamePick const edge{0, false, 38.0f};
    TamePick const inner{2, false, 78.0f};
    Check(TameBetter(edge, inner) && !TameBetter(inner, edge),
          "the pick takes the edge member (a site where none joins)");
    Check(TameBetter({0, true, 80.0f}, {1, false, 20.0f}),
          "a beast of another entry with a clean site beats the planned entry's beast whose pack would join");
    Check(TameBetter({0, false, 80.0f}, {0, true, 20.0f}) && TameBetter({1, false, 20.0f}, {1, false, 30.0f}),
          "at equal threats the planned entry first, then the nearest");
    Check(TameBetter({9, true, 80.0f}, {TAME_SITE_UNSEEN, false, 20.0f}) &&
              TameBetter({TAME_SITE_UNSEEN, false, 80.0f}, {TAME_SITE_UNSEEN, false, 90.0f}),
          "a site the picture does not show comes after every known one, and is still taken alone");

    // Two hunters at one pack: the first tames the edge member (in its fight, so no threat and no pick); the second
    // takes the nearest of the rest and fights its pack-mates first
    Check(TameSiteNext(inner.threats, 0) == TameSite::Clear,
          "the second hunter at the pack clears the members that would join, then casts");
    Check(TameSiteNext(0, 0) == TameSite::Cast && TameSiteNext(0, TAME_MAX_CLEARS) == TameSite::Cast,
          "a clean site casts at once, also after clears");
    Check(
        TameSiteNext(2, TAME_MAX_CLEARS - 1) == TameSite::Clear && TameSiteNext(1, TAME_MAX_CLEARS) == TameSite::GiveUp,
        "a site still busy after TAME_MAX_CLEARS fights gives the stop up (a bot never stalls)");

    // The respawn wait, from the spawn's respawn time: wanted beasts get the long budget, any pet the short one
    Check(TameWaitMs(60 * 1000, 0, false) == 60 * 1000 + TAME_RESPAWN_GRACE_MS &&
              TameWaitMs(300 * 1000, 0, false) == 300 * 1000 + TAME_RESPAWN_GRACE_MS,
          "any pet: a respawn within the short budget (the common 5 min) is waited for, the grace on top");
    Check(
        TameWaitMs(400 * 1000, 0, false) == 0 && TameWaitMs(400 * 1000, 0, true) == 400 * 1000 + TAME_RESPAWN_GRACE_MS,
        "a respawn beyond 5 min: any pet takes another target, the wanted beast is waited for");
    Check(TameWaitMs(600 * 1000, 400 * 1000, true) == 0 && TameWaitMs(100 * 1000, 400 * 1000, true) > 0,
          "the budget counts from the first wait: a second wait only while it fits");
    Check(TameWaitMs(TAME_WAIT_WANTED_MS + 1, 0, true) == 0 && TameWaitMs(0, TAME_WAIT_WANTED_MS + 1, true) == 0,
          "every wait ends: a respawn beyond the budget, or the budget spent, means no wait");
    Check(TameWaitMs(0, 0, false) == TAME_RESPAWN_GRACE_MS, "a respawn due now waits the grid's update only");

    // When the next beast is free (WU21f, lab7 at 2000 bots: the Mulgore plainstriders killed by others, their
    // creatures removed, only the map's respawn records left): the soonest of what the wait reads
    std::int64_t const now = 1'000'000;
    Check(TameFreeInS(TAME_FREE_NONE, false, now + 90, now) == 90 &&
              TameWaitMs(TameFreeInS(TAME_FREE_NONE, false, now + 90, now) * 1000, 0, false) > 0,
          "beasts all killed by others: the removed spawn's respawn record arms the wait");
    Check(TameFreeInS(TameFreeInS(TAME_FREE_NONE, false, now + 200, now), false, now + 40, now) == 40,
          "several dead spawns: the soonest respawn");
    Check(TameFreeInS(TameFreeInS(TAME_FREE_NONE, false, now + 200, now), true, 0, now) == 0,
          "a beast in another's fight is free at once: the wait reads again after the grace");
    Check(TameFreeInS(TAME_FREE_NONE, false, now - 3, now) == 0, "a respawn overdue (the 5 s respawn pass) is due now");
    Check(TameFreeInS(TAME_FREE_NONE, false, now + 400, now) == 400 &&
              TameWaitMs(TameFreeInS(TAME_FREE_NONE, false, now + 400, now) * 1000, 0, false) == 0,
          "a respawn beyond the any-pet budget arms no wait: the stop is given up, the need's next trip tries again");
}

// The stock rule invariant (WU28): what the shopping list buys, the sell rule keeps, up to the stock target; above
// it the surplus is sellable. A sell rule answers how many of a bag item the bot keeps (the rest it sells)
using KeptRule = std::function<std::uint32_t(Snapshot const&, NeedRates const&, StockItem const&)>;

constexpr std::array<std::uint32_t, 7> STOCK_VENDORS = {VENDOR_INN,    VENDOR_ARMS,   VENDOR_GENERAL, VENDOR_REAGENT,
                                                        VENDOR_POISON, VENDOR_STABLE, VENDOR_RUNE};
constexpr std::array<std::uint32_t, 11> STOCK_ITEMS = {ITEM_BREAD,     ITEM_GOOD_BREAD,  ITEM_WATER,   ITEM_MEAT,
                                                       ITEM_ARROW,     ITEM_RAZOR_ARROW, ITEM_BULLET,  ITEM_TERRORSHAFT,
                                                       ITEM_INSTANT_1, ITEM_INSTANT_2,   ITEM_DEADLY_1};

constexpr std::uint32_t STOCK_SNAPSHOTS = 4000;

// A bag item as the snapshot fill counts it, from the fixture's offers of each kind
StockItem StockOf(UpkeepIndex const& index, std::uint8_t cls, std::uint32_t item, std::uint32_t count)
{
    StockItem entry;
    entry.item = item;
    entry.count = count;
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
    {
        UpkeepStock const kind = static_cast<UpkeepStock>(slot);
        for (VendorOffer const& offer : index.Offers(kind))
            if (offer.item == item && (kind != UpkeepStock::Reagent || (offer.classMask & UpkeepIndex::ClassBit(cls))))
            {
                entry.kinds |= StockBit(kind);
                entry.diet |= offer.diet;
                entry.subClass = offer.subClass;
                entry.damage = offer.damage;
                entry.lot = std::max<std::uint32_t>(offer.buyCount, 1);
            }
    }
    return entry;
}

std::uint32_t LotOf(UpkeepIndex const& index, std::uint32_t item)
{
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
        for (VendorOffer const& offer : index.Offers(static_cast<UpkeepStock>(slot)))
            if (offer.item == item)
                return std::max<std::uint32_t>(offer.buyCount, 1);
    return 1;
}

std::string Describe(Snapshot const& bot, NeedRates const& rates)
{
    std::string text = "class " + std::to_string(bot.cls) + " level " + std::to_string(bot.level) + " thrift " +
                       std::to_string(TraitUnit(bot, TraitRules::Trait::Thrift)) + " ammo " +
                       std::to_string(bot.ammoSubClass) + "/" + std::to_string(bot.ammoDamage) + " diet " +
                       std::to_string(bot.petDiet) + ", use";
    for (float const use : rates.usePerHour)
        text += " " + std::to_string(use);
    text += ", stock";
    for (StockItem const& entry : bot.stock)
        text += " " + std::to_string(entry.item) + "x" + std::to_string(entry.count);
    return text;
}

// One snapshot: every bought lot is kept whole after the buy; a kind's single-kind items keep no more than its target
// and one lot (the surplus is sellable). Returns the broken half, empty when both hold. Over the stock rule's kinds:
// demand keeps food, water and poison (WU37b), item-demand's StockWantInvariant holds the invariant for them
std::string Breaks(UpkeepIndex const& index, Snapshot const& bot, NeedRates const& rates, KeptRule const& rule)
{
    NeedList const list = ComputeNeeds(bot, index, rates);
    for (std::uint32_t const vendor : STOCK_VENDORS)
        for (ShopLine const& line : PlanShopping(list, index, bot, vendor))
        {
            if (line.outcome != ShopOutcome::Buy || (StockBit(line.kind) & DEMAND_KINDS))
                continue;
            Snapshot after = bot;
            auto it = std::find_if(after.stock.begin(), after.stock.end(),
                                   [&line](StockItem const& entry) { return entry.item == line.item; });
            if (it == after.stock.end())
                it = after.stock.insert(after.stock.end(), StockOf(index, bot.cls, line.item, 0));
            it->count += line.lots * line.lotSize;
            std::uint32_t const kept = rule(after, rates, *it);
            if (kept < it->count)
                return "vendor " + std::to_string(vendor) + " buys " + std::to_string(line.lots * line.lotSize) +
                       " of " + std::to_string(line.item) + " (" + ShopWord(line.kind) + ", target " +
                       std::to_string(line.target) + "), the sell rule keeps " + std::to_string(kept) + " of " +
                       std::to_string(it->count);
        }
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
    {
        UpkeepStock const kind = static_cast<UpkeepStock>(slot);
        std::uint32_t const target = kind == UpkeepStock::Mount ? 0 : StockTarget(bot, rates, kind);
        if (!target || (StockBit(kind) & DEMAND_KINDS))
            continue;
        std::uint32_t kept = 0;
        std::uint32_t lot = 1;
        for (StockItem const& entry : bot.stock)
            if (entry.kinds == StockBit(kind))
            {
                kept += rule(bot, rates, entry);
                lot = std::max(lot, LotOf(index, entry.item));
            }
        if (kept > target + lot - 1)
            return std::string(ShopWord(kind)) + ": keeps " + std::to_string(kept) + " above the target " +
                   std::to_string(target) + " and a lot of " + std::to_string(lot);
    }
    // A bought reagent the same, by its own target
    for (ClassReagents::Purchase const& purchase : bot.boughtReagents)
        for (StockItem const& entry : bot.stock)
        {
            if (entry.item != purchase.item)
                continue;
            std::uint32_t const target =
                StockUnits(static_cast<float>(purchase.units), TraitUnit(bot, TraitRules::Trait::Thrift),
                           StockCap(UpkeepStock::Reagent));
            std::uint32_t const most = target + LotOf(index, entry.item) - 1;
            std::uint32_t const kept = rule(bot, rates, entry);
            if (kept > most || kept < std::min(entry.count, target))
                return "reagent " + std::to_string(entry.item) + ": keeps " + std::to_string(kept) + " of " +
                       std::to_string(entry.count) + ", the target " + std::to_string(target);
        }
    return {};
}

// A random persistent bot: class, level, gold, thrift, measured use 0.5..40 per hour or the default, a ranged weapon
// or none, equipped ammo or none, a pet diet or none, a few stock items in random counts and its class's reagents
Snapshot RandomBot(UpkeepIndex const& index, std::mt19937_64& rng, NeedRates& rates)
{
    constexpr std::array<std::uint8_t, 7> CLASSES = {CLASS_WARRIOR, CLASS_ROGUE,   CLASS_HUNTER, CLASS_MAGE,
                                                     CLASS_PRIEST,  CLASS_PALADIN, CLASS_DRUID};
    auto const pick = [&rng](std::uint32_t count)
    { return std::uniform_int_distribution<std::uint32_t>(0, count - 1)(rng); };
    std::uint8_t const cls = CLASSES[pick(CLASSES.size())];
    std::uint8_t const level = static_cast<std::uint8_t>(1 + pick(LEVEL_CAP));
    Snapshot bot = Bot(index, cls, level, pick(100) * GOLD + pick(GOLD), level);
    bot.stock.clear();
    bot.traits = Traits(static_cast<int>(pick(201)) - 100, 0, false);
    bool const shoots = cls == CLASS_HUNTER || cls == CLASS_WARRIOR || cls == CLASS_ROGUE;
    bot.ammoSubClass = shoots && pick(3) ? (pick(2) ? ARROWS : static_cast<std::uint8_t>(UpkeepItem::SUBCLASS_BULLET))
                                         : std::uint8_t(0);
    bot.ammoDamage = 0;
    bot.petDiet = cls == CLASS_HUNTER && pick(2) ? MEAT_DIET : 0;
    for (std::uint32_t n = pick(6); n; --n)
    {
        StockItem entry = StockOf(index, cls, STOCK_ITEMS[pick(STOCK_ITEMS.size())], 0);
        entry.count = (pick(4) ? 1 + pick(60) : 1 + pick(400)) * (entry.kinds & StockBit(UpkeepStock::Ammo) ? 20 : 1);
        auto const it = std::find_if(bot.stock.begin(), bot.stock.end(),
                                     [&entry](StockItem const& other) { return other.item == entry.item; });
        if (it != bot.stock.end())
            it->count += entry.count;
        else
            bot.stock.push_back(entry);
    }
    if (cls == CLASS_MAGE)
        ShopsReagents(bot, {{ITEM_POWDER, 1 + pick(5), false}, {ITEM_RUNE, 1, true}});
    else if (cls == CLASS_DRUID)
        ShopsReagents(bot, {{ITEM_THORNROOT, 1, false}, {ITEM_IRONWOOD, 1, false}});
    else if (cls == CLASS_PALADIN)
        ShopsReagents(bot, {{ITEM_SYMBOL, 1, false}});
    // One it keeps and does not buy
    if (!bot.boughtReagents.empty() && !pick(4))
        bot.boughtReagents.pop_back();
    std::vector<std::uint32_t> reagents = bot.knownReagents;
    if (cls == CLASS_DRUID)
        reagents.push_back(ITEM_MAPLE);
    for (std::uint32_t const item : reagents)
        if (pick(3))
            bot.stock.push_back(StockOf(index, cls, item, 1 + pick(pick(2) ? 4 : 60)));
    if (bot.ammoSubClass && pick(2))
        for (StockItem const& entry : bot.stock)
            if (entry.subClass == bot.ammoSubClass && (entry.kinds & StockBit(UpkeepStock::Ammo)))
                bot.ammoDamage = entry.damage;
    // The slot measure samples only the kinds the class uses (UseMeasured)
    rates = Rates(level);
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
    {
        float const use = pick(3) ? std::uniform_real_distribution<float>(0.5f, 40.0f)(rng) : 0.0f;
        rates.usePerHour[slot] = UseMeasured(cls, level, static_cast<UpkeepStock>(slot)) ? use : 0.0f;
    }
    return bot;
}

void StockRuleInvariant(UpkeepIndex const& index, std::uint64_t seed, KeptRule const& rule, char const* name,
                        bool holds)
{
    std::cout << "Scenario: the stock rule invariant against " << name << ", seed " << seed << "\n";
    std::mt19937_64 rng(seed);
    std::string broken;
    std::uint32_t tried = 0;
    for (; tried < STOCK_SNAPSHOTS && broken.empty(); ++tried)
    {
        NeedRates rates;
        Snapshot const bot = RandomBot(index, rng, rates);
        broken = Breaks(index, bot, rates, rule);
        if (!broken.empty())
            std::cout << "   counterexample at snapshot " << tried << ": " << broken << "\n     "
                      << Describe(bot, rates) << "\n";
    }
    Check(broken.empty() == holds, std::string(name) + (holds ? ": no counterexample in " : ": a counterexample in ") +
                                       std::to_string(tried) + " snapshots");
}

// Economy EC64b over the same random bots: a reagent's need reads no other reagent, only bought ones are bought, and
// the spare one changes neither the reserve nor the shortfall nor what is due
void ReagentInvariants(UpkeepIndex const& index, std::uint64_t seed)
{
    std::cout << "Scenario: the reagent needs' invariants, seed " << seed << "\n";
    std::mt19937_64 rng(seed);
    std::uint32_t crossed = 0;
    std::uint32_t unlisted = 0;
    std::uint32_t moved = 0;
    std::uint32_t overAbove = 0;
    std::uint32_t reagentNeeds = 0;
    std::uint32_t spares = 0;
    std::uint32_t reagentLines = 0;
    for (std::uint32_t tried = 0; tried < STOCK_SNAPSHOTS; ++tried)
    {
        NeedRates rates;
        Snapshot const bot = RandomBot(index, rng, rates);
        NeedList const list = ComputeNeeds(bot, index, rates);
        for (ClassReagents::Purchase const& purchase : bot.boughtReagents)
        {
            Snapshot alone = bot;
            std::erase_if(alone.stock, [&purchase](StockItem const& entry)
                          { return entry.item != purchase.item && (entry.kinds & StockBit(UpkeepStock::Reagent)); });
            NeedList const aloneList = ComputeNeeds(alone, index, rates);
            Need const* const with = ReagentNeed(list, purchase.item);
            Need const* const without = ReagentNeed(aloneList, purchase.item);
            reagentNeeds += with != nullptr;
            crossed += (with ? with->units : 0) != (without ? without->units : 0);
            if (purchase.spare && with)
            {
                ++spares;
                overAbove += with->funded > (list.money > list.reserve ? list.money - list.reserve : 0);
            }
        }
        for (std::uint32_t const vendor : STOCK_VENDORS)
            for (ShopLine const& line : PlanShopping(list, index, bot, vendor))
                if (line.kind == UpkeepStock::Reagent)
                {
                    ++reagentLines;
                    unlisted += std::none_of(bot.boughtReagents.begin(), bot.boughtReagents.end(),
                                             [&line](ClassReagents::Purchase const& purchase)
                                             { return purchase.item == line.item; });
                }

        Snapshot plain = bot;
        std::erase_if(plain.boughtReagents, [](ClassReagents::Purchase const& purchase) { return purchase.spare; });
        NeedList const plainList = ComputeNeeds(plain, index, rates);
        auto const due = [](NeedList const& of)
        {
            std::vector<std::pair<std::uint32_t, std::uint64_t>> needs;
            for (Need const& need : of.needs)
                if (need.due)
                    needs.emplace_back(need.item, need.copper);
            return needs;
        };
        moved +=
            list.reserve != plainList.reserve || list.shortfall != plainList.shortfall || due(list) != due(plainList);
    }
    std::cout << "   " << reagentNeeds << " reagent needs, " << spares << " of them spare, " << reagentLines
              << " lines\n";
    Check(reagentNeeds && !crossed, "no held reagent changes another's need: " + std::to_string(crossed));
    Check(reagentLines && !unlisted, "no reagent off the bought list is shopped: " + std::to_string(unlisted));
    Check(spares && !moved, "the spare reagent moves no reserve, shortfall or due need: " + std::to_string(moved));
    Check(spares && !overAbove, "it takes only the gold above the reserve: " + std::to_string(overAbove));
}

// One keeper per kind (WU37b, WU.27): the stock rule decides no food, water or poison (demand's verdict does); meat
// that is food and pet food keeps its pet food verdict for a hunter whose pet eats it, none for a bot without a pet
void DemandKinds(UpkeepIndex const& index)
{
    std::cout << "Scenario: the stock rule leaves food, water and poison to demand (WU37b)\n";
    NeedRates const rates = Rates(30);
    Snapshot priest = Bot(index, CLASS_PRIEST, 30, 50 * GOLD, 30);
    priest.stock = {StockOf(index, CLASS_PRIEST, ITEM_GOOD_BREAD, 40), StockOf(index, CLASS_PRIEST, ITEM_WATER, 1)};
    Snapshot rogue = Bot(index, CLASS_ROGUE, 30, 50 * GOLD, 30);
    rogue.stock = {StockOf(index, CLASS_ROGUE, ITEM_INSTANT_2, 1)};
    Check(KeepOf(&index, priest, rates, priest.stock[0]).verdict == StockVerdict::None &&
              KeepOf(&index, priest, rates, priest.stock[1]).verdict == StockVerdict::None &&
              KeepOf(&index, rogue, rates, rogue.stock[0]).verdict == StockVerdict::None,
          "food, water and poison: no stock verdict, above or below the target");
    Snapshot hunter = Bot(index, CLASS_HUNTER, 30, 50 * GOLD, 30);
    hunter.petDiet = MEAT_DIET;
    StockItem meat = StockOf(index, CLASS_HUNTER, ITEM_MEAT, 1);
    meat.kinds |= StockBit(UpkeepStock::Food);  // the fixture's meat is pet food only; Tough Jerky is both
    hunter.stock = {meat};
    Snapshot warrior = Bot(index, CLASS_WARRIOR, 30, 50 * GOLD, 30);
    warrior.stock = {meat};
    Check((meat.kinds & StockBit(UpkeepStock::PetFood)) &&
              KeepOf(&index, hunter, rates, hunter.stock[0]).verdict == StockVerdict::Buy &&
              KeepOf(&index, warrior, rates, warrior.stock[0]).verdict == StockVerdict::None,
          "meat (food and pet food): the pet food verdict for the hunter's pet, none without a pet");
}

// Demand's buys (item use WI9b): potions at an apothecary beside the inn's bread, the weaker potion alone at an
// alchemist, a mana potion no want names at a third vendor; the riding trainer Bot() needs
constexpr std::uint32_t VENDOR_APOTHECARY = 5010;
constexpr std::uint32_t VENDOR_ALCHEMIST = 5008;
constexpr std::uint32_t VENDOR_MANA = 5009;
constexpr std::uint32_t ITEM_SUPERIOR_HEALING = 3928;
constexpr std::uint32_t ITEM_SUPER_HEALING = 22829;
constexpr std::uint32_t ITEM_SUPERIOR_MANA = 6149;
constexpr std::uint32_t ITEM_UNSOLD_POTION = 13446;
UpkeepIndex UseFixture()
{
    using namespace UpkeepItem;
    UpkeepGather input;
    input.trainers.push_back({TRAINER_RIDING, TrainerKind::Mount, 0, {RidingSpell(SPELL_APPRENTICE, 4 * GOLD, 20, 0)}});
    input.trainerEntries = {{TRAINER_RIDING, TRAINER_RIDING}};
    UpkeepItemFacts bread = Item(ITEM_BREAD, CLASS_CONSUMABLE, SUBCLASS_FOOD, 25, 1, 1);
    bread.spellCategory = CATEGORY_FOOD;
    input.items = {bread, Item(ITEM_SUPERIOR_HEALING, CLASS_CONSUMABLE, SUBCLASS_POTION, 1000, 1, 35),
                   Item(ITEM_SUPER_HEALING, CLASS_CONSUMABLE, SUBCLASS_POTION, 4000, 1, 55),
                   Item(ITEM_SUPERIOR_MANA, CLASS_CONSUMABLE, SUBCLASS_POTION, 1200, 1, 31)};
    input.vendorItems = {{VENDOR_INN, ITEM_BREAD, 0, 0, 0, true},
                         {VENDOR_APOTHECARY, ITEM_SUPERIOR_HEALING, 0, 0, 0, true},
                         {VENDOR_APOTHECARY, ITEM_SUPER_HEALING, 0, 0, 0, true},
                         {VENDOR_ALCHEMIST, ITEM_SUPERIOR_HEALING, 0, 0, 0, true},
                         {VENDOR_MANA, ITEM_SUPERIOR_MANA, 0, 0, 0, true}};
    UpkeepIndex index = UpkeepIndex::Build(std::move(input));
    index.version = 7;
    return index;
}

std::size_t UseNeedCount(NeedList const& list)
{
    std::size_t count = 0;
    for (Need const& need : list.needs)
        count += need.order == NeedOrder::Use;
    return count;
}

// Upkeep WU37a (WU.27): demand's food, water and poison wants replace the best offer by level; the order, due, reserve
// and funding stay the stock need's; a rogue's hands are one poison need whose items carry their hand's units
void DemandStockNeeds()
{
    std::cout << "Scenario: demand names the food and poison bought (WU37a), the need keeps due, reserve, funding\n";
    UpkeepIndex const index = Fixture();
    Snapshot bot = Bot(index, CLASS_ROGUE, 40, 100 * GOLD, 40);
    SetStock(bot, UpkeepStock::Food, 0);
    NeedRates const plain = Rates(40);
    NeedRates wants = plain;
    StockWant& poison = wants.stockWants[static_cast<std::size_t>(UpkeepStock::Poison)];
    poison = {true, 20, 0, 20, {ITEM_INSTANT_2, ITEM_DEADLY_1}, {10, 10}, 18};
    StockWant& food = wants.stockWants[static_cast<std::size_t>(UpkeepStock::Food)];
    food = {true, 20, 0, 20, {ITEM_GOOD_BREAD, ITEM_BREAD}, {20, 20}, 15};
    StockWant& water = wants.stockWants[static_cast<std::size_t>(UpkeepStock::Water)];
    water = {true, 20, 0, 20, {ITEM_ARROW}, {20}, 16};  // no water offer of the item: no need
    NeedList const old = ComputeNeeds(bot, index, plain);
    NeedList const with = Show("rogue 40, no food or poison, demand names its items", bot, index, wants);
    std::size_t poisons = 0;
    Need const* poisonNeed = nullptr;
    Need const* foodNeed = nullptr;
    bool water20 = false;
    for (Need const& need : with.needs)
    {
        poisons += need.stock == UpkeepStock::Poison ? 1 : 0;
        poisonNeed = need.stock == UpkeepStock::Poison ? &need : poisonNeed;
        foodNeed = need.stock == UpkeepStock::Food ? &need : foodNeed;
        water20 = water20 || need.stock == UpkeepStock::Water;
    }
    Check(poisons == 1 && poisonNeed && poisonNeed->units == 20 && poisonNeed->due &&
              poisonNeed->order == NeedOrder::ReagentPoison && poisonNeed->useItems.size() == 2 &&
              poisonNeed->item == ITEM_INSTANT_2 && poisonNeed->target == 20 && poisonNeed->keptGrade == 0,
          "one poison need for both hands with both hands' items, due, in the reagent and poison order");
    Check(foodNeed && foodNeed->due && foodNeed->order == NeedOrder::FoodWater && !water20 &&
              foodNeed->item == NamedOfferOf(index, bot, UpkeepStock::Food, food.items)->item,
          "food: the first of demand's items an offer fits, due; a want no water offer fits adds no need");
    Check(with.reserveStock > 0 && with.shortfall == 0 && foodNeed && foodNeed->funded == foodNeed->copper,
          "the stock needs are in the reserve and funded in the fixed order (a bot must eat)");
    std::vector<ShopLine> const at = PlanShopping(with, index, bot, VENDOR_POISON);
    ShopLine const* line = Line(at, UpkeepStock::Poison);
    Check(line && line->outcome == ShopOutcome::Buy && line->item == ITEM_INSTANT_2 && line->units == 10 &&
              CopperWithinFunded(at),
          "at the poison vendor: the main hand's item, its hand's 10 units, within the share");
    // EC44: the food a cook's path cooks counts as held in demand's branch too
    NeedRates cooking = wants;
    cooking.pathFood = 20;
    NeedList const cooked = ComputeNeeds(bot, index, cooking);
    Check(!Find(cooked, NeedOrder::FoodWater, UpkeepStock::Food),
          "demand's food want of 20 and a path that cooks 20: no food need");
    cooking.pathFood = 8;
    NeedList const partly = ComputeNeeds(bot, index, cooking);
    Need const* rest = Find(partly, NeedOrder::FoodWater, UpkeepStock::Food);
    Check(rest && rest->units == 12, "a path that cooks 8 of demand's 20: the other 12 are the need");
    std::vector<ShopLine> const shop = rest ? PlanShopping(partly, index, bot, rest->vendor) : std::vector<ShopLine>{};
    ShopLine const* bread = Line(shop, UpkeepStock::Food);
    Check(bread && bread->units == 12, "at its vendor the food line buys those 12, not demand's 20");
    cooking.pathFood = 0;
    Check(Find(ComputeNeeds(bot, index, cooking), NeedOrder::FoodWater, UpkeepStock::Food),
          "control: with no path food demand's want is still a need");
    NeedRates unanswered = plain;
    unanswered.stockWants[static_cast<std::size_t>(UpkeepStock::Food)].items = {ITEM_GOOD_BREAD};
    NeedList const same = ComputeNeeds(bot, index, unanswered);
    bool equal = same.needs.size() == old.needs.size() && same.reserve == old.reserve;
    for (std::size_t i = 0; equal && i < old.needs.size(); ++i)
        equal = same.needs[i].item == old.needs[i].item && same.needs[i].units == old.needs[i].units;
    Check(equal, "a kind demand does not answer keeps the best offer by level (AddStockNeed)");
    StockLevels levels = LevelsOf(&index, bot);
    DemandLevels(levels, wants);
    Check(levels.basis[static_cast<std::size_t>(UpkeepStock::Food)] == DEMAND_STOCK_BASIS &&
              levels.count[static_cast<std::size_t>(UpkeepStock::Poison)] == 0 &&
              levels.basis[static_cast<std::size_t>(UpkeepStock::Ammo)] == LevelsOf(&index, bot).basis[2],
          "the use measure counts demand's held for the answered kinds, on demand's basis; the others unchanged");
}

void UseNeeds()
{
    std::cout << "Scenario: demand's buys (item use WI9b): last, never due, only from the gold above the reserve\n";
    UpkeepIndex const index = UseFixture();
    Snapshot bot = Bot(index, CLASS_WARRIOR, 60, 100 * GOLD, 60);
    SetStock(bot, UpkeepStock::Food, 0);
    NeedRates const plain = Rates(60);
    NeedRates wants = plain;
    wants.useWants.push_back({{ITEM_SUPER_HEALING, ITEM_SUPERIOR_HEALING}, 6, 6, 0});
    wants.useWants.push_back({{ITEM_UNSOLD_POTION}, 6, 6, 1});  // no vendor sells it: no need
    NeedList const without = ComputeNeeds(bot, index, plain);
    NeedList const with = Show("warrior 60, no food, wants 6 healing potions and an unsold one", bot, index, wants);
    Need const* use = Find(with, NeedOrder::Use);
    bool sameOthers = without.needs.size() + 1 == with.needs.size();
    for (std::size_t i = 0; sameOthers && i < without.needs.size(); ++i)
        sameOthers = with.needs[i].order == without.needs[i].order && with.needs[i].due == without.needs[i].due &&
                     with.needs[i].funded == without.needs[i].funded && with.needs[i].copper == without.needs[i].copper;
    Check(use && UseNeedCount(with) == 1 && &with.needs.back() == use && !use->due && use->item == ITEM_SUPER_HEALING &&
              use->units == 6 && use->vendor == VENDOR_APOTHECARY && use->stock == UpkeepStock::Use &&
              use->kind == UpkeepKind::Consumable,
          "a want with an offer is one Use need, last in the order, never due; a want no vendor sells adds none");
    Check(with.reserve == without.reserve && with.shortfall == without.shortfall && sameOthers &&
              !(PayableKinds(with, true) & StockBit(UpkeepStock::Use)),
          "the wants change no reserve, shortfall, earlier need or due kind");
    std::uint64_t const above = with.money > with.reserve ? with.money - with.reserve : 0;
    Check(use && use->funded == std::min<std::uint64_t>(use->copper, above),
          "the use need is funded from the gold above the reserve");

    // NR4 (item 17): the use need is no part of the reserve, so it never names the shortfall
    Snapshot broke = bot;
    broke.money = 0;
    NeedRates large = plain;
    large.useWants.push_back({{ITEM_SUPER_HEALING}, 1000, 1000, 0});
    NeedList const wanting = ComputeNeeds(broke, index, large);
    Need const* wanted = Find(wanting, NeedOrder::Use);
    std::uint64_t dearest = 0;
    for (Planner::NeedBridge::ReservePart const& part : Planner::NeedBridge::PartsOf(wanting))
        dearest = std::max<std::uint64_t>(dearest, Scaled(wanting, part.copper));
    Planner::NeedBridge::NeedInputs const named = Planner::NeedBridge::InputsOf(wanting);
    std::cout << "   broke, wants 1000 potions: " << named.shortText << "\n";
    Check(wanted && wanted->copper > dearest && named.shortfallCopper > 0 &&
              named.shortText.find("for use") == std::string::npos &&
              named.shortText.find("the reserve") == std::string::npos,
          "a broke bot with a large use want names its shortfall by a reserve part, not use");

    std::cout << "   at the apothecary, the alchemist (the weaker potion only), the mana vendor and the inn:\n";
    std::vector<ShopLine> const apothecary = PlanShopping(with, index, bot, VENDOR_APOTHECARY);
    std::vector<ShopLine> const alchemist = PlanShopping(with, index, bot, VENDOR_ALCHEMIST);
    std::vector<ShopLine> const mana = PlanShopping(with, index, bot, VENDOR_MANA);
    std::vector<ShopLine> const inn = PlanShopping(with, index, bot, VENDOR_INN);
    bool const within = CopperWithinFunded(apothecary) && CopperWithinFunded(alchemist) && CopperWithinFunded(mana) &&
                        CopperWithinFunded(inn);
    ShopLine const* strong = Line(apothecary, UpkeepStock::Use);
    ShopLine const* weak = Line(alchemist, UpkeepStock::Use);
    Check(strong && strong->outcome == ShopOutcome::Buy && strong->item == ITEM_SUPER_HEALING && strong->lots == 6 &&
              weak && weak->outcome == ShopOutcome::Buy && weak->item == ITEM_SUPERIOR_HEALING && weak->lots == 6 &&
              Line(mana, UpkeepStock::Use) && Line(mana, UpkeepStock::Use)->outcome == ShopOutcome::NotSold &&
              Line(inn, UpkeepStock::Use) && Line(inn, UpkeepStock::Use)->outcome == ShopOutcome::NotSold && within,
          "shopping buys the first of the want's items the vendor sells, never another use item, within the share");
    std::unordered_map<std::uint32_t, StockMask> const cover =
        VendorCover(index, bot, with, StockBit(UpkeepStock::Use));
    auto const covers = [&](std::uint32_t vendor)
    {
        auto const found = cover.find(vendor);
        return found != cover.end() && (found->second & StockBit(UpkeepStock::Use));
    };
    Check(covers(VENDOR_APOTHECARY) && covers(VENDOR_ALCHEMIST) && !covers(VENDOR_MANA) && !covers(VENDOR_INN),
          "the vendors that sell one of the want's items cover the use kind");

    Snapshot tight = bot;
    tight.money = static_cast<std::uint32_t>(with.reserve + 2000);  // half a Super Healing lot above the reserve
    NeedList const half = Show("the same warrior, half a potion's price above the reserve", tight, index, wants);
    Need const* halfUse = Find(half, NeedOrder::Use);
    ShopLine const* budget = Line(PlanShopping(half, index, tight, VENDOR_APOTHECARY), UpkeepStock::Use);
    bool othersFunded = true;
    for (Need const& need : half.needs)
        othersFunded = othersFunded && (need.order == NeedOrder::Use || need.funded == need.copper);
    Check(half.reserve == with.reserve && halfUse && halfUse->funded == 2000 && budget &&
              budget->outcome == ShopOutcome::Budget && othersFunded,
          "half a lot above the reserve: the earlier needs are paid, the potion skipped for the budget");
    Snapshot poor = bot;
    poor.money = static_cast<std::uint32_t>(with.reserve > 1 ? with.reserve - 1 : 0);
    NeedList const below = ComputeNeeds(poor, index, wants);
    Check(Find(below, NeedOrder::Use) && Find(below, NeedOrder::Use)->funded == 0,
          "below the reserve the use need gets nothing");
}

constexpr std::uint32_t ITEM_MARKET_CLOTH = 4306;
constexpr std::uint32_t ITEM_MARKET_BAG = 4500;

// Fund with a fault, the controls of MarketNeeds: the market's lines before the use items, or paid from all the gold
enum class FundFault
{
    MarketFirst,
    MarketFromAll
};

void FundVariant(NeedList& list, FundFault fault)
{
    auto const rank = [fault](NeedOrder order)
    { return fault == FundFault::MarketFirst && order == NeedOrder::Market ? -1 : static_cast<int>(order); };
    std::stable_sort(list.needs.begin(), list.needs.end(),
                     [&rank](Need const& a, Need const& b) { return rank(a.order) < rank(b.order); });
    std::uint64_t left = list.money;
    std::uint64_t above = list.money > list.reserve ? list.money - list.reserve : 0;
    for (Need& need : list.needs)
    {
        bool const aboveOnly =
            need.order == NeedOrder::Use || (need.order == NeedOrder::Market && fault != FundFault::MarketFromAll);
        need.funded = std::min(need.copper, aboveOnly ? std::min(left, above) : left);
        left -= need.funded;
        if (aboveOnly)
            above -= need.funded;
    }
}

std::uint64_t FundedOf(NeedList const& list, NeedOrder order)
{
    std::uint64_t funded = 0;
    for (Need const& need : list.needs)
        funded += need.order == order ? need.funded : 0;
    return funded;
}

// The reserve's parts as PartsOf counted them before the market (its control): every need with copper but repair,
// training, riding, pet, use and professions, and the four reserve sums
std::size_t PartsBeforeMarket(NeedList const& list)
{
    std::size_t parts = (list.reserveRepair ? 1 : 0) + (list.reserveTraining ? 1 : 0) + (list.reserveRiding ? 1 : 0) +
                        (list.reserveProfession ? 1 : 0);
    for (Need const& need : list.needs)
        parts += need.copper && need.order != NeedOrder::Repair && need.order != NeedOrder::Training &&
                         need.order != NeedOrder::Riding && need.order != NeedOrder::Pet &&
                         need.order != NeedOrder::Use && need.order != NeedOrder::Profession
                     ? 1
                     : 0;
    return parts;
}

void MarketNeeds()
{
    std::cout << "Scenario: the market's lines (auction house WA4a): after the professions, never due, only from the "
                 "gold above the reserve the use items leave\n";
    UpkeepIndex const index = UseFixture();
    NeedRates uses = Rates(60);
    uses.useWants.push_back({{ITEM_SUPER_HEALING, ITEM_SUPERIOR_HEALING}, 6, 6, 0});
    NeedRates markets = uses;
    markets.marketWants.push_back({ITEM_MARKET_CLOTH, 20, 3000});
    markets.marketWants.push_back({ITEM_MARKET_BAG, 1, 40000});
    markets.marketWants.push_back({ITEM_MARKET_CLOTH, 0, 100});  // no units: no need
    Snapshot bot = Bot(index, CLASS_WARRIOR, 60, 100 * GOLD, 60);
    SetStock(bot, UpkeepStock::Food, 0);
    NeedList const shown =
        Show("warrior 60, no food, wants potions, 20 cloth and a bag at the market", bot, index, markets);
    std::size_t const n = shown.needs.size();
    std::size_t marketCount = 0;
    for (Need const& need : shown.needs)
        marketCount += need.order == NeedOrder::Market ? 1 : 0;
    bool last = marketCount == 2 && n >= 3 && shown.needs[n - 3].order != NeedOrder::Market;
    for (std::size_t i = n >= 2 ? n - 2 : 0; last && i < n; ++i)
        last = shown.needs[i].order == NeedOrder::Market && !shown.needs[i].due &&
               shown.needs[i].kind == UpkeepKind::Gold && std::string(OrderWord(shown.needs[i].order)) == "market";
    Check(last, "two market needs (a want without units adds none), last in the order, never due");

    // Money from nothing to well above the reserve, the same bot with and without the market's lines
    NeedList const base = ComputeNeeds(bot, index, uses);
    std::uint64_t const top = base.reserve + 120000;
    int steps = 0;
    int partly = 0;
    int useLoses = 0;
    int overAbove = 0;
    int reserveMoves = 0;
    int partsMove = 0;
    int controlUse = 0;
    int controlAbove = 0;
    int controlParts = 0;
    for (std::uint64_t money = 0; money <= top; money += 997)
    {
        Snapshot rich = bot;
        rich.money = static_cast<std::uint32_t>(money);
        NeedList const without = ComputeNeeds(rich, index, uses);
        NeedList const with = ComputeNeeds(rich, index, markets);
        std::uint64_t const above = with.money > with.reserve ? with.money - with.reserve : 0;
        ++steps;
        std::uint64_t marketCopper = 0;
        for (Need const& need : with.needs)
            marketCopper += need.order == NeedOrder::Market ? need.copper : 0;
        std::uint64_t const marketFunded = FundedOf(with, NeedOrder::Market);
        partly += marketFunded && marketFunded < marketCopper ? 1 : 0;
        useLoses += FundedOf(with, NeedOrder::Use) != FundedOf(without, NeedOrder::Use) ? 1 : 0;
        overAbove += FundedOf(with, NeedOrder::Use) + marketFunded > above ? 1 : 0;
        bool sameOthers = without.needs.size() + 2 == with.needs.size();
        for (std::size_t i = 0; sameOthers && i < without.needs.size(); ++i)
            sameOthers = with.needs[i].order == without.needs[i].order &&
                         with.needs[i].funded == without.needs[i].funded &&
                         with.needs[i].copper == without.needs[i].copper && with.needs[i].due == without.needs[i].due;
        reserveMoves += with.reserve != without.reserve || with.shortfall != without.shortfall || !sameOthers ? 1 : 0;
        Planner::NeedBridge::NeedInputs const in = Planner::NeedBridge::InputsOf(with);
        Planner::NeedBridge::NeedInputs const out = Planner::NeedBridge::InputsOf(without);
        std::size_t const partsWithout = Planner::NeedBridge::PartsOf(without).size();
        partsMove += Planner::NeedBridge::PartsOf(with).size() != partsWithout ||
                             in.reserveCopper != out.reserveCopper || in.shortfallCopper != out.shortfallCopper ||
                             in.shortKind != out.shortKind || in.shortText != out.shortText
                         ? 1
                         : 0;

        NeedList first = with;
        FundVariant(first, FundFault::MarketFirst);
        controlUse += FundedOf(first, NeedOrder::Use) != FundedOf(without, NeedOrder::Use) ? 1 : 0;
        NeedList all = with;
        FundVariant(all, FundFault::MarketFromAll);
        controlAbove += FundedOf(all, NeedOrder::Use) + FundedOf(all, NeedOrder::Market) > above ? 1 : 0;
        controlParts += PartsBeforeMarket(with) != partsWithout ? 1 : 0;
    }
    std::cout << "   " << steps << " purses from 0 to the reserve + 12g (reserve " << Money(base.reserve) << "), "
              << partly << " with the market partly funded; counterexamples (rule / control): use " << useLoses << "/"
              << controlUse << ", above the reserve " << overAbove << "/" << controlAbove << ", reserve parts "
              << partsMove << "/" << controlParts << ", reserve and earlier needs " << reserveMoves << "\n";
    Check(partly > 0, "the sweep passes purses that fund the market's lines only in part");
    Check(useLoses == 0, "a use item's need never loses funding to the market's later lines");
    Check(controlUse > 0, "control: the market funded before the use items takes from them (caught)");
    Check(overAbove == 0, "the use items and the market's lines together stay within the gold above the reserve");
    Check(controlAbove > 0, "control: the market paid from all the gold reaches into the reserve (caught)");
    Check(reserveMoves == 0, "the market's lines change no reserve, shortfall or earlier need");
    Check(partsMove == 0, "the market's lines are no reserve part: the planner's reserve and short text unchanged");
    Check(controlParts > 0, "control: PartsOf without the market's exclusion adds them as parts (caught)");
}

// The PvP pick's lines (loadouts WLO6a, AddPvpGearNeeds): last in the order, funded only from the gold above the
// reserve, due only with a known vendor, no line without a pick, and no change to the market's or any earlier need
void PvpGearNeeds()
{
    std::cout << "Scenario: the PvP gear lines (loadouts WLO6a): last, from the gold above the reserve\n";
    UpkeepIndex const index = UseFixture();
    NeedRates plain = Rates(60);
    plain.marketWants.push_back({ITEM_MARKET_CLOTH, 20, 3000});
    NeedRates pvp = plain;
    pvp.pvpWants.push_back({41000, 60000, 12000, 300, 0, 0, 4, 31.5f});
    pvp.pvpWants.push_back({0, 100, 1, 1, 0, 0, 0, 1.0f});  // no item: no need
    pvp.pvpWants.push_back({41001, 0, 8000, 0, 0, 12345, 9, 12.0f});
    Snapshot bot = Bot(index, CLASS_WARRIOR, 60, 100 * GOLD, 60);
    NeedList const shown = Show("warrior 60 with two PvP picks and a market line", bot, index, pvp);
    NeedList const base = ComputeNeeds(bot, index, plain);
    std::size_t const n = shown.needs.size();
    bool const last = n >= 3 && shown.needs[n - 1].order == NeedOrder::PvpGear &&
                      shown.needs[n - 2].order == NeedOrder::PvpGear && shown.needs[n - 3].order == NeedOrder::Market;
    Check(last, "two PvP gear needs (a pick without an item adds none), last in the order, after the market");
    if (n < 2)
        return;

    Need const& first = shown.needs[n - 2];
    Need const& second = shown.needs[n - 1];
    Check(first.item == 41000 && first.copper == 60000 && first.honor == 12000 && first.arenaPoints == 300 &&
              first.gearSlot == 4 && first.kind == UpkeepKind::Gold &&
              std::string(OrderWord(first.order)) == "pvp gear",
          "the need carries the item, the gold, the honor, the arena points and the slot");
    Check(!first.due && !PvpErrandDue(first) && second.due && second.vendor == 12345,
          "without a vendor the need joins a passing trip, with one it is due");
    Check(first.funded == first.copper && second.copper == 0 && second.funded == 0,
          "a bot with gold above the reserve funds the price, a pick with no gold funds nothing");
    Check(PvpErrandDue(second) == (second.funded >= second.copper), "a due need with a vendor is a trip's reason");
    // WLO6b: a due PvP need is a trip's reason alone; the need without a vendor, or with its gold funded short, is
    // none
    NeedList alone;
    alone.needs = {second};
    NeedList passing;
    passing.needs = {first};
    Need unfunded = first;
    unfunded.vendor = 12345;
    unfunded.due = true;
    unfunded.funded = unfunded.copper - 1;
    NeedList shortList;
    shortList.needs = {unfunded};
    Check(PvpErrandDue(second) && !PvpErrandDue(first) && !PvpErrandDue(unfunded),
          "a due PvP need starts the errand check, one without a vendor or funded short does not");
    std::string const text = Describe(first);
    Check(text.find("pvp gear: ") == 0, "the line is described as 'pvp gear'");
    Check(text.find("honor 12000") != std::string::npos && text.find("ap 300") != std::string::npos &&
              text.find("item/spell 41000") != std::string::npos && text.find("slot 4") != std::string::npos &&
              text.find("gain 31.5") != std::string::npos,
          "the description names the item, honor, arena points, slot and gain");
    Check(shown.reserve == base.reserve && shown.shortfall == base.shortfall,
          "the PvP gear lines change no reserve or shortfall");
    bool same = n == base.needs.size() + 2;
    for (std::size_t i = 0; same && i < base.needs.size(); ++i)
        same = shown.needs[i].order == base.needs[i].order && shown.needs[i].funded == base.needs[i].funded;
    Check(same, "no earlier need, the market's included, changes its funding");

    // gold from nothing to well above the reserve: the line takes only what is above the reserve after the market
    int over = 0;
    int partly = 0;
    for (std::uint64_t money = 0; money <= base.reserve + 90000; money += 2500)
    {
        Snapshot purse = bot;
        purse.money = money;
        NeedList const with = ComputeNeeds(purse, index, pvp);
        std::uint64_t pvpFunded = 0;
        for (Need const& need : with.needs)
            pvpFunded += need.order == NeedOrder::PvpGear ? need.funded : 0;
        std::uint64_t const above = money > with.reserve ? money - with.reserve : 0;
        over += FundedOf(with, NeedOrder::Use) + FundedOf(with, NeedOrder::Market) + pvpFunded > above ? 1 : 0;
        partly += pvpFunded > 0 && pvpFunded < 60000 ? 1 : 0;
    }
    Check(over == 0, "the use items, the market and the PvP gear together stay within the gold above the reserve");
    Check(partly > 0, "the sweep passes purses that fund the PvP gear's price only in part");
    NeedList const without = ComputeNeeds(bot, index, plain);
    bool none = true;
    for (Need const& need : without.needs)
        none = none && need.order != NeedOrder::PvpGear;
    Check(none, "no pick: no PvP gear line");
}

// The market's kept copper (UpkeepNeeds::MarketKept, WA3-4 review N1): what the purse keeps from the auction visit and
// the stop's worth. Over a sweep of purses, the spendable gold (the purse above it) never reaches into what Fund paid a
// need before the market, and buys exactly the market's share. Its control, the reserve and the funded use items alone
// (WA4b), lets a spendthrift's small reserve and a riding purchase beyond the reserve be spent at the market
std::uint64_t MarketKeptOfWA4b(NeedList const& list) { return list.reserve + FundedOf(list, NeedOrder::Use); }

void MarketKeptNeeds(UpkeepIndex const& index)
{
    std::cout << "Scenario: the market keeps what Fund pays before it (WA3-4 review N1)\n";
    auto const withMarket = [](NeedRates rates)
    {
        rates.marketWants.push_back({ITEM_MARKET_CLOTH, 20, 3000});
        rates.marketWants.push_back({ITEM_MARKET_BAG, 1, 400000});
        return rates;
    };
    Snapshot spendthrift = Bot(index, CLASS_WARRIOR, 20, 0, 14);
    spendthrift.repairCost = 450;
    spendthrift.traits = Traits(TraitRules::MIN_VALUE, 0, false);
    // Riding bought for the want, its worth alone too small for the reserve: the purchase lies beyond the reserve
    Snapshot rider = Bot(index, CLASS_WARRIOR, 20, 0, 20);
    rider.traits = Traits(0, 0, true);
    struct Case
    {
        char const* name;
        Snapshot bot;
        NeedRates rates;
        int rule = 0;
        int control = 0;
        int funded = 0;
    };
    std::vector<Case> cases = {
        {"spendthrift warrior at 20, six levels untrained, repair due", spendthrift, withMarket(Rates(20))},
        {"collector warrior at 20 walking 3 min/h, riding bought beyond the reserve", rider,
         withMarket(Rates(20, 3.0f))}};
    for (Case& c : cases)
    {
        for (std::uint64_t money = 0; money <= 300 * GOLD; money += 4999)
        {
            Snapshot bot = c.bot;
            bot.money = static_cast<std::uint32_t>(money);
            NeedList const list = ComputeNeeds(bot, index, c.rates);
            std::uint64_t before = 0;
            std::uint64_t marketCopper = 0;
            for (Need const& need : list.needs)
            {
                before += need.order != NeedOrder::Market ? need.funded : 0;
                marketCopper += need.order == NeedOrder::Market ? need.copper : 0;
            }
            std::uint64_t const marketFunded = FundedOf(list, NeedOrder::Market);
            auto const wrong = [&](std::uint64_t kept)
            {
                std::uint64_t const spendable = money > kept ? money - kept : 0;
                return spendable + before > money || std::min(spendable, marketCopper) != marketFunded;
            };
            c.rule += wrong(MarketKept(list)) ? 1 : 0;
            c.control += wrong(MarketKeptOfWA4b(list)) ? 1 : 0;
            c.funded += before > list.reserve + FundedOf(list, NeedOrder::Use) ? 1 : 0;
        }
        std::cout << "   " << c.name << ": " << c.funded << " purses where earlier needs take more than the reserve "
                  << "and the use items; counterexamples (rule / control) " << c.rule << "/" << c.control << "\n";
        Check(c.rule == 0, std::string(c.name) + ": the market spends only its share, never an earlier need's");
        Check(c.control > 0, std::string(c.name) + ": control: the reserve and the use items alone (caught)");
    }
}

// NR3 (NR.4): a sick hunter's trip takes no errand that fights (the tame, the stable's swap) and no stop or placed
// errand outside its safe area; the same hunter healthy keeps the tame and the sale (its trip never calls the filter)
void SickTrip()
{
    using WorldTravel::ErrandKind;
    std::vector<WorldTravel::ErrandOffer> offers(3);
    offers[0].Kind = ErrandKind::Sell;
    offers[0].Service = WorldTravel::SERVICE_VENDOR;
    offers[1].Kind = ErrandKind::Tame;
    offers[1].Placed = true;
    offers[1].Place = {0, 10.0f, 10.0f, 0.0f};  // inside the safe area: the fight alone leaves it out
    offers[1].Due = true;
    offers[2].Kind = ErrandKind::TurnIn;
    offers[2].Placed = true;
    offers[2].Place = {0, 900.0f, 900.0f, 0.0f};
    std::vector<WorldTravel::ServiceStop> stops(2);
    stops[0].Id = 1;
    stops[0].Place = {0, 5.0f, 5.0f, 0.0f};
    stops[0].Services = WorldTravel::SERVICE_VENDOR;
    stops[1].Id = 2;
    stops[1].Place = {0, 800.0f, 800.0f, 0.0f};
    stops[1].Services = WorldTravel::SERVICE_VENDOR;
    auto const safeAt = [](WorldTravel::ErrandPlace const& place) { return place.X < 100.0f && place.Y < 100.0f; };
    auto const has = [](std::vector<WorldTravel::ErrandOffer> const& list, ErrandKind kind)
    {
        return std::any_of(list.begin(), list.end(),
                           [kind](WorldTravel::ErrandOffer const& offer) { return offer.Kind == kind; });
    };
    std::vector<WorldTravel::ErrandOffer> sick = offers;
    std::vector<WorldTravel::ServiceStop> sickStops = stops;
    WorldTravel::KeepSickErrands(sickStops, sick, safeAt);
    Check(has(offers, ErrandKind::Tame) && has(offers, ErrandKind::Sell) && stops.size() == 2,
          "a healthy hunter with a tame due keeps the tame stop and the sale");
    Check(!has(sick, ErrandKind::Tame) && has(sick, ErrandKind::Sell) && !has(sick, ErrandKind::TurnIn) &&
              sickStops.size() == 1 && sickStops.front().Id == 1,
          "a sick hunter's trip has no tame stop and no stop outside its safe area (mutant: the tame stays)");
    Check(WorldTravel::ErrandStartsFight(ErrandKind::Tame) && WorldTravel::ErrandStartsFight(ErrandKind::Stable) &&
              !WorldTravel::ErrandStartsFight(ErrandKind::Sell) && !WorldTravel::ErrandStartsFight(ErrandKind::Repair),
          "the tame and the stable's swap start a fight, a sale and a repair do not");
}

// NQ27: a grouped bot's food and water at a vendor where the group stands (alone or grouped, class, stock, money,
// combat), and Provisioned's half
std::vector<VendorOffer> OffersAt(UpkeepIndex const& index, UpkeepStock kind, std::uint32_t vendor)
{
    std::vector<VendorOffer> offers;
    for (VendorOffer const& offer : index.Offers(kind))
        if (offer.vendorEntry == vendor)
            offers.push_back(offer);
    return offers;
}

ProvisionLine const* LineOf(std::vector<ProvisionLine> const& lines, UpkeepStock kind)
{
    for (ProvisionLine const& line : lines)
        if (line.kind == kind)
            return &line;
    return nullptr;
}

void GroupProvisions(UpkeepIndex const& index)
{
    std::cout << "Scenario: grouped bots at the inn's vendor (NQ27)\n";
    std::vector<VendorOffer> const food = OffersAt(index, UpkeepStock::Food, VENDOR_INN);
    std::vector<VendorOffer> const water = OffersAt(index, UpkeepStock::Water, VENDOR_INN);
    auto const bot = [](std::uint8_t cls, std::uint8_t level, bool grouped, std::uint64_t money, std::uint32_t held,
                        std::uint32_t drink)
    {
        ProvisionBot input;
        input.cls = cls;
        input.race = RACE_HUMAN;
        input.level = level;
        input.grouped = grouped;
        input.money = money;
        input.food = held;
        input.water = drink;
        return input;
    };
    auto const show = [](char const* what, std::vector<ProvisionLine> const& lines)
    {
        std::cout << "  " << what << ":";
        for (ProvisionLine const& line : lines)
            std::cout << " " << ShopWord(line.kind) << " item " << (line.offer ? line.offer->item : 0) << " lots "
                      << line.lots << "x" << line.lotSize << " of " << line.units << " to " << line.target << " for "
                      << line.copper;
        std::cout << (lines.empty() ? " nothing\n" : "\n");
    };

    Check(ProvisionAmount(UpkeepStock::Food, CLASS_WARRIOR) == 40 &&
              ProvisionAmount(UpkeepStock::Water, CLASS_PRIEST) == 40 &&
              ProvisionAmount(UpkeepStock::Water, CLASS_WARRIOR) == 0 &&
              ProvisionAmount(UpkeepStock::Food, CLASS_MAGE) == 0 &&
              ProvisionAmount(UpkeepStock::Water, CLASS_MAGE) == 0,
          "the grouped amount: 40 of each kind the class uses, none for a mage");

    std::vector<ProvisionLine> const alone =
        PlanProvisions(bot(CLASS_WARRIOR, 20, false, 10 * GOLD, 0, 0), food, water);
    show("warrior 20 alone, empty bags", alone);
    Check(alone.empty(), "alone: nothing is bought at a vendor in passing");

    ProvisionBot fighting = bot(CLASS_WARRIOR, 20, true, 10 * GOLD, 0, 0);
    fighting.inCombat = true;
    Check(PlanProvisions(fighting, food, water).empty(), "in combat: nothing is bought");

    std::vector<ProvisionLine> const warrior =
        PlanProvisions(bot(CLASS_WARRIOR, 20, true, 10 * GOLD, 0, 0), food, water);
    show("warrior 20 grouped, empty bags", warrior);
    ProvisionLine const* warriorFood = LineOf(warrior, UpkeepStock::Food);
    Check(warriorFood && warriorFood->offer && warriorFood->offer->item == ITEM_GOOD_BREAD && warriorFood->lots == 40 &&
              warriorFood->copper == 40 * 200 && !LineOf(warrior, UpkeepStock::Water),
          "grouped warrior: 40 of the best bread for its level, no water");

    std::vector<ProvisionLine> const low = PlanProvisions(bot(CLASS_PRIEST, 10, true, 10 * GOLD, 0, 0), food, water);
    show("priest 10 grouped, empty bags", low);
    ProvisionLine const* lowFood = LineOf(low, UpkeepStock::Food);
    ProvisionLine const* lowWater = LineOf(low, UpkeepStock::Water);
    Check(lowFood && lowFood->offer && lowFood->offer->item == ITEM_BREAD && lowFood->lots == 40 && lowWater &&
              lowWater->offer && lowWater->offer->item == ITEM_WATER && lowWater->lots == 40,
          "grouped priest 10: 40 of the bread it can eat (not the level 15 one) and 40 water");

    std::vector<ProvisionLine> const half = PlanProvisions(bot(CLASS_PRIEST, 20, true, 10 * GOLD, 20, 19), food, water);
    show("priest 20 grouped, 20 food, 19 water", half);
    ProvisionLine const* halfWater = LineOf(half, UpkeepStock::Water);
    Check(!LineOf(half, UpkeepStock::Food) && halfWater && halfWater->units == 21 && halfWater->lots == 21,
          "half or more is enough: no food; 19 water is short and is filled up to 40");

    Check(PlanProvisions(bot(CLASS_PRIEST, 20, true, 10 * GOLD, 40, 40), food, water).empty(),
          "a full stock buys nothing");
    Check(PlanProvisions(bot(CLASS_MAGE, 20, true, 10 * GOLD, 0, 0), food, water).empty(),
          "a grouped mage buys nothing: it conjures");

    // groups-4 GD6: a purchase the full bags refused is not asked again (the errand's shop record feeds the lines)
    BankMail::UnspentShop shop;
    auto const noFit = [](std::uint32_t, std::uint32_t) { return false; };
    auto const ask = [&](std::uint32_t freeSlots)
    {
        ProvisionBot full = bot(CLASS_PRIEST, 20, true, 10 * GOLD, 0, 0);
        full.refusedStock = BankMail::RefusedKinds(shop, freeSlots, noFit);
        return PlanProvisions(full, food, water);
    };
    auto const refuse = [&](ProvisionLine const& line)
    { BankMail::ShopRefused(shop, {Planner::StockBit(line.kind), line.offer->item, line.lotSize}, 0); };

    std::vector<ProvisionLine> const first = ask(0);
    Check(first.size() == 2, "full bags, nothing refused yet: food and water are asked once");
    refuse(*LineOf(first, UpkeepStock::Food));
    std::vector<ProvisionLine> const waterOnly = ask(0);
    Check(!LineOf(waterOnly, UpkeepStock::Food) && LineOf(waterOnly, UpkeepStock::Water),
          "food refused: water is still bought");
    refuse(*LineOf(waterOnly, UpkeepStock::Water));
    Check(ask(0).empty(), "both refused and the bags still full: nothing is asked again");
    Check(ask(1).size() == 2, "a slot free: both are asked again");

    // economy-3 EF12: the errand's vendor visit reads the same record, over lines of needs made before the refusal
    Snapshot priest = Bot(index, CLASS_PRIEST, 20, 100 * GOLD, 20);
    priest.stock.clear();
    NeedList const priestNeeds = ComputeNeeds(priest, index, Rates(20));
    refuse(*LineOf(ask(0), UpkeepStock::Water));
    auto const atInn = [&](std::uint32_t freeSlots)
    {
        std::vector<ShopLine> lines = PlanShopping(priestNeeds, index, priest, VENDOR_INN);
        DropRefused(lines, BankMail::RefusedKinds(shop, freeSlots, noFit));
        return lines;
    };
    std::vector<ShopLine> const refused = atInn(0);
    Check(!Line(refused, UpkeepStock::Water) && Line(refused, UpkeepStock::Food),
          "water refused: the errand's vendor visit asks for food, not for water");
    Check(Line(atInn(1), UpkeepStock::Water), "a slot free: the errand's vendor visit asks for water again");

    std::vector<ProvisionLine> const poor =
        PlanProvisions(bot(CLASS_PRIEST, 20, true, 30 * 200 + 50, 0, 0), food, water);
    show("priest 20 grouped, empty bags, 60.50 silver", poor);
    ProvisionLine const* poorFood = LineOf(poor, UpkeepStock::Food);
    ProvisionLine const* poorWater = LineOf(poor, UpkeepStock::Water);
    Check(poorFood && poorFood->lots == 30 && poorWater && poorWater->lots == 2 && poorWater->copper == 50,
          "short money: food first as far as it pays, then water from the rest");
    Check(PlanProvisions(bot(CLASS_PRIEST, 20, true, 10, 0, 0), food, water).size() == 2 &&
              PlanProvisions(bot(CLASS_PRIEST, 20, true, 10, 0, 0), food, water).front().lots == 0,
          "no money: the lines stand without a lot (the budget row)");

    std::vector<ProvisionLine> const elsewhere =
        PlanProvisions(bot(CLASS_PRIEST, 20, true, 10 * GOLD, 0, 0), OffersAt(index, UpkeepStock::Food, VENDOR_ARMS),
                       OffersAt(index, UpkeepStock::Water, VENDOR_ARMS));
    Check(elsewhere.size() == 2 && !elsewhere[0].offer && !elsewhere[1].offer,
          "a vendor without food or water: no offer, nothing bought");

    Check(ProvisionedOf(CLASS_PRIEST, 20, 20) && !ProvisionedOf(CLASS_PRIEST, 20, 19) &&
              ProvisionedOf(CLASS_WARRIOR, 20, 0) && !ProvisionedOf(CLASS_WARRIOR, 19, 0) &&
              ProvisionedOf(CLASS_MAGE, 0, 0),
          "Provisioned: half of the grouped amount of each kind the class uses");
}

// A mage's hand-over (NQ28): who is short, who is served first, and when it conjures
void MageHandout()
{
    auto const member = [](std::uint8_t cls, std::uint32_t held, bool healer = false)
    {
        UpkeepNeeds::HandoutMember out;
        out.cls = cls;
        out.held = held;
        out.healer = healer;
        out.bot = out.reach = out.takes = true;
        return out;
    };
    std::uint32_t const half = UpkeepNeeds::ProvisionAmount(UpkeepStock::Water, CLASS_PRIEST) / 2;

    Check(UpkeepNeeds::HandoutShort(UpkeepStock::Water, member(CLASS_PRIEST, half - 1)) &&
              !UpkeepNeeds::HandoutShort(UpkeepStock::Water, member(CLASS_PRIEST, half)),
          "short below half of the grouped amount, not at it");
    Check(!UpkeepNeeds::HandoutShort(UpkeepStock::Water, member(CLASS_WARRIOR, 0)) &&
              UpkeepNeeds::HandoutShort(UpkeepStock::Food, member(CLASS_WARRIOR, 0)) &&
              !UpkeepNeeds::HandoutShort(UpkeepStock::Food, member(CLASS_MAGE, 0)),
          "a warrior is short of food, never of water; a mage of neither");
    UpkeepNeeds::HandoutMember person = member(CLASS_PRIEST, 0);
    person.bot = false;
    UpkeepNeeds::HandoutMember gone = member(CLASS_PRIEST, 0);
    gone.reach = false;
    UpkeepNeeds::HandoutMember young = member(CLASS_PRIEST, 0);
    young.takes = false;
    Check(UpkeepNeeds::NextHandout(UpkeepStock::Water, {person, gone, young}) == 3,
          "a real player, a member far or walking and one who cannot use the item are passed over");

    Check(UpkeepNeeds::NextHandout(UpkeepStock::Food, {member(CLASS_WARRIOR, 5), member(CLASS_ROGUE, 0)}) == 1,
          "the one holding the least first");
    Check(UpkeepNeeds::NextHandout(UpkeepStock::Food, {member(CLASS_WARRIOR, 0), member(CLASS_PRIEST, 10, true)}) == 1,
          "a healer before one holding less");
    Check(
        UpkeepNeeds::NextHandout(UpkeepStock::Food, {member(CLASS_PRIEST, half, true), member(CLASS_WARRIOR, 0)}) == 1,
        "a healer with enough is not served");
    Check(UpkeepNeeds::NextHandout(UpkeepStock::Food, {member(CLASS_WARRIOR, 3), member(CLASS_ROGUE, 3)}) == 0,
          "a tie goes to the first");

    using UpkeepNeeds::ConjureWanted;
    Check(ConjureWanted(0, true, false, false) && !ConjureWanted(1, true, false, false),
          "alone a mage conjures only when it has none");
    Check(ConjureWanted(1, true, false, true) && !ConjureWanted(2, true, false, true),
          "for a short member it conjures until it holds a stack to give");
    Check(!ConjureWanted(0, true, true, false) && ConjureWanted(0, true, true, true),
          "under the food cheat only for others");
    Check(!ConjureWanted(0, false, false, true), "full bags: nothing");
}

// The trip's funding (PN32, PN.34) on hand-made lists: a repair of 100, class training of 400 (cheapest spell 150), a
// weapon skill of 1000, arrows of 300 (lots of 50) and food of 200 (lots of 25). Each case against its control: the
// funding before PN32 (stocks before training, every share kept, each stop funding anew from its gold)
constexpr std::uint32_t TRIP_WEAPON_SPELL = 199;

Need TripNeed(NeedOrder order, UpkeepKind kind, std::uint64_t copper, UpkeepStock stock = UpkeepStock::Count)
{
    Need need;
    need.order = order;
    need.kind = kind;
    need.copper = copper;
    need.stock = stock;
    need.units = 1;
    return need;
}

NeedList TripList(std::uint64_t money, std::uint64_t repair, bool training, bool ammo)
{
    NeedList list;
    list.money = money;
    if (repair)
        list.needs.push_back(TripNeed(NeedOrder::Repair, UpkeepKind::Repair, repair));
    if (ammo)
    {
        list.needs.push_back(TripNeed(NeedOrder::Ammo, UpkeepKind::Ammo, 300, UpkeepStock::Ammo));
        list.needs.back().lotPrice = 50;
    }
    list.needs.push_back(TripNeed(NeedOrder::FoodWater, UpkeepKind::Food, 200, UpkeepStock::Food));
    list.needs.back().lotPrice = 25;
    if (training)
    {
        list.needs.push_back(TripNeed(NeedOrder::Training, UpkeepKind::TrainerSpell, 400));
        list.needs.back().cheapest = 150;
        list.needs.back().units = 2;
    }
    list.needs.push_back(TripNeed(NeedOrder::Training, UpkeepKind::WeaponSkill, 1000));
    list.needs.back().item = TRIP_WEAPON_SPELL;
    list.needs.back().due = true;
    return list;
}

// Fund before PN32: the stocks before training and the weapon skill, every share kept whether it buys or not
void OldFund(NeedList& list)
{
    auto const rank = [](NeedOrder order)
    {
        return order == NeedOrder::Training ? 2 * static_cast<int>(NeedOrder::ReagentPoison) + 1
                                            : 2 * static_cast<int>(order);
    };
    std::stable_sort(list.needs.begin(), list.needs.end(),
                     [&rank](Need const& a, Need const& b) { return rank(a.order) < rank(b.order); });
    std::uint64_t left = list.money;
    for (Need& need : list.needs)
    {
        need.funded = std::min(need.copper, left);
        left -= need.funded;
    }
}

// Fund in the PN.34 order but keeping every share (the control of the share that buys nothing)
void KeepShares(NeedList& list)
{
    std::stable_sort(list.needs.begin(), list.needs.end(),
                     [](Need const& a, Need const& b) { return a.order < b.order; });
    std::uint64_t left = list.money;
    for (Need& need : list.needs)
    {
        need.funded = std::min(need.copper, left);
        left -= need.funded;
    }
}

Need const* TripFind(NeedList const& list, UpkeepKind kind)
{
    for (Need const& need : list.needs)
        if (need.kind == kind)
            return &need;
    return nullptr;
}

std::uint64_t KindFunded(NeedList const& list, UpkeepKind kind)
{
    Need const* need = TripFind(list, kind);
    return need ? need->funded : 0;
}

// A stop on a trip: its list funded as the trip's start does, then by what is left of the plan
NeedList AtStop(NeedList list, TripFunds const& plan)
{
    Fund(list);
    ApplyTripFunds(list, plan);
    return list;
}

void TripFunding()
{
    std::cout << "Scenario: the trip's plan funds repair, class training, the weapon skill, then the vendor buys\n";
    // 1. The order: 1600 copper pays the repair, the training and the weapon skill whole; the arrows get the rest
    NeedList order = TripList(1600, 100, true, true);
    Fund(order);
    NeedList oldOrder = TripList(1600, 100, true, true);
    OldFund(oldOrder);
    bool const ordered = order.needs.size() == 5 && order.needs[0].kind == UpkeepKind::Repair &&
                         order.needs[1].kind == UpkeepKind::TrainerSpell &&
                         order.needs[2].kind == UpkeepKind::WeaponSkill && order.needs[3].kind == UpkeepKind::Ammo;
    auto const orderPays = [](NeedList const& list)
    {
        return KindFunded(list, UpkeepKind::Repair) == 100 && KindFunded(list, UpkeepKind::TrainerSpell) == 400 &&
               KindFunded(list, UpkeepKind::WeaponSkill) == 1000 && KindFunded(list, UpkeepKind::Ammo) == 100 &&
               KindFunded(list, UpkeepKind::Food) == 0;
    };
    std::cout << "    weapon funded " << KindFunded(order, UpkeepKind::WeaponSkill) << ", before PN32 "
              << KindFunded(oldOrder, UpkeepKind::WeaponSkill) << "\n";
    Check(
        ordered && orderPays(order) && !orderPays(oldOrder),
        "repair, class training and the weapon skill are paid whole before the arrows (before PN32: the weapon short)");

    // 2. 220 copper: the training's share of 120 buys no spell, so it takes nothing and the arrows get it
    NeedList poor = TripList(220, 100, true, true);
    Fund(poor);
    NeedList kept = TripList(220, 100, true, true);
    KeepShares(kept);
    auto const offTrip = [](NeedList const& list)
    {
        Need const* training = TripFind(list, UpkeepKind::TrainerSpell);
        Need const* weapon = TripFind(list, UpkeepKind::WeaponSkill);
        Need const* ammo = TripFind(list, UpkeepKind::Ammo);
        return training && weapon && ammo && !StopBuys(*training) && !StopBuys(*weapon) && StopBuys(*ammo) &&
               training->funded == 0 && weapon->funded == 0 && ammo->funded == 120;
    };
    Check(offTrip(poor) && !offTrip(kept),
          "a training or weapon share that buys nothing takes nothing: no trainer or master stop, the arrows' stop "
          "buys (every share kept: the training takes the 120, the arrows none)");

    // 3. The plan at 1400 copper without training: repair, weapon, the arrows; the food gets nothing. A level-up on
    // the way adds 400 of training; the shop repairs (1300 left) and buys only the arrows' share, the master teaches
    NeedList start = TripList(1400, 100, false, true);
    Fund(start);
    TripFunds plan = PlanFunds(start);
    NeedList const shop = AtStop(TripList(1300, 0, true, true), plan);
    SpendFund(plan, *TripFind(shop, UpkeepKind::Ammo), 300);
    NeedList const master = AtStop(TripList(1000, 0, true, false), plan);
    NeedList anewShop = TripList(1300, 0, true, true);
    Fund(anewShop);
    std::uint64_t const anewSpent =
        KindFunded(anewShop, UpkeepKind::Ammo) + KindFunded(anewShop, UpkeepKind::Food);  // the shop buys both
    NeedList anewMaster = TripList(1300 - anewSpent, 0, true, false);
    Fund(anewMaster);
    NeedList oldShop = TripList(1300, 0, true, true);
    OldFund(oldShop);
    NeedList oldMaster =
        TripList(1300 - KindFunded(oldShop, UpkeepKind::Ammo) - KindFunded(oldShop, UpkeepKind::Food), 0, true, false);
    OldFund(oldMaster);
    Need const* weapon = TripFind(master, UpkeepKind::WeaponSkill);
    std::cout << "    at the master: weapon funded " << KindFunded(master, UpkeepKind::WeaponSkill)
              << ", each stop funding anew " << KindFunded(anewMaster, UpkeepKind::WeaponSkill) << ", before PN32 "
              << KindFunded(oldMaster, UpkeepKind::WeaponSkill) << "\n";
    Check(KindFunded(shop, UpkeepKind::Ammo) == 300 && KindFunded(shop, UpkeepKind::Food) == 0 &&
              KindFunded(shop, UpkeepKind::TrainerSpell) == 0,
          "the shop spends only the arrows' share: no food the plan did not fund, no training it did not know");
    Check(weapon && weapon->funded == weapon->copper && WeaponErrandDue(*weapon) &&
              KindFunded(master, UpkeepKind::TrainerSpell) == 0 &&
              KindFunded(anewMaster, UpkeepKind::WeaponSkill) < 1000 &&
              KindFunded(oldMaster, UpkeepKind::WeaponSkill) < 1000,
          "the weapon is funded whole at the master (each stop funding anew, or before PN32: short)");

    // A trainer's payment leaves the training share: 250 of 400 paid, a spell of 150 from a level-up gets the rest
    NeedList withTraining = TripList(1600, 100, true, true);
    Fund(withTraining);
    TripFunds trained = PlanFunds(withTraining);
    SpendFund(trained, *TripFind(withTraining, UpkeepKind::TrainerSpell), 250);
    NeedList again = TripList(1250, 0, true, true);
    NeedList const second = AtStop(again, trained);
    Check(KindFunded(second, UpkeepKind::TrainerSpell) == 150 && KindFunded(second, UpkeepKind::WeaponSkill) == 1000,
          "a trainer's payment leaves the training share: a second trainer gets only the rest, the weapon its whole");

    // 4. A repair grown on the way (100 to 300) is paid first; the needs after it keep at most their plan's share
    TripFunds grown = PlanFunds(order);
    NeedList const worn = AtStop(TripList(1600, 300, true, true), grown);
    NeedList oldWorn = TripList(1600, 300, true, true);
    OldFund(oldWorn);
    auto const repairFirst = [](NeedList const& list)
    {
        return KindFunded(list, UpkeepKind::Repair) == 300 && KindFunded(list, UpkeepKind::TrainerSpell) == 400 &&
               KindFunded(list, UpkeepKind::WeaponSkill) == 0 && KindFunded(list, UpkeepKind::Ammo) == 100 &&
               KindFunded(list, UpkeepKind::Food) == 0;
    };
    Check(repairFirst(worn) && !repairFirst(oldWorn),
          "a grown repair is paid whole first; the weapon's 900 left buys nothing, the arrows keep their plan's 100 "
          "(before PN32: the arrows and food 500, the weapon short)");
}

int main(int argc, char** argv)
{
    std::uint64_t const seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 2811;
    std::cout << "upkeep needs selftest, seed " << seed << "\n";
    std::cout << "Tuning [E]:\n";
    for (std::string const& line : TuningLines())
        std::cout << "  " << line << "\n";
    std::cout << "  riding horizon: " << RidingHorizonHours(20) << " h at 20, " << RidingHorizonHours(40)
              << " h at 40, " << RidingHorizonHours(70) << " h at 70, " << RidingHorizonHours(80) << " h at 80\n";
    UpkeepIndex const index = Fixture();
    RepairBeforeFood(index);
    CookedFood(index);
    NeedLevelsTable();
    PartialRepair(index);
    AmmoAndWater(index);
    GroupProvisions(index);
    PetDiet(index);
    Training(index);
    TrainingGold(index);
    TrainingBuying(index);
    GroundRiding(index);
    StrengthParts(index);
    RidingPlaces(index);
    TrainingPlaces(index);
    WeaponMasters();
    TripFunding();
    ProfessionNeeds();
    TameSpawnLocks();
    PetNeed();
    PetSwap();
    TameSteps();
    TameRefusals();
    TameSiteRules();
    SickTrip();
    FlyingRiding(index);
    MeasuredRiding(index);
    MountMissing(index);
    ReserveAndShortfall(index);
    ClassMounts(index);
    LearnSpellMount(index);
    TrainerRefusals();
    TalentRanks();
    WantNoFlip(index);
    RidingFunded(index);
    RidingReasons(index);
    FrugalBuy(index);
    MountGoldFromGuildmates(index, seed);
    StaleBits(index);
    AmmoType(index);
    ReagentNeeds(index);
    KeptItems(index);
    EquippedAmmo(index);
    StockErrand(index);
    ShoppingOrder(index);
    VendorChoice(index);
    UseMeasure();
    KeptRule const shared = [&index](Snapshot const& bot, NeedRates const& rates, StockItem const& entry)
    { return KeepOf(&index, bot, rates, entry).keep; };
    StockRuleInvariant(index, seed, shared, "the stock rule (KeepOf)", true);
    // The rule before EC64b: one stock of the kind's reagents together, the lower item id first
    KeptRule const kindWide = [&index](Snapshot const& bot, NeedRates const& rates, StockItem const& entry)
    {
        if (!(entry.kinds & StockBit(UpkeepStock::Reagent)))
            return KeepOf(&index, bot, rates, entry).keep;
        std::uint32_t const target =
            StockUnits(REAGENT_PER_HOUR, TraitUnit(bot, TraitRules::Trait::Thrift), StockCap(UpkeepStock::Reagent));
        std::uint32_t total = entry.count;
        std::uint32_t ahead = 0;
        for (StockItem const& owned : bot.stock)
            if (owned.item != entry.item && (owned.kinds & StockBit(UpkeepStock::Reagent)))
            {
                total += owned.count;
                ahead += owned.item < entry.item ? owned.count : 0;
            }
        std::uint32_t const limit = target + std::max<std::uint32_t>(entry.lot, 1) - 1;
        return total < target ? entry.count : std::min(entry.count, limit > ahead ? limit - ahead : 0);
    };
    StockRuleInvariant(index, seed, kindWide, "one stock for every reagent", false);
    ReagentInvariants(index, seed);
    DemandKinds(index);
    UseNeeds();
    MarketNeeds();
    MarketKeptNeeds(index);
    PvpGearNeeds();
    DemandStockNeeds();

    MageHandout();

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
