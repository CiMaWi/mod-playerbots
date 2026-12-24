/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CRAFTVISIT_H
#define _PLAYERBOT_CRAFTVISIT_H

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "CraftRules.h"
#include "Define.h"
#include "EnchantPieces.h"
#include "ObjectGuid.h"
#include "Visit.h"

class Player;
class PlayerbotAI;

// A persistent bot's craft visit (professions plan WR7, PLAN 3.10): walk within the station's own range (none for a
// recipe without a spell focus or a processing spell), then cast the recipe or the processing spell one cast after
// another, each checked first with the craft rules (CraftRules.h) and each waited for until the bags show its
// result. The visit driver (Visit.h) runs it as its craft kind: the lifecycle is PlayerbotAI::bankMail.visit, the
// craft's own data PlayerbotAI::bankMail.craftData (BankMailState.h); every end writes its row and counter
// (VisitLifecycle.h).
//
// Used by the GM commands and the craft errand (WR14, QueuedCraft and BeginQueuedCraft below):
//   std::optional<StationSpot> FindStationSpot(Player* bot, uint32 focus, char const*& refusal);
//   bool BeginCraftVisit(PlayerbotAI* botAI, CraftOrder const& order, StationSpot const* spot);
// The visit is stepped by the visit driver (Visit.h StepVisit) through `new rpg visit`.
namespace Recipes
{
struct Recipe;
}

