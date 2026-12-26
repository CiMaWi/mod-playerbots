/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMANSWERRULES_H
#define _PLAYERBOT_ITEMANSWERRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

// Consolidation 4, CN20: one answer per item (an entry with its random property): how many units the bot keeps, for
// which purposes, how many are spare, what each is worth, and which bag slots go when space runs short. Pure: the
// reader hands in what the bot holds and what claims it; no game object, no clock, the same input gives the same
// answer. tests/item-answer-selftest.cpp checks it
//
// How claims combine (CN.21). A claim is one of three sorts:
//   used up: a guild order, a quest, the profession path and the crafts take the unit away, each its own, so they add
//   up;
//   held: a stock, a piece to wear, a token. One unit serves all of these at once, so only the largest counts;
//   a floor: what came from the guild bank. The bot keeps at least so many, whatever the other claims are.
// kept = the larger of the floor and (the used-up units together + the largest held claim), at most what the bot has.
// A held claim comes on top of the used-up ones, because a unit handed in or crafted away is gone from the stock.
// With too few units the guild order is served first, since its units are not the bot's own, then the quest, then the
// held claims, then the plan and the crafts: water is a cooking material too, and the bot's last drink must stay a
// protected one (CN.20).
//
// What the reader owes the claims:
//   one claim per kind: several quests, two rings or two sockets are one claim with their units together (a second
//   held claim of a kind counts as a second use of the same units, not as more);
//   Path comes without the units Quest already holds, TownRun as its part beyond the path;
//   NoPlanStacks only for a bot without a profession plan (CN.22); with one, what the plan does not name is spare;
//   Tool one unit for each tool (CN.54), none while the bot wears a copy;
//   held units count wherever they are, bank and mail too.
//
// What a unit is worth, in copper (CN.20, CN.23):
//   spare: its best outlet, wherever the bot stands, or what RoomRulesOf gives it for full bags; nothing without
//   both, so it goes first;
//   kept: what getting it again costs, the claim's worthEach; the largest where it serves several held claims, and
//   never less than a spare unit brings, since the bot could sell it too.
// Quality is no part of it, and there is no random factor per bot. Full bags compare whole slots by the sum of their
// units, so a stack of cloth can outlast a green piece. What never goes: the units IsProtected names, with the whole
// stack they reach into, and every stack of an untouchable item.
//
// What the reader owes the worths:
//   what RoomRulesOf says of the thing: untouchable or not, and the worth of a spare unit without an outlet;
//   a Token claim over every token held (CN.37): a unit beyond the claim is spare and may go;
//   a worthEach for every claim that is not protected; without one the unit counts as its best outlet;
//   a piece for a later level its worth as an upgrade to come (CN.39);
//   conjured food and water what demand gives a unit, other work of the bot's own MADE_AGAIN_WORTH.
//
// What a seller owes: untouchable speaks of destroying only, and an untouchable item without a claim counts as spare.
// Who sells or lists asks KeptInBags, not spare alone
namespace ItemAnswer
{
// The purpose of a kept unit. The order is the order the claims are served in when the bot has too few
enum class Claim : std::uint8_t
{
    // Used up
    Order,  // held for a guild order: not the bot's own
    Quest,

    // Held
    Provision,  // food and water only
    Ammo,
    Reagent,  // class reagents, soul shards (CN.41)
    PetFood,
    Potion,  // potions, scrolls and coatings
    Gear,    // about to be worn
    GearLater,
    RecipeLater,
    WeaponToLearn,
    Socket,
    Glyph,
    Token,  // battleground and quest tokens, the tokens saved up for a piece
    Tool,   // a profession's tool
    NoPlanStacks,

    // Used up
    Path,       // the profession plan's materials
    SaleCraft,  // reagents of the queued crafts for sale
    SaleInput,  // what the sale orders use beside the inputs they buy
    TownRun,

