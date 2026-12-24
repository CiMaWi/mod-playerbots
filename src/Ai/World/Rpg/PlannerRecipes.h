/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERRECIPES_H
#define _PLAYERBOT_PLANNERRECIPES_H

#include <memory>
#include <string>
#include <vector>

#include "RecipeIndex.h"

class ChatHandler;
class Player;

// The server side of the recipe index (professions plan WR3a; records and rules in RecipeIndex.h). Like the upkeep
// index: gathered on the world thread, built on a planner worker, published once as an immutable value.
namespace Planner
{
// World thread, once at startup after the stores loaded: gathers the profession spells, trainers, recipe items and
// loot yields, builds the index on a worker
void StartRecipeIndex();
// Any thread: the published recipe index (null before the build); a reader keeps its copy alive
std::shared_ptr<Recipes::RecipeIndex const> CurrentRecipeIndex();
// Economy EC20, any thread: a craft learns the spell (the recipe index has a recipe of it), so a recipe item teaching
// it may be auction stock (AuctionRules::RecipeMayBeStock); true while the index is not built, false for spell 0.
// A book (profession coverage WPC46) teaches no spell of its own: `item` names it, and a craft learns from it
bool CraftLearns(std::uint32_t item, std::uint32_t spell);
// The bot's own map thread: the recipe item has nothing to teach the bot: it knows the taught spell `spell`, or, a
// book, every recipe of its pool
bool RecipeItemKnown(Player* bot, std::uint32_t item, std::uint32_t spell);
// False until the build finished
bool RecipeIndexReady();
// Any thread, called by the quest and recipe index builds after each stored its ready flag: once both are ready, posts
// the drop rows' build (WR20a), which republishes the recipe index with its drop rows and then builds the auction
// reference table from it (AH.41: a skin is a gathered source); where the drop rows fail, the table builds from the
// index without them
void StartDropRows();
// Any thread, called by the quest index build when it fails: no drop rows will come
void QuestIndexFailed();
// False until the drop rows are published (until then the index has none)
bool DropRowsReady();
// World thread, at startup: one loot store's rows by entry (quest-only rows and rows never on in the normal mode left
// out) with their items' qualities, for Recipes::ExpectedYield
Recipes::LootTable LoadLootTable(char const* table);
// Any thread after the config loaded: the server's own rates (WR29: skill-gain steps, colour chances, loot and money
// rates), read once where an index that prices skill or loot loads (recipe, fishing and gather node indexes)
Recipes::ServerRates ReadServerRates();
// The recipe index lines of `playerbots planner status|indexes`
std::vector<std::string> RecipeIndexStatus();
// `playerbots professions index [<skill>] [dump [<file>]]`: the words after "index"
bool HandleRecipeIndexCommand(ChatHandler* handler, std::vector<std::string> const& words);
}  // namespace Planner

#endif
