/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENCHANTPIECES_H
#define _PLAYERBOT_ENCHANTPIECES_H

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionIndexRules.h"
#include "CraftedAsks.h"
#include "Define.h"
#include "EnchantRules.h"
#include "GemRules.h"
#include "ScrollWorthRules.h"
#include "UpkeepGearRules.h"

class Item;
class Player;
class PlayerbotAI;
class SpellInfo;
class StatsWeightCalculator;
struct ItemTemplate;

namespace GemReader
{
struct Worn;
}

// The worn pieces a permanent enchant may go on, read once for the cast and the scroll (profession coverage WPC34,
// WPC36, DECISIONS WPC.25): the enchanter's own cast (CraftVisit.cpp's EnchantTarget), the auctioneer visit's scroll
// line (AuctionVisit.cpp's BuildGearLines) and the scroll's use at the next safe moment (UseBuffsStrategy.cpp). The
// rules are pure (EnchantRules.h, ScrollWorthRules.h); this file only fills them from the bot. The bot's own map
// thread throughout
namespace EnchantPieces
{
// The permanent enchant a spell puts on (its SPELL_EFFECT_ENCHANT_ITEM), or the socket it adds (its
// SPELL_EFFECT_ENCHANT_ITEM_PRISMATIC: the buckle, a blacksmith's bracer or glove socket; item-use WI22e); 0 for none
// (a processing spell, a temporary enchant)
uint32 PermanentEnchantOf(uint32 spell);
// The item's enchantment slot that enchant goes in: EnchantRules::PERMANENT_SLOT or PRISMATIC_SLOT
uint8 EnchantSlotOf(uint32 spell);

// The enchant rule's view of the spell: its enchant, the core's tier rule (BaseLevel, ALLOW_LOW_LEVEL_BUFF) and slot
EnchantRules::Enchant EnchantOf(SpellInfo const* info, uint32 enchantId);

// An enchanting item's spell: any item whose first spell puts a permanent enchant on a worn weapon or armor piece
// (scrolls, kits, scopes, arcanums, inscriptions; WI22b); 0 for any other item (the mount items among them)
uint32 ScrollSpellOf(ItemTemplate const* proto);
// An upgrade of a worn piece the visit's one upgrade line and the vendor's buy take: an enchanting item or a gem
// (WI22d), not gear that fills a slot
bool IsUpgrade(ItemTemplate const* proto);
bool IsUpgrade(uint32 entry);

// The worn pieces the spell fits, each with its level, item level and present enchant, and the item it is
struct Worn
{
    std::vector<ScrollWorth::Piece> pieces;
    std::vector<Item*> items;
};

// With a calculator every piece's new enchant is scored (a scroll's worth needs it); without one only where a
// different present enchant is compared (the cast's choice, EnchantRules::PieceFor), on a calculator made at the
// first such piece. The present enchant is the one in the slot the spell writes; an added socket is scored, with a
// calculator and gems, by what the best of the gems gains in it (GemReader::SocketGainOf), never by a stat of its own
// The gear is what the bot wears, or its stored PvP set (VL22), whose pieces take a scroll's enchant and no cast
Worn Read(Player* bot, SpellInfo const* info, uint32 enchantId, StatsWeightCalculator* calculator,
          std::vector<GemRules::Gem> const* gems = nullptr, UpkeepGear::Body gear = UpkeepGear::Body::Worn);

// One bot's scroll reads: gear's inputs (the worn score, the band's earning rate, the hours per level), its copper
// weight and the gold it may spend, read once for all of its scrolls
class ScrollReader
{
public:
    // `purse`: a visit's AuctionRules::Spendable; without it the purse above the kept plan's reserve, before the
    // first plan above what a visit would keep
    explicit ScrollReader(PlayerbotAI* botAI, std::optional<uint64> purse = {});
    ~ScrollReader();

    // Where the scroll spell's enchant goes and its worth there (ScrollWorth::Best); piece null when on none
    struct Target
    {
        Item* piece = nullptr;
        uint8 slot = 0;
        uint32 worth = 0;
        uint32 bound = 0;     // ScrollWorth::Value::bound: its line's upper price; a gem's is 0
        bool stored = false;  // the piece lies in the loadout store (the PvP set, VL22)
    };
    // Of the worn pieces: a cast's target too. `beside`: copper counted with the spendable gold
    Target TargetOf(uint32 spell, uint64 beside = 0) const;
    // An upgrade item's target and worth: a scroll's (TargetOf), a gem's the gem rule's gain on the piece it gains most
    // on (GemReader::GainOf), worn as long as gear wears that piece (WI22d)
    // Per body the bot keeps up (UpkeepGear::InOrder, the worn pieces first), those with no target left out
    std::vector<Target> UpgradesOf(ItemTemplate const* proto, uint64 beside = 0) const;
    AuctionRules::CopperWeight Weight() const { return weight; }

private:
    // One body's inputs, read at its first question
    struct Gear
    {
        UpkeepGear::Body body = UpkeepGear::Body::Worn;
        std::unique_ptr<StatsWeightCalculator> calculator;
        std::unique_ptr<GemReader::Worn> gemWorn;              // read at the first gem
        std::optional<std::vector<GemRules::Gem>> socketGems;  // read at the first added socket
        ScrollWorth::Bot worthBot;
    };
    Gear& GearOf(UpkeepGear::Body body) const;
    // The gems an added socket is worth by: those the bot holds and the listed gems it would buy (WI22e)
    std::vector<GemRules::Gem> const& SocketGems(Gear& gear) const;
    Target ScrollTarget(Gear& gear, uint32 spell, uint64 beside) const;
    Target GemTarget(Gear& gear, ItemTemplate const* proto) const;

