/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the recipe index (src/Ai/World/Rpg/RecipeIndex.h, professions plan WR3a) on a small hand-made
// gather: skill thresholds, reagents, tools and station, the three ways a recipe is learned (trainer, an item that is
// sold or found, the skill itself), a rank ladder, the loot stores' expected yields, "what an item is made from", and
// the dump read back unchanged. WR3b adds checks on the dumped fixture (tests/fixtures/recipe-index-dump.txt, written
// by `playerbots professions index dump` on a lab): every profession has its old-world ladder to 300, every reagent is
// a known item, no recipe is its own input, and WR2's table of crafts by class holds (Usable: gear the class
// wears, item use's demand answer for the class), with every craft for every class as a negative control that
// must fail. WR20a adds the trainer rows' abilities (WR.27: a recipe behind an ability the learner lacks is not
// taught, with a rule that ignores them as the negative control) and the drop rows: built from hand-made sources and
// creatures (the floor, quest-only, both-sides and instance sources left out, a control without the floor), dump v6
// round trip, and a v5 dump still read. Profession coverage WPC7a adds the quests that teach, on the world's rows
// (tests/fixtures/profession-quests.tsv), the specialisations and the extra items.
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ItemDemandRules.h"
#include "ItemUseFacts.h"
#include "ProfessionRules.h"
#include "RecipeIndex.h"
#include "StartingHistoryRules.h"
#include "economy-cases.h"
#include "profession-quest-rows.h"

using namespace Recipes;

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
        std::cout << "FAIL: " << what << '\n';
    }
}

constexpr std::uint16_t ALCHEMY = 171;
constexpr std::uint16_t BLACKSMITHING = 164;

SpellRow Spell(std::uint32_t id, std::string name, Effect effect = Effect::Make, std::uint32_t product = 0)
{
    SpellRow row;
    row.spell = id;
    row.name = std::move(name);
    row.effect = effect;
    row.product = product;
    row.productCount = product ? 1 : 0;
    row.castMs = 3000;
    return row;
}

AbilityRow Ability(std::uint16_t skill, std::uint32_t spell, std::uint32_t orange, std::uint32_t yellow,
                   std::uint32_t grey, std::uint32_t acquire)
{
    AbilityRow row;
    row.skill = skill;
    row.spell = spell;
    row.minRank = orange;
    row.yellow = yellow;
    row.grey = grey;
    row.acquire = acquire;
    return row;
}

ItemFact Item(std::uint32_t id, std::string name, bool known = true)
{
    ItemFact fact;
    fact.id = id;
    fact.known = known;
    fact.name = std::move(name);
    return fact;
}

Recipes::Gather HandGather()
{
    Recipes::Gather g;
    // 1000: an elixir taught by a trainer through a wrapper spell (1001), two reagents
    g.abilities.push_back(Ability(ALCHEMY, 1000, 90, 110, 130, ACQUIRE_ON_SKILL_VALUE));
    g.spells.push_back(Spell(1000, "Elixir of Testing", Effect::Make, 9001));
    g.spells.back().reagents = {{2447, 2}, {3371, 1}};
    g.spells.back().cooldownSeconds = 30;  // WPC40: a wait of its own and one of its category
    g.spells.back().cooldownCategory = 310;
    g.spells.back().categorySeconds = 72000;
    g.trainers.push_back({100, 1001, 1000, 500, ALCHEMY, 90, 10});
    g.trainers.push_back({101, 1001, 1000, 400, ALCHEMY, 90, 10});  // a second, cheaper trainer
    // 3000: learned from an item that two vendors sell
    g.abilities.push_back(Ability(ALCHEMY, 3000, 150, 170, 190, 0));
    g.spells.push_back(Spell(3000, "Potion of Recipes", Effect::Make, 9001));
    g.spells.back().reagents = {{2447, 3}};
    g.recipeItems.push_back({6000, 3000, 2, 2000, 2, 0, 0});  // gold alone
    // WPC40: a source of each other kind: a limited stock, tokens, and a standing the item asks
    g.recipeItems.push_back({6002, 3000, 1, 2000, 1, 1, 0});
    g.recipeItems.push_back({6003, 3000, 1, 0, 0, 0, 1});
    g.recipeItems.push_back({6004, 3000, 3, 2000, 2, 0, 1, 932, 5, 9788});
    // 4000: learned from an item found in the world (no vendor)
    g.abilities.push_back(Ability(ALCHEMY, 4000, 200, 215, 230, 0));
    g.spells.push_back(Spell(4000, "Flask of Finding", Effect::Make, 9002));
    g.spells.back().reagents = {{2447, 1}, {9001, 1}};
    g.recipeItems.push_back({6001, 4000, 0, 0});
    // 5000: no source at all; 5100: learned with the skill
    g.abilities.push_back(Ability(ALCHEMY, 5000, 250, 260, 270, 0));
    g.spells.push_back(Spell(5000, "Orphan Brew", Effect::Make, 9003));
    g.abilities.push_back(Ability(ALCHEMY, 5100, 1, 1, 1, ACQUIRE_ON_SKILL_LEARN));
    g.spells.push_back(Spell(5100, "Basic Know-how", Effect::Other));
    // 2000: blacksmithing, with a tool and a station
    g.abilities.push_back(Ability(BLACKSMITHING, 2000, 1, 20, 40, ACQUIRE_ON_SKILL_VALUE));
    g.spells.push_back(Spell(2000, "Copper Rod", Effect::Make, 9004));
    g.spells.back().reagents = {{2840, 1}};
    g.spells.back().tools = {5956};
    g.spells.back().focus = 3;
    g.spells.back().toolCategories = {14};
    g.trainers.push_back({102, 2000, 2000, 10, BLACKSMITHING, 1, 1});
    // WR.27: 7000 taught only to a learner with the specialisation 7100 (a profession spell, no rank); 7200 listed by
    // a cheap trainer that asks for 7100 and a dearer one that asks for nothing; 7300 behind a rank spell (3101, the
    // ladder's: not listed)
    g.abilities.push_back(Ability(ALCHEMY, 7100, 1, 1, 1, 0));
    g.spells.push_back(Spell(7100, "Elixir Specialist", Effect::Other));
    g.abilities.push_back(Ability(ALCHEMY, 7000, 100, 120, 140, 0));
    g.spells.push_back(Spell(7000, "Specialist Elixir", Effect::Make, 9005));
    g.spells.back().reagents = {{2447, 1}};
    g.trainers.push_back({104, 7000, 7000, 300, ALCHEMY, 100, 10, {7100, 0, 0}});
    g.abilities.push_back(Ability(ALCHEMY, 7200, 100, 120, 140, 0));
    g.spells.push_back(Spell(7200, "Either Elixir", Effect::Make, 9006));
    g.spells.back().reagents = {{2447, 1}};
    g.trainers.push_back({105, 7200, 7200, 100, ALCHEMY, 100, 10, {0, 7100, 0}});
    g.trainers.push_back({106, 7200, 7200, 200, ALCHEMY, 100, 10});
    g.abilities.push_back(Ability(ALCHEMY, 7300, 100, 120, 140, 0));
    g.spells.push_back(Spell(7300, "Ranked Elixir", Effect::Make, 9007));
    g.spells.back().reagents = {{2447, 1}};
    g.trainers.push_back({107, 7300, 7300, 50, ALCHEMY, 100, 10, {3101, 0, 0}});
    // EC63: 5100 stands for a research spell (no product); 5000 is found from 250, 5999 is no recipe of the index; the
    // pool of a recipe with a product (a transmute's chance) is its chanceFinds, one of a spell off the lines is not
    // read
    g.discoveries = {{5100, 5000, 250}, {5100, 5999, 300}, {1000, 5000, 0, 30.0f}, {61756, 5000, 0}};
    // The alchemy rank ladder, two rungs through a wrapper
    std::uint32_t const rungs[][3] = {{2259, 75, 1}, {3101, 150, 2}, {3464, 225, 3}, {11611, 300, 4}, {28596, 375, 5}};
    for (auto const& rung : rungs)
    {
        SpellRow row = Spell(rung[0], "Rank " + std::to_string(rung[2]), Effect::Other);
        row.rankSkill = ALCHEMY;
        row.rankCap = rung[1];
        row.rankStep = rung[2];
        g.spells.push_back(row);
        g.trainers.push_back({103, rung[0], rung[0], 100 * rung[2], ALCHEMY, rung[1] - 75, 5 * rung[2]});
    }
    g.processes.push_back({ProcessKind::Prospect, 2770, 755, 1, 20, 20, 2, PROSPECT_MILL_COUNT, {{774, 0.5}}});
    for (std::uint32_t const id : {2447u, 3371u, 2840u, 5956u, 9001u, 9002u, 9003u, 9004u, 6000u, 6001u})
        g.items.push_back(Item(id, "item " + std::to_string(id)));
    g.items.back().stats = (std::uint64_t{1} << 5) | (std::uint64_t{1} << 45);  // a stat profile survives the dump
    return g;
}

Recipe const* Find(RecipeIndex const& index, std::uint32_t spell)
{
    for (Recipe const& recipe : index.Recipes())
        if (recipe.spell == spell)
            return &recipe;
    return nullptr;
}

void CheckThresholds(RecipeIndex const& index)
{
    Recipe const* elixir = Find(index, 1000);
    Check(elixir != nullptr, "the elixir is in the index");
    if (!elixir)
        return;
    Check(elixir->minRank == 90 && elixir->yellow == 110 && elixir->grey == 130, "orange, yellow, grey kept");
    Check(elixir->Green() == 120, "green is the middle of yellow and grey");
    Check(elixir->reagents.size() == 2 && elixir->reagents[0].item == 2447 && elixir->reagents[0].count == 2,
          "reagents and counts");
    Check(elixir->product == 9001 && elixir->productCount == 1 && elixir->castMs == 3000, "product and cast time");

    Recipe const* rod = Find(index, 2000);
    Check(rod && rod->tools == std::vector<std::uint32_t>{5956} && rod->focus == 3 &&
              rod->toolCategories == std::vector<std::uint32_t>{14},
          "tool, tool category and station");
    // sorted by skill, then threshold
    Check(index.Recipes().front().skill == BLACKSMITHING, "recipes sorted by skill line");
    Check(index.Recipes()[1].spell == 5100 || index.Recipes()[1].minRank <= index.Recipes()[2].minRank,
          "recipes sorted by threshold within a skill");
}

void CheckLearned(RecipeIndex const& index)
{
    Recipe const* elixir = Find(index, 1000);
    Check(elixir && HowLearned(*elixir) == "trainer", "a trainer's recipe says trainer");
    Check(elixir && elixir->trainers == 2 && elixir->trainerCopper == 400 && elixir->trainerRank == 90 &&
              elixir->trainerLevel == 10,
          "the cheapest of two trainers, counted");
    Recipe const* potion = Find(index, 3000);
    Check(potion && HowLearned(*potion) == "item-vendor" && potion->items.size() == 4 &&
              potion->items[0].item == 6000 && potion->items[0].vendors == 2 && potion->items[0].buyCopper == 2000,
          "a recipe item that vendors sell");
    Recipe const* flask = Find(index, 4000);
    Check(flask && HowLearned(*flask) == "item-found", "a recipe item nobody sells is found");
    Recipe const* orphan = Find(index, 5000);
    Check(orphan && HowLearned(*orphan) == "none", "a recipe without a source says none");
    Recipe const* skill = Find(index, 5100);
    Check(skill && HowLearned(*skill) == "skill", "a recipe learned with the skill");
    Recipe const* rod = Find(index, 2000);
    Check(rod && HowLearned(*rod) == "trainer", "a trainer wins over the rank rule");
}

void CheckDiscoveries(RecipeIndex const& index)
{
    Recipe const* research = Find(index, 5100);
    std::size_t pools = 0;
    for (Recipe const& recipe : index.Recipes())
        pools += !recipe.discovers.empty();
    Check(research && research->discovers.size() == 2 && research->discovers[0].spell == 5000 &&
              research->discovers[0].skill == 250 && research->discovers[1].spell == 5999 && pools == 1,
          "discoveries (EC63): a research spell's pool with each recipe's skill, a locked recipe kept; no other pool");
}

