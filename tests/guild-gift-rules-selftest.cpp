/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of sponsoring's rules (src/Bot/GuildGiftRules.h, guilds WGU5a): each rule's cases, the invariants
// over random guilds with the real order ledger, a control per rule, and the print of 1,000 members over 30 days.
//
// The invariants, checked against the world's own facts and never by the rules under test:
// - no sponsor pays below its own reserve, or more in a day than its share, the postage included;
// - none gives to a member less than 10 levels below it, and none that is long gone or gives nothing is asked;
// - no member has two gifts open, as receiver or as sponsor, or a gift asked within a day after its last;
// - a thing is a bag or gear its receiver could not pay, and costs at most what the order says;
// - gold is for the first mount alone, once, at the riding level, and never more than is missing, neither when it is
//   asked nor when it is mailed;
// - every gift ends within its deadline;
// - a person is never given gold, or a second gift within a day of the last one's end, whoever gives;
// - none gives to a person it knows too little, and the thing is a bag or armor, better than what the person wears,
//   at no more than its usual price.
// The world walks in hours. A bot's gold, its reserve and its deeds are the world's; Setup says which are random and
// which are the assumptions of the print.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "GuildGiftRules.h"
#include "GuildOrderLedger.h"

namespace
{
using namespace GuildGiftRules;
using GuildOrderRules::Ask;
using GuildOrderRules::AskFacts;
using GuildOrderRules::BotOrders;
using GuildOrderRules::End;
using GuildOrderRules::Event;
using GuildOrderRules::Kind;
using GuildOrderRules::Ledger;
using GuildOrderRules::Order;
using GuildOrderRules::Standing;
using GuildRules::DAY;
using GuildRules::HOUR;

constexpr uint32_t GOLD = 10000;
constexpr uint32_t POSTAGE = 30;
constexpr uint32_t GUILD = 7;
constexpr uint32_t MOUNT_LEVEL = 20;
constexpr uint32_t MOUNT_PRICE = 5 * GOLD;
constexpr uint32_t SECOND_LEVEL = 40;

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

// The rules the cases and the world run with; a control replaces one
struct Rules
{
    Offer const* (*pickOffer)(std::vector<Offer> const&, uint64_t) = PickOffer;
    uint32_t (*missing)(MountFacts const&) = [](MountFacts const& facts) { return MissingForMount(facts); };
    uint32_t (*pickSponsor)(std::vector<Sponsor> const&, uint32_t, uint32_t, uint32_t) = PickSponsor;
    Offer const* (*pickForPerson)(PersonFacts const&, std::vector<Candidate> const&, uint64_t) = PickForPerson;
    uint32_t (*pickPersonSponsor)(std::vector<Sponsor> const&, uint32_t, uint32_t, Offer const&) = PickPersonSponsor;
    uint32_t (*payNow)(Order const&, uint32_t, uint64_t, uint64_t, float) = PayNow;
    Lot (*pickLot)(Order const&, bool, std::vector<Lot> const&, uint64_t, uint64_t, float) = PickLot;
    Ask (*put)(Ledger&, Order const&, uint32_t) = [](Ledger& ledger, Order const& order, uint32_t now)
    { return ledger.Put(order, now); };
    void (*look)(Ledger&, uint32_t, Standing const&, uint32_t) =
        [](Ledger& ledger, uint32_t id, Standing const& standing, uint32_t now) { ledger.Look(id, standing, now); };
};

// ---- Cases

struct Case
{
    std::string name;
    bool ok = false;
};

Order GiftOf(uint32_t item, uint32_t money)
{
    Order order;
    order.guild = GUILD;
    order.kind = Kind::Gift;
    order.asker = 1;
    order.crafter = 2;
    order.item = item;
    order.units = item ? 1 : 0;
    order.auction = item ? 900 : 0;
    order.money = money;
    return order;
}

// A level 20 with 6-slot bags, item level 20 on the chest, 25 and 15 on the fingers, nothing on the head
PersonFacts Person()
{
    PersonFacts person{20, 6};
    person.worn[4] = 20;
    person.worn[10] = 25;
    person.worn[11] = 15;
    return person;
}

Candidate BagOf(uint32_t auction, uint32_t slots, uint32_t price)
{
    return {{auction, 100 + auction, 1, price, 0.0f, Thing::Bag}, 0, 0, true, slots};
}

Candidate ArmorOf(uint32_t auction, uint32_t wearSlots, uint32_t itemLevel, uint32_t price)
{
    return {{auction, 100 + auction, 1, price, 0.0f, Thing::Gear}, 0, 0, true, 0, itemLevel, wearSlots};
}

void PersonCases(Rules const& rules, std::vector<Case>& cases)
{
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };
    auto const picked = [&rules](std::vector<Candidate> const& from, uint64_t most = 1000000)
    {
        Offer const* const offer = rules.pickForPerson(Person(), from, most);
        return offer ? offer->auction : 0;
    };
    auto const chest = [](auto change)
    {
        Candidate thing = ArmorOf(1, 1u << 4, 30, 500);
        change(thing);
        return thing;
    };
    add("person: armor better than what it wears", picked({chest([](Candidate&) {})}) == 1);
    add("person: none as good as what it wears", picked({chest([](Candidate& c) { c.itemLevel = 20; })}) == 0);
    add("person: a bag with more slots", picked({BagOf(2, 8, 500)}) == 2);
    add("person: no bag as small as the smallest", picked({BagOf(2, 6, 500)}) == 0);
    add("person: a bag before armor", picked({chest([](Candidate&) {}), BagOf(2, 8, 900)}) == 2);
    add("person: the greater gain", picked({chest([](Candidate&) {}), ArmorOf(3, 1u << 0, 30, 900)}) == 3);
    add("person: of two alike the cheaper", picked({BagOf(2, 8, 500), BagOf(4, 8, 400)}) == 4);
    add("person: the weaker finger counts", picked({ArmorOf(1, 3u << 10, 16, 500)}) == 1);
    add("person: no weapon, shirt or off-hand",
        picked({ArmorOf(1, 1u << 15, 90, 500), ArmorOf(2, 1u << 16, 90, 500), ArmorOf(3, 1u << 3, 90, 500)}) == 0);
    add("person: neither bag nor armor", picked({chest([](Candidate& c) { c.offer.thing = Thing::Other; })}) == 0);
    add("person: not what its class cannot use", picked({chest([](Candidate& c) { c.usable = false; })}) == 0);
    add("person: not a level early", picked({chest([](Candidate& c) { c.reqLevel = 21; })}) == 0 &&
                                         picked({chest([](Candidate& c) { c.reqLevel = 20; })}) == 1);
    add("person: at its usual price", picked({chest([](Candidate& c) { c.typical = 500; })}) == 1);
    add("person: not above its usual price", picked({chest([](Candidate& c) { c.typical = 499; })}) == 0);
    add("person: nothing dearer than the sponsor gives",
        picked({chest([](Candidate&) {})}, 499) == 0 && picked({chest([](Candidate&) {}), BagOf(2, 8, 900)}, 500) == 1);
    add("person: a lot without a buyout is none", picked({BagOf(2, 8, 0)}) == 0);

