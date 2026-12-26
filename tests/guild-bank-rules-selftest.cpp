/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the guild bank's rules (src/Bot/GuildBankRules.h, guilds WGU2a): each rule's cases, the
// invariants over random guilds and histories, and a control per rule (a broken rule must trip a case, and an
// invariant where the world can see it).
//
// The invariants, checked against the world's own facts and never against the rules under test:
// - nothing the auction house would take goes in, only what the vendor would have bought, never a bound thing, and
//   only what another member could use now; what was taken may go back;
// - nothing comes out that the member does not use now: at most the units it wants, one thing per place, no level
//   above its own, and at most its rank's stacks a day;
// - nothing taken is sold later, wherever it lay in between: the world knows of every unit whether it was taken, and
//   takes the bot's own units for used first; units given back settle for as many taken ones. Vendor and auction sales
//   are both sales.
// The bot also sells without going to the guild bank first: by the live sale's own keep (SaleKeeps) at the vendor and
// the auction visit's own units (BankRules.h StockUnits). Between any two steps the server may stop: the bot's row
// (Ledger) is written and read again.
// The gold (WGU2c) has a world of its own, GoldWorld: members give at their visits while a tab is wanted, and the
// leader buys. No copper comes from nowhere, no gift reaches into what the giver's needs keep, the guild never holds
// more than the price it saves for, and a tab costs its leader nothing. The vendor's answers come from the server's own
// sale walk (ItemWorthRules.h SaleWalk). Recorded() replays the bags of a guild of bots read on a lab and prints what
// would move.

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "BankRules.h"
#include "GuildBankRules.h"
#include "ItemWorthRules.h"