// WPC40: the source's terms, the waits and a craft's chance pool, built and read back from a dump
void CheckTerms(RecipeIndex const& built, std::string const& how)
{
    Recipe const* potion = Find(built, 3000);
    bool const sources = potion && potion->items.size() == 4;
    Check(sources, how + ": the four sources");
    if (!sources)
        return;
    auto const is = [potion](std::size_t at, std::uint32_t gold, std::uint32_t limited, std::uint32_t tokens,
                             std::uint32_t faction, std::uint32_t rank)
    {
        Recipes::RecipeSource const& s = potion->items[at];
        return s.goldVendors == gold && s.goldLimited == limited && s.tokenVendors == tokens &&
               s.standingFaction == faction && s.standingRank == rank;
    };
    Check(is(0, 2, 0, 0, 0, 0) && is(1, 1, 1, 0, 0, 0) && is(2, 0, 0, 1, 0, 0) && is(3, 2, 0, 1, 932, 5) &&
              potion->items[3].vendors == 3 && potion->items[3].ability == 9788 && !potion->items[0].ability,
          how + ": gold alone, limited, tokens, standing and ability, the vendor count all of them");
    Check(built.StandingFactions() == std::vector<std::uint32_t>{932},
          how + ": the factions its items name, once each (WPC41)");
    Recipe const* elixir = Find(built, 1000);
    Check(elixir && elixir->cooldownSeconds == 30 && elixir->cooldownCategory == 310 &&
              elixir->categorySeconds == 72000 && potion->cooldownSeconds == 0,
          how + ": the waits");
    Check(elixir && elixir->discovers.empty() && elixir->chanceFinds.size() == 1 &&
              elixir->chanceFinds[0].spell == 5000 && elixir->chanceFinds[0].chance == 30.0f &&
              !elixir->discoversBySkill,
          how + ": a craft's own pool is its chance finds, not what a research reads");
}

// WPC49: a vendor's side and an item's own skill, read back and from an older dump; a group's disenchant skill
void CheckSidesAndRanks(RecipeIndex const& built)
{
    RecipeIndex world = built;
    std::string const text = world.Dump("test", "core");
    std::uint8_t const alliance = 1;
    std::uint8_t const horde = 2;
    auto const none = [](std::uint32_t) { return Recipes::NO_STANDING; };
    // the first source of the potion three times over: one side's vendor, the other's, a neutral one
    std::string const at = "6000:2:2000:2:0:0:0:0:0:";
    Check(text.find(at + "3:0") != std::string::npos, "v11 writes both sides and rank 0 by default");
    for (std::uint8_t const sides : {alliance, horde, std::uint8_t(3)})
    {
        std::string edited = text;
        edited.replace(edited.find(at + "3:0"), at.size() + 3, at + std::to_string(sides) + ":175");
        RecipeIndex back;
        std::string error;
        bool const parsed = RecipeIndex::Parse(edited, back, error);
        Check(parsed && back.Dump("test", "core") == edited, "a source's side and rank round trip: " + error);
        Recipe const* potion = parsed ? Find(back, 3000) : nullptr;
        if (!potion || potion->items.empty())
            continue;
        Recipes::RecipeSource const& source = potion->items[0];
        Check(source.rank == 175 && Recipes::CanBuyRecipe(source, alliance, none) == ((sides & alliance) != 0) &&
                  Recipes::CanBuyRecipe(source, horde, none) == ((sides & horde) != 0) &&
                  back.ShopsToSide(6000, alliance) == ((sides & alliance) != 0) && back.ShopsToSide(2447, horde),
              "a vendor serves its side alone, a neutral one both; another item is nobody's recipe");
    }
    std::string const older =
        std::regex_replace(std::regex_replace(text, std::regex("(\\d+(:\\d+){8}):\\d+:\\d+"), "$1"),
                           std::regex("(\nR\t[^\n]*)\t\\d+(?=\n)"), "$1");
    std::string ten = older;
    ten.replace(ten.find(" v11 "), 5, " v10 ");
    RecipeIndex fromTen;
    std::string error;
    bool const parsed = RecipeIndex::Parse(ten, fromTen, error);
    Recipe const* potion = parsed ? Find(fromTen, 3000) : nullptr;
    Check(potion && potion->items[0].goldSides == 3 && !potion->items[0].rank && potion->trainerSides == 3 &&
              fromTen.Dump("test", "core") == text,
          "a v10 dump reads as both sides and rank 0: " + error);

    // the groups' votes as the live items give them (disenchant ids 6, 33, 48, 32)
    auto const group = [](std::vector<std::pair<std::int32_t, std::size_t>> const& counts)
    {
        std::vector<std::int32_t> asked;
        for (auto const& [skill, count] : counts)
            asked.insert(asked.end(), count, skill);
        return asked;
    };
    auto const of = [](std::vector<std::int32_t> const& asked) { return Recipes::DisenchantSkill(asked).value_or(0); };
    std::vector<std::int32_t> const six = group({{0, 2}, {100, 348}});
    std::vector<std::int32_t> const thirtyTwo = group({{25, 1}, {225, 199}});
    Check(of(six) == 100 && of(group({{0, 3}, {275, 202}})) == 275 &&
              of(group({{0, 7}, {200, 364}, {225, 525}})) == 200 && of(thirtyTwo) == 225,
          "a group's disenchant skill is the lowest one 5 % of its voting items ask");
    Check(*std::min_element(six.begin(), six.end()) == 0 && *std::min_element(thirtyTwo.begin(), thirtyTwo.end()) == 25,
          "control: the lowest item would give 0 and 25");
    Check(!Recipes::DisenchantSkill(group({{0, 2}, {-1, 1}})), "a group without a vote has no skill");
}

// WPC40: the live seventeen chance rows of skill_discovery_template (spell, reqSpell, chance) on their crafts: five
// with a casting spell of their own, twelve found by any discovery craft of the skill line without a pool
void CheckChancePools()
{
    std::uint32_t const own[][2] = {{41458, 28575}, {41500, 28571}, {41501, 28572}, {41502, 28573}, {41503, 28576}};
    std::uint32_t const BY_SKILL = 17559;  // a discovery transmute without a pool
    Recipes::Gather g;
    auto const craft = [&g](std::uint32_t spell, std::uint16_t skill, bool discovery)
    {
        g.abilities.push_back(Ability(skill, spell, 300, 310, 320, 0));
        g.spells.push_back(Spell(spell, "craft " + std::to_string(spell), Effect::Make, 9001));
        g.spells.back().discovery = discovery;
    };
    for (auto const& row : own)
    {
        craft(row[1], ALCHEMY, true);
        g.discoveries.push_back({row[1], row[0], 0, 30.0f});
    }
    for (std::uint32_t spell = 28580; spell <= 28591; ++spell)
    {
        craft(spell, ALCHEMY, false);
        g.discoveries.push_back({0, spell, 0, 0.1f, ALCHEMY});
    }
    craft(BY_SKILL, ALCHEMY, true);
    craft(2000, BLACKSMITHING, true);  // another line: none of the alchemy pool
    craft(1000, ALCHEMY, false);       // no discovery mechanic

    RecipeIndex const built = RecipeIndex::Build(std::move(g));
    RecipeIndex back;
    std::string error;
    Check(RecipeIndex::Parse(built.Dump("test", "core"), back, error) &&
              back.Dump("test", "core") == built.Dump("test", "core"),
          "chance pools: the round trip is equal " + error);
    for (RecipeIndex const* index : {&built, static_cast<RecipeIndex const*>(&back)})
    {
        bool fiveLand = true;
        for (auto const& row : own)
        {
            Recipe const* recipe = Find(*index, row[1]);
            fiveLand = fiveLand && recipe && !recipe->discoversBySkill && recipe->discovers.empty() &&
                       recipe->chanceFinds.size() == 1 && recipe->chanceFinds[0].spell == row[0] &&
                       recipe->chanceFinds[0].chance == 30.0f;
        }
        Check(fiveLand, "chance pools: the five own-spell rows land on their crafts");
        Recipe const* bySkill = Find(*index, BY_SKILL);
        bool twelveLand = bySkill && bySkill->discoversBySkill && bySkill->chanceFinds.size() == 12;
        for (std::size_t i = 0; twelveLand && i < 12; ++i)
            twelveLand = bySkill->chanceFinds[i].spell == 28580 + i && bySkill->chanceFinds[i].chance == 0.1f;
        Check(twelveLand, "chance pools: the twelve skill rows land on a discovery craft without a pool");
        Recipe const* smith = Find(*index, 2000);
        Recipe const* plain = Find(*index, 1000);
        Check(smith && smith->discoversBySkill && smith->chanceFinds.empty() && plain && !plain->discoversBySkill &&
                  plain->chanceFinds.empty(),
              "chance pools: none for another skill line or a craft that does not discover");
    }
}

void CheckLadder(RecipeIndex const& index)
{
    std::vector<Rung> const ladder = index.Ladder(ALCHEMY);
    Check(ladder.size() == 5, "five rungs");
    bool ordered = true;
    for (std::size_t i = 1; i < ladder.size(); ++i)
        ordered = ordered && ladder[i - 1].cap < ladder[i].cap;
    Check(ordered, "rungs by cap");
    Check(ladder.size() == 5 && ladder[3].cap == 300 && ladder[3].copper == 400 && ladder[3].reqRank == 225 &&
              ladder[3].reqLevel == 20,
          "the 300 rung: price, skill needed, level");
    Check(index.Ladder(BLACKSMITHING).empty(), "no rungs gathered for another skill");
}

// The ranks a bot made at a level gets, as the factory takes them from the index (ApplyProfessionHistory)
StartingHistory::ProfessionHistory MadeAt(RecipeIndex const& index, std::uint32_t level)
{
    std::vector<StartingHistory::HistoryRung> rungs;
    for (Rung const& rung : index.Ladder(ALCHEMY))
        if (rung.trainers)
            rungs.push_back({rung.spell, rung.cap, rung.reqRank, rung.reqLevel});
    return StartingHistory::ProfessionAt(level, rungs);
}

// GP41: a tier-2 set locks the Master rank (28596), the elixir and its trainers' wrapper (1000, 1001) and the sold
// recipe (3000). They go with their trainer rows and recipe item; the ladder ends at 300, so a bot made at 58 or 70
// gets 300 at most. A removed vendor offer is ObjectMgr's (the module's, before the gather): a recipe item without a
// vendor stands for it and is no buy. The empty set changes nothing
void CheckLocked(RecipeIndex const& open)
{
    std::string const openDump = open.Dump("m", "c");
    Recipes::Gather same = HandGather();
    Check(!LeaveOutLocked(same, ContentLocks::LockSet{}).Any() &&
              RecipeIndex::Build(std::move(same)).Dump("m", "c") == openDump,
          "locks: the empty set changes nothing");

    ContentLocks::LockSet locks;
    locks.tier = 2;
    locks.spells = {28596, 1000, 1001, 3000};
    Recipes::Gather gather = HandGather();
    LockedLeftOut const left = LeaveOutLocked(gather, locks);
    Check(left.abilities == 2 && left.spells == 3 && left.trainers == 3 && left.recipeItems == 4,
          "locks: 2 abilities, 3 spells, 3 trainer rows and 4 recipe items left out");
    RecipeIndex const index = RecipeIndex::Build(std::move(gather));
    Check(!Find(index, 1000) && !Find(index, 3000) && Find(index, 4000) && Find(index, 2000),
          "locks: the locked recipes are gone, the others stay");
    std::vector<Rung> const ladder = index.Ladder(ALCHEMY);
    Check(ladder.size() == 4 && ladder.back().cap == 300, "locks: the ladder ends at Artisan (300)");
    Check(MadeAt(open, 70).cap == 375 && MadeAt(index, 70).cap == 300 && MadeAt(index, 70).value == 300,
          "locks: a bot made at 70 gets 300 (375 without the lock)");
    StartingHistory::ProfessionHistory const at58 = MadeAt(index, 58);
    Check(at58.cap == 300 && at58.value <= 300, "locks: a bot made at 58 has skill 300 at most");

    Recipes::Gather removed = HandGather();
    for (RecipeItemRow& row : removed.recipeItems)
        if (row.taught == 3000)
            row.vendors = 0;
    RecipeIndex const unsold = RecipeIndex::Build(std::move(removed));
    Recipe const* potion = Find(unsold, 3000);
    Check(potion && HowLearned(*potion) == "item-found", "locks: a recipe item whose offer went is no vendor buy");
}

