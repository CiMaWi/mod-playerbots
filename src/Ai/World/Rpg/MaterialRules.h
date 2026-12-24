/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MATERIALRULES_H
#define _PLAYERBOT_MATERIALRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GatherRateRules.h"
#include "GoalModel.h"
#include "RecipeIndex.h"

// Sources and costs of materials (professions plan WR9, PLAN 3.6 and 3.7): for an item, the ways a bot can get it
// and what one unit costs it, in the planner's value units (XP-equivalent). One number: the cheaper of buying and
// getting. Buying costs the copper weighed by the bot's need factor; getting costs its minutes at what a minute is
// worth to the bot, and a risky place makes each minute worth less and adds the expected cost of dying. A made
// material costs its inputs plus its casts, a processed one its input by the expected yield, a disenchanted one the
// sale of the bot's own gear it gives up (WR14d) or a green bought at auction for it (profession coverage WPC18).
// Buying at auction (auction house plan WA7a, PLAN 3.7) costs the
// market's typical price, weighed by the need factor like a vendor's. No source means blocked, never free. Pure and
// std only: the caller fills the rates (WR11), the place risk (WR13b) and the auction prices (Market::View).
// The pure-rules shape is adapted from Solfood/mod-playerbots CraftPlanRules.h at e8c3eb42, the bounded dependency
// expansion (depth, work and quantity bounds) from damienselarez/mod-playerbots ProfessionPlan.h at be691a93
// (GPL v2), without their order-dependent work counter: a query evaluates every (item, depth) it reaches once.
namespace Materials
{
enum class Kind : std::uint8_t
{
    Blocked,    // no way found
    Bought,     // a vendor that always stocks it, for gold
    Gathered,   // mining or herbalism nodes
    Made,       // a recipe of the index
    Processed,  // disenchanting (the bot's own unwanted gear), prospecting or milling
    Fished,     // empty until WR16b
    Dropped,    // kill loot and skinning: the recipe index's drop rows from questing's source index (WR20a)
    Auction     // the market's typical price (auction house WA7a); none without a market
};

enum class Cause : std::uint8_t
{
    None,
    NoSource,
    TooDangerous,  // found only where the bot cannot go safely: out of reach for now
    Bound          // a cycle of recipes or a chain beyond the depth, work or quantity bound
};

constexpr std::uint32_t MAX_DEPTH = 8;        // recipe levels below the material asked for
constexpr std::size_t MAX_WORK = 2048;        // (item, depth) evaluations of one query
constexpr std::uint32_t MAX_QUANTITY = 1000;  // units of one material along an expansion
constexpr float CAST_FLOOR_MS = 1500.0f;      // [E] a cast takes at least the global cooldown
constexpr float PROCESS_CAST_MS = 3000.0f;    // [E] one disenchant, prospect or mill cast
constexpr double COST_EPSILON = 1e-9;         // equal costs: the lower kind and source id win

// The skinning skill a creature of a level asks for (the core's SpellEffects.cpp); the skill path and the gather rules
// read it too
constexpr std::uint32_t SKIN_FREE_BELOW = 10;  // creatures below level 10 ask no skill
constexpr std::uint32_t SKIN_LOW_BELOW = 20;
constexpr std::uint32_t SKIN_LOW_PER_LEVEL = 10;
constexpr std::uint32_t SKIN_PER_LEVEL = 5;

constexpr std::uint32_t SkinRequirement(std::uint32_t level)
{
    return level < SKIN_FREE_BELOW  ? 0
           : level < SKIN_LOW_BELOW ? (level - SKIN_FREE_BELOW) * SKIN_LOW_PER_LEVEL
                                    : level * SKIN_PER_LEVEL;
}

// The fight estimate (WR20a, PLAN 3.7): one kill of a creature of the bot's own level, alone, from the pull to the
// corpse, the rest after it included; each level the creature lies above the bot lengthens it by a share, each level
// below shortens it, down to a floor; an elite takes a multiple. A creature more than a few levels above the bot is
// refused, and so is an elite near the bot's level for a bot alone. WR20b's farm rules use the same estimate
constexpr float FIGHT_SECONDS = 30.0f;           // [E] a kill at the bot's level, rest included
constexpr float FIGHT_PER_LEVEL = 0.15f;         // [E] the share each level of difference adds or takes off
constexpr float FIGHT_FLOOR_SHARE = 0.3f;        // [E] a creature far below dies in this share of the time
constexpr float FIGHT_ELITE_FACTOR = 3.0f;       // [E] an elite takes this many times as long
constexpr std::uint32_t FIGHT_LEVELS_ABOVE = 3;  // [E] a creature more levels above the bot than this is refused
constexpr std::uint32_t ELITE_LEVELS_BELOW = 5;  // [E] a bot alone fights an elite only this many levels below it
constexpr float ELITE_SHARE_REFUSED = 0.5f;      // a row is elite for the refusal from this share
constexpr float LOOT_SECONDS = 3.0f;             // [E] to step onto the corpse and loot it
constexpr float SKIN_SECONDS = 5.0f;             // the cast and the loot of one skin
constexpr std::uint8_t BOTH_SIDES = 3;           // a side bit per team (1 << team), as DropRow::friendlyTo

// A team's side bit (0 Alliance, 1 Horde); another value is no side known
constexpr std::uint8_t SideBit(std::uint32_t team)
{
    return team < 2 ? static_cast<std::uint8_t>(1u << team) : BOTH_SIDES;
}

inline char const* KindWord(Kind kind)
{
    switch (kind)
    {
        case Kind::Bought:
            return "bought";
        case Kind::Gathered:
            return "gathered";
        case Kind::Made:
            return "made";
        case Kind::Processed:
            return "processed";
        case Kind::Fished:
            return "fished";
        case Kind::Dropped:
            return "dropped";
        case Kind::Auction:
            return "auction";
        default:
            return "blocked";
    }
}

inline char const* CauseWord(Cause cause)
{
    switch (cause)
    {
        case Cause::NoSource:
            return "no_source";
        case Cause::TooDangerous:
            return "too_dangerous";
        case Cause::Bound:
            return "bound";
        default:
            return "none";
    }
}

// The danger of a place, the planner's risk inputs (GoalModel.h RiskInput) with deaths per hour of play there
struct PlaceRisk
{
    float levelsAbove{0.0f};
    float eliteShare{0.0f};
    float deathsPerHour{0.0f};
    float enemyShare{0.0f};
};

// The planner's own measures for this bot (MoneyNeedRules.h Need and BAND_XP_PER_MINUTE), in value units
struct Rates
{
    float exchange{0.0f};     // a copper's neutral worth (Need.exchange): shows a value as copper
    float factor{0.0f};       // the bot's copper weight (Need.factor): larger for a bot short of gold
    float minuteValue{0.0f};  // what a minute is worth (the band's XP per minute)
    float cautionWeight{1.0f};
    std::uint8_t groupSize{1};
    float runSpeed{Planner::QuestPlan::DEFAULT_RUN_SPEED};  // yards per second
};

// How the bot comes by a recipe it does not know (WPC50): it comes with the skill, or it is learned first (step)
struct Teaching
{
    bool offered{false};
    bool step{false};
    std::uint32_t skill{0};  // from this skill on
};

struct Bot
{
    std::unordered_map<std::uint16_t, std::uint32_t> skills;  // skill line -> value
    // The recipe spells the bot knows (planner PN9): the core casts a known recipe below its first rank, so its rank
    // gates only the unknown ones (learning it). Null: none; the owner outlives the bot's pricing
    std::set<std::uint32_t> const* known{nullptr};
    // WPC7b: only what the bot knows makes an item: the bill of a quest counts what it has yet to learn on its own
    bool knownOnly{false};
    Rates rates;
    PlaceRisk anyZone;  // the risk of a zone not in zones
    std::unordered_map<std::uint32_t, PlaceRisk> zones;
    std::vector<std::uint32_t> reach;  // the zones it may gather in, sorted (WR11: reach and level); empty: every zone
    std::uint32_t level{0};            // the fight estimate's (a drop source); 0 counts as level 1
    std::uint8_t side{BOTH_SIDES};     // its side's bit in DropRow::friendlyTo (1 << team); both: not known
    // Per unit, what buying an item at auction costs before the need factor: the market's typical price
    // (Market::View::BuyCopperOf, WA7a); empty, or 0 for an item: no auction offer, the vendor-only cost
    std::function<std::uint32_t(std::uint32_t)> auctionCopper;
    // Buyers asked for the item at auction and did not get it (Market::View::OpenAsks, ED5e); empty: never
    std::function<bool(std::uint32_t)> askedInVain;
    // Per disenchant group (Recipes::Process::source, an item's DisenchantID), the lowest typical unit price of a green
    // of the group the market lists (Market::View::GreenCopperOf, WPC18); empty, or 0 for a group: no green to buy
    std::function<std::uint32_t(std::uint32_t)> greenCopper;
    // Minutes per take as bots get them per zone and way (professions WPC13b): a node's gathering and a kill take the
    // estimate over their static minutes, the prior; empty: the static rule
    GatherRate::View gatherRates;
    // WPC50: how the bot comes by a recipe it does not know, at whatever skill; empty: every recipe of its rank makes
    // (nothing is known of the bot's trainers and shops)
    std::function<Teaching(Recipes::Recipe const&)> teaches;

