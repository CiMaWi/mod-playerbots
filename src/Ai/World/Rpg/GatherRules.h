/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GATHERRULES_H
#define _PLAYERBOT_GATHERRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "FailedAttemptRules.h"
#include "GatherMemoryState.h"
#include "GatherRateRules.h"
#include "GoalTypes.h"
#include "ItemWorthRules.h"
#include "SkillPathRules.h"

// The gather rules (professions plan WR13a, PLAN 3.9, DECISIONS WR.14, WR.15): what a node or a hide is worth to a
// bot, when a detour to a node pays, when a corpse is skinned, and the circuit a gatherer walks. One worth rule: a
// node's loot at the bot's price for it (what its skill path pays, a vendor pays or a listing at the auction is
// expected to bring: Yield::otherCopper, WA7a) weighed by its need for copper, plus the chance of a skill point at a
// minute of play, against the minutes it takes at the minute cost of its place (MaterialRules.h MinuteCost). Std only:
// include it in .cpp files and the planner, never in a central header. The circuit's order is the questing circuit's
// (QuestPlanTypes.h OrderStops, reached through MaterialRules.h and GoalModel.h).
// A stop is a node or a creature's spawn point (WR20b, DECISIONS WR.24): a kill is worth its loot, coins, hide and XP
// against the walk, the fight (Materials::FightMinutes, the drop rows' estimate) and the loot at the place's cost. A
// creature the bot may not fight (Materials::FightRefused: more than FIGHT_LEVELS_ABOVE levels above it, an elite near
// its level for a bot alone; or friendly to its side) is no stop, and creature stops join a circuit only for a bot
// that wants a material they give or is short of gold, whatever their XP.
namespace Gather
{
// Tuning values [E]
constexpr float PERCENT = 100.0f;          // a pool member's chance is in percent
constexpr float CIRCUIT_YARDS = 1200.0f;   // a circuit's spawns lie this near its anchor (most respawn in 15 min)
constexpr std::size_t CIRCUIT_STOPS = 24;  // stops of a circuit at most, nearest first
constexpr float SESSION_MINUTES = Planner::Goals::GRIND_MINUTES;  // a circuit is planned like a grind spot
constexpr float SKIN_MINUTES = Materials::SKIN_SECONDS / Planner::Goals::SECONDS_PER_MINUTE;  // one corpse's skin
constexpr float LOOT_MINUTES = Materials::LOOT_SECONDS / Planner::Goals::SECONDS_PER_MINUTE;  // one corpse's loot
constexpr float MIN_RUN_SPEED = 1.0f;  // yards per second, the floor of a bot's pace
constexpr double PER_MILLE = 1000.0;
constexpr std::uint16_t HERBALISM = 182;  // SKILL_HERBALISM
constexpr std::uint16_t MINING = 186;     // SKILL_MINING
constexpr std::uint16_t SKINNING = 393;   // SKILL_SKINNING
constexpr std::size_t NO_PICK = std::numeric_limits<std::size_t>::max();
constexpr double REFUSED = std::numeric_limits<double>::lowest();

// One level of a node's pool chain (PoolMgr): the pool's MaxLimit, the member's own explicit chance (0: equal), the
// sum of the pool's explicit chances and its count of equal-chanced members
struct PoolLevel
{
    std::uint32_t maxLimit{0};
    float chance{0.0f};
    float explicitSum{0.0f};
    std::uint32_t equalMembers{0};
};

// The share of the time a pool member stands spawned, the core's roll (PoolMgr.cpp PoolGroup::SpawnObject): an
// explicitly chanced member its chance; an equal-chanced one the rest of the roll spread as MaxLimit over the
// equal members (at most always). A MaxLimit of 0 spawns nothing. Tuning value [E]: with MaxLimit above 1 the
// explicit roll fills one slot per spawn call, which this treats like any other slot; game event pools count as on
inline float MemberShare(PoolLevel const& level)
{
    if (!level.maxLimit)
        return 0.0f;
    if (level.chance > 0.0f)
        return std::clamp(level.chance / PERCENT, 0.0f, 1.0f);
    if (!level.equalMembers)
        return 0.0f;
    float const rest = std::clamp(1.0f - level.explicitSum / PERCENT, 0.0f, 1.0f);
    return rest * std::min(1.0f, static_cast<float>(level.maxLimit) / static_cast<float>(level.equalMembers));
}

// A spawn point's share: the product over its pool and the mother pools above it; 1 outside a pool
inline float PoolShare(std::vector<PoolLevel> const& chain)
{
    float share = 1.0f;
    for (std::size_t at = 0; at < chain.size() && at < POOL_DEPTH; ++at)
        share *= MemberShare(chain[at]);
    return std::clamp(share, 0.0f, 1.0f);
}

// One item a node or a hide gives: expected units and its prices to the bot
struct Yield
{
    std::uint32_t item{0};
    double perNode{0.0};
    std::uint32_t pathCopper{0};    // what the skill path pays for it (SkillPath::Material copperEach), 0: none
    std::uint32_t vendorCopper{0};  // a vendor's price
    std::uint32_t otherCopper{0};   // a listing's expected proceeds (Market::View::ProceedsOf, WA7a), 0: none
};

// One item's yield at the bot's prices: what its skill path pays, a vendor pays and a listing is expected to bring
inline Yield PricedYield(std::uint32_t item, double perNode, std::uint32_t pathCopper, std::uint32_t vendorCopper,
                         Market::View const& market)
{
    std::uint32_t const listed =
        market.Empty() ? 0u : static_cast<std::uint32_t>(market.ProceedsOf(item, vendorCopper));
    return {item, perNode, pathCopper, vendorCopper, listed};
}

struct SkillValue
{
    std::uint16_t skill{0};
    std::uint32_t value{0};
    std::uint32_t max{0};
};

struct Gatherer
{
    std::vector<SkillValue> skills;
    Materials::Rates rates;
    Recipes::ServerRates server;               // the server's skill-gain step and colour chances (WR29); default: stock
    std::uint32_t level{0};                    // the fight estimate's and the grey level's; 0 counts as 1
    std::uint8_t side{Materials::BOTH_SIDES};  // its side's bit (Materials::SideBit); both: not known
    bool shortOfGold{false};                   // the planner's need: money below the reserve
    bool skinningLags{false};                  // skinning is behind its reference (SessionRules::Lags)
    std::uint32_t zone{0};                     // where the circuit is planned: the observed rate's zone (WPC13b)
    GatherRate::View gatherRates;              // the observed minutes per take; empty: the static rule

    [[nodiscard]] SkillValue const* Find(std::uint16_t skill) const
    {
        for (SkillValue const& value : skills)
            if (value.skill == skill && value.value > 0)
                return &value;
        return nullptr;
    }
};

// A gatherer's prices, the server's gathering rates (a point is worth the server's gain) and its run speed
// (0: the prices' own)
inline void SetRates(Gatherer& gatherer, Materials::Rates const& rates, Recipes::ServerRates const& server,
                     float runSpeed)
{
    gatherer.rates = rates;
    gatherer.server = server;
    if (runSpeed > 0.0f)
        gatherer.rates.runSpeed = runSpeed;
}

enum class StopKind : std::uint8_t
{
    Object,   // a gathering node's spawn point
    Creature  // a creature's spawn point: a kill, its loot and its hide
};

// A creature stop's kind (WR20b): the facts its kill is priced by. Its loot per kill is the stop's yields
struct Creature
{
    std::uint32_t minLevel{0};
    std::uint32_t maxLevel{0};
    float eliteShare{0.0f};      // 0 to 1
    std::uint8_t friendlyTo{0};  // a bit per side that cannot attack it (Recipes::DropRow::friendlyTo)
    float xpPerKill{0.0f};       // at the bot's level, before the grey rule
    double coinCopper{0.0};      // the coins one kill drops at the server's money rate (CoinsPerKill)
    std::vector<Yield> hide;     // a skin's units per kill; empty: not skinnable
};

struct Node
{
    std::uint32_t id{0};  // the spawn id (gameobject or creature, by kind); a stop is known by its key (Key)
    std::uint16_t skill{0};
    std::uint32_t required{0};
    Planner::QuestPlan::Point at;
    std::uint32_t respawnSecs{0};
    float share{1.0f};  // PoolShare: how often the spawn point holds a node; a creature's: 1 unless seen dead
    PoolLinks pools{};  // its pool chain, own pool first; the points of one pool are alternatives (WPC27b)
    Materials::PlaceRisk risk;
    std::vector<Yield> yields;  // a node's per gathering, a creature's loot per kill
    StopKind kind{StopKind::Object};
    Creature creature;  // a creature stop's kind
};

inline std::uint32_t Key(Node const& node) { return StopKey(node.kind == StopKind::Creature, node.id); }

// A lap's room (economy EC56, DECISIONS EC.11): with a free general slot every stop stays. Without one, only the
// nodes whose main yield (the most units) is in `partStacks`, the items a held stack takes another of; a creature
// stop's loot is many items, so none stays. A lap with no stop left is refused for its bags
inline void KeepRoomy(std::vector<Node>& nodes, std::uint32_t freeSlots, std::vector<std::uint32_t> const& partStacks)
{
    if (freeSlots)
        return;
    auto const refused = [&partStacks](Node const& node)
    {
        auto const main = std::max_element(node.yields.begin(), node.yields.end(),
                                           [](Yield const& a, Yield const& b) { return a.perNode < b.perNode; });
        return node.kind != StopKind::Object || main == node.yields.end() ||
               std::find(partStacks.begin(), partStacks.end(), main->item) == partStacks.end();
    };
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), refused), nodes.end());
}

// A node in sight and the yards its detour adds to the bot's way
struct Seen
{
    Node node;
    float detourYards{0.0f};
};

// A skinnable corpse: the creature's level and the hide's yields
struct Hide
{
    std::uint32_t creatureLevel{0};
    std::vector<Yield> yields;
    Materials::PlaceRisk risk;
};