    GuildBank  // a floor
};

inline constexpr std::uint32_t CLAIM_KINDS = static_cast<std::uint32_t>(Claim::GuildBank) + 1;
static_assert(CLAIM_KINDS <= 32, "the claims to leave out are a 32 bit mask");

inline constexpr bool IsFloor(Claim claim) { return claim == Claim::GuildBank; }
// Used up and served before the held claims
inline constexpr bool IsServedFirst(Claim claim) { return claim <= Claim::Quest; }
inline constexpr bool IsUsedUp(Claim claim)
{
    return IsServedFirst(claim) || (claim >= Claim::Path && !IsFloor(claim));
}
inline constexpr bool IsHeld(Claim claim) { return !IsUsedUp(claim) && !IsFloor(claim); }

// The bit of a claim in Decide's leaveOut
inline constexpr std::uint32_t MaskOf(Claim claim) { return 1u << static_cast<std::uint32_t>(claim); }

// The kept units no full bag destroys (CN.20, CN.37): what a guild order or a quest wants, food, water, ammunition, a
// piece about to be worn, tokens, one of each tool. All other kept units have a price and may go
inline constexpr bool IsProtected(Claim claim)
{
    return claim == Claim::Order || claim == Claim::Quest || claim == Claim::Provision || claim == Claim::Ammo ||
           claim == Claim::Gear || claim == Claim::Token || claim == Claim::Tool;
}

// One kept unit that only the bot's own work brings back and no market prices: a soul shard, a healthstone, a mana gem.
// A nominal of one gold, above plain junk (a grey misc item sells for less, but for the dearest few)
inline constexpr std::uint32_t MADE_AGAIN_WORTH = 10000;

// A spare unit of conjured food or water (CN.56): a stack of 20 is worth a silver, above plain junk
inline constexpr std::uint32_t CONJURED_FOOD_WORTH = 5;

// What an item is by its kind, for full bags
struct Thing
{
    bool hearthstone = false;
    bool key = false;
    bool charter = false;         // a guild charter
    bool bag = false;             // a bag or a quiver the bot does not wear
    bool ownedQuestItem = false;  // the bot owns it as a quest item
    bool startsQuest = false;     // a quest the bot can take
    bool questWants = false;      // the Quest claim has units
    bool questItem = false;       // by its template
    bool bookOrQuest = false;     // of the recipe or the quest class
    bool priced = false;          // a vendor pays for it
    bool vendorSells = false;     // a vendor sells it for gold
    bool bound = false;           // it binds
    bool shard = false;           // a soul shard: those beyond the claim go first (CN.41)
    bool conjured = false;
    bool usable = false;
    bool food = false;             // food or water
    std::uint32_t potionEach = 0;  // a potion: what a vendor pays for an ordinary one of its strength
};

struct RoomRules
{
    bool untouchable = false;      // no unit of it is ever destroyed
    bool sellable = false;         // untouchable, but a seller may take the spare units
    std::uint32_t spareWorth = 0;  // copper a spare unit counts as in full bags; no offer