    Offer const thing{900, 100, 1, 970, 0.0f, Thing::Bag};
    auto const gives = [&rules](Sponsor const& sponsor, Offer const& offer)
    { return rules.pickPersonSponsor({sponsor}, 1, 20, offer) == sponsor.guid; };
    Sponsor const known{2, 30, 0.0f, false, 0, 0, 20000, 0};
    Sponsor stranger = known;
    stranger.stranger = true;
    add("person: from one that knows it well", gives(known, thing));
    add("person: not from one that knows it too little", !gives(stranger, thing));
    add("person: never gold", !gives(known, {0, 0, 0, 970}));
}

std::vector<Case> Cases(Rules const& rules)
{
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    // What
    std::vector<Offer> const offers = {{11, 100, 1, 500, 3.0f, Thing::Bag},
                                       {12, 101, 1, 900, 5.0f, Thing::Gear},
                                       {13, 102, 1, 950, 9.0f, Thing::Other},
                                       {14, 103, 1, 50, 8.0f, Thing::Gear}};
    auto const picked = [&](std::vector<Offer> const& from, uint64_t spare)
    {
        Offer const* const offer = rules.pickOffer(from, spare);
        return offer ? offer->auction : 0;
    };
    add("offer: the most wanted bag or gear it cannot pay", picked(offers, 100) == 12);
    add("offer: one whose price it has to the copper is its own to buy", picked(offers, 900) == 0);
    add("offer: one copper short", picked(offers, 899) == 12);
    add("offer: nothing on offer", picked({}, 0) == 0);
    add("offer: a lot without a buyout, or unwanted, is none",
        picked({{1, 100, 1, 0, 1.0f, Thing::Bag}, {2, 100, 1, 9, 0.0f, Thing::Bag}}, 0) == 0);
    add("offer: of two alike the cheaper",
        picked({{1, 100, 1, 9, 1.0f, Thing::Bag}, {2, 100, 1, 8, 1.0f, Thing::Bag}}, 0) == 2);

    MountFacts const mount{true, false, 20, 20, 50000, 30000};
    auto const missing = [&](auto change)
    {
        MountFacts facts = mount;
        change(facts);
        return rules.missing(facts);
    };
    add("mount: exactly what is missing", missing([](MountFacts&) {}) == 20000);
    add("mount: all of it", missing([](MountFacts& f) { f.savings = 0; }) == 50000);
    add("mount: nothing for who has it", missing([](MountFacts& f) { f.savings = 50000; }) == 0);
    add("mount: nothing for the rich", missing([](MountFacts& f) { f.savings = uint64_t{1} << 40; }) == 0);
    add("mount: not a level early", missing([](MountFacts& f) { f.level = 19; }) == 0);
    add("mount: the first rank only", missing([](MountFacts& f) { f.firstRank = false; }) == 0);
    add("mount: once", missing([](MountFacts& f) { f.hadGold = true; }) == 0);

    // Who: 1 asks at level 20 for 970 copper, which with the postage is 5 % of 20000
    Sponsor const base{2, 30, 0.0f, false, 0, 0, 20000, 0};
    auto const gives = [&](auto change)
    {
        Sponsor sponsor = base;
        change(sponsor);
        return rules.pickSponsor({sponsor}, 1, 20, 970) == sponsor.guid;
    };
    add("sponsor: 10 levels above, its share to the copper", gives([](Sponsor&) {}));
    add("sponsor: not 9 levels above", !gives([](Sponsor& s) { s.level = 29; }));
    add("sponsor: not for a copper over its share", rules.pickSponsor({base}, 1, 20, 971) == 0);
    add("sponsor: not itself", !gives([](Sponsor& s) { s.guid = 1; }));
    add("sponsor: not the least generous", !gives([](Sponsor& s) { s.generosity = -1.0f, s.spare = 1000000000; }));
    add("sponsor: the most generous gives double", gives([](Sponsor& s) { s.generosity = 1.0f, s.spare = 10000; }));
    add("sponsor: a gift of today counts", !gives([](Sponsor& s) { s.givenToday = 30; }));
    add("sponsor: the rest of today's share", gives([](Sponsor& s) { s.spare = 39000, s.givenToday = 1000; }));
    add("sponsor: not with a gift open", !gives([](Sponsor& s) { s.openGifts = 1; }));
    add("sponsor: offline for a day", gives([](Sponsor& s) { s.offlineFor = DAY; }));
    add("sponsor: not one long gone", !gives([](Sponsor& s) { s.offlineFor = 3 * DAY; }));
    add("sponsor: nobody", rules.pickSponsor({}, 1, 20, 970) == 0);
    add("sponsor: no sum, no sponsor", rules.pickSponsor({base}, 1, 20, 0) == 0);
    add("sponsor: a friend before the generous",
        rules.pickSponsor({{2, 30, 1.0f, false, 0, 0, 90000, 0}, {3, 30, 0.0f, true, 0, 0, 30000, 0}}, 1, 20, 970) ==
            3);
    add("sponsor: the generous before the rich",
        rules.pickSponsor({{2, 30, 0.0f, false, 0, 0, 90000, 0}, {3, 30, 0.2f, false, 0, 0, 30000, 0}}, 1, 20, 970) ==
            3);
    add("sponsor: the richest of the rest, then the lowest guid",
        rules.pickSponsor({{2, 30, 0.0f, false, 0, 0, 30000, 0}, {3, 30, 0.0f, false, 0, 0, 90000, 0}}, 1, 20, 970) ==
                3 &&
            rules.pickSponsor({{3, 30, 0.0f, false, 0, 0, 90000, 0}, {2, 30, 0.0f, false, 0, 0, 90000, 0}}, 1, 20,
                              970) == 2);

    // Paying
    Order const thing = GiftOf(100, 970);
    Order const gold = GiftOf(0, 970);
    add("pay: the lot it was asked for", rules.payNow(thing, 970, 20000, 0, 0.0f) == 970);
    add("pay: a cheaper lot at its price", rules.payNow(thing, 700, 20000, 0, 0.0f) == 700);
    add("pay: no dearer lot", rules.payNow(thing, 971, 1000000, 0, 0.0f) == 0);
    add("pay: no lot left", rules.payNow(thing, 0, 20000, 0, 0.0f) == 0);
    add("pay: what is still missing", rules.payNow(gold, 400, 20000, 0, 0.0f) == 400);
    add("pay: no more than was asked", rules.payNow(gold, 5000, 1000000, 0, 0.0f) == 970);
    add("pay: nothing is missing any more", rules.payNow(gold, 0, 20000, 0, 0.0f) == 0);
    add("pay: the sponsor spent its gold meanwhile",
        rules.payNow(thing, 970, 19999, 0, 0.0f) == 0 && rules.payNow(gold, 970, 0, 0, 1.0f) == 0);
    add("pay: today's gifts count", rules.payNow(thing, 970, 20000, 500, 0.0f) == 0);

    // The lot: 900 was seen, at 970
    auto const lot = [&](bool stands, std::vector<Lot> const& others, uint64_t spare = 20000, uint64_t given = 0)
    { return rules.pickLot(thing, stands, others, spare, given, 0.0f); };
    add("lot: the seen one, though another is cheaper",
        lot(true, {{901, 500}}).auction == 900 && lot(true, {{901, 500}}).price == 970);
    add("lot: it is gone, so the cheapest other",
        lot(false, {{901, 960}, {902, 500}, {903, 600}}).auction == 902 && lot(false, {{902, 500}}).price == 500);
    add("lot: one without a buyout is none", lot(false, {{901, 0}, {902, 960}}).auction == 902);
    add("lot: no other above the seen price", !lot(false, {{901, 971}}, 1000000).auction);
    add("lot: none left", !lot(false, {}).auction && !lot(false, {}).price);
    add("lot: a cheaper one where the gold no longer reaches", lot(true, {{901, 500}}, 19999).auction == 901);
    add("lot: none that the gold reaches", !lot(true, {{901, 960}}, 10000).auction);
    add("lot: today's gifts count", !lot(true, {{901, 960}}, 20000, 500).auction);
    PersonCases(rules, cases);
    return cases;
}