namespace
{
using namespace GuildBankRules;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

uint32_t OwnedNothing(uint32_t) { return 0; }

// The auction visit's units of an entry's stacks (AuctionVisit.cpp ListUnits)
std::vector<uint32_t> ListedOf(std::vector<uint32_t> const& counts, uint32_t used, uint32_t marked)
{
    std::vector<BankMail::BankItemIn> bags;
    std::vector<BankMail::BankItemIn> bank;
    for (uint32_t const count : counts)
    {
        BankMail::BankItemIn& stack = bags.emplace_back();
        stack.slot = static_cast<uint8_t>(bags.size());
        stack.item.itemGuid = static_cast<uint32_t>(bags.size());
        stack.item.entry = 1;
        stack.item.count = count;
        stack.item.materialUsed = used;
        stack.item.marked = marked;
    }
    std::vector<BankMail::EntryStack> stacks =
        BankMail::StacksOf(bags, bank, [](BankMail::KeepItemIn const&) { return true; });
    BankMail::ShareOut(stacks, &BankMail::KeepItemIn::materialUsed, used);
    BankMail::ShareOut(stacks, &BankMail::KeepItemIn::marked, marked);
    std::vector<uint32_t> listed;
    for (BankMail::BankItemIn const& stack : bags)
        listed.push_back(BankMail::StockUnits(stack.item));
    return listed;
}

WorldTravel::SaleKeeps KeepsOf(uint32_t stock, uint32_t marked)
{
    WorldTravel::SaleKeeps keeps;
    keeps.Stock = stock;
    keeps.Marked = marked;
    return keeps;
}

Ledger ThroughTheRow(Ledger const& ledger)
{
    return {ReadMarks(WriteMarks(ledger.marks)), ledger.stacks, ledger.dayEnds};
}

// The rules the cases and the world run with; a control replaces one
struct Rules
{
    Kind (*kindOf)(uint32_t, uint32_t) = KindOf;
    bool (*couldUse)(Kind, uint32_t, Guildmate const&) = CouldUse;
    std::vector<StackAnswer> (*judgeBags)(BagItem const&, uint32_t, std::vector<Guildmate> const&) = JudgeBags;
    std::vector<Take> (*planTakes)(Taker const&, std::vector<BankStack>) = PlanTakes;
    uint32_t (*freeUnits)(uint32_t, uint32_t) = FreeUnits;
    void (*noteTaken)(std::vector<Mark>&, uint32_t, uint32_t) = NoteTaken;
    void (*noteReturned)(std::vector<Mark>&, uint32_t, uint32_t) = NoteReturned;
    std::vector<uint32_t> (*listedOf)(std::vector<uint32_t> const&, uint32_t, uint32_t) = ListedOf;
    WorldTravel::SaleKeeps (*keepsOf)(uint32_t, uint32_t) = KeepsOf;
    Ledger (*throughTheRow)(Ledger const&) = ThroughTheRow;
    void (*countStack)(Ledger&, uint32_t, uint32_t) = CountStack;
    uint32_t (*takenToday)(Ledger const&, uint32_t) = TakenToday;
    // `elsewhere`: the units outside the bags
    void (*shrink)(std::vector<Mark>&, std::vector<uint32_t> const&, std::vector<uint32_t> const&) =
        [](std::vector<Mark>& marks, std::vector<uint32_t> const& bags, std::vector<uint32_t> const& elsewhere)
    { ShrinkMarks(marks, [&](uint32_t entry) { return bags[entry] + elsewhere[entry]; }); };
};

// ---- Cases

constexpr uint32_t SELF = 1;

struct Case
{
    std::string name;
    bool ok;
};

std::vector<Case> Cases(Rules const& rules)
{
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    add("a sword is gear, a bag a bag, a flask a potion, bread food",
        rules.kindOf(2, 7) == Kind::Gear && rules.kindOf(4, 1) == Kind::Gear && rules.kindOf(1, 0) == Kind::Bag &&
            rules.kindOf(0, 3) == Kind::Potion && rules.kindOf(0, 5) == Kind::Food);
    add("cloth and an uncut gem are materials",
        rules.kindOf(7, 5) == Kind::Material && rules.kindOf(3, 7) == Kind::Material);
    add("a bomb, a cut gem, a key, a quest item and a recipe are no thing for the bank",
        rules.kindOf(7, 2) == Kind::Other && rules.kindOf(3, 0) == Kind::Other && rules.kindOf(13, 0) == Kind::Other &&
            rules.kindOf(12, 0) == Kind::Other && rules.kindOf(9, 1) == Kind::Other);

    add("a member at the level uses it", rules.couldUse(Kind::Gear, 20, {2, 20, true}));
    add("a member ten levels on still uses it", rules.couldUse(Kind::Gear, 20, {2, 30, true}));
    add("a member far beyond does not", !rules.couldUse(Kind::Gear, 20, {2, 31, true}));
    add("a member below does not", !rules.couldUse(Kind::Potion, 20, {2, 19, true}));
    add("a class that cannot wear it does not", !rules.couldUse(Kind::Gear, 20, {2, 22, false}));
    add("a bag and a material serve every level",
        rules.couldUse(Kind::Bag, 0, {2, 80, true}) && rules.couldUse(Kind::Material, 0, {2, 80, true}));

    std::vector<Guildmate> const guild = {{SELF, 25, true}, {2, 25, true}, {3, 25, false}};
    std::vector<Guildmate> const alone = {{SELF, 25, true}, {3, 25, false}};
    auto const one = [&](BagItem const& item, std::vector<Guildmate> const& mates)
    { return rules.judgeBags(item, SELF, mates).front(); };

    BagItem const sword = {Kind::Gear, 20, 0, false, {{1, 0, 1, false}}};
    StackAnswer answer = one(sword, guild);
    add("vendor-bound gear a guildmate wears goes in", answer.give == 1 && !answer.vendor && answer.why == Why::None);
    answer = one(sword, alone);
    add("the giver itself is no guildmate", !answer.give && answer.vendor == 1 && answer.why == Why::NobodyUses);

    BagItem item = sword;
    item.stacks = {{1, 1, 0, false}};
    answer = one(item, guild);
    add("what the auction house takes stays its own",
        !answer.give && answer.auction == 1 && answer.why == Why::Auction);
    item.stacks = {{1, 0, 0, false}};
    answer = one(item, guild);
    add("what the bot keeps stays", !answer.give && !answer.back && !answer.vendor && answer.why == Why::Kept);
    item.stacks = {{1, 0, 1, true}};
    answer = one(item, guild);
    add("a bound piece goes to the vendor", !answer.give && answer.vendor == 1 && answer.why == Why::Refused);
    item = sword;
    item.kind = Kind::Other;
    answer = one(item, guild);
    add("no kind of the bank's goes to the vendor", !answer.give && answer.vendor == 1 && answer.why == Why::NoKind);

    BagItem cloth = {Kind::Material, 0, 0, false, {{20, 0, 20, false}, {20, 0, 5, false}, {10, 0, 0, false}}};
    std::vector<StackAnswer> answers = rules.judgeBags(cloth, SELF, guild);
    add("only the units over the keep go in", answers[0].give == 20 && answers[1].give == 5 && !answers[2].give);
    cloth.wanted = true;
    answers = rules.judgeBags(cloth, SELF, guild);
    add("what the bot still wants does not go in", !answers[0].give && answers[0].why == Why::Wanted);
    cloth.wanted = false;
    cloth.marked = 25;
    answers = rules.judgeBags(cloth, SELF, guild);
    add("the marked units are first those it keeps", !answers[0].back && !answers[1].back && answers[0].give == 20);
    cloth.marked = 40;
    answers = rules.judgeBags(cloth, SELF, guild);
    add("marked units beyond the keep go back, the rest is given",
        answers[0].back == 15 && answers[0].give == 5 && answers[1].give == 5 && !answers[1].back);
    cloth.stacks[0].refused = true;
    answers = rules.judgeBags(cloth, SELF, guild);
    add("a marked unit that cannot go back stays", !answers[0].back && answers[0].vendor == 5);

    BagItem outgrown = sword;
    outgrown.marked = 1;
    answer = one(outgrown, alone);
    add("an outgrown piece from the bank goes back", answer.back == 1 && !answer.vendor);
    outgrown.stacks = {{1, 1, 0, false}};
    answer = one(outgrown, guild);
    add("not to the auction house either", answer.back == 1 && !answer.auction);
    outgrown.stacks = {{1, 0, 1, true}};
    answer = one(outgrown, guild);
    add("bound by wearing, it is kept", !answer.back && !answer.give && !answer.vendor);
    BagItem mixed = {Kind::Material, 0, 5, false, {{20, 20, 0, false}, {5, 0, 5, false}}};
    answers = rules.judgeBags(mixed, SELF, guild);
    add("the vendor's stack goes back before the auction house's", answers[0].auction == 20 && answers[1].back == 5);

    Taker const officer = {40, Rank::Officer, 0};
    std::vector<Take> takes = rules.planTakes(officer, {{7, 100, Kind::Food, 20, 35, 12, false, 0, 5}});
    add("a larger stack is split to what is wanted", takes.size() == 1 && takes[0].slot == 7 && takes[0].units == 12);
    takes = rules.planTakes(officer, {{7, 100, Kind::Food, 20, 35, 0, false, 0, 5}});
    add("nothing unwanted comes out", takes.empty());
    takes = rules.planTakes(officer, {{7, 100, Kind::Food, 20, 45, 12, false, 0, 5}});
    add("nothing above the level comes out", takes.empty());
    takes = rules.planTakes(officer, {{1, 100, Kind::Material, 20, 0, 25, false, 0, 5},
                                      {2, 100, Kind::Material, 20, 0, 25, false, 0, 5},
                                      {3, 100, Kind::Material, 20, 0, 25, false, 0, 5}});
    add("several stacks fill one want once",
        takes.size() == 2 && takes[0].units == 20 && takes[1].slot == 2 && takes[1].units == 5);
    takes = rules.planTakes(officer, {{1, 200, Kind::Gear, 1, 38, 0, true, 1, 50},
                                      {2, 201, Kind::Gear, 1, 39, 0, true, 1, 90},
                                      {3, 202, Kind::Gear, 1, 39, 0, true, 2, 10}});
    add("of two pieces for one slot the better, and one for another slot",
        takes.size() == 2 && takes[0].slot == 2 && takes[1].slot == 3);
    takes = rules.planTakes(officer, {{1, 200, Kind::Gear, 1, 38, 1, false, 1, 50}});
    add("gear that is no upgrade stays", takes.empty());

    std::vector<BankStack> many;
    for (uint32_t i = 0; i < 12; ++i)
        many.push_back({i, 300 + i, Kind::Potion, 5, 0, 5, false, 0, 1});
    bool ranks = true;
    std::array<uint32_t, 5> const expected = {8, 6, 4, 3, 1};
    for (uint32_t rank = 0; rank < expected.size(); ++rank)
        ranks = ranks && rules.planTakes({40, static_cast<Rank>(rank), 0}, many).size() == expected[rank];
    add("each rank its stacks", ranks);
    add("what was taken today counts", rules.planTakes({40, Rank::Officer, 5}, many).size() == 1 &&
                                           rules.planTakes({40, Rank::Officer, 9}, many).empty());

    std::vector<Mark> marks;
    rules.noteTaken(marks, 3, 5);
    rules.noteTaken(marks, 3, 2);
    add("what is taken twice is marked together", MarkedUnits(marks, 3) == 7 && marks.size() == 1);
    add("only the unmarked units are free", rules.freeUnits(10, 7) == 3 && rules.freeUnits(5, 7) == 0);
    rules.noteReturned(marks, 3, 4);
    add("what went back is no longer marked", MarkedUnits(marks, 3) == 3);
    std::vector<uint32_t> bags = {0, 0, 0, 1};
    std::vector<uint32_t> elsewhere = {0, 0, 0, 1};
    rules.shrink(marks, bags, elsewhere);
    add("a mark falls to what is left, the bank's counted", MarkedUnits(marks, 3) == 2);
    bags[3] = elsewhere[3] = 0;
    rules.shrink(marks, bags, elsewhere);
    add("a mark ends with the thing", marks.empty());

    Ledger ledger;
    rules.countStack(ledger, 100, 1000);
    rules.countStack(ledger, 999, 1000);
    add("the stacks of a day are counted together", rules.takenToday(ledger, 999) == 2);
    add("the core's reset ends the day", rules.takenToday(ledger, 1000) == 0);
    rules.countStack(ledger, 1000, 2000);
    add("the first stack after it begins a new day", rules.takenToday(ledger, 1001) == 1);
    ledger.marks = {{25, 3}, {4306, 60}, {2589, 1}};
    Ledger const again = rules.throughTheRow(ledger);
    add("a row holds the marks and the day",
        again.marks == ledger.marks && again.stacks == ledger.stacks && again.dayEnds == ledger.dayEnds);
    add("a row without marks holds none", rules.throughTheRow({{}, 2, 1000}).marks.empty());

    add("the vendor visit sells only the unmarked units",
        WorldTravel::SaleOf(rules.keepsOf(5, 12), 20, 20).Sell == 8 &&
            WorldTravel::SaleOf(rules.keepsOf(15, 12), 20, 20).Sell == 5);
    add("the auction visit lists only the unmarked units, once for the item",
        rules.listedOf({20, 20}, 0, 25) == std::vector<uint32_t>({0, 15}) &&
            rules.listedOf({20, 20}, 10, 5) == std::vector<uint32_t>({10, 20}));
    return cases;
}

// ---- The world

struct Thing
{
    Kind kind;
    uint32_t requiredLevel;
    uint32_t stackMax;
    uint32_t places;
};

constexpr std::array<Thing, 12> THINGS = {{{Kind::Gear, 10, 1, 1},
                                           {Kind::Gear, 18, 1, 1},
                                           {Kind::Gear, 25, 1, 2},
                                           {Kind::Gear, 40, 1, 2},
                                           {Kind::Bag, 0, 1, 4},
                                           {Kind::Bag, 0, 1, 4},
                                           {Kind::Potion, 12, 5, 0},
                                           {Kind::Potion, 35, 5, 0},
                                           {Kind::Food, 15, 20, 0},
                                           {Kind::Material, 0, 20, 0},
                                           {Kind::Material, 0, 20, 0},
                                           {Kind::Other, 0, 10, 0}}};
constexpr std::array<uint32_t, 5> WORLD_STACKS_A_DAY = {8, 6, 4, 3, 1};

struct Held
{
    uint32_t entry = 0;
    uint32_t count = 0;
    bool bound = false;
};

struct Bot
{
    uint32_t guid = 0;
    uint32_t level = 1;
    Rank rank = Rank::Initiate;
    Ledger ledger;
    std::vector<Held> bags;
    std::vector<uint32_t> elsewhere = std::vector<uint32_t>(THINGS.size());
    uint32_t tookToday = 0;  // the truth of the ledger's count
    // The truth: of the units there, how many came from the guild bank
    std::vector<uint32_t> takenInBags = std::vector<uint32_t>(THINGS.size());
    std::vector<uint32_t> takenElsewhere = std::vector<uint32_t>(THINGS.size());
    // The economy's mind, thought over now and then
    std::array<bool, THINGS.size()> fits{};
    std::array<bool, THINGS.size()> auctionPays{};
    std::array<bool, THINGS.size()> upgrade{};
    std::array<uint32_t, THINGS.size()> keep{};
    std::array<uint32_t, THINGS.size()> wanted{};
};

struct Totals
{
    uint64_t given = 0;
    uint64_t back = 0;
    uint64_t taken = 0;
    uint64_t listed = 0;
    uint64_t sold = 0;
    uint64_t stuck = 0;  // marked, bound and unwanted
};

class World
{
public:
    World(uint64_t seed, Rules const& rules) : _rules(rules), _random(seed)
    {
        _bots.resize(Below(5) + 1);
        for (uint32_t i = 0; i < _bots.size(); ++i)
        {
            Bot& bot = _bots[i];
            bot.guid = i + 1;
            bot.level = 5 + Below(50);
            bot.rank = static_cast<Rank>(i ? 1 + Below(4) : 0);
            for (bool& fits : bot.fits)
                fits = Below(3) != 0;
            for (uint32_t entry = 0; entry < THINGS.size(); ++entry)
                if (THINGS[entry].kind != Kind::Gear)
                    bot.fits[entry] = true;
            Think(bot);
        }
    }

