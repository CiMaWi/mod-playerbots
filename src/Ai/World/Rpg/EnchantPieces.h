/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENCHANTPIECES_H
#define _PLAYERBOT_ENCHANTPIECES_H

#include <memory>
#include <optional>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionIndexRules.h"
#include "Define.h"
#include "EnchantRules.h"
#include "ScrollWorthRules.h"

class Item;
class Player;
class PlayerbotAI;
class SpellInfo;
class StatsWeightCalculator;
struct ItemTemplate;

// The worn pieces a permanent enchant may go on, read once for the cast and the scroll (profession coverage WPC34,
// WPC36, DECISIONS WPC.25): the enchanter's own cast (CraftVisit.cpp's EnchantTarget), the auctioneer visit's scroll
// line (AuctionVisit.cpp's BuildGearLines) and the scroll's use at the next safe moment (UseBuffsStrategy.cpp). The
// rules are pure (EnchantRules.h, ScrollWorthRules.h); this file only fills them from the bot. The bot's own map
// thread throughout
namespace EnchantPieces
{
// The permanent enchant a spell puts on (its SPELL_EFFECT_ENCHANT_ITEM), 0 for none (a processing spell, a temporary
// enchant)
uint32 PermanentEnchantOf(uint32 spell);

// The enchant rule's view of the spell: its enchant and the core's tier rule (BaseLevel, ALLOW_LOW_LEVEL_BUFF)
EnchantRules::Enchant EnchantOf(SpellInfo const* info, uint32 enchantId);

// A scroll's enchant spell: a consumable item enhancement whose first spell puts on a permanent enchant; 0 for any
// other item
uint32 ScrollSpellOf(ItemTemplate const* proto);
bool IsScroll(uint32 entry);

// The worn pieces the spell fits, each with its level, item level and present enchant, and the item it is
struct Worn
{
    std::vector<ScrollWorth::Piece> pieces;
    std::vector<Item*> items;
};

// With a calculator every piece's new enchant is scored (a scroll's worth needs it); without one only where a
// different present enchant is compared (the cast's choice, EnchantRules::PieceFor), on a calculator made at the
// first such piece. The head is left out where `head` is false: a buff use's slot 0 names the bot itself
Worn Read(Player* bot, SpellInfo const* info, uint32 enchantId, StatsWeightCalculator* calculator, bool head = true);

// One bot's scroll reads: gear's inputs (the worn score, the band's earning rate, the hours per level) and its copper
// weight, read once for all of its scrolls
class ScrollReader
{
public:
    explicit ScrollReader(PlayerbotAI* botAI);
    ~ScrollReader();

    // Where the scroll spell's enchant goes and its worth there (ScrollWorth::Best); piece null when on none
    struct Target
    {
        Item* piece = nullptr;
        uint8 slot = 0;
        uint32 worth = 0;
    };
    Target TargetOf(uint32 spell, bool head = true) const;
    AuctionRules::CopperWeight Weight() const { return weight; }

private:
    Player* bot;
    std::unique_ptr<StatsWeightCalculator> calculator;
    ScrollWorth::Bot worthBot;
    AuctionRules::CopperWeight weight;
};

// The visit's one scroll line (WPC36, PLAN 3.3): of this house's listed scrolls (`only` limits them, a test's filter),
// the lot ScrollWorth::Pick buys, else the lot of the most worth (DecideLine then writes its skip row: the ceiling,
// the gold); none when no scroll is worth anything to the bot or it keeps no possessions. A gear line under gear's
// ceiling that names no auction: the lots of a scroll entry are alike, so where another buyer took the cheapest one
// first the buy step takes the next within the ceiling, as a player clicks the next lot. A scroll entry the bot holds
// is not bought again
std::optional<AuctionRules::BuyLine> ScrollLineAt(PlayerbotAI* botAI, AuctionIndex::Snapshot const& snapshot,
                                                  uint8 houseId, std::vector<uint32> const& only, uint64 spendable);

// What becomes of a held scroll at the buff tick
enum class ScrollVerdict : uint8
{
    Use,      // put on now (the best of those that apply)
    Later,    // applies, after the one used now
    Stock,    // its worth to the bot is below what the market pays (ScrollWorth::Applies): kept as stock
    NoPiece,  // no worn piece takes it (outgrown, a better enchant, nothing fits)
};

struct ScrollUse
{
    Item* scroll = nullptr;
    uint8 slot = 0;  // the piece's equipment slot
    uint32 worth = 0;
    ScrollVerdict verdict = ScrollVerdict::NoPiece;
};

// The held scrolls, one per entry: at most one is used at a time, so the next read sees the enchant it put on
std::vector<ScrollUse> ScrollUsesOf(PlayerbotAI* botAI, std::vector<Item*> const& scrolls);

// WPC34: the worn piece of the bot's own an enchant recipe goes on (EnchantRules::PieceFor); null when none takes
// it (the craft visit's target, the craft stop's offer)
Item* EnchantTarget(Player* bot, uint32 spell);
}  // namespace EnchantPieces

#endif
