/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERLEDGER_H
#define _PLAYERBOT_GUILDORDERLEDGER_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GuildOrderRules.h"

// The open guild orders in memory, and what of them is still to be written: table rows, world log rows, the view. It is
// game-free and used by one thread; GuildOrderBoard gives it the facts. tests/guild-order-ledger-selftest.cpp.
namespace GuildOrderRules
{
struct Unfilled
{
    uint32_t item = 0;
    uint32_t at = 0;  // game time of the order's end
};

// The copper a sponsor gave, with the postage. The day begins with its first gift
struct GivenGold
{
    uint64_t copper = 0;
    uint32_t since = 0;  // game time

    uint64_t Today(uint32_t now) const { return now >= since && now - since < DAY ? copper : 0; }
};

// One bot's part in the orders
struct BotOrders
{
    std::vector<Order> asked;        // open, by it
    std::vector<Order> toMake;       // open, for it to fill or to return
    std::vector<Unfilled> unfilled;  // asked by it and ended unfilled since the start, not older than ASK_AGAIN_AFTER
    std::map<uint32_t, std::string> names;  // of the other ends, for the mails: the guild book's to fill
    std::optional<uint32_t> giftAt;         // game time its last gift ended, filled or not; none since the start
    GivenGold given;                        // to guildmates, since the start
    uint32_t mountGold = 0;                 // copper it was given for its first mount; stored, once in its life
    std::vector<Order> closed;  // persons' craft orders to it that are over, for the mails of their materials that come
};
using OrderView = std::unordered_map<uint32_t, BotOrders>;  // by guid counter

// The orders that count against the same cap as one of the kind: gifts for a gift, all others for another
inline uint32_t OpenOf(std::vector<Order> const& orders, Kind kind)
{
    return static_cast<uint32_t>(std::count_if(orders.begin(), orders.end(), [kind](Order const& each)
                                               { return (each.kind == Kind::Gift) == (kind == Kind::Gift); }));
}

// The order's facts that the asker's own orders answer. facts.kind is set
inline void AddOwnOrders(AskFacts& facts, BotOrders const& asker, uint32_t item, uint32_t now)
{
    facts.openOfAsker = OpenOf(asker.asked, facts.kind);
    facts.openForItem =
        std::any_of(asker.asked.begin(), asker.asked.end(), [item](Order const& each) { return each.item == item; });
    auto const since = [now](uint32_t at) { return now > at ? now - at : 0; };
    if (facts.kind == Kind::Gift)
    {
        if (asker.giftAt)
            facts.sinceUnfilled = since(*asker.giftAt);
        return;
    }
    for (Unfilled const& each : asker.unfilled)
        if (each.item == item)
            facts.sinceUnfilled = std::min(facts.sinceUnfilled, since(each.at));
}

// Where the two of an order are now
struct Standing
{
    bool guildStands = false;  // the order's guild is in the guild book
    bool askerExists = false;
    bool crafterExists = false;
    uint32_t askerGuild = 0;
    uint32_t crafterGuild = 0;
};

inline std::optional<Event> JudgeStanding(Order const& order, Standing const& standing)
{
    if (!standing.askerExists)
        return Event::AskerDeleted;
    if (!standing.crafterExists)
        return Event::CrafterDeleted;
    return JudgeGuilds(order, standing.guildStands, standing.askerGuild, standing.crafterGuild);
}

// What a word on a person's craft order brings with it
struct Brought
{
    uint32_t mail = 0;            // MaterialsSent: the mail they came in
    std::vector<Material> units;  // MaterialsSent: those beyond the order's materials. PartSent: those still owed
};

class Ledger
{
public:
    // One world log row
    struct Change
    {
        Order order;                 // after it
        std::optional<Event> event;  // none: it was asked
        uint32_t lasted = 0;         // running time in the state before
    };

    // An order's id stays in the mails, longer than its row. The caller starts at the game time, so that ids of an
    // earlier run are not used again
    explicit Ledger(uint32_t firstId = 1) : _nextId(firstId) {}