    PlayerbotAI* ai;
    Player* bot;
    UpkeepGear::Bodies bodies;
    mutable std::array<std::unique_ptr<Gear>, 2> gears;  // by UpkeepGear::Body
    AuctionRules::CopperWeight weight;
    uint64 spendable;  // copper, for the worth beyond time (ScrollWorth::ValueOf)
};

// The visit's one upgrade line (WPC36, PLAN 3.3, 3.18): of this house's listed scrolls and gems (`only` limits them, a
// test's filter), the lot ScrollWorth::Pick buys, else the lot of the most worth (DecideLine then writes its skip row:
// the ceiling, the gold); none when no upgrade is worth anything to the bot or it keeps no possessions. A gear line
// under gear's ceiling that names no auction: the lots of an entry are alike, so where another buyer took the cheapest
// one first the buy step takes the next within the ceiling, as a player clicks the next lot. An entry the bot holds is
// not bought again
std::optional<AuctionRules::BuyLine> ScrollLineAt(PlayerbotAI* botAI, AuctionIndex::Snapshot const& snapshot,
                                                  uint8 houseId, std::vector<uint32> const& only, uint64 spendable);

// The gem or scroll the bot asks for at a visit whose upgrade line has no offer (profession coverage WPC48,
// CraftedAsks::UpgradeAsk): of those a player could make, the one most worth to it above its reference value, by the
// worth UpgradeOf gives a listed one; none for a bot that keeps no possessions, or that holds it (bags, bank or mail)
std::optional<CraftedAsks::Ask> AskAt(PlayerbotAI* botAI, AuctionIndex::Snapshot const& snapshot, uint8 houseId,
                                      std::vector<uint32> const& only, uint64 spendable);

// What becomes of a held scroll at the buff tick
enum class ScrollVerdict : uint8
{
    Use,      // put on now (the best of those that apply)
    Later,    // applies, after the one used now
    Stock,    // its worth to the bot is below what the market pays (ScrollWorth::Applies): kept as stock
    NoPiece,  // no worn or stored piece takes it (outgrown, a better enchant, nothing fits)
};

struct ScrollUse
{
    Item* scroll = nullptr;
    uint8 slot = 0;  // the piece's equipment slot
    uint32 storedPiece = 0;  // the low guid of a stored set's piece (VL22), 0: a worn piece
    uint32 worth = 0;
    ScrollVerdict verdict = ScrollVerdict::NoPiece;
};

// The held scrolls, one per entry: at most one is used at a time, so the next read sees the enchant it put on. Each is
// weighed with its typical price beside the purse: a bought scroll lowered the purse it was worth its price to, and
// would else read as stock
std::vector<ScrollUse> ScrollUsesOf(PlayerbotAI* botAI, std::vector<Item*> const& scrolls);

// Class combat 2 KD4b (KD.8): the rune a death knight wants on the weapon in the equipment slot, from RuneRules.h by
// its role (the Blood tree tanks), the runes it knows and what the weapon takes; 0 for any other bot, slot or weapon.
// Such a weapon takes no other permanent enchant (Read leaves it out)
uint32 RuneOf(Player* bot, uint8 slot);
// The same for a weapon that is not worn (a stored set's), as if it were in that slot
uint32 RuneOf(Player* bot, Item const* weapon, uint8 slot);
struct DueRune
{
    uint8 slot = 0;  // the weapon's equipment slot
    uint32 spell = 0;
};
// The worn weapons that lack their rune, the main hand first; none for a bot of another class. A few spell lookups
std::vector<DueRune> DueRunes(Player* bot);

// WPC34: the worn piece of the bot's own an enchant recipe goes on (EnchantRules::PieceFor); null when none takes
// it (the craft visit's target, the craft stop's offer)
Item* EnchantTarget(Player* bot, uint32 spell);
}  // namespace EnchantPieces

#endif