// ---- The world

struct Setup
{
    bool wild = true;  // random facts of every size, and all that can go wrong
    uint32_t members = 0;
    uint32_t days = 30;
};

// The print's assumptions. Gold by level: median and richest tenth of the bots of one night (NOTES, From the nights)
struct GoldAt
{
    double level;
    double median;
    double richest;
};
constexpr std::array<GoldAt, 5> GOLD_AT = {
    {{15, 1.4, 3.6}, {25, 5.8, 10.5}, {35, 14, 37}, {45, 82, 194}, {55, 409, 968}}};  // 50s: the 40s' spread
constexpr double RESERVE_PART = 0.5;                                                  // of the level's median gold
constexpr double VISIT_PER_HOUR = 1.0 / 24;  // to the auction house, with the mailbox
constexpr double WISH_PER_VISIT = 0.3;       // it finds bags or gear beyond its own money
constexpr double LOT_GONE = 0.3;             // until the sponsor's visit
constexpr uint32_t DAYS_PER_LEVEL = 3;

constexpr std::size_t BANDS = 5;  // 10s to 50s and above
std::size_t BandOf(uint32_t level) { return std::clamp<std::size_t>(level / 10, 1, BANDS) - 1; }

// `z`: the bot's place among its level's bots, in standard deviations
double GoldFor(uint32_t level, double z)
{
    std::size_t at = 0;
    while (at + 2 < GOLD_AT.size() && level > GOLD_AT[at + 1].level)
        ++at;
    // No bot was above the 50s: their gold stands for all levels above
    double const part = std::min((level - GOLD_AT[at].level) / (GOLD_AT[at + 1].level - GOLD_AT[at].level), 1.0);
    auto const between = [part](double a, double b) { return std::log(a) + (std::log(b) - std::log(a)) * part; };
    double const median = between(GOLD_AT[at].median, GOLD_AT[at + 1].median);
    double const richest = between(GOLD_AT[at].richest, GOLD_AT[at + 1].richest);
    return std::exp(median + z * (richest - median) / 1.2816);
}

struct Totals
{
    struct Band
    {
        uint64_t memberDays = 0;
        uint32_t wishes = 0;  // for things, by the receiver's band, as the next ones
        uint32_t alone = 0;   // found no sponsor
        uint32_t asked = 0;
        uint32_t given = 0;
        uint64_t worth = 0;
        uint64_t spent = 0;  // by the sponsor's band, as the next ones; postage included
        uint32_t gifts = 0;
        uint64_t givingDays = 0;  // days on which a member gave
        double share = 0.0;       // sum over the giving days: the part of the spare gold
    };
    std::array<Band, BANDS> bands{};
    std::map<End, uint32_t> ends;
    uint32_t goldWishes = 0;  // visits of members at the riding level that lack gold and may ask
    uint32_t goldAlone = 0;
    uint32_t goldAsked = 0;
    uint32_t goldGiven = 0;
    uint64_t goldSum = 0;
    uint32_t byGift = 0;  // members that stood at the riding level without the gold, by how they got it
    uint32_t bySaving = 0;
    uint32_t without = 0;
    uint32_t sunk = 0;  // of those: given the gold, but their own reserve lacked as well and took it
    double topShare = 0.0;
};

class World
{
public:
    World(Rules const& rules, Setup const& setup, uint64_t seed) : _rules(rules), _setup(setup), _random(seed)
    {
        uint32_t const count = setup.wild ? 2 + Below(18) : setup.members;
        double const scale = setup.wild ? std::pow(10.0, Real(-3.0, 1.0)) : 1.0;  // guilds of copper and of gold
        for (uint32_t i = 0; i < count; ++i)
        {
            Member& member = _members.emplace_back();
            member.guid = i + 1;
            member.level = setup.wild ? 1 + Below(80) : 10 + Below(50);
            member.z = std::normal_distribution<double>(0.0, 1.0)(_random);
            member.scale = scale;
            member.reserveScale = setup.wild ? Real(0.0, 3.0) : 1.0;
            member.generosity = setup.wild
                                    ? static_cast<float>(static_cast<int>(Below(5)) - 2) / 2.0f
                                    : TraitRules::Unit(TraitRules::Roll(static_cast<uint32_t>(_random()), 1, 1, 1),
                                                       TraitRules::Trait::Generosity);
            member.levelIn = Below(DAYS_PER_LEVEL * 24);
            member.mounted = member.level > MOUNT_LEVEL && (!setup.wild || Chance(0.5));
            Refill(member);
        }
        for (Member& member : _members)
            member.friendOf = 1 + Below(count);
    }