// GP43: every gather source keeps a tier's closed places out by one rule (LockSet::PlaceOpen): the creature spawns of
// the drop world here, the gather nodes and fishing pools at their load. A closed map (571), a closed zone (530/3483)
// and the land behind the gate (map 1's box) go; Silithus north of the gate and south of the box, and an open zone of
// the same map, stay in order. The empty set keeps every spawn and opens every place
void CheckClosedPlaces()
{
    DropWorld all;
    all.spawns = {{1, 10, 3537, 571, 3578.0f, 6671.0f, 0.0f, 300}, {2, 10, 3483, 530, -300.0f, 2000.0f, 0.0f, 300},
                  {3, 10, 1377, 1, -9000.0f, 2000.0f, 0.0f, 300},  {4, 10, 1377, 1, -8000.0f, 1500.0f, 0.0f, 300},
                  {5, 10, 1377, 1, -9000.0f, 700.0f, 0.0f, 300},   {6, 10, 3519, 530, -1900.0f, 5400.0f, 0.0f, 300}};
    ContentLocks::LockSet const none;
    DropWorld same = all;
    bool allOpen = true;
    for (DropSpawn const& spawn : all.spawns)
        allOpen = allOpen && none.PlaceOpen(spawn.mapId, spawn.zone, spawn.x, spawn.y);
    Check(LeaveOutClosed(same, none) == 0 && same.spawns.size() == all.spawns.size() && allOpen,
          "closed places: the empty set keeps every spawn and opens every place");

    ContentLocks::LockSet locks;
    locks.tier = 6;
    locks.maps.insert(571);
    locks.CloseZone(530, 3483);
    locks.areas.push_back({1, -9800.0f, -8130.0f, 1000.0f, 2600.0f});
    DropWorld world = all;
    std::size_t const left = LeaveOutClosed(world, locks);
    std::vector<std::uint32_t> kept;
    for (DropSpawn const& spawn : world.spawns)
        kept.push_back(spawn.spawnId);
    Check(left == 3 && kept == std::vector<std::uint32_t>{4, 5, 6},
          "closed places: the closed map's, zone's and area's spawns go, the rest stays in order");
    bool rule = true;
    for (DropSpawn const& spawn : all.spawns)
        rule = rule && locks.PlaceOpen(spawn.mapId, spawn.zone, spawn.x, spawn.y) == (spawn.spawnId >= 4);
    Check(rule, "closed places: a gather node or fishing pool at the same places is open exactly where a spawn stays");
}

void CheckMadeBy(RecipeIndex const& index)
{
    std::vector<std::size_t> const& made = index.MadeBy(9001);
    Check(made.size() == 2, "two recipes make the item");
    Check(index.MadeBy(1).empty(), "an item nothing makes");
    for (std::size_t const at : made)
        Check(index.Recipes()[at].product == 9001, "MadeBy points at recipes that make it");
    // the graph checks WR3b runs on the dump
    for (Recipe const& recipe : index.Recipes())
        for (ItemCount const& reagent : recipe.reagents)
        {
            Check(reagent.item != recipe.product, "no recipe is its own input (" + recipe.name + ")");
            ItemFact const* fact = index.Item(reagent.item);
            Check(fact && fact->known, "every reagent is a known item (" + recipe.name + ")");
        }
}

void CheckLoot()
{
    LootTable table;
    table[1] = {{10, 0, 50.0f, 0, 1, 3},                           // 0.5 x 2 average
                {11, 0, 0.0f, 1, 1, 1},                            // a group of two zero-chance items: half each
                {12, 0, 0.0f, 1, 1, 1},  {13, 0, 30.0f, 2, 2, 2},  // an explicit 30 % and the 70 % rest
                {14, 0, 0.0f, 2, 1, 1},  {0, 2, 25.0f, 0, 1, 3}};  // a quarter chance to roll template 2 three times
    table[2] = {{20, 0, 100.0f, 0, 2, 2}};
    auto const expected = [&](std::uint32_t item)
    {
        for (Yield const& yield : ExpectedYield(table, 1, nullptr, ServerRates{}))
            if (yield.item == item)
                return yield.expected;
        return 0.0;
    };
    auto const same = [](double a, double b) { return a > b - 1e-9 && a < b + 1e-9; };
    Check(same(expected(10), 1.0), "ungrouped chance times the average count");
    Check(same(expected(11), 0.5) && same(expected(12), 0.5), "a zero-chance group splits the roll");
    Check(same(expected(13), 0.6) && same(expected(14), 0.7), "explicit chance, then the rest to the unset item");
    Check(same(expected(20), 1.5), "a reference rolls its template max-count times at its chance");
    Check(ExpectedYield(table, 99, nullptr, ServerRates{}).empty(), "an unknown template yields nothing");

    // The server's references name templates of the reference table, not of the table the row is in
    LootTable references;
    references[2] = {{30, 0, 100.0f, 0, 1, 1}};
    double fromReference = 0.0;
    bool ownTwenty = false;
    for (Yield const& yield : ExpectedYield(table, 1, &references, ServerRates{}))
    {
        if (yield.item == 30)
            fromReference = yield.expected;
        ownTwenty = ownTwenty || yield.item == 20;
    }
    Check(same(fromReference, 0.75) && !ownTwenty, "a reference is read in the reference table");

    // At the server's rates (WR29): an ungrouped row's chance times its quality's rate, at most certain; a row at
    // 100 % stays one; a reference's chance times the reference rate, its runs max count x the amount (truncated); a
    // top-level group draws again while it gave an item, a group inside a reference once
    ServerRates rates;
    rates.quality[1] = 3.0f;
    rates.referenced = 2.0f;
    rates.referencedAmount = 1.5f;
    rates.groupAmount = 3.0f;
    LootTable rated;
    rated[1] = {{10, 0, 50.0f, 0, 1, 3, 1},                                // normal: 50 % x 3 capped at 100 %
                {15, 0, 20.0f, 0, 1, 1, 2},                                // uncommon: its own rate (1)
                {16, 0, 100.0f, 0, 2, 2, 1},                               // at 100 %: unchanged
                {0, 2, 25.0f, 0, 1, 3, 1},                                 // 25 % x 2, runs 3 x 1.5 = 4 (truncated)
                {11, 0, 40.0f, 1, 1, 1, 1},  {12, 0, 20.0f, 1, 1, 1, 1}};  // a group: 60 % an item, 40 % a miss
    rated[2] = {{20, 0, 100.0f, 0, 1, 1, 1}, {21, 0, 50.0f, 1, 1, 1, 1}};  // a group inside a reference: one draw
    std::map<std::uint32_t, double> at;
    for (Yield const& yield : ExpectedYield(rated, 1, nullptr, rates))
        at[yield.item] = yield.expected;
    double const draws = 1.0 + 0.6 + 0.36;  // three draws, each after one that gave an item
    Check(same(at[10], 2.0) && same(at[15], 0.2) && same(at[16], 2.0),
          "rates: a row's chance times its quality's rate, at most certain; 100 % rows unchanged");
    Check(same(at[20], 0.5 * 4.0) && same(at[21], 0.5 * 4.0 * 0.5),
          "rates: a reference at its chance times the reference rate, max count x amount runs, its group drawn once");
    Check(same(at[11], 0.4 * draws) && same(at[12], 0.2 * draws), "rates: a top-level group draws up to the amount");
    rates.referencedAmount = 0.3f;
    std::map<std::uint32_t, double> none;
    for (Yield const& yield : ExpectedYield(rated, 1, nullptr, rates))
        none[yield.item] = yield.expected;
    Check(!none.count(20), "rates: a reference whose runs truncate to none gives nothing");
    LootTable over;
    over[1] = {{30, 0, 70.0f, 1, 1, 1, 1}, {31, 0, 70.0f, 1, 1, 1, 1}, {32, 0, 0.0f, 1, 1, 1, 1}};
    std::map<std::uint32_t, double> capped;
    for (Yield const& yield : ExpectedYield(over, 1, nullptr, ServerRates{}))
        capped[yield.item] = yield.expected;
    Check(same(capped[30], 0.7) && same(capped[31], 0.3) && !capped.count(32),
          "a group's explicit chances in order, each at most what the earlier left; the zero-chance row gets the rest");
}

// The economy reference's loot cases (WR29): the world database's rows of each case (2026-11-25; Entry: Item,
// Reference, Chance, GroupId, MinCount, MaxCount, the item's quality) at stock rates and at ours, against the case's
// fixed values
void CheckEconomyLoot()
{
    using EconomyCases::At;
    LootTable nodes;  // gameobject_loot_template: Peacebloom 1618 and Copper Vein 1731
    nodes[1415] = {{2447, 0, 100.0f, 0, 1, 3, 1}};
    nodes[1502] = {{774, 0, 5.0f, 1, 1, 1, 2},
                   {818, 0, 5.0f, 1, 1, 1, 2},
                   {1210, 0, 5.0f, 1, 1, 1, 2},
                   {2770, 0, 100.0f, 0, 1, 4, 1},
                   {2835, 0, 50.0f, 0, 1, 6, 1}};
    LootTable skinning;
    skinning[100002] = {{2318, 0, 40.0f, 1, 1, 1, 1}, {2934, 0, 60.0f, 1, 1, 1, 1}};
    LootTable disenchant;
    disenchant[1] = {{10938, 0, 0.0f, 1, 1, 2, 2}, {10940, 0, 80.0f, 1, 1, 2, 1}};
    LootTable milling;
    milling[785] = {{11901, 11901, 100.0f, 0, 1, 1, 1}};
    milling[2447] = {{11900, 11900, 100.0f, 0, 1, 1, 1}};
    LootTable prospecting;
    prospecting[2770] = {{774, 0, 0.0f, 1, 1, 1, 2}, {818, 0, 0.0f, 1, 1, 1, 2}, {1210, 0, 10.0f, 0, 1, 1, 2}};
    LootTable references;
    references[11900] = {{39151, 0, 100.0f, 0, 2, 4, 1}};
    references[11901] = {{39334, 0, 100.0f, 0, 2, 3, 1}, {43103, 0, 25.0f, 0, 1, 3, 2}};
    auto const units = [&references](LootTable const& table, std::uint32_t entry, ServerRates const& rates)
    {
        std::map<std::uint32_t, double> out;
        for (Yield const& yield : ExpectedYield(table, entry, &references, rates))
            out[yield.item] = yield.expected;
        return out;
    };
    using Values = std::map<std::string, double>;
    std::vector<EconomyCases::Case> const cases = {
        {"gather_nodes",
         {{"Herbs per successful eligible open", "herbs", At::Both, 2.0},
          {"Ore per successful eligible open", "ores", At::Both, 5.0 / 2.0},
          {"Rough Stone base", "stone", At::Stock, 7.0 / 4.0},
          {"Rough Stone configured", "stone", At::Ours, 7.0 / 2.0},
          {"Configured mean total gems", "gems", At::Ours, 69.0 / 400.0}},
         [&](ServerRates const& rates)
         {
             std::map<std::uint32_t, double> herb = units(nodes, 1415, rates);
             std::map<std::uint32_t, double> vein = units(nodes, 1502, rates);
             return Values{{"herbs", herb[2447]},
                           {"ores", vein[2770]},
                           {"stone", vein[2835]},
                           {"gems", vein[774] + vein[818] + vein[1210]}};
         }},
        {"skinning",
         {{"Base Light Leather", "leather", At::Stock, 2.0 / 5.0},
          {"Configured Light Leather", "leather", At::Ours, 4.0 / 5.0},
          {"Configured Ruined Leather Scraps", "scraps", At::Ours, 6.0 / 5.0},
          {"Long-run leather including converted scraps", "longRun", At::Ours, 6.0 / 5.0}},
         [&](ServerRates const& rates)
         {
             constexpr double SCRAPS_PER_LEATHER = 3.0;  // the case's input (spell 2881)
             std::map<std::uint32_t, double> skin = units(skinning, 100002, rates);
             return Values{{"leather", skin[2318]},
                           {"scraps", skin[2934]},
                           {"longRun", skin[2318] + skin[2934] / SCRAPS_PER_LEATHER}};
         }},
        {"disenchant",
         {{"Base dust", "dust", At::Stock, 6.0 / 5.0},
          {"Base essence", "essence", At::Stock, 3.0 / 10.0},
          {"Configured dust", "dust", At::Ours, 12.0 / 5.0},
          {"Configured essence", "essence", At::Ours, 3.0 / 5.0},
          {"Illustrative net over NPC alternative", "net", At::Ours, 68.0}},
         [&](ServerRates const& rates)
         {
             constexpr double DUST_QUOTE = 40.0;  // the case's invented quotes and the pants' NPC sale
             constexpr double ESSENCE_QUOTE = 120.0;
             constexpr double RAW_SALE = 100.0;
             std::map<std::uint32_t, double> made = units(disenchant, 1, rates);
             return Values{{"dust", made[10940]},
                           {"essence", made[10938]},
                           {"net", made[10940] * DUST_QUOTE + made[10938] * ESSENCE_QUOTE - RAW_SALE}};
         }},
        {"peacebloom_mill",
         {{"Base pigment mean", "pigments", At::Stock, 3.0},
          {"Configured pigment mean", "pigments", At::Ours, 6.0},
          {"Long-run herb budget per pigment", "herbsPerPigment", At::Ours, 5.0 / 6.0}},
         [&](ServerRates const& rates)
         {
             double const pigments = units(milling, 2447, rates)[39151];
             return Values{{"pigments", pigments}, {"herbsPerPigment", PROSPECT_MILL_COUNT / pigments}};
         }},
        {"mageroyal_mill",
         {{"Base common", "common", At::Stock, 5.0 / 2.0},
          {"Base rare", "rare", At::Stock, 1.0 / 2.0},
          {"Configured common", "common", At::Ours, 5.0},
          {"Configured rare", "rare", At::Ours, 2.0}},
         [&](ServerRates const& rates)
         {
             std::map<std::uint32_t, double> made = units(milling, 785, rates);
             return Values{{"common", made[39334]}, {"rare", made[43103]}};
         }},
        {"copper_prospect",
         {{"Base mean Malachite", "malachite", At::Stock, 1.0 / 2.0},
          {"Configured mean Malachite", "malachite", At::Ours, 1.0},
          {"Configured mean Tigerseye", "tigerseye", At::Ours, 1.0},
          {"Configured expected total", "total", At::Ours, 11.0 / 5.0},
          {"Base expected total", "total", At::Stock, 11.0 / 10.0}},
         [&](ServerRates const& rates)
         {
             std::map<std::uint32_t, double> made = units(prospecting, 2770, rates);
             return Values{
                 {"malachite", made[774]}, {"tigerseye", made[818]}, {"total", made[774] + made[818] + made[1210]}};
         }},
    };
    EconomyCases::Run(cases, Check);
    // A second control: the old shortcut, the stock yield times two, misses where the rates act per branch
    ServerRates const stock;
    Check(!EconomyCases::Same(2.0 * units(milling, 785, stock)[43103], 2.0) &&
              !EconomyCases::Same(2.0 * units(nodes, 1502, stock)[2770], 5.0 / 2.0),
          "control: the stock yield times two misses the configured rare pigment and the vein's ore");
}