    bool operator==(RoomRules const&) const = default;
};

// Full bags take nothing that neither money nor work brings back (CN.20, CN.37), so no owned quest item, not even units
// beyond what its quest counts (QU.3); of a material a quest wants a buyer may have those. A quest item the bot does
// not own is an ordinary item, but not a book or a quest item that no vendor prices and that does not bind (CN.57). Any
// other thing without a price that does not bind stays too, but a buyer may have it; such a potion counts as an
// ordinary one. What a vendor sells and never buys back (arrows, spices, some mounts) stays as well
inline constexpr RoomRules RoomRulesOf(Thing const& thing)
{
    constexpr RoomRules STAYS{.untouchable = true};
    constexpr RoomRules STAYS_UNLESS_SOLD{.untouchable = true, .sellable = true};

    if (thing.hearthstone || thing.key || thing.charter)
        return STAYS;
    if (thing.startsQuest || (thing.ownedQuestItem && (thing.questItem || !thing.questWants)))
        return STAYS;
    if (thing.bag || thing.ownedQuestItem)
        return STAYS_UNLESS_SOLD;
    if (thing.conjured)
        return {.spareWorth = thing.food && thing.usable ? CONJURED_FOOD_WORTH : 0};
    if (thing.priced || thing.shard)
        return {};
    if (thing.vendorSells)
        return thing.questItem ? RoomRules{} : STAYS_UNLESS_SOLD;
    if (thing.bound)
        return thing.questItem ? RoomRules{} : STAYS;
    if (thing.bookOrQuest)
        return STAYS;
    if (thing.questItem)
        return {};
    return thing.potionEach ? RoomRules{.spareWorth = thing.potionEach} : STAYS_UNLESS_SOLD;
}

// An ordinary potion: tradable, and a vendor pays for it
struct PotionPrice
{
    std::uint32_t item = 0;
    std::uint16_t kind = 0;  // what it does
    std::uint8_t sub = 0;
    std::int64_t strength = 0;
    std::uint32_t sellEach = 0;
    std::uint32_t buyEach = 0;  // what getting one costs

    bool operator==(PotionPrice const&) const = default;
};

// The ordinary potion that does the same and comes nearest in strength. Of equally near ones the one in the middle of
// their prices: some vendors' goods cost a trifle, and an engineer's injector a fortune. Null: none does it
inline PotionPrice const* OrdinaryPotion(std::span<PotionPrice const> potions, std::uint16_t kind, std::uint8_t sub,
                                         std::int64_t strength)
{
    auto const gapOf = [strength](PotionPrice const& potion)
    { return potion.strength < strength ? strength - potion.strength : potion.strength - strength; };

    std::vector<PotionPrice const*> nearest;
    for (PotionPrice const& potion : potions)
    {
        if (potion.kind != kind || potion.sub != sub)
            continue;
        if (!nearest.empty() && gapOf(potion) < gapOf(*nearest.front()))
            nearest.clear();
        if (nearest.empty() || gapOf(potion) == gapOf(*nearest.front()))
            nearest.push_back(&potion);
    }
    if (nearest.empty())
        return nullptr;

    std::sort(nearest.begin(), nearest.end(), [](PotionPrice const* a, PotionPrice const* b)
              { return std::tuple(a->sellEach, a->item) < std::tuple(b->sellEach, b->item); });
    return nearest[nearest.size() / 2];
}

struct Claimed
{
    Claim why = Claim::Quest;
    std::uint32_t units = 0;
    std::uint32_t worthEach = 0;  // copper: what getting one again costs
    std::uint8_t dueLevel = 0;    // 0: due now
    std::uint16_t dueSkill = 0;   // 0: due now

    bool operator==(Claimed const&) const = default;
};

struct Held
{
    std::uint32_t bags = 0;
    std::uint32_t bank = 0;
    std::uint32_t mail = 0;
};

enum class Outlet : std::uint8_t
{
    None,
    Vendor,
    Listing,
    Disenchant
};

struct Offer
{
    Outlet outlet = Outlet::None;
    std::uint32_t copperEach = 0;

    bool operator==(Offer const&) const = default;
};

struct Input
{
    Held held;
    std::uint32_t extra = 0;  // units the bot does not have yet: loot, a reward, a lot
    std::span<Claimed const> claims;
    std::array<Offer, 3> offers;  // the plain vendor price, the bot's own belief of a listing, a disenchant
    RoomRules room;
};

// Kept units with one worth
struct KeptRun
{
    std::uint32_t units = 0;
    std::uint32_t worthEach = 0;
    bool isProtected = false;

    bool operator==(KeptRun const&) const = default;
};

struct Answer
{
    std::uint32_t kept = 0;
    std::uint32_t spare = 0;  // kept + spare = held + extra

    // What each claim got, in the order they are served; units 0: the bot has none left for it. Held claims share
    // units, so their parts may add up to more than kept
    std::vector<Claimed> parts;