struct Circuit
{
    std::vector<std::uint32_t> stops;  // spawn ids in walk order, from and back to the anchor
    std::vector<float> takes;          // per stop: the take a visit expects (its share of its pool's live nodes)
    float lapYards{0.0f};
    float lapMinutes{0.0f};
    std::uint32_t longestRespawnSecs{0};
    std::uint32_t laps{0};  // in a session; 1 when walked once
    bool once{true};        // the lap is shorter than its longest respawn: walked once and left
    double worthPerLap{0.0};
    // The observed rate (WPC13b): the expected takes per lap by way, the lap's factor over the static rule and
    // whether every way's estimate was observed
    std::array<double, GatherRate::WAYS> wayTakes{};
    std::array<std::uint32_t, GatherRate::WAYS> wayStops{};
    float rateFactor{1.0f};
    bool observed{false};
};

// A test's nofight bot kills nothing, and a bot with no weapon in its main hand is planned no creature stop
// (professions WPC10, DECISIONS WPC.15). Returns how many stops the missing weapon refused.
inline std::uint32_t DropCreatureStops(std::vector<Node>& stops, bool fightsHeld, bool unarmed)
{
    if (!fightsHeld && !unarmed)
        return 0;
    auto const dropped = std::erase_if(stops, [](Node const& node) { return node.kind == StopKind::Creature; });
    return unarmed ? static_cast<std::uint32_t>(dropped) : 0;
}

// A creature the bot may fight (WR20b): not friendly to its side and not refused by the fight estimate (its top level
// more than Materials::FIGHT_LEVELS_ABOVE above the bot, or an elite near its level for a bot alone)
inline bool MayFight(Node const& node, Gatherer const& bot)
{
    Creature const& creature = node.creature;
    return node.kind == StopKind::Creature && !(creature.friendlyTo & bot.side) &&
           !Materials::FightRefused(std::max(creature.minLevel, creature.maxLevel), creature.eliteShare, bot.level,
                                    bot.rates.groupSize);
}

// A node at the bot's skill, a creature it may fight
inline bool Usable(Node const& node, Gatherer const& bot)
{
    if (node.kind == StopKind::Creature)
        return MayFight(node, bot);
    SkillValue const* skill = bot.Find(node.skill);
    return skill && skill->value >= node.required;
}

// The yields' worth in value units: each unit at the best of the bot's prices for it; a unit the skill path pays most
// for by the bot's exchange (the path's price is what getting it otherwise costs, in neutral copper: the planner's
// item worth), one it sells by its need for copper (WR20b, PLAN 3.9; CircuitOption splits the same way)
// One unit of a yield at the bot's best outlet: the vendor-only choice (the path's price by the exchange when the path
// pays more than a vendor, else the vendor's by the need), or a listing's proceeds by the need when that is worth more
// (auction house WA7a, PLAN 3.7). Comparing weighed values keeps the worth from falling as a market price rises: a
// flush bot's own use (exchange) can outweigh a dearer sale (its need factor is below its exchange). Without a market
// price (otherCopper 0) it is the vendor-only choice
struct UnitWorth
{
    std::uint32_t each{0};  // the outlet's copper
    bool used{false};       // the path's price: an item worth (by the exchange), not copper (by the need)
};

inline UnitWorth UnitOf(Yield const& yield, Materials::Rates const& rates)
{
    bool const used = yield.pathCopper > yield.vendorCopper;
    std::uint32_t const each = used ? yield.pathCopper : yield.vendorCopper;
    double const kept = static_cast<double>(each) * std::max(used ? rates.exchange : rates.factor, 0.0f);
    if (static_cast<double>(yield.otherCopper) * std::max(rates.factor, 0.0f) > kept)
        return {yield.otherCopper, false};
    return {each, used};
}

inline double YieldsWorth(std::vector<Yield> const& yields, Materials::Rates const& rates)
{
    double worth = 0.0;
    for (Yield const& yield : yields)
    {
        UnitWorth const unit = UnitOf(yield, rates);
        worth += std::max(yield.perNode, 0.0) * unit.each * std::max(unit.used ? rates.exchange : rates.factor, 0.0f);
    }
    return worth;
}

// The same yields in copper: what full bags weigh a take by, since they compare copper with copper (TakeRoom)
inline double YieldsCopper(std::vector<Yield> const& yields, Materials::Rates const& rates)
{
    double copper = 0.0;
    for (Yield const& yield : yields)
        copper += std::max(yield.perNode, 0.0) * UnitOf(yield, rates).each;
    return copper;
}

// The skill points one take is expected to give: the chance of a skill-up (the engine's colours at the server's
// chances, SkillPath::GatherChancePerMille) times the server's gathering step, at most to the cap (WR29)
inline double ExpectedPoints(SkillValue const& skill, std::uint32_t required, Recipes::ServerRates const& server)
{
    if (skill.value >= skill.max)
        return 0.0;
    std::uint32_t const points = std::min(server.Step(false), skill.max - skill.value);
    return SkillPath::GatherChancePerMille(skill.value, required, skill.skill, server) / PER_MILLE * points;
}

// A take's skill points at a minute of play each
inline double SkillPointWorth(SkillValue const& skill, std::uint32_t required, Gatherer const& bot)
{
    return ExpectedPoints(skill, required, bot.server) * bot.rates.minuteValue * Planner::Goals::SKILLUP_MINUTES;
}

// The same in copper by the bot's exchange; none at an exchange of 0
inline double SkillPointCopper(SkillValue const& skill, std::uint32_t required, Gatherer const& bot)
{
    return bot.rates.exchange > 0.0f ? SkillPointWorth(skill, required, bot) / bot.rates.exchange : 0.0;
}

// A kill's coins (WR29): the mean of the creature's gold range times the server's money rate, as Loot::
// generateMoneyLoot rolls it (a range of one value or an inverted one gives its top)
inline double CoinsPerKill(std::uint32_t minGold, std::uint32_t maxGold, float moneyRate)
{
    if (!maxGold)
        return 0.0;
    double const mean = maxGold <= minGold ? maxGold : (static_cast<double>(minGold) + maxGold) / 2.0;
    return mean * std::max(moneyRate, 0.0f);
}

// What full bags may push out for a take (economy EC5, DECISIONS EC.11): the loot's own make-room rule (LootAction
// DestroyForLoot: the lowest-worth unprotected item, WorldTravel::ShouldDestroyFor) without its destroy
struct PushOut
{
    bool may{false};  // the bot destroys for space, holds an item it may give up, and no vendor trip is worth more
    bool inInstance{false};  // no outlet: the take need only beat the item
    std::uint32_t victimWorth{0};
    std::uint32_t marginPercent{0};  // in the world the take beats the item by this much
};

// The bags for a single take (EC5): the free general slots; with none, whether the take's yield stores anyway (onto a
// held stack, or into a bag of its own kind); with neither, what may be pushed out
struct Room
{
    std::uint32_t freeSlots{0};
    bool stacks{false};
    PushOut pushOut;
};

enum class RoomFor : std::uint8_t
{
    None,  // nothing could be pushed out: the tally's no_room
    Stack,
    Slot,
    PushOut
};

// Room for a single take worth so much copper (its material and the skill point it can give, EC.11): its yield stacks,
// a slot is free, or full bags push out an item it beats by the margin. No bag fill limit holds a take or a lap.
// Copper, not the planner's value units: the loot step compares the same units with the same item in copper
inline RoomFor TakeRoom(Room const& room, double copper)
{
    if (room.stacks)
        return RoomFor::Stack;
    if (room.freeSlots)
        return RoomFor::Slot;
    if (!room.pushOut.may || !(copper > 0.0))
        return RoomFor::None;
    WorldTravel::DestroyForSpaceInput in;
    in.InInstance = room.pushOut.inInstance;
    in.LootWorth = static_cast<std::uint32_t>(std::min(copper, static_cast<double>(WorldTravel::WORTH_PRICELESS - 1)));
    in.VictimWorth = room.pushOut.victimWorth;
    in.MarginPercent = room.pushOut.marginPercent;
    return WorldTravel::ShouldDestroyFor(in) ? RoomFor::PushOut : RoomFor::None;
}

// A hide's worth to the bot: its sale or the path's price and, at the skill, the skill point it can give
inline double HideWorth(Hide const& hide, Gatherer const& bot)
{
    SkillValue const* skill = bot.Find(SKINNING);
    std::uint32_t const required = SkillPath::SkinRequirement(hide.creatureLevel);
    double const points = skill && skill->value >= required ? SkillPointWorth(*skill, required, bot) : 0.0;
    return YieldsWorth(hide.yields, bot.rates) + points;
}

// The same in copper, for TakeRoom
inline double HideCopper(Hide const& hide, Gatherer const& bot)
{
    SkillValue const* skill = bot.Find(SKINNING);
    std::uint32_t const required = SkillPath::SkinRequirement(hide.creatureLevel);
    double const points = skill && skill->value >= required ? SkillPointCopper(*skill, required, bot) : 0.0;
    return YieldsCopper(hide.yields, bot.rates) + points;
}

// A corpse is skinned (WR.14) after the fight, at the skill, with room for its take (TakeRoom), when the hide (its sale
// or the path's price, a skill point) is worth more than the skinning's minutes at the place
inline bool SkinPays(Hide const& hide, Gatherer const& bot, bool inCombat, Room const& room)
{
    if (inCombat)
        return false;
    SkillValue const* skill = bot.Find(SKINNING);
    std::uint32_t const required = SkillPath::SkinRequirement(hide.creatureLevel);
    double const minuteCost = Materials::MinuteCost(hide.risk, bot.rates);
    if (!skill || skill->value < required || minuteCost < 0.0)
        return false;
    return TakeRoom(room, HideCopper(hide, bot)) != RoomFor::None && HideWorth(hide, bot) > SKIN_MINUTES * minuteCost;
}

// A creature stop's hide, at the top of its levels (the skill it asks, as Materials::DropCost)
inline Hide HideOf(Node const& node)
{
    return {std::max(node.creature.minLevel, node.creature.maxLevel), node.creature.hide, node.risk};
}

// A creature stop's corpse is skinned on the circuit when its hide pays (SkinPays, room assumed): never without the
// skill its level asks
inline bool Skins(Node const& node, Gatherer const& bot)
{
    return node.kind == StopKind::Creature && !node.creature.hide.empty() &&
           SkinPays(HideOf(node), bot, false, Room{.freeSlots = 1, .stacks = false, .pushOut = {}});
}