// The rates the yields are at go into the dump's header and come back (v7); a dump without them reads as stock
void CheckRates(RecipeIndex const& hand)
{
    RecipeIndex index = hand;
    Check(index.Rates() == ServerRates{}, "an index without the server's rates has the stock values");
    ServerRates const ours = EconomyCases::Ours();
    index.SetRates(ours);
    std::string const text = index.Dump("test", "core");
    Check(text.find("\n# rates " + RatesText(ours) + "\n") != std::string::npos &&
              RatesText(ours).find("gain.crafting=2 gain.gathering=2 chance=1000/750/250/0") == 0,
          "the dump's header carries the rates");
    RecipeIndex back;
    std::string error;
    Check(RecipeIndex::Parse(text, back, error) && back.Rates() == ours, "the rates come back from the dump: " + error);
    ServerRates lucky = ours;
    lucky.discovery = 3.0f;
    ServerRates parsedLucky;
    std::string const words = RatesText(lucky);
    Check(ParseRates(words, parsedLucky) && parsedLucky == lucky && !(lucky == ours) &&
              ParseRates(words.substr(0, words.find(" discovery=")), parsedLucky) && parsedLucky.discovery == 1.0f,
          "WPC2: the discovery rate comes back; a dump without it reads as one");
    std::string bad = text;
    bad.replace(bad.find("gain.crafting=2"), 15, "gain.crafting=x");
    Check(!RecipeIndex::Parse(bad, back, error), "a malformed rates line is refused");
    ServerRates parsed;
    Check(!ParseRates("gain.crafting=2", parsed), "a rates line without every word is refused");
}

// WPC35: the derived scroll rows. The vellum tier rule (Spell::CheckCast): a vellum of the spell's subclass whose level
// is at least the spell's BaseLevel, the lowest such tier; a spell that takes no vellum (no item class, or a level
// above every vellum) gives no row. The rows are made by Finish, never dumped, and a copy of the recipes does not
// double them. Control: a rule that ignores the level puts a level-35 enchant on the tier-I vellum
void CheckScrolls()
{
    constexpr std::uint32_t VELLUM = 38682;
    constexpr std::uint32_t VELLUM_II = 37602;
    constexpr std::uint32_t VELLUM_III = 43145;
    constexpr std::uint32_t WEAPON_VELLUM = 39349;
    auto const vellum = [](std::uint32_t id, std::uint32_t subClass, std::uint32_t level)
    {
        ItemFact item;
        item.id = id;
        item.known = true;
        item.itemClass = ITEM_CLASS_TRADE_GOODS;
        item.subClass = subClass;
        item.itemLevel = level;
        return item;
    };
    std::vector<ItemFact> const items = {vellum(VELLUM, VELLUM_ARMOR, 1), vellum(VELLUM_II, VELLUM_ARMOR, 40),
                                         vellum(VELLUM_III, VELLUM_ARMOR, 65), vellum(WEAPON_VELLUM, VELLUM_WEAPON, 1)};
    auto const enchant = [](std::uint32_t spell, std::uint32_t vellumClass, std::uint32_t level)
    {
        Recipe recipe;
        recipe.skill = 333;
        recipe.spell = spell;
        recipe.name = "enchant " + std::to_string(spell);
        recipe.effect = Effect::Enchant;
        recipe.reagents = {{10940, 1}};
        recipe.scroll = 40000 + spell;
        recipe.vellumClass = vellumClass;
        recipe.vellumLevel = level;
        return recipe;
    };
    std::vector<Recipe> const recipes = {enchant(1, VELLUM_ARMOR, 0),
                                         enchant(2, VELLUM_ARMOR, 35),
                                         enchant(3, VELLUM_ARMOR, 60),
                                         enchant(4, VELLUM_WEAPON, 0),
                                         enchant(5, 0, 0),
                                         enchant(6, VELLUM_ARMOR, 70)};
    Check(VellumFor(recipes[0], items) == VELLUM && VellumFor(recipes[1], items) == VELLUM_II &&
              VellumFor(recipes[2], items) == VELLUM_III && VellumFor(recipes[3], items) == WEAPON_VELLUM,
          "vellum tier: the lowest tier at or above the spell's level, of its subclass");
    Check(!VellumFor(recipes[4], items) && !VellumFor(recipes[5], items),
          "vellum tier: a spell of no vellum class, or above every vellum, takes none");
    std::uint32_t naive = 0;  // the lowest vellum of the subclass, its level ignored
    for (ItemFact const& item : items)
        if (item.subClass == VELLUM_ARMOR && (!naive || item.itemLevel < 2))
            naive = item.id;
    Check(naive != VellumFor(recipes[1], items),
          "control level_ignored: a level-35 enchant on the tier-I vellum (caught)");

    RecipeIndex const index = RecipeIndex::FromRecords(recipes, {}, {}, items);
    std::size_t scrolls = 0;
    for (Recipe const& recipe : index.Recipes())
        scrolls += IsScrollKey(recipe.spell);
    Recipe const* second = index.ScrollOf(2);
    Check(scrolls == 4 && second && second->product == 40002 && second->vellum == VELLUM_II &&
              second->reagents.size() == 2 && second->reagents.back().item == VELLUM_II && !index.ScrollOf(5) &&
              index.RecipeOf(2) && index.RecipeOf(2)->effect == Effect::Enchant && index.MadeBy(40002).size() == 1,
          "scroll rows: four of six enchants, keyed apart from their gear rows, made by the index");
    RecipeIndex const copy = RecipeIndex::FromRecords(index.Recipes(), {}, {}, items);
    Check(copy.Recipes().size() == index.Recipes().size() && copy.Records() == index.Records() &&
              index.Records() == recipes.size() + items.size(),
          "scroll rows: no record, and a copy of the recipes does not double them");
    std::string const text = index.Dump("test", "core");
    RecipeIndex back;
    std::string error;
    Check(text.find("\t" + std::to_string(ScrollKey(2)) + "\t") == std::string::npos &&
              RecipeIndex::Parse(text, back, error) && back.Dump("test", "core") == text && back.ScrollOf(2) &&
              back.ScrollOf(2)->vellum == VELLUM_II,
          "scroll rows: not dumped; the enchant's scroll, vellum class and level read back and derive them again");
}

void CheckDump(RecipeIndex const& index)
{
    std::string const text = index.Dump("test", "core");
    Check(text.rfind("# recipe-index-dump v11 module test core core records ", 0) == 0, "dump header");
    RecipeIndex back;
    std::string error;
    Check(RecipeIndex::Parse(text, back, error), "the dump parses: " + error);
    Check(back.Dump("test", "core") == text, "the dump reads back unchanged");
    Check(back.Records() == index.Records() && back.MadeBy(9001).size() == 2 && back.Ladder(ALCHEMY).size() == 5,
          "the read-back index answers the same");
    CheckTerms(index, "built");
    CheckTerms(back, "read back");

    // WPC46: a book is a record like any other
    RecipeIndex const booked =
        RecipeIndex::FromRecords({}, {}, {}, {}, {}, {}, {}, {{8000, 8001, ALCHEMY, 425, {{1000, 0, 100.0f}}}});
    std::string const bookText = booked.Dump("test", "core");
    bool const bookRead = RecipeIndex::Parse(bookText, back, error);
    Check(bookRead && back.Records() == 1 && back.Dump("test", "core") == bookText, "a book round trips: " + error);
    RecipeIndex::Parse(text, back, error);

    // A v8 dump (no waits, no pools, three numbers per source) still reads: its vendors count as gold alone
    std::string v8 =
        std::regex_replace(text, std::regex("(\\d+:\\d+:\\d+):\\d+:\\d+:\\d+:\\d+:\\d+:\\d+:\\d+:\\d+"), "$1");
    v8 = std::regex_replace(v8, std::regex("(\nR\t[^\n]*?)(\t[^\t\n]*){7}(?=\n)"), "$1");
    v8.replace(v8.find(" v11 "), 5, " v8 ");
    RecipeIndex fromEight;
    Check(RecipeIndex::Parse(v8, fromEight, error), "a v8 dump still parses: " + error);
    Recipe const* sold = Find(fromEight, 3000);
    Check(sold && sold->items.size() == 4 && sold->items[3].goldVendors == 3 && !sold->items[3].tokenVendors &&
              !sold->items[3].standingFaction && Find(fromEight, 1000)->categorySeconds == 0 &&
              fromEight.Recipes().size() == index.Recipes().size(),
          "a v8 dump's sources count as gold alone");
    Check(back.Processes().size() == 1 && back.Processes()[0].yields.size() == 1 &&
              back.Processes()[0].consumed == PROSPECT_MILL_COUNT,
          "a processing row with its yields survives the dump");

    std::string broken = text;
    broken.erase(broken.rfind("I\t"));  // lose the last item record: the header's count no longer holds
    Check(!RecipeIndex::Parse(broken, back, error), "a dump with a missing record is refused");
    Check(!RecipeIndex::Parse("R\tx\n", back, error), "a dump without header or fields is refused");
    Recipe const* spec = Find(back, 7000);
    Check(spec && spec->trainerAbilities == std::vector<std::uint32_t>{7100}, "a trainer's abilities survive the dump");

    // An older dump (v5: no trainer abilities, no drop rows) still reads
    std::istringstream lines(text.substr(text.find('\n') + 1));
    std::string line;
    std::string body;
    std::size_t records = 0;
    while (std::getline(lines, line))
    {
        if (line.rfind("#D", 0) == 0 || line.rfind("D\t", 0) == 0)
            continue;
        if (line.rfind("R\t", 0) == 0)
            for (int column = 0; column < 11; ++column)  // v11's one, v9's six, v8's scroll and vellum, v6's abilities
                line.erase(line.rfind('\t'));
        if (!line.empty() && line[0] != '#')
            ++records;
        body += line + '\n';
    }
    std::string const older =
        "# recipe-index-dump v5 module test core core records " + std::to_string(records) + "\n" + body;
    RecipeIndex fromOlder;
    Check(RecipeIndex::Parse(older, fromOlder, error), "a v5 dump still parses: " + error);
    Check(fromOlder.Recipes().size() == index.Recipes().size() && Find(fromOlder, 7000) &&
              Find(fromOlder, 7000)->trainerAbilities.empty() && fromOlder.Drops().empty(),
          "a v5 dump reads its recipes, without abilities or drop rows");
}

// ---- WR20a: the trainer rows' abilities (WR.27) ----

using Teaches = std::function<bool(Recipe const&, std::function<bool(std::uint32_t)> const&)>;