    std::set<std::string> const& Run(Totals& totals)
    {
        uint32_t const hours = _setup.days * 24;
        for (_hour = 0; _hour < hours; ++_hour)
        {
            _now += HOUR;
            if (_hour % 24 == 0)
                NewDay(totals);
            if (_setup.wild)
                Troubles();
            LookAtOrders(totals);
            for (Member& member : _members)
            {
                bool const online = !member.offlineFor && member.guild == GUILD;
                if (online)
                    BuyMount(member);
                if (online && Chance(_setup.wild ? 0.15 : VISIT_PER_HOUR))
                    Visit(member, totals);
                GrowUp(member);
            }
            LookAtOpen();
        }
        // Nothing is asked any more; what is open must run out
        for (uint32_t hour = 0; hour < 3 * 24 + 2; ++hour)
        {
            _now += HOUR;
            LookAtOrders(totals);
        }
        LookAtOpen();
        Expect(_open.empty(), "a gift that does not end");
        for (Member const& member : _members)
        {
            totals.sunk += !member.mounted && member.hadGold;
            if (member.lackedGold)
                ++(!member.mounted ? totals.without : member.hadGold ? totals.byGift : totals.bySaving);
        }
        return _faults;
    }

private:
    struct Member
    {
        uint32_t guid = 0;
        uint32_t guild = GUILD;  // 0: it left
        bool exists = true;
        uint32_t level = 1;
        uint32_t levelIn = 0;  // hours
        double z = 0.0;
        double scale = 1.0;
        double reserveScale = 1.0;
        float generosity = 0.0f;
        uint32_t friendOf = 0;
        uint64_t purse = 0;
        uint64_t reserve = 0;
        uint64_t told = 0;   // its spare gold as the guild book knows it
        uint64_t given = 0;  // today, with the postage
        uint32_t offlineFor = 0;
        bool mounted = false;
        bool hadGold = false;
        bool lackedGold = false;  // it stood at the riding level without the gold
        uint32_t lastGift = 0;    // game time its last one ended; 0: never
    };

    uint32_t Below(uint32_t bound) { return std::uniform_int_distribution<uint32_t>(0, bound - 1)(_random); }
    double Real(double from, double to) { return std::uniform_real_distribution<double>(from, to)(_random); }
    bool Chance(double chance) { return Real(0.0, 1.0) < chance; }
    void Expect(bool holds, char const* fault)
    {
        if (!holds)
            _faults.insert(fault);
    }

    static uint64_t Spare(Member const& member)
    {
        return member.purse > member.reserve ? member.purse - member.reserve : 0;
    }
    Member& Of(uint32_t guid) { return _members[guid - 1]; }

    // What it earns: back to its place among its level's bots
    void Refill(Member& member)
    {
        member.purse = std::max(member.purse,
                                static_cast<uint64_t>(GoldFor(member.level, member.z) * member.scale * double{GOLD}));
        member.reserve = static_cast<uint64_t>(GoldFor(member.level, 0.0) * member.scale * double{GOLD} * RESERVE_PART *
                                               member.reserveScale);
    }

    void NewDay(Totals& totals)
    {
        for (Member& member : _members)
        {
            Refill(member);
            if (_hour == 0)
                member.told = Spare(member);
            member.given = 0;
            ++totals.bands[BandOf(member.level)].memberDays;
        }
    }

    void GrowUp(Member& member)
    {
        if (member.levelIn--)
            return;
        member.levelIn = DAYS_PER_LEVEL * 24;
        if (member.level < 80)
            ++member.level;
    }

    void Troubles()
    {
        for (Member& member : _members)
        {
            if (Chance(0.02))
                member.purse = static_cast<uint64_t>(static_cast<double>(member.purse) * Real(0.0, 1.0));
            if (Chance(0.02))
                member.purse += static_cast<uint64_t>(static_cast<double>(member.reserve) * Real(0.0, 1.0));
            if (member.offlineFor)
                member.offlineFor = Chance(0.02) ? 0 : member.offlineFor + HOUR;
            else if (Chance(0.01))
                member.offlineFor = HOUR;
            if (Chance(0.0003))
                member.guild = 0;
            if (member.exists && Chance(0.0001))
            {
                member.exists = false;
                member.guild = 0;
                _ledger.Forget(member.guid, _now);
            }
        }
    }

    void LookAtOrders(Totals& totals)
    {
        for (std::size_t left = _ledger.Size(); left; --left)
        {
            Order const* const order = _ledger.Next();
            if (!order)
                break;
            Member const& asker = Of(order->asker);
            Member const& sponsor = Of(order->crafter);
            _rules.look(_ledger, order->id, {true, asker.exists, sponsor.exists, asker.guild, sponsor.guild}, _now);
        }
        TakeEnds(totals);
    }

    void TakeEnds(Totals& totals)
    {
        for (Ledger::Change const& change : _ledger.TakeChanges())
        {
            if (IsOpen(change.order))
                continue;
            ++totals.ends[change.order.end];
            _open.erase(change.order.id);
            Of(change.order.asker).lastGift = _now;
        }
    }

    // The open gifts by the world's own count
    void LookAtOpen()
    {
        std::map<uint32_t, uint32_t> receives;
        std::map<uint32_t, uint32_t> gives;
        for (auto const& [id, held] : _ledger.View())
            for (Order const& order : held.asked)
            {
                Expect(++receives[order.asker] <= 1, "a member with two gifts open");
                Expect(++gives[order.crafter] <= 1, "a sponsor with two gifts open");
            }
        for (auto const& [id, at] : _open)
            Expect(_now - at <= 3 * DAY + HOUR, "a gift that does not end");
    }

    MountFacts MountOf(Member const& member) const
    {
        bool const first = !member.mounted;
        return {first,
                member.hadGold,
                member.level,
                first ? MOUNT_LEVEL : SECOND_LEVEL,
                static_cast<uint32_t>(MOUNT_PRICE * (first ? 1 : 7) * member.scale),
                Spare(member)};
    }

    // The riding errand waits for no auction visit
    void BuyMount(Member& member)
    {
        MountFacts const mount = MountOf(member);
        if (!mount.firstRank || mount.level < mount.reqLevel)
            return;
        if (mount.savings >= mount.price)
        {
            member.purse -= mount.price;
            member.mounted = true;
        }
        else
            member.lackedGold = true;
    }

    void Visit(Member& member, Totals& totals)
    {
        Give(member, totals);
        member.told = Spare(member);
        LookForGift(member, totals);
    }