// A skinning line's trip stops (economy EC6b): only the kinds the bot can skin at its skill now. A kind without a hide
// (a bot short of gold also takes corpse loot) or whose top level asks more is no stop of the line's catch-up; the next
// plan builds the circuit at the raised skill
inline void KeepSkinnableAtSkill(std::vector<Node>& stops, Gatherer const& bot)
{
    SkillValue const* skill = bot.Find(SKINNING);
    std::erase_if(stops,
                  [skill](Node const& node)
                  {
                      return node.kind != StopKind::Creature || node.creature.hide.empty() || !skill ||
                             skill->value < SkillPath::SkinRequirement(HideOf(node).creatureLevel);
                  });
}

// A kill's XP in value units (the planner's value is XP): none at or below the bot's grey level
inline double KillXp(Node const& node, Gatherer const& bot)
{
    std::uint32_t const top = std::max(node.creature.minLevel, node.creature.maxLevel);
    return top > Planner::Goals::GreyLevel(std::max<std::uint32_t>(bot.level, 1))
               ? static_cast<double>(std::max(node.creature.xpPerKill, 0.0f))
               : 0.0;
}

// What one kill gives the bot, in value units: its loot at the bot's price for each unit (the path's for a wanted
// material, else a vendor's) and its coins, both by the need for copper; the hide and its skill point when skinned;
// the XP
struct KillWorth
{
    double loot{0.0};
    double hide{0.0};
    double xp{0.0};

    [[nodiscard]] double Total() const { return loot + hide + xp; }
};

inline KillWorth WorthOfKill(Node const& node, Gatherer const& bot)
{
    KillWorth worth;
    if (!MayFight(node, bot))
        return worth;
    worth.loot = YieldsWorth(node.yields, bot.rates) +
                 std::max(node.creature.coinCopper, 0.0) * std::max(bot.rates.factor, 0.0f);
    if (Skins(node, bot))
    {
        Hide const hide = HideOf(node);
        worth.hide = YieldsWorth(hide.yields, bot.rates) +
                     SkillPointWorth(*bot.Find(SKINNING), SkillPath::SkinRequirement(hide.creatureLevel), bot);
    }
    worth.xp = KillXp(node, bot);
    return worth;
}

// A kill's fight minutes: the estimate at the middle of the creature's levels (PLAN 3.18)
inline double FightMinutesOf(Node const& node, Gatherer const& bot)
{
    Creature const& creature = node.creature;
    double const level = (creature.minLevel + std::max(creature.minLevel, creature.maxLevel)) / 2.0;
    return Materials::FightMinutes(level, bot.level, creature.eliteShare);
}

// A kill's minutes once at the spawn: the fight estimate, the loot, the skin when taken
inline double KillMinutes(Node const& node, Gatherer const& bot, bool skin)
{
    return FightMinutesOf(node, bot) + LOOT_MINUTES + (skin ? SKIN_MINUTES : 0.0f);
}

// The minutes a stop takes once reached: a node's gathering, a creature's kill
inline double StopMinutes(Node const& node, Gatherer const& bot)
{
    if (node.kind != StopKind::Creature)
        return Planner::Goals::GATHER_MINUTES;
    return KillMinutes(node, bot, Skins(node, bot));
}

// A creature stop gives a material the bot wants (WR.24): a unit its skill path pays for, in the loot or in a hide it
// skins
inline bool GivesWanted(Node const& node, Gatherer const& bot)
{
    auto const wanted = [](std::vector<Yield> const& yields)
    {
        return std::any_of(yields.begin(), yields.end(),
                           [](Yield const& yield) { return yield.perNode > 0.0 && yield.pathCopper > 0; });
    };
    return MayFight(node, bot) && (wanted(node.yields) || (Skins(node, bot) && wanted(node.creature.hide)));
}

// One gathering of the node while it stands there, or one kill of the creature; nothing above the bot's skill or
// from a creature it may not fight
inline double NodeWorth(Node const& node, Gatherer const& bot)
{
    if (!Usable(node, bot))
        return 0.0;
    if (node.kind == StopKind::Creature)
        return WorthOfKill(node, bot).Total();
    return YieldsWorth(node.yields, bot.rates) + SkillPointWorth(*bot.Find(node.skill), node.required, bot);
}

// One gathering of a herb or an ore in copper, for TakeRoom
inline double NodeCopper(Node const& node, Gatherer const& bot)
{
    if (node.kind == StopKind::Creature || !Usable(node, bot))
        return 0.0;
    return YieldsCopper(node.yields, bot.rates) + SkillPointCopper(*bot.Find(node.skill), node.required, bot);
}

inline double WalkMinutes(float yards, Materials::Rates const& rates)
{
    return std::max(yards, 0.0f) /
           (std::max(rates.runSpeed, MIN_RUN_SPEED) * static_cast<double>(Planner::Goals::SECONDS_PER_MINUTE));
}

// A node in sight: its worth less its detour and gathering at its place's minute cost; REFUSED above the skill or at
// a refused place
inline double Net(Seen const& seen, Gatherer const& bot)
{
    double const minuteCost = Materials::MinuteCost(seen.node.risk, bot.rates);
    if (!Usable(seen.node, bot) || minuteCost < 0.0)
        return REFUSED;
    return NodeWorth(seen.node, bot) -
           (WalkMinutes(seen.detourYards, bot.rates) + StopMinutes(seen.node, bot)) * minuteCost;
}

// The node worth its detour (WR.14): the best net above 0; ties to the shorter detour, the safer place, the lower id.
// NO_PICK when none pays
inline std::size_t PassBy(std::vector<Seen> const& seen, Gatherer const& bot)
{
    std::size_t best = NO_PICK;
    double bestNet = 0.0;
    double bestCost = 0.0;
    for (std::size_t at = 0; at < seen.size(); ++at)
    {
        double const net = Net(seen[at], bot);
        if (!(net > 0.0))
            continue;
        double const cost = Materials::MinuteCost(seen[at].node.risk, bot.rates);
        bool better = best == NO_PICK || net > bestNet;
        if (!better && net == bestNet)
        {
            Seen const& other = seen[best];
            better = seen[at].detourYards != other.detourYards ? seen[at].detourYards < other.detourYards
                     : cost != bestCost                        ? cost < bestCost
                                                               : seen[at].node.id < other.node.id;
        }
        if (better)
        {
            best = at;
            bestNet = net;
            bestCost = cost;
        }
    }
    return best;
}

// Why a target in sight is passed (WR13c) or not taken (WPC29d, WPC.26's counts); counted by cause once per status
enum class PassCause : std::uint8_t
{
    None,  // let through (taken or not), or not the bot's: it lacks the skill
    NotWorthIt,
    DetourTooLong,
    TooDangerous,
    // not the bot's to take now, no pass by the rule (WPC29d)
    Fight,
    NoRoom,
    AboveSkill,
    // let through, and it went before the bot came: another took it, or the node is gone (economy EC57)
    Gone,
    Count
};
constexpr std::size_t PASS_CAUSES = static_cast<std::size_t>(PassCause::Count);

// A pass by the rule (WR.14): the causes the status's skip row counts
constexpr bool PassedByRule(PassCause cause)
{
    return cause == PassCause::NotWorthIt || cause == PassCause::DetourTooLong || cause == PassCause::TooDangerous;
}
constexpr std::size_t PASS_RING = 16;  // the targets a bot keeps judged in a status
// PY21b: a node's detour is measured on foot
constexpr float WAY_ASK_YARDS = 30.0f;  // the way is asked again once the bot is this far from where it asked
constexpr float NO_WAY_YARDS = 1.0e6f;  // no way: too long for any worth (finite, so a minute cost of 0 stays a number)

struct Verdict
{
    bool take{false};
    PassCause cause{PassCause::None};
    double net{0.0};  // its worth less its minutes; REFUSED at a refused place
};

// A target too far above or below to reach (planner-4 PW17): the game's reach is three-dimensional, so height refuses a
// target only where the bot stands within reach of it on the ground (flatYards) and it is still beyond that reach above
// or below (another floor). A far target is judged like any other: the bot walks up to it and looks again there. A
// chest the chest rule took is never refused for height (its walk and its open decide), nor is, by the callers, a
// target under water, which a bot swims to
constexpr bool HeightRefuses(float flatYards, float dz, float reachYards, bool chest)
{
    return !chest && flatYards <= reachYards && (dz > reachYards || dz < -reachYards);
}

// A node in sight (WR.14): taken when its net pays (Net); else passed as too dangerous (a refused place), not worth it
// (it does not pay even at the bot's feet) or a detour too long; a node the bot cannot gather is no pass: above its
// skill, or none when it lacks the skill
inline Verdict JudgeNode(Seen const& seen, Gatherer const& bot)
{
    if (!Usable(seen.node, bot))
    {
        SkillValue const* held = seen.node.kind != StopKind::Creature ? bot.Find(seen.node.skill) : nullptr;
        return {false, held && held->value ? PassCause::AboveSkill : PassCause::None, 0.0};
    }
    double const minuteCost = Materials::MinuteCost(seen.node.risk, bot.rates);
    if (minuteCost < 0.0)
        return {false, PassCause::TooDangerous, REFUSED};
    double const net = Net(seen, bot);
    if (net > 0.0)
        return {true, PassCause::None, net};
    bool const atFeet = NodeWorth(seen.node, bot) - StopMinutes(seen.node, bot) * minuteCost > 0.0;
    return {false, atFeet ? PassCause::DetourTooLong : PassCause::NotWorthIt, net};
}