    [[nodiscard]] bool Reaches(std::uint32_t zone) const
    {
        return reach.empty() || std::binary_search(reach.begin(), reach.end(), zone);
    }

    [[nodiscard]] std::uint32_t Skill(std::uint32_t skill) const
    {
        auto const found = skills.find(static_cast<std::uint16_t>(skill));
        return found == skills.end() ? 0u : found->second;
    }

    // a derived scroll recipe (WPC35) is known with its enchant spell
    [[nodiscard]] bool Knows(std::uint32_t spell) const { return known && known->count(Recipes::CastSpell(spell)); }

    [[nodiscard]] PlaceRisk const& RiskOf(std::uint32_t zone) const
    {
        auto const found = zones.find(zone);
        return found == zones.end() ? anyZone : found->second;
    }
};

// What one unit costs the bot by its cheapest source
struct Cost
{
    Kind kind{Kind::Blocked};
    Cause cause{Cause::NoSource};
    double value{0.0};       // value units per unit
    double minutes{0.0};     // minutes one unit takes to get (gathering and casts, its inputs' included)
    double copperPaid{0.0};  // copper paid per unit (its inputs' included)
    std::uint32_t via{0};    // the item bought, the zone gathered in, the recipe spell or the processed item
    // The index's recipes still to learn for it, its inputs' first, each once (WPC50); their fees are not in the value
    std::vector<Recipes::Recipe const*> learns{};