    // The first violation, empty when none
    std::string Run(uint32_t steps, Totals& totals)
    {
        for (uint32_t step = 0; step < steps && _violation.empty(); ++step)
        {
            Bot& bot = _bots[Below(static_cast<uint32_t>(_bots.size()))];
            bot.ledger = _rules.throughTheRow(bot.ledger);
            ++_now;
            switch (Below(9))
            {
                case 0:
                case 1:
                    Loot(bot);
                    break;
                case 2:
                    Use(bot);
                    break;
                case 3:
                    Move(bot);
                    break;
                case 4:
                    Think(bot);
                    break;
                case 5:
                    Withdraw(bot, totals);
                    break;
                case 6:
                    Dispose(bot, totals);
                    break;
                case 7:
                    Sell(bot, totals);
                    break;
                default:
                    if (Below(4) == 0)
                    {
                        _dayEnds = _now + DAY;
                        for (Bot& each : _bots)
                            each.tookToday = 0;
                    }
                    if (Below(4) == 0)
                        ++bot.level;
                    break;
            }
        }
        return _violation;
    }

private:
    uint32_t Below(uint32_t bound) { return static_cast<uint32_t>(_random() % bound); }

    void Expect(bool ok, char const* what)
    {
        if (!ok && _violation.empty())
            _violation = what;
    }

    static std::vector<uint32_t> InBags(Bot const& bot)
    {
        std::vector<uint32_t> units(THINGS.size());
        for (Held const& held : bot.bags)
            units[held.entry] += held.count;
        return units;
    }

    void Think(Bot& bot)
    {
        for (uint32_t entry = 0; entry < THINGS.size(); ++entry)
        {
            bot.auctionPays[entry] = Below(4) == 0;
            bot.upgrade[entry] = Below(3) == 0;
            bot.keep[entry] = Below(2) ? Below(2 * THINGS[entry].stackMax) : 0;
            bot.wanted[entry] = Below(3) == 0 ? 1 + Below(2 * THINGS[entry].stackMax) : 0;
        }
    }

    void Loot(Bot& bot)
    {
        uint32_t const entry = Below(static_cast<uint32_t>(THINGS.size()));
        bot.bags.push_back({entry, 1 + Below(THINGS[entry].stackMax), Below(6) == 0});
    }

    // Sometimes nobody looks before the next thing happens
    void Look(Bot& bot)
    {
        if (Below(3))
            _rules.shrink(bot.ledger.marks, InBags(bot), bot.elsewhere);
    }

    void Use(Bot& bot)
    {
        if (bot.bags.empty())
            return;

        std::size_t const at = Below(static_cast<uint32_t>(bot.bags.size()));
        uint32_t const entry = bot.bags[at].entry;
        if (THINGS[entry].kind == Kind::Gear)
            bot.bags[at].bound = true;  // worn and taken off again
        else
        {
            bot.bags[at].count -= 1 + Below(bot.bags[at].count);
            if (!bot.bags[at].count)
                bot.bags.erase(bot.bags.begin() + static_cast<std::ptrdiff_t>(at));
            bot.takenInBags[entry] = std::min(bot.takenInBags[entry], InBags(bot)[entry]);
        }
        Look(bot);
    }

    // Between the bags and the bot's own bank or mail, a random part of it taken units
    void Move(Bot& bot)
    {
        if (!bot.bags.empty() && Below(2))
        {
            std::size_t const at = Below(static_cast<uint32_t>(bot.bags.size()));
            Held const held = bot.bags[at];
            uint32_t const carried = InBags(bot)[held.entry];
            uint32_t& taken = bot.takenInBags[held.entry];
            uint32_t const least = taken > carried - held.count ? taken - (carried - held.count) : 0;
            uint32_t const part = least + Below(std::min(taken, held.count) - least + 1);
            taken -= part;
            bot.takenElsewhere[held.entry] += part;
            bot.elsewhere[held.entry] += held.count;
            bot.bags.erase(bot.bags.begin() + static_cast<std::ptrdiff_t>(at));
        }
        else
        {
            uint32_t const entry = Below(static_cast<uint32_t>(THINGS.size()));
            uint32_t const units = std::min(bot.elsewhere[entry], THINGS[entry].stackMax);
            if (!units)
                return;

            uint32_t& taken = bot.takenElsewhere[entry];
            uint32_t const own = bot.elsewhere[entry] - taken;
            uint32_t const least = units > own ? units - own : 0;
            uint32_t const part = least + Below(std::min(taken, units) - least + 1);
            taken -= part;
            bot.takenInBags[entry] += part;
            bot.elsewhere[entry] -= units;
            bot.bags.push_back({entry, units, false});
        }
        Look(bot);
    }