// A skinnable corpse (WR.14): skinned when the hide pays (SkinPays); in a fight, above the skill or without room for
// its take (TakeRoom: nothing could be pushed out, economy EC5) it is no pass (judged again after the fight; its cause
// says which); at a refused place it is too dangerous, else the hide is not worth it. A bot without skinning has no
// cause
inline Verdict JudgeHide(Hide const& hide, Gatherer const& bot, bool inCombat, Room const& room)
{
    SkillValue const* skill = bot.Find(SKINNING);
    std::uint32_t const required = SkillPath::SkinRequirement(hide.creatureLevel);
    if (!skill || !skill->value)
        return {};
    if (inCombat || skill->value < required)
        return {false, inCombat ? PassCause::Fight : PassCause::AboveSkill, 0.0};
    if (TakeRoom(room, HideCopper(hide, bot)) == RoomFor::None)
        return {false, PassCause::NoRoom, 0.0};
    double const minuteCost = Materials::MinuteCost(hide.risk, bot.rates);
    if (minuteCost < 0.0)
        return {false, PassCause::TooDangerous, REFUSED};
    double const net = HideWorth(hide, bot) - SKIN_MINUTES * minuteCost;
    bool const take = SkinPays(hide, bot, inCombat, room);
    return {take, take ? PassCause::None : PassCause::NotWorthIt, net};
}

// Kills on the way (economy EC9a, questing WQ.45 point 4, DECISIONS EC.18): a skinner or a tailor takes a living
// creature it passes when the kill gives a material its skill path's next stretch lacks (a unit the path pays for:
// Yield::pathCopper, in the corpse's loot or in a hide at the bot's skinning skill), the bot's own fight judgement
// takes the fight (MayFight, a place MinuteCost does not refuse) and that material alone pays for the way off the
// route, the fight, the loot and the skin at the place's minute cost. The kill's XP, coins and other loot are not
// counted: they start no fight outside a chosen grind (WQ39). A lacking unit is one the caller prices: it sets
// pathCopper only for a SkillPath::Material whose `wanted` is above 0 (the pass-by's YieldsOf prices every path
// material, held or not). The rule only offers; EC9b wires it
struct WayCreature
{
    Seen seen;                // the creature's kind (a creature stop's facts: loot per kill, hide, levels, risk)
    bool alive{true};         // a corpse is the corpse judgement's (JudgeHide)
    bool othersFight{false};  // in a fight with, or tapped by, someone else: never the bot's
};

// The bot's own state for a kill on the way
struct KillGate
{
    bool sick{false};        // resurrection sickness: no fight is started (economy EC11)
    bool fightsHeld{false};  // a test's nofight constraint
    bool inCombat{false};    // already fighting: judged again after the fight
    Room room;               // the bags for the material (TakeRoom)
};

enum class WayKillCause : std::uint8_t
{
    Offered,
    Sick,
    FightsHeld,
    InCombat,
    NotAlive,
    OthersFight,
    LacksNothing,  // no unit of the kill is one the path lacks (or its hide is above the bot's skinning)
    FightRefused,  // friendly to the bot's side, too far above it, an elite near its level for a bot alone
    TooDangerous,  // a place MinuteCost refuses
    NoRoom,
    NotWorthIt  // the material does not pay for the detour and the kill
};

struct WayKill
{
    bool offer{false};
    WayKillCause cause{WayKillCause::LacksNothing};
    double net{0.0};  // the material's worth less the detour's and the kill's minutes; REFUSED at a refused place
};

// The units of `yields` the bot's skill path lacks (a positive path price)
inline std::vector<Yield> WantedOf(std::vector<Yield> const& yields)
{
    std::vector<Yield> wanted;
    std::copy_if(yields.begin(), yields.end(), std::back_inserter(wanted),
                 [](Yield const& yield) { return yield.perNode > 0.0 && yield.pathCopper > 0; });
    return wanted;
}

// Their worth at the bot's rates
inline double WantedWorth(std::vector<Yield> const& yields, Materials::Rates const& rates)
{
    return YieldsWorth(WantedOf(yields), rates);
}

// A creature's hide is the bot's to skin: it holds skinning at the skill the creature's top level asks
inline bool SkinsAtSkill(Node const& node, Gatherer const& bot)
{
    SkillValue const* skill = bot.Find(SKINNING);
    return !node.creature.hide.empty() && skill &&
           skill->value >= SkillPath::SkinRequirement(std::max(node.creature.minLevel, node.creature.maxLevel));
}

// A skinner behind its level: a hide it can skin now and that can give a point is reason enough for its stop (EC.11)
inline bool GivesLagPoint(Node const& node, Gatherer const& bot)
{
    if (!bot.skinningLags || !MayFight(node, bot) || !SkinsAtSkill(node, bot))
        return false;
    std::uint32_t const required = SkillPath::SkinRequirement(HideOf(node).creatureLevel);
    return ExpectedPoints(*bot.Find(SKINNING), required, bot.server) > 0.0;
}

// What one kill gives of the materials the path lacks: the corpse's loot and, at the skill, the hide
inline double WayKillWorth(Node const& node, Gatherer const& bot)
{
    return WantedWorth(node.yields, bot.rates) +
           (SkinsAtSkill(node, bot) ? WantedWorth(node.creature.hide, bot.rates) : 0.0);
}

// The same in copper, for TakeRoom
inline double WayKillCopper(Node const& node, Gatherer const& bot)
{
    return YieldsCopper(WantedOf(node.yields), bot.rates) +
           (SkinsAtSkill(node, bot) ? YieldsCopper(WantedOf(node.creature.hide), bot.rates) : 0.0);
}

// The minutes a kill on the way adds: the detour (there and back, the caller's yards), the fight, the loot and the
// skin when its hide holds a lacking unit
inline double WayKillMinutes(Seen const& seen, Gatherer const& bot)
{
    bool const skin = SkinsAtSkill(seen.node, bot) && WantedWorth(seen.node.creature.hide, bot.rates) > 0.0;
    return WalkMinutes(seen.detourYards, bot.rates) + KillMinutes(seen.node, bot, skin);
}

inline WayKill JudgeWayKill(WayCreature const& way, KillGate const& gate, Gatherer const& bot)
{
    Node const& node = way.seen.node;
    if (gate.sick || gate.fightsHeld || gate.inCombat)
        return {false,
                gate.sick         ? WayKillCause::Sick
                : gate.fightsHeld ? WayKillCause::FightsHeld
                                  : WayKillCause::InCombat,
                0.0};
    if (node.kind != StopKind::Creature || !way.alive)
        return {false, WayKillCause::NotAlive, 0.0};
    if (way.othersFight)
        return {false, WayKillCause::OthersFight, 0.0};
    double const worth = WayKillWorth(node, bot);
    if (!(worth > 0.0))
        return {false, WayKillCause::LacksNothing, 0.0};
    if (!MayFight(node, bot))
        return {false, WayKillCause::FightRefused, 0.0};
    double const minuteCost = Materials::MinuteCost(node.risk, bot.rates);
    if (minuteCost < 0.0)
        return {false, WayKillCause::TooDangerous, REFUSED};
    if (TakeRoom(gate.room, WayKillCopper(node, bot)) == RoomFor::None)
        return {false, WayKillCause::NoRoom, 0.0};
    double const net = worth - WayKillMinutes(way.seen, bot) * minuteCost;
    return {net > 0.0, net > 0.0 ? WayKillCause::Offered : WayKillCause::NotWorthIt, net};
}

// The creature to take on the way: the best net an offer has; ties to the shorter detour, the safer place, the lower
// spawn id. NO_PICK when none is offered
inline std::size_t KillOnTheWay(std::vector<WayCreature> const& seen, KillGate const& gate, Gatherer const& bot)
{
    std::size_t best = NO_PICK;
    double bestNet = 0.0;
    double bestCost = 0.0;
    for (std::size_t at = 0; at < seen.size(); ++at)
    {
        WayKill const kill = JudgeWayKill(seen[at], gate, bot);
        if (!kill.offer)
            continue;
        Seen const& candidate = seen[at].seen;
        double const cost = Materials::MinuteCost(candidate.node.risk, bot.rates);
        bool better = best == NO_PICK || kill.net > bestNet;
        if (!better && kill.net == bestNet)
        {
            Seen const& other = seen[best].seen;
            better = candidate.detourYards != other.detourYards ? candidate.detourYards < other.detourYards
                     : cost != bestCost                         ? cost < bestCost
                                                                : candidate.node.id < other.node.id;
        }
        if (better)
        {
            best = at;
            bestNet = kill.net;
            bestCost = cost;
        }
    }
    return best;
}

// A gather status's stop is taken (professions WPC13b) when the bot's own gather cast went at its spawn within the
// spawn's respawn and since the status began, whether before the status targeted the stop (the loot pipeline harvests
// a node in reach before the status's first tick, or one further on the way) or after. Ages in ms, from now; a cast
// older than the status is an earlier take (DOWN_OWN_TAKE), one older than the respawn an earlier lap's
inline bool OwnTakeInStatus(std::uint32_t castAgeMs, std::uint32_t statusAgeMs, std::uint32_t respawnMs)
{
    return castAgeMs < respawnMs && castAgeMs <= statusAgeMs;
}

// Why a circuit stop found no live node at its spawn point (WR13d, the diagnosis): the facts the bot could read at
// that moment
struct DownFacts
{
    bool ownTake{false};    // the bot's own gather cast went at the spawn within the spawn's respawn, before the status
    bool otherTake{false};  // another bot's did
    bool pooled{false};     // the spawn is a pool member
    bool held{false};       // in a pool: the pool holds its node at this point; outside one: an object of the spawn
    bool poolUp{false};     // another point of the pool (or of its mother pool) holds a node
    bool notReady{false};   // an object of the spawn is spawned but not ready to gather
};
constexpr std::string_view DOWN_OWN_TAKE = "down_own_take";
constexpr std::string_view DOWN_TAKEN_OTHER = "down_taken_other";
constexpr std::string_view DOWN_POOL_OTHER = "down_pool_other";
constexpr std::string_view DOWN_NO_NODE = "down_no_node";
constexpr std::string_view DOWN_NOT_READY = "down_not_ready";
constexpr std::string_view DOWN_UNKNOWN = "down_unknown";