    void StartAt(uint32_t firstId) { _nextId = std::max(_nextId, firstId); }

    // A stored row; false: it is no open order, and will be deleted
    bool Load(Row const& row)
    {
        _nextId = std::max(_nextId, row.id + 1);
        std::optional<Order> const order = ReadRow(row);
        if (!order)
        {
            _deletes.insert(row.id);
            return false;
        }
        (IsOpen(*order) ? _orders : _closed)[row.id] = {*order};
        _viewStale = true;
        return true;
    }

    // Whether MailsUpTo has to be told
    bool KnowsMails() const
    {
        return !_closed.empty() || std::any_of(_orders.begin(), _orders.end(),
                                               [](auto const& each) { return IsPersonCraft(each.second.order); });
    }

    // After the last Load: the highest id of any mail now. The core numbers new mails from there, so it gives the ids
    // of deleted mails a second time
    void MailsUpTo(uint32_t highest)
    {
        for (Orders* const orders : {&_orders, &_closed})
            for (auto& [id, held] : *orders)
            {
                Order& order = held.order;
                if (order.afterMail <= highest && order.mail <= highest)
                    continue;
                order.afterMail = std::min(order.afterMail, highest);
                if (order.mail > highest)
                    order.mail = 0;
                _dirty.insert(id);
                _viewStale = true;
            }
    }

    // A stored row: the gold the bot was given for its first mount
    void LoadMountGold(uint32_t bot, uint32_t copper)
    {
        _mountGold[bot] = copper;
        _viewStale = true;
    }

    // Whether the bot may be given this now, but for its pause (Put)
    bool MayBeGiven(uint32_t bot, bool gold) const
    {
        return !(gold && _mountGold.contains(bot)) &&
               std::none_of(_orders.begin(), _orders.end(), [bot](auto const& each)
                            { return each.second.order.asker == bot && each.second.order.kind == Kind::Gift; });
    }

    // Takes the order as Asked and gives it its id. The asker weighed it by an older view, so the ledger's own part is
    // judged again
    Ask Put(Order order, uint32_t now)
    {
        order.id = _nextId;
        order.end = End::None;
        order.mail = 0;
        order.extra.clear();
        MoveTo(order, State::Asked);
        if (!ReadRow(WriteRow(order)))
            return Ask::NoMaterials;
        if (IsGoldGift(order) && _mountGold.contains(order.asker))
            return Ask::TooMany;

        AskFacts facts;
        facts.kind = order.kind;
        facts.mailable = true;
        facts.supplied = true;
        facts.crafter =
            PickCrafter({{order.crafter, 0, OpenOf(Of(order.crafter).toMake, order.kind)}}, order.asker, order.kind);
        AddOwnOrders(facts, Of(order.asker), order.item, now);
        Ask const answer = JudgeAsk(facts);
        if (answer != Ask::Ask)
            return answer;

        ++_nextId;
        _orders[order.id] = {order, now};
        _dirty.insert(order.id);
        _changes.push_back({std::move(order), std::nullopt, 0});
        _viewStale = true;
        return answer;
    }

    // A bot's word of what it did. Only its own part of its own order is believed
    bool Tell(uint32_t id, uint32_t bot, Event event, uint32_t now, Brought const& brought = {})
    {
        auto const found = _orders.find(id);
        if (found == _orders.end())
            return false;

        Order& order = found->second.order;
        bool const byCrafter = bot == order.crafter;
        // Both ends of a mail tell it; only the crafter gives up
        bool const mail =
            event == Event::MaterialsSent || event == Event::ProductSent || event == Event::MaterialsReturned;
        bool const crafters = event == Event::GaveUp || event == Event::PartSent;
        if (!(mail && (byCrafter || bot == order.asker)) && !(crafters && byCrafter))
            return false;
        if (!IsPersonCraft(order))
            return Commit(found, event, now);

        // A person tells nothing. Its crafter names the mail, once
        if (!byCrafter)
            return false;
        if (event == Event::MaterialsSent)
        {
            if (order.state != State::Asked || brought.mail <= order.afterMail)
                return false;
            order.mail = brought.mail;
            order.extra = brought.units;
        }
        else if (event == Event::PartSent)
        {
            if (order.state == State::Asked || brought.units.empty())
                return false;
            order.extra = brought.units;
        }
        return Commit(found, event, now);
    }

