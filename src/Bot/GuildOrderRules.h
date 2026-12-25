/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERRULES_H
#define _PLAYERBOT_GUILDORDERRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "GuildRules.h"

// A member's order to a guildmate: when one is asked and of whom, its states, its deadlines and the way back of its
// materials. Game-free, as GuildRules.h; tests/guild-order-rules-selftest.cpp holds the invariants.
//
// - A craft order: the asker mails the materials, the crafter makes the item and mails it back for free, or mails the
//   materials back. A gather order has no materials: the guildmate mails what it gathered, or nothing.
// - A gift takes a gather order's course: the sponsor buys the item for the asker with its own money and mails it, or
//   mails gold. Its limits are its own: gifts do not count among the other orders, nor these among gifts.
// - The guild book judges orders on the world thread, while the bots mail on map threads by a view that may be a tick
//   old. So a mail can arrive after its order ended: what the crafter may do with it is JudgeMaterialMail's.
// - A person asks craft and gather orders too, by talk. It has no AI: it tells the guild book nothing, and its mails
//   carry no mark, so its materials are known by what is in the mail (GuildOrderLegs.h JudgeHandMail). None of them
//   stays with the crafter: what it owes never lapses, and a closed order is remembered for the mails still under way.
// - A crash can lose the word of a mail but not the mail. So both ends of a mail tell the same event, and telling it
//   twice changes nothing.
namespace GuildOrderRules
{
using GuildRules::DAY;
using GuildRules::RunningSpan;

// Kind and State are stored as numbers: add at the end only
enum class Kind : uint8_t
{
    Craft,
    Gather,
    Gift
};
constexpr std::array<std::string_view, 3> KIND_WORDS = {"craft", "gather", "gift"};

// The others have no materials: they are asked, then filled or over
constexpr bool TakesMaterials(Kind kind) { return kind == Kind::Craft; }

enum class State : uint8_t
{
    Asked,      // the asker has yet to mail the materials, or the gatherer or sponsor the goods
    Sent,       // the materials are the crafter's to work
    Returning,  // the crafter owes a mail: the materials, or the item where it is made already
    Ended,
    Rest  // a person's craft order: one mail did not hold all, and the crafter owes what is left (Order::extra)
};
constexpr std::array<std::string_view, 5> STATE_WORDS = {"asked", "sent", "returning", "ended", "rest"};

enum class End : uint8_t
{
    None,
    Filled,
    Returned,
    GaveUp,  // this and the next five: before the materials were sent, or a kind without any
    Lapsed,
    AskerLeft,
    CrafterLeft,
    GuildGone,
    AskerDeleted,
    CrafterDeleted,
    MaterialsKept,  // the crafter owed them past the last deadline
    Cancelled       // by the person that asked, before the materials were sent, or a kind without any
};
constexpr std::array<std::string_view, 12> END_WORDS = {
    "none",         "filled",     "returned",      "gave_up",         "lapsed",         "asker_left",
    "crafter_left", "guild_gone", "asker_deleted", "crafter_deleted", "materials_kept", "cancelled"};

enum class Event : uint8_t
{
    MaterialsSent,
    ProductSent,
    MaterialsReturned,
    GaveUp,  // the crafter refuses the order or cannot fill it
    AskerLeft,
    CrafterLeft,
    GuildGone,  // disbanded, or in no book any more
    AskerDeleted,
    CrafterDeleted,
    Lapsed,
    Cancelled,  // by the person that asked
    PartSent    // a person's craft order: the crafter mailed a part of what it owes
};
constexpr std::array<std::string_view, 12> EVENT_WORDS = {
    "materials_sent", "product_sent",  "materials_returned", "gave_up", "asker_left", "crafter_left",
    "guild_gone",     "asker_deleted", "crafter_deleted",    "lapsed",  "cancelled",  "part_sent"};

// Whose the materials are; at the end of an order, whose they stay
enum class Holder : uint8_t
{
    None,  // a kind without materials
    Asker,
    Crafter,
    Used,
    Deleted  // with a deleted character: the core returns its unread mail and destroys the rest
};
constexpr std::array<std::string_view, 5> HOLDER_WORDS = {"none", "asker", "crafter", "used", "deleted"};

constexpr std::string_view KindWord(Kind kind) { return KIND_WORDS[static_cast<std::size_t>(kind)]; }
constexpr std::string_view StateWord(State state) { return STATE_WORDS[static_cast<std::size_t>(state)]; }
constexpr std::string_view EndWord(End end) { return END_WORDS[static_cast<std::size_t>(end)]; }
constexpr std::string_view EventWord(Event event) { return EVENT_WORDS[static_cast<std::size_t>(event)]; }
constexpr std::string_view HolderWord(Holder holder) { return HOLDER_WORDS[static_cast<std::size_t>(holder)]; }

struct Material
{
    uint32_t entry = 0;
    uint32_t units = 0;