// The stop row's cause word, the most specific first: the bot's own take, another bot's, the pool's node at another
// of its points, no node (no point of the pool up; outside a pool no object of the spawn), the node held here but not
// ready; else none of these (the node is held here and respawning, its take unseen: a player's, or one not recorded)
inline std::string_view DownCause(DownFacts const& facts)
{
    if (facts.ownTake)
        return DOWN_OWN_TAKE;
    if (facts.otherTake)
        return DOWN_TAKEN_OTHER;
    if (!facts.held)
        return facts.pooled && facts.poolUp ? DOWN_POOL_OTHER : DOWN_NO_NODE;
    return facts.notReady ? DOWN_NOT_READY : DOWN_UNKNOWN;
}

// What the bot knows of the spawn points when it plans (WR13d, PLAN 3.9: a spawn point seen empty is skipped, the
// yield counts what is left): one it sees holding a node is up (share 1); one it sees empty, or took or found empty
// within its respawn, holds none (share 0: no circuit takes it, BuildCircuit); the others keep their pool share. up
// and down are sorted stop keys (Key); a point in both is up (what the bot sees now)
inline void ApplySight(std::vector<Node>& nodes, std::vector<std::uint32_t> const& up,
                       std::vector<std::uint32_t> const& down)
{
    for (Node& node : nodes)
        if (std::binary_search(up.begin(), up.end(), Key(node)))
            node.share = 1.0f;
        else if (std::binary_search(down.begin(), down.end(), Key(node)))
            node.share = 0.0f;
}

// No general slot is free: the "bag space" value (BagUsedPercent, truncated) reads 100 only then. A running gather
// status ends and an earning waits here (EC5); a single take may still stack or push out (TakeRoom)
constexpr bool NoSlotFree(std::uint32_t usedPercent) { return usedPercent >= 100; }

// How long a bot's read of what its full bags may push out stands (EC5): the read walks the bags, the pass-by asks at
// every look
constexpr std::uint32_t PUSH_OUT_MEMO_MS = 5000;

struct PushOutMemo
{
    PushOut value;
    std::uint32_t atMs{0};
    bool known{false};
};

// The used share of the general slots, truncated as the "bag space" value gives it; 0 without slots
inline std::uint32_t BagUsedPercent(std::uint32_t slots, std::uint32_t free)
{
    if (!slots)
        return 0;
    return static_cast<std::uint32_t>(static_cast<float>(slots - std::min(free, slots)) / slots * 100);
}

// The places of the record's live place entries: a plain copy for the planner's snapshot (professions WPC9)
inline std::vector<WorldTravel::SightPoint> RefusedPlaces(FailedAttempts::Record const& record, std::uint32_t nowMs)
{
    std::vector<WorldTravel::SightPoint> places;
    for (FailedAttempts::Entry const& entry : FailedAttempts::LiveEntries(record, nowMs))
        if (entry.key.kind == FailedAttempts::Kind::Place)
            places.push_back(entry.key.from);
    return places;
}

// No stop within PLACE_YARDS of a refused place on this map is planned, whatever refused it (a walk's own no_walk
// entry there keeps its cause when gather_no_walk follows); what the bot sees there does not bring it back
inline void DropRefused(std::vector<Node>& nodes, std::uint32_t map,
                        std::vector<WorldTravel::SightPoint> const& refused)
{
    std::erase_if(nodes,
                  [map, &refused](Node const& node)
                  {
                      WorldTravel::SightPoint const at{map, node.at.x, node.at.y, node.at.z};
                      return std::any_of(refused.begin(), refused.end(), [&at](WorldTravel::SightPoint const& place)
                                         { return FailedAttempts::Rules::Near(place, at); });
                  });
}

// Nor one within the ground the bot gave up because of a player (world PvP WP68)
inline void DropLeft(std::vector<Node>& nodes, std::uint32_t map, std::vector<WorldTravel::SightPoint> const& areas)
{
    if (areas.empty())
        return;
    std::erase_if(nodes,
                  [map, &areas](Node const& node)
                  {
                      WorldTravel::SightPoint const at{map, node.at.x, node.at.y, node.at.z};
                      return FailedAttempts::InAnyArea(areas, at);
                  });
}

// The gathering lines a status's targets are counted by (economy EC2b): a node's herbalism or mining, a hide's
// skinning; PASS_LINES for a target of no line (not counted by line, only in the totals)
constexpr std::size_t PASS_LINES = 3;
constexpr std::array<std::uint16_t, PASS_LINES> PASS_LINE_SKILLS{HERBALISM, MINING, SKINNING};

constexpr std::size_t PassLine(std::uint16_t skill)
{
    for (std::size_t line = 0; line < PASS_LINES; ++line)
        if (PASS_LINE_SKILLS[line] == skill)
            return line;
    return PASS_LINES;
}

// What the bot did about a target as it looked at it (economy EC57)
enum class PassStep : std::uint8_t
{
    New,      // not on the loot stack yet: its first look
    Queued,   // on the stack, not the loot target
    Fetched,  // the loot target: the bot walks to it, unless its status's own moves win
    GivenUp,  // on the stack, put off after a failed walk or open
    Fight     // the bot in combat
};

// One look at a target (EC57): when (ms, 0: not told), how far, what the bot did about it and its spawn (0: none)
struct PassLook
{
    std::uint32_t ms{0};
    float yards{0.0f};
    PassStep step{PassStep::New};
    std::uint32_t spawnId{0};
};

// What became of a target let through and not taken, read as it is counted (EC57)
enum class PassFate : std::uint8_t
{
    Stands,
    TakenOther,  // another bot's harvest cast since the let-through, or running at it, while the bot was after it
    OwnTake,     // the bot's own cast: the circuit's stop, which has its own row
    Gone         // not there, its taker not noted
};
// A harvest noted this long before the let-through still ran then: its cast, the loot and the node's end
constexpr std::uint32_t HARVEST_RUNS_MS = 10000;
// A status that ends this soon after the bot's last look at a target cut its approach: the next status counts it
constexpr std::uint32_t CARRY_MS = 5000;

// The loot stack forgets a target this long after its last look: the bot had left what another took later
constexpr std::uint32_t LEFT_MS = 30000;

// taker: the bot whose harvest of the target was noted since HARVEST_RUNS_MS before the let-through (0: none);
// takenAgoMs, lookAgoMs: the time since that harvest and since the bot's last look. A target another took after the
// bot had left it stood for the bot, so it stays untaken
constexpr PassFate FateOf(std::uint32_t taker, std::uint32_t self, bool stands, std::uint32_t takenAgoMs = 0,
                          std::uint32_t lookAgoMs = 0)
{
    if (taker == self && taker)
        return PassFate::OwnTake;
    if (taker)
        return lookAgoMs > takenAgoMs && lookAgoMs - takenAgoMs > LEFT_MS ? PassFate::Stands : PassFate::TakenOther;
    return stands ? PassFate::Stands : PassFate::Gone;
}

struct PassEntry
{
    std::uint64_t target{0};  // the object's guid
    PassCause cause{PassCause::None};
    bool taken{false};
    double net{0.0};
    float detourYards{0.0f};
    bool admitted{false};       // the last judgement let it through
    std::uint16_t skill{0};     // its gathering line (EC2b), 0 when the judge did not name one
    std::uint16_t hostiles{0};  // the hostile creatures seen near it at its last look (PW17)
    bool unreachable{false};    // refused for height within its reach: let through by no later look (Unreachable)
    bool wayAsked{false};
    std::array<float, 3> wayFrom{};  // where the bot stood when the way to it was asked (WayExtra)
    float wayExtra{0.0f};            // the yards that way had over the straight distance then
    // EC57, the trace of a target let through and never taken: the look that first let it through, the last look, and
    // the nearest the bot was at a look between
    PassLook firstLet{};
    PassLook last{};
    float nearestYards{0.0f};

    void Look(PassLook const& look)
    {
        last = look;
        if (!admitted)
            return;
        if (!firstLet.ms)
        {
            firstLet = look;
            nearestYards = look.yards;
        }
        nearestYards = std::min(nearestYards, look.yards);
    }

    // Counted as let through and never taken (PassCounts, causes[None])
    [[nodiscard]] bool Untaken() const { return target && !taken && admitted && cause == PassCause::None; }

    // A target never the bot's to take is not untaken: one that went counts as gone, the bot's own stop nothing
    void Settle(PassFate fate)
    {
        if (!Untaken() || fate == PassFate::Stands)
            return;
        if (fate == PassFate::OwnTake)
            admitted = false;
        else
            cause = PassCause::Gone;
    }

    // Untaken so far, its approach cut by the status's end: the next status goes on with it (Passes::Flush)
    [[nodiscard]] bool Carries(std::uint32_t nowMs) const
    {
        return Untaken() && nowMs && last.ms && nowMs - last.ms <= CARRY_MS;
    }
};

// Targets within reach (WPC29d): the taken ones, the rest by their last cause; causes[None] the ones let through and
// never taken
struct PassCounts
{
    std::array<std::uint32_t, PASS_CAUSES> causes{};
    std::uint32_t taken{0};
    std::uint16_t hostiles{0};  // the most hostile creatures a counted target had at its last look (PW17)

    [[nodiscard]] std::uint32_t Passed() const
    {
        std::uint32_t passed = 0;
        for (std::size_t cause = 0; cause < PASS_CAUSES; ++cause)
            if (PassedByRule(static_cast<PassCause>(cause)))
                passed += causes[cause];
        return passed;
    }

    [[nodiscard]] std::uint32_t WithinReach() const
    {
        std::uint32_t reach = taken;
        for (std::uint32_t const count : causes)
            reach += count;
        return reach;
    }

    [[nodiscard]] std::uint32_t Of(PassCause cause) const { return causes[static_cast<std::size_t>(cause)]; }

    void Add(PassEntry const& entry)
    {
        if (entry.taken)
            ++taken;
        else if (entry.admitted || entry.cause != PassCause::None)
            ++causes[static_cast<std::size_t>(entry.cause)];
        else
            return;
        hostiles = std::max(hostiles, entry.hostiles);
    }
};

// One gathering line's share of a status (EC2b): its counts, and the bag's free slots at its first no-room judgement
// (-1: none in the status)
struct LinePasses : PassCounts
{
    std::int32_t noRoomFree{-1};
};

// A status's targets within reach (WPC29d), and the same split by gathering line (EC2b); a target of no line counts
// only in the totals, so the lines sum to them when every judge names its line
struct PassTally : PassCounts
{
    std::array<LinePasses, PASS_LINES> lines{};
};