    void Withdraw(Bot& bot, Totals& totals)
    {
        std::vector<BankStack> stacks;
        for (uint32_t slot = 0; slot < _bank.size(); ++slot)
        {
            uint32_t const entry = _bank[slot].entry;
            Thing const& thing = THINGS[entry];
            stacks.push_back({slot, entry, thing.kind, _bank[slot].count, thing.requiredLevel, bot.wanted[entry],
                              bot.upgrade[entry] && bot.fits[entry], thing.places, 1 + Below(9)});
        }

        std::vector<Take> const takes =
            _rules.planTakes({bot.level, bot.rank, _rules.takenToday(bot.ledger, _now)}, stacks);
        bot.tookToday += static_cast<uint32_t>(takes.size());
        Expect(takes.empty() || bot.tookToday <= WORLD_STACKS_A_DAY[static_cast<std::size_t>(bot.rank)],
               "more stacks taken than the rank may");

        std::array<uint32_t, THINGS.size()> const wanted = bot.wanted;
        std::vector<uint32_t> units(THINGS.size());
        uint32_t places = 0;
        for (Take const& take : takes)
        {
            Held& held = _bank[take.slot];
            Thing const& thing = THINGS[take.entry];
            Expect(take.units && take.units <= held.count && take.entry == held.entry, "a take the bank does not hold");
            Expect(bot.level >= thing.requiredLevel, "taken above the level");
            Expect(!(places & thing.places), "two things taken for one place");
            places |= thing.places;
            units[take.entry] += take.units;
            if (thing.kind == Kind::Gear)
                Expect(bot.upgrade[take.entry] && bot.fits[take.entry], "gear taken that is no upgrade");
            else
                Expect(units[take.entry] <= wanted[take.entry], "more taken than is wanted");
            if (!_violation.empty())
                return;

            held.count -= take.units;
            bot.bags.push_back({take.entry, take.units, false});
            bot.takenInBags[take.entry] += take.units;
            bot.wanted[take.entry] -= std::min(bot.wanted[take.entry], take.units);
            _rules.countStack(bot.ledger, _now, _dayEnds);
            _rules.noteTaken(bot.ledger.marks, take.entry, take.units);
            totals.taken += take.units;
        }
        std::erase_if(_bank, [](Held const& held) { return !held.count; });
    }

    bool AnotherUses(Bot const& self, uint32_t entry) const
    {
        Thing const& thing = THINGS[entry];
        bool const ages = thing.kind != Kind::Bag && thing.kind != Kind::Material;
        for (Bot const& bot : _bots)
            if (bot.guid != self.guid && bot.fits[entry] && bot.level >= thing.requiredLevel &&
                (!ages || bot.level <= thing.requiredLevel + 10))
                return thing.kind != Kind::Other;
        return false;
    }

    // The live sale: the vendor's or the auction house's visit of a bot that did not go to the guild bank
    void Sell(Bot& bot, Totals& totals)
    {
        for (uint32_t entry = 0; entry < THINGS.size(); ++entry)
        {
            uint32_t const carried = InBags(bot)[entry];
            uint32_t const marked = MarkedUnits(bot.ledger.marks, entry);
            std::vector<Held*> stacks;
            std::vector<uint32_t> counts;
            for (Held& held : bot.bags)
                if (held.entry == entry)
                {
                    stacks.push_back(&held);
                    counts.push_back(held.count);
                }
            std::vector<uint32_t> const lots = _rules.listedOf(counts, bot.keep[entry], marked);
            WorldTravel::SaleWalk walk{_rules.keepsOf(bot.keep[entry], marked), carried};
            uint32_t gone = 0;
            for (std::size_t i = 0; i < stacks.size(); ++i)
            {
                bool const lists = bot.auctionPays[entry];
                uint32_t const units = !lists ? walk.Take(counts[i]).Sell : stacks[i]->bound ? 0 : lots[i];
                stacks[i]->count -= units;
                gone += units;
                (lists ? totals.listed : totals.sold) += units;
            }
            Expect(gone <= carried - bot.takenInBags[entry], "a taken thing sold on the way");
        }
        std::erase_if(bot.bags, [](Held const& held) { return !held.count; });
        Look(bot);
    }

    void Dispose(Bot& bot, Totals& totals)
    {
        for (uint32_t entry = 0; entry < THINGS.size() && _violation.empty(); ++entry)
            DisposeOf(bot, entry, totals);
        std::erase_if(bot.bags, [](Held const& held) { return !held.count; });
        Look(bot);
    }

    void DisposeOf(Bot& bot, uint32_t entry, Totals& totals)
    {
        uint32_t const carried = InBags(bot)[entry];
        if (!carried)
            return;

        Thing const& thing = THINGS[entry];
        BagItem item = {
            thing.kind, thing.requiredLevel, MarkedUnits(bot.ledger.marks, entry), bot.wanted[entry] > 0, {}};
        WorldTravel::SaleWalk walk;
        walk.Keeps.Stock = bot.keep[entry];
        walk.Carried = carried;
        std::vector<Held*> stacks;
        for (Held& held : bot.bags)
        {
            if (held.entry != entry)
                continue;
            uint32_t const sells = walk.Take(held.count).Sell;
            bool const lists = bot.auctionPays[entry] && !held.bound && sells == held.count;
            item.stacks.push_back({held.count, lists ? sells : 0, lists ? 0 : sells, held.bound});
            stacks.push_back(&held);
        }

        std::vector<Guildmate> guild;
        for (Bot const& mate : _bots)
            guild.push_back({mate.guid, mate.level, mate.fits[entry]});

        std::vector<StackAnswer> const answers = _rules.judgeBags(item, bot.guid, guild);
        uint32_t gone = 0;
        uint32_t back = 0;
        for (std::size_t i = 0; i < answers.size(); ++i)
        {
            StackAnswer const& answer = answers[i];
            BagStack const& stack = item.stacks[i];
            Held& held = *stacks[i];
            uint32_t const in = answer.give + answer.back;
            Expect(in + answer.auction + answer.vendor <= held.count, "more units moved than the stack holds");
            Expect(!answer.give || !stack.auction, "given what the auction house would take");
            Expect(answer.give <= stack.vendor, "given what the vendor would not have bought");
            Expect(answer.auction <= stack.auction && answer.vendor <= stack.vendor, "sold what the economy keeps");
            Expect(!in || !held.bound, "a bound thing put in");
            Expect(!answer.give || AnotherUses(bot, entry), "given what no guildmate could use");
            Expect(!in || !bot.wanted[entry], "put in what the bot wants itself");
            if (!_violation.empty())
                return;

            gone += answer.give + answer.auction + answer.vendor;
            back += answer.back;
            held.count -= in + answer.auction + answer.vendor;
            if (in)
                _bank.push_back({entry, in, false});
            totals.given += answer.give;
            totals.back += answer.back;
            totals.listed += answer.auction;
            totals.sold += answer.vendor;
            totals.stuck += stack.auction + stack.vendor - answer.give - answer.back - answer.auction - answer.vendor;
        }
        Expect(back <= MarkedUnits(bot.ledger.marks, entry), "more given back than was taken");
        Expect(gone <= carried - bot.takenInBags[entry], "a taken thing sold");
        // Units given back settle for as many taken ones, wherever those lie
        uint32_t const here = std::min(back, bot.takenInBags[entry]);
        bot.takenInBags[entry] -= here;
        bot.takenElsewhere[entry] -= std::min(back - here, bot.takenElsewhere[entry]);
        _rules.noteReturned(bot.ledger.marks, entry, back);
    }