    void Give(Member& sponsor, Totals& totals)
    {
        std::vector<Order> const gifts = _ledger.View()[sponsor.guid].toMake;
        for (Order const& gift : gifts)
        {
            Member& receiver = Of(gift.asker);
            uint32_t const missing = TrulyMissing(receiver);
            uint32_t due = _rules.missing(MountOf(receiver));
            if (gift.item)
            {
                due = gift.money;
                if (Chance(LOT_GONE))
                    due = Chance(0.5) ? 0 : static_cast<uint32_t>(gift.money * Real(0.7, 1.5));
            }

            uint64_t const spare = Spare(sponsor);
            uint32_t const paid = _rules.payNow(gift, due, spare, sponsor.given, sponsor.generosity);
            if (!paid)
            {
                _ledger.Tell(gift.id, sponsor.guid, Event::GaveUp, _now);
                continue;
            }

            uint64_t const cost = uint64_t{paid} + POSTAGE;
            double const before = static_cast<double>(spare + sponsor.given);
            double const part = static_cast<double>(sponsor.given + cost) / before;
            Expect(cost <= spare, "a sponsor below its own reserve");
            Expect(before > 0.0 && part <= 0.05 * (1.0 + sponsor.generosity) + 1e-9, "more than a day's share");
            Expect(gift.item ? paid <= gift.money : paid <= missing,
                   gift.item ? "a lot dearer than the order says" : "more gold mailed than is missing");

            Totals::Band& band = totals.bands[BandOf(sponsor.level)];
            band.spent += cost;
            ++band.gifts;
            if (!sponsor.given)
                ++band.givingDays;
            band.share += static_cast<double>(cost) / before;
            totals.topShare = std::max(totals.topShare, part);

            sponsor.purse -= std::min(sponsor.purse, cost);
            sponsor.given += cost;
            if (gift.item)
            {
                Totals::Band& to = totals.bands[BandOf(receiver.level)];
                ++to.given;
                to.worth += paid;
            }
            else
            {
                Expect(!receiver.hadGold, "gold for a second time");
                receiver.purse += paid;
                receiver.hadGold = true;
                ++totals.goldGiven;
                totals.goldSum += paid;
            }
            _ledger.Tell(gift.id, sponsor.guid, Event::ProductSent, _now);
        }
        TakeEnds(totals);
    }

    static uint32_t TrulyMissing(Member const& member)
    {
        uint64_t const price = static_cast<uint64_t>(MOUNT_PRICE * member.scale);
        bool const wants = !member.mounted && member.level >= MOUNT_LEVEL;
        return wants && Spare(member) < price ? static_cast<uint32_t>(price - Spare(member)) : 0;
    }

    void LookForGift(Member& member, Totals& totals)
    {
        BotOrders const own = _ledger.View()[member.guid];
        AskFacts facts;
        facts.kind = Kind::Gift;
        facts.mailable = true;
        facts.crafter = 1;
        AddOwnOrders(facts, own, 0, _now);
        bool const may = JudgeAsk(facts) == Ask::Ask;
        if (!may && !(_setup.wild && Chance(0.3)))  // a bot may weigh it by an old view: the ledger judges again
            return;

        if (uint32_t const missing = _rules.missing(MountOf(member)))
        {
            Order gift;
            gift.money = missing;
            ++totals.goldWishes;
            if (AskFor(member, gift, may))
            {
                Expect(!member.mounted, "gold for more than the first mount");
                Expect(member.level >= MOUNT_LEVEL, "gold below the riding level");
                Expect(!member.hadGold, "gold for a second time");
                Expect(missing <= TrulyMissing(member), "more gold asked than is missing");
                ++totals.goldAsked;
                return;
            }
            ++totals.goldAlone;
        }

        if (!Chance(_setup.wild ? 0.9 : WISH_PER_VISIT))
            return;
        std::vector<Offer> const offers = Offers(member);
        Offer const* const offer = _rules.pickOffer(offers, Spare(member));
        if (!offer)
            return;

        Totals::Band& band = totals.bands[BandOf(member.level)];
        Order gift;
        gift.item = offer->item;
        gift.units = offer->units;
        gift.auction = offer->auction;
        gift.money = offer->price;
        ++band.wishes;
        if (!AskFor(member, gift, may))
        {
            ++band.alone;
            return;
        }
        ++band.asked;
        Expect(offer->thing != Thing::Other, "a gift that is neither bag nor gear");
        Expect(offer->price > Spare(member), "a gift its receiver could pay");
        for (Offer const& other : offers)
            Expect(other.thing == Thing::Other || other.price <= Spare(member) || other.want <= offer->want,
                   "a gift that is not the most wanted");
    }

    std::vector<Offer> Offers(Member const& member)
    {
        std::vector<Offer> offers;
        if (!_setup.wild)
        {
            // Beyond its own money: from that up to the median gold of its level
            double const top = std::max(GoldFor(member.level, 0.0) * GOLD, 1.0);
            offers.push_back({++_auction, 100, 1, static_cast<uint32_t>(Spare(member) + 1 + Real(0.05, 1.0) * top),
                              1.0f, Chance(0.3) ? Thing::Bag : Thing::Gear});
            return offers;
        }
        for (uint32_t left = Below(5); left; --left)
            offers.push_back({++_auction, 100 + Below(4), 1 + Below(2),
                              static_cast<uint32_t>(static_cast<double>(member.purse + 100) * Real(0.0, 3.0)),
                              static_cast<float>(1 + Below(9)), static_cast<Thing>(Below(3))});
        return offers;
    }

    bool AskFor(Member const& member, Order gift, bool may)
    {
        GuildOrderRules::OrderView const view = _ledger.View();
        std::vector<Sponsor> sponsors;
        for (Member const& each : _members)
            if (each.guild == GUILD)
            {
                auto const found = view.find(each.guid);
                uint32_t const open = found == view.end() ? 0 : OpenOf(found->second.toMake, Kind::Gift);
                sponsors.push_back({each.guid, each.level, each.generosity,
                                    each.friendOf == member.guid || member.friendOf == each.guid, open, each.offlineFor,
                                    each.told, each.given});
            }
        gift.guild = GUILD;
        gift.kind = Kind::Gift;
        gift.asker = member.guid;
        gift.crafter = _rules.pickSponsor(sponsors, member.guid, member.level, gift.money);
        if (!gift.crafter)
            return false;

        Ask const answer = _rules.put(_ledger, gift, _now);
        if (answer != Ask::Ask)
        {
            Expect(!may, "the board refused a gift that was judged");
            return false;
        }
        Member const& sponsor = Of(gift.crafter);
        Expect(sponsor.level >= member.level + 10, "a sponsor near the receiver's level");
        Expect(sponsor.generosity > -1.0f, "a gift asked of one that gives nothing");
        Expect(sponsor.offlineFor < 3 * DAY, "a gift asked of one long gone");
        Expect(!member.lastGift || _now - member.lastGift >= DAY, "no pause after a gift");
        for (auto const& [id, held] : _ledger.View())
            for (Order const& order : held.asked)
                _open.try_emplace(order.id, _now);
        return true;
    }

