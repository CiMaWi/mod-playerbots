/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SKILLPATHLIVE_H
#define _PLAYERBOT_SKILLPATHLIVE_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "GatherRateRules.h"
#include "MarketRules.h"
#include "SkillPathTypes.h"

class ChatHandler;
class Player;
class PlayerbotAI;

namespace Recipes
{
class RecipeIndex;
struct Recipe;
}  // namespace Recipes

namespace UpkeepNeeds
{
struct NeedRates;
struct NeedList;
}  // namespace UpkeepNeeds

// The skill path live (professions plan WR11; the pure half is SkillPathBridge.h). The path is computed on the planner
// worker with each goals job, after the needs and before the plan (PlannerQuests.cpp GoalsCompute), rides the answer
// to the bot and is kept in its BotGoals until the next plan; the bot's thread reads only the kept copy.
namespace Planner
{
struct Snapshot;
class UpkeepIndex;
class PlannerIndexes;
class QuestIndex;

// The published data a job's path reads: immutable values, kept alive by the job
struct PathData
{
    std::shared_ptr<Recipes::RecipeIndex const> recipes;
    std::shared_ptr<PlannerIndexes const> indexes;
    std::shared_ptr<QuestIndex const> quests;  // WPC7b; null until the recipe index leaves the dungeon quests out
    GatherRate::View gatherRates;  // the observed minutes per take (WPC13b); empty before the first publication
};

// Any thread: the published recipe and planner indexes (null before their builds)
PathData PathDataNow();

// Any thread: the zones a bot of this team (Snapshot::team) and level plays in; none before the planner index
std::vector<std::uint32_t> PlayedZonesOf(PlannerIndexes const* indexes, std::uint8_t team, std::uint32_t level);

// Map thread: what a goals job copies for the path (item use's cached answer, mapped, and the upgrades the bot's
// professions make that it would wear, WR12); empty for a bot item use does not answer for
SkillPath::PathInputs PathInputsOf(PlayerbotAI* botAI);

// The bot's thread: the path the bot keeps (BotGoals::path), or null before its first plan; valid during the call
SkillPath::Path const* KeptPath(PlayerbotAI* botAI);

// Any thread: the units of an item the path's queued crafts for sale and research casts take (economy EC19, EC63),
// which no path material counts (they craft the spare units, SkillPath::Weigher::SaleCrafts): the item usage keeps such
// an item from the vendor, and the post pass never lists those units. except: a recipe left out (EC40b)
std::uint32_t SaleCraftUnits(SkillPath::Path const* path, std::uint32_t item, std::uint32_t except = 0);

// Any thread: the market a decision away from the auctioneer sees (auction house WA7a, WA.4): the auction index's
// published snapshot (typical prices only, through its lock-free pointer), the shared house's fee row (7, WA.9), the
// poster's numbers and the item templates' stacks as the lot. Take one per computation, not one per item
Market::View MarketView();

// Any thread: what one unit of an item is expected to fetch listed (Market::View::ProceedsOf at the item template's
// sell price), in copper; 0 without a market or a typical price, or when the vendor pays as much
std::uint32_t MarketProceeds(Market::View const& market, std::uint32_t item);

// Any thread: what a unit given up is worth, in copper: the path's cost of a material it uses (its cheapest source):
// the copper the bot pays for it, or its neutral copper (the minutes it takes) where that is more; else what a vendor
// pays for it
std::uint32_t MaterialCopperEach(SkillPath::Path const* path, std::uint32_t item);

// The bot's thread, at a craft visit's end with casts made (auction house AH11g, AH.17): a made product's materials'
// cost per unit in the seller's memory, what its listing reads: a craft for sale's as the visit's start marked it
// (saleCopperEach), the lot made for sale; another recipe's (0) from its reagents' copper, a belief only. Not for a
// processing cast
void RememberMade(PlayerbotAI* botAI, Player* bot, std::uint32_t spell, std::uint64_t saleCopperEach);

// The bot's thread: the copper a unit of a craft the kept path queues for sale counts (EC19); 0 for any other
std::uint64_t PathSaleCopperEach(PlayerbotAI* botAI, std::uint32_t spell);

// The bot's thread, at an auctioneer (economy EC40b): what one cast of a recipe is expected to fetch listed by what its
// inputs cost, the rule of the crafts for sale (SkillPath::Weigher::SaleProceeds) at the market now. Valid on its own
std::function<double(Recipes::Recipe const&, double)> SaleProceedsNow(Player* bot);

// Any thread, a pure function of its inputs: the needs list with the path's recipes and ranks (SkillPathBridge
// Compute), its own PerfMonitor row "profession path computed" and its parts' rows. Without a recipe index or a
// person: the needs without a path, and null
std::shared_ptr<SkillPath::Path const> NeedsWithPath(Snapshot const& snapshot, UpkeepIndex const& upkeep,
                                                     UpkeepNeeds::NeedRates const& rates,
                                                     SkillPath::PathInputs const& inputs, PathData const& data,
                                                     UpkeepNeeds::NeedList& needs);

// Map thread: the needs rates with the path the bot keeps (BotNeedRates); unchanged while it keeps none
void AddKeptPath(PlayerbotAI* botAI, UpkeepNeeds::NeedRates& rates);

// The bot's thread, as it takes a plan's path: the second choice applied (a second gatherer stored as its person,
// BotProfessionMgr::ChooseSecond) and a `profession` decision row when it differs from the plan before's
void TakeSecondChoice(PlayerbotAI* botAI, Player* bot, SkillPath::Path const* before, SkillPath::Path const& path);

// The bot's thread, as it takes a plan's path (WPC41): a `profession` `recipe` row per recipe item the path begins to
// buy (`wanted`) or no longer buys (`settled`). A login's first path writes its own once more
void NoteWantedRecipes(Player* bot, SkillPath::Path const* before, SkillPath::Path const& path);

// The bot's thread, as it takes a plan's path (WPC3): a `profession` `recipe` row per recipe only a standing
// (`needs_standing`) or tokens (`needs_tokens`) keep from the bot, once a day; written: that day, kept per bot
void NoteMissedRecipes(Player* bot, SkillPath::Path const& path, std::uint32_t& written);

// The bot's thread, as it takes a plan's path (WPC7c): a `profession` `quest` row when the quest the path learns by
// changed: `chosen` with its worth, bill and lesson, `settled` for one left undone. A login's first path writes its own
// once more
void NoteChosenQuest(Player* bot, SkillPath::Path const* before, SkillPath::Path const& path);

// The bot's thread, at an accept or a hand-in: the same row, `taken` or `done`, when the quest is on the kept path's
// bill
void NoteQuestStep(Player* bot, std::uint32_t quest, bool done);

// World thread: `playerbots professions path <bot>`, the path computed now from a fresh snapshot (the stretches
// weighed, the one chosen, its next steps, the second choice) beside the path the bot keeps. `path <bot> stock` (a GM
// test fixture, WR14b): the chosen stretch's wants put into the bags, the path computed again and kept as the plan's
bool HandlePathCommand(ChatHandler* handler, std::string name, std::string const& verb);
}  // namespace Planner

#endif