namespace BankMail
{
// The bot looks for the station once it is this close to the spawn (the spawn is the station's own position)
constexpr float STATION_SEARCH_YARDS = 20.0f;

// The nearest spawned station of a spell focus on the bot's map, from the planner's station index
using StationSpot = VisitSpot;

// What the visit casts: a recipe spell, or a processing spell on an item entry (source)
struct CraftOrder
{
    uint32 spell = 0;
    uint32 source = 0;  // the processed item's entry; 0 = a recipe
    uint32 focus = 0;   // the recipe's spell focus; 0 = none
    uint32 casts = 0;   // at least one
    uint32 fire = 0;    // WR15: the spell that lights the focus where the bot stands (OwnStationSpell); 0 = none
    uint64 saleCopperEach = 0;  // a craft for sale: a product's materials' cost, copper; 0 = the kept path says
    uint32 guildOrder = 0;      // guilds WGU4c: the guild order it is for; the product is not the bot's
    bool burning = false;       // economy EC60: a fire of the focus burns within its range: no walk, none lit
};

// World thread or the bot's map thread, never per tick: the nearest station of the focus on the bot's map; refusal
// names why there is none
std::optional<StationSpot> FindStationSpot(Player* bot, uint32 focus, char const*& refusal);
// World thread or the bot's map thread: starts a visit (spot null: where the bot stands; a focus then needs the order's
// fire, cast first, or a burning one); false while a visit runs
bool BeginCraftVisit(PlayerbotAI* botAI, CraftOrder const& order, StationSpot const* spot);

// Visits started and ended since the server start, by how they ended (any thread)
std::string CraftVisitCounters();

// World thread or the bot's map thread (reads its bags): the order for a recipe spell the bot knows; casts 0 = as
// many as its bags allow now, at least one, so that the visit itself ends with the cause. refusal names why there is
// no order
std::optional<CraftOrder> RecipeOrder(Player* bot, uint32 spell, uint32 casts, char const*& refusal);
// The craft errand (WR14), the bot's map thread (reads its bags): the skill path's first queued craft from position
// from on that the bot knows, whose reagents the bags hold, that no record of a visit that made nothing at the bot's
// present state refuses (planner PN9, CraftRules::FailedCraft) and, for an enchant, that a worn piece of the bot's own
// takes (WPC34, EnchantRules::PieceFor), and whose wait does not run (WPC42); at = its position in the queue.
// queueWorthCopper = the queue's net worth in copper (SkillPath::QueueWorth). Null: none
std::optional<CraftOrder> QueuedCraft(PlayerbotAI* botAI, std::size_t from, std::size_t& at, float& queueWorthCopper);
// The first of those queued crafts that needs a station (WR14b): what a trip to a station is for; a craft without one
// does at any stop. Null: none
std::optional<CraftOrder> QueuedStationCraft(PlayerbotAI* botAI, float& queueWorthCopper);
// Guilds WGU4c, the same reads: the crafts the bot owes its guildmates whose materials are in its bags. They come
// before its own: QueuedStationCraft answers with one that needs a station (worth a short trip), BeginQueuedCraft
// starts them first, each once a trip
std::vector<CraftOrder> GuildOrderCrafts(PlayerbotAI* botAI);
// World thread or the bot's map thread (reads its bags): whether the bot lights a station of the focus where it stands
// (CraftRules::OwnStationSpell): it knows the spell and holds the reagents and tools of the spell's data, and the spell
// is ready or cools
CraftRules::OwnFire OwnFireOf(Player* bot, uint32 focus);
// The bot's map thread, a grid search, only at an order's station choice: a fire of the focus burns within its own
// range
bool FireBurnsNear(Player* bot, uint32 focus);
// The station of an order with a focus within reach yards (CraftRules::ChooseStation): a spawned one (spot), a burning
// fire or the bot's own (WR15; spot empty, the order says which). False: none
bool StationFor(Player* bot, CraftOrder& order, float reach, std::optional<StationSpot>& spot);
// The craft errand's stop: starts a craft visit for the next queued craft from position tried on whose station (if
// it needs one) CraftRules::ChooseStation finds within reach yards (a cook: a burning fire or its own, WR15). tried
// moves past the crafts looked at. False: none started
bool BeginQueuedCraft(PlayerbotAI* botAI, uint8& tried, float reach);
// World thread or the bot's map thread, a memory read: the wait of a recipe cast once per wait runs (WPC42; its shared
// category's too). Never asked of the core for a recipe without one
bool Cooling(Player* bot, Recipes::Recipe const& recipe);
// Class combat 2 KD4b, the bot's map thread: the runes a death knight's worn weapons lack (EnchantPieces::DueRunes)
// that no record of a failed cast refuses; none for a bot that keeps no possessions. The planner's rune need, the
// trip's forge stop and the cast there read it
std::vector<EnchantPieces::DueRune> RunesToCast(PlayerbotAI* botAI, Player* bot);
// The forge stop of an errand trip: one craft visit per due rune at the runeforge within reach yards, at most
// RUNE_STOP_CASTS; tried counts them. rune is cleared once nothing is left to do there
void RuneStop(PlayerbotAI* botAI, uint8& tried, float reach, bool& rune, bool& visited);
// Economy EC40b, the bot's map thread: the bot knows the recipe, holds its tools and has its station within reach yards
// (or lights it, WR15), so its bought inputs can be crafted where it stands; the reagents are not asked
bool CanCraftHere(PlayerbotAI* botAI, Recipes::Recipe const& recipe, float reach);
// The craft stop of an errand trip: craft stays set while a visit began there, visited notes it; true (the stop
// took its turn)
inline bool CraftStop(PlayerbotAI* botAI, uint8& tried, float reach, bool& craft, bool& visited)
{
    craft = BeginQueuedCraft(botAI, tried, reach);
    visited = visited || craft;
    return true;
}
// The craft stop's disenchant (WR14c, PLAN 3.10), the bot's map thread (reads its bags): the first bag item of the
// disenchant usage (an enchanter's item whose outlet the item rules weigh above its sale, ItemUsageValue) that its
// skill takes, as a processing order where the bot stands, its casts bounded. Null: none
std::optional<CraftOrder> DisenchantOrder(PlayerbotAI* botAI);
// A persistent bot's `profession disenchant` row (WR12, WR19b): the item, its outlet's worth each in copper, what a
// vendor pays for it, the count (both disenchant callers write it)
void NoteDisenchant(PlayerbotAI* botAI, Player* bot, uint32 entry, uint32 count);
// The processing spells by their command word (disenchant, prospect, mill); 0 = none
uint32 ProcessSpellOf(std::string_view word);
// World thread or the bot's map thread (reads its bags): the first bag item the processing spell accepts from the
// bot (entry 0: any item), and the casts its stacks allow; 0 = none
uint32 ProcessableItem(Player* bot, uint32 spell, uint32 entry, uint32& casts);
}  // namespace BankMail

#endif