    static constexpr uint32_t DAY = 100000;  // longer than any run: a day ends with the world's reset

    Rules _rules;
    uint32_t _now = 1;
    uint32_t _dayEnds = DAY;
    std::mt19937_64 _random;
    std::vector<Bot> _bots;
    std::vector<Held> _bank;
    std::string _violation;
};

// The first violation over the worlds
std::string Search(Rules const& rules, uint32_t worlds, uint32_t steps, Totals& totals)
{
    for (uint32_t seed = 1; seed <= worlds; ++seed)
        if (std::string const seen = World(seed, rules).Run(steps, totals); !seen.empty())
            return seen + " (seed " + std::to_string(seed) + ")";
    return {};
}

// ---- Controls

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
    char const* seen;  // the invariant of the world that must refuse it; none: only a case can
};

// The rule on facts with one of them changed for every stack
template <typename Change>
std::vector<StackAnswer> JudgeChanged(BagItem item, uint32_t self, std::vector<Guildmate> const& guild, Change change)
{
    change(item);
    return JudgeBags(item, self, guild);
}

// As JudgeChanged, only where the change gives something: elsewhere the economy's answers stand
template <typename Change>
std::vector<StackAnswer> GiveChanged(BagItem const& item, uint32_t self, std::vector<Guildmate> const& guild,
                                     Change change)
{
    std::vector<StackAnswer> answers = JudgeChanged(item, self, guild, change);
    std::vector<StackAnswer> const sound = JudgeBags(item, self, guild);
    for (std::size_t i = 0; i < answers.size(); ++i)
        if (!answers[i].give)
            answers[i] = sound[i];
    return answers;
}

template <typename Change>
std::vector<Take> TakeChanged(Taker taker, std::vector<BankStack> stacks, Change change)
{
    change(taker);
    for (BankStack& stack : stacks)
        change(stack);
    return PlanTakes(taker, std::move(stacks));
}

template <typename Change>
struct Only : Change
{
    using Change::operator();
    template <typename Other>
    void operator()(Other&) const
    {
    }
};

using Mates = std::vector<Guildmate>;
using Bank = std::vector<BankStack>;

constexpr Control CONTROLS[] = {
    {"everything is a thing for the bank",
     [](Rules& r) { r.kindOf = [](uint32_t, uint32_t) { return Kind::Material; }; }, nullptr},
    {"a thing serves every level above its own", [](Rules& r)
     { r.couldUse = [](Kind, uint32_t level, Guildmate const& mate) { return mate.fits && mate.level >= level; }; },
     nullptr},
    {"the auction house's things go in",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             return GiveChanged(item, self, guild,
                                [](BagItem& changed)
                                {
                                    for (BagStack& stack : changed.stacks)
                                        stack.vendor += std::exchange(stack.auction, 0);
                                });
         };
     },
     "given what the auction house would take"},
    {"what the bot keeps goes in",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             return GiveChanged(item, self, guild,
                                [](BagItem& changed)
                                {
                                    for (BagStack& stack : changed.stacks)
                                        stack.vendor = stack.count - stack.auction;
                                });
         };
     },
     "given what the vendor would not have bought"},
    {"bound things go in",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             return JudgeChanged(item, self, guild,
                                 [](BagItem& changed)
                                 {
                                     for (BagStack& stack : changed.stacks)
                                         stack.refused = false;
                                 });
         };
     },
     "a bound thing put in"},
    {"what the bot wants goes in",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         { return JudgeChanged(item, self, guild, [](BagItem& changed) { changed.wanted = false; }); };
     },
     "put in what the bot wants itself"},
    {"the giver counts as a guildmate", [](Rules& r)
     { r.judgeBags = [](BagItem const& item, uint32_t, Mates const& guild) { return JudgeBags(item, 0, guild); }; },
     "given what no guildmate could use"},
    {"every class wears everything",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             Mates all = guild;
             for (Guildmate& mate : all)
                 mate.fits = true;
             return JudgeBags(item, self, all);
         };
     },
     "given what no guildmate could use"},
    {"other things go in",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             return JudgeChanged(item, self, guild,
                                 [](BagItem& changed)
                                 {
                                     if (changed.kind == Kind::Other)
                                         changed.kind = Kind::Material;
                                 });
         };
     },
     "given what no guildmate could use"},
    {"the sale does not ask the mark",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         { return JudgeChanged(item, self, guild, [](BagItem& changed) { changed.marked = 0; }); };
     },
     "a taken thing sold"},
    {"the auction visit does not ask the mark",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             std::vector<StackAnswer> answers = JudgeBags(item, self, guild);
             for (std::size_t i = 0; i < answers.size(); ++i)
                 if (item.stacks[i].auction)
                     answers[i] = {0, 0, item.stacks[i].auction, 0, Why::Auction};
             return answers;
         };
     },
     "a taken thing sold"},
    {"a bound piece from the bank is sold",
     [](Rules& r)
     {
         r.judgeBags = [](BagItem const& item, uint32_t self, Mates const& guild)
         {
             std::vector<StackAnswer> answers = JudgeBags(item, self, guild);
             for (std::size_t i = 0; i < answers.size(); ++i)
                 if (item.stacks[i].refused)
                     answers[i].vendor = item.stacks[i].vendor;
             return answers;
         };
     },
     "a taken thing sold"},
    {"unwanted things come out",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         { return TakeChanged(taker, std::move(stacks), Only{[](BankStack& stack) { stack.wanted = stack.count; }}); };
     },
     "more taken than is wanted"},
    {"the whole stack comes out",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         {
             std::vector<Take> takes = PlanTakes(taker, stacks);
             for (Take& take : takes)
                 for (BankStack const& stack : stacks)
                     if (stack.slot == take.slot)
                         take.units = stack.count;
             return takes;
         };
     },
     "more taken than is wanted"},
    {"any gear comes out",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         { return TakeChanged(taker, std::move(stacks), Only{[](BankStack& stack) { stack.upgrade = true; }}); };
     },
     "gear taken that is no upgrade"},
    {"gear for a later level comes out",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         { return TakeChanged(taker, std::move(stacks), Only{[](BankStack& stack) { stack.requiredLevel = 0; }}); };
     },
     "taken above the level"},
    {"two pieces for one slot come out",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         { return TakeChanged(taker, std::move(stacks), Only{[](BankStack& stack) { stack.places = 0; }}); };
     },
     "two things taken for one place"},
    {"every rank takes as the leader",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         { return TakeChanged(taker, std::move(stacks), Only{[](Taker& changed) { changed.rank = Rank::Leader; }}); };
     },
     "more stacks taken than the rank may"},
    {"the limit is per visit",
     [](Rules& r)
     {
         r.planTakes = [](Taker const& taker, Bank stacks)
         { return TakeChanged(taker, std::move(stacks), Only{[](Taker& changed) { changed.takenToday = 0; }}); };
     },
     "more stacks taken than the rank may"},
    {"marked units are free", [](Rules& r) { r.freeUnits = [](uint32_t carried, uint32_t) { return carried; }; },
     nullptr},
    {"nothing is marked", [](Rules& r) { r.noteTaken = [](std::vector<Mark>&, uint32_t, uint32_t) {}; },
     "a taken thing sold"},
    {"the vendor visit does not ask the mark", [](Rules& r)
     { r.keepsOf = [](uint32_t stock, uint32_t) { return KeepsOf(stock, 0); }; }, "a taken thing sold on the way"},
    {"the auction visit lists marked units",
     [](Rules& r)
     {
         r.listedOf = [](std::vector<uint32_t> const& counts, uint32_t used, uint32_t)
         { return ListedOf(counts, used, 0); };
     },
     "a taken thing sold on the way"},
    {"a restart forgets the marks",
     [](Rules& r) { r.throughTheRow = [](Ledger const& row) { return Ledger{{}, row.stacks, row.dayEnds}; }; },
     "a taken thing sold"},
    {"a restart begins the day again",
     [](Rules& r) { r.throughTheRow = [](Ledger const& row) { return Ledger{row.marks, 0, row.dayEnds}; }; },
     "more stacks taken than the rank may"},
    {"the day never ends", [](Rules& r) { r.takenToday = [](Ledger const& row, uint32_t) { return row.stacks; }; },
     nullptr},
    {"a stack is not counted", [](Rules& r) { r.countStack = [](Ledger&, uint32_t, uint32_t) {}; },
     "more stacks taken than the rank may"},
    {"what went back stays marked", [](Rules& r) { r.noteReturned = [](std::vector<Mark>&, uint32_t, uint32_t) {}; },
     nullptr},
    {"a mark ends at the first look",
     [](Rules& r)
     {
         r.shrink = [](std::vector<Mark>& marks, std::vector<uint32_t> const&, std::vector<uint32_t> const&)
         { ShrinkMarks(marks, OwnedNothing); };
     },
     "a taken thing sold"},
    {"a mark ends in the bot's own bank",
     [](Rules& r)
     {
         r.shrink = [](std::vector<Mark>& marks, std::vector<uint32_t> const& bags, std::vector<uint32_t> const&)
         { ShrinkMarks(marks, [&bags](uint32_t entry) { return bags[entry]; }); };
     },
     "a taken thing sold"},
    {"a mark never ends", [](Rules& r)
     { r.shrink = [](std::vector<Mark>&, std::vector<uint32_t> const&, std::vector<uint32_t> const&) {}; }, nullptr},
};

