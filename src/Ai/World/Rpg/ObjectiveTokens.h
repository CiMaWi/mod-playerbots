/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVETOKENS_H
#define _PLAYERBOT_OBJECTIVETOKENS_H

#include <cstdint>
#include <optional>
#include <span>

#include "ObjectiveTable.h"
#include "ObjectiveTokenRules.h"

class Creature;
class PlayerbotAI;

// The goods the areas' tokens buy, and one bot's use for them (outdoor-pvp-objectives WOP26, WOP26b; rules in
// ObjectiveTokenRules.h). The bot's calls belong to its own map thread
namespace ObjectiveTokens
{
// World thread, once at startup after the vendors are loaded: the pieces sold for the areas' tokens
void Load();

// What a visit is worth for the pieces its honor and tokens bring nearer, in minutes. `quests`: those the visit earns
float MinutesOf(PlayerbotAI* botAI, Objectives::AreaRow const& row, std::span<std::uint32_t const> quests);
// The piece the bot can pay with its tokens now and whose vendor stands on its map
std::optional<Objectives::TokenWant> ToBuy(PlayerbotAI* botAI);
// Buys at the vendor what ToBuy names, when it sells it at that price
void BuyAt(PlayerbotAI* botAI, Creature* vendor);
// Whether the bot saves the token up for a piece: it is neither sold nor thrown away. O(1) for every other item
bool Saves(PlayerbotAI* botAI, std::uint32_t item);
}  // namespace ObjectiveTokens

#endif