// The targets judged in a status (WR13c): each is judged again at every look (a node ahead comes nearer) and counted
// once, by its last cause, when it leaves the ring or the status ends untaken; a take clears its pass. A target that
// is not the bot's (no cause, not let through) counts nothing. A judge names the target's gathering line (skill) and,
// at a no-room judgement, the bag's free slots (EC2b): the line keeps the first; and the hostile creatures the look saw
// near the target (PW17). A refusing judgement takes back an earlier let-through: Take gives nothing then, until a
// later look lets it through again; a target refused for height within its reach stays refused (Unreachable)
struct Passes
{
    std::array<PassEntry, PASS_RING> ring{};
    std::size_t next{0};
    PassTally counted{};
    // EC5: what the bot's full bags may push out, as last read (Flush resets it; the next read rebuilds it)
    PushOutMemo pushOut{};

    PassEntry const& Judge(std::uint64_t target, Verdict const& verdict, float detourYards, std::uint16_t skill = 0,
                           std::uint32_t freeSlots = 0, std::uint16_t hostiles = 0, PassLook const& look = {})
    {
        if (std::size_t const line = PassLine(skill);
            verdict.cause == PassCause::NoRoom && line < PASS_LINES && counted.lines[line].noRoomFree < 0)
            counted.lines[line].noRoomFree = static_cast<std::int32_t>(freeSlots);
        for (PassEntry& entry : ring)
            if (entry.target == target)
            {
                if (!entry.taken)
                {
                    entry.cause = verdict.cause;
                    entry.net = verdict.net;
                    entry.detourYards = detourYards;
                    entry.admitted = verdict.take && !entry.unreachable;
                    entry.hostiles = hostiles;
                    entry.Look(look);
                }
                return entry;
            }
        PassEntry& slot = ring[next];
        next = (next + 1) % PASS_RING;
        Count(slot);
        slot = {target, verdict.cause, false, verdict.net, detourYards, verdict.take, skill, hostiles};
        slot.Look(look);
        return slot;
    }

    // The entry a judgement of this target pushes out of the ring; null when the ring holds the target already
    [[nodiscard]] PassEntry* PushedOut(std::uint64_t target)
    {
        for (PassEntry& entry : ring)
            if (entry.target == target)
                return nullptr;
        return &ring[next];
    }

    // A target the bot stands within reach of on the ground and still cannot reach above or below (HeightRefuses): not
    // the bot's for the rest of the status, so it counts nothing. A later look from farther off would judge it a take
    // again and walk the bot back under it, so no later judgement lets it through until the status ends (Flush) or it
    // leaves the ring; a taken target stays taken
    void Unreachable(std::uint64_t target, std::uint16_t skill = 0)
    {
        for (PassEntry& entry : ring)
            if (entry.target == target)
            {
                if (!entry.taken)
                {
                    entry.cause = PassCause::None;
                    entry.admitted = false;
                    entry.unreachable = true;
                }
                return;
            }
        PassEntry& slot = ring[next];
        next = (next + 1) % PASS_RING;
        Count(slot);
        slot = {target, PassCause::None, false, 0.0, 0.0f, false, skill, 0, true};
    }

    // The target was let through in the status and is not taken: it may be fetched from farther off than a first look
    // judges it (EC57, a hide)
    [[nodiscard]] bool LetIn(std::uint64_t target) const
    {
        return std::any_of(ring.begin(), ring.end(), [target](PassEntry const& entry)
                           { return entry.target == target && !entry.taken && entry.firstLet.ms; });
    }

    // The yards the way on foot to a target adds to the straight distance from where the bot is (PY21b): ask() gives
    // the way's length, none without a way. The answer stays with the entry while the bot is within WAY_ASK_YARDS of
    // where it was asked; a target only asked about counts nothing
    template <class Ask>
    float WayExtra(std::uint64_t target, std::uint16_t skill, std::array<float, 3> const& from, float straight,
                   Ask&& ask)
    {
        PassEntry* held = nullptr;
        for (PassEntry& entry : ring)
            if (entry.target == target)
                held = &entry;
        if (!held)
        {
            held = &ring[next];
            next = (next + 1) % PASS_RING;
            Count(*held);
            *held = {target, PassCause::None, false, 0.0, 0.0f, false, skill};
        }
        float const movedSq = (from[0] - held->wayFrom[0]) * (from[0] - held->wayFrom[0]) +
                              (from[1] - held->wayFrom[1]) * (from[1] - held->wayFrom[1]) +
                              (from[2] - held->wayFrom[2]) * (from[2] - held->wayFrom[2]);
        if (!held->wayAsked || movedSq > WAY_ASK_YARDS * WAY_ASK_YARDS)
        {
            std::optional<float> const walk = ask();
            held->wayExtra = walk ? std::max(*walk - straight, 0.0f) : NO_WAY_YARDS;
            held->wayFrom = from;
            held->wayAsked = true;
        }
        return held->wayExtra;
    }

    // The cast on a target the gate let through: its entry, now taken; null when it was not let through here or was
    // taken already
    PassEntry const* Take(std::uint64_t target)
    {
        for (PassEntry& entry : ring)
            if (entry.target == target && !entry.taken && entry.admitted)
            {
                entry.taken = true;
                return &entry;
            }
        return nullptr;
    }

    // The status's targets by cause; the ring and the counts start anew. A target the end cut off in its approach
    // (Carries) is not counted here: it stays in the ring, so it counts once, in the status that ends with it (EC57)
    PassTally Flush(std::uint32_t nowMs = 0)
    {
        Passes later;
        for (PassEntry const& entry : ring)
            if (entry.Carries(nowMs))
                later.ring[later.next++ % PASS_RING] = entry;
            else
                Count(entry);
        later.next %= PASS_RING;
        PassTally const tally = counted;
        *this = later;
        return tally;
    }

    void Count(PassEntry const& entry)
    {
        if (!entry.target)
            return;
        counted.Add(entry);
        if (std::size_t const line = PassLine(entry.skill); line < PASS_LINES)
            counted.lines[line].Add(entry);
    }
};