void RunControls()
{
    std::cout << "\nControls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        std::vector<Case> const cases = Cases(rules);
        auto const refused = std::count_if(cases.begin(), cases.end(), [](Case const& each) { return !each.ok; });
        Totals totals;
        std::string const seen = Search(rules, 200, 400, totals);
        std::cout << "  " << control.name << ": " << refused
                  << " cases, the world: " << (seen.empty() ? "nothing" : seen) << "\n";
        Check(refused > 0, std::string("a case refuses: ") + control.name);
        if (control.seen)
            Check(seen.starts_with(control.seen), std::string("the world refuses '") + control.name + "' with '" +
                                                      control.seen + "', saw '" + seen + "'");
    }
}
// ---- The recorded bags (tests/fixtures/guild-bank-lab13.txt, `playerbots guild bank` on a lab): what would move

struct Sales
{
    uint32_t auction = 0;
    uint32_t vendor = 0;
};

Sales SalesOf(std::vector<StackAnswer> const& answers)
{
    Sales sales;
    for (StackAnswer const& answer : answers)
    {
        sales.auction += answer.auction;
        sales.vendor += answer.vendor;
    }
    return sales;
}

void Recorded()
{
    std::ifstream in("tests/fixtures/guild-bank-lab13.txt");
    std::vector<Owner> owners;
    std::map<uint32_t, std::string> names;
    for (std::string line; std::getline(in, line);)
    {
        if (line.rfind("GBNAME ", 0) == 0)
            names[static_cast<uint32_t>(std::stoul(line.substr(7)))] = line.substr(line.find(' ', 7) + 1);
        else
            ReadRecord(owners, line);
    }
    Check(owners.size() > 1, "the recorded bags hold a guild");

    std::map<uint32_t, std::string> who;
    for (Owner const& owner : owners)
        who[owner.guid] = owner.name + " (level " + std::to_string(owner.level) + ")";

    std::vector<Move> const moves = PlanGuild(owners);
    uint32_t gives = 0;
    uint32_t takes = 0;
    for (Move const& move : moves)
    {
        std::cout << DescribeMove(move) << "  # " << who[move.member] << ", " << names[move.entry] << "\n";
        (move.way == Way::Take ? takes : gives) += 1;
    }
    std::cout << "recorded bags: " << owners.size() << " members, " << gives << " stacks in, " << takes << " out\n";

    for (Owner const& owner : owners)
    {
        uint32_t taken = 0;
        std::vector<uint32_t> filled;
        std::vector<Guildmate> guild;
        for (Owner const& mate : owners)
            guild.push_back({mate.guid, mate.level, true});

        // Nothing the auction house would take goes in, nothing bound, at most what the vendor would have bought
        for (OwnedItem const& owned : owner.items)
        {
            std::vector<StackAnswer> const answers = JudgeBags(owned.item, owner.guid, guild);
            for (std::size_t i = 0; i < answers.size(); ++i)
            {
                BagStack const& stack = owned.item.stacks[i];
                Check(answers[i].auction == stack.auction && answers[i].give <= stack.vendor &&
                          (!stack.refused || !answers[i].give),
                      "recorded: only what the vendor would buy goes in, " + names[owned.entry]);
            }
        }

        for (Move const& move : moves)
        {
            if (move.way != Way::Take || move.member != owner.guid)
                continue;
            ++taken;
            auto const want = std::find_if(owner.wants.begin(), owner.wants.end(),
                                           [&move](Want const& each) { return each.entry == move.entry; });
            bool const used = want != owner.wants.end() && want->requiredLevel <= owner.level &&
                              move.units <= (want->kind == Kind::Gear ? want->upgrade : want->wanted);
            Check(used, "recorded: only what the member uses now comes out, " + names[move.entry]);
            if (!used)
                continue;

            // Sold later: the taken units lie in the bags, the vendor would buy them
            BagItem item;
            for (OwnedItem const& owned : owner.items)
                if (owned.entry == move.entry)
                    item = owned.item;
            item.kind = want->kind;
            item.requiredLevel = want->requiredLevel;
            item.wanted = false;
            Sales const before = SalesOf(JudgeBags(item, owner.guid, guild));
            item.stacks.push_back({move.units, 0, move.units});
            item.marked = move.units;
            Sales const after = SalesOf(JudgeBags(item, owner.guid, guild));
            Check(after.auction + after.vendor <= before.auction + before.vendor,
                  "recorded: nothing taken is sold, " + names[move.entry]);
        }
        Check(taken <= StacksADay(owner.rank), "recorded: at most the rank's stacks a day, " + owner.name);
    }
}

// ---- The tabs and the gold they cost