    // The person that asked wants it no more. False: no such order, or it is owed back already
    bool Cancel(uint32_t id, uint32_t asker, uint32_t now)
    {
        auto const found = _orders.find(id);
        return found != _orders.end() && found->second.order.byPerson && found->second.order.asker == asker &&
               Commit(found, Event::Cancelled, now);
    }

    // What the asker of an open gift of gold still misses. The sum never rises, and the gift ends at 0. False: it has
    // none
    bool LowerGold(uint32_t asker, uint32_t missing, uint32_t now)
    {
        auto const found = std::find_if(_orders.begin(), _orders.end(), [asker](auto const& each)
                                        { return each.second.order.asker == asker && IsGoldGift(each.second.order); });
        if (found == _orders.end())
            return false;

        if (!missing)
            Commit(found, Event::GaveUp, now);
        else if (missing < found->second.order.money)
        {
            found->second.order.money = missing;
            _dirty.insert(found->first);
            _viewStale = true;
        }
        return true;
    }

    // Gold for its first mount is on its way to the bot, after the word that filled its order. It counts also when the
    // order had ended before, and another one asked since ends
    void MailGold(uint32_t bot, uint32_t copper, uint32_t now)
    {
        LowerGold(bot, 0, now);
        _mountGold[bot] = copper;
        _mountGoldDirty.insert(bot);
        _viewStale = true;
    }

    // A sponsor paid for a gift. It counts whatever comes of the order
    void AddGiven(uint32_t sponsor, uint64_t copper, uint32_t now)
    {
        std::erase_if(_given, [now](auto const& each) { return !each.second.Today(now); });
        auto const [found, isNew] = _given.try_emplace(sponsor);
        if (isNew)
            found->second.since = now;
        found->second.copper += copper;
        _viewStale = true;
    }

    // The next open order in a round over all of them
    Order const* Next()
    {
        if (_orders.empty())
            return nullptr;
        auto next = _orders.upper_bound(_cursor);
        if (next == _orders.end())
            next = _orders.begin();
        _cursor = next->first;
        return &next->second.order;
    }

    // Judges one open order by where its two are, then by its time
    void Look(uint32_t id, Standing const& standing, uint32_t now)
    {
        auto const found = _orders.find(id);
        if (found == _orders.end())
            return;

        Held& held = found->second;
        if (std::optional<Event> const event = JudgeStanding(held.order, standing); event && Commit(found, *event, now))
            return;

        uint32_t const elapsed = GuildRules::SinceLook(held.lastLook, now);
        held.lastLook = now;
        uint32_t const lasted = held.order.inState.seconds + elapsed;
        if (PassTime(held.order, elapsed))
            Note(found, Event::Lapsed, lasted, now);
        else if (GuildRules::IsStoreDue(held.order.inState))
            _dirty.insert(id);
    }

    // The time of the closed orders, all at once: there are few, and nothing else is to be judged
    void PassClosed(uint32_t now)
    {
        for (auto each = _closed.begin(); each != _closed.end();)
        {
            auto const current = each++;
            uint32_t const elapsed = GuildRules::SinceLook(current->second.lastLook, now);
            current->second.lastLook = now;
            AgeClosed(current, elapsed);
        }
    }

    // A fixture: the open orders the bot is part of have run `seconds` longer; the number of them. Its closed ones too
    uint32_t Age(uint32_t bot, uint32_t seconds, uint32_t now)
    {
        for (auto each = _closed.begin(); each != _closed.end();)
        {
            auto const current = each++;
            if (current->second.order.asker == bot || current->second.order.crafter == bot)
                AgeClosed(current, seconds);
        }
        uint32_t aged = 0;
        for (auto each = _orders.begin(); each != _orders.end();)
        {
            auto const current = each++;
            Held& held = current->second;
            if (held.order.asker != bot && held.order.crafter != bot)
                continue;

            ++aged;
            uint32_t const lasted = held.order.inState.seconds + seconds;
            if (PassTime(held.order, seconds))
                Note(current, Event::Lapsed, lasted, now);
            else
                _dirty.insert(current->first);
        }
        return aged;
    }