    [[nodiscard]] bool Blocked() const { return kind == Kind::Blocked; }
    void Learns(std::vector<Recipes::Recipe const*> const& more)
    {
        for (Recipes::Recipe const* recipe : more)
            if (std::find(learns.begin(), learns.end(), recipe) == learns.end())
                learns.push_back(recipe);
    }
    // The value as neutral copper
    [[nodiscard]] double CopperWorth(Rates const& rates) const
    {
        return rates.exchange > 0.0f ? value / rates.exchange : 0.0;
    }
};

// One step of an expansion: how many units of an item, from which source
struct Line
{
    std::uint32_t item{0};
    Kind kind{Kind::Blocked};
    std::uint32_t via{0};
    std::uint64_t quantity{0};
};

struct Expansion
{
    Cost unit;                 // the asked item's unit cost
    Cause cause{Cause::None};  // set when blocked
    std::vector<Line> lines;   // the asked item first, then its inputs, in the order they are reached

    [[nodiscard]] bool Blocked() const { return cause != Cause::None; }
};

inline Cost BlockedBy(Cause cause)
{
    Cost cost;
    cost.cause = cause;
    return cost;
}

inline bool Cheaper(Cost const& a, Cost const& b)
{
    if (b.Blocked())
        return !a.Blocked();
    if (a.Blocked())
        return false;
    if (std::abs(a.value - b.value) > COST_EPSILON * std::max(1.0, std::abs(b.value)))
        return a.value < b.value;
    return std::tie(a.kind, a.via) < std::tie(b.kind, b.via);
}

// The minutes a cast takes
inline double CastMinutes(float castMs) { return std::max(castMs, CAST_FLOOR_MS) / Planner::Goals::MINUTE_MS; }

// The value one minute at a place costs: the planner's risk term (a session there, weighted by caution) makes the
// minute worth less, and the expected cost of dying is added; negative when the place is refused
inline double MinuteCost(PlaceRisk const& risk, Rates const& rates)
{
    using namespace Planner::Goals;
    float const deathsPerSession = std::max(risk.deathsPerHour, 0.0f) * GRIND_MINUTES / WorldTravel::MINUTES_PER_HOUR;
    float const weighted =
        RawRisk({risk.levelsAbove, risk.eliteShare, deathsPerSession, risk.enemyShare}, rates.groupSize) *
        rates.cautionWeight;
    if (weighted > RISK_REFUSE)
        return -1.0;
    double const deathsPerMinute = std::max(risk.deathsPerHour, 0.0f) / WorldTravel::MINUTES_PER_HOUR;
    return rates.minuteValue * (1.0 + weighted + deathsPerMinute * DEATH_MINUTES);
}

// The minutes one fight with a creature takes a bot alone (the fight estimate above); it never falls with the
// creature's level or its elite share
inline double FightMinutes(double creatureLevel, std::uint32_t botLevel, float eliteShare)
{
    double const above = creatureLevel - static_cast<double>(std::max<std::uint32_t>(botLevel, 1));
    double const share = std::max(static_cast<double>(FIGHT_FLOOR_SHARE), 1.0 + above * FIGHT_PER_LEVEL);
    double const elite = 1.0 + std::clamp(eliteShare, 0.0f, 1.0f) * (FIGHT_ELITE_FACTOR - 1.0f);
    return FIGHT_SECONDS * share * elite / Planner::Goals::SECONDS_PER_MINUTE;
}

// Whether the bot refuses to fight a creature of this level range at all: too far above it, or an elite near its level
// for a bot alone
inline bool FightRefused(std::uint32_t maxLevel, float eliteShare, std::uint32_t botLevel, std::uint8_t groupSize)
{
    std::uint32_t const level = std::max<std::uint32_t>(botLevel, 1);
    if (maxLevel > level + FIGHT_LEVELS_ABOVE)
        return true;
    return eliteShare >= ELITE_SHARE_REFUSED && groupSize <= 1 && maxLevel + ELITE_LEVELS_BELOW > level;
}

// One kill of a drop row's creature: the walk to the next spawn of the kind, the fight and the loot or the skin, in
// minutes. NoSource for a creature friendly to the bot's side, TooDangerous for a refused fight; the place's risk is
// the caller's (MinuteCost). WR20b's farm rules price their stops by it
struct Kill
{
    Cause cause{Cause::None};
    double minutes{0.0};
};

inline Kill KillOf(Recipes::DropRow const& row, Bot const& bot)
{
    Kill kill;
    if (row.friendlyTo & bot.side)
    {
        kill.cause = Cause::NoSource;
        return kill;
    }
    if (FightRefused(row.maxLevel, row.eliteShare, bot.level, bot.rates.groupSize))
    {
        kill.cause = Cause::TooDangerous;
        return kill;
    }
    double const level = (row.minLevel + std::max(row.minLevel, row.maxLevel)) / 2.0;
    float const elite = row.eliteShare;
    double const walk = row.spacing / (std::max(bot.rates.runSpeed, 1.0f) * Planner::Goals::SECONDS_PER_MINUTE);
    double const handle =
        (row.kind == Recipes::DropKind::Skin ? SKIN_SECONDS : LOOT_SECONDS) / Planner::Goals::SECONDS_PER_MINUTE;
    kill.minutes = walk + FightMinutes(level, bot.level, elite) + handle;
    return kill;
}

// What one unit from a drop row costs the bot: a kill's minutes over the units one kill gives, at what a minute costs
// at the place. A skin only with the skill its creature asks (at the top of the row's levels), a creature friendly to
// the bot's side never
inline Cost DropCost(Recipes::DropRow const& row, Bot const& bot)
{
    if (!row.spawns || !(row.perKill > 0.0))
        return BlockedBy(Cause::NoSource);
    if (row.kind == Recipes::DropKind::Skin)
    {
        std::uint32_t const skill = bot.Skill(row.skill);
        if (!skill || skill < SkinRequirement(row.maxLevel))
            return BlockedBy(Cause::NoSource);
    }
    Kill const kill = KillOf(row, bot);
    if (kill.cause != Cause::None)
        return BlockedBy(kill.cause);
    double const minuteCost = MinuteCost(bot.RiskOf(row.zone), bot.rates);
    if (minuteCost < 0.0)
        return BlockedBy(Cause::TooDangerous);
    Cost cost;
    cost.kind = Kind::Dropped;
    cost.cause = Cause::None;
    cost.minutes = bot.gatherRates.Of(row.zone, GatherRate::Way::Creatures, kill.minutes).minutes / row.perKill;
    cost.value = cost.minutes * minuteCost;
    cost.via = row.zone;
    return cost;
}

// What one unit from a node row costs the bot: the walk to the next node of the kind and the gathering itself (the
// prior of the zone's observed minutes per take, WPC13b) over a node's yield, at what a minute costs at the place
inline Cost NodeCost(Recipes::NodeRow const& node, Bot const& bot)
{
    if (!node.nodes || node.perNode <= 0.0 || bot.Skill(node.skill) < node.reqSkill)
        return BlockedBy(Cause::NoSource);
    double const minuteCost = MinuteCost(bot.RiskOf(node.zone), bot.rates);
    if (minuteCost < 0.0)
        return BlockedBy(Cause::TooDangerous);
    double const walkMinutes = node.spacing / (std::max(bot.rates.runSpeed, 1.0f) * Planner::Goals::SECONDS_PER_MINUTE);
    double const prior = walkMinutes + Planner::Goals::GATHER_MINUTES;
    Cost cost;
    cost.kind = Kind::Gathered;
    cost.cause = Cause::None;
    cost.minutes = bot.gatherRates.Of(node.zone, GatherRate::WayOfSkill(node.skill), prior).minutes / node.perNode;
    cost.value = cost.minutes * minuteCost;
    cost.via = node.zone;
    return cost;
}

class Pricer
{
public:
    Pricer(Recipes::RecipeIndex const& index, Bot const& bot) : _index(index), _bot(bot) {}