    bool operator==(Material const&) const = default;
};

struct Order
{
    uint32_t id = 0;
    uint32_t guild = 0;
    Kind kind = Kind::Craft;
    uint32_t asker = 0;
    uint32_t crafter = 0;  // or the gatherer, or the sponsor
    uint32_t item = 0;     // 0: a gift of gold
    uint32_t units = 0;
    uint32_t spell = 0;  // the recipe
    std::vector<Material> materials;
    uint32_t auction = 0;  // a gift: where the item was seen; another lot of it does as well
    uint32_t money = 0;    // copper. A gift: the most the item may cost, or without an item the gold to mail
    State state = State::Asked;
    End end = End::None;
    Holder holder = Holder::Asker;
    RunningSpan inState;
    bool byPerson = false;
    // The rest of a person's craft order alone
    uint32_t afterMail = 0;  // the highest mail id in the crafter's mailbox at the ask: only later mails are for it
    uint32_t mail = 0;       // the mail its materials came in; 0: none yet
    std::vector<Material> extra;  // the units in that mail beyond the materials. State::Rest: all that is still owed
};

inline bool IsPersonCraft(Order const& order) { return order.byPerson && TakesMaterials(order.kind); }

// Gold is given for the first riding rank and its mount alone, once in a bot's life
inline bool IsGoldGift(Order const& order) { return order.kind == Kind::Gift && !order.item; }

inline bool IsOpen(Order const& order) { return order.state != State::Ended; }

constexpr Holder HolderWhileOpen(Kind kind, State state)
{
    if (!TakesMaterials(kind))
        return Holder::None;
    return state == State::Asked ? Holder::Asker : Holder::Crafter;
}

// ---- When

constexpr uint32_t ASKER_MOST_OPEN = 2;
constexpr uint32_t CRAFTER_MOST_OPEN = 3;
constexpr uint32_t GIFTS_MOST_OPEN = 1;  // of the asker, and of the sponsor
constexpr uint32_t ASK_AGAIN_AFTER = DAY;

constexpr uint32_t AskerMostOpen(Kind kind) { return kind == Kind::Gift ? GIFTS_MOST_OPEN : ASKER_MOST_OPEN; }
constexpr uint32_t CrafterMostOpen(Kind kind) { return kind == Kind::Gift ? GIFTS_MOST_OPEN : CRAFTER_MOST_OPEN; }

// The casts that make at least the wanted units
constexpr uint32_t CastsFor(uint32_t units, uint32_t perCast)
{
    return perCast ? units / perCast + (units % perCast ? 1 : 0) : 0;
}

inline std::vector<Material> MaterialsFor(std::vector<Material> reagents, uint32_t casts)
{
    for (Material& each : reagents)
        each.units *= casts;
    return reagents;
}

struct AskFacts
{
    Kind kind = Kind::Craft;
    bool mailable = false;                       // the item is not bound to who makes it
    bool openForItem = false;                    // the asker has an open order for it, of any kind
    uint32_t openOfAsker = 0;                    // the asker's open orders; for a gift: its open gifts
    uint32_t sinceUnfilled = GuildRules::NEVER;  // since its last order for the item ended unfilled; for a gift: since
                                                 // its last gift ended, filled or not
    uint32_t crafter = 0;                        // PickCrafter's
    bool supplied = false;                       // each material is at hand, in the guild bank or on offer
    uint64_t materials = 0;                      // copper: their market value, those at hand too
    uint32_t postage = 0;                        // copper: the asker's own
    uint64_t offer = 0;                          // copper: the wanted units at the auction house; 0: not on offer
};

enum class Ask : uint8_t
{
    Ask,
    NotMailable,
    AlreadyOpen,
    TooMany,
    TooSoon,
    Nobody,
    NoMaterials,
    CheaperBought
};
constexpr std::array<std::string_view, 8> ASK_WORDS = {"ask",      "not_mailable", "already_open", "too_many",
                                                       "too_soon", "nobody",       "no_materials", "cheaper_bought"};

constexpr std::string_view AskWord(Ask ask) { return ASK_WORDS[static_cast<std::size_t>(ask)]; }

inline Ask JudgeAsk(AskFacts const& facts)
{
    if (!facts.mailable)
        return Ask::NotMailable;
    if (facts.openForItem)
        return Ask::AlreadyOpen;
    if (facts.openOfAsker >= AskerMostOpen(facts.kind))
        return Ask::TooMany;
    if (facts.sinceUnfilled < ASK_AGAIN_AFTER)
        return Ask::TooSoon;
    if (!facts.crafter)
        return Ask::Nobody;
    if (!TakesMaterials(facts.kind))
        return Ask::Ask;
    if (!facts.supplied)
        return Ask::NoMaterials;
    if (facts.offer && facts.materials + facts.postage >= facts.offer)
        return Ask::CheaperBought;
    return Ask::Ask;
}

// ---- Whom

// A guildmate that can make the item, or gathers the material
struct Crafter
{
    uint32_t guid = 0;
    uint32_t offlineFor = 0;  // 0 while online
    uint32_t open = 0;        // the open orders it has to fill or return; for a gift: the gifts
};

// 0: nobody. Online first, then the fewest open orders, then the lowest guid
inline uint32_t PickCrafter(std::vector<Crafter> const& crafters, uint32_t asker, Kind kind)
{
    auto const rank = [](Crafter const& each) { return std::make_tuple(each.offlineFor > 0, each.open, each.guid); };
    Crafter const* best = nullptr;
    for (Crafter const& each : crafters)
        if (each.guid != asker && each.offlineFor < GuildRules::ACTIVE_WITHIN && each.open < CrafterMostOpen(kind) &&
            (!best || rank(each) < rank(*best)))
            best = &each;
    return best ? best->guid : 0;
}

// ---- The course of an order

// Running time a state may last. Together they bound every order
constexpr uint32_t SEND_WITHIN = DAY;
constexpr uint32_t GATHER_WITHIN = 3 * DAY;  // a gift too
constexpr uint32_t CRAFT_WITHIN = 3 * DAY;
constexpr uint32_t RETURN_WITHIN = 3 * DAY;
// So long a person's closed craft order still tells a mail of its materials, which then goes back
constexpr uint32_t LATE_WITHIN = 3 * DAY;

constexpr uint32_t Deadline(Kind kind, State state)
{
    switch (state)
    {
        case State::Asked:
            return TakesMaterials(kind) ? SEND_WITHIN : GATHER_WITHIN;
        case State::Sent:
            return CRAFT_WITHIN;
        case State::Returning:
            return RETURN_WITHIN;
        default:
            return 0;
    }
}

inline bool IsOverdue(Order const& order)
{
    // A person's units are owed until they are mailed
    if (IsPersonCraft(order) && (order.state == State::Returning || order.state == State::Rest))
        return false;
    return IsOpen(order) && order.inState.seconds >= Deadline(order.kind, order.state);
}

inline void MoveTo(Order& order, State state)
{
    order.state = state;
    order.holder = HolderWhileOpen(order.kind, state);
    order.inState = {};
}

inline void EndOrder(Order& order, End end, Holder holder)
{
    order.state = State::Ended;
    order.end = end;
    order.holder = TakesMaterials(order.kind) ? holder : Holder::None;
    order.inState = {};
}

// The end of an order that nobody has mailed anything for
constexpr End EndBeforeSend(Event event)
{
    switch (event)
    {
        case Event::GaveUp:
            return End::GaveUp;
        case Event::AskerLeft:
            return End::AskerLeft;
        case Event::CrafterLeft:
            return End::CrafterLeft;
        case Event::GuildGone:
            return End::GuildGone;
        case Event::Lapsed:
            return End::Lapsed;
        case Event::Cancelled:
            return End::Cancelled;
        default:
            return End::None;
    }
}

// Whether the event changed the order; a row and a write are due then. One that no longer fits (told twice, too late,
// not yet overdue) changes nothing, and nothing changes an ended order
inline bool Apply(Order& order, Event event)
{
    if (!IsOpen(order) || (event == Event::Lapsed && !IsOverdue(order)))
        return false;

    bool const asked = order.state == State::Asked;
    switch (event)
    {
        case Event::MaterialsSent:
            if (!asked || !TakesMaterials(order.kind))
                return false;
            MoveTo(order, State::Sent);
            return true;
        case Event::ProductSent:
            if (order.state == State::Rest)
                return false;
            EndOrder(order, End::Filled, asked ? Holder::Asker : Holder::Used);
            return true;
        case Event::MaterialsReturned:
            if (asked)
                return false;
            EndOrder(order, End::Returned, Holder::Asker);
            return true;
        case Event::PartSent:
            if (asked || !IsPersonCraft(order))
                return false;
            MoveTo(order, State::Rest);
            return true;
        case Event::AskerDeleted:
            EndOrder(order, End::AskerDeleted, asked ? Holder::Deleted : Holder::Crafter);
            return true;
        case Event::CrafterDeleted:
            EndOrder(order, End::CrafterDeleted, asked ? Holder::Asker : Holder::Deleted);
            return true;
        default:
            break;
    }

    if (asked)
        EndOrder(order, EndBeforeSend(event), Holder::Asker);
    else if (order.state == State::Sent)
        MoveTo(order, State::Returning);
    else if (event == Event::Lapsed)
        EndOrder(order, End::MaterialsKept, Holder::Crafter);
    else
        return false;
    return true;
}

// `elapsed`: GuildRules::SinceLook's
inline bool PassTime(Order& order, uint32_t elapsed)
{
    order.inState = GuildRules::CountSpan(order.inState, elapsed, true);
    return Apply(order, Event::Lapsed);
}

// The guilds the two are in now; 0: none. Finds every way a member leaves; a deletion is told as it happens
inline std::optional<Event> JudgeGuilds(Order const& order, bool guildStands, uint32_t askerGuild,
                                        uint32_t crafterGuild)
{
    if (!guildStands)
        return Event::GuildGone;
    if (askerGuild != order.guild)
        return Event::AskerLeft;
    if (crafterGuild != order.guild)
        return Event::CrafterLeft;
    return std::nullopt;
}

// ---- The crafter's part

enum class MailStep : uint8_t
{
    Take,
    Tell,     // MaterialsSent, and leave the mail: the order may end before the word arrives
    SendBack  // unopened, by the mailbox's own return; MaterialsReturned is told where the order is open
};

// A mail of materials in the crafter's mailbox. `order`: the one the mail names, as the view shows it; null when it is
// not open any more
inline MailStep JudgeMaterialMail(Order const* order)
{
    if (!order || (order->state != State::Asked && order->state != State::Sent))
        return MailStep::SendBack;
    return order->state == State::Sent ? MailStep::Take : MailStep::Tell;
}

// ---- The table row, one per open order and per closed one that is still remembered (LATE_WITHIN)

// "entry:units,..."
inline std::string WriteMaterials(std::vector<Material> const& materials)
{
    std::ostringstream out;
    for (Material const& each : materials)
        out << (out.tellp() > 0 ? "," : "") << each.entry << ':' << each.units;
    return out.str();
}

// Reads up to the first thing that is no material
inline std::vector<Material> ReadMaterials(std::string const& text)
{
    std::vector<Material> materials;
    std::istringstream in(text);
    char colon = 0;
    char comma = 0;
    for (Material each; in >> each.entry >> colon >> each.units && colon == ':'; in >> comma)
        if (each.entry && each.units)
            materials.push_back(each);
    return materials;
}

struct Row
{
    uint32_t id = 0;
    uint32_t guild = 0;
    uint8_t kind = 0;
    uint32_t asker = 0;
    uint32_t crafter = 0;
    uint32_t item = 0;
    uint32_t units = 0;
    uint32_t spell = 0;
    std::string materials;
    uint8_t state = 0;
    uint32_t seconds = 0;  // in the state
    uint32_t auction = 0;
    uint32_t money = 0;
    uint8_t person = 0;
    uint32_t afterMail = 0;
    uint32_t mail = 0;
    std::string extra;
};

inline Row WriteRow(Order const& order)
{
    return {order.id,
            order.guild,
            static_cast<uint8_t>(order.kind),
            order.asker,
            order.crafter,
            order.item,
            order.units,
            order.spell,
            WriteMaterials(order.materials),
            static_cast<uint8_t>(order.state),
            order.inState.seconds,
            order.auction,
            order.money,
            static_cast<uint8_t>(order.byPerson),
            order.afterMail,
            order.mail,
            WriteMaterials(order.extra)};
}

// Whether the order wants what its kind can give: an item, or a gift of gold; only a gift names a sum, and the auction
// of its item
constexpr bool IsWantSound(Order const& order)
{
    if (order.kind != Kind::Gift)
        return order.item && order.units && !order.auction && !order.money;
    return order.money && !order.item == !order.units && !order.item == !order.auction;
}

// Whether what an order keeps of a person's mails fits its state
inline bool IsHandPartSound(Order const& order)
{
    if (!IsPersonCraft(order))
        return !order.afterMail && !order.mail && order.extra.empty() && IsOpen(order) && order.state != State::Rest &&
               !(order.byPerson && order.kind == Kind::Gift);
    if (order.mail && order.mail <= order.afterMail)
        return false;
    if (order.state == State::Asked || order.state == State::Ended)
        return !order.mail && order.extra.empty();
    return order.state != State::Rest || !order.extra.empty();
}

// None: no row of an open order. State::Ended: a person's closed one
inline std::optional<Order> ReadRow(Row const& row)
{
    if (row.kind >= KIND_WORDS.size() || row.state >= STATE_WORDS.size())
        return std::nullopt;

    Order order;
    order.id = row.id;
    order.guild = row.guild;
    order.kind = static_cast<Kind>(row.kind);
    order.asker = row.asker;
    order.crafter = row.crafter;
    order.item = row.item;
    order.units = row.units;
    order.spell = row.spell;
    order.materials = ReadMaterials(row.materials);
    order.auction = row.auction;
    order.money = row.money;
    order.byPerson = row.person;
    order.afterMail = row.afterMail;
    order.mail = row.mail;
    order.extra = ReadMaterials(row.extra);
    order.state = static_cast<State>(row.state);
    order.holder = HolderWhileOpen(order.kind, order.state);
    order.inState = {row.seconds, row.seconds};

    bool const bare = !TakesMaterials(order.kind);
    if (!order.id || !order.asker || !order.crafter || order.asker == order.crafter || !IsWantSound(order) ||
        !IsHandPartSound(order) || bare != order.materials.empty() || (bare && order.state != State::Asked))
        return std::nullopt;
    return order;
}
}  // namespace GuildOrderRules

#endif
