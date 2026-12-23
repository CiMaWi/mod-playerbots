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
#include <map>
#include <set>
#include <sstream>
#include <string>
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

    bool operator==(Mark const&) const = default;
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

// What is remembered of a bot between its visits, one table row (GuildBankStore.h)
struct Ledger
{
    std::vector<Mark> marks;
    uint32_t stacks = 0;   // taken in the day that ends at dayEnds, a part of a stack counting as one
    uint32_t dayEnds = 0;  // the core's next guild reset, unix seconds
};

inline uint32_t TakenToday(Ledger const& ledger, uint32_t now) { return now < ledger.dayEnds ? ledger.stacks : 0; }

inline void CountStack(Ledger& ledger, uint32_t now, uint32_t nextReset)
{
    ledger.stacks = TakenToday(ledger, now) + 1;
    ledger.dayEnds = nextReset;
}

// The row's text: "entry:units,..."
inline std::string WriteMarks(std::vector<Mark> const& marks)
{
    std::ostringstream out;
    for (Mark const& mark : marks)
        out << (out.tellp() > 0 ? "," : "") << mark.entry << ':' << mark.units;
    return out.str();
}

// Reads up to the first thing that is no mark
inline std::vector<Mark> ReadMarks(std::string const& text)
{
    std::vector<Mark> marks;
    std::istringstream in(text);
    char colon = 0;
    char comma = 0;
    for (Mark mark; in >> mark.entry >> colon >> mark.units && colon == ':'; in >> comma)
        NoteTaken(marks, mark.entry, mark.units);
    return marks;
}

// ---- What goes in

struct BagStack
{
    uint32_t count = 0;
    // The economy's answers, asked as if nothing were marked; a stack is listed or sold, never both
    uint32_t auction = 0;  // units the auction visit would list
    uint32_t vendor = 0;   // units the vendor visit would sell
    bool refused =
        false;        // the core or the bot keeps it out of a guild bank: bound, quest, conjured, timed, a full bag
    uint32_t id = 0;  // the caller's name of the stack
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

// ---- A move, as the bags and the bank showed it

using Units = std::map<uint32_t, uint32_t>;  // by entry

// The core answers a move it refuses with nothing or an error that names no cause: what the bot has and what the tab
// holds, each read directly before and after the move, tell what happened
struct MoveSeen
{
    std::vector<Mark> put;    // left the bot, lies in the bank
    std::vector<Mark> taken;  // left the bank, the bot has it
    bool even = true;         // no unit came from nowhere or was lost
};

inline MoveSeen CompareMove(Units const& heldBefore, Units const& bankBefore, Units const& heldAfter,
                            Units const& bankAfter)
{
    auto const unitsOf = [](Units const& units, uint32_t entry) -> int64_t
    {
        auto const found = units.find(entry);
        return found == units.end() ? 0 : found->second;
    };
    std::set<uint32_t> entries;
    for (Units const* units : {&heldBefore, &bankBefore, &heldAfter, &bankAfter})
        for (auto const& [entry, count] : *units)
            entries.insert(entry);

    MoveSeen seen;
    for (uint32_t const entry : entries)
    {
        int64_t const held = unitsOf(heldAfter, entry) - unitsOf(heldBefore, entry);
        int64_t const bank = unitsOf(bankAfter, entry) - unitsOf(bankBefore, entry);
        if (held + bank)
            seen.even = false;
        if (held < 0)
            seen.put.push_back({entry, static_cast<uint32_t>(-held)});
        else if (held > 0)
            seen.taken.push_back({entry, static_cast<uint32_t>(held)});
    }
    return seen;
}

struct TabStack
{
    uint32_t slot = 0;
    uint32_t entry = 0;
    uint32_t count = 0;
};
constexpr uint32_t TAB_SLOTS = 98;

inline Units UnitsIn(std::vector<TabStack> const& tab)
{
    Units units;
    for (TabStack const& stack : tab)
        units[stack.entry] += stack.count;
    return units;
}

// The core stores all of a stack or nothing: on the stacks of its item that have room, then in empty slots
inline bool HasRoom(std::vector<TabStack> const& tab, uint32_t entry, uint32_t units, uint32_t stackSize)
{
    uint64_t room = static_cast<uint64_t>(TAB_SLOTS - std::min<std::size_t>(tab.size(), TAB_SLOTS)) * stackSize;
    for (TabStack const& stack : tab)
        if (stack.entry == entry && stack.count < stackSize)
            room += stackSize - stack.count;
    return room >= units;
}

// ---- The tabs and the gold they cost

constexpr uint32_t MAX_TABS = 6;
constexpr uint32_t NEARLY_FULL = TAB_SLOTS - 7;  // stacks in the last tab
constexpr double GIFT_SHARE = 0.03;              // of the spare gold, at a middling generosity
constexpr uint64_t LEAST_GIFT = 10000;           // copper: the share rises to it when the spare gold holds it

struct Funds
{
    uint32_t members = 0;
    uint32_t tabs = 0;
    uint32_t lastStacks = 0;  // in the last tab, 0 when it was not seen
    uint64_t price = 0;       // of the next tab, 0: none to buy
    uint64_t money = 0;       // the guild's
};

// A guild of one wants none: it ends soon, and its bank with it
constexpr bool TabWanted(Funds const& funds)
{
    return funds.members > 1 && funds.price && funds.tabs < MAX_TABS &&
           (!funds.tabs || funds.lastStacks >= NEARLY_FULL);
}

// The copper a member gives. `spare`: its money above what its own needs keep; `generosity`: the trait, -1..1. Never
// more than the price still lacks, so `funds` must be read in the same moment the gift moves
inline uint64_t GiftOf(Funds const& funds, uint64_t spare, float generosity)
{
    if (!TabWanted(funds) || funds.money >= funds.price || spare < LEAST_GIFT || generosity <= -1.0f)
        return 0;
    uint64_t const share = static_cast<uint64_t>(static_cast<double>(spare) * GIFT_SHARE * (1.0 + generosity));
    return std::min({std::max(share, LEAST_GIFT), spare, funds.price - funds.money});
}

// The leader takes the price out and pays with it. `room`: what its purse can still hold
constexpr bool BuysTab(Funds const& funds, bool leader, uint64_t room)
{
    return leader && TabWanted(funds) && funds.money >= funds.price && room >= funds.price;
}

// Read directly before and after a move of gold
struct Gold
{
    uint64_t purse = 0;
    uint64_t bank = 0;
    uint32_t tabs = 0;