// The rule: a recipe behind an ability is not taught to a learner without it, is with it, and a recipe a trainer
// teaches without one is taught to anyone
bool GuardHolds(RecipeIndex const& index, Teaches const& teaches)
{
    Recipe const* spec = Find(index, 7000);
    Recipe const* either = Find(index, 7200);
    Recipe const* elixir = Find(index, 1000);
    auto const knowsNothing = [](std::uint32_t) { return false; };
    auto const knowsSpecialist = [](std::uint32_t spell) { return spell == 7100; };
    return spec && either && elixir && !teaches(*spec, knowsNothing) && teaches(*spec, knowsSpecialist) &&
           teaches(*either, knowsNothing) && teaches(*elixir, knowsNothing);
}

void CheckAbilities(RecipeIndex const& index)
{
    Recipe const* spec = Find(index, 7000);
    Recipe const* either = Find(index, 7200);
    Recipe const* ranked = Find(index, 7300);
    Check(spec && spec->trainerAbilities == std::vector<std::uint32_t>{7100}, "a trainer row's specialisation is kept");
    Check(either && either->trainerAbilities.empty() && either->trainerCopper == 200 && either->trainers == 2,
          "a trainer row that asks for nothing wins over a cheaper one that asks");
    Check(ranked && ranked->trainerAbilities.empty(), "a rank spell asked for is the ladder's, not listed");
    Teaches const rule = [](Recipe const& recipe, std::function<bool(std::uint32_t)> const& knows)
    { return TrainerTeaches(recipe, knows); };
    Teaches const ignoring = [](Recipe const&, std::function<bool(std::uint32_t)> const&) { return true; };
    Check(GuardHolds(index, rule),
          "WR.27: a recipe behind an ability the learner lacks is not learnable; with it, it is");
    Check(!GuardHolds(index, ignoring), "negative control: a rule that ignores the abilities is caught");
}

// ---- WR20a: drop rows ----

constexpr std::uint32_t LINEN = 2589;
constexpr std::uint32_t LEATHER = 2318;
constexpr std::uint32_t MEAT = 769;
constexpr std::uint16_t SKINNING = 393;

DropWorld HandDropWorld()
{
    DropWorld world;
    world.creatures = {
        {800, 5, 7, false}, {801, 20, 21, true}, {802, 10, 10, false}, {803, 30, 30, false}, {804, 8, 8, false}};
    // 800: three spawns in zone 12 (nearest 30, 30, 40 yards), one in zone 40; 801 two in zone 12; 802 (friendly to
    // both sides) and 804 (a rare drop) one each; 803 has none in the open world (an instance creature)
    world.spawns = {{1, 800, 12, 0, 0.0f, 0.0f, 0.0f, 300},    {2, 800, 12, 0, 30.0f, 0.0f, 0.0f, 300},
                    {3, 800, 12, 0, 30.0f, 40.0f, 0.0f, 600},  {4, 800, 40, 1, 0.0f, 0.0f, 0.0f, 120},
                    {5, 801, 12, 0, 500.0f, 0.0f, 0.0f, 900},  {6, 801, 12, 0, 500.0f, 100.0f, 0.0f, 900},
                    {7, 802, 12, 0, 100.0f, 100.0f, 0.0f, 60}, {8, 804, 12, 0, 200.0f, 200.0f, 0.0f, 60}};
    return world;
}

std::vector<DropSource> HandSources(std::uint32_t item)
{
    auto const source =
        [](DropKind kind, std::uint32_t entry, float chance, std::uint8_t minCount, std::uint8_t maxCount)
    {
        DropSource one;
        one.kind = kind;
        one.entry = entry;
        one.chance = chance;
        one.minCount = minCount;
        one.maxCount = maxCount;
        one.units = chance * (minCount + maxCount) / 2.0;  // a hand template: the chance times the mean count
        return one;
    };
    std::vector<DropSource> sources;
    if (item == LINEN)
    {
        sources.push_back(source(DropKind::Corpse, 800, 0.3f, 1, 2));
        sources.push_back(source(DropKind::Corpse, 801, 0.5f, 1, 1));
        sources.push_back(source(DropKind::Corpse, 802, 0.9f, 1, 1));
        sources.back().friendlyTo = DROP_BOTH_SIDES;
        sources.push_back(source(DropKind::Corpse, 803, 0.4f, 1, 1));
        sources.push_back(source(DropKind::Corpse, 804, 0.01f, 1, 1));
        sources.push_back(source(DropKind::Corpse, 805, 0.5f, 1, 1));
        sources.back().units = 0.0;  // the source index lists it, its template gives none at the rates
    }
    else if (item == LEATHER)
    {
        sources.push_back(source(DropKind::Skin, 800, 1.0f, 1, 1));
        sources.back().skill = SKINNING;
        sources.back().friendlyTo = 1;  // friendly to one side: kept, the side is the reader's filter
    }
    else if (item == MEAT)
    {
        sources.push_back(source(DropKind::Corpse, 800, 0.5f, 1, 1));
        sources.back().questOnly = true;
    }
    return sources;
}

bool Near(double a, double b) { return a > b - 0.01 && a < b + 0.01; }

DropRow const* RowOf(std::vector<DropRow> const& rows, std::uint32_t item, std::uint32_t zone, std::uint32_t entry)
{
    for (DropRow const& row : rows)
        if (row.item == item && row.zone == zone && row.entry == entry)
            return &row;
    return nullptr;
}

void CheckDrops(RecipeIndex const& hand)
{
    DropWorld const world = HandDropWorld();
    DropBuild const built = BuildDrops({LINEN, LEATHER, MEAT, LINEN}, HandSources, world, 0.02f);
    std::cout << "drop rows: " << built.rows.size() << " rows, " << built.spawns.size() << " spawns; left out "
              << built.counts.underFloor << " under the floor, " << built.counts.questOnly << " quest-only, "
              << built.counts.bothSides << " both sides, " << built.counts.noOpenSpawn << " without open spawn\n";
    Check(built.rows.size() == 5, "linen from 800 in two zones and 801, leather skinned from 800 in two zones");
    DropRow const* boars = RowOf(built.rows, LINEN, 12, 800);
    Check(boars && boars->spawns == 3 && Near(boars->spacing, 100.0 / 3.0) && boars->respawnSecs == 400 &&
              Near(boars->perKill, 0.45) && boars->minLevel == 5 && boars->maxLevel == 7 && boars->eliteShare == 0.0f &&
              boars->kind == DropKind::Corpse && boars->skill == 0,
          "a corpse row: spawns, mean nearest spacing, mean respawn, chance x mean count, levels");
    DropRow const* lone = RowOf(built.rows, LINEN, 40, 800);
    Check(lone && lone->spawns == 1 && lone->spacing == LONE_SPAWN_YARDS, "a lone spawn takes the lone spacing");
    DropRow const* elites = RowOf(built.rows, LINEN, 12, 801);
    Check(elites && elites->eliteShare == 1.0f && Near(elites->perKill, 0.5), "an elite kind's row");
    DropRow const* skin = RowOf(built.rows, LEATHER, 12, 800);
    Check(skin && skin->kind == DropKind::Skin && skin->skill == SKINNING && skin->friendlyTo == 1,
          "a skin row carries its skill line and the side it is friendly to");
    Check(!RowOf(built.rows, LINEN, 12, 802) && !RowOf(built.rows, LINEN, 12, 803) &&
              !RowOf(built.rows, LINEN, 12, 804) && !RowOf(built.rows, MEAT, 12, 800),
          "left out: friendly to both sides, no open-world spawn, under the floor, quest-only");
    Check(!RowOf(built.rows, LINEN, 12, 805), "left out: a source whose template gives no units at the rates");
    Check(built.counts.underFloor == 2 && built.counts.questOnly == 1 && built.counts.bothSides == 1 &&
              built.counts.noOpenSpawn == 1 && built.counts.items == 2 && built.counts.creatures == 2 &&
              built.counts.zones == 2,
          "the counts of what was kept and left out");
    Check(built.spawns.size() == 6, "the spawns of the rows' kinds are kept, no other");
    DropBuild const floorless = BuildDrops({LINEN}, HandSources, world, 0.0f);
    Check(RowOf(floorless.rows, LINEN, 12, 804) != nullptr,
          "control: without the floor the rare source is a row (the floor check can fail)");

    RecipeIndex index = hand;
    index.SetDrops(built.rows, built.spawns);
    Check(index.DropsOf(LINEN).size() == 3 && index.DropsOf(LEATHER).size() == 2 && index.DropsOf(MEAT).empty(),
          "DropsOf by item");
    std::span<DropSpawn const> const at = index.DropSpawnsOf(12, 800);
    Check(at.size() == 3 && at[0].spawnId == 1 && at[2].spawnId == 3, "a kind's spawn points in a zone, by spawn id");
    Check(index.DropSpawnsOf(12, 802).empty(), "no spawn table entry for a kind without a row");

    std::string const text = index.Dump("test", "core");
    RecipeIndex back;
    std::string error;
    Check(RecipeIndex::Parse(text, back, error), "a dump with drop rows parses: " + error);
    Check(back.Dump("test", "core") == text, "the drop rows read back unchanged");
    Check(back.Drops().size() == 5 && back.DropsOf(LINEN).size() == 3 && back.DropSpawns().empty(),
          "the read-back rows answer the same; their spawns are not in the dump");
    std::string broken = text;
    broken.erase(broken.rfind("D\t"));
    Check(!RecipeIndex::Parse(broken, back, error), "control: a dump that lost a drop row is refused");
}

// ---- WR3b: the dumped fixture ----

bool ReadFile(std::string const& path, std::string& text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}

// ---- WPC7a: quests, specialisations, extra items ----

// The sixteen specialisations as the core's stores give them: abilities a trainer row asks for (blacksmiths,
// leatherworkers, engineers) or an extra item needs (alchemists, tailors)
Recipes::Gather QuestGatherOf(std::vector<QuestSource> quests)
{
    Recipes::Gather g;
    std::uint32_t recipe = 100000;
    auto const add = [&g, &recipe](std::uint16_t skill, std::uint32_t spell, std::string name, bool extra)
    {
        g.abilities.push_back(Ability(skill, spell, 1, 1, 1, 0));
        g.spells.push_back(Spell(spell, std::move(name), Effect::Other));
        ++recipe;
        g.abilities.push_back(Ability(skill, recipe, 1, 1, 1, 0));
        g.spells.push_back(Spell(recipe, "Work", Effect::Make, recipe));
        if (extra)
            g.extras.push_back({recipe, spell, 14.5f, 4});
        else
            g.trainers.push_back({1, recipe, recipe, 1, skill, 1, 1, {spell, 0, 0}});
    };
    add(164, 9788, "Armorsmith", false);
    add(164, 9787, "Weaponsmith", false);
    add(164, 17040, "Master Hammersmith", false);
    add(164, 17041, "Master Axesmith", false);
    add(164, 17039, "Master Swordsmith", false);
    add(165, 10656, "Dragonscale Leatherworking", false);
    add(165, 10658, "Elemental Leatherworking", false);
    add(165, 10660, "Tribal Leatherworking", false);
    add(202, 20222, "Goblin Engineer", false);
    add(202, 20219, "Gnomish Engineer", false);
    add(171, 28672, "Transmutation Master", true);
    add(171, 28677, "Elixir Master", true);
    add(171, 28675, "Potion Master", true);
    add(197, 26797, "Spellfire Tailoring", true);
    add(197, 26798, "Mooncloth Tailoring", true);
    add(197, 26801, "Shadoweave Tailoring", true);
    g.quests = std::move(quests);
    return g;
}

// The open quests that teach a spell to a side
std::vector<std::uint32_t> Teaching(RecipeIndex const& index, std::uint32_t spell, std::uint8_t side)
{
    std::vector<std::uint32_t> quests;
    for (std::size_t const at : index.QuestsTeaching(spell))
        if (index.Quests()[at].sides & side)
            quests.push_back(index.Quests()[at].quest);
    return quests;
}