    Rules const& _rules;
    Setup _setup;
    std::mt19937_64 _random;
    std::vector<Member> _members;
    Ledger _ledger;
    std::map<uint32_t, uint32_t> _open;  // id: the game time it was asked
    std::set<std::string> _faults;
    uint32_t _now = 1000000;
    uint32_t _hour = 0;
    uint32_t _auction = 0;
};

std::set<std::string> Search(Rules const& rules, uint32_t worlds, Totals& totals)
{
    std::set<std::string> faults;
    for (uint32_t seed = 1; seed <= worlds; ++seed)
        faults.merge(std::set<std::string>(World(rules, {true, 0, 20}, seed).Run(totals)));
    return faults;
}

// One person and its guild over some days: at each sponsor's visit it looks for the person
std::set<std::string> PersonWorld(Rules const& rules, uint64_t seed, uint32_t& given)
{
    std::mt19937_64 random(seed);
    auto const below = [&random](uint32_t bound)
    { return std::uniform_int_distribution<uint32_t>(0, bound - 1)(random); };
    std::set<std::string> faults;
    auto const expect = [&faults](bool holds, char const* fault)
    {
        if (!holds)
            faults.insert(fault);
    };
    constexpr uint32_t PERSON = 1000;
    Ledger ledger;
    std::vector<Sponsor> members;
    for (uint32_t left = 1 + below(6), guid = 1; left; --left, ++guid)
        members.push_back({guid, 1 + below(80), static_cast<float>(static_cast<int>(below(5)) - 2) / 2.0f,
                           below(3) == 0, 0, 0, 1000 + below(100000), 0, below(3) == 0});

    uint32_t now = 1000000;
    uint32_t ended = 0;  // game time the person's last gift ended; 0: never
    uint32_t open = 0;   // the gift's sponsor
    uint32_t id = 0;
    for (uint32_t hour = 0; hour < 10 * 24; ++hour, now += HOUR)
    {
        if (open && below(12) == 0)
        {
            ledger.Tell(id, open, below(4) ? Event::ProductSent : Event::GaveUp, now);
            ledger.TakeChanges();
            open = 0;
            ended = now;
        }

        PersonFacts person{1 + below(60), below(5) * 4};
        for (uint16_t& level : person.worn)
            level = static_cast<uint16_t>(below(3) * 20);
        std::vector<Candidate> things;
        for (uint32_t left = below(5); left; --left)
        {
            Candidate thing = below(2) ? BagOf(left, 4 + below(5) * 4, 1 + below(2000))
                                       : ArmorOf(left, 1u << below(19), 1 + below(60), 1 + below(2000));
            thing.offer.thing = below(5) ? thing.offer.thing : Thing::Other;
            thing.typical = below(2000);
            thing.reqLevel = below(60);
            thing.usable = below(5) != 0;
            things.push_back(thing);
        }
        uint64_t const most = below(3000);
        Offer const* const found = rules.pickForPerson(person, things, most);
        Offer const offer = found && below(10) ? *found : Offer{0, 0, 0, 1 + below(2000)};  // or a wish for gold
        uint32_t const sponsor = rules.pickPersonSponsor(members, PERSON, person.level, offer);
        if (!sponsor)
            continue;

        Order gift = GiftOf(offer.item, offer.price);
        gift.asker = PERSON;
        gift.crafter = sponsor;
        gift.auction = offer.auction;
        if (rules.put(ledger, gift, now) != Ask::Ask)
            continue;

        ++given;
        expect(!open, "a person with two gifts open");
        expect(!ended || now - ended >= DAY, "a person's second gift within a day");
        expect(offer.item != 0, "gold for a person");
        expect(!members[sponsor - 1].stranger, "a gift from one that does not know the person");
        for (Candidate const& thing : things)
        {
            if (!offer.item || thing.offer.auction != offer.auction)
                continue;
            expect(thing.offer.thing != Thing::Other, "a person given neither bag nor gear");
            bool better = thing.offer.thing == Thing::Bag && thing.bagSlots > person.smallestBag;
            for (uint32_t slot = 0; slot < WEAR_SLOTS; ++slot)
                if (thing.offer.thing == Thing::Gear && thing.wearSlots == 1u << slot && slot != 3 && slot < 15)
                    better = thing.itemLevel > person.worn[slot];
            expect(better && thing.usable && thing.reqLevel <= person.level, "a thing no better than what is worn");
            expect(!thing.typical || offer.price <= thing.typical, "a thing above its usual price");
        }
        open = sponsor;
        for (auto const& [asker, held] : ledger.View())
            for (Order const& order : held.asked)
                id = order.id;
    }
    return faults;
}

std::set<std::string> SearchPersons(Rules const& rules, uint32_t worlds, uint32_t& given)
{
    std::set<std::string> faults;
    for (uint32_t seed = 1; seed <= worlds; ++seed)
        faults.merge(PersonWorld(rules, seed, given));
    return faults;
}

std::string Join(std::set<std::string> const& faults)
{
    std::string text;
    for (std::string const& each : faults)
        text += (text.empty() ? "" : "; ") + each;
    return text;
}

// ---- Controls

template <auto CHANGE>
void BreakSponsor(Rules& r)
{
    r.pickSponsor = [](std::vector<Sponsor> const& members, uint32_t receiver, uint32_t level, uint32_t sum)
    {
        std::vector<Sponsor> changed = members;
        for (Sponsor& each : changed)
            CHANGE(each);
        return PickSponsor(changed, receiver, level, sum);
    };
}

template <auto CHANGE>
void BreakMount(Rules& r)
{
    r.missing = [](MountFacts const& facts)
    {
        MountFacts changed = facts;
        CHANGE(changed);
        return MissingForMount(changed);
    };
}

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
    char const* seen;  // the fault the world must find; null: a case must
};