    // What one unit of an item costs the bot by its cheapest source
    [[nodiscard]] Cost UnitCost(std::uint32_t item) const
    {
        Solver solver{*this};
        Cost const cost = solver.Of(item, MAX_DEPTH);
        return solver.overWork ? BlockedBy(Cause::Bound) : cost;
    }

    // The steps and quantities for a quantity of an item along its cheapest sources
    [[nodiscard]] Expansion Expand(std::uint32_t item, std::uint32_t quantity) const
    {
        Solver solver{*this};
        Expansion expansion;
        expansion.unit = solver.Of(item, MAX_DEPTH);
        if (solver.overWork)
            expansion.unit = BlockedBy(Cause::Bound);
        if (expansion.unit.Blocked())
        {
            expansion.cause = expansion.unit.cause;
            return expansion;
        }
        if (!Walk(solver, item, quantity, MAX_DEPTH, expansion))
            expansion.cause = Cause::Bound;
        return expansion;
    }

private:
    struct Solver
    {
        Pricer const& pricer;
        std::unordered_map<std::uint64_t, Cost> memo{};
        bool overWork{false};

        Cost Of(std::uint32_t item, std::uint32_t depth)
        {
            std::uint64_t const key = static_cast<std::uint64_t>(item) * (MAX_DEPTH + 1) + depth;
            if (auto const found = memo.find(key); found != memo.end())
                return found->second;
            if (memo.size() >= MAX_WORK)
            {
                overWork = true;
                return BlockedBy(Cause::Bound);
            }
            Cost const cost = pricer.Cheapest(*this, item, depth);
            memo[key] = cost;
            return cost;
        }
    };