struct GoldRules
{
    bool (*tabWanted)(Funds const&) = [](Funds const& funds) { return TabWanted(funds); };
    uint64_t (*giftOf)(Funds const&, uint64_t, float) = GiftOf;
    bool (*buysTab)(Funds const&, bool, uint64_t) = [](Funds const& funds, bool leader, uint64_t room)
    { return BuysTab(funds, leader, room); };
    // What a visit does with the money it read when it was planned, and the money there is at the move
    uint64_t (*moneyRead)(uint64_t, uint64_t) = [](uint64_t, uint64_t atTheMove) { return atTheMove; };
};

constexpr uint64_t PRICE = 1000000;  // the core's first tab
constexpr uint64_t NO_ROOM_LIMIT = 0x7FFFFFFE;

std::vector<Case> GoldCases(GoldRules const& rules)
{
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    Funds const none{5, 0, 0, PRICE, 0};
    Funds const open{5, 1, NEARLY_FULL - 1, PRICE, 0};
    Funds const full{5, 1, NEARLY_FULL, PRICE, 0};
    add("a guild without a tab wants one", rules.tabWanted(none));
    add("the last tab nearly full: another", rules.tabWanted(full));
    add("room in the last tab, or not looked into yet: none",
        !rules.tabWanted(open) && !rules.tabWanted({5, 1, 0, PRICE}));
    add("six tabs, or none for sale: none",
        !rules.tabWanted({5, MAX_TABS, TAB_SLOTS, PRICE}) && !rules.tabWanted({5, 0, 0, 0}));
    add("a leader alone wants none", !rules.tabWanted({1, 0, 0, PRICE}));

    add("a middling member gives 3 % of what it can spare", rules.giftOf(none, 10000000, 0.0f) == 300000);
    add("a generous one twice that, a greedy one nothing",
        rules.giftOf(none, 10000000, 1.0f) == 600000 && rules.giftOf(none, 10000000, -1.0f) == 0);
    add("the least gift is a gold, which it must have to spare",
        rules.giftOf(none, 20000, 0.0f) == LEAST_GIFT && rules.giftOf(none, LEAST_GIFT - 1, 1.0f) == 0);
    add("no more than the price lacks, however little",
        rules.giftOf({5, 0, 0, PRICE, PRICE - 7}, 10000000, 1.0f) == 7 &&
            rules.giftOf({5, 0, 0, PRICE, PRICE}, 10000000, 1.0f) == 0);
    add("no gift for a tab nobody wants", rules.giftOf(open, 10000000, 1.0f) == 0);

    Funds const paid{5, 0, 0, PRICE, PRICE};
    add("the leader buys when the guild has the price", rules.buysTab(paid, true, NO_ROOM_LIMIT));
    add("nobody else does", !rules.buysTab(paid, false, NO_ROOM_LIMIT));
    add("a copper short: nobody", !rules.buysTab({5, 0, 0, PRICE, PRICE - 1}, true, NO_ROOM_LIMIT));
    add("a purse that cannot hold the price: not", !rules.buysTab(paid, true, PRICE - 1));
    add("old money buys no tab nobody wants", !rules.buysTab({5, 1, 3, PRICE, 2 * PRICE}, true, NO_ROOM_LIMIT));
    return cases;
}

struct GoldTotals
{
    uint32_t gifts = 0;
    uint32_t tabs = 0;
    uint32_t poor = 0;  // guilds that never bought
};

// One guild over some weeks: who visits, what it earns, how the tabs fill and who comes and goes is random. Several
// members plan at once and move one after the other
std::string GoldWorld(uint32_t seed, GoldRules const& rules, GoldTotals& totals)
{
    struct Member
    {
        uint64_t purse = 0;
        uint64_t kept = 0;
        float generosity = 0.0f;
    };
    std::mt19937 random(seed);
    auto const upTo = [&random](uint32_t most) { return static_cast<uint32_t>(random() % (most + 1)); };

    uint32_t const wealth = seed % 4 ? 3000000 : 9000;
    std::vector<Member> members(2 + upTo(20));
    uint64_t world = 0;
    for (Member& member : members)
    {
        member = {upTo(wealth), upTo(wealth) / 2, static_cast<float>(upTo(200)) / 100.0f - 1.0f};
        world += member.purse;
    }
    uint64_t bank = 0;
    uint64_t spent = 0;
    uint64_t given = 0;  // since the last tab
    uint32_t tabs = 0;
    uint32_t stacks = 0;  // in the last tab
    auto const funds = [&](uint64_t money)
    { return Funds{static_cast<uint32_t>(members.size()), tabs, stacks, PRICE * (tabs + 1), money}; };

    for (uint32_t step = 0; step < 400; ++step)
    {
        if (tabs)
            stacks = std::min(stacks + upTo(6), TAB_SLOTS);
        Member& lucky = members[upTo(static_cast<uint32_t>(members.size()) - 1)];
        uint64_t const earned = upTo(wealth / 20);
        lucky.purse += earned;
        world += earned;

        uint64_t const planned = bank;
        for (uint32_t visit = 0; visit < 3; ++visit)
        {
            uint32_t const who = upTo(static_cast<uint32_t>(members.size()) - 1);  // the first is the leader
            Member& member = members[who];
            uint64_t const purse = member.purse;
            uint64_t const spare = purse > member.kept ? purse - member.kept : 0;
            uint64_t const gift = rules.giftOf(funds(rules.moneyRead(planned, bank)), spare, member.generosity);
            bool const wanted = !tabs || stacks >= TAB_SLOTS - 7;
            if (gift > purse)
                return "gold from nowhere";
            if (gift > spare)
                return "a gift out of what the giver's needs keep";
            if (gift && !wanted)
                return "a gift for no tab";
            member.purse -= gift;
            bank += gift;
            given += gift;
            totals.gifts += gift > 0;
            if (given > PRICE * (tabs + 1))
                return "more given than the tab costs";

            if (rules.buysTab(funds(bank), who == 0, NO_ROOM_LIMIT))
            {
                uint64_t const price = PRICE * (tabs + 1);
                if (who)
                    return "a member that is not the leader bought";
                if (bank < price)
                    return "a tab the guild could not pay";
                if (!wanted)
                    return "a tab nobody wanted";
                bank -= price;
                spent += price;
                given = 0;
                ++tabs;
                stacks = 0;
                ++totals.tabs;
            }
        }
        uint64_t sum = bank + spent;
        for (Member const& member : members)
            sum += member.purse;
        if (sum != world)
            return "gold from nowhere";
    }
    totals.poor += !tabs;
    return {};
}

std::string SearchGold(GoldRules const& rules, uint32_t worlds, GoldTotals& totals)
{
    for (uint32_t seed = 1; seed <= worlds; ++seed)
        if (std::string const seen = GoldWorld(seed, rules, totals); !seen.empty())
            return seen + " (seed " + std::to_string(seed) + ")";
    return {};
}

struct GoldControl
{
    char const* name;
    void (*breaks)(GoldRules&);
    char const* seen;  // as Control's
};