    bool operator==(Gold const&) const = default;
};

// The purse paid what the bank got, and nothing else changed
constexpr bool GiftArrived(Gold const& before, Gold const& after, uint64_t copper)
{
    return before.purse == after.purse + copper && after.bank == before.bank + copper && after.tabs == before.tabs;
}

// The guild paid the tab, and the leader's purse is as it was
constexpr bool TabPaid(Gold const& before, Gold const& after, uint64_t price)
{
    return after.purse == before.purse && before.bank == after.bank + price && after.tabs == before.tabs + 1;
}

// ---- A guild's bags, as recorded

struct OwnedItem
{
    uint32_t entry = 0;
    BagItem item;
    std::vector<uint32_t> unfit;  // guids of the members whose class cannot use it
};

// What a member would take of an item that lies in the bank
struct Want
{
    uint32_t entry = 0;
    Kind kind = Kind::Other;
    uint32_t requiredLevel = 0;
    uint32_t wanted = 0;
    bool upgrade = false;
    uint32_t places = 0;
    uint32_t worth = 0;
};

struct Owner
{
    uint32_t guid = 0;
    uint32_t level = 1;
    Rank rank = Rank::Initiate;
    std::string name;
    std::vector<OwnedItem> items;
    std::vector<Want> wants;
};

enum class Way : uint8_t
{
    Give,
    Back,
    Take
};

struct Move
{
    Way way = Way::Give;
    uint32_t member = 0;
    uint32_t entry = 0;
    uint32_t units = 0;
    uint32_t from = 0;  // Take: who had given it
};

// What would move if each member deposited before the vendor, in the order of the members, and then each took in that
// order from what the others had put in. The bank is what was given here: nothing else lies in it
inline std::vector<Move> PlanGuild(std::vector<Owner> const& owners)
{
    std::vector<Move> moves;
    std::vector<BankStack> bank;
    std::vector<uint32_t> givers;
    for (Owner const& owner : owners)
        for (OwnedItem const& owned : owner.items)
        {
            std::vector<Guildmate> guild;
            for (Owner const& mate : owners)
                guild.push_back({mate.guid, mate.level,
                                 std::find(owned.unfit.begin(), owned.unfit.end(), mate.guid) == owned.unfit.end()});
            for (StackAnswer const& answer : JudgeBags(owned.item, owner.guid, guild))
            {
                if (answer.give)
                    moves.push_back({Way::Give, owner.guid, owned.entry, answer.give, 0});
                if (answer.back)
                    moves.push_back({Way::Back, owner.guid, owned.entry, answer.back, 0});
                if (uint32_t const units = answer.give + answer.back)
                {
                    bank.push_back({static_cast<uint32_t>(bank.size()), owned.entry, Kind::Other, units});
                    givers.push_back(owner.guid);
                }
            }
        }

    for (Owner const& taker : owners)
    {
        std::vector<BankStack> offered;
        for (BankStack stack : bank)
        {
            auto const want = std::find_if(taker.wants.begin(), taker.wants.end(),
                                           [&stack](Want const& each) { return each.entry == stack.entry; });
            if (!stack.count || givers[stack.slot] == taker.guid || want == taker.wants.end())
                continue;
            stack.kind = want->kind;
            stack.requiredLevel = want->requiredLevel;
            stack.wanted = want->wanted;
            stack.upgrade = want->upgrade;
            stack.places = want->places;
            stack.worth = want->worth;
            offered.push_back(stack);
        }
        for (Take const& take : PlanTakes({taker.level, taker.rank, 0}, offered))
        {
            bank[take.slot].count -= take.units;
            moves.push_back({Way::Take, taker.guid, take.entry, take.units, givers[take.slot]});
        }
    }
    return moves;
}

// The record's lines (`marked` is read as 0 where a line ends before it), as `.playerbots guild bank` prints them and
// ReadRecord reads them back:
//   GB member <guid> <level> <rank> <name>
//   GB item <guid> <entry> <kind> <level> <wanted> <unfit guids|-> <count:auction:vendor:refused>[,...] <marked>
//   GB want <guid> <entry> <kind> <level> <wanted> <upgrade> <places> <worth>
inline std::string RecordMember(Owner const& owner)
{
    std::ostringstream out;
    out << "GB member " << owner.guid << ' ' << owner.level << ' ' << static_cast<uint32_t>(owner.rank) << ' '
        << owner.name;
    return out.str();
}

inline std::string RecordItem(uint32_t guid, OwnedItem const& owned)
{
    std::ostringstream out;
    out << "GB item " << guid << ' ' << owned.entry << ' ' << static_cast<uint32_t>(owned.item.kind) << ' '
        << owned.item.requiredLevel << ' ' << owned.item.wanted << ' ';
    for (std::size_t i = 0; i < owned.unfit.size(); ++i)
        out << (i ? "," : "") << owned.unfit[i];
    out << (owned.unfit.empty() ? "- " : " ");
    for (std::size_t i = 0; i < owned.item.stacks.size(); ++i)
    {
        BagStack const& stack = owned.item.stacks[i];
        out << (i ? "," : "") << stack.count << ':' << stack.auction << ':' << stack.vendor << ':' << stack.refused;
    }
    out << ' ' << owned.item.marked;
    return out.str();
}

inline std::string RecordWant(uint32_t guid, Want const& want)
{
    std::ostringstream out;
    out << "GB want " << guid << ' ' << want.entry << ' ' << static_cast<uint32_t>(want.kind) << ' '
        << want.requiredLevel << ' ' << want.wanted << ' ' << want.upgrade << ' ' << want.places << ' ' << want.worth;
    return out.str();
}

// Adds what one record line says; other lines are ignored. A line may follow other text (the console's)
inline void ReadRecord(std::vector<Owner>& owners, std::string const& line)
{
    std::size_t const at = line.find("GB ");
    if (at == std::string::npos)
        return;
    std::istringstream in(line.substr(at + 3));
    std::string what;
    uint32_t guid = 0;
    in >> what >> guid;
    if (what == "member")
    {
        Owner owner;
        owner.guid = guid;
        uint32_t rank = 0;
        in >> owner.level >> rank >> owner.name;
        owner.rank = static_cast<Rank>(rank);
        owners.push_back(owner);
        return;
    }
    auto const owner =
        std::find_if(owners.begin(), owners.end(), [guid](Owner const& each) { return each.guid == guid; });
    if (owner == owners.end())
        return;
    uint32_t entry = 0;
    uint32_t kind = 0;
    uint32_t level = 0;
    in >> entry >> kind >> level;
    if (what == "want")
    {
        Want want;
        want.entry = entry;
        want.kind = static_cast<Kind>(kind);
        want.requiredLevel = level;
        in >> want.wanted >> want.upgrade >> want.places >> want.worth;
        owner->wants.push_back(want);
        return;
    }
    if (what != "item")
        return;
    OwnedItem owned;
    owned.entry = entry;
    owned.item.kind = static_cast<Kind>(kind);
    owned.item.requiredLevel = level;
    std::string unfit;
    std::string stacks;
    in >> owned.item.wanted >> unfit >> stacks >> owned.item.marked;
    char mark = 0;
    std::istringstream guids(unfit == "-" ? std::string() : unfit);
    for (uint32_t mate = 0; guids >> mate; guids >> mark)
        owned.unfit.push_back(mate);
    std::istringstream list(stacks);
    for (BagStack stack; list >> stack.count >> mark >> stack.auction >> mark >> stack.vendor >> mark >> stack.refused;
         list >> mark)
        owned.item.stacks.push_back(stack);
    owner->items.push_back(owned);
}

inline std::string DescribeMove(Move const& move)
{
    std::ostringstream out;
    out << (move.way == Way::Give   ? "give "
            : move.way == Way::Back ? "back "
                                    : "take ")
        << move.member << ": " << move.units << " of " << move.entry;
    if (move.way == Way::Take)
        out << " given by " << move.from;
    return out.str();
}
}  // namespace GuildBankRules

#endif