    struct Choice
    {
        Cost best = BlockedBy(Cause::NoSource);
        bool dangerous{false};
        bool bounded{false};

        void Offer(Cost const& cost)
        {
            if (cost.Blocked())
            {
                dangerous = dangerous || cost.cause == Cause::TooDangerous;
                bounded = bounded || cost.cause == Cause::Bound;
            }
            else if (Cheaper(cost, best))
                best = cost;
        }

        [[nodiscard]] Cost Result() const
        {
            if (!best.Blocked())
                return best;
            return BlockedBy(dangerous ? Cause::TooDangerous : bounded ? Cause::Bound : Cause::NoSource);
        }
    };

    Cost Cheapest(Solver& solver, std::uint32_t item, std::uint32_t depth) const
    {
        Choice choice;
        choice.Offer(Bought(item));
        Cost const auction = Auctioned(item);
        // An item buyers ask for in vain has no auction source for a bot that makes it or can learn to (ED5e): else its
        // low price hides the recipe from the bot
        bool const inVain = !auction.Blocked() && _bot.askedInVain && _bot.askedInVain(item) && MakerInReach(item);
        if (!inVain)
            choice.Offer(auction);
        for (std::size_t const at : _index.NodesOf(item))
            if (_bot.Reaches(_index.Nodes()[at].zone))
                choice.Offer(Gathered(_index.Nodes()[at]));
        for (std::size_t const at : _index.DropsOf(item))
        {
            Recipes::DropRow const& row = _index.Drops()[at];
            if (!_bot.Reaches(row.zone))
                continue;
            choice.Offer(DropCost(row, _bot));
        }
        // WPC42: a craft with a wait makes one lot per wait, never a unit's price for any number of them
        for (std::size_t const at : _index.MadeBy(item))
            if (!Recipes::Waits(_index.Recipes()[at]))
                choice.Offer(depth ? Made(solver, _index.Recipes()[at], depth - 1) : BlockedBy(Cause::Bound));
        for (std::size_t const at : _index.YieldedBy(item))
            choice.Offer(depth ? Processed(solver, _index.Processes()[at], item, depth - 1) : BlockedBy(Cause::Bound));
        // A maker whose own materials have no source makes nothing: the auction stays, and so the want and its ask
        if (inVain && choice.best.Blocked() && !choice.bounded && !MakerInReach(item, true))
            choice.Offer(auction);
        return choice.Result();
    }