constexpr Control CONTROLS[] = {
    {"the seen lot is bought though it is gone",
     [](Rules& r)
     {
         r.pickLot = [](Order const& gift, bool, std::vector<Lot> const& others, uint64_t spare, uint64_t given,
                        float generosity) { return PickLot(gift, true, others, spare, given, generosity); };
     },
     nullptr},
    {"levels are not asked", BreakSponsor<[](Sponsor& s) { s.level += 10; }>, "a sponsor near the receiver's level"},
    {"the least generous gives too", BreakSponsor<[](Sponsor& s) { s.generosity = std::max(s.generosity, -0.5f); }>,
     "a gift asked of one that gives nothing"},
    {"a second gift of one sponsor", BreakSponsor<[](Sponsor& s) { s.openGifts = 0; }>,
     "the board refused a gift that was judged"},
    {"asked of one long gone", BreakSponsor<[](Sponsor& s) { s.offlineFor = 0; }>, "a gift asked of one long gone"},
    {"friends are not first", BreakSponsor<[](Sponsor& s) { s.isFriend = false; }>, nullptr},
    {"the poorest is asked",
     [](Rules& r)
     {
         r.pickSponsor = [](std::vector<Sponsor> const& members, uint32_t receiver, uint32_t level, uint32_t sum)
         {
             for (Sponsor const& each : members)
                 if (MayGive(each, receiver, level, sum))
                     return each.guid;
             return uint32_t{0};
         };
     },
     nullptr},
    {"the ledger does not judge again",
     [](Rules& r)
     {
         r.put = [](Ledger& ledger, Order const& order, uint32_t now)
         {
             if (ledger.Put(order, now) == Ask::Ask)
                 return Ask::Ask;
             static uint32_t id = 1u << 30;
             Order forced = order;
             forced.id = id += 1000;  // the ledger goes on after it
             ledger.Load(WriteRow(forced));
             return Ask::Ask;
         };
     },
     "a member with two gifts open"},
    {"today's gifts do not count",
     [](Rules& r)
     {
         BreakSponsor<[](Sponsor& s) { s.givenToday = 0; }>(r);
         r.payNow = [](Order const& gift, uint32_t due, uint64_t spare, uint64_t, float generosity)
         { return PayNow(gift, due, spare, 0, generosity); };
     },
     "more than a day's share"},
    {"the postage is forgotten",
     [](Rules& r)
     {
         r.payNow = [](Order const& gift, uint32_t due, uint64_t spare, uint64_t given, float generosity)
         {
             uint32_t const sum = due > gift.money && gift.item ? 0 : std::min(due, gift.money);
             return sum <= DayLeft(spare, given, generosity) ? sum : 0;
         };
     },
     "more than a day's share"},
    {"paid by the gold told at the last visit",
     [](Rules& r)
     {
         r.payNow = [](Order const& gift, uint32_t due, uint64_t, uint64_t, float)
         { return PayNow(gift, due, uint64_t{1} << 40, 0, 1.0f); };
     },
     "a sponsor below its own reserve"},
    {"a dearer lot is bought",
     [](Rules& r)
     {
         r.payNow = [](Order const& gift, uint32_t due, uint64_t spare, uint64_t given, float generosity)
         {
             Order changed = gift;
             changed.money = std::max(due, gift.money);
             return PayNow(changed, due, spare, given, generosity);
         };
     },
     "a lot dearer than the order says"},
    {"the gold asked is mailed, not what is missing now",
     [](Rules& r)
     {
         r.payNow = [](Order const& gift, uint32_t due, uint64_t spare, uint64_t given, float generosity)
         { return PayNow(gift, gift.item ? due : gift.money, spare, given, generosity); };
     },
     "more gold mailed than is missing"},
    {"anything is given",
     [](Rules& r)
     {
         r.pickOffer = [](std::vector<Offer> const& offers, uint64_t spare)
         {
             Offer const* best = nullptr;
             for (Offer const& each : offers)
                 if (each.price > spare && (!best || each.want > best->want))
                     best = &each;
             return best;
         };
     },
     "a gift that is neither bag nor gear"},
    {"what it could pay is given",
     [](Rules& r) { r.pickOffer = [](std::vector<Offer> const& offers, uint64_t) { return PickOffer(offers, 0); }; },
     "a gift its receiver could pay"},
    {"the first offer is taken",
     [](Rules& r)
     {
         r.pickOffer = [](std::vector<Offer> const& offers, uint64_t spare)
         {
             for (Offer const& each : offers)
                 if (PickOffer({each}, spare))
                     return &each;
             return static_cast<Offer const*>(nullptr);
         };
     },
     "a gift that is not the most wanted"},
    {"gold for any riding rank", BreakMount<[](MountFacts& f) { f.firstRank = true; }>,
     "gold for more than the first mount"},
    {"gold before the level", BreakMount<[](MountFacts& f) { f.reqLevel = 0; }>, "gold below the riding level"},
    {"gold again and again", BreakMount<[](MountFacts& f) { f.hadGold = false; }>,
     "the board refused a gift that was judged"},
    {"its own savings are forgotten", BreakMount<[](MountFacts& f) { f.savings = 0; }>,
     "more gold asked than is missing"},
    {"nobody looks at the time", [](Rules& r) { r.look = [](Ledger&, uint32_t, Standing const&, uint32_t) {}; },
     "a gift that does not end"},
    {"a stranger gives to a person",
     [](Rules& r)
     {
         r.pickPersonSponsor =
             [](std::vector<Sponsor> const& members, uint32_t person, uint32_t level, Offer const& offer)
         {
             std::vector<Sponsor> changed = members;
             for (Sponsor& each : changed)
                 each.stranger = false;
             return PickPersonSponsor(changed, person, level, offer);
         };
     },
     "a gift from one that does not know the person"},
    {"a person is given gold",
     [](Rules& r)
     {
         r.pickPersonSponsor = [](std::vector<Sponsor> const& members, uint32_t person, uint32_t level,
                                  Offer const& offer) { return PickSponsor(members, person, level, offer.price); };
     },
     "gold for a person"},
    {"what a person wears is not asked",
     [](Rules& r)
     {
         r.pickForPerson = [](PersonFacts const& person, std::vector<Candidate> const& things,
                              uint64_t most) -> Offer const*
         {
             static Offer picked;
             Offer const* const offer = PickForPerson({person.level}, things, most);
             picked = offer ? *offer : Offer{};
             return offer ? &picked : nullptr;
         };
     },
     "a thing no better than what is worn"},
    {"the usual price is not asked",
     [](Rules& r)
     {
         r.pickForPerson = [](PersonFacts const& person, std::vector<Candidate> const& things,
                              uint64_t most) -> Offer const*
         {
             static Offer picked;
             std::vector<Candidate> changed = things;
             for (Candidate& each : changed)
                 each.typical = 0;
             Offer const* const offer = PickForPerson(person, changed, most);
             picked = offer ? *offer : Offer{};
             return offer ? &picked : nullptr;
         };
     },
     "a thing above its usual price"},
};