// The circuit from an anchor (WR.15, WR20b): the usable stops (nodes at the skill, creatures the bot may fight) within
// the radius, nearest first (ties by key) up to CIRCUIT_STOPS, the shortest loop through them back to the anchor;
// while a stop costs more walking and its own minutes (a gathering, a kill) at its place than its expected worth
// (worth x share), the worst such stop leaves. A lap shorter than its longest respawn (a creature's as a node's) is
// walked once; else it laps as often as the session holds, so no spawn is visited again before it is back. Creature
// stops stay only for a bot short of gold or when one of those kept gives a material it wants (GivesWanted, WR.24) or a
// lagging skinner a point (GivesLagPoint, EC.11); else the circuit is built again from the nodes alone, whatever the
// creatures' XP. Minutes per take as bots get them (WPC13b): the circuit built at the static rule gives the prior (its
// lap's minutes per expected take); each way's factor is its zone's estimate over that prior; the circuit is built once
// more with every stop's walk and minutes in the pruning times its way's factor and the lap's minutes times the
// factors' mean over the expected takes, so a one-way circuit that keeps its stops takes the estimate's minutes per
// take. Its takes per stop are the plan's, or the share of stops the bots took there where the plan is off by more than
// SHARE_OFF (EC57)
namespace Detail
{
using Factors = std::array<double, GatherRate::WAYS>;
constexpr Factors UNSCALED{1.0, 1.0, 1.0};

// Per way what the bots' own laps say about the static rule: the minutes per take and the takes per stop (EC57)
struct Observed
{
    Factors minutes{UNSCALED};
    Factors takes{UNSCALED};
    bool operator==(Observed const&) const = default;
};

inline GatherRate::Way WayOfStop(Node const& node)
{
    return node.kind == StopKind::Creature ? GatherRate::Way::Creatures : GatherRate::WayOfSkill(node.skill);
}

inline double FactorOf(Factors const& factors, GatherRate::Way way)
{
    return way == GatherRate::Way::None ? 1.0 : factors[static_cast<std::size_t>(way)];
}

struct Candidate
{
    std::size_t at;
    float yards;
    double expected;
    double minuteCost;
    double stopMinutes;  // a gathering's or a kill's, times the take
    double take;         // the share, or its part of its pool's live nodes: the take a visit expects
    double factor;       // its way's observed factor
};

// The points of one pool are alternatives (professions WPC27b): a lap finds at most the nodes the pool holds at once,
// so the pool's live nodes are given out over its points in reach, a point seen holding one first, then nearest first
// (candidates come nearest first), each point at most its take so far; a point left no take is no stop, the others'
// worth and minutes scale with their take. Level by level up the pool chains, the spawn's own pool first, then the
// mother pools (a mother of one node over five spots of one node each: one node over the five, not one per spot). The
// bot never reads which point is up: unseen points keep their pool share while the pool has live nodes left. O(n log
// n) a level
inline void ShareOutPools(std::vector<Candidate>& candidates, std::vector<Node> const& nodes)
{
    for (std::size_t level = 0; level < POOL_DEPTH; ++level)
    {
        std::vector<std::size_t> pooled;
        for (std::size_t i = 0; i < candidates.size(); ++i)
            if (nodes[candidates[i].at].pools[level].id)
                pooled.push_back(i);
        if (pooled.empty())
            break;  // a chain ends at its first id 0: no candidate has a level above
        auto const poolOf = [&](std::size_t i) { return nodes[candidates[i].at].pools[level]; };
        std::stable_sort(pooled.begin(), pooled.end(),
                         [&](std::size_t a, std::size_t b)
                         {
                             std::uint32_t const poolA = poolOf(a).id;
                             std::uint32_t const poolB = poolOf(b).id;
                             return poolA != poolB ? poolA < poolB : candidates[a].take > candidates[b].take;
                         });
        for (std::size_t first = 0; first < pooled.size();)
        {
            std::uint32_t const pool = poolOf(pooled[first]).id;
            std::size_t end = first;
            std::uint32_t most = 0;  // the pool's live nodes: its points agree but for children of unequal limits
            for (; end < pooled.size() && poolOf(pooled[end]).id == pool; ++end)
                most = std::max(most, poolOf(pooled[end]).live);
            double live = static_cast<double>(most);
            for (; first < end; ++first)
            {
                Candidate& candidate = candidates[pooled[first]];
                double const take = std::min(candidate.take, live);
                live -= take;
                double const part = candidate.take > 0.0 ? take / candidate.take : 0.0;
                candidate.expected *= part;
                candidate.stopMinutes *= part;
                candidate.take = take;
            }
        }
    }
    std::erase_if(candidates, [](Candidate const& candidate) { return !(candidate.expected > 0.0); });
}

inline Circuit Loop(Planner::QuestPlan::Point const& anchor, std::vector<Node> const& nodes, Gatherer const& bot,
                    float radius, float sessionMinutes, bool creatures, bool& wanted, Observed const& rates = {})
{
    std::vector<Candidate> candidates;
    for (std::size_t at = 0; at < nodes.size(); ++at)
    {
        Node const& node = nodes[at];
        if (!creatures && node.kind == StopKind::Creature)
            continue;
        float const yards = Planner::QuestPlan::Yards(anchor, node.at);
        double const minuteCost = Materials::MinuteCost(node.risk, bot.rates);
        double const share = std::clamp(node.share, 0.0f, 1.0f);
        double const expected = NodeWorth(node, bot) * share;
        if (yards <= radius && minuteCost >= 0.0 && expected > 0.0)
            candidates.push_back({at, yards, expected, minuteCost, StopMinutes(node, bot) * share, share,
                                  FactorOf(rates.minutes, WayOfStop(node))});
    }
    auto const nearer = [&nodes](Candidate const& a, Candidate const& b)
    { return a.yards != b.yards ? a.yards < b.yards : Key(nodes[a.at]) < Key(nodes[b.at]); };
    std::sort(candidates.begin(), candidates.end(), nearer);
    ShareOutPools(candidates, nodes);
    if (candidates.size() > CIRCUIT_STOPS)
        candidates.resize(CIRCUIT_STOPS);

    auto const ordered = [&](std::vector<Candidate> const& kept)
    {
        std::vector<Planner::QuestPlan::Point> points;
        for (Candidate const& candidate : kept)
            points.push_back(nodes[candidate.at].at);
        std::vector<Candidate> walk;
        for (std::uint32_t const i : Planner::QuestPlan::OrderStops(anchor, points, anchor))
            walk.push_back(kept[i]);
        return walk;
    };

    // Prune on the walk (a stop spliced out), then order what is kept once more
    std::vector<Candidate> walk = ordered(candidates);
    for (std::size_t round = 0; round < CIRCUIT_STOPS && !walk.empty(); ++round)
    {
        std::size_t worst = walk.size();
        double worstNet = 0.0;
        for (std::size_t i = 0; i < walk.size(); ++i)
        {
            Planner::QuestPlan::Point const& before = i ? nodes[walk[i - 1].at].at : anchor;
            Planner::QuestPlan::Point const& after = i + 1 < walk.size() ? nodes[walk[i + 1].at].at : anchor;
            Planner::QuestPlan::Point const& here = nodes[walk[i].at].at;
            float const saving = Planner::QuestPlan::Yards(before, here) + Planner::QuestPlan::Yards(here, after) -
                                 Planner::QuestPlan::Yards(before, after);
            double const net = walk[i].expected - (WalkMinutes(saving, bot.rates) + walk[i].stopMinutes) *
                                                      walk[i].factor * walk[i].minuteCost;
            if (net < worstNet || (net == worstNet && worst < walk.size() && net < 0.0 &&
                                   Key(nodes[walk[i].at]) < Key(nodes[walk[worst].at])))
            {
                worst = i;
                worstNet = net;
            }
        }
        if (worst == walk.size())
            break;
        walk.erase(walk.begin() + static_cast<std::ptrdiff_t>(worst));
    }
    std::sort(walk.begin(), walk.end(), nearer);
    walk = ordered(walk);

    Circuit circuit;
    if (walk.empty())
        return circuit;
    std::vector<Planner::QuestPlan::Point> points;
    std::vector<std::uint32_t> order;
    double stopping = 0.0;
    double takes = 0.0;
    double scaledTakes = 0.0;
    for (Candidate const& candidate : walk)
    {
        Node const& node = nodes[candidate.at];
        order.push_back(static_cast<std::uint32_t>(points.size()));
        points.push_back(node.at);
        circuit.stops.push_back(Key(node));
        // The take the bots' laps show (EC57); the minutes per take stay, so the lap's minutes shrink with it
        double const scale = FactorOf(rates.takes, WayOfStop(node));
        double const take = std::min(candidate.take * scale, 1.0);
        circuit.takes.push_back(static_cast<float>(take));
        circuit.longestRespawnSecs = std::max(circuit.longestRespawnSecs, node.respawnSecs);
        circuit.worthPerLap += candidate.expected * take / candidate.take;
        stopping += candidate.stopMinutes;
        wanted = wanted || (node.kind == StopKind::Creature && (GivesWanted(node, bot) || GivesLagPoint(node, bot)));
        takes += candidate.take;
        scaledTakes += take * candidate.factor;
        if (GatherRate::Way const way = WayOfStop(node); way != GatherRate::Way::None)
        {
            circuit.wayTakes[static_cast<std::size_t>(way)] += take;
            ++circuit.wayStops[static_cast<std::size_t>(way)];
        }
    }
    circuit.rateFactor = static_cast<float>(takes > 0.0 ? scaledTakes / takes : 1.0);
    circuit.lapYards = Planner::QuestPlan::PathYards(anchor, points, order, anchor);
    circuit.lapMinutes = static_cast<float>((WalkMinutes(circuit.lapYards, bot.rates) + stopping) * circuit.rateFactor);
    circuit.once = !(circuit.lapMinutes > 0.0f) || circuit.lapMinutes * Planner::Goals::SECONDS_PER_MINUTE <
                                                       static_cast<float>(circuit.longestRespawnSecs);
    circuit.laps =
        circuit.once ? 1u : std::max(1u, static_cast<std::uint32_t>(std::floor(sessionMinutes / circuit.lapMinutes)));
    return circuit;
}

// Each way's estimate over the static circuit's prior (its lap's minutes per expected take) and its measured take over
// the planned one; observed: every way of its stops read an observed estimate
inline Observed ObservedOf(Circuit const& circuit, Gatherer const& bot, bool& observed)
{
    Observed factors;
    observed = false;
    double takes = 0.0;
    for (double const wayTakes : circuit.wayTakes)
        takes += wayTakes;
    if (!bot.gatherRates.snapshot || !(takes > 0.0) || !(circuit.lapMinutes > 0.0f))
        return factors;
    double const prior = circuit.lapMinutes / takes;
    observed = true;
    for (std::size_t way = 0; way < GatherRate::WAYS; ++way)
        if (circuit.wayTakes[way] > 0.0)
        {
            GatherRate::Estimate const estimate =
                bot.gatherRates.Of(bot.zone, static_cast<GatherRate::Way>(way), prior);
            factors.minutes[way] = estimate.minutes / prior;
            factors.takes[way] = bot.gatherRates.TakeScaleOf(bot.zone, static_cast<GatherRate::Way>(way),
                                                             circuit.wayTakes[way] / circuit.wayStops[way]);
            observed = observed && estimate.observed;
        }
    return factors;
}
}  // namespace Detail

// Whether a zone's creature kind is a candidate stop of a circuit (WR.24): it gives a material the path pays for,
// or the bot is short of gold, or its hide is what the trip asks (`skins`) or what a lagging skinner needs (EC.11)
inline bool ChoosesKind(bool material, bool skinRow, bool skins, Gatherer const& bot)
{
    return material || bot.shortOfGold || (skinRow && (skins || bot.skinningLags));
}

inline Circuit BuildCircuit(Planner::QuestPlan::Point const& anchor, std::vector<Node> const& nodes,
                            Gatherer const& bot, float radius = CIRCUIT_YARDS, float sessionMinutes = SESSION_MINUTES)
{
    bool wanted = false;
    bool creatures = true;
    Circuit circuit = Detail::Loop(anchor, nodes, bot, radius, sessionMinutes, true, wanted);
    if (!wanted && !bot.shortOfGold && std::any_of(circuit.stops.begin(), circuit.stops.end(), IsCreatureStop))
    {
        creatures = false;
        circuit = Detail::Loop(anchor, nodes, bot, radius, sessionMinutes, false, wanted);
    }
    bool observed = false;
    Detail::Observed const factors = Detail::ObservedOf(circuit, bot, observed);
    if (factors != Detail::Observed{})
    {
        bool unused = false;
        circuit = Detail::Loop(anchor, nodes, bot, radius, sessionMinutes, creatures, unused, factors);
    }
    circuit.observed = observed && !circuit.stops.empty();
    return circuit;
}