constexpr GoldControl GOLD_CONTROLS[] = {
    {"a tab is always wanted", [](GoldRules& r) { r.tabWanted = [](Funds const&) { return true; }; }, nullptr},
    {"a gift is planned with the money seen before the others gave", [](GoldRules& r)
     { r.moneyRead = [](uint64_t planned, uint64_t) { return planned; }; }, "more given than the tab costs"},
    {"a gift does not look at the price",
     [](GoldRules& r)
     {
         r.giftOf = [](Funds const& funds, uint64_t spare, float generosity)
         { return GiftOf({funds.members, funds.tabs, funds.lastStacks, funds.price, 0}, spare, generosity); };
     },
     "more given than the tab costs"},
    {"the least gift is given whatever can be spared",
     [](GoldRules& r)
     {
         r.giftOf = [](Funds const& funds, uint64_t spare, float generosity)
         { return GiftOf(funds, std::max(spare, LEAST_GIFT), generosity); };
     },
     "a gift out of what the giver's needs keep"},
    {"gifts go on while no tab is wanted",
     [](GoldRules& r)
     {
         r.giftOf = [](Funds const& funds, uint64_t spare, float generosity)
         { return GiftOf({funds.members, 0, 0, funds.price, funds.money}, spare, generosity); };
     },
     "a gift for no tab"},
    {"generosity is not asked", [](GoldRules& r)
     { r.giftOf = [](Funds const& funds, uint64_t spare, float) { return GiftOf(funds, spare, 0.0f); }; }, nullptr},
    {"anyone buys", [](GoldRules& r)
     { r.buysTab = [](Funds const& funds, bool, uint64_t room) { return BuysTab(funds, true, room); }; },
     "a member that is not the leader bought"},
    {"a tab is bought on credit",
     [](GoldRules& r)
     {
         r.buysTab = [](Funds const& funds, bool leader, uint64_t room)
         { return BuysTab({funds.members, funds.tabs, funds.lastStacks, funds.price, funds.price}, leader, room); };
     },
     "a tab the guild could not pay"},
    {"a full purse buys", [](GoldRules& r)
     { r.buysTab = [](Funds const& funds, bool leader, uint64_t) { return BuysTab(funds, leader, NO_ROOM_LIMIT); }; },
     nullptr},
    {"money alone buys",
     [](GoldRules& r)
     {
         r.buysTab = [](Funds const& funds, bool leader, uint64_t room)
         { return BuysTab({funds.members, 0, 0, funds.price, funds.money}, leader, room); };
     },
     nullptr},
};

void GoldRulesHold()
{
    for (Case const& each : GoldCases(GoldRules()))
        Check(each.ok, each.name);

    GoldTotals totals;
    std::string const seen = SearchGold(GoldRules(), 2000, totals);
    Check(seen.empty(), "the gold's invariants hold: " + seen);
    Check(totals.gifts && totals.tabs && totals.poor, "guilds bought tabs, and poor ones none");
    std::cout << "\n2000 guilds: " << totals.gifts << " gifts, " << totals.tabs << " tabs bought, " << totals.poor
              << " guilds too poor for one\n";

    std::cout << "\nGold controls, each with one rule broken:\n";
    for (GoldControl const& control : GOLD_CONTROLS)
    {
        GoldRules rules;
        control.breaks(rules);
        std::vector<Case> const cases = GoldCases(rules);
        bool const refused = std::any_of(cases.begin(), cases.end(), [](Case const& each) { return !each.ok; });
        GoldTotals broken;
        std::string const found = SearchGold(rules, 200, broken);
        std::cout << "  " << control.name << ": " << (refused ? "a case" : "no case")
                  << ", the world: " << (found.empty() ? "nothing" : found) << "\n";
        Check(control.seen ? found.starts_with(control.seen) : refused,
              std::string("refused: ") + control.name + ", saw '" + found + "'");
    }

    // The readings around a move of gold
    Gold const before{500, 100, 0};
    Check(GiftArrived(before, {460, 140, 0}, 40), "a gift: from the purse into the bank");
    Check(!GiftArrived(before, before, 40) && !GiftArrived(before, {460, 100, 0}, 40) &&
              !GiftArrived(before, {500, 140, 0}, 40),
          "nothing moved, gold lost or gold from nowhere is no gift");
    Check(TabPaid(before, {500, 0, 1}, 100), "a tab: paid by the bank, the leader's purse as before");
    Check(!TabPaid(before, {600, 0, 0}, 100) && !TabPaid(before, {400, 100, 1}, 100) && !TabPaid(before, before, 100),
          "the price still in the purse, a tab out of the leader's own pocket, or nothing: not paid");
}

// What a move did, from the readings before and after it
void Moves()
{
    MoveSeen const put = CompareMove({{1, 5}, {2, 3}}, {{1, 20}}, {{2, 3}}, {{1, 25}});
    Check(put.even && put.taken.empty() && MarkedUnits(put.put, 1) == 5 && put.put.size() == 1,
          "a stack put in: its units, nothing else");
    MoveSeen const part = CompareMove({}, {{7, 20}}, {{7, 4}}, {{7, 16}});
    Check(part.even && part.put.empty() && MarkedUnits(part.taken, 7) == 4, "a part taken out");
    MoveSeen const refused = CompareMove({{1, 5}}, {{1, 20}}, {{1, 5}}, {{1, 20}});
    Check(refused.even && refused.put.empty() && refused.taken.empty(), "a refused move: nothing");
    MoveSeen const swapped = CompareMove({{1, 5}}, {{2, 1}}, {{2, 1}}, {{1, 5}});
    Check(swapped.even && MarkedUnits(swapped.put, 1) == 5 && MarkedUnits(swapped.taken, 2) == 1,
          "a slot taken meanwhile: both items are seen, the one that came is known");
    Check(!CompareMove({{1, 5}}, {}, {}, {}).even && !CompareMove({}, {{1, 5}}, {{1, 5}}, {{1, 5}}).even,
          "lost and doubled units do not add up");

    std::vector<TabStack> tab;
    for (uint32_t slot = 0; slot < TAB_SLOTS; ++slot)
        tab.push_back({slot, slot ? 3u : 4u, slot ? 20u : 15u});
    Check(HasRoom(tab, 4, 5, 20) && !HasRoom(tab, 4, 6, 20) && !HasRoom(tab, 3, 1, 20) && !HasRoom(tab, 9, 1, 20),
          "a full tab: only the open stack of the item has room, for all or nothing");
    tab.pop_back();
    Check(HasRoom(tab, 9, 20, 20) && HasRoom(tab, 4, 25, 20) && !HasRoom(tab, 4, 26, 20), "one empty slot");
    Check(MarkedUnits({{3, UnitsIn(tab)[3]}}, 3) == 96 * 20, "a tab's units by item");
}
}  // namespace

int main()
{
    for (Case const& each : Cases(Rules()))
        Check(each.ok, each.name);

    for (std::size_t i = 0; i < WHY_WORDS.size(); ++i)
        Check(!WhyWord(static_cast<Why>(i)).empty(), "every reason has a word");

    constexpr uint32_t WORLDS = 3000;
    Totals totals;
    std::string const seen = Search(Rules(), WORLDS, 600, totals);
    Check(seen.empty(), "the invariants hold: " + seen);
    // A search that moves nothing proves nothing
    Check(totals.given && totals.back && totals.taken && totals.listed && totals.sold && totals.stuck,
          "every way out of the bags was walked");
    std::cout << "\n"
              << WORLDS << " guilds, units: " << totals.given << " given, " << totals.taken << " taken, " << totals.back
              << " given back, " << totals.listed << " listed, " << totals.sold << " sold, " << totals.stuck
              << " marked and kept\n";

    RunControls();
    Recorded();
    Moves();
    GoldRulesHold();

    std::cout << "\nguild-bank-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