    // Only a vendor that always stocks the item counts, gold only (a limited stock is not counted on)
    [[nodiscard]] Cost Bought(std::uint32_t item) const
    {
        Recipes::VendorRow const* vendor = _index.Vendor(item);
        if (!vendor || !vendor->stocked || !vendor->buyCopper)
            return BlockedBy(Cause::NoSource);
        Cost cost;
        cost.kind = Kind::Bought;
        cost.cause = Cause::None;
        cost.copperPaid = static_cast<double>(vendor->buyCopper) / std::max<std::uint32_t>(vendor->buyCount, 1);
        cost.value = cost.copperPaid * _bot.rates.factor;
        cost.via = item;
        return cost;
    }

    // Bought at auction (WA7a, PLAN 3.7): the market's typical price, a buying cost weighed by the need factor like a
    // vendor's price; an item without a price has no auction source. Ties go to the other sources (Auction is the last
    // kind), so the auction is taken only when it is strictly cheaper
    [[nodiscard]] Cost Auctioned(std::uint32_t item) const
    {
        std::uint32_t const price = _bot.auctionCopper ? _bot.auctionCopper(item) : 0;
        if (!price)
            return BlockedBy(Cause::NoSource);
        Cost cost;
        cost.kind = Kind::Auction;
        cost.cause = Cause::None;
        cost.copperPaid = price;
        cost.value = cost.copperPaid * _bot.rates.factor;
        cost.via = item;
        return cost;
    }

    [[nodiscard]] Cost Gathered(Recipes::NodeRow const& node) const { return NodeCost(node, _bot); }

    // The bot knows a recipe without a wait for the item, or can learn one at its skill. One still to learn counts also
    // where the pricer leaves it out (step, not offered): that price must not fall back on the auction. leftOut: only
    // those
    [[nodiscard]] bool MakerInReach(std::uint32_t item, bool leftOut = false) const
    {
        std::vector<std::size_t> const& makers = _index.MadeBy(item);
        return std::any_of(makers.begin(), makers.end(),
                           [this, leftOut](std::size_t at)
                           {
                               Recipes::Recipe const& recipe = _index.Recipes()[at];
                               if (Recipes::Waits(recipe))
                                   return false;
                               if (_bot.Knows(recipe.spell))
                                   return !leftOut;
                               Teaching const teaching = TeachingOf(recipe);
                               return (teaching.offered ? !leftOut : teaching.step) &&
                                      _bot.Skill(recipe.skill) >= teaching.skill;
                           });
    }