void CheckQuests(std::string const& root)
{
    using Ids = std::vector<std::uint32_t>;
    std::string text;
    Check(ReadFile(root + "/tests/fixtures/profession-quests.tsv", text), "the profession quests' fixture is readable");
    std::vector<QuestSource> const rows = ProfessionQuestRows::Rows(text);
    Check(rows.size() > 30, "the fixture has the thirty quests");
    RecipeIndex const index = RecipeIndex::Build(QuestGatherOf(rows));
    std::cout << index.QuestSummary() << '\n';

    // WPC7d: the core names an earlier quest twice where both ends of the link say it (3639 in the live dump)
    std::vector<QuestSource> doubled = rows;
    for (QuestSource& row : doubled)
        row.before.insert(row.before.end(), row.before.begin(), row.before.end());
    RecipeIndex const deduped = RecipeIndex::Build(QuestGatherOf(doubled));
    for (QuestSource const& row : rows)
        Check(deduped.QuestOf(row.quest) && deduped.QuestOf(row.quest)->before == index.QuestOf(row.quest)->before,
              "quest " + std::to_string(row.quest) + " names each earlier quest once");

    // Thirteen specialisations: eleven with their quest on each side, two by a dungeon quest alone
    struct Way
    {
        std::uint32_t spell;
        Ids alliance;
        Ids horde;
    };
    std::vector<Way> const ways = {
        {9788, {5283}, {5301}},    {9787, {5284}, {5302}},    {10656, {5141}, {5145}},   {10658, {5144}, {5146}},
        {10660, {5143}, {5148}},   {20222, {3639}, {3639}},   {20219, {3641}, {3643}},   {26797, {10832}, {10832}},
        {26798, {10831}, {10831}}, {26801, {10833}, {10833}}, {28672, {10899}, {10899}},
    };
    for (Way const& way : ways)
        Check(Teaching(index, way.spell, SIDE_ALLIANCE) == way.alliance &&
                  Teaching(index, way.spell, SIDE_HORDE) == way.horde,
              "specialisation " + std::to_string(way.spell) + " has its quest on each side");
    for (auto const& [spell, quest] : {std::pair{28675u, 10897u}, std::pair{28677u, 10902u}})
        Check(index.QuestsTeaching(spell).empty() && index.QuestOf(quest) &&
                  index.QuestOf(quest)->out == QuestOut::Dungeon,
              "specialisation " + std::to_string(spell) + " is left out: its quest is a dungeon's");
    std::string const summary = index.QuestSummary();
    for (char const* named :
         {"Potion Master 28675 (dungeon)", "Elixir Master 28677 (dungeon)", "Master Hammersmith 17040 (no quest)",
          "Master Axesmith 17041 (no quest)", "Master Swordsmith 17039 (no quest)"})
        Check(summary.find(named) != std::string::npos, std::string("the summary names ") + named);
    Check(summary.find("; 16 specialisations, 6 recipes with extra items") != std::string::npos,
          "the summary counts the specialisations and the extra items");

    // The exclusions are the game's, both ways, and only the weapon masters have a parent
    std::map<std::uint32_t, std::set<std::uint32_t>> const excluded = {
        {9788, {9787}},          {9787, {9788}},          {17040, {17041, 17039}}, {17041, {17040, 17039}},
        {17039, {17040, 17041}}, {10656, {10658, 10660}}, {10658, {10656, 10660}}, {10660, {10656, 10658}},
        {20222, {20219}},        {20219, {20222}},        {28672, {28677, 28675}}, {28677, {28672, 28675}},
        {28675, {28672, 28677}}, {26797, {26798, 26801}}, {26798, {26797, 26801}}, {26801, {26797, 26798}}};
    Check(index.Specialisations().size() == 16, "sixteen specialisations from the trainer rows and the extra items");
    for (auto const& [spell, others] : excluded)
    {
        Specialisation const* const found = index.SpecialisationOf(spell);
        bool const master = spell == 17039 || spell == 17040 || spell == 17041;
        Check(found && std::set<std::uint32_t>(found->excludes.begin(), found->excludes.end()) == others &&
                  found->parent == (master ? 9787u : 0u),
              "specialisation " + std::to_string(spell) + " excludes its set and has its parent");
    }

    // A quest's sides are its whole chain's: 3643 allows every race, its deliveries are the Horde's. The control
    // without the earlier quests gives it to both sides
    QuestSource const* const gnomish = index.QuestOf(3643);
    Check(gnomish && !gnomish->races && gnomish->sides == SIDE_HORDE && index.QuestOf(3641)->sides == SIDE_ALLIANCE,
          "3641 is the Alliance's and 3643 the Horde's");
    std::vector<QuestSource> loose = rows;
    for (QuestSource& row : loose)
        row.before.clear();
    FinishQuests(loose);
    Check(std::find_if(loose.begin(), loose.end(), [](QuestSource const& row) { return row.quest == 3643; })->sides ==
              BOTH_SIDES,
          "control: without its earlier quests 3643 is open to both sides");
    // The armour smith's: a side's own two quests open 2760 to both, and it opens the six
    for (std::uint32_t const quest : {2760u, 2761u, 2762u, 2763u, 2771u, 2772u, 2773u})
        Check(index.QuestOf(quest) && index.QuestOf(quest)->sides == BOTH_SIDES,
              "quest " + std::to_string(quest) + " is open to both sides");
    Check(Teaching(index, 9972, SIDE_HORDE) == Ids{2773} && Teaching(index, 9945, SIDE_ALLIANCE) == Ids{2761} &&
              index.QuestOf(2761)->teaches[0].item == 7983,
          "a quest teaches by its reward spell or by a recipe item");
    QuestSource const* const armour = index.QuestOf(5283);
    Check(armour && armour->minLevel == 40 && armour->skill == 164 && armour->points == 200 &&
              armour->asks.size() == 3 && armour->asks[0].item == 7937 && armour->asks[0].count == 4 &&
              !armour->asks[0].given && index.QuestOf(3633)->asks[0].given,
          "a quest's skill, level and hand-ins; a delivery's item is given");
    Check(index.ExtraOf(100011) && index.ExtraOf(100011)->specialisation == 28672 && index.ExtraOf(100011)->most == 4 &&
              !index.ExtraOf(9972),
          "extra items by recipe");

    // The dump keeps all of it, and one without these rows still reads
    std::string const dump = index.Dump("m", "c");
    RecipeIndex back;
    std::string error;
    Check(RecipeIndex::Parse(dump, back, error) && back.Dump("m", "c") == dump &&
              Teaching(back, 20219, SIDE_HORDE) == Ids{3643} && back.SpecialisationOf(17040)->parent == 9787 &&
              back.ExtraOf(100011)->chance == 14.5f,
          "quests, specialisations and extra items survive the dump: " + error);

    // The dungeon marks of the quest index, set later: the quest goes, and what only it opened has no way. Set again,
    // nothing changes
    RecipeIndex marked = index;
    marked.LeaveOutDungeonQuests([](std::uint32_t quest) { return quest == 2760 || quest == 5141; });
    Check(marked.QuestOf(5141)->out == QuestOut::DungeonObjective && Teaching(marked, 10656, SIDE_ALLIANCE).empty() &&
              Teaching(marked, 10656, SIDE_HORDE) == Ids{5145},
          "a quest worked in a dungeon teaches no more");
    Check(marked.QuestOf(2773)->out == QuestOut::NoWay && marked.QuestsTeaching(9972).empty() &&
              Teaching(marked, 9957, SIDE_HORDE) == Ids{2756},
          "the quests behind it have no way, the ones before it stay");
    std::string const once = marked.Dump("m", "c");
    marked.LeaveOutDungeonQuests([](std::uint32_t) { return false; });
    Check(marked.Dump("m", "c") == once, "the dungeon marks hold when the rows are worked again");

    // The rules on hand rows: a circle, a missing earlier quest, a group that must be done whole, a daily before
    auto const row = [](std::uint32_t quest, std::uint32_t races, std::int32_t group, std::vector<std::int32_t> before)
    {
        QuestSource made;
        made.quest = quest;
        made.races = races;
        made.group = group;
        made.before = std::move(before);
        made.teaches = {{quest * 10, 0, false}};
        return made;
    };
    std::vector<QuestSource> hand = {row(1, 0, 0, {2}),  row(2, 0, 0, {1}),    row(3, 0, 0, {99}),
                                     row(4, 0, -4, {}),  row(5, 1101, -4, {}), row(6, 0, 0, {4}),
                                     row(7, 0, 0, {-4}), row(8, 0, 0, {}),     row(9, 0, 0, {8})};
    hand[7].out = QuestOut::Daily;
    FinishQuests(hand);
    Check(hand[0].out == QuestOut::NoWay && hand[1].out == QuestOut::NoWay && hand[2].out == QuestOut::NoWay,
          "a circle and a missing earlier quest are no way");
    Check(hand[5].sides == SIDE_ALLIANCE && hand[6].sides == BOTH_SIDES,
          "a group that must be done whole narrows the side; one quest in the log does not");
    Check(!hand[7].Open() && hand[8].Open() && hand[8].sides == BOTH_SIDES, "a daily quest may come before");
    Check(QuestOutOf({0, true, false, false, false, true}) == QuestOut::Daily &&
              QuestOutOf({0, false, true, false, false, true}) == QuestOut::Repeatable &&
              QuestOutOf({0, false, false, true, false, true}) == QuestOut::Seasonal &&
              QuestOutOf({62, false, false, false, false, true}) == QuestOut::Raid &&
              QuestOutOf({0, false, false, false, true, true}) == QuestOut::Dungeon &&
              QuestOutOf({0, false, false, false, false, false}) == QuestOut::NoStarter &&
              QuestOutOf({1, false, false, false, false, true}) == QuestOut::None,
          "each reason has its rule");

    // A tier's locked specialisation: its quest teaches nothing, its extra items go
    Recipes::Gather locked = QuestGatherOf(rows);
    ContentLocks::LockSet locks;
    locks.spells = {28672, 9788};
    LockedLeftOut const left = LeaveOutLocked(locked, locks);
    RecipeIndex const closed = RecipeIndex::Build(std::move(locked));
    Check(left.quests == 3 && left.extras == 1 && closed.QuestsTeaching(28672).empty() &&
              closed.QuestsTeaching(9788).empty() && !closed.SpecialisationOf(28672) && !closed.ExtraOf(100011) &&
              Teaching(closed, 9787, SIDE_HORDE) == Ids{5302},
          "locks: a locked specialisation's quests and extra items are left out");
}

// "A ladder to 300 taught in the old world": the rungs of cap 75, 150, 225 and 300 exist and a trainer teaches each
// (the 375 and 450 rungs are Outland's and Northrend's)
void CheckLadders(RecipeIndex const& index)
{
    for (ProfessionRules::ProfessionInfo const& profession : ProfessionRules::PROFESSIONS)
    {
        std::uint16_t const skill = static_cast<std::uint16_t>(profession.Which);
        std::string missing;
        for (std::uint32_t const cap : {75u, 150u, 225u, 300u})
        {
            bool taught = false;
            for (Rung const& rung : index.Ladder(skill))
                taught = taught || (rung.cap == cap && rung.trainers > 0);
            if (!taught)
                missing += " " + std::to_string(cap);
        }
        Check(missing.empty(), std::string(profession.Name) + " has a trained ladder to 300 (missing:" + missing + ")");
    }
}

// Recipes whose product is one of their reagents on purpose: reloading a device gives the device back. The recipe
// graph (WA) reads them as a reload, never as a source of the item
std::set<std::uint32_t> const RELOADS = {13240};  // The Mortar: Reloaded

void CheckReagents(RecipeIndex const& index)
{
    std::size_t reagents = 0;
    std::size_t unknown = 0;
    std::size_t selfInput = 0;
    for (Recipe const& recipe : index.Recipes())
        for (ItemCount const& reagent : recipe.reagents)
        {
            ++reagents;
            ItemFact const* fact = index.Item(reagent.item);
            if (!fact || !fact->known)
            {
                ++unknown;
                std::cout << "unknown reagent " << reagent.item << " of " << recipe.spell << ' ' << recipe.name << '\n';
            }
            if (reagent.item == recipe.product && recipe.product && !RELOADS.count(recipe.spell))
            {
                ++selfInput;
                std::cout << "own input: " << recipe.spell << ' ' << recipe.name << '\n';
            }
        }
    std::cout << "reagents: " << reagents << " in " << index.Recipes().size() << " recipes, " << unknown << " unknown, "
              << selfInput << " own inputs (reloads excepted: " << RELOADS.size() << ")\n";
    Check(reagents > 1000, "the dump has the reagents of the real recipes");
    Check(unknown == 0, "every reagent is a known item");
    Check(selfInput == 0, "no recipe is its own input (reloads excepted)");
}

// ---- WR2's table of crafts by class, against what each craft makes ----
// A product the class can use: gear it wears at the band's last level, a gem or a glyph it may use, ammunition for the
// classes with bows and guns, or an item item use has a record for (it knows how to use it:
// tests/fixtures/item-use-dump.txt; the demand rules need the bot's state, so the record stands for the demand answer)

using ProfessionRules::ClassBit;