void RunControls()
{
    std::cout << "\nControls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        std::vector<Case> const cases = Cases(rules);
        bool const refused = std::any_of(cases.begin(), cases.end(), [](Case const& each) { return !each.ok; });
        Totals totals;
        std::set<std::string> found = Search(rules, 80, totals);
        uint32_t persons = 0;
        found.merge(SearchPersons(rules, 200, persons));
        std::cout << "  " << control.name << ": " << (refused ? "a case" : "no case")
                  << ", the world: " << (found.empty() ? "nothing" : Join(found)) << "\n";
        Check(control.seen ? found.contains(control.seen) : refused,
              std::string("refused: ") + control.name + ", saw '" + Join(found) + "'");
    }
}

// ---- The print

double Part(double part, double whole) { return whole > 0.0 ? part / whole : 0.0; }

void Month(uint32_t guilds, uint32_t members, bool full)
{
    Totals totals;
    std::set<std::string> faults;
    for (uint32_t guild = 0; guild < guilds; ++guild)
        faults.merge(std::set<std::string>(World(Rules(), {false, members, 30}, 9000 + guild).Run(totals)));
    Check(faults.empty(), "the invariants hold in the print: " + Join(faults));

    std::cout << std::fixed << std::setprecision(2) << "\n== " << guilds << " guilds of " << members << ", 30 days\n";
    if (full)
    {
        std::cout << "Things (bags, gear), by the receiver's level. Gifts: a member in 30 days\n"
                  << "  level  members  wishes  no sponsor  asked  given  gifts/member  mean price (g)\n";
        for (std::size_t i = 0; i < BANDS; ++i)
        {
            Totals::Band const& band = totals.bands[i];
            double const mean = static_cast<double>(band.memberDays) / 30.0;
            std::cout << "  " << (i + 1) * 10 << (i + 1 == BANDS ? "+" : "s") << std::setw(10) << std::setprecision(0)
                      << mean << std::setw(8) << band.wishes << std::setw(11) << 100.0 * Part(band.alone, band.wishes)
                      << "%" << std::setw(7) << band.asked << std::setw(7) << band.given << std::setprecision(2)
                      << std::setw(14) << Part(band.given, mean) << std::setw(16)
                      << Part(static_cast<double>(band.worth) / GOLD, band.given) << "\n";
        }
        std::cout << "Sponsors, by their own level (things and mount gold, with postage)\n"
                  << "  level  gifts  spent (g)  g/member  giving days  share of spare gold on such a day\n";
        for (std::size_t i = 0; i < BANDS; ++i)
        {
            Totals::Band const& band = totals.bands[i];
            double const spent = static_cast<double>(band.spent) / GOLD;
            std::cout << "  " << (i + 1) * 10 << (i + 1 == BANDS ? "+" : "s") << std::setw(8) << band.gifts
                      << std::setw(11) << spent << std::setw(10)
                      << Part(spent, static_cast<double>(band.memberDays) / 30.0) << std::setw(13) << band.givingDays
                      << std::setw(12) << 100.0 * Part(band.share, static_cast<double>(band.givingDays)) << "%\n";
        }
        std::cout << "  the largest part of a day: " << 100.0 * totals.topShare << "%\n";
    }

    uint32_t wishes = 0;
    uint32_t alone = 0;
    uint32_t given = 0;
    for (Totals::Band const& band : totals.bands)
    {
        wishes += band.wishes;
        alone += band.alone;
        given += band.given;
    }
    std::cout << "Things: " << wishes << " wishes, " << std::setprecision(0) << 100.0 * Part(alone, wishes)
              << "% found no sponsor, " << given << " given. Ends of all gifts:";
    for (auto const& [end, count] : totals.ends)
        std::cout << " " << EndWord(end) << " " << count;
    std::cout << "\nMount gold: " << totals.goldWishes << " asks at a visit, "
              << 100.0 * Part(totals.goldAlone, totals.goldWishes) << "% found no sponsor, " << totals.goldGiven
              << " given" << std::setprecision(2) << ", mean "
              << Part(static_cast<double>(totals.goldSum) / GOLD, totals.goldGiven) << " g\n  "
              << totals.byGift + totals.bySaving + totals.without
              << " members lacked the gold at the riding level: " << totals.byGift << " mounted with a gift, "
              << totals.bySaving << " by their own savings, " << totals.without << " without a mount at the end,\n  "
              << totals.sunk << " of them given the gold, which their own reserve took\n";
    Check(given && totals.goldWishes, "the month has gifts");
}
}  // namespace

int main()
{
    for (Case const& each : Cases(Rules()))
        Check(each.ok, each.name);

    constexpr uint32_t WORLDS = 800;
    Totals totals;
    std::set<std::string> const faults = Search(Rules(), WORLDS, totals);
    Check(faults.empty(), "the invariants hold: " + Join(faults));
    std::cout << WORLDS << " random guilds, the gifts' ends:";
    for (auto const& [end, count] : totals.ends)
        std::cout << " " << EndWord(end) << " " << count;
    std::cout << "; mount gold given " << totals.goldGiven << "\n";
    // A search in which nothing happens proves nothing
    for (End const end : {End::Filled, End::GaveUp, End::Lapsed, End::AskerLeft, End::CrafterLeft, End::AskerDeleted,
                          End::CrafterDeleted})
        Check(totals.ends[end] > 0, "a gift ended by " + std::string(EndWord(end)));
    Check(totals.goldGiven > 0, "mount gold was given");

    uint32_t persons = 0;
    std::set<std::string> const personFaults = SearchPersons(Rules(), WORLDS, persons);
    Check(personFaults.empty(), "the invariants hold for persons: " + Join(personFaults));
    Check(persons > 0, "a person was given a thing");
    std::cout << WORLDS << " guilds with a person, gifts to it: " << persons << "\n";

    RunControls();

    std::cout << "\nAssumptions of the print: levels 10 to 59 evenly, a level in " << DAYS_PER_LEVEL
              << " days; gold by level from the first night (median, richest tenth), won back daily;\n"
                 "the reserve is half the level's median; an auction visit a day; at "
              << WISH_PER_VISIT * 100
              << "% of them a wished thing beyond the own money,\n"
                 "by 5% to 100% of the level's median gold; a lot is gone in "
              << LOT_GONE * 100 << "% of the cases; first riding and mount: 5 gold at level 20.\n";
    Month(20, 50, true);
    Month(67, 15, false);

    std::cout << "\nguild-gift-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