    // How the bot comes by a recipe it does not know
    [[nodiscard]] Teaching TeachingOf(Recipes::Recipe const& recipe) const
    {
        if (_bot.knownOnly)
            return {};
        return _bot.teaches ? _bot.teaches(recipe) : Teaching{true, false, recipe.minRank};
    }

    // Its inputs plus its cast, over the items one cast makes; the walk to a station counts as zero here
    [[nodiscard]] Cost Made(Solver& solver, Recipes::Recipe const& recipe, std::uint32_t depth) const
    {
        bool learned = false;
        if (!_bot.Knows(recipe.spell))
        {
            Teaching const teaching = TeachingOf(recipe);
            if (!teaching.offered || _bot.Skill(recipe.skill) < teaching.skill)
                return BlockedBy(Cause::NoSource);
            learned = teaching.step;
        }
        Cost cost;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
        {
            Cost const input = solver.Of(reagent.item, depth);
            if (input.Blocked())
                return input;
            cost.value += input.value * reagent.count;
            cost.minutes += input.minutes * reagent.count;
            cost.copperPaid += input.copperPaid * reagent.count;
            cost.Learns(input.learns);
        }
        if (learned)
            cost.Learns({&recipe});
        double const cast = CastMinutes(static_cast<float>(recipe.castMs));
        cost.value += cast * _bot.rates.minuteValue;
        cost.minutes += cast;
        double const made =
            Recipes::UnitsPerCast(_index, recipe, [this](std::uint32_t spell) { return _bot.Knows(spell); });
        cost.value /= made;
        cost.minutes /= made;
        cost.copperPaid /= made;
        cost.kind = Kind::Made;
        cost.cause = Cause::None;
        cost.via = recipe.spell;
        return cost;
    }

    // The input of a cast over the expected yield of the item; the cast's whole cost goes to each of its yields
    [[nodiscard]] Cost Processed(Solver& solver, Recipes::Process const& process, std::uint32_t item,
                                 std::uint32_t depth) const
    {
        if (process.kind == Recipes::ProcessKind::Disenchant)
        {
            Cost const own = Disenchanted(process, item);
            Cost const bought = BoughtGreen(process, item);
            return Cheaper(bought, own) ? bought : own;
        }
        if (_bot.Skill(process.skill) < process.rank)
            return BlockedBy(Cause::NoSource);
        double expected = 0.0;
        for (Recipes::Yield const& yield : process.yields)
            if (yield.item == item)
                expected += yield.expected;
        if (expected <= 0.0)
            return BlockedBy(Cause::NoSource);
        Cost const input = solver.Of(process.source, depth);
        if (input.Blocked())
            return input;
        double const consumed = std::max<std::uint32_t>(process.consumed, 1);
        double const cast = CastMinutes(PROCESS_CAST_MS);
        Cost cost;
        cost.kind = Kind::Processed;
        cost.cause = Cause::None;
        cost.value = (input.value * consumed + cast * _bot.rates.minuteValue) / expected;
        cost.minutes = (input.minutes * consumed + cast) / expected;
        cost.copperPaid = input.copperPaid * consumed / expected;
        cost.via = process.source;
        cost.learns = input.learns;
        return cost;
    }

    // A disenchant (professions WR14d, PLAN 3.9): an enchanter breaks down its own unwanted gear of the process's
    // group, so one cast costs the sale it gives up (the group's median vendor sale, at a copper's neutral worth: the
    // item rules weigh the sale in plain copper) and its cast. All yields come from the one item, so the cost is spread
    // over every unit the cast gives, not charged to each yield whole. The gear is got anyway: no expansion below it
    [[nodiscard]] Cost Disenchanted(Recipes::Process const& process, std::uint32_t item) const
    {
        std::uint32_t const skill = _bot.Skill(process.skill);
        if (!skill || skill < process.rank || !process.saleCopper)
            return BlockedBy(Cause::NoSource);
        double expected = 0.0;
        double units = 0.0;
        for (Recipes::Yield const& yield : process.yields)
        {
            units += std::max(yield.expected, 0.0);
            if (yield.item == item)
                expected += yield.expected;
        }
        if (!(expected > 0.0))
            return BlockedBy(Cause::NoSource);
        double const cast = CastMinutes(PROCESS_CAST_MS);
        Cost cost;
        cost.kind = Kind::Processed;
        cost.cause = Cause::None;
        cost.value =
            (process.saleCopper * static_cast<double>(_bot.rates.exchange) + cast * _bot.rates.minuteValue) / units;
        cost.minutes = cast / units;
        cost.via = process.source;
        return cost;
    }

