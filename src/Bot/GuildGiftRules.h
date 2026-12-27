/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDGIFTRULES_H
#define _PLAYERBOT_GUILDGIFTRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <tuple>
#include <vector>

#include "GuildOrderRules.h"
#include "MailRules.h"

// Sponsoring among guildmates: what a member may be given, who gives it, and how much. Game-free;
// tests/guild-gift-rules-selftest.cpp holds the invariants and prints a guild's month.
//
// - A gift is an order of the kind Gift (GuildOrderRules.h), which has its course, its caps and the receiver's pause.
// - A sponsor is judged twice: when the gift is asked, by what it last told of its money, and by PayNow when it pays.
// - `spare`: copper above what the bot's own needs keep.
// - A person in the guild is given bags and armor alone, never gold, and only by one that knows it well.
namespace GuildGiftRules
{
constexpr uint32_t LEVELS_ABOVE = 10;  // a sponsor's, above the receiver
constexpr double DAY_SHARE = 0.05;     // of a sponsor's spare gold, at a middling generosity

// ---- What

enum class Thing : uint8_t
{
    Other,
    Bag,
    Gear  // the receiver would wear it now
};

// One lot the receiver found at the auction house for its own use
struct Offer
{
    uint32_t auction = 0;
    uint32_t item = 0;
    uint32_t units = 0;
    uint32_t price = 0;  // copper, the lot's buyout; 0: it has none
    float want = 0.0f;   // the more the better; the caller's scale
    Thing thing = Thing::Other;
};

// The bag or piece of gear it wants most of those it cannot pay; null: none. `spare`: the receiver's
inline Offer const* PickOffer(std::vector<Offer> const& offers, uint64_t spare)
{
    auto const rank = [](Offer const& each) { return std::make_tuple(-each.want, each.price, each.auction); };
    Offer const* best = nullptr;
    for (Offer const& each : offers)
        if (each.thing != Thing::Other && each.want > 0.0f && each.price > spare && (!best || rank(each) < rank(*best)))
            best = &each;
    return best;
}

// ---- For a person

constexpr uint32_t WEAR_SLOTS = 19;  // the equipment slots, numbered as the game's
// Those a gift of armor may fill: no shirt, tabard, weapon or off-hand
constexpr uint32_t GIFT_SLOTS = ((1u << 15) - 1) & ~(1u << 3);

// What a person wears, as far as a gift asks
struct PersonFacts
{
    uint32_t level = 0;
    uint32_t smallestBag = 0;                    // slots of its smallest bag; 0: a bag slot is empty
    std::array<uint16_t, WEAR_SLOTS> worn = {};  // item level by equipment slot; 0: empty
};

// One lot a sponsor found at its auction house for a person. A thing other than a bag or armor is Thing::Other
struct Candidate
{
    Offer offer;           // `want` is not read
    uint32_t typical = 0;  // copper, what the thing usually goes for; 0: not known
    uint32_t reqLevel = 0;
    bool usable = false;     // by the person's class and race
    uint32_t bagSlots = 0;   // of a bag that holds anything
    uint32_t itemLevel = 0;  // of armor
    uint32_t wearSlots = 0;  // of armor: a bit for each equipment slot it goes in
};

// A person online in a guild with a bot that knows it well, as the guild book last looked
struct GiftPerson
{
    uint32_t guid = 0;
    uint32_t guild = 0;
    uint32_t classId = 0;
    uint32_t raceMask = 0;
    PersonFacts facts;
    std::vector<uint32_t> knowers;  // the bots that may give to it
};

// What it adds to what the person wears: slots of a bag, item levels of armor; 0: nothing
inline uint32_t Gain(PersonFacts const& person, Candidate const& thing)
{
    if (!thing.usable || thing.reqLevel > person.level)
        return 0;
    if (thing.offer.thing == Thing::Bag)
        return thing.bagSlots > person.smallestBag ? thing.bagSlots - person.smallestBag : 0;
    if (thing.offer.thing != Thing::Gear)
        return 0;
    uint32_t gain = 0;
    for (uint32_t slot = 0; slot < WEAR_SLOTS; ++slot)
        if ((thing.wearSlots & GIFT_SLOTS & (1u << slot)) && thing.itemLevel > person.worn[slot])
            gain = std::max(gain, thing.itemLevel - person.worn[slot]);
    return gain;
}

// The thing a sponsor buys for a person; null: none. A bag before armor, then the greater gain, then the cheaper.
// None above its usual price, and none above `most`, the copper the sponsor may give
inline Offer const* PickForPerson(PersonFacts const& person, std::vector<Candidate> const& things, uint64_t most)
{
    auto const rank = [&person](Candidate const& each)
    {
        return std::make_tuple(each.offer.thing == Thing::Bag, Gain(person, each), ~each.offer.price,
                               ~each.offer.auction);
    };
    Candidate const* best = nullptr;
    for (Candidate const& each : things)
        if (each.offer.price && each.offer.price <= most && (!each.typical || each.offer.price <= each.typical) &&
            Gain(person, each) && (!best || rank(each) > rank(*best)))
            best = &each;
    return best ? &best->offer : nullptr;
}

// The first riding rank with its mount, as the receiver's upkeep list has it
struct MountFacts
{
    bool firstRank = false;  // the rank the bot lacks is the first one
    bool hadGold = false;    // it was given gold for it before: once in a bot's life
    uint32_t level = 0;
    uint32_t reqLevel = 0;
    uint32_t price = 0;    // copper: the training and the mount, or what of them is still to pay
    uint64_t savings = 0;  // copper it has for them
};

// The copper to ask for; 0: none
constexpr uint32_t MissingForMount(MountFacts const& facts)
{
    if (!facts.firstRank || facts.hadGold || facts.level < facts.reqLevel || facts.savings >= facts.price)
        return 0;
    return facts.price - static_cast<uint32_t>(facts.savings);
}

// ---- Who, and how much

// What a sponsor may still give today. The share is of what it could spare before today's gifts
inline uint64_t DayLeft(uint64_t spare, uint64_t givenToday, float generosity)
{
    if (generosity <= -1.0f)
        return 0;
    double const part = DAY_SHARE * (1.0 + std::min(generosity, 1.0f));
    uint64_t const share = static_cast<uint64_t>(static_cast<double>(spare + givenToday) * part);
    return share > givenToday ? std::min(share - givenToday, spare) : 0;
}

struct Sponsor
{
    uint32_t guid = 0;
    uint32_t level = 0;
    float generosity = -1.0f;  // the trait, -1..1
    bool isFriend = false;     // of the receiver
    uint32_t openGifts = 0;    // it has yet to give
    uint32_t offlineFor = 0;   // 0 while online
    uint64_t spare = 0;        // as it last told
    uint64_t givenToday = 0;   // copper, with the postage
    bool stranger = false;     // it knows the receiver too little: judged for a person alone
};

// Whether it may give `sum`, the price of an item or an amount of gold. The postage is a part of its share
inline bool MayGive(Sponsor const& sponsor, uint32_t receiver, uint32_t receiverLevel, uint32_t sum)
{
    return sum && !sponsor.stranger && sponsor.guid != receiver && sponsor.level >= receiverLevel + LEVELS_ABOVE &&
           sponsor.openGifts < GuildOrderRules::GIFTS_MOST_OPEN && sponsor.offlineFor < GuildRules::ACTIVE_WITHIN &&
           uint64_t{sum} + BankMail::POSTAGE_COPPER <= DayLeft(sponsor.spare, sponsor.givenToday, sponsor.generosity);
}

// 0: nobody. A friend first, then the most generous, then the richest, then the lowest guid
inline uint32_t PickSponsor(std::vector<Sponsor> const& members, uint32_t receiver, uint32_t receiverLevel,
                            uint32_t sum)
{
    auto const rank = [](Sponsor const& each)
    { return std::make_tuple(each.isFriend, each.generosity, each.spare, ~each.guid); };
    Sponsor const* best = nullptr;
    for (Sponsor const& each : members)
        if (MayGive(each, receiver, receiverLevel, sum) && (!best || rank(each) > rank(*best)))
            best = &each;
    return best ? best->guid : 0;
}

// PickSponsor for a person: the thing it was picked for, never gold
inline uint32_t PickPersonSponsor(std::vector<Sponsor> const& members, uint32_t person, uint32_t level,
                                  Offer const& offer)
{
    return offer.item ? PickSponsor(members, person, level, offer.price) : 0;
}

// The copper the sponsor pays for the open gift now, postage aside; 0: it gives the order up. `due`: the buyout of the
// lot at hand, or the gold still missing now, which the receiver may have saved meanwhile; 0: none. The sponsor's own
// facts must be read in the same moment
inline uint32_t PayNow(GuildOrderRules::Order const& gift, uint32_t due, uint64_t spare, uint64_t givenToday,
                       float generosity)
{
    if (gift.item && due > gift.money)
        return 0;
    uint32_t const sum = std::min(due, gift.money);
    return sum && uint64_t{sum} + BankMail::POSTAGE_COPPER <= DayLeft(spare, givenToday, generosity) ? sum : 0;
}

struct Lot
{
    uint32_t auction = 0;  // 0: none
    uint32_t price = 0;    // copper, its buyout
};

// The lot the sponsor buys for an open gift of an item: the one its receiver saw while it `stands`, else the cheapest
// of the others; none: it gives the order up. The seen lot needs no price: the order's money is its buyout
inline Lot PickLot(GuildOrderRules::Order const& gift, bool stands, std::vector<Lot> const& others, uint64_t spare,
                   uint64_t givenToday, float generosity)
{
    if (stands && PayNow(gift, gift.money, spare, givenToday, generosity))
        return {gift.auction, gift.money};

    Lot best;
    for (Lot const& each : others)
        if (each.price && (!best.auction || each.price < best.price))
            best = each;
    return PayNow(gift, best.price, spare, givenToday, generosity) ? best : Lot{};
}
}  // namespace GuildGiftRules

#endif