constexpr std::uint8_t CLASSES[] = {ProfessionRules::WARRIOR, ProfessionRules::PALADIN, ProfessionRules::HUNTER,
                                    ProfessionRules::ROGUE,   ProfessionRules::PRIEST,  ProfessionRules::DEATH_KNIGHT,
                                    ProfessionRules::SHAMAN,  ProfessionRules::MAGE,    ProfessionRules::WARLOCK,
                                    ProfessionRules::DRUID};

std::string ClassName(std::uint8_t cls)
{
    char const* const names[] = {"",   "warrior", "paladin", "hunter",  "rogue", "priest",
                                 "dk", "shaman",  "mage",    "warlock", "",      "druid"};
    return cls < std::size(names) ? names[cls] : "class " + std::to_string(cls);
}

constexpr std::uint32_t Classes(std::initializer_list<std::uint8_t> list)
{
    std::uint32_t mask = 0;
    for (std::uint8_t const cls : list)
        mask |= ClassBit(cls);
    return mask;
}

// Weapon subclasses (item class 2) to the classes that can learn their skill
std::uint32_t WeaponClasses(std::uint32_t subClass)
{
    using namespace ProfessionRules;
    switch (subClass)
    {
        case 0:  // axe
            return Classes({WARRIOR, PALADIN, HUNTER, ROGUE, SHAMAN, DEATH_KNIGHT});
        case 1:  // two-hand axe
            return Classes({WARRIOR, PALADIN, HUNTER, SHAMAN, DEATH_KNIGHT});
        case 2:   // bow
        case 3:   // gun
        case 16:  // thrown
        case 18:  // crossbow
            return Classes({WARRIOR, HUNTER, ROGUE});
        case 4:  // mace
            return Classes({WARRIOR, PALADIN, ROGUE, PRIEST, SHAMAN, DRUID, DEATH_KNIGHT});
        case 5:  // two-hand mace
            return Classes({WARRIOR, PALADIN, SHAMAN, DRUID, DEATH_KNIGHT});
        case 6:  // polearm
            return Classes({WARRIOR, PALADIN, HUNTER, DRUID, DEATH_KNIGHT});
        case 7:  // sword
            return Classes({WARRIOR, PALADIN, HUNTER, ROGUE, MAGE, WARLOCK, DEATH_KNIGHT});
        case 8:  // two-hand sword
            return Classes({WARRIOR, PALADIN, HUNTER, DEATH_KNIGHT});
        case 10:  // staff
            return Classes({WARRIOR, HUNTER, PRIEST, SHAMAN, MAGE, WARLOCK, DRUID});
        case 13:  // fist
            return Classes({WARRIOR, HUNTER, ROGUE, SHAMAN, DRUID});
        case 15:  // dagger
            return Classes({WARRIOR, HUNTER, ROGUE, PRIEST, SHAMAN, MAGE, WARLOCK, DRUID});
        case 19:  // wand
            return Classes({PRIEST, MAGE, WARLOCK});
        case 20:  // fishing pole
            return ALL_CLASSES;
        default:
            return 0;
    }
}

// Level bands of ten up to the cap 80; a bot of the band has skill level x 5 (WR2's grant), so the band's recipes are
// those learned at 5 x its first level up to 5 x its last level + 4 (the last band up to 450)
struct Band
{
    std::uint32_t first;
    std::uint32_t last;
};
constexpr Band BANDS[] = {{1, 9}, {10, 19}, {20, 29}, {30, 39}, {40, 49}, {50, 59}, {60, 69}, {70, 80}};
constexpr std::uint32_t DEATH_KNIGHT_START = 55;  // a death knight has no band below its start level

// The level a bot of the band counts what it will wear or use soon (WR.2): the band's first level plus the look-ahead
// (ProfessionRules::SoonLevels, the same function the skill path uses): a level-1 bot counts what it can wear at 16
std::uint32_t Reach(Band const& band) { return band.first + ProfessionRules::SoonLevels(band.first); }

// Armour (item class 4) a class wears in a band: its own armour type (hunters and shamans leather, mail from 40;
// warriors and paladins mail, plate from 40; both in the band 40-49, where they change over), shields for the shield
// classes, its relic; every class wears cloaks, rings, necks, trinkets and items held in the off hand. Shirts and
// tabards are dress, not gear: they count for nobody
bool WearsArmor(ItemFact const& item, std::uint8_t cls, Band const& band)
{
    using namespace ProfessionRules;
    std::uint32_t const bit = ClassBit(cls);
    bool const before = band.first < 50;  // the lighter type, up to the change-over band
    bool const after = band.last >= 40;   // the heavier type, from the change-over band
    if (item.inventoryType == 4 || item.inventoryType == 19)
        return false;
    switch (item.subClass)
    {
        case 0:  // neck, finger, trinket, held in the off hand
            return item.inventoryType == 2 || item.inventoryType == 11 || item.inventoryType == 12 ||
                   item.inventoryType == 23;
        case 1:  // cloth: cloaks for everybody, the rest for the cloth classes
            return item.inventoryType == 16 || (bit & Classes({PRIEST, MAGE, WARLOCK})) != 0;
        case 2:  // leather
            return (bit & Classes({ROGUE, DRUID})) != 0 || ((bit & Classes({HUNTER, SHAMAN})) != 0 && before);
        case 3:  // mail
            return ((bit & Classes({WARRIOR, PALADIN})) != 0 && before) ||
                   ((bit & Classes({HUNTER, SHAMAN})) != 0 && after);
        case 4:  // plate
            return cls == DEATH_KNIGHT || ((bit & Classes({WARRIOR, PALADIN})) != 0 && after);
        case 6:  // shield
            return (bit & Classes({WARRIOR, PALADIN, SHAMAN})) != 0;
        case 7:
            return cls == PALADIN;  // libram
        case 8:
            return cls == DRUID;  // idol
        case 9:
            return cls == SHAMAN;  // totem
        case 10:
            return cls == DEATH_KNIGHT;  // sigil
        default:
            return false;
    }
}

// An enchanter's enchant ("Enchant <slot> - <effect>") counts for a class that wears or wields its slot: bracers,
// chest, cloak, boots, gloves and weapons every class; rings every class (an enchanter enchants its own); shields the
// shield classes; two-hand weapons every class with one; staves the staff classes. Another slot word, and the other
// crafts' own add-ons (embroidery, fur lining, sockets, attachments, master's inscriptions: no "Enchant " name), do not
// count: which class wants them depends on their stat, which the index does not carry
bool EnchantFits(std::string const& name, std::uint8_t cls)
{
    using namespace ProfessionRules;
    std::string const prefix = "Enchant ";
    if (name.rfind(prefix, 0) != 0)
        return false;
    std::size_t const dash = name.find(" - ");
    std::string const slot = name.substr(prefix.size(), dash == std::string::npos ? dash : dash - prefix.size());
    std::uint32_t const bit = ClassBit(cls);
    if (slot == "Bracer" || slot == "Bracers" || slot == "Chest" || slot == "Cloak" || slot == "Boots" ||
        slot == "Gloves" || slot == "Ring" || slot == "Weapon")
        return true;
    if (slot == "Shield")
        return (bit & Classes({WARRIOR, PALADIN, SHAMAN})) != 0;
    if (slot == "2H Weapon")
        return ((WeaponClasses(1) | WeaponClasses(5) | WeaponClasses(6) | WeaponClasses(8) | WeaponClasses(10)) &
                bit) != 0;
    if (slot == "Staff")
        return (WeaponClasses(10) & bit) != 0;
    return false;
}

// An item's stat groups by the stat types of its profile (ItemModType): strength, agility, intellect (with mana),
// spirit, the physical ratings and attack power, the caster ratings and spell power (with mana regeneration), the tank
// ratings. Stamina, health, the general hit, crit and haste ratings and resilience serve every class: they define
// nothing
constexpr std::uint64_t StatBits(std::initializer_list<std::uint32_t> types)
{
    std::uint64_t bits = 0;
    for (std::uint32_t const type : types)
        bits |= std::uint64_t{1} << type;
    return bits;
}
constexpr std::uint64_t STAT_STRENGTH = StatBits({4});
constexpr std::uint64_t STAT_AGILITY = StatBits({3});
constexpr std::uint64_t STAT_INTELLECT = StatBits({0, 5});
constexpr std::uint64_t STAT_SPIRIT = StatBits({6});
constexpr std::uint64_t STAT_PHYSICAL = StatBits({16, 17, 19, 20, 28, 29, 37, 38, 39, 40, 44});
constexpr std::uint64_t STAT_CASTER = StatBits({18, 21, 30, 41, 42, 43, 45, 47});
constexpr std::uint64_t STAT_TANK = StatBits({12, 13, 14, 15, 48});
constexpr std::uint64_t STAT_DEFINING =
    STAT_STRENGTH | STAT_AGILITY | STAT_INTELLECT | STAT_SPIRIT | STAT_PHYSICAL | STAT_CASTER | STAT_TANK;

// The stat groups a class plays with in some role: warriors and death knights strength, physical and tank stats
// (warriors agility too); paladins strength, intellect, physical, caster and tank stats; hunters agility, intellect and
// physical stats; rogues strength, agility and physical stats; priests, mages and warlocks intellect, spirit and caster
// stats; shamans everything but spirit and tank stats; druids everything
std::uint64_t StatsOf(std::uint8_t cls)
{
    using namespace ProfessionRules;
    switch (cls)
    {
        case WARRIOR:
            return STAT_STRENGTH | STAT_AGILITY | STAT_PHYSICAL | STAT_TANK;
        case DEATH_KNIGHT:
            return STAT_STRENGTH | STAT_PHYSICAL | STAT_TANK;
        case PALADIN:
            return STAT_STRENGTH | STAT_INTELLECT | STAT_PHYSICAL | STAT_CASTER | STAT_TANK;
        case HUNTER:
            return STAT_AGILITY | STAT_INTELLECT | STAT_PHYSICAL;
        case ROGUE:
            return STAT_STRENGTH | STAT_AGILITY | STAT_PHYSICAL;
        case SHAMAN:
            return STAT_STRENGTH | STAT_AGILITY | STAT_INTELLECT | STAT_PHYSICAL | STAT_CASTER;
        case DRUID:
            return STAT_DEFINING;
        default:
            return STAT_INTELLECT | STAT_SPIRIT | STAT_CASTER;
    }
}

// Gear suits a class by its stats: an item without a defining stat suits whoever wears it, a statted one only a class
// that plays with one of its defining stats (a mage does not take a strength sword, a warrior no intellect cloak)
bool StatsSuit(ItemFact const& item, std::uint8_t cls)
{
    std::uint64_t const defining = item.stats & STAT_DEFINING;
    return defining == 0 || (defining & StatsOf(cls)) != 0;
}

// Item use's consumed records from its dump, the first of each item (as tests/item-demand-selftest.cpp reads them)
using Uses = std::map<std::uint32_t, ItemUse::Record>;

std::vector<ItemUse::Role> RolesOf(std::uint8_t cls)
{
    using ItemUse::Role;
    using namespace ProfessionRules;
    switch (cls)
    {
        case WARRIOR:
        case DEATH_KNIGHT:
            return {Role::Tank, Role::Melee};
        case PALADIN:
            return {Role::Tank, Role::Healer, Role::Melee};
        case HUNTER:
            return {Role::Ranged};
        case ROGUE:
            return {Role::Melee};
        case PRIEST:
            return {Role::Healer, Role::Caster};
        case SHAMAN:
            return {Role::Healer, Role::Melee, Role::Caster};
        case DRUID:
            return {Role::Tank, Role::Healer, Role::Melee, Role::Caster};
        default:
            return {Role::Caster};
    }
}