    // The bot is deleted: its orders end
    void Forget(uint32_t bot, uint32_t now)
    {
        for (auto each = _orders.begin(); each != _orders.end();)
        {
            auto const current = each++;
            Order const& order = current->second.order;
            if (order.asker == bot)
                Commit(current, Event::AskerDeleted, now);
            else if (order.crafter == bot)
                Commit(current, Event::CrafterDeleted, now);
        }
        for (auto each = _closed.begin(); each != _closed.end();)
        {
            auto const current = each++;
            if (current->second.order.asker == bot || current->second.order.crafter == bot)
                DropClosed(current);
        }
        std::erase_if(_unfilled, [bot](auto const& each) { return each.first.first == bot; });
        _gifts.erase(bot);
        _mountGoldDirty.erase(bot);
        _viewStale = _mountGold.erase(bot) || _viewStale;
        _viewStale = _given.erase(bot) || _viewStale;
    }

    // Before the last write: the time counted since each row's last one
    void StoreTimes()
    {
        for (Orders const* const orders : {&_orders, &_closed})
            for (auto const& [id, held] : *orders)
                if (held.order.inState.seconds != held.order.inState.stored)
                    _dirty.insert(id);
    }

    bool HasWrites() const { return !_dirty.empty() || !_deletes.empty() || !_mountGoldDirty.empty(); }

    // The rows to write; the caller writes them
    std::vector<Row> TakeWrites()
    {
        std::vector<Row> rows;
        rows.reserve(_dirty.size());
        for (uint32_t const id : _dirty)
        {
            auto const open = _orders.find(id);
            Order& order = (open != _orders.end() ? open->second : _closed.at(id)).order;
            order.inState.stored = order.inState.seconds;
            rows.push_back(WriteRow(order));
        }
        _dirty.clear();
        return rows;
    }

    // The ids whose rows go; none of them is in TakeWrites
    std::set<uint32_t> TakeDeletes() { return std::exchange(_deletes, {}); }
    // The new rows of gold given for a first mount: bot and copper. They belong in the transaction of TakeDeletes
    std::vector<std::pair<uint32_t, uint32_t>> TakeMountGold()
    {
        std::vector<std::pair<uint32_t, uint32_t>> rows;
        rows.reserve(_mountGoldDirty.size());
        for (uint32_t const bot : std::exchange(_mountGoldDirty, {}))
            rows.emplace_back(bot, _mountGold.at(bot));
        return rows;
    }

    std::vector<Change> TakeChanges() { return std::exchange(_changes, {}); }

    // An order was asked, changed its state or ended since the last View. Its running time alone does not count
    bool IsViewStale() const { return _viewStale; }

    OrderView View()
    {
        _viewStale = false;
        OrderView view;
        for (auto const& [id, held] : _orders)
        {
            view[held.order.asker].asked.push_back(held.order);
            view[held.order.crafter].toMake.push_back(held.order);
        }
        for (auto const& [id, held] : _closed)
            view[held.order.crafter].closed.push_back(held.order);
        for (auto const& [key, at] : _unfilled)
            view[key.first].unfilled.push_back({key.second, at});
        for (auto const& [asker, at] : _gifts)
            view[asker].giftAt = at;
        for (auto const& [sponsor, given] : _given)
            view[sponsor].given = given;
        for (auto const& [bot, copper] : _mountGold)
            view[bot].mountGold = copper;
        return view;
    }

    std::size_t Size() const { return _orders.size(); }
    std::size_t ClosedSize() const { return _closed.size(); }

private:
    struct Held
    {
        Order order;
        uint32_t lastLook = 0;  // game time, 0: none since the start
    };
    using Orders = std::map<uint32_t, Held>;  // by id; ordered, so the round can go on after the last one