    Offer best;                    // what a spare unit brings; Outlet::None: nothing
    std::uint32_t spareWorth = 0;  // what it counts as in full bags, at least that
    std::vector<KeptRun> runs;     // the kept units, each once, in the order the stacks hold them
    bool untouchable = false;
    bool sellable = false;  // untouchable, but the spare units may be sold
};

// The highest offer, the first of equal ones; an offer of nothing is none
inline Offer BestOf(std::span<Offer const> offers)
{
    Offer best;
    for (Offer const& offer : offers)
        if (offer.outlet != Outlet::None && offer.copperEach > best.copperEach)
            best = offer;
    return best;
}

// leaveOut: claims that do not count, by MaskOf ("as if nothing were kept for this"). Leaving a claim out never raises
// kept. Without Quest, the units Path came without stay missing: a caller that needs them passes the full Path.
// Whoever destroys leaves nothing out: a claim left out protects nothing
inline Answer Decide(Input const& in, std::uint32_t leaveOut = 0)
{
    std::uint32_t const total = in.held.bags + in.held.bank + in.held.mail + in.extra;

    Answer answer;
    answer.best = BestOf(in.offers);
    answer.spareWorth = std::max(answer.best.copperEach, in.room.spareWorth);
    answer.untouchable = in.room.untouchable;
    answer.sellable = in.room.sellable;
    for (Claimed const& claim : in.claims)
        if (claim.units && !(leaveOut & MaskOf(claim.why)))
            answer.parts.push_back(claim);

    // Every field takes part, so the order the claims came in changes nothing
    auto const served = [](Claimed const& claim)
    { return std::tuple(claim.why, ~claim.worthEach, claim.dueLevel, claim.dueSkill, claim.units); };
    std::sort(answer.parts.begin(), answer.parts.end(),
              [&served](Claimed const& a, Claimed const& b) { return served(a) < served(b); });

    // A used-up claim takes its units away
    std::uint32_t left = total;
    auto const useUp = [&answer, &left](Claimed& part)
    {
        part.units = std::min(part.units, left);
        left -= part.units;
        if (part.units)
            answer.runs.push_back({part.units, std::max(part.worthEach, answer.spareWorth), IsProtected(part.why)});
    };

    // The order's and the quest's first; the held ones share what is left; the other used-up ones follow below
    std::uint32_t largestHeld = 0;
    for (Claimed& part : answer.parts)
        if (IsServedFirst(part.why))
            useUp(part);
        else if (IsHeld(part.why))
        {
            part.units = std::min(part.units, left);
            largestHeld = std::max(largestHeld, part.units);
        }

    // The held claims all begin at the same unit, so a unit serves every claim that reaches as far as it
    for (std::uint32_t from = 0; from < largestHeld;)
    {
        std::uint32_t until = largestHeld;
        KeptRun run{.worthEach = answer.spareWorth};
        for (Claimed const& part : answer.parts)
        {
            if (!IsHeld(part.why) || part.units <= from)
                continue;
            until = std::min(until, part.units);
            run.worthEach = std::max(run.worthEach, part.worthEach);
            run.isProtected |= IsProtected(part.why);
        }
        run.units = until - from;
        answer.runs.push_back(run);
        from = until;
    }

    left -= largestHeld;

    for (Claimed& part : answer.parts)
        if (IsUsedUp(part.why) && !IsServedFirst(part.why))
            useUp(part);

    // A floor adds only what the other claims leave short of it
    for (Claimed& part : answer.parts)
        if (IsFloor(part.why))
        {
            part.units = std::min(part.units, total);
            Claimed rest = part;
            rest.units -= std::min(rest.units, total - left);
            useUp(rest);
        }

    answer.spare = left;
    answer.kept = total - answer.spare;
    return answer;
}

// Of so many units in the bags, those a seller or a lister leaves there
inline std::uint32_t KeptInBags(Answer const& answer, std::uint32_t inBags)
{
    return answer.untouchable && !answer.sellable ? inBags : std::min(answer.kept, inBags);
}

// A material that waits for its skill may lie in the bank (BankRules.h ShareEntry), so a lister of the bags' units
// counts what the bank holds toward the path's claim, and the town run's units it then covers no longer. Not with a
// guild order. townRun: all the units the town run takes
inline void ServeFromBank(std::vector<Claimed>& claims, Held& held, std::uint32_t townRun)
{
    std::uint32_t quest = 0;
    Claimed* path = nullptr;
    Claimed* run = nullptr;
    for (Claimed& claim : claims)
    {
        if (claim.why == Claim::Order && claim.units)
            return;
        if (claim.why == Claim::Quest)
            quest += claim.units;
        else if (claim.why == Claim::Path)
            path = &claim;
        else if (claim.why == Claim::TownRun)
            run = &claim;
    }
    if (!path)
        return;

    std::uint32_t const served = std::min(path->units, held.bank);
    path->units -= served;
    held.bank -= served;
    std::uint32_t const inBags = quest + path->units;
    std::uint32_t const more = townRun > inBags ? townRun - inBags : 0;
    if (run)
        run->units = more;
    else if (more)
        claims.push_back({Claim::TownRun, more});
}

struct ListedStack
{
    std::uint32_t guid = 0;
    std::uint32_t count = 0;
    std::uint8_t bag = 0;
    std::uint8_t slot = 0;
};

// The units of a bag stack a lister may take, `kept` of the entry's bag units staying. They lie in the stacks the
// lister looked at before (`tried`, in that order: a partly listed stack keeps what it was left with), then in the
// order the bank rule carries them (BankRules.h CarriedBefore: the larger first, then bag and slot). 0 for a stack that
// is not among them
inline std::uint32_t ListableUnits(std::uint32_t kept, std::vector<ListedStack> stacks,
                                   std::span<std::uint32_t const> tried, std::uint32_t guid)
{
    auto const rank = [tried](ListedStack const& stack)
    { return std::find(tried.begin(), tried.end(), stack.guid) - tried.begin(); };
    std::sort(stacks.begin(), stacks.end(),
              [&rank](ListedStack const& a, ListedStack const& b)
              {
                  return std::tuple(rank(a), b.count, a.bag, a.slot, a.guid) <
                         std::tuple(rank(b), a.count, b.bag, b.slot, b.guid);
              });
    for (ListedStack const& stack : stacks)
    {
        std::uint32_t const stays = std::min(kept, stack.count);
        if (stack.guid == guid)
            return stack.count - stays;
        kept -= stays;
    }
    return 0;
}

// The claim that says why units stay in the bags: a guild order's, else the one with the most units (of equals the
// first served). None: more stays than the claims hold, by what the item is
inline std::optional<Claim> KeptFor(Answer const& answer, std::uint32_t keptInBags)
{
    if (keptInBags > answer.kept)
        return std::nullopt;

    Claimed const* most = nullptr;
    for (Claimed const& part : answer.parts)
    {
        if (part.why == Claim::Order && part.units)
            return Claim::Order;
        if (part.units && (!most || part.units > most->units))
            most = &part;
    }
    return most ? std::optional<Claim>(most->why) : std::nullopt;
}

// What the item usage makes of the answer (CN20c)
enum class Word : std::uint8_t
{
    Open,         // the answer leaves units in the bags to go, or there are none: the usage says where they go
    Keep,         // every carried unit is kept
    KeepForLater  // the same, mostly as gear for a later level
};

// The word a claim gives when it keeps every carried unit
inline constexpr Word WordFor(Claim claim)
{
    switch (claim)
    {
        case Claim::GearLater:
            return Word::KeepForLater;
        case Claim::GuildBank:  // the bot has no use of its own for it, and the word lets its visit give it back
            return Word::Open;
        default:
            return Word::Keep;
    }
}

// One word for all carried units: an entry kept in part stays open, and its seller leaves the kept units (KeptInBags).
// What is untouchable without a claim gets no word: that is about destroying only
inline Word WordOf(Input const& in)
{
    Answer const answer = Decide(in, MaskOf(Claim::GuildBank));
    if (!in.held.bags || answer.kept < in.held.bags)
        return Word::Open;
    std::optional<Claim> const why = KeptFor(answer, in.held.bags);
    return why ? WordFor(*why) : Word::Open;
}

// The kept units over the entry's stacks, in the order they are carried in (bags before bank): the first stacks hold
// them. For destroying, a stack with one kept unit is a kept slot; for selling and listing only its kept units stay
inline std::vector<std::uint32_t> KeptOfStacks(Answer const& answer, std::span<std::uint32_t const> stacks)
{
    std::vector<std::uint32_t> kept;
    kept.reserve(stacks.size());
    std::uint32_t left = answer.kept;
    for (std::uint32_t const stack : stacks)
    {
        kept.push_back(std::min(stack, left));
        left -= kept.back();
    }
    return kept;
}

struct SlotWorth
{
    std::uint64_t copper = 0;
    std::uint32_t kept = 0;    // of the stack's units
    bool untouchable = false;  // never destroyed