// Item use's demand answer (ItemDemandRules.h, pure) for a bot of the class at the band's last level that holds one
// unit and the craft at level x 5: the item is kept (use or keep) in some role the class plays. Coatings count only
// where the coat picker picks them, which needs the enchantment's stats; the dumps carry none, so stones and oils do
// not count here
bool Wanted(Uses const& uses, std::uint32_t entry, std::uint8_t cls, std::uint32_t level, std::uint16_t craft)
{
    auto const it = uses.find(entry);
    if (it == uses.end())
        return false;
    ItemUse::Record const& record = it->second;
    ItemUse::Classified const classified = ItemUse::Classify(record);
    ItemUse::UsableEntry held;
    held.record = 0;
    held.item.entry = record.itemEntry;
    held.kind = classified.kind;
    held.sub = classified.sub;
    held.rank = classified.rank;
    held.count = 1;
    held.consumed = record.consumed;
    held.potion = record.potion;
    held.replaceCopper = record.replaceCopper;
    held.ready = true;
    held.shape = record.shape;
    held.radiusYards = record.radiusYards;
    held.rangeYards = record.rangeYards;
    held.minRangeYards = record.minRangeYards;
    held.rangeFriendYards = record.rangeFriendYards;
    std::uint8_t const canUse = 1;
    std::uint8_t const offered = 0;
    ItemUse::DemandSkill const skill{craft, static_cast<std::uint16_t>(std::min<std::uint32_t>(5 * level, 450))};
    for (ItemUse::Role const role : RolesOf(cls))
    {
        ItemUse::DemandInput input;
        input.cls = cls;
        input.race = 1;
        input.level = static_cast<std::uint8_t>(level);
        input.role = role;
        input.classBit = ClassBit(cls);
        input.raceBit = 1u;
        input.usesMana =
            cls != ProfessionRules::WARRIOR && cls != ProfessionRules::ROGUE && cls != ProfessionRules::DEATH_KNIGHT;
        input.skills = std::span<ItemUse::DemandSkill const>(&skill, 1);
        input.earnCopperPerMinute = 1000;
        input.deathCopper = ItemUse::DeathCopper(1000, 20000);
        input.persistent = true;
        input.list = std::span<ItemUse::UsableEntry const>(&held, 1);
        input.records = std::span<ItemUse::Record const>(&record, 1);
        input.canUse = std::span<std::uint8_t const>(&canUse, 1);
        input.offered = std::span<std::uint8_t const>(&offered, 1);
        if (ItemUse::VerdictOf(ItemUse::Demand(input), entry) <= ItemUse::DemandVerdict::Keep)
            return true;
    }
    return false;
}

// A product the class can use in the band (the class check of WR3, PLAN 3.2 and WR.2): gear it wears or wields within
// the look-ahead of the band's first level (Reach), with stats that suit it (StatsSuit); an enchant on a slot it has
// (EnchantFits); gems from level 60, when every class's gear has sockets (the gem's stat is not in the index); glyphs
// of its own class; ammunition and quivers for the bow and gun users; anything else only when item use's demand answer
// wants it for the class (Wanted). Bags, trade goods, devices and mounts count for nobody: every class could use them,
// so they say nothing about whether a craft serves a class
bool Usable(RecipeIndex const& index, Recipe const& recipe, Uses const& uses, std::uint8_t cls, Band const& band)
{
    if (recipe.classMask && !(recipe.classMask & ClassBit(cls)))
        return false;
    if (recipe.effect == Effect::Enchant)
        return EnchantFits(recipe.name, cls);
    if (recipe.effect != Effect::Make)
        return false;
    ItemFact const* item = index.Item(recipe.product);
    if (!item || !item->known || item->requiredLevel > Reach(band))
        return false;
    if (item->allowableClass && item->allowableClass != 0xFFFFFFFFu && !(item->allowableClass & ClassBit(cls)))
        return false;
    switch (item->itemClass)
    {
        case 2:
            return (WeaponClasses(item->subClass) & ClassBit(cls)) != 0 && StatsSuit(*item, cls);
        case 4:
            return WearsArmor(*item, cls, band) && StatsSuit(*item, cls);
        case 3:  // gems
            return Reach(band) >= 60;
        case 16:  // glyphs: only a glyph that names its classes (the allowable class test above)
            return item->allowableClass &&
                   (item->allowableClass & ProfessionRules::ALL_CLASSES) != ProfessionRules::ALL_CLASSES;
        case 6:   // ammunition
        case 11:  // quivers and ammunition pouches
            return (WeaponClasses(2) & ClassBit(cls)) != 0;
        default:
            return Wanted(uses, item->id, cls, band.last, recipe.skill);
    }
}

// The skill a recipe is learned at: the trainer's rank, else the ability's orange, else its yellow (abilities learned
// from a recipe item mostly keep orange 1 in the data)
std::uint32_t LearnRank(Recipe const& recipe)
{
    std::uint32_t const rank = recipe.trainers ? recipe.trainerRank : recipe.minRank;
    return rank <= 1 && recipe.yellow > 1 ? recipe.yellow : rank;
}

using CraftClass = std::set<std::pair<std::uint16_t, std::uint8_t>>;

// The craft-class pairs with a band where the class has nothing to use: of WR2's table (OpenPairs), or, as the
// negative control, every craft for every class
CraftClass FailingPairs(RecipeIndex const& index, Uses const& uses, bool everyCraft, std::size_t& checked)
{
    std::map<std::uint16_t, std::vector<Recipe const*>> bySkill;
    for (Recipe const& recipe : index.Recipes())
        bySkill[recipe.skill].push_back(&recipe);
    CraftClass failing;
    checked = 0;
    for (std::uint8_t const cls : CLASSES)
    {
        std::set<ProfessionRules::Skill> crafts;
        if (everyCraft)
            for (ProfessionRules::Craft const& craft : ProfessionRules::CRAFTS)
                crafts.insert(craft.Which);
        else
            for (ProfessionRules::Pair const& pair : ProfessionRules::OpenPairs(cls))
                for (ProfessionRules::Skill const skill : {pair.First, pair.Second})
                    if (ProfessionRules::Is(skill, ProfessionRules::Kind::Craft))
                        crafts.insert(skill);  // a gatherer makes nothing: it earns
        for (ProfessionRules::Skill const craft : crafts)
        {
            std::uint16_t const skill = static_cast<std::uint16_t>(craft);
            std::string empty;
            for (Band const& band : BANDS)
            {
                if (cls == ProfessionRules::DEATH_KNIGHT && band.last < DEATH_KNIGHT_START)
                    continue;
                std::uint32_t const from = band.first == 1 ? 1 : 5 * band.first;
                std::uint32_t const to = band.last >= 80 ? 450 : 5 * band.last + 4;
                bool found = false;
                for (Recipe const* recipe : bySkill[skill])
                    if (!found && LearnRank(*recipe) >= from && LearnRank(*recipe) <= to)
                        found = Usable(index, *recipe, uses, cls, band);
                if (!found)
                    empty += " " + std::to_string(band.first) + "-" + std::to_string(band.last);
            }
            ++checked;
            if (empty.empty())
                continue;
            failing.insert({skill, cls});
            char const* const label = everyCraft ? "control" : "FAILING PAIR";
            std::cout << label << ": " << ProfessionRules::Name(craft) << " for " << ClassName(cls)
                      << ": nothing the class can use at levels" << empty << '\n';
        }
    }
    return failing;
}

void CheckCraftsByClass(RecipeIndex const& index, Uses const& uses)
{
    std::size_t checked = 0;
    CraftClass const failing = FailingPairs(index, uses, false, checked);
    std::cout << "crafts by class: " << checked << " craft-class pairs of WR2's table, " << failing.size()
              << " with an empty band\n";
    Check(checked >= 50, "every class has its crafts checked");
    Check(failing.empty(), "WR2's crafts by class: no pair of the table has an empty band (no known exception left)");

    // Negative control (the grouped review's probe): every craft for every class must fail where the class has no
    // use, so the check can fail on a table that gives a class a craft it does not serve
    std::size_t controlChecked = 0;
    CraftClass const control = FailingPairs(index, uses, true, controlChecked);
    std::cout << "negative control: " << controlChecked << " craft-class pairs (every craft for every class), "
              << control.size() << " with an empty band\n";
    std::uint16_t const blacksmithing = static_cast<std::uint16_t>(ProfessionRules::Skill::Blacksmithing);
    std::uint16_t const tailoring = static_cast<std::uint16_t>(ProfessionRules::Skill::Tailoring);
    Check(control.count({blacksmithing, ProfessionRules::MAGE}) && control.count({tailoring, ProfessionRules::WARRIOR}),
          "negative control: blacksmithing for a mage and tailoring for a warrior fail");
    Check(control.size() > failing.size(), "negative control: every craft for every class fails more pairs");
}

void CheckDumpedFixture(std::string const& root)
{
    std::string text;
    std::string error;
    RecipeIndex index;
    Check(ReadFile(root + "/tests/fixtures/recipe-index-dump.txt", text), "the dumped fixture is readable");
    Check(RecipeIndex::Parse(text, index, error), "the dumped fixture parses: " + error);
    std::string const again = index.Dump("x", "y");
    if (text.rfind("# recipe-index-dump v11", 0) == 0)  // past the header line
        Check(again.substr(again.find('\n')) == text.substr(text.find('\n')),
              "the dumped fixture reads back unchanged");
    else
    {
        RecipeIndex reread;
        Check(RecipeIndex::Parse(again, reread, error) && reread.Records() == index.Records(),
              "an older fixture reads back as v11 with the same records");
    }
    {
        // WPC35: every enchant that names a scroll gets its scroll's row, on the lowest vellum tier its level allows
        std::size_t enchants = 0;
        std::size_t scrolls = 0;
        std::size_t lowestTier = 0;
        std::size_t tierOne = 0;
        for (Recipe const& recipe : index.Recipes())
        {
            enchants += !IsScrollKey(recipe.spell) && recipe.scroll && recipe.vellumClass;
            if (!IsScrollKey(recipe.spell))
                continue;
            ++scrolls;
            ItemFact const* vellum = index.Item(recipe.vellum);
            Recipe const* gear = index.RecipeOf(CastSpell(recipe.spell));
            lowestTier += vellum && gear && vellum->itemLevel >= recipe.vellumLevel &&
                          VellumFor(*gear, index.Items()) == recipe.vellum;
            tierOne += vellum && vellum->itemLevel == 1;
        }
        Recipe const* bracer = index.ScrollOf(7418);
        Check(scrolls == enchants && lowestTier == scrolls && bracer && bracer->product == 38679 &&
                  bracer->vellum == 38682 && index.RecipeOf(7418)->effect == Effect::Enchant,
              "the fixture's enchants with a scroll each get the scroll's row on the lowest tier they take");
        std::cout << "dumped fixture: " << scrolls << " scroll rows, " << tierOne << " on the tier-I vellum\n";
        // WR20a: the live drop rows have cloth, leather and meat
        Check(!index.DropsOf(LINEN).empty() && !index.DropsOf(LEATHER).empty() && !index.DropsOf(MEAT).empty(),
              "the fixture's drop rows give linen, light leather and boar meat");
        std::size_t specialised = 0;
        for (Recipe const& recipe : index.Recipes())
            specialised += !recipe.trainerAbilities.empty();
        Check(specialised > 0, "the fixture's trainer rows ask for specialisations");
        std::cout << "dumped fixture: " << index.Drops().size() << " drop rows, " << specialised
                  << " recipes behind a trainer ability\n";
    }
    std::cout << "dumped fixture: " << text.substr(0, text.find('\n')) << '\n';
    for (ProfessionRules::ProfessionInfo const& profession : ProfessionRules::PROFESSIONS)
        std::cout << index.Summary(static_cast<std::uint16_t>(profession.Which), std::string(profession.Name)) << '\n';

    Uses uses;
    std::string useText;
    Check(ReadFile(root + "/tests/fixtures/item-use-dump.txt", useText), "the item use fixture is readable");
    std::istringstream lines(useText);
    std::string line;
    while (std::getline(lines, line))
        if (std::optional<ItemUse::DumpRow> const row = ItemUse::ParseDumpLine(line))
            if (row->record.source == ItemUse::Source::ItemSpell && row->record.consumed && row->record.itemEntry)
                uses.emplace(row->record.itemEntry, row->record);
    Check(uses.size() > 500, "item use's consumed records are read");

    CheckLadders(index);
    CheckReagents(index);
    CheckCraftsByClass(index, uses);
}
}  // namespace

int main(int argc, char** argv)
{
    std::cout << "RECIPES selftest (RecipeIndex.h)\n";
    RecipeIndex const index = RecipeIndex::Build(HandGather());
    std::cout << index.Summary(ALCHEMY, "alchemy") << '\n' << index.Summary(BLACKSMITHING, "blacksmithing") << '\n';
    Check(index.Recipes().size() == 10, "ten abilities become ten recipes");
    CheckThresholds(index);
    CheckLearned(index);
    CheckLadder(index);
    CheckDiscoveries(index);
    CheckChancePools();
    CheckMadeBy(index);
    CheckLoot();
    CheckEconomyLoot();
    CheckRates(index);
    CheckDump(index);
    CheckSidesAndRanks(index);
    CheckAbilities(index);
    CheckDrops(index);
    CheckLocked(index);
    CheckClosedPlaces();
    CheckScrolls();
    if (argc > 1)
    {
        CheckQuests(argv[1]);
        CheckDumpedFixture(argv[1]);
    }
    else
        Check(false, "the repo root is the first argument (tests/selftests.json passes it)");
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