    // A green bought to disenchant (profession coverage WPC18, PLAN 3.9): the cheapest green of the process's group the
    // market lists, at its typical price weighed by the need factor like any purchase, and the cast, over the expected
    // yield of the item. The whole green goes to each of its yields, as an ore goes to each gem of a prospect: a
    // stretch that lacks one yield pays the green for it alone, and the visit's green line pays at most the worth of
    // the yields the stretch lacks (GreenBuyRules.h). A skill below the group's, no market or no green of the group: no
    // source. The green is bought, not got: no expansion below it
    [[nodiscard]] Cost BoughtGreen(Recipes::Process const& process, std::uint32_t item) const
    {
        std::uint32_t const skill = _bot.Skill(process.skill);
        if (!skill || skill < process.rank)
            return BlockedBy(Cause::NoSource);
        std::uint32_t const price = _bot.greenCopper ? _bot.greenCopper(process.source) : 0;
        double expected = 0.0;
        for (Recipes::Yield const& yield : process.yields)
            if (yield.item == item)
                expected += yield.expected;
        if (!price || !(expected > 0.0))
            return BlockedBy(Cause::NoSource);
        double const cast = CastMinutes(PROCESS_CAST_MS);
        Cost cost;
        cost.kind = Kind::Processed;
        cost.cause = Cause::None;
        cost.copperPaid = price / expected;
        cost.value = (price * static_cast<double>(_bot.rates.factor) + cast * _bot.rates.minuteValue) / expected;
        cost.minutes = cast / expected;
        cost.via = process.source;
        return cost;
    }

    // Adds the line of an item and its inputs; false when a quantity passes the bound
    bool Walk(Solver& solver, std::uint32_t item, std::uint64_t quantity, std::uint32_t depth,
              Expansion& expansion) const
    {
        if (quantity > MAX_QUANTITY)
            return false;
        Cost const cost = solver.Of(item, depth);
        auto const same = std::find_if(expansion.lines.begin(), expansion.lines.end(), [&](Line const& line)
                                       { return line.item == item && line.kind == cost.kind && line.via == cost.via; });
        if (same == expansion.lines.end())
            expansion.lines.push_back({item, cost.kind, cost.via, quantity});
        else if ((same->quantity += quantity) > MAX_QUANTITY)
            return false;

        if (cost.kind == Kind::Made)
            for (std::size_t const at : _index.MadeBy(item))
            {
                Recipes::Recipe const& recipe = _index.Recipes()[at];
                if (recipe.spell != cost.via)
                    continue;
                std::uint64_t const made = std::max<std::uint32_t>(recipe.productCount, 1);
                std::uint64_t const casts = (quantity + made - 1) / made;
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                    if (!Walk(solver, reagent.item, casts * reagent.count, depth - 1, expansion))
                        return false;
                return true;
            }
        if (cost.kind == Kind::Processed)
            for (std::size_t const at : _index.YieldedBy(item))
            {
                Recipes::Process const& process = _index.Processes()[at];
                if (process.source != cost.via || process.kind == Recipes::ProcessKind::Disenchant)
                    continue;
                double expected = 0.0;
                for (Recipes::Yield const& yield : process.yields)
                    if (yield.item == item)
                        expected += yield.expected;
                double const casts = std::ceil(static_cast<double>(quantity) / expected);
                if (casts > MAX_QUANTITY)
                    return false;
                return Walk(solver, process.source,
                            static_cast<std::uint64_t>(casts) * std::max<std::uint32_t>(process.consumed, 1), depth - 1,
                            expansion);
            }
        return true;
    }

    Recipes::RecipeIndex const& _index;
    Bot const& _bot;
};
}  // namespace Materials

#endif