    bool operator==(SlotWorth const&) const = default;
};

// The worth of the entry's stacks, in the order KeptOfStacks takes them
inline std::vector<SlotWorth> WorthOfSlots(Answer const& answer, std::span<std::uint32_t const> stacks)
{
    std::vector<SlotWorth> slots;
    slots.reserve(stacks.size());
    std::size_t run = 0;
    std::uint32_t runLeft = answer.runs.empty() ? 0 : answer.runs.front().units;
    for (std::uint32_t const stack : stacks)
    {
        SlotWorth slot{.untouchable = answer.untouchable};
        while (slot.kept < stack && run < answer.runs.size())
        {
            KeptRun const& from = answer.runs[run];
            std::uint32_t const units = std::min(stack - slot.kept, runLeft);
            slot.kept += units;
            slot.copper += std::uint64_t{units} * from.worthEach;
            slot.untouchable |= from.isProtected;
            runLeft -= units;
            if (!runLeft && ++run < answer.runs.size())
                runLeft = answer.runs[run].units;
        }
        slot.copper += std::uint64_t{stack - slot.kept} * answer.spareWorth;
        slots.push_back(slot);
    }
    return slots;
}

// The worth of loot not taken yet, for Decide's answer with the loot as extra: the kept units lie in the entry's stacks
// first (KeptOfStacks' order), then in the mail, and only what those leave open is the loot's
inline SlotWorth WorthOfLoot(Answer const& answer, std::span<std::uint32_t const> stacks, std::uint32_t inMail,
                             std::uint32_t loot)
{
    std::vector<std::uint32_t> all(stacks.begin(), stacks.end());
    all.push_back(inMail);
    all.push_back(loot);
    return WorthOfSlots(answer, all).back();
}

// Which slots, of all the bags' items together, make room for so many: the least total worth first, of equal ones the
// one with fewer kept units, then the earlier. None when fewer than that may go: a part of the room helps nobody
inline std::vector<std::size_t> SlotsToGive(std::span<SlotWorth const> slots, std::uint32_t wanted)
{
    std::vector<std::size_t> give;
    for (std::size_t i = 0; i < slots.size(); ++i)
        if (!slots[i].untouchable)
            give.push_back(i);
    if (give.size() < wanted)
        return {};

    auto const cheaper = [slots](std::size_t a, std::size_t b)
    { return std::tuple(slots[a].copper, slots[a].kept, a) < std::tuple(slots[b].copper, slots[b].kept, b); };
    std::sort(give.begin(), give.end(), cheaper);
    give.resize(wanted);
    return give;
}
}  // namespace ItemAnswer

#endif
