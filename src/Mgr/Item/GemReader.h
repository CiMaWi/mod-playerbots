/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GEMREADER_H
#define _PLAYERBOT_GEMREADER_H

#include <array>
#include <vector>

#include "Define.h"
#include "GemRules.h"
#include "UpkeepGearRules.h"

class Item;
class Player;
class StatsWeightCalculator;
struct ItemTemplate;

// The gem rule's inputs read off a bot (item-use WI22c, WI22d; GemRules.h). The factory's gem pass, the gear compare's
// share of a meta gem (StatsWeightCalculator's PieceEnchants) and a live bot's socketing at the buff tick all read
// them here, so the three value a gem alike. The bot's own map thread, or the factory's
namespace GemReader
{
using Shares = std::array<float, GemRules::SOCKETS>;

// A gem as the rule reads it; without a calculator its score stays 0 (a meta's share needs only colour and condition)
GemRules::Gem GemOf(ItemTemplate const* proto, uint32 enchantId, StatsWeightCalculator* calculator);
// The gem a socket's enchant stands for; entry 0 when it holds none
GemRules::Gem GemOfEnchant(uint32 enchantId, StatsWeightCalculator* calculator);
// The gems on the bot's equipped pieces but the one in exceptSlot, as the core counts them for metas and caps; of the
// stored PvP set: on what the bot has on when it wears the set (VL22)
GemRules::Body BodyOf(Player* bot, uint8 exceptSlot, StatsWeightCalculator* calculator,
                      UpkeepGear::Body gear = UpkeepGear::Body::Worn);
// A piece's sockets, its gems and the rest of its worth (the template and permanent enchant, the socket bonus)
GemRules::Piece PieceOf(Item const* item, StatsWeightCalculator& calculator);
// The share of each socket's gem that the piece's score counts (GemRules::Activation): 1, a meta gem's by its condition
// on the owner's other equipped pieces and this one (the slot it is worn in or would go to). One rule for the gear
// compare and the gem pick
Shares SharesOf(Item const* item, std::array<uint32, GemRules::SOCKETS> const& gemEnchants);

// A live bot's socketing (WI22d): the gems in its bags it may put in, one candidate per entry with its count
struct Held
{
    std::vector<GemRules::Gem> candidates;
    std::vector<std::vector<Item*>> items;  // per candidate, the bag items of the entry
};
Held HeldOf(Player* bot, std::vector<Item*> const& gems, StatsWeightCalculator& calculator);
// A gem item as a candidate of one (a listed gem, a gem the keep rule asks about); entry 0 when the bot may not use it
GemRules::Gem CandidateOf(Player* bot, ItemTemplate const* proto, StatsWeightCalculator& calculator);

// The one worn piece the held gems gain most on, and the gem item for each socket that changes (null: as it is)
struct Socketing
{
    Item* piece = nullptr;
    uint8 slot = 0;
    std::array<Item*, GemRules::SOCKETS> gems{};
    float gain = 0.0f;
};
Socketing Best(Player* bot, Held const& held, StatsWeightCalculator& calculator,
               UpkeepGear::Body gear = UpkeepGear::Body::Worn);

// The worn pieces with sockets, or the stored PvP set's (VL22), each with the rest of the body, read once for many gems
// (the visit's listed gems)
struct Worn
{
    std::vector<Item*> items;
    std::vector<uint8> slots;
    std::vector<GemRules::Piece> pieces;
    std::vector<GemRules::Body> bodies;
};
Worn WornOf(Player* bot, StatsWeightCalculator& calculator, UpkeepGear::Body gear = UpkeepGear::Body::Worn);
// What one gem of the entry gains on the worn piece it gains most on (the auction line's and the vendor's worth of a
// listed gem, WI22d); piece null when it gains nothing or the bot may not use it
Socketing GainOf(Player* bot, Worn const& worn, ItemTemplate const* proto, StatsWeightCalculator& calculator);
// Whether the gem fits a socket of a worn or stored piece at all (a held gem that does not is no keep)
bool FitsWorn(Player* bot, GemRules::Gem const& gem);
// Whether one of these gems would go into a worn or stored piece now: the bags keep it until the buff tick sockets it
bool WouldSocket(Player* bot, ItemTemplate const* proto);
// What a socket added to the body's piece in the slot gains with these candidates (GemRules::SocketGain; item-use
// WI22e): the buckle's and a blacksmith's socket are worth the best gem the bot holds or would buy for it
float SocketGainOf(Player* bot, Item const* item, uint8 slot, std::vector<GemRules::Gem> const& candidates,
                   StatsWeightCalculator& calculator, UpkeepGear::Body gear = UpkeepGear::Body::Worn);
}  // namespace GemReader

#endif