    BotOrders Of(uint32_t bot) const
    {
        BotOrders orders;
        for (auto const& [id, held] : _orders)
            if (held.order.asker == bot)
                orders.asked.push_back(held.order);
            else if (held.order.crafter == bot)
                orders.toMake.push_back(held.order);
        for (auto each = _unfilled.lower_bound({bot, 0}); each != _unfilled.end() && each->first.first == bot; ++each)
            orders.unfilled.push_back({each->first.second, each->second});
        if (auto const gift = _gifts.find(bot); gift != _gifts.end())
            orders.giftAt = gift->second;
        return orders;
    }

    void DropClosed(Orders::iterator found)
    {
        _dirty.erase(found->first);
        _deletes.insert(found->first);
        _closed.erase(found);
        _viewStale = true;
    }

    void AgeClosed(Orders::iterator found, uint32_t elapsed)
    {
        RunningSpan& span = found->second.order.inState;
        span = GuildRules::CountSpan(span, elapsed, true);
        if (span.seconds >= LATE_WITHIN)
            DropClosed(found);
        else if (GuildRules::IsStoreDue(span))
            _dirty.insert(found->first);
    }

    bool Commit(Orders::iterator found, Event event, uint32_t now)
    {
        uint32_t const lasted = found->second.order.inState.seconds;
        if (!Apply(found->second.order, event))
            return false;
        Note(found, event, lasted, now);
        return true;
    }

    // The order changed. An ended one leaves the ledger here
    void Note(Orders::iterator found, Event event, uint32_t lasted, uint32_t now)
    {
        uint32_t const id = found->first;
        Held& held = found->second;
        _changes.push_back({held.order, event, lasted});
        _viewStale = true;
        if (IsOpen(held.order))
        {
            held.lastLook = now;
            _dirty.insert(id);
            return;
        }

        auto const isOver = [now](auto const& each)
        { return now > each.second && now - each.second >= ASK_AGAIN_AFTER; };
        if (held.order.kind == Kind::Gift)
        {
            std::erase_if(_gifts, isOver);
            _gifts[held.order.asker] = now;
            if (IsGoldGift(held.order) && held.order.end == End::Filled)
            {
                _mountGold[held.order.asker] = held.order.money;
                _mountGoldDirty.insert(held.order.asker);
            }
        }
        else if (held.order.end != End::Filled)
        {
            std::erase_if(_unfilled, isOver);
            _unfilled[{held.order.asker, held.order.item}] = now;
        }
        // A mail of its materials may still be under way, or come once more
        bool const remembered =
            IsPersonCraft(held.order) && held.order.end != End::AskerDeleted && held.order.end != End::CrafterDeleted;
        if (remembered)
        {
            Held& closed = _closed[id];
            closed = {held.order, now};
            closed.order.mail = 0;
            closed.order.extra.clear();
            _dirty.insert(id);
        }
        else
        {
            _dirty.erase(id);
            _deletes.insert(id);
        }
        _orders.erase(found);
    }

    uint32_t _nextId;
    uint32_t _cursor = 0;
    Orders _orders;
    Orders _closed;  // persons' craft orders for LATE_WITHIN after their end; they count for nothing and hold no units
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> _unfilled;  // by asker and item: the game time of the end
    std::map<uint32_t, uint32_t> _gifts;                          // by asker: the game time its last gift ended
    std::map<uint32_t, GivenGold> _given;                         // by sponsor
    std::map<uint32_t, uint32_t> _mountGold;                      // by who was given it: the copper for its first mount
    std::set<uint32_t> _mountGoldDirty;                           // bots in _mountGold
    std::set<uint32_t> _dirty;                                    // ids in _orders or _closed
    std::set<uint32_t> _deletes;                                  // ids in neither
    std::vector<Change> _changes;
    bool _viewStale = false;
};
}  // namespace GuildOrderRules

#endif
