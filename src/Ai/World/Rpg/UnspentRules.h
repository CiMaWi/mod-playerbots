/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UNSPENTRULES_H
#define _PLAYERBOT_UNSPENTRULES_H

#include <algorithm>
#include <cstdint>
#include <vector>

#include "BankMailTypes.h"

// Planner PW12: a visit that ends with its worth unspent leaves a record, and that worth counts toward no errand offer
// until the record changes. Without it the offer was read from standing stock: a mail left for want of a bag slot kept
// its worth in the seen worth and raised the mail errand again at once; lots the house held back stayed in the bags and
// raised the auction errand; wanted lines no live lot satisfies did the same. The craft visits have their own record
// (CraftRules.h FailedCraft). A record ends by a change, never by a clock, and lives in memory only. Pure and
// header-only so the selftests (mail-rules, errand-trips) check the code the server runs; economy's held stock to the
// bank (EC28) reads the same type.
namespace BankMail
{
// A mail visit that left an item for want of room. Free slots are the proxy MailRules' Fits uses besides the room on a
// partial stack, which is not tracked: an item that would fit a stack after a stack change waits for a slot or a mail
struct UnspentMail
{
    bool on{false};
    std::uint32_t freeSlots{0};  // free general bag slots when the visit ended
    std::uint32_t waiting{0};    // unread mails then
    std::uint32_t expected{0};   // copper of auction mail then (the seen worth leaves it out)

    bool operator==(UnspentMail const&) const = default;
};

// An auction visit that decided every lot it could and left stock for the bot: lots held back in the bags (a floor, a
// budget) and the buy list's lines no live lot satisfied. The numbers are read at the first offer after the visit, when
// the bags and the purse show what the visit left (a lot it listed has left the bags by then)
struct UnspentAuction
{
    std::uint8_t level{0};  // the bot's level at the visit's end: the lots' prices and the buy list depend on it
    bool held{false};
    bool heldSettled{false};
    std::uint32_t gain{0};  // the bag stock's gain over a vendor (CarriedKeeps::auctionGain)
    bool wanted{false};
    bool wantedSettled{false};
    std::uint32_t wantedWorth{0};  // the buy list's lines at their typical prices (AuctionWantedWorth)
    std::uint64_t spendable{0};    // the gold the market could spend: more of it can buy what the visit could not

    bool operator==(UnspentAuction const&) const = default;
};

// A bank visit that ran to its end and moved nothing (deposited and withdrew none): what it saw of the bot's room and
// of the kept items due at its level. The stop is offered again when the bags have more room or more is due
struct UnspentBank
{
    bool on{false};
    std::uint32_t freeSlots{0};  // free general bag slots when the visit ended
    std::uint32_t due{0};        // kept items due at the bot's level then (BankMail::DueAt)
    std::uint32_t deposit{0};    // slots the bank offer's deposit leg had then (carried stacks that fit the bank)

    bool operator==(UnspentBank const&) const = default;
};

// Economy 2 ED12: a stock purchase the core refused with no free slot left: its kind (a bit per Planner::UpkeepStock)
// and one lot of it
struct RefusedStock
{
    std::uint16_t kind{0};
    std::uint32_t item{0};
    std::uint32_t units{0};

    bool operator==(RefusedStock const&) const = default;
};

// The last refusal of each stock kind. No shop is offered for the kind until a slot frees or the lot fits a part stack
// or a quiver
struct UnspentShop
{
    std::vector<RefusedStock> refused;

    bool operator==(UnspentShop const&) const = default;
};

struct UnspentRecord
{
    UnspentMail mail;
    UnspentAuction auction;
    UnspentBank bank;
    UnspentShop shop;

