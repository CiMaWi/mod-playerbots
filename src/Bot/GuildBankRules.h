/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBANKRULES_H
#define _PLAYERBOT_GUILDBANKRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "GuildRules.h"

// What a bot puts into its guild's bank, what it takes out, and what it may never sell because it took it. Game-free,
// as GuildRules.h; tests/guild-bank-rules-selftest.cpp holds the invariants.
//
// - The bank stands only before the vendor: the economy's answers (the vendor sale, the auction listing) and the need
//   rules' (the buy list, the item usage) are facts here, never judged again.
// - Units of one item cannot be told apart, so a mark is a number of units per item. Where it is unclear whether a
//   taken unit or the bot's own was used, the own one was: the mark never falls below what is still there.
namespace GuildBankRules
{
using GuildRules::Rank;

// ---- What a guild bank is for

enum class Kind : uint8_t
{
    Other,  // never put in
    Gear,
    Bag,
    Potion,
    Food,
    Material
};

// By ItemClass and its subclass (this header is free of the core)
constexpr Kind KindOf(uint32_t itemClass, uint32_t subClass)
{
    switch (itemClass)
    {
        case 0:                                  // consumable
            if (subClass >= 1 && subClass <= 3)  // potion, elixir, flask
                return Kind::Potion;
            return subClass == 5 ? Kind::Food : Kind::Other;
        case 1:  // container
            return Kind::Bag;
        case 2:  // weapon
        case 4:  // armor
            return Kind::Gear;
        case 3:  // gem: the uncut ones
            return subClass == 7 ? Kind::Material : Kind::Other;
        case 7:  // trade goods, without explosives, devices and finished enchantments
            return subClass == 2 || subClass == 3 || subClass == 14 || subClass == 15 ? Kind::Other : Kind::Material;
        default:
            return Kind::Other;
    }
}

struct Guildmate
{
    uint32_t guid = 0;
    uint32_t level = 1;
    bool fits = true;  // its class can use the item (gear: wears its kind)
};

// Gear, potions and food serve this many levels beyond the one they ask for
constexpr uint32_t SERVES_LEVELS = 10;

inline bool CouldUse(Kind kind, uint32_t requiredLevel, Guildmate const& mate)
{
    if (kind == Kind::Other || !mate.fits || mate.level < requiredLevel)
        return false;
    if (kind == Kind::Bag || kind == Kind::Material)
        return true;
    return mate.level - requiredLevel <= SERVES_LEVELS;
}

// ---- The marks of what was taken

struct Mark
{
    uint32_t entry = 0;
    uint32_t units = 0;
};

inline uint32_t MarkedUnits(std::vector<Mark> const& marks, uint32_t entry)
{
    for (Mark const& mark : marks)
        if (mark.entry == entry)
            return mark.units;
    return 0;
}

inline void NoteTaken(std::vector<Mark>& marks, uint32_t entry, uint32_t units)
{
    for (Mark& mark : marks)
        if (mark.entry == entry)
        {
            mark.units += units;
            return;
        }
    if (units)
        marks.push_back({entry, units});
}

inline void NoteReturned(std::vector<Mark>& marks, uint32_t entry, uint32_t units)
{
    for (Mark& mark : marks)
        if (mark.entry == entry)
            mark.units -= std::min(mark.units, units);
    std::erase_if(marks, [](Mark const& mark) { return !mark.units; });
}

// After things were used, worn out or lost. `owned(entry)`: the units the bot has anywhere: bags, worn, bank and mail.
// A place left out would end the mark of what lies there
template <typename Owned>
void ShrinkMarks(std::vector<Mark>& marks, Owned const& owned)
{
    for (Mark& mark : marks)
        mark.units = std::min<uint32_t>(mark.units, owned(mark.entry));
    std::erase_if(marks, [](Mark const& mark) { return !mark.units; });
}

// The units of an item that may be sold, listed, mailed for sale or disenchanted: a keep of the marked units
constexpr uint32_t FreeUnits(uint32_t carried, uint32_t marked) { return carried > marked ? carried - marked : 0; }

// ---- What goes in

struct BagStack
{
    uint32_t count = 0;
    // The economy's answers, asked as if nothing were marked; a stack is listed or sold, never both
    uint32_t auction = 0;  // units the auction visit would list
    uint32_t vendor = 0;   // units the vendor visit would sell
    bool refused =
        false;  // the core or the bot keeps it out of a guild bank: bound, quest, conjured, timed, a full bag
};

// One item and every bag stack of it
struct BagItem
{
    Kind kind = Kind::Other;
    uint32_t requiredLevel = 0;
    uint32_t marked = 0;
    bool wanted = false;  // the need rules ask for more of it now
    std::vector<BagStack> stacks;
};

enum class Why : uint8_t
{
    None,
    Kept,     // the bot keeps it
    Auction,  // the auction house takes it
    Refused,  // it cannot go in
    Wanted,   // the bot needs it itself
    NoKind,   // not a thing for a guild bank
    NobodyUses
};
constexpr std::array<std::string_view, 7> WHY_WORDS = {"none",   "kept",    "auction",    "refused",
                                                       "wanted", "no_kind", "nobody_uses"};

constexpr std::string_view WhyWord(Why why) { return WHY_WORDS[static_cast<std::size_t>(why)]; }

// Where the units of a stack go; the rest stays in the bags
struct StackAnswer
{
    uint32_t give = 0;     // into the guild bank instead of to the vendor
    uint32_t back = 0;     // marked units the bot has no use for any more, into the guild bank again
    uint32_t auction = 0;  // still listed
    uint32_t vendor = 0;   // still sold
    Why why = Why::None;   // why nothing of it is given
};

// In the order of the stacks. The marked units are first those the bot keeps anyway; what is marked beyond that goes
// back, or stays where it cannot go back. The auction house keeps the free units before the vendor does
inline std::vector<StackAnswer> JudgeBags(BagItem const& item, uint32_t self, std::vector<Guildmate> const& guild)
{
    uint32_t carried = 0;
    uint32_t leaving = 0;
    std::vector<StackAnswer> answers(item.stacks.size());
    for (std::size_t i = 0; i < answers.size(); ++i)
    {
        BagStack const& stack = item.stacks[i];
        answers[i].auction = stack.auction;
        answers[i].vendor = stack.vendor;
        carried += stack.count;
        leaving += stack.auction + stack.vendor;
    }

    uint32_t const marked = std::min(item.marked, carried);
    uint32_t owed = marked - std::min(marked, carried - leaving);
    for (uint32_t StackAnswer::* sale : {&StackAnswer::vendor, &StackAnswer::auction})
        for (std::size_t i = 0; i < answers.size(); ++i)
        {
            uint32_t const units = std::min(owed, answers[i].*sale);
            answers[i].*sale -= units;
            owed -= units;
            if (!item.stacks[i].refused && !item.wanted)
                answers[i].back += units;
        }

    bool const used = std::any_of(guild.begin(), guild.end(), [&item, self](Guildmate const& mate)
                                  { return mate.guid != self && CouldUse(item.kind, item.requiredLevel, mate); });
    for (std::size_t i = 0; i < answers.size(); ++i)
    {
        StackAnswer& answer = answers[i];
        if (answer.auction)
            answer.why = Why::Auction;
        else if (!answer.vendor)
            answer.why = Why::Kept;
        else if (item.stacks[i].refused)
            answer.why = Why::Refused;
        else if (item.wanted)
            answer.why = Why::Wanted;
        else if (item.kind == Kind::Other)
            answer.why = Why::NoKind;
        else if (!used)
            answer.why = Why::NobodyUses;
        else
        {
            answer.give = answer.vendor;
            answer.vendor = 0;
        }
    }
    return answers;
}

// ---- What comes out

// The stacks a member of each rank may take in a day (WGU.7), a part of a stack counting as one
constexpr std::array<uint32_t, GuildRules::RANK_WORDS.size()> STACKS_A_DAY = {8, 6, 4, 3, 1};

constexpr uint32_t StacksADay(Rank rank) { return STACKS_A_DAY[static_cast<std::size_t>(rank)]; }

struct Taker
{
    uint32_t level = 1;
    Rank rank = Rank::Initiate;
    uint32_t takenToday = 0;  // stacks
};

struct BankStack
{
    uint32_t slot = 0;  // the caller's number of the place in the bank
    uint32_t entry = 0;
    Kind kind = Kind::Other;
    uint32_t count = 0;
    uint32_t requiredLevel = 0;
    uint32_t wanted = 0;   // units of the item the need rules ask for now; an order may add its own. Not read for gear
    bool upgrade = false;  // gear: the item usage would wear it
    // Bits of the places it would fill (equipment and bag slots; none for the rest): of two things for one place the
    // second would not be used
    uint32_t places = 0;
    uint32_t worth = 0;  // of one unit to the bot, for the order
};

struct Take
{
    uint32_t slot = 0;
    uint32_t entry = 0;
    uint32_t units = 0;  // fewer than the stack holds: it is split
};

// The most worth first, at most what is wanted, at most the rank's stacks
inline std::vector<Take> PlanTakes(Taker const& taker, std::vector<BankStack> stacks)
{
    std::sort(stacks.begin(), stacks.end(),
              [](BankStack const& a, BankStack const& b)
              {
                  if (a.worth != b.worth)
                      return a.worth > b.worth;
                  return a.count != b.count ? a.count > b.count : a.slot < b.slot;
              });

    std::vector<Take> takes;
    std::vector<Mark> taken;
    uint32_t filled = 0;
    for (BankStack const& stack : stacks)
    {
        if (taker.takenToday + takes.size() >= StacksADay(taker.rank))
            break;
        if (taker.level < stack.requiredLevel || (stack.places & filled))
            continue;

        uint32_t const wanted = stack.kind == Kind::Gear ? (stack.upgrade ? 1 : 0) : stack.wanted;
        uint32_t const units = std::min(stack.count, FreeUnits(wanted, MarkedUnits(taken, stack.entry)));
        if (!units)
            continue;

        takes.push_back({stack.slot, stack.entry, units});
        NoteTaken(taken, stack.entry, units);
        filled |= stack.places;
    }
    return takes;
}
}  // namespace GuildBankRules

#endif