// The planner's gather option of a circuit (WR13b, WR20b): the first stop its target, the laps' minutes, the stops'
// yields x take x laps in raw copper (a unit the skill path pays more for than a vendor as item worth, else as
// copper: the planner weighs each by its need; a kill's coins and its skinned hide included), the skill points
// expected (the engine's chance x take x laps, at most the skill's room; a skinned hide's as a node's), the kills'
// XP (none for grey) and the stops' mean risk. A stop's take is the circuit's (WPC27b: its part of its pool's live
// nodes), its share without one. An empty circuit is no option (id 0); one of kills without a skin asks no skill
// (skill 0). line (economy EC6a): the option of that gathering line, its skill, requirement and points the line's
// alone, so each lagging line is a candidate of its own, its target and place the line's first usable stop (none:
// no option) and its walk the circuit's loop begun at that stop (the executor runs a circuit only from its target);
// 0: the skill of the first usable stop
inline Planner::Goals::GatherNode CircuitOption(Circuit const& circuit, std::vector<Node> const& nodes,
                                                Gatherer const& bot, std::uint32_t map, std::uint16_t line = 0)
{
    Planner::Goals::GatherNode option;
    float const laps = static_cast<float>(std::max(circuit.laps, 1u));
    double copper = 0.0;
    double item = 0.0;
    double xp = 0.0;
    double levels = 0.0;
    double elite = 0.0;
    double takes = 0.0;  // the estimate the rows carry (WR25a): takes, units and fight minutes per lap
    double units = 0.0;
    double fight = 0.0;
    std::vector<std::pair<std::uint16_t, double>> points;  // skill -> points expected
    std::size_t counted = 0;
    auto const addYields = [&](std::vector<Yield> const& yields, double share)
    {
        for (Yield const& yield : yields)
        {
            UnitWorth const unit = UnitOf(yield, bot.rates);
            double const worth = std::max(yield.perNode, 0.0) * share * unit.each;
            units += std::max(yield.perNode, 0.0) * share;
            if (unit.used)
                item += worth;
            else
                copper += worth;
        }
    };
    auto const addPoints = [&](std::uint16_t skill, std::uint32_t required, double share)
    {
        if (line && skill != line)
            return;
        SkillValue const* value = bot.Find(skill);
        double const chance = ExpectedPoints(*value, required, bot.server) * share;
        auto const entry =
            std::find_if(points.begin(), points.end(), [skill](auto const& pair) { return pair.first == skill; });
        if (entry == points.end())
            points.emplace_back(skill, chance);
        else
            entry->second += chance;
        if (!option.skill)
        {
            option.skill = skill;
            option.required = static_cast<std::uint16_t>(std::min<std::uint32_t>(required, UINT16_MAX));
        }
    };
    bool placed = false;  // the target taken: the first usable stop, of the line when one is given
    std::size_t placedAt = 0;
    for (std::size_t index = 0; index < circuit.stops.size(); ++index)
    {
        std::uint32_t const stop = circuit.stops[index];
        auto const at =
            std::find_if(nodes.begin(), nodes.end(), [stop](Node const& node) { return Key(node) == stop; });
        // The row's way of the circuit (professions WPC13a): every herb stop, whatever the bot may use
        if (at != nodes.end() && at->kind != StopKind::Creature && at->skill == HERBALISM)
            ++option.herbStops;
        if (at == nodes.end() || !Usable(*at, bot))
            continue;
        Node const& node = *at;
        if (!placed &&
            (!line || (node.kind == StopKind::Creature ? line == SKINNING && Skins(node, bot) : node.skill == line)))
        {
            option.id = stop;
            option.place = {map, node.at.x, node.at.y, node.at.z};
            placed = true;
            placedAt = index;
        }
        ++counted;
        double const share = index < circuit.takes.size() ? std::clamp(circuit.takes[index], 0.0f, 1.0f)
                                                          : std::clamp(node.share, 0.0f, 1.0f);
        takes += share;
        addYields(node.yields, share);
        if (node.kind == StopKind::Creature)
        {
            fight += FightMinutesOf(node, bot) * share;
            copper += std::max(node.creature.coinCopper, 0.0) * share;
            xp += KillXp(node, bot) * share;
            if (Skins(node, bot))
            {
                addYields(node.creature.hide, share);
                addPoints(SKINNING, SkillPath::SkinRequirement(HideOf(node).creatureLevel), share);
            }
        }
        else
            addPoints(node.skill, node.required, share);
        levels += node.risk.levelsAbove;
        elite += node.risk.eliteShare;
    }
    if (!counted || !placed)
        return {};
    double skillPoints = 0.0;
    for (auto const& [skillId, expected] : points)
    {
        SkillValue const* skill = bot.Find(skillId);
        double const room = skill->max > skill->value ? static_cast<double>(skill->max - skill->value) : 0.0;
        skillPoints += std::min(expected * laps, room);
    }
    option.gatherMinutes = circuit.lapMinutes * laps;
    option.walkMinutes = 0.0f;  // the lap starts and ends at the anchor: its minutes hold the walk
    option.copperWorth = static_cast<float>(copper * laps);
    option.itemWorth = static_cast<float>(item * laps);
    option.skillPoints = static_cast<float>(skillPoints);
    option.xpWorth = static_cast<float>(xp * laps);
    option.levelsAbove = static_cast<float>(levels / static_cast<double>(counted));
    option.eliteShare = static_cast<float>(elite / static_cast<double>(counted));
    option.stops = circuit.stops;
    std::rotate(option.stops.begin(), option.stops.begin() + static_cast<std::ptrdiff_t>(placedAt), option.stops.end());
    option.laps = std::max(circuit.laps, 1u);
    option.takes = static_cast<float>(takes * laps);
    option.units = static_cast<float>(units * laps);
    option.fightMinutes = static_cast<float>(fight * laps);
    option.observed = circuit.observed;
    return option;
}

// A camp (WR20b, PLAN 3.9): one creature kind's spawns near an anchor, ranked like a grind spot by what a kill there
// earns a minute: the kill's worth (WorthOfKill) over its minutes (the walk to the next spawn, the fight, the loot,
// and the skin where Skins allows it and it raises the rate) less the place's minute cost. Refused: a creature the
// bot may not fight, a camp that gives nothing it wants while it has gold enough (WR.24), a refused place. So the
// rate never falls with more of a wanted material and never rises with the place's danger or the creature's elite
// share. The planner is offered the circuit built at the best camp (BuildCircuit from its anchor)
struct Camp
{
    Planner::QuestPlan::Point anchor;
    Node creature;             // a creature stop standing for the kind; its risk is the camp's place
    float spacingYards{0.0f};  // the walk from one spawn to the next (Recipes::DropRow::spacing)
};

constexpr std::string_view CAMP_NO_FIGHT = "no_fight";
constexpr std::string_view CAMP_WANTS_NOTHING = "wants_nothing";
constexpr std::string_view CAMP_PLACE = "place_refused";

struct CampWeight
{
    double rate{REFUSED};  // value a minute above the place's minute cost; REFUSED: no camp for this bot
    KillWorth worth;       // one kill's; the hide only when skinned at the rate
    double minutes{0.0};   // one kill's, the walk to it included
    double minuteCost{0.0};
    bool skinned{false};
    std::string_view refusal;  // empty when weighed
};

inline CampWeight WeighCamp(Camp const& camp, Gatherer const& bot)
{
    CampWeight weight;
    Node const& node = camp.creature;
    if (!MayFight(node, bot))
    {
        weight.refusal = CAMP_NO_FIGHT;
        return weight;
    }
    if (!bot.shortOfGold && !GivesWanted(node, bot))
    {
        weight.refusal = CAMP_WANTS_NOTHING;
        return weight;
    }
    weight.minuteCost = Materials::MinuteCost(node.risk, bot.rates);
    if (weight.minuteCost < 0.0)
    {
        weight.refusal = CAMP_PLACE;
        return weight;
    }
    KillWorth const worth = WorthOfKill(node, bot);
    double const walk = WalkMinutes(camp.spacingYards, bot.rates);
    weight.worth = worth;
    weight.worth.hide = 0.0;
    weight.minutes = walk + KillMinutes(node, bot, false);
    double rate = weight.worth.Total() / weight.minutes;
    if (Skins(node, bot))
    {
        double const skinMinutes = walk + KillMinutes(node, bot, true);
        double const skinRate = worth.Total() / skinMinutes;
        if (skinRate > rate)
        {
            rate = skinRate;
            weight.worth = worth;
            weight.minutes = skinMinutes;
            weight.skinned = true;
        }
    }
    weight.rate = rate - weight.minuteCost;
    return weight;
}

// The best camp: the highest rate; ties to the safer place, the shorter kill, the lower key. NO_PICK when every camp
// is refused. Whether its circuit beats the bot's other goals is the planner's choice
inline std::size_t PickCamp(std::vector<Camp> const& camps, Gatherer const& bot)
{
    std::size_t best = NO_PICK;
    CampWeight bestWeight;
    for (std::size_t at = 0; at < camps.size(); ++at)
    {
        CampWeight const weight = WeighCamp(camps[at], bot);
        if (weight.rate == REFUSED)
            continue;
        bool const better =
            best == NO_PICK || weight.rate > bestWeight.rate ||
            (weight.rate == bestWeight.rate &&
             (weight.minuteCost != bestWeight.minuteCost ? weight.minuteCost < bestWeight.minuteCost
              : weight.minutes != bestWeight.minutes     ? weight.minutes < bestWeight.minutes
                                                         : Key(camps[at].creature) < Key(camps[best].creature)));
        if (better)
        {
            best = at;
            bestWeight = weight;
        }
    }
    return best;
}

// The walk to a stop and its watch (WR13d-2): the bot's own movement, never its distance to the stop, so a walk that
// first leads away from the node (round a hill, to a road) keeps its stop. Moving WALK_MOVE_YARDS from the anchor moves
// the anchor there and restarts the clock, whether the ticks lie close or far apart (EC12: a bot that moved is not
// given up); a tick after a longer pause (a fight, the loot, another action) counts at most WALK_GAP_MS, as the quest
// walk's watch does. `first`: the walk's first tick (the anchor is set, the clock is 0). True: the bot walked toward
// the stop WALK_STALL_MS without moving
constexpr std::uint32_t WALK_GAP_MS = 5000;
constexpr std::uint32_t WALK_STALL_MS = 30000;
constexpr float WALK_MOVE_YARDS = 5.0f;

// A tick while the steering layer goes round a creature for the walk (`steered`, AS18b) counts nothing
inline bool WalkStalled(std::array<float, 3>& anchor, std::uint32_t& stalledMs, bool first, std::uint32_t sinceLastMs,
                        std::array<float, 3> const& at, bool steered = false)
{
    if (first || steered)
    {
        anchor = at;
        return stalledMs >= WALK_STALL_MS;
    }
    float const dx = at[0] - anchor[0];
    float const dy = at[1] - anchor[1];
    float const dz = at[2] - anchor[2];
    if (dx * dx + dy * dy + dz * dz >= WALK_MOVE_YARDS * WALK_MOVE_YARDS)
    {
        anchor = at;
        stalledMs = 0;
        return false;
    }
    stalledMs += std::min(sinceLastMs, WALK_GAP_MS);
    return stalledMs >= WALK_STALL_MS;
}
}  // namespace Gather

#endif