    bool operator==(UnspentRecord const&) const = default;
};

// What the bot is now, as one errand check reads it
struct UnspentNow
{
    std::uint8_t level{0};
    std::uint32_t freeSlots{0};
    std::uint32_t waiting{0};
    std::uint32_t expected{0};
    std::uint32_t stockGain{0};
    std::uint32_t wantedWorth{0};
    std::uint64_t spendable{0};
    std::uint32_t bankDue{0};      // kept items due at the bot's level now
    std::uint32_t bankDeposit{0};  // deposit slots the bank offer has now
};

// The worths the errand check asked for, and the ones that still count
struct UnspentOffer
{
    std::uint32_t seenCopper{0};
    std::uint32_t stockGain{0};
    std::uint32_t wantedWorth{0};
    bool bankHeld{false};  // the bank record stands: the due items and deposit slots count toward no offer
};

// A mail plan's leaves that came from a full bag: a Refused or Unique leave has another cause that room does not end
inline bool LeftForSpace(std::vector<MailVerdict> const& verdicts)
{
    return std::any_of(verdicts.begin(), verdicts.end(), [](MailVerdict const& verdict)
                       { return verdict.choice == MailChoice::Leave && verdict.reason == MailReason::NoSpace; });
}

inline UnspentMail MailLeft(bool noSpace, std::uint32_t freeSlots, std::uint32_t waiting, std::uint32_t expected)
{
    return noSpace ? UnspentMail{true, freeSlots, waiting, expected} : UnspentMail{};
}

// The mail record still holds: no more room than the visit saw and no mail that came since. Room below it cannot take
// what room at it could not
inline bool MailStands(UnspentMail const& record, std::uint32_t freeSlots, std::uint32_t waiting,
                       std::uint32_t expected)
{
    return record.on && freeSlots <= record.freeSlots && waiting <= record.waiting && expected <= record.expected;
}

// A bank visit that moved nothing stores its room, due count and deposit slots; one that moved anything stores no
// record
inline UnspentBank BankLeft(bool movedNothing, std::uint32_t freeSlots, std::uint32_t due, std::uint32_t deposit)
{
    return movedNothing ? UnspentBank{true, freeSlots, due, deposit} : UnspentBank{};
}

// The bank record still holds: no more room than the visit saw, nothing more due and no more to deposit (kept stock
// looted since gives the deposit leg slots the visit did not see). A visit that moved nothing with that room, that due
// list and those deposit slots would move nothing again
inline bool BankStands(UnspentBank const& record, std::uint32_t freeSlots, std::uint32_t due, std::uint32_t deposit)
{
    return record.on && freeSlots <= record.freeSlots && due <= record.due && deposit <= record.deposit;
}

// A refusal with a slot free has another cause (a reputation or vendor condition): it leaves no record
inline void ShopRefused(UnspentShop& record, RefusedStock const& stock, std::uint32_t freeSlots)
{
    if (freeSlots)
        return;
    std::erase_if(record.refused, [&stock](RefusedStock const& before) { return before.kind == stock.kind; });
    record.refused.push_back(stock);
}

// The stock kinds no shop is offered for now (Planner::Snapshot::refusedStock). A free slot ends the record, and a lot
// that fits without one (`fits(item, units)`) ends its kind's
template <class Fits>
std::uint16_t RefusedKinds(UnspentShop& record, std::uint32_t freeSlots, Fits const& fits)
{
    std::erase_if(record.refused,
                  [freeSlots, &fits](RefusedStock const& stock) { return freeSlots || fits(stock.item, stock.units); });
    std::uint16_t kinds = 0;
    for (RefusedStock const& stock : record.refused)
        kinds |= stock.kind;
    return kinds;
}

// An auction visit that ran to its end replaces the record: held lots stay in the bags, and the wanted lines were
// not bought when the visit changed nothing (listed, bought and bid nothing), as the bot's purse and lots then stand
inline UnspentAuction AuctionLeft(std::uint8_t level, bool heldInBags, bool changedNothing)
{
    UnspentAuction record;
    record.level = level;
    record.held = heldInBags;
    record.wanted = changedNothing;
    return record;
}

// The errand check's read of the record: the worths that count after it, and the record updated. A level change or a
// rise ends the stock's record (the rise is stock the visit did not decide: a new stack, a better price, a new wanted
// line); a fall only lowers the line it is judged against, so the next rise from there counts
inline UnspentOffer CountedOffer(UnspentRecord& record, UnspentNow const& now, UnspentOffer const& asked)
{
    UnspentOffer counts = asked;
    if (record.mail.on)
    {
        if (MailStands(record.mail, now.freeSlots, now.waiting, now.expected))
            counts.seenCopper = 0;
        else
            record.mail = UnspentMail{};
    }

    if (record.bank.on)
    {
        if (BankStands(record.bank, now.freeSlots, now.bankDue, now.bankDeposit))
            counts.bankHeld = true;
        else
            record.bank = UnspentBank{};
    }

    UnspentAuction& auction = record.auction;
    if ((auction.held || auction.wanted) && auction.level != now.level)
        auction = UnspentAuction{};

    if (auction.held)
    {
        if (!auction.heldSettled || now.stockGain <= auction.gain)
        {
            auction.heldSettled = true;
            auction.gain = now.stockGain;
            counts.stockGain = 0;
        }
        else
        {
            auction.held = false;
        }
    }

    if (auction.wanted)
    {
        if (!auction.wantedSettled || (now.wantedWorth <= auction.wantedWorth && now.spendable <= auction.spendable))
        {
            // The first read after the visit sets the line; money is judged against the highest it stood at, as
            // lots no purse of that size could buy stay out of reach of a smaller one
            auction.spendable = auction.wantedSettled ? auction.spendable : now.spendable;
            auction.wantedSettled = true;
            auction.wantedWorth = now.wantedWorth;
            counts.wantedWorth = 0;
        }
        else
        {
            auction.wanted = false;
        }
    }
    return counts;
}
}  // namespace BankMail

#endif
