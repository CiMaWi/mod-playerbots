/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALMODEL_H
#define _PLAYERBOT_GOALMODEL_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AssemblyRules.h"
#include "AuctionBuyList.h"
#include "CompanyRules.h"
#include "DungeonWishRules.h"
#include "ErrandRules.h"
#include "FailedAttemptRules.h"
#include "FarTaste.h"
#include "GatherMemoryState.h"
#include "GoalOptions.h"
#include "GoalSituation.h"
#include "GoalTypes.h"
#include "GuildRules.h"
#include "ItemWorthRules.h"
#include "MoneyNeedRules.h"
#include "ObjectiveTable.h"
#include "ObjectiveWishRules.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"
#include "SessionRules.h"
#include "StrengthRules.h"
#include "TraitRules.h"
#include "UpkeepNeedRules.h"
#include "WorldTravelRules.h"

// The planner's value model (travel plan WT14, 3.10): every goal a bot could follow now gets a value per minute,
// (XP + copper x need factor + item worth) / minutes, adjusted for risk and crowding and weighted by the bot's traits;
// the planner keeps the best few with a reason word each, and ReplanDecision says when to leave the current goal.
// Questing-4 QU37 (QU.21): the order of kinds (Tier) decides between kinds; the value per minute ranks only the options
// of one place in it. Pure and Player-free: a function of the Snapshot and the Situation the caller fills (WT16 fills
// the live inputs). A quest option's value is in quests (a yellow quest 1, questing-4 QU38), the other kinds' in
// XP-equivalent units. The tuning constants are estimates [E] until the nights measure
// them.
namespace Planner
{
namespace Goals
{
constexpr float REPLAN_MARGIN = 0.25f;  // a new goal must beat the current one by this share
constexpr float PATIENCE_MARGIN_SPAN = 0.6f;
constexpr float DRIVE_MARGIN_SPAN = 0.3f;
constexpr float MARGIN_MIN = 0.1f;
constexpr float MARGIN_MAX = 0.6f;
constexpr float BREAK_OFF_MINUTES = 2.0f;         // what leaving a goal costs, at the current rate
constexpr float OPPORTUNITY_MARGIN_SHARE = 0.5f;  // a group doing the same quest halves the margin

// Dungeons WD26 (WD.32): the group a grouped bot asks a dungeon for: none unless it is its questing group's asker
// (AsksForGroup), the situation's route is its group's plan with every member in it, and the party has room. A bot
// alone asks for itself (nullptr too: the caller tells them apart by groupSize)
inline RouteParty const* DungeonPartyOf(Snapshot const& bot, Situation const& situation)
{
    if (!bot.groupSize || !AsksForGroup(bot) || !situation.route || bot.groupSize >= DungeonWish::PARTY_SIZE ||
        situation.route->party.members != bot.groupSize)
        return nullptr;
    return &situation.route->party;
}

// QS24d: the world log's word for the route of a plan whose build searched (decision `quest_field`, choice `route`),
// the first that holds
inline char const* RouteWord(RoutePlan const& route)
{
    return route.noWay ? "no_way" : route.cutShort ? "cut_short" : route.unreached.empty() ? "ok" : "unreached";
}

// Questing-3 QT3a, QT5a (QT.46 b): the far route a plan picks, by its move's worth per minute times the explorer's
// factor; null: none is worth anything. LT1a: only a move to a zone the bot of this race and level may move to
// (FarTaste::FarDestination)
inline RoutePlan const* BestFarRoute(RoutePlan const& route, std::uint8_t race, std::uint32_t level)
{
    auto const pick = [](RoutePlan const& candidate) { return candidate.move.perMinute * candidate.move.explorer; };
    RoutePlan const* best = nullptr;
    for (RoutePlan const& candidate : route.farRoutes)
        if (!candidate.orders.empty() && candidate.orders.front().node && candidate.move.perMinute > 0.0f &&
            FarTaste::FarDestination(candidate.move.zone, race, level) && (!best || pick(candidate) > pick(*best)))
            best = &candidate;
    return best;
}

// What builds the route for PlanGoals: GoalRoute.h's over the job's node targets (questing-2 QS24c)
using RouteBuild = std::function<RoutePlan(Snapshot const&, RouteContext const&, Model const&, Situation const&)>;
// What makes an errand goal's trip (IsErrandTrip): PlannerQuests.cpp's over the job's figures
using TripBuild = std::function<TripOffer(Goal const&, RoutePlan const&)>;
using TripFor = std::function<TripOffer(Goal const&)>;  // the same with the plan's route bound

inline bool Finite(RiskInput const& in)
{
    return std::isfinite(in.levelsAbove) && std::isfinite(in.eliteShare) && std::isfinite(in.deaths) &&
           std::isfinite(in.enemyShare);
}

inline float RawRisk(RiskInput const& in, std::uint8_t groupSize)
{
    float const elite = std::clamp(in.eliteShare, 0.0f, 1.0f) * RISK_ELITE * (groupSize > 1 ? GROUP_ELITE_SHARE : 1.0f);
    return std::max(in.levelsAbove, 0.0f) * RISK_PER_LEVEL_ABOVE + elite + std::max(in.deaths, 0.0f) * RISK_PER_DEATH +
           std::clamp(in.enemyShare, 0.0f, 1.0f) * RISK_ENEMY;
}

// Questing-4 QU37 (QU.21, 3.6 rule 4, QU.29): the order of kinds, which alone decides between options of different
// places in it: no kind is compared with another in experience per minute. A lower tier only when no higher one has an
// option; the options of one place keep their own figure among themselves. Not stored
enum class Tier : std::uint8_t
{
    Forced,      // a sick bot's rest, a test's joins, the way to its own purpose's meeting place, a bind in town
    Due,         // an option for a pressing or blocking need: an errand for the repair, the bags, a stop of its own
    Offer,       // where others wait: an assembly offer taken (Join), then the guild's meeting
    Need,        // a need its own rule offers, in a fixed order: rest, errand, bag, hearth
    ClassQuest,  // the near route that takes a class quest, a lone trip to a class quest's giver (QT.36)
    Strength,    // the remedy Strength::Choose names at a checkpoint (strength SG.5, QU.25): Option::strength
    Session,     // a profession session a checkpoint chose, ahead of the next quest order (WPC.22): Option::session;
                 // after it the trip to the skill path's quest (WPC.44): Goal::craftQuest
    Quest,       // the quest goal: the near and the far route, a move to another zone, travel elsewhere, a dungeon
    Interest,    // no quest work: the kind the bot's own interest names first (an objective, gather, fish), then
                 // gather, fish, money, grind, an objective
    Fallback,    // the sickness rest while another option passed the sick gate (NR.4)
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Tier::Count)> TIER_WORDS = {
    "forced", "due", "offer", "need", "class_quest", "strength", "session", "quest", "interest", "fallback"};

inline char const* TierWord(Tier tier)
{
    return tier < Tier::Count ? TIER_WORDS[static_cast<std::size_t>(tier)] : "none";
}

// An option's place in the order: its tier, then its kind's place inside the tier
struct KindPlace
{
    Tier tier{Tier::Interest};
    std::uint8_t inner{0};

    bool operator==(KindPlace const& other) const = default;
    bool operator<(KindPlace const& other) const
    {
        return tier != other.tier ? tier < other.tier : inner < other.inner;
    }
};

// Each kind's place (GoalKind order) before an option's own flags lift it (forced, a level, a class quest); one row per
// kind (clang-format would pack them)
// clang-format off
constexpr std::array<KindPlace, static_cast<std::size_t>(GoalKind::Count)> KIND_PLACES = {{
    {Tier::Interest, 0},  // none: never ranked
    {Tier::Quest, 0},     // quest
    {Tier::Interest, 4},  // grind
    {Tier::Quest, 0},     // move_zone
    {Tier::Interest, 3},  // money
    {Tier::Need, 1},      // errand
    {Tier::Need, 2},      // buy_bag
    {Tier::Need, 0},      // rest
    {Tier::Interest, 1},  // gather
    {Tier::Need, 3},      // hearth
    {Tier::Quest, 0},     // travel
    {Tier::Interest, 2},  // fish
    {Tier::Offer, 0},     // join
    {Tier::Quest, 0},     // elite_quest: quest work, ranked by its worth per minute among the quest options
    {Tier::Quest, 0},     // dungeon
    {Tier::Interest, 0},    // objective: first with a reason of the bot's own, else last (KindPlaceOf)
    {Tier::Offer, 1}}};   // guild_meet: an offer leads to a purpose, which comes first
// clang-format on
constexpr std::uint8_t INTEREST_KINDS = 5;  // a kind no interest of the bot names follows the named ones
// The skills that name a kind without quest work: a gathering profession its gathers, fishing its fishing trips
constexpr std::array<std::uint16_t, 3> GATHERING_SKILLS = {182, 186, 393};  // herbalism, mining, skinning
constexpr std::uint16_t FISHING_SKILL = 356;

inline KindPlace KindPlaceOf(Option const& option)
{
    // Forced options keep their kinds' order among themselves: a rest or a join before a bind
    if (option.forced)
        return {Tier::Forced, option.kind < GoalKind::Count ? KIND_PLACES[static_cast<std::size_t>(option.kind)].inner
                                                            : std::uint8_t{0}};
    if (option.level >= NeedLevel::Pressing)
        return {Tier::Due, 0};
    if (option.fallback)
        return {Tier::Fallback, 0};
    // WPC45b: before the class quests' rule, which every other trip to a giver or a step falls under
    if (option.craftQuest)
        return {Tier::Session, 1};
    if (option.kind == GoalKind::Quest &&
        (option.targetType == TargetType::Camp || option.targetType == TargetType::Step || option.bonus > 0.0f))
        return {Tier::ClassQuest, 0};
    if (option.strength)
        return {Tier::Strength, 0};
    KindPlace place = option.kind < GoalKind::Count ? KIND_PLACES[static_cast<std::size_t>(option.kind)] : KindPlace{};
    // WPC29: a session lifts its option (a lap, a fishing trip, a craft stop) to its tier; one already above stays
    if (option.session && Tier::Session < place.tier)
        return {Tier::Session, 0};
    if (option.kind == GoalKind::Objective)
    {
        // WOP14: an area's quest is quest work. Without a reason of its own no bot prefers it to its other pastimes;
        // with one it goes first, and the wish's return time leaves the rest of the hour to the others
        if (option.reason == Objectives::REASON_QUEST)
            return {Tier::Quest, 0};
        return {Tier::Interest, option.ownInterest ? std::uint8_t{0} : std::uint8_t{2 * INTEREST_KINDS}};
    }
    if (place.tier == Tier::Interest && !option.ownInterest)
        place.inner += INTEREST_KINDS;
    return place;
}

inline Tier TierOf(Option const& option) { return KindPlaceOf(option).tier; }

// The order of kinds first, then inside one place the option's own figure, then fixed tie-breaks
inline bool RankBefore(Option const& a, Option const& b)
{
    KindPlace const placeA = KindPlaceOf(a);
    KindPlace const placeB = KindPlaceOf(b);
    if (!(placeA == placeB))
        return placeA < placeB;
    if (a.valuePerMinute != b.valuePerMinute)
        return a.valuePerMinute > b.valuePerMinute;
    if (a.kind != b.kind)
        return a.kind < b.kind;
    if (a.target != b.target)
        return a.target < b.target;
    return a.targetType < b.targetType;
}

// Questing-4 QU37c (3.6 rule 4, QU.21): a trip for the bot's gathering or fishing profession, or to an objective
// it has a reason of its own for (WOP14), is variation between two quest orders, not a rival by rate. At a checkpoint
// (a route order done) a bot on its quest goal draws once whether it takes the best such trip of the fresh plan
// (Ranked::variation), at most once between two quest orders done (GoalApply::BotGoals::variationTaken). The chance is
// VARIATION_CHANCE times the bot's taste, a share 0..1 drawn once from its guid (normal around VARIATION_TASTE_MEAN, as
// FarTaste::Taste draws), raised for a fishing trip by the Fishing interest. The draw's seed is the bot's guid and its
// count of quest orders done folded to 32 bits: the goal row's ref, so the draw replays from the row (VariationDrawn)
constexpr char const* VARIATION_REASON = "variation";
// Profession coverage WPC29 (WPC.22): the switch to a session at a checkpoint (ReplanDecision)
constexpr char const* SESSION_REASON = "session";
constexpr float VARIATION_CHANCE = 0.3f;  // at a taste of 1; a bot of the mean taste: about one in seven checkpoints
constexpr float VARIATION_TASTE_MEAN = 0.5f;
constexpr float VARIATION_TASTE_SPREAD = 0.25f;
constexpr float VARIATION_INTEREST_FACTOR = 1.5f;  // the Fishing interest, for a fishing trip
// Other salts than the traits' and the zone taste's (TraitRules::SEED_SALT, FarTaste::TASTE_SALT)
constexpr std::uint64_t VARIATION_TASTE_SALT = 0x3C6EF372FE94F82BULL;
constexpr std::uint64_t VARIATION_DRAW_SALT = 0xA54FF53A5F1D36F1ULL;

inline float VariationTaste(std::uint32_t botKey)
{
    std::uint64_t state = static_cast<std::uint64_t>(botKey) ^ VARIATION_TASTE_SALT;
    float const taste = VARIATION_TASTE_MEAN + VARIATION_TASTE_SPREAD * static_cast<float>(TraitRules::NormalZ(state));
    return std::clamp(taste, 0.0f, 1.0f);
}

inline float VariationChance(std::uint32_t botKey, bool interest)
{
    return std::min(1.0f, VARIATION_CHANCE * VariationTaste(botKey) * (interest ? VARIATION_INTEREST_FACTOR : 1.0f));
}

inline std::uint32_t VariationSeed(std::uint32_t botKey, std::uint32_t ordersDone)
{
    std::uint64_t state = ((static_cast<std::uint64_t>(botKey) << 32) | ordersDone) ^ VARIATION_DRAW_SALT;
    return static_cast<std::uint32_t>(TraitRules::NextRandom(state) >> 32);
}

inline bool VariationDrawn(std::uint32_t seed, float chance)
{
    std::uint64_t state = seed;
    return TraitRules::Uniform(state) < static_cast<double>(chance);
}

inline std::uint32_t ErrandPressurePercent(Weights const& weights)
{
    float const percent =
        static_cast<float>(WorldTravel::ERRAND_PRESSURE_PERCENT) - ORDER_PRESSURE_PERCENT * weights.orderliness;
    return static_cast<std::uint32_t>(
        std::clamp(percent, static_cast<float>(PRESSURE_MIN_PERCENT), static_cast<float>(WorldTravel::PERCENT)));
}

// The share of the bot's general bag slots in use
inline std::uint32_t BagsUsedPercent(Snapshot const& bot)
{
    return bot.bagSlots ? (bot.bagSlots - std::min(bot.bagFree, bot.bagSlots)) * WorldTravel::PERCENT / bot.bagSlots
                        : 0;
}

// The bags' level (NQ29, WorldTravel::BagsLevel): wanted from the bot's own pressure share, pressing when full
inline NeedLevel BagsLevelOf(Snapshot const& bot, Weights const& weights)
{
    return bot.bagSlots ? WorldTravel::BagsLevel(BagsUsedPercent(bot), ErrandPressurePercent(weights))
                        : NeedLevel::None;
}

// The bags' level an errand answers (AddErrand): strength SG8, a running earning waits at full bags
// (Bags::earningHeld), so they press there whatever the bot's orderliness
inline NeedLevel ErrandBagsLevel(Snapshot const& bot, Bags const& bags, Weights const& weights)
{
    return std::max(BagsLevelOf(bot, weights),
                    bags.earningHeld && bot.bagSlots ? NeedLevel::Pressing : NeedLevel::None);
}

// Groups-guilds WS18f (WS.65): a questing group's member's errands, one bit per WorldTravel::ErrandKind (ErrandBit).
// `due`: what makes a trip of its own by the levels AddErrand reads: bags pressing with something to sell, a repair
// pressing, a due class or riding trainer (OwnStop::due); the pet fights and the craft station is no vendor's, neither
// is a group's service. `wanted`: what rides on a stop made anyway (NQ32): bags or a repair at wanted, the stock,
// wanted training
struct GroupErrands
{
    std::uint16_t due{0};
    std::uint16_t wanted{0};
};

constexpr std::uint16_t ErrandBit(WorldTravel::ErrandKind kind)
{
    return static_cast<std::uint16_t>(1u << static_cast<unsigned>(kind));
}

// CN.71: the due errands a group leaves its stop for, and those that wait until that stop is over
constexpr std::uint16_t URGENT_ERRANDS =
    ErrandBit(WorldTravel::ErrandKind::Sell) | ErrandBit(WorldTravel::ErrandKind::Repair);
constexpr std::uint16_t LESSON_ERRANDS =
    ErrandBit(WorldTravel::ErrandKind::Train) | ErrandBit(WorldTravel::ErrandKind::Ride);

// The errands while the group's stop stands: a due lesson makes no trip and only rides on one made anyway
constexpr GroupErrands LessonsWait(GroupErrands errands)
{
    errands.wanted |= errands.due & LESSON_ERRANDS;
    errands.due &= URGENT_ERRANDS;
    return errands;
}

inline GroupErrands GroupErrandsOf(Snapshot const& bot, Situation const& situation)
{
    using WorldTravel::ErrandKind;
    GroupErrands errands;
    NeedLevel const bags = ErrandBagsLevel(bot, situation.bags, FromTraits(bot));
    NeedLevel const repair =
        UpkeepNeeds::RepairLevel(bot.brokenItems, bot.lowestDurabilityPercent, bot.repairCheapest, bot.money);
    bool const sellable = situation.bags.sellableSlots != 0;
    if (sellable && bags >= NeedLevel::Pressing)
        errands.due |= ErrandBit(ErrandKind::Sell);
    if (repair >= NeedLevel::Pressing)
        errands.due |= ErrandBit(ErrandKind::Repair);
    if (situation.training.due)
        errands.due |= ErrandBit(ErrandKind::Train);
    if (situation.riding.due)
        errands.due |= ErrandBit(ErrandKind::Ride);
    if (sellable && bags >= NeedLevel::Wanted)
        errands.wanted |= ErrandBit(ErrandKind::Sell);
    if (repair >= NeedLevel::Wanted)
        errands.wanted |= ErrandBit(ErrandKind::Repair);
    if (situation.stockWanted)
        errands.wanted |= ErrandBit(ErrandKind::Shop);
    if (situation.trainingWanted)
        errands.wanted |= ErrandBit(ErrandKind::Train);
    errands.wanted &= static_cast<std::uint16_t>(~errands.due);
    return errands;
}

// NR3 (NR.4, NQ.6): what the hearthstone gives a sick bot with no errand in reach, and the word of the row sick_area:
// no stone, on cooldown, nothing due (neither the repair nor the bags pressing: a trip of its own, NQ29), or offered.
// A home needs no safety test
constexpr std::string_view SICK_STONE_OFFERED = "offered";
inline std::string_view SickStoneWord(Snapshot const& bot, Weights const& weights)
{
    if (!bot.hasHearthstone)
        return "no_stone";
    if (bot.hearthCooldownMs)
        return "cooling";
    if (UpkeepNeeds::RepairLevel(bot.brokenItems, bot.lowestDurabilityPercent, bot.repairCheapest, bot.money) <
            NeedLevel::Pressing &&
        BagsLevelOf(bot, weights) < NeedLevel::Pressing)
        return "nothing_due";
    return SICK_STONE_OFFERED;
}

// Planner-4 PW1 (PW.1): what the hearthstone gives a bot at the no-option bound: no stone, on cooldown (the bot rests
// until it is ready, GoalApply::BoundMoves), at home (it stands at its bind, where the stone takes it nowhere) or
// offered. Nothing need be due: the trip home is the way out of a place where the plan ranks nothing
constexpr float BOUND_HOME_YARDS = 50.0f;
inline std::string_view BoundStoneWord(Snapshot const& bot)
{
    if (!bot.hasHearthstone)
        return "no_stone";
    if (bot.hearthCooldownMs)
        return "cooling";
    float const dx = bot.position.x - bot.hearth.x;
    float const dy = bot.position.y - bot.hearth.y;
    if (bot.position.map == bot.hearth.map && dx * dx + dy * dy <= BOUND_HOME_YARDS * BOUND_HOME_YARDS)
        return "at_home";
    return SICK_STONE_OFFERED;
}

// The bot's own slot rates (CurrentRates, as the errand trip's) or, while its caller set none, its band's: the one e
// the model's copper weight and its errands read
inline WorldTravel::SlotRates BagRates(Bags const& bags, std::uint32_t band)
{
    if (bags.ratesSet)
        return bags.rates;
    return WorldTravel::CurrentRates(WorldTravel::SlotMeasure{}, WorldTravel::DEFAULT_SLOT_BANDS[band]);
}

inline Model Prepare(Snapshot const& bot, Situation const& situation)
{
    Model model;
    model.weights = FromTraits(bot);
    model.need = NeedFor(bot, model.weights, situation.reserveCopper,
                         BagRates(situation.bags, WorldTravel::LevelBand(bot.level)).EarnCopperPerMinute);
    // LT1a (the user's rule): in its first zone the quests pay what a bot needs, so it is never short of its reserve
    // and a copper weighs at most what it weighs at the reserve: no broke bot's weight
    if (FarTaste::InFirstZone(bot.level))
        model.need = NeedAt(model.need, std::max<std::uint64_t>(bot.money, model.need.reserve));
    model.band = WorldTravel::LevelBand(bot.level);
    model.cautionWeight = CautionWeight(model.weights);
    if (std::isfinite(bot.runSpeed) && bot.runSpeed > 0.0f)
        model.runSpeed = bot.runSpeed;
    return model;
}

// Groups-2 GR14 (GR.7, plan 3.4): a company member's option as its company sees it (CompanyRules::PlanOption): its
// near route is its share of the board's plan near the person (the way to the person once the person left the reach
// is that share's far order), every other option is outside. The fight at hand is the quest look's, no option
inline CompanyRules::PlanOption CompanyOptionOf(Option const& option)
{
    return option.kind == GoalKind::Quest && option.targetType == TargetType::Route && option.reason == ROUTE_REASON
               ? CompanyRules::PlanOption::Share
               : CompanyRules::PlanOption::Outside;
}

// Groups-2 GR15 (plan 3.5): an outside option by what it is to a wish (CompanyRules::Want): an errand or bag buy (the
// stone home at the bound too), a class quest, the hearth, a Join to an offer, another purpose's party (a dungeon, an
// elite quest); the rest (a grind, a gather, fishing, a trip, a zone or far move) has no wish of its own. A share is
// none: it is the company set
inline CompanyRules::Want WantOf(Option const& option)
{
    using CompanyRules::Want;
    switch (option.kind)
    {
        case GoalKind::Errand:
            // GC5: a sick bot's stone home takes it away as the forced hearth does
            return option.errand == ErrandPurpose::SickHearth ? Want::Hearth : Want::Errand;
        case GoalKind::BuyBag:
            return Want::Errand;
        case GoalKind::Hearth:
            return Want::Hearth;
        case GoalKind::Join:
            return Want::Offer;
        case GoalKind::Dungeon:
        case GoalKind::EliteQuest:
            return Want::Purpose;
        case GoalKind::Quest:
            // GC23 (GC.16): a class quest on another map is the same own need (the suffix is read off)
            if (ReasonOnMap(option.reason) == ClassQuests::REASON_WORD)
                return Want::ClassQuest;
            return CompanyRules::CompanySet(CompanyOptionOf(option)) ? Want::None : Want::Other;
        case GoalKind::None:
        case GoalKind::SickWait:
        case GoalKind::Count:
            return Want::None;
        default:
            return Want::Other;
    }
}

// The quest's slot in the bot's log; nullptr: not held
inline QuestSlot const* SlotOf(Snapshot const& bot, std::uint32_t quest)
{
    auto const it = std::find_if(bot.quests.begin(), bot.quests.end(),
                                 [quest](QuestSlot const& slot) { return slot.quest == quest; });
    return it == bot.quests.end() ? nullptr : &*it;
}

inline bool HasSkill(Snapshot const& bot, std::uint16_t id, std::uint16_t rank)
{
    return std::any_of(bot.skills.begin(), bot.skills.end(),
                       [id, rank](Skill const& skill) { return skill.id == id && skill.value >= rank; });
}

// WOP14: the wish's facts of an area with the bot's own
inline Objectives::WishFacts ObjectiveFacts(Snapshot const& bot, ObjectiveCandidate const& candidate)
{
    Objectives::WishFacts facts = candidate.facts;
    facts.side = bot.team == 1 ? Objectives::SIDE_HORDE : Objectives::SIDE_ALLIANCE;
    facts.level = static_cast<std::uint8_t>(bot.level);
    facts.partied = bot.purpose || bot.groupSize;
    if (bot.traits)
    {
        using TraitRules::Trait;
        facts.traits = {TraitRules::Unit(*bot.traits, Trait::Aggression), TraitRules::Unit(*bot.traits, Trait::Caution),
                        TraitRules::Unit(*bot.traits, Trait::FactionZeal), TraitRules::Unit(*bot.traits, Trait::Drive)};
    }
    return facts;
}

class GoalBuilder
{
public:
    GoalBuilder(Snapshot const& bot, Situation const& situation, TripFor tripFor = {})
        : _bot(bot), _situation(situation), _model(Prepare(bot, situation)), _tripFor(std::move(tripFor))
    {
    }

    Ranked Run()
    {
        _ranked.need = _model.need;
        _ranked.shortfallCopper = _situation.shortfallCopper;
        _ranked.shortKind = _situation.shortKind;
        _ranked.shortText = _situation.shortText;
        if (!Finite(_bot.position))
        {
            _ranked.failure = "bad position";
            return _ranked;
        }

        AddRoute();
        AddDungeons();
        AddSpots();
        AddNodes();
        AddWaters();
        AddObjectives();
        ChooseStrength();
        AddErrand();
        AddBoundHearthErrand();
        AddStrengthBuy();
        AddStrengthDungeon();
        AddStrengthEarn();
        ChooseSession();
        AddBagOffers();
        AddHearth();
        AddClassQuests();
        AddCraftQuest();
        AddOffers();
        AddEliteQuests();
        AddOwnJoin();
        AddGuildMeet();
        AddPartyVisit();
        if (Sick())
            AddSickRest();
        return Finish();
    }

private:
    Weights const& W() const { return _model.weights; }

    // Resurrection sickness: no goal that fights or walks off is taken until it ends, the status update would end it
    bool Sick() const { return _bot.sickMs > 0; }

    // Strength (SG6, PLAN 3.3): at a checkpoint, with the parts read, a part that reads fine loses its memory and
    // Choose names the remedy (ChoiceOf). Its options: the needs' trainer or riding trip (AddErrand marks it,
    // StrengthStop), the buy trip (AddStrengthBuy, SG7), the dungeon (AddStrengthDungeon, WE9), the earning's circuit
    // (AddStrengthEarn, SG8). A dungeon's minutes are the party's (the job's figure; Choose leaves them 0)
    void ChooseStrength()
    {
        StrengthInputs const& in = _situation.strength;
        if (!_situation.strengthAsked || !in.read)
            return;
        StrengthPlan plan;
        plan.parts = in.parts;
        plan.choice = ChoiceOf(in);
        if (plan.choice.remedy == Strength::Remedy::Dungeon)
            plan.choice.minutes = in.dungeonMinutes;
        _ranked.strength = plan;
    }

    // Whether the own stop at this index of AddErrand's (training, riding, the pet) is the visit Choose named
    bool StrengthStop(std::size_t own) const
    {
        if (!_ranked.strength)
            return false;
        Strength::Remedy const remedy = _ranked.strength->choice.remedy;
        return (own == 0 && remedy == Strength::Remedy::Train) || (own == 1 && remedy == Strength::Remedy::Ride);
    }

    // Profession coverage WPC29 (WPC.22): at a checkpoint the session ahead of the next quest order
    // (SessionRules::Decide) over the laps and fishing trips the plan offers; the chosen option is marked and ranks as
    // Tier::Session. A lagging crafter gets no session: its town run is the errand trip's (economy EC42, EC.12). The
    // session under way keeps its goal marked in every plan until it ends
    void ChooseSession()
    {
        if (_situation.sessionGoal)
            for (Option& option : _options)
                if (SessionHolds(*_situation.sessionGoal, option.kind, option.target, option.gatherLine,
                                 option.gatherZone))
                    option.session = true;
        if (!_situation.sessionAsked)
            return;
        SessionRules::SessionInput in = _situation.session;
        in.level = _bot.level;
        in.drive = W().drive;
        in.sick = Sick();
        in.bagsFull = BagsLevelOf(_bot, W()) >= NeedLevel::Pressing;
        in.interested = ProfessionInterest();
        in.candidates.clear();
        std::vector<std::pair<GoalKind, std::uint32_t>> goals;
        for (SessionCandidate const& candidate : _sessionCandidates)
        {
            SessionRules::Candidate offered = candidate.candidate;
            offered.possible =
                std::any_of(_options.begin(), _options.end(), [&candidate](Option const& option)
                            { return option.kind == candidate.kind && option.target == candidate.target; });
            in.candidates.push_back(offered);
            goals.emplace_back(candidate.kind, candidate.target);
        }
        SessionPlan plan;
        plan.held = in.skills.size();
        plan.verdict = SessionRules::Decide(in);
        if (plan.verdict.chosen)
        {
            std::size_t const index = static_cast<std::size_t>(plan.verdict.candidate);
            plan.chosen = in.candidates[index];
            for (SessionRules::SkillState const& skill : in.skills)
                if (skill.skill == plan.chosen.skill)
                {
                    plan.reference = skill.reference;
                    plan.value = skill.value;
                }
            MarkSession(goals[index]);
        }
        _ranked.session = plan;
    }

    void MarkSession(std::pair<GoalKind, std::uint32_t> const& goal)
    {
        for (Option& option : _options)
            if (option.kind == goal.first && option.target == goal.second)
                option.session = true;
    }

    void Apply(Option& option, float factor, float unit, char const* high, char const* low) const
    {
        if (factor == 1.0f)
            return;
        option.traitFactor *= factor;
        if (std::abs(unit) >= NOTICEABLE_UNIT)
            option.traitNotes.emplace_back(unit > 0.0f ? high : low);
    }

    void ApplyCuriosity(Option& option, bool explored) const
    {
        if (!explored)
            Apply(option, Factor(W().curiosity, CURIOSITY_SPAN), W().curiosity, "curious", "incurious");
    }

    // Bots competing for the same kills or nodes lower the value (family rule 10); bots merely at the hub do not
    float CompetingCrowd(std::uint32_t competing) const
    {
        float const weight = Factor(W().courtesy, COURTESY_CROWD_SPAN) * Factor(-W().patience, PATIENCE_CROWD_SPAN);
        return 1.0f / (1.0f + static_cast<float>(competing) * CROWD_PER_BOT * weight);
    }

    void Drop(Option const& option, char const* reason)
    {
        _ranked.dropped.push_back({option.kind, option.target, reason});
    }

    // Groups-2 GR1a (GR.3): a member's own pressing need passes the group like the forced hearth: an errand (or bag
    // buy) whose need is at least Pressing, the level a lone bot's repair gate reads (AddErrand), is the member's own
    // and ranks as for the bot alone; the member is then on an interlude for the board
    static bool PassesGroup(Option const& option)
    {
        return (option.kind == GoalKind::Errand || option.kind == GoalKind::BuyBag) &&
               option.level >= NeedLevel::Pressing;
    }

    // Groups-guilds WS18f (WS.65, WS.66): the options that are the group's to decide while the bot is in a questing
    // group: every errand (the craft station and the pet too) and bag buy, a grind, a zone move, an objective and its
    // own far route. The group's far stop arrives as the member's near share and stays. A sick bot keeps the sick
    // gate's options. Planner-4 PW1 (PW.1, PW.8): the stone home at the no-option bound is the member's own
    bool LeftToGroup(Option const& option) const
    {
        if (!_bot.purpose || _bot.purposeKind != PURPOSE_KIND_QUESTING || Sick() ||
            option.errand == ErrandPurpose::BoundHearth || PassesGroup(option))
            return false;
        switch (option.kind)
        {
            case GoalKind::Errand:
            case GoalKind::BuyBag:
            case GoalKind::Grind:
            case GoalKind::MoveZone:
            case GoalKind::Objective:
                return true;
            case GoalKind::Quest:
                return option.reason.rfind(ROUTE_FAR_REASON, 0) == 0;
            default:
                return false;
        }
    }

    // GR14: what a company member's own plan does not start: every option outside the company set
    // (CompanyRules::CompanySet), as a questing member's group decides its own (LeftToGroup). A sick bot keeps the sick
    // gate's options. GR15 (GR.9): an own need, pressing or not, and the stone home at the bound are the member's wish
    // (Ranked::wish) and pass only once that wish is going (Situation::wishGoing, as a pressing need passes a questing
    // group). GC5 (GR.23): of a sick bot's options only its stone home is such a wish. O(1)
    bool LeftToCompany(Option const& option) const
    {
        if (!_bot.purpose || _bot.purposeKind != PURPOSE_KIND_COMPANY || option.kind == GoalKind::SickWait ||
            (Sick() && option.errand != ErrandPurpose::SickHearth))
            return false;
        if (CompanyRules::CompanySet(CompanyOptionOf(option)))
            return false;
        Situation::WishGoing const& going = _situation.wishGoing;
        return !(CompanyRules::OwnNeed(WantOf(option)) && going.kind != GoalKind::None && option.kind == going.kind &&
                 option.reason == going.reason);
    }

    // GR15 (plan 3.3): an option the company gate dropped, valued as any: the first-ranked is kept as the wish
    void KeepOutside(Option option)
    {
        if (!_outside || RankBefore(option, *_outside))
            _outside = std::move(option);
    }

    // Groups and guilds WS20f (WS.84; WS18f's service stop): a questing member's near route is its share of its
    // group's plan and stays its route option also when it earns nothing (help orders only, the service stop, the trip
    // to the group's stop from another map): worth nothing, so no figure (QuestGroupRules::Figures::idle). GR14: a
    // company member's share too (the way to the person, the pin's order)
    bool GroupShare(Option const& option) const
    {
        return _bot.purpose &&
               (_bot.purposeKind == PURPOSE_KIND_QUESTING || _bot.purposeKind == PURPOSE_KIND_COMPANY) &&
               option.kind == GoalKind::Quest && option.targetType == TargetType::Route &&
               option.reason == ROUTE_REASON;
    }

    // The questing test's keep list (questing WQ37, WQ.50 item 5): quests, a move to another zone or hub, rest, the
    // hearthstone, a bag, an errand for full bags, a repair or a stop of its own (training, riding, the pet: NR14), an
    // assembly offer (what joining is worth is its provider's: groups and guilds WS12c). A grind, a gather, a fishing
    // trip, a craft trip, travel elsewhere and strength's earning (SG8) are not kept. O(1)
    bool ServesLevelling(Option const& option) const
    {
        switch (option.kind)
        {
            case GoalKind::Join:
            case GoalKind::EliteQuest:
            case GoalKind::Quest:
            case GoalKind::MoveZone:
            case GoalKind::SickWait:
            case GoalKind::Hearth:
            case GoalKind::BuyBag:
                return true;
            case GoalKind::Errand:
                return option.errand == ErrandPurpose::BagsFull || option.errand == ErrandPurpose::Repair ||
                       option.errand == ErrandPurpose::Stock || OwnStopErrand(option.errand) ||
                       option.errand == ErrandPurpose::BoundHearth;
            default:
                return false;
        }
    }

    bool InLeftArea(Place const& place) const
    {
        bool const known = place.map || place.x != 0.0f || place.y != 0.0f;
        return known && FailedAttempts::InAnyArea(_bot.leftAreas, {place.map, place.x, place.y, place.z});
    }

    // Values the option and keeps it, or drops it for bad input or too much risk
    void Add(Option option, RiskInput const& risk)
    {
        ++_ranked.considered;
        // A test's noquest holds the quest goals the bot would choose. Groups-2 GR16d: a company member's share is its
        // way to its person (plan 3.3, keeping up), not a quest goal of its own: it stays
        if (_situation.questsHeld && (option.kind == GoalKind::Quest || option.kind == GoalKind::EliteQuest) &&
            !(_bot.purpose && _bot.purposeKind == PURPOSE_KIND_COMPANY &&
              CompanyRules::CompanySet(CompanyOptionOf(option))))
        {
            Drop(option, "noquest");
            return;
        }
        // A live purpose (WS12d): only Join and the sick wait; a sick bot keeps the sick gate below. A questing group's
        // member plans as a bot alone (WS13a) but for what its group decides (LeftToGroup); a company's (GR12a) but
        // for what is outside its company set (GR14, LeftToCompany)
        if (_bot.purpose && _bot.purposeKind != PURPOSE_KIND_QUESTING && _bot.purposeKind != PURPOSE_KIND_COMPANY &&
            !Sick() && option.kind != GoalKind::Join && option.kind != GoalKind::SickWait)
        {
            Drop(option, PURPOSE_REASON);
            return;
        }
        if (LeftToGroup(option))
        {
            Drop(option, QUESTING_GROUP_REASON);
            return;
        }
        // GR15: an option outside the company set is valued as any (the first-ranked is the member's wish) and dropped
        // with reason company once it would be kept
        bool const outside = LeftToCompany(option);
        if (_situation.questingOnly && !ServesLevelling(option))
        {
            Drop(option, QUESTING_ONLY_REASON);
            return;
        }
        // World PvP WP68: nothing within the ground the bot gave up because of a player, whatever its kind. What is
        // forced (a sick bot's rest, a join it is held to) stays, and so does an option without a place of its own
        if (!option.forced && InLeftArea(option.place))
        {
            Drop(option, LEFT_AREA_REASON);
            return;
        }
        // The sick gate (NR3, NR.4): once recover has handed the bot over, an option passes when it starts no fight and
        // its stops keep to the safe area; every other option of a sick bot is dropped
        if (Sick() && !(_bot.sickErrandOpen && option.peaceful && option.safeStops))
        {
            Drop(option, SICK_REASON);
            return;
        }
        if (!std::isfinite(option.xp) || !std::isfinite(option.copper) || !std::isfinite(option.itemWorth) ||
            !std::isfinite(option.expected) || !std::isfinite(option.minutes) || !std::isfinite(option.crowd) ||
            !Finite(risk) || !Finite(option.place))
        {
            Drop(option, "bad_input");
            return;
        }

        float const weighted = RawRisk(risk, _bot.groupSize) * _model.cautionWeight;
        if (weighted > RISK_REFUSE)
        {
            Drop(option, _model.weights.caution >= NOTICEABLE_UNIT ? "too_risky:careful" : "too_risky");
            return;
        }
        option.risk = 1.0f / (1.0f + weighted);
        if (weighted > 0.0f && std::abs(W().caution) >= NOTICEABLE_UNIT)
            option.traitNotes.emplace_back(W().caution > 0.0f ? "careful" : "daring");

        float const raw = std::max(option.xp, 0.0f) + std::max(option.copper, 0.0f) * _model.need.factor +
                          std::max(option.itemWorth, 0.0f) * _model.need.exchange + std::max(option.expected, 0.0f);
        option.value = raw * option.risk * std::clamp(option.crowd, 0.0f, 1.0f) * option.traitFactor;
        option.valuePerMinute = option.value / std::max(option.minutes, MIN_OPTION_MINUTES);
        // A pressing or blocking need ranks by its level and has no worth in experience (NQ.16)
        if (!std::isfinite(option.valuePerMinute) ||
            (option.value <= 0.0f && option.level < NeedLevel::Pressing && !GroupShare(option)))
        {
            Drop(option, option.value <= 0.0f ? "no_value" : "bad_input");
            return;
        }
        if (outside)
        {
            Drop(option, COMPANY_REASON);
            KeepOutside(std::move(option));
            return;
        }
        _options.push_back(std::move(option));
    }

    float BandRate() const { return BAND_XP_PER_MINUTE[_model.band]; }

    // A class quest a governed bot lacks (upkeep WU20a, §3.11): its tier is above the quest goal's (questing-4 QU37,
    // QT.36), so its figure counts among class quests only. The rank belongs to the chain's next place, from the take
    // to the hand-in (planner-6 PZ1a, PZ.1). The kept near route carries the class quests it serves (questing-3 QT5a
    // part D: an order expects the quest's take, or a held step's field or hand-in), its figure raised by their unlock
    // bonus over its minutes; a quest it does not serve is a lone trip to its next place, worth its colour's count and
    // bonus (in quests, questing-4 QU38) over the trip. A quest whose breadcrumb is in the log has no trip, and the
    // route that hands the breadcrumb in carries it (planner PN30; FillClassQuests). Sick bots drop both (Add)
    void AddClassQuests()
    {
        if (_situation.classBonus.empty())
            return;
        RoutePlan const* route = _routed ? _situation.route : nullptr;
        auto const takes = [this](std::uint32_t quest) { return RouteServes(quest); };
        Option* carrier = nullptr;  // the near route's option
        for (Option& option : _options)
            if (route && option.kind == GoalKind::Quest && option.targetType == TargetType::Route && option.target == 0)
                carrier = &option;
        float taken = 0.0f;
        for (auto const& [id, bonus] : _situation.classBonus)
            if (takes(id))
                taken += bonus;
        if (carrier && taken > 0.0f)
        {
            float const minutes = std::max(carrier->minutes, MIN_OPTION_MINUTES);
            carrier->bonus = taken / minutes;
            carrier->value += taken;
            carrier->valuePerMinute = carrier->value / minutes;
        }
        std::vector<std::uint32_t> camps;
        for (ClassTrip const& trip : _situation.classTrips)
        {
            // one trip per giver's camp; a held step's goal is its own
            if (takes(trip.quest) || (!trip.held && std::find(camps.begin(), camps.end(), trip.camp) != camps.end()))
                continue;
            if (!trip.held)
                camps.push_back(trip.camp);
            Option option;
            option.kind = GoalKind::Quest;
            option.target = trip.held ? trip.quest : trip.camp;
            option.targetType = trip.held ? TargetType::Step : TargetType::Camp;
            option.place = trip.place;
            option.minutes = std::max(trip.travelMinutes, MIN_OPTION_MINUTES);
            option.xp = trip.count + trip.bonus;  // quests: the class tier ranks a trip by rule (QU37)
            option.reason = ClassQuests::REASON_WORD;
            MarkOtherMap(option);
            std::size_t const before = _options.size();
            Add(std::move(option), {});
            if (_options.size() > before)
                _options.back().bonus = _options.back().valuePerMinute;  // a trip is all class quest
        }
    }

    // The kept near route takes the quest, works or hands in the held one, or hands in the breadcrumb that opens it
    bool RouteServes(std::uint32_t quest) const
    {
        RoutePlan const* route = _routed ? _situation.route : nullptr;
        auto const& crumbs = _situation.classCrumbs;
        bool const held = SlotOf(_bot, quest) != nullptr;
        auto const meets = [quest, held, &crumbs](QuestOrderNeed const& need)
        {
            if (need.quest == quest)
                return held == (need.objective != ORDER_TAKE);
            return need.objective == ORDER_HAND_IN &&
                   std::find(crumbs.begin(), crumbs.end(), std::make_pair(quest, need.quest)) != crumbs.end();
        };
        return route && std::any_of(route->orders.begin(), route->orders.end(), [&meets](QuestOrder const& order)
                                    { return std::any_of(order.expected.begin(), order.expected.end(), meets); });
    }

    // Profession coverage WPC45b (WPC.38, WPC.44): the skill path's quest, ready to be done: one lone trip to its next
    // place, ranked after a profession session and before the next quest order. None where the near route serves the
    // quest or a class quest's trip goes to the same camp, nor where the way takes longer than the quest is worth
    void AddCraftQuest()
    {
        if (!_situation.craftTrip || RouteServes(_situation.craftTrip->quest))
            return;
        ClassTrip const& trip = *_situation.craftTrip;
        Option option;
        option.kind = GoalKind::Quest;
        option.target = trip.held ? trip.quest : trip.camp;
        option.targetType = trip.held ? TargetType::Step : TargetType::Camp;
        option.place = trip.place;
        option.minutes = std::max(trip.travelMinutes, MIN_OPTION_MINUTES);
        option.xp = 1.0f;  // one quest: its place in the order ranks it, no other option shares it
        option.reason = CRAFT_QUEST_REASON;
        option.craftQuest = true;
        MarkOtherMap(option);
        if (std::any_of(_options.begin(), _options.end(),
                        [&option](Option const& other) { return SameTarget(other, option); }))
            return;
        if (trip.travelMinutes > _bot.craftMinutes)
        {
            Drop(option, "too_far");
            _ranked.craftTooFar = trip.quest;
            _ranked.craftFarMinutes = trip.travelMinutes;
            return;
        }
        Add(std::move(option), {});
    }

    // A place on another map says so in the option's reason (planning WN1b; delivery_other_map is the delivery's)
    void MarkOtherMap(Option& option) const
    {
        if (option.place.map != _bot.position.map)
            option.reason += OTHER_MAP_SUFFIX;
    }

    // The quest route as one option (questing WQ18a, WQ.43 point 4): its worth and its minutes; no risk of its own
    // and no crowd factor of its own: the route prices each field by the bot's share of it (NodeRoute::CrowdShare,
    // questing-4 QU23a). Kept, it owns the bot's map (_routed)
    void AddRoute()
    {
        RoutePlan const* route = _situation.route;
        if (!route)
            return;
        AddFarRoute(*route);
        if (route->orders.empty())
            return;
        QuestOrder const& first = route->orders.front();
        Option option;
        option.kind = GoalKind::Quest;
        option.targetType = TargetType::Route;
        // An order on a node has its point's height (questing-2 QS24c); one without a node has none: the bot's
        option.place = {first.mapId, first.x, first.y, first.node ? first.z : _bot.position.z};
        option.minutes = route->minutes;
        option.expected = route->worth;
        option.reason = ROUTE_REASON;
        // Questing-3 QT8: a sick bot's route of safe hand-ins and takes passes the sick gate (NR.4: no fight, the
        // safe area); any other route of a sick bot is dropped there
        option.peaceful = route->safeVisits;
        option.safeStops = route->safeVisits;
        std::size_t const before = _options.size();
        Add(std::move(option), RiskInput{});
        _routed = _options.size() > before;
    }

    // Dungeons WD5e (plan section 3.4): the asker's far choice of the quest goal, one option per dungeon the map thread
    // listed. Its reason of its own is its dungeon quests, counted as questing counts a quest (QU38), the first visit
    // adding to them and never making one: DungeonWish::AskerOption, which also refuses a dungeon outside the band, a
    // closed tier, an unoffered one, a lockout, no way, and a request assembly's memory blocks. Its
    // worth is in quests over the party's minutes, as the route's (RoutePlan::worth), so the two meet by their figure
    // inside Tier::Quest; never converted by the band's rate. None for a dead bot; a live purpose and the sick gate
    // drop it in Add (a dungeon fights: not peaceful), a test's noquest does not (no quest goal of its own). WD26: a
    // grouped bot only as its questing group's asker, from its group's plan (DungeonPartyOf), the quests its members
    // hold or can take (FillDungeons) and every member in the band
    void AddDungeons()
    {
        RouteParty const* const party = DungeonPartyOf(_bot, _situation);
        if ((_bot.groupSize && !party) || _situation.dead)
            return;
        DungeonWish::Tuning const tuning;
        for (DungeonCandidate const& candidate : _situation.dungeons)
        {
            if (party && (!DungeonWish::InBand(candidate.facts, party->minLevel) ||
                          !DungeonWish::InBand(candidate.facts, party->maxLevel)))
                continue;
            DungeonWish::Bot facts;
            facts.level = _bot.level;
            facts.lockedOut = false;  // a normal dungeon binds nobody beyond its run; heroic lockouts come with WD10
            facts.firstVisit = candidate.firstVisit;
            facts.strength = _bot.strength;
            facts.quests = candidate.quests;
            std::optional<DungeonWish::Option> const wish =
                DungeonWish::AskerOption(candidate.facts, facts, candidate.blocked, tuning);
            if (!wish)
                continue;
            Option option;
            option.kind = GoalKind::Dungeon;
            option.target = candidate.id;
            option.place = candidate.place;
            option.minutes = wish->minutes;
            option.expected = wish->worth;
            option.reason = DUNGEON_QUESTS_REASON;
            // WD5e-ii: the figures the request's decision:dungeon row carries (the goal keeps no `expected`)
            option.takes = DungeonWish::QuestCount(facts);
            option.units = wish->worth;
            Add(std::move(option), RiskInput{});
        }
    }

    // Questing-3 QT3a (QT.31): the far route whose move is worth the most per minute, an option of its own beside the
    // near route. Its target is its far node, so the replan's margin is the only rule between the two (IsCurrent);
    // its minutes are the content's and the trip as counted and its worth those minutes at the move's worth per
    // minute, so the option's worth per minute is the move's. None worth anything: no option. The near route owns the
    // bot's map (_routed), the far one nothing. QT5a (QT.46 b): the far route is picked by its worth times the
    // explorer's factor; the option's worth leaves that factor out
    void AddFarRoute(RoutePlan const& route)
    {
        RoutePlan const* best = _situation.noFar ? nullptr : BestFarRoute(route, _bot.race, _bot.level);
        if (!best)
            return;
        QuestOrder const& first = best->orders.front();
        Option option;
        option.kind = GoalKind::Quest;
        option.targetType = TargetType::Route;
        option.target = first.node;
        option.place = {first.mapId, first.x, first.y, first.z};
        option.minutes = std::max(best->move.contentMinutes + best->move.countedTrip, MIN_OPTION_MINUTES);
        option.expected = best->move.perMinute * option.minutes;
        option.reason = ROUTE_FAR_REASON;
        MarkOtherMap(option);
        Add(std::move(option), RiskInput{});
    }

    // A route option (AddRoute: the near one or the far one) stands
    bool HasRouteOption() const
    {
        return std::any_of(_options.begin(), _options.end(), [](Option const& option)
                           { return option.kind == GoalKind::Quest && option.targetType == TargetType::Route; });
    }

    static bool Fights(GatherNode const& node) { return GatherFights(node); }

    void AddSpots()
    {
        std::uint32_t const grey = GreyLevel(_bot.level);
        float const session = GRIND_MINUTES * Factor(W().drive, DRIVE_SESSION_SPAN);
        // LT1a: in its first zone a bot with a quest route takes it; a grind is its way on only without one
        bool const questFirst = FarTaste::InFirstZone(_bot.level) && HasRouteOption();
        for (GrindSpot const& spot : _situation.spots)
        {
            bool const greyMobs = spot.maxLevel <= grey;
            float const kills = std::max(spot.killsPerMinute, 0.0f) * session;
            Option option;
            option.kind = GoalKind::Grind;
            option.target = spot.id;
            if (questFirst)
            {
                ++_ranked.considered;
                Drop(option, FIRST_ZONE_REASON);
                continue;
            }
            option.place = spot.place;
            option.minutes = spot.travelMinutes + session;
            option.xp = greyMobs ? 0.0f : kills * spot.xpPerKill;
            option.copper = kills * spot.copperPerKill;
            option.crowd = CompetingCrowd(spot.competingBots);
            option.reason = greyMobs ? "grey_mobs" : "xp";
            ApplyCuriosity(option, spot.explored);
            float const midLevel = static_cast<float>(spot.minLevel + spot.maxLevel) / 2.0f;
            Add(std::move(option), {midLevel - static_cast<float>(_bot.level), spot.eliteShare,
                                    spot.deathsPerHour * session / WorldTravel::MINUTES_PER_HOUR, spot.enemyShare});
        }
    }

    Skill const* FindSkill(std::uint16_t id) const
    {
        for (Skill const& skill : _bot.skills)
            if (skill.id == id)
                return &skill;
        return nullptr;
    }

    // Questing-4 QU37 (Top 4): the kinds the bot's profession or interest names lead those without quest work
    bool OwnsGather() const
    {
        return std::any_of(GATHERING_SKILLS.begin(), GATHERING_SKILLS.end(),
                           [this](std::uint16_t id) { return FindSkill(id) != nullptr; });
    }

    bool FishingInterest() const
    {
        if (!_bot.traits)
            return false;
        std::uint8_t const fishing = static_cast<std::uint8_t>(TraitRules::Interest::Fishing) + 1;
        auto const& interests = _bot.traits->Interests;
        return std::find(interests.begin(), interests.end(), fishing) != interests.end();
    }

    bool OwnsFish() const { return FindSkill(FISHING_SKILL) || FishingInterest(); }

    // WPC29: the bot's interests name a profession's work (fishing, cooking, crafting): it takes sessions more often
    bool ProfessionInterest() const
    {
        if (!_bot.traits)
            return false;
        auto const& interests = _bot.traits->Interests;
        return std::any_of(interests.begin(), interests.end(),
                           [](std::uint8_t interest)
                           {
                               return interest == static_cast<std::uint8_t>(TraitRules::Interest::Fishing) + 1 ||
                                      interest == static_cast<std::uint8_t>(TraitRules::Interest::Cooking) + 1 ||
                                      interest == static_cast<std::uint8_t>(TraitRules::Interest::Crafting) + 1;
                           });
    }

    void AddNodes()
    {
        bool const own = !_situation.nodes.empty() && OwnsGather();
        for (GatherNode const& node : _situation.nodes)
        {
            Option option;
            option.kind = GoalKind::Gather;
            option.target = node.id;
            option.place = node.place;
            option.minutes = node.walkMinutes + node.gatherMinutes;
            option.gatherLine = node.skill;
            option.gatherZone = node.zone;
            // LT1a (the user's rule): in its first zone a bot farms no kills; a node of a learned skill stays
            if (FarTaste::InFirstZone(_bot.level) && Fights(node))
            {
                ++_ranked.considered;
                Drop(option, FIRST_ZONE_REASON);
                continue;
            }
            // A circuit of kills without a skin asks no skill (skill 0)
            Skill const* skill = node.skill ? FindSkill(node.skill) : nullptr;
            if (node.skill && (!skill || skill->value < node.required))
            {
                ++_ranked.considered;
                Drop(option, "no_skill");
                continue;
            }
            option.copper = node.copperWorth;
            option.itemWorth = node.itemWorth;
            option.xp = node.xpWorth;
            option.takes = node.takes;
            option.units = node.units;
            option.fightMinutes = node.fightMinutes;
            option.observed = node.observed;
            // Economy EC11 (NR.4): a sick bot's safe lap passes the sick gate; one that fights never does
            option.peaceful = node.safe && !Fights(node);
            option.safeStops = node.safe;
            // A circuit counts its skill points by the engine's colours; one node by the range above its requirement
            bool const skillUp = skill && skill->value < skill->max && node.skillPoints > 0.0f &&
                                 (!node.stops.empty() || skill->value < node.required + SKILLUP_RANGE);
            if (skillUp)
                option.expected = BandRate() * SKILLUP_MINUTES * node.skillPoints;
            option.crowd = CompetingCrowd(node.competingBots);
            option.reason = skillUp ? "skill_up" : "node";
            option.ownInterest = own;
            option.profession = skill && std::find(GATHERING_SKILLS.begin(), GATHERING_SKILLS.end(), node.skill) !=
                                             GATHERING_SKILLS.end();
            if (option.profession)  // WPC29: a lap a session may take; economy EC6a: a trip carries its zone
                _sessionCandidates.push_back({{SessionRules::SessionKind::Lap, node.skill, node.gatherMinutes,
                                               node.walkMinutes, skillUp ? node.skillPoints : 0.0f, true, node.zone},
                                              GoalKind::Gather,
                                              node.id});
            Apply(option, Factor(W().greed, GREED_GATHER_SPAN), W().greed, "greedy", "content");
            ApplyCuriosity(option, node.explored);
            Add(std::move(option), {node.levelsAbove, node.eliteShare, 0.0f, 0.0f});
        }
    }

    // A fishing trip (professions WR16b): the fish's worth, the casts' skill points and the interest's minutes of play.
    // Never a money goal: its executor is the trip, not a gather (the fill offers only waters that pay, FishRules.h)
    void AddWaters()
    {
        bool const own = !_situation.waters.empty() && OwnsFish();
        bool const fisher = !_situation.waters.empty() && FindSkill(FISHING_SKILL);
        for (GatherNode const& water : _situation.waters)
        {
            Option option;
            option.kind = GoalKind::Fish;
            option.ownInterest = own;
            option.profession = fisher;
            option.target = water.id;
            if (fisher)  // WPC29: a fishing trip a session may take
                _sessionCandidates.push_back({{SessionRules::SessionKind::Fish, FISHING_SKILL, water.gatherMinutes,
                                               water.walkMinutes, water.skillPoints, true},
                                              GoalKind::Fish,
                                              water.id});
            option.place = water.place;
            option.minutes = water.walkMinutes + water.gatherMinutes;
            // Economy EC11 (NR.4): fishing starts no fight; a spot in a sick bot's safe area passes the sick gate
            option.peaceful = water.safe;
            option.safeStops = water.safe;
            option.takes = water.takes;
            option.units = water.units;
            option.copper = water.copperWorth;
            option.itemWorth = water.itemWorth;
            option.expected = BandRate() * (SKILLUP_MINUTES * water.skillPoints + water.pleasureMinutes);
            option.crowd = CompetingCrowd(water.competingBots);
            float const money = option.copper * _model.need.factor;
            float const goods = option.itemWorth * _model.need.exchange;
            if (water.skillPoints > 0.0f && BandRate() * SKILLUP_MINUTES * water.skillPoints >= std::max(money, goods))
                option.reason = "skill_up";
            else if (water.pleasureMinutes > 0.0f && BandRate() * water.pleasureMinutes >= std::max(money, goods))
                option.reason = "interest";
            else
                option.reason = goods > money ? "use_soon" : "income";
            Apply(option, Factor(W().greed, GREED_GATHER_SPAN), W().greed, "greedy", "content");
            ApplyCuriosity(option, water.explored);
            Add(std::move(option), {water.levelsAbove, water.eliteShare, 0.0f, 0.0f});
        }
    }

    // An outdoor PvP area (outdoor-pvp-objectives WOP14): the wish's worth (ObjectiveWishRules.h) over the way and the
    // stay. Its quests count as questing counts them, everything else as minutes of play. The wish refuses an area
    // above the bot's level and one that killed it lately, so no risk is left to add
    void AddObjectives()
    {
        for (ObjectiveCandidate const& candidate : _situation.objectives)
        {
            Objectives::AreaRow const& row = Objectives::RowOf(candidate.area);
            Option option;
            option.kind = GoalKind::Objective;
            option.target = row.zone;
            option.place = candidate.place;
            Objectives::WishFacts const facts = ObjectiveFacts(_bot, candidate);
            Objectives::Wish const wish = Objectives::WishFor(row, facts);
            Objectives::Refusal const way = Objectives::WayRefusal(wish, candidate.walkMinutes);
            char const* const refused = wish.refusal != Objectives::Refusal::None ? Objectives::Word(wish.refusal)
                                        : _situation.fightsHeld                   ? NOFIGHT_REASON
                                        : way != Objectives::Refusal::None        ? Objectives::Word(way)
                                                                                  : nullptr;
            if (refused)
            {
                ++_ranked.considered;
                Drop(option, refused);
                continue;
            }
            option.reason = wish.reason;
            option.minutes = candidate.walkMinutes + wish.stayMinutes;
            option.expected = WorthOf(wish);
            option.forced = _situation.objectivesForced;
            // WOP22: it asks for a party first, at its side's camp
            if (Objectives::NeedsParty(row, facts))
            {
                option.slots = static_cast<std::uint8_t>(row.party - 1);
                option.workMinutes = wish.stayMinutes;
                option.minutes += _situation.eliteFillMinutes;
            }
            option.ownInterest = Objectives::OwnReason(wish, facts.traits, candidate.crowding > 0);
            option.crowd = CompetingCrowd(candidate.crowding);
            Add(std::move(option), {});
        }
    }

    float WorthOf(Objectives::Wish const& wish) const
    {
        return wish.quests > 0.0f ? wish.quests : BandRate() * wish.minutes;
    }

    // WOP22: what joining a party for an objective is worth: the bot's own wish for the area. Else its refusal's word
    float ObjectiveJoinWorth(JoinOffer const& offer, char const*& refused) const
    {
        for (ObjectiveCandidate const& candidate : _situation.objectives)
        {
            Objectives::AreaRow const& row = Objectives::RowOf(candidate.area);
            if (row.zone != offer.target)
                continue;
            Objectives::WishFacts facts = ObjectiveFacts(_bot, candidate);
            facts.partied = false;          // OfferRefusal has judged that
            facts.askedMinutesAgo.reset();  // it found no party of its own: all the better
            Objectives::Wish const wish = Objectives::WishFor(row, facts);
            if (wish.refusal != Objectives::Refusal::None)
                refused = Objectives::Word(wish.refusal);
            else if (_situation.fightsHeld)
                refused = NOFIGHT_REASON;
            else if (wish.quests <= 0.0f && !Objectives::OwnReason(wish, facts.traits, false))
                refused = Objectives::Word(Objectives::Refusal::Unwilling);
            return refused ? 0.0f : WorthOf(wish);
        }
        refused = Objectives::Word(Objectives::Refusal::Off);
        return 0.0f;
    }

    // WOP22b: the visit of a party that has gathered: every member of an objective's purpose at Ready gets it, forced
    // as AddOwnJoin's way to the meeting place is, and again after a death or a relog. Not right after an end of it
    void AddPartyVisit()
    {
        constexpr float AGAIN_MINUTES = 2.0f;
        constexpr float FAILED_MINUTES = 10.0f;  // a member that gave up does not go straight back to die again
        if (!_bot.purpose || _bot.purposeKind != PURPOSE_KIND_OBJECTIVE || _bot.purposeState != PURPOSE_READY ||
            Sick() || _situation.dead)
            return;
        for (ObjectiveCandidate const& candidate : _situation.objectives)
        {
            if (Objectives::RowOf(candidate.area).zone != _bot.purposeTarget)
                continue;
            if ((candidate.facts.leftMinutesAgo && *candidate.facts.leftMinutesAgo < AGAIN_MINUTES) ||
                (candidate.facts.failedMinutesAgo && *candidate.facts.failedMinutesAgo < FAILED_MINUTES))
                return;
            float const rate = BandRate();
            Option option;
            option.kind = GoalKind::Objective;
            option.target = _bot.purposeTarget;
            option.place = candidate.place;
            option.minutes = MIN_OPTION_MINUTES;
            option.reason = Objectives::REASON_PARTY;
            option.forced = true;
            option.expected = rate * option.minutes;
            option.value = option.expected;
            option.valuePerMinute = rate;
            ++_ranked.considered;
            _options.push_back(std::move(option));
            return;
        }
    }

    WorldTravel::SlotRates Rates() const { return BagRates(_situation.bags, _model.band); }

    // Selling at a vendor (WT2's trip rule) and repairing at the nearest repairer (the vendor when none is known):
    // worth the saved slot time or the avoided breakage. A known vendor costs its walk and the visit, as a bag offer
    // does: the band's average trip time already holds a walk and is no price for this one
    WorldTravel::ErrandPlace Here() const
    {
        return {_bot.position.map, _bot.position.x, _bot.position.y, _bot.position.z};
    }

    // NQ32 (NQ.18): the nearest service at hand (AtHand: within STOP_JOIN_YARDS) of a need wanted now, in the needs'
    // order: the repair, the stock, the training. The sale has its own branch (AddErrand)
    WorldTravel::WantedService const* ServiceAtHand(NeedLevel repairLevel, std::uint32_t unserved) const
    {
        auto const open = [unserved](ErrandPurpose purpose) { return !(unserved & PurposeBit(purpose)); };
        std::pair<WorldTravel::ErrandKind, bool> const wanted[] = {
            {WorldTravel::ErrandKind::Repair, open(ErrandPurpose::Repair) && repairLevel >= NeedLevel::Wanted},
            {WorldTravel::ErrandKind::Shop, open(ErrandPurpose::Stock) && _situation.stockWanted != 0},
            {WorldTravel::ErrandKind::Train, open(ErrandPurpose::Training) && _situation.trainingWanted}};
        WorldTravel::ErrandPlace const here = Here();
        for (auto const& [kind, need] : wanted)
        {
            if (!need)
                continue;
            WorldTravel::WantedService const* best = nullptr;
            float bestYards = WorldTravel::STOP_JOIN_YARDS;
            for (WorldTravel::WantedService const& service : _situation.wantedServices)
                if (float const yards = WorldTravel::Yards(here, service.Place);
                    service.Kind == kind && service.Entry && yards <= bestYards)
                {
                    best = &service;
                    bestYards = yards;
                }
            if (best)
                return best;
        }
        return nullptr;
    }

    // CN.87, CN.88: an errand option holds the trip that carries it out. Its minutes are the whole tour's (CN.90), its
    // vendor the one the trip visits: by the road the nearest may be out of reach, and the next one serves. False, and
    // the option dropped, when no trip serves its purpose or none could start here
    bool TakeTrip(Option& option)
    {
        option.needMinutes = option.minutes - VISIT_MINUTES;
        if (_situation.errandsHeld)
        {
            ++_ranked.considered;
            Drop(option, _situation.errandsHeld);
            return false;
        }
        if (!_tripFor)
            return true;
        TripOffer const offer = _tripFor(option);
        char const* refused = offer.refused;
        bool const bag = option.kind == GoalKind::BuyBag;
        if (!refused && offer.vendor && !bag)
        {
            if (option.errand == ErrandPurpose::BagsFull && offer.vendor != option.target &&
                !SaleWorth(offer.needMinutes))
                refused = "not_worth";
            else if (option.targetOnly && !AtHand(offer.needMinutes, _bot.runSpeed))
                refused = "too_far";
        }
        if (refused)
        {
            ++_ranked.considered;
            Drop(option, refused);
            return false;
        }
        option.trip = offer.trip;
        option.minutes = offer.minutes;
        option.needMinutes = offer.needMinutes;
        if (bag)
            option.place = offer.place;
        else if (offer.vendor)
            option.target = offer.vendor;
        if (option.errand == ErrandPurpose::BagsFull)
            option.SetErrand(option.errand, offer.needMinutes <= NEAR_VENDOR_MINUTES);
        return true;
    }

    // Whether the slots a sale frees pay the way to a vendor: one at hand its walk and visit, a farther one a trip
    bool SaleWorth(float walkMinutes) const
    {
        Bags const& bags = _situation.bags;
        WorldTravel::SlotRates const rates = Rates();
        if (AtHand(walkMinutes, _bot.runSpeed))
            return bags.sellableSlots && BagsSaved(rates) > WorldTravel::DetourCost(rates, walkMinutes, false);
        WorldTravel::TripInput in;
        in.Rates = rates;
        in.FreeSlots = _bot.bagFree;
        in.SellableSlots = bags.sellableSlots;
        in.WalkMinutes = walkMinutes;
        in.MinutesToNextStop = bags.minutesToNextStop;
        return WorldTravel::TripWorthIt(in);
    }

    static std::uint32_t PurposeBit(ErrandPurpose purpose) { return 1u << static_cast<std::uint32_t>(purpose); }

    // One errand option at most, named by its first purpose. A purpose no trip serves leaves the others theirs
    void AddErrand()
    {
        std::uint32_t unserved = 0;
        for (Option option = ErrandFor(unserved); !option.reason.empty(); option = ErrandFor(unserved))
        {
            if (TakeTrip(option))
            {
                Add(std::move(option), {});
                return;
            }
            unserved |= PurposeBit(option.errand);
        }
        if (!Sick())
            return;
        // The level a sick bot's stone errand answers (AddSickHearthErrand): bags with nothing to sell ask no trip
        NeedLevel const repair =
            UpkeepNeeds::RepairLevel(_bot.brokenItems, _bot.lowestDurabilityPercent, _bot.repairCheapest, _bot.money);
        NeedLevel const sale =
            _situation.bags.sellableSlots ? ErrandBagsLevel(_bot, _situation.bags, W()) : NeedLevel::None;
        AddSickHearthErrand(std::max(repair, sale), Rates());
    }

    // The errand of the bot's needs but for the `unserved` purposes (PurposeBit); none: no reason
    Option ErrandFor(std::uint32_t unserved)
    {
        auto const open = [unserved](ErrandPurpose purpose) { return !(unserved & PurposeBit(purpose)); };
        Bags const& bags = _situation.bags;
        // A sick bot (NR3, NR.4) walks only to the vendors, the repairer and the station in the safe area it stands in
        // (their `safe`); with no errand from those it goes by the hearthstone (AddSickHearthErrand)
        bool const sick = Sick();
        auto const known = [sick](Vendor const& vendor)
        { return vendor.walkMinutes >= 0.0f && std::isfinite(vendor.walkMinutes) && (!sick || vendor.safe); };
        Vendor const& repairer = known(bags.repairer) ? bags.repairer : bags.vendor;
        // NQ29: a repair makes a trip of its own from pressing; a wanted one rides on a trip made anyway (the errand
        // trip's join offer, WorldTravel::ProvideRepair)
        NeedLevel const repairLevel =
            UpkeepNeeds::RepairLevel(_bot.brokenItems, _bot.lowestDurabilityPercent, _bot.repairCheapest, _bot.money);
        bool const repair = open(ErrandPurpose::Repair) && known(repairer) && repairer.repairs &&
                            repairLevel >= NeedLevel::Pressing &&
                            repairer.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES;
        // The craft queue counts only when the errand rules would take its station stop: its worth in copper above the
        // round trip of a trip of its own (WorldTravel::RoundTripCost, the most PlanTrip prices it by; WR14b run 2: a
        // chosen craft errand whose stop the errand plan then refused as detour_not_worth)
        WorldTravel::SlotRates const rates = Rates();
        CraftQueue const& queue = _situation.stationCraft;
        bool const craft = open(ErrandPurpose::Craft) && queue.worth > 0.0f && queue.walkMinutes >= 0.0f &&
                           queue.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES && _model.need.exchange > 0.0f &&
                           queue.worth / _model.need.exchange > WorldTravel::RoundTripCost(rates, queue.walkMinutes) &&
                           (!sick || queue.safe);
        // Economy EC42 (EC.12): a lagging line's town run opens its trip by the same rule, its worth (EC15a's
        // CraftTownOf) above the round trip to the farthest stop it needs; it takes the station queue's place (the
        // queued craft is the run's fallback, ProvideCraft's Held). Not for a sick bot (the fill gives it none)
        CraftRun const& run = _situation.craftRun;
        bool const townRun = open(ErrandPurpose::Craft) && !sick && run.worthCopper > 0.0f && run.walkMinutes >= 0.0f &&
                             run.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES && _model.need.exchange > 0.0f &&
                             run.worthCopper > WorldTravel::RoundTripCost(rates, run.walkMinutes);
        NeedLevel const bagsLevel = ErrandBagsLevel(_bot, bags, W());
        // NR14 (NR.14): the stops of their own upkeep makes due, in the needs' fixed order (training, riding, the pet),
        // then a death knight's rune (KD4b), and the guild master's;
        // the first known one names the trip when nothing above does, the trip takes the others as any trip does. The
        // tame fights: a sick bot or one under a test's nofight is not offered it (NR.4)
        OwnStop const* const owns[] = {&_situation.training, &_situation.riding, &_situation.pet, &_situation.rune,
                                       &_situation.guildMaster};
        ErrandPurpose const ownPurposes[] = {ErrandPurpose::Training, ErrandPurpose::Riding, ErrandPurpose::Pet,
                                             ErrandPurpose::Rune, ErrandPurpose::Charter};
        std::size_t first = std::size(owns);
        std::uint32_t ownDue = 0;
        bool strengthStop = false;  // the trip takes the visit Choose named (SG6): it is the strength option
        for (std::size_t i = 0; i < std::size(owns); ++i)
        {
            OwnStop const& stop = *owns[i];
            if (!stop.due || !open(ownPurposes[i]))
                continue;
            if (owns[i] == &_situation.pet && (sick || _situation.fightsHeld))
            {
                if (unserved)  // said already
                    continue;
                ++_ranked.considered;
                _ranked.dropped.push_back({GoalKind::Errand, stop.target, sick ? SICK_REASON : NOFIGHT_REASON});
                continue;
            }
            if (stop.walkMinutes < 0.0f || !std::isfinite(stop.walkMinutes) || (sick && !stop.safe))
                continue;
            std::uint32_t const price = owns[i] == &_situation.guildMaster ? _situation.guildMasterCopper : 0;
            if (price && (_bot.money < price || _bot.money - price < _situation.bagKept))
                continue;
            ++ownDue;
            first = std::min(first, i);
            strengthStop = strengthStop || StrengthStop(i);
        }
        // NQ32 (NQ.18): a wanted need whose service stands at hand rides on the stop the bot makes anyway: an errand at
        // the level wanted, picked up at an order's end and never ending one (ReplanDecision). The sale is the branch
        // below (its slots pay the stop); a sick bot's stops are its safe ones above
        WorldTravel::WantedService const* const atHand = sick ? nullptr : ServiceAtHand(repairLevel, unserved);
        // Guilds WGU4e: what a guildmate waits for, by the errand rules' own worth: a trip of its own to a near mailbox
        // or vault, taken at an order's end (wanted, never pressing: an order lasts days)
        std::pair<float, ErrandPurpose> const favours[] = {{_situation.favours.orderMail, ErrandPurpose::OrderMail},
                                                           {_situation.favours.guildBank, ErrandPurpose::GuildBank}};
        auto const owed = [sick, &rates, &open](std::pair<float, ErrandPurpose> const& favour)
        {
            return !sick && open(favour.second) && favour.first >= 0.0f &&
                   favour.first <= WorldTravel::ERRAND_MAX_WALK_MINUTES &&
                   WorldTravel::FavourWorth(rates) > WorldTravel::RoundTripCost(rates, favour.first);
        };
        bool const favour = std::any_of(std::begin(favours), std::end(favours), owed);
        Option option;
        if (!known(bags.vendor) && !repair && !craft && !townRun && !ownDue && !atHand && !favour)
            return option;

        option.strength = strengthStop;
        option.kind = GoalKind::Errand;
        option.target = bags.vendor.id;
        option.minutes = bags.vendor.walkMinutes + VISIT_MINUTES;
        // The trip starts no fight while the bot is sick (WorldTravel::KeepSickErrands leaves the tame out) and its
        // stops are the safe vendors above
        option.peaceful = true;
        option.safeStops = true;
        // NQ29 (NQ8, NQ.10): wanted bags ride on a stop at hand, a vendor within the join distance, where the slots
        // its sale frees (BagsSaved, the slot price) pay its walk and visit, as the errand trip prices such a stop.
        // Full bags press: a vendor farther opens a trip of its own (TripWorthIt). Wanted bags and a far vendor make no
        // option: a wanted need wins no checkpoint
        bool const vendorAtHand = known(bags.vendor) && AtHand(bags.vendor.walkMinutes, _bot.runSpeed);
        if (open(ErrandPurpose::BagsFull) && known(bags.vendor) &&
            (bagsLevel >= NeedLevel::Pressing || (vendorAtHand && bagsLevel >= NeedLevel::Wanted)))
        {
            if (SaleWorth(bags.vendor.walkMinutes))
            {
                option.targetOnly = bagsLevel < NeedLevel::Pressing;
                option.expected += BagsSaved(rates) * _model.need.exchange;
                option.level = bagsLevel;
                option.SetErrand(ErrandPurpose::BagsFull, bags.vendor.walkMinutes <= NEAR_VENDOR_MINUTES);
                if (std::abs(W().orderliness) >= NOTICEABLE_UNIT)
                    option.traitNotes.emplace_back(W().orderliness > 0.0f ? "orderly" : "untidy");
            }
        }
        if (repair)
        {
            option.level = std::max(option.level, repairLevel);
            if (option.reason.empty())
            {
                option.SetErrand(ErrandPurpose::Repair);
                option.price = _bot.repairCheapest ? _bot.repairCheapest : _bot.repairCost;
                option.target = repairer.id;
                option.minutes = repairer.walkMinutes + VISIT_MINUTES;
            }
        }
        // A lagging line's town run (economy EC42): its worth in value units; a trip of its own names no vendor, the
        // errand entry plans the run's stops (CraftTownOf there too)
        bool const craftHeld = _situation.questingOnly && (ownDue || atHand);
        if (townRun && !craftHeld)
        {
            option.expected += run.worthCopper * _model.need.exchange;
            if (option.reason.empty())
            {
                option.SetErrand(ErrandPurpose::Craft);
                option.target = 0;
                option.minutes = run.walkMinutes + VISIT_MINUTES;
            }
        }
        // The craft queue (professions WR14b): its net worth; a trip of its own names no vendor, the errand entry plans
        // the station stop (the craft errand's own detour rule)
        else if (craft && !craftHeld)
        {
            option.expected += queue.worth;
            if (option.reason.empty())
            {
                option.SetErrand(ErrandPurpose::Craft);
                option.target = 0;
                option.minutes = queue.walkMinutes + VISIT_MINUTES + queue.minutes;
            }
        }
        // A stop of its own presses as a repair does: upkeep's rule said it is worth the trip, it ranks first
        if (ownDue)
        {
            option.level = std::max(option.level, NeedLevel::Pressing);
            if (option.reason.empty())
            {
                OwnStop const& stop = *owns[first];
                option.SetErrand(ownPurposes[first]);
                option.target = stop.target;
                option.place = stop.place;
                option.trainerEntry = stop.entry;
                option.minutes = stop.walkMinutes + VISIT_MINUTES;
                option.peaceful = owns[first] != &_situation.pet;
            }
        }
        // The wanted need at hand names the errand when nothing above does; the trip takes the others its stop serves
        // (ErrandRules JOIN_WORTH), the vendor visit repairs from wanted and buys the stock
        if (atHand && option.reason.empty())
        {
            option.level = std::max(option.level, NeedLevel::Wanted);
            option.targetOnly = true;
            // It ranks by its level (Tier::Need); its worth is the errand rules' for a need that joins a stop
            // (JOIN_WORTH), no price in experience (NQ.16)
            option.expected = std::max(option.expected, WorldTravel::JOIN_WORTH * _model.need.exchange);
            option.target = atHand->Entry;
            option.minutes =
                WorldTravel::WalkMinutes(WorldTravel::Yards(Here(), atHand->Place), _bot.runSpeed) + VISIT_MINUTES;
            if (atHand->Kind == WorldTravel::ErrandKind::Repair)
            {
                option.SetErrand(ErrandPurpose::Repair);
                option.price = _bot.repairCheapest ? _bot.repairCheapest : _bot.repairCost;
            }
            else if (atHand->Kind == WorldTravel::ErrandKind::Shop)
                option.SetErrand(ErrandPurpose::Stock);
            else
            {
                option.SetErrand(ErrandPurpose::Training);
                if (_situation.lesson.trainer)  // the due lesson's target: one key in the book of failures
                    option.target = _situation.lesson.trainer;
                option.trainerEntry = atHand->Entry;
                option.place = {atHand->Place.MapId, atHand->Place.X, atHand->Place.Y, atHand->Place.Z};
            }
        }
        // It names no stop: the errand entry plans the mailbox or the vault as on any trip
        for (std::pair<float, ErrandPurpose> const& each : favours)
        {
            if (!owed(each))
                continue;
            option.level = std::max(option.level, NeedLevel::Wanted);
            option.expected += WorldTravel::FavourWorth(rates) * _model.need.exchange;
            if (option.reason.empty())
            {
                option.SetErrand(each.second);
                option.target = 0;
                option.minutes = each.first + VISIT_MINUTES;
            }
        }
        return option;
    }

    // Strength SG7 (PLAN 3.4): the buy trip Choose named, an errand of its own with one stop, the nearest auctioneer of
    // the bot's side (StartGoalTrip), its way the choice's. Its tier ranks it;
    // worth the band's rate, a value without a provider (NQ30). Not for a sick bot: its walks keep to the safe area
    // it stands in
    void AddStrengthBuy()
    {
        if (!_ranked.strength || _ranked.strength->choice.remedy != Strength::Remedy::Buy || Sick())
            return;

        Option option;
        option.strength = true;
        option.kind = GoalKind::Errand;
        option.target = 0;
        option.SetErrand(ErrandPurpose::StrengthGear);
        option.minutes = _ranked.strength->choice.minutes + VISIT_MINUTES;
        option.peaceful = true;
        if (!TakeTrip(option))
            return;
        option.expected = BandRate() * option.minutes;
        Add(std::move(option), {});
    }

    // Dungeons-2 WE9 (WE.6, plan 3.6): the dungeon Choose named for gear far behind, the candidate of the job's figure
    // (FillStrengthDungeon), asked through the request entry the quest reason uses with the reason `gear`. Its worth is
    // the joiner's gear part (DungeonWish::GearOption, no loot worth), its minutes the party's. A lone bot's alone:
    // none with a live purpose (a questing one too) or in a group, dead or sick. The rule is checked again here, so a
    // figure that no longer holds (blocked, outside Eligible) makes no option
    void AddStrengthDungeon()
    {
        if (!_ranked.strength || _ranked.strength->choice.remedy != Strength::Remedy::Dungeon || Sick() ||
            _situation.dead || _bot.purpose || _bot.groupSize)
            return;

        std::uint32_t const id = _situation.strength.dungeonId;
        auto const candidate = std::find_if(_situation.dungeons.begin(), _situation.dungeons.end(),
                                            [id](DungeonCandidate const& listed) { return listed.id == id; });
        if (candidate == _situation.dungeons.end())
            return;

        DungeonWish::Tuning const tuning;
        DungeonWish::Bot facts;
        facts.level = _bot.level;
        facts.lockedOut = false;  // as AddDungeons
        facts.firstVisit = candidate->firstVisit;
        facts.strength = _bot.strength;
        std::optional<DungeonWish::Option> const wish =
            DungeonWish::GearOption(candidate->facts, facts, candidate->blocked, tuning);
        if (!wish)
            return;

        Option option;
        option.strength = true;
        option.kind = GoalKind::Dungeon;
        option.target = candidate->id;
        option.place = candidate->place;
        option.minutes = wish->minutes;
        option.expected = wish->worth;
        option.reason = DUNGEON_GEAR_REASON;
        // The figures the request's decision:dungeon row carries: the worth in units, no quests
        option.takes = 0.0f;
        option.units = wish->worth;
        Add(std::move(option), RiskInput{});
    }

    // Strength SG8 (PLAN 3.6, SG.9): the earning Choose named, a Money goal on the circuit around the bot with the
    // most copper per lap (Situation::earn), its target the circuit's first stop. Its minutes are the most it may run,
    // one and a half bounds (Strength::EndOf ends it first; the overrun rule twice that); its tier ranks it, worth the
    // band's rate (NQ30). None without a circuit (the choice row says no_circuit) or for a sick bot
    void AddStrengthEarn()
    {
        if (!_ranked.strength || _ranked.strength->choice.remedy != Strength::Remedy::Earn || Sick() ||
            !_situation.earn || _situation.earn->stops.empty())
            return;

        GatherNode const& circuit = *_situation.earn;
        Option option;
        option.strength = true;
        option.kind = GoalKind::Money;
        option.targetType = TargetType::Node;
        option.target = circuit.id;
        // Planner-4 PW7 (LT1a): a first-zone bot is offered no farming for money, as AddSpots and AddNodes drop theirs
        if (FarTaste::InFirstZone(_bot.level))
        {
            ++_ranked.considered;
            Drop(option, FIRST_ZONE_REASON);
            return;
        }
        option.place = circuit.place;
        option.reason = STRENGTH_EARN_REASON;
        option.minutes = static_cast<float>(Strength::EARN_SHORT_BOUNDS) * _ranked.strength->choice.bound;
        option.expected = BandRate() * option.minutes;
        Add(std::move(option), {circuit.levelsAbove, circuit.eliteShare, 0.0f, 0.0f});
    }

    // The worth of the bag slots a vendor stop frees until the bot passes a vendor anyway, in copper
    float BagsSaved(WorldTravel::SlotRates const& rates) const
    {
        Bags const& bags = _situation.bags;
        return WorldTravel::SlotsWorthPerHour(rates, _bot.bagFree, bags.sellableSlots) * bags.minutesToNextStop /
               WorldTravel::MINUTES_PER_HOUR;
    }

    // NR3 (NR.4): a sick bot with no errand in reach takes the one safe way to one, its hearthstone, when the stone is
    // ready and the repair or the bags press (SickStoneWord; a home's town is safe, NQ.6); its errand then runs at the
    // inn, planned there from the new place, and carries the level that sent it. Else no option, the bot rests at a
    // clear point. Never a walk to the nearest safe area
    void AddSickHearthErrand(NeedLevel level, WorldTravel::SlotRates const& rates)
    {
        if (SickStoneWord(_bot, W()) != SICK_STONE_OFFERED)
            return;
        Option option;
        option.kind = GoalKind::Errand;
        option.place = _bot.hearth;
        option.minutes = HEARTH_CAST_MINUTES + VISIT_MINUTES;
        option.expected = BagsSaved(rates) * _model.need.exchange;
        option.level = level;
        option.SetErrand(ErrandPurpose::SickHearth);
        option.peaceful = true;
        option.safeStops = true;
        Add(std::move(option), {});
    }

    // Planner-4 PW1 (PW.1): at the no-option bound the bot goes home by its stone, a forced errand to its bind (the
    // inn's quest givers, a place the route search knows), worth the band's rate over its minutes (a value without a
    // provider) and left to no group (LeftToGroup). Not while the stone cools or the bot stands at its bind
    // (BoundStoneWord). Its cast and rest are the sick hearth's
    void AddBoundHearthErrand()
    {
        if (!_situation.bound || BoundStoneWord(_bot) != SICK_STONE_OFFERED)
            return;
        Option option;
        option.kind = GoalKind::Errand;
        option.place = _bot.hearth;
        option.minutes = HEARTH_CAST_MINUTES + VISIT_MINUTES;
        option.expected = BandRate() * option.minutes;
        option.forced = true;
        option.SetErrand(ErrandPurpose::BoundHearth);
        option.peaceful = true;
        option.safeStops = true;
        Add(std::move(option), {});
    }

    // A bag bought by WT2's rule: price within its worth to the bot (AH.5: the slots' time worth at its need factor, as
    // the auction's bag line) and the budget after what the stop keeps back (bagKept); the price is paid either way
    void AddBagOffers()
    {
        if (_situation.bagOffers.empty())
            return;

        WorldTravel::SlotRates const rates = Rates();
        std::uint32_t const horizon = WorldTravel::DEFAULT_SLOT_BANDS[_model.band].BagHorizonHours;
        std::vector<BagOffer> const& offers = _situation.bagOffers;
        for (std::size_t i = 0; i < offers.size(); ++i)
        {
            // One option a bag: its nearest seller's, and the trip goes to the first the road reaches
            BagOffer const& offer = offers[i];
            auto const same = [&offer](BagOffer const& other) { return other.item == offer.item; };
            if (std::any_of(offers.begin(), offers.begin() + static_cast<std::ptrdiff_t>(i), same))
                continue;
            Option option;
            option.kind = GoalKind::BuyBag;
            option.target = offer.item;
            option.place = offer.place;
            for (BagOffer const& seller : offers)
                if (same(seller))
                    option.bagSellers.push_back(seller.vendor);
            option.price = offer.price;
            option.minutes = offer.walkMinutes + VISIT_MINUTES;
            std::uint32_t const worth = AuctionRules::BagCeiling(
                WorldTravel::BagWorth(rates, _bot.bagFree, offer.slots, offer.replacedSlots, horizon), 0,
                {_model.need.exchange, _model.need.factor});
            WorldTravel::BagBuyInput in;
            in.Price = offer.price;
            in.Worth = worth;
            in.Gold = _bot.money;
            in.Reserve = _situation.bagKept;  // the stop's own amount, so no trip is offered that the stop refuses
            in.BudgetPercent = _situation.bagBudgetPercent;
            if (!WorldTravel::ShouldBuyBag(in))
            {
                ++_ranked.considered;
                Drop(option, worth < offer.price ? "bag_not_worth_price" : "bag_over_budget");
                continue;
            }
            // Buying now gains the slots until the next vendor stop, where the bot could buy it anyway
            float const saved = WorldTravel::SlotsWorthPerHour(rates, _bot.bagFree, offer.slots - offer.replacedSlots) *
                                _situation.bags.minutesToNextStop / WorldTravel::MINUTES_PER_HOUR;
            option.expected = saved * _model.need.exchange;
            option.SetErrand(ErrandPurpose::Bag);
            // Planner-8 PQ7 (PQ.1): a bag makes no trip while the kept route starts with work in the bot's own area
            if (_routed && _situation.route->ownArea)
            {
                ++_ranked.considered;
                Drop(option, "bag_after_own_area");
                continue;
            }
            if (!TakeTrip(option))
                continue;
            Add(std::move(option), {});
        }
    }

    // A sick bot rests at a clear point until the sickness ends (upkeep §3.5, NR3): the one recover walks it to
    // (Snapshot::sickRest), else where it stands. Added last: with no option the sick gate passed it is forced, so it
    // ranks above everything, a bridge goal too. With one (NR.4: an errand, the bind, the stone in) it is the plan's
    // fallback and ranks below them. A wait in a safe area, not a rest with a price: it has no worth (NQ.16)
    void AddSickRest()
    {
        Option option;
        option.kind = GoalKind::SickWait;
        option.place = _bot.sickRest.value_or(_bot.position);
        option.minutes = std::max(static_cast<float>(_bot.sickMs) / MINUTE_MS, REST_MINUTES);
        option.forced = _options.empty();
        option.fallback = !option.forced;
        option.reason = SICK_REASON;
        ++_ranked.considered;
        _options.push_back(std::move(option));
    }

    // Assembly's offers (groups and guilds WS12c, plan section 3.6): a Join option per offer the bot may take, at the
    // meeting place, its minutes the way there and the wait, its worth the kind's provider's. The tier Offer ranks it
    // after the forced and the due options and before every other goal; the worth per minute orders only the offers
    // among themselves. SettleOffers takes them out of the ranking. A test's joins makes each a forced option at the
    // band's rate (a value without a provider). Every offer gets its answer (Ranked::offerAnswers)
    void AddOffers()
    {
        for (JoinOffer const& offer : _situation.offers)
        {
            OfferAnswer answer;
            answer.asker = offer.asker;
            answer.serial = offer.serial;
            answer.kind = offer.kind;
            answer.target = offer.target;
            Option option;
            option.kind = GoalKind::Join;
            option.target = offer.asker;
            option.place = offer.place;
            option.minutes = offer.walkMinutes + std::max(offer.waitMinutes, 0.0f) + std::max(offer.workMinutes, 0.0f);
            option.reason = OFFER_REASON;
            if (char const* const refusal = OfferRefusal(offer, _bot, _situation))
                answer.reason = refusal;
            else if (!std::isfinite(offer.walkMinutes) || offer.walkMinutes < 0.0f || !std::isfinite(option.minutes))
                answer.reason = "no_way";
            else if (_situation.joinsForced)
            {
                float const rate = BandRate();
                option.forced = true;
                option.reason = FORCED_OFFER_REASON;
                option.expected = rate * std::max(option.minutes, MIN_OPTION_MINUTES);
                option.value = option.expected;
                option.valuePerMinute = rate;
                answer.worth = option.value;
                ++_ranked.considered;
                _options.push_back(std::move(option));
            }
            else
            {
                OfferWorth const provider = offer.kind < OFFER_KINDS ? OfferWorths()[offer.kind] : nullptr;
                char const* refused = nullptr;
                // An objective's reads the bot's own candidates, which no provider sees
                answer.worth = offer.kind == PURPOSE_KIND_OBJECTIVE ? ObjectiveJoinWorth(offer, refused)
                               : provider                           ? provider(offer, _bot, answer.reasons)
                                                                    : 0.0f;
                if (refused)
                {
                    answer.reason = refused;
                    _ranked.offerAnswers.push_back(std::move(answer));
                    continue;
                }
                option.expected = answer.worth;
                std::size_t const before = _options.size();
                Add(std::move(option), {});
                if (_options.size() == before)
                    answer.reason = _ranked.dropped.back().reason;
            }
            _ranked.offerAnswers.push_back(std::move(answer));
        }
    }

    // Groups and guilds WS3a (plan 3.9 point 8): an EliteQuest option per elite offer, its target the quest, its
    // worth the quest's over its work and the expected fill time, its slots the missing members. WS20b (WS.80): at the
    // offer's place, the target's node, with the way there in its minutes (plan 3.6: the way to the meeting place)
    void AddEliteQuests()
    {
        for (EliteOffer const& offer : _situation.eliteOffers)
        {
            if (!offer.slots)
                continue;
            Option option;
            option.kind = GoalKind::EliteQuest;
            option.target = offer.quest;
            option.place = offer.place;
            option.minutes =
                std::max(offer.walkMinutes + offer.workMinutes + _situation.eliteFillMinutes, MIN_OPTION_MINUTES);
            option.expected = offer.worth;
            option.slots = offer.slots;
            option.bandLevel = offer.level;
            option.workMinutes = offer.workMinutes;
            option.reason = "elite_quest";
            Add(std::move(option), {});
        }
    }

    // The way to its own purpose's meeting place (groups and guilds WS12d, plan section 3.6): a bot whose live purpose
    // gathers, the asker and every member, gets one forced Join, its target the asker, so a reset, a relog or a restart
    // sends it there again with one rule. The asker alone gets it before that for the step city (WS12e), to the capital
    // the job picked. Not while sick (the sick rest comes first) or dead. Worth the band's rate, a value without a
    // provider; forced, so its minutes rank nothing
    void AddOwnJoin()
    {
        if (!_bot.purpose || !_bot.purposeAsker || Sick() || _situation.dead)
            return;
        bool const gathering = _bot.purposeState == PURPOSE_GATHERING;
        if (!gathering && (_bot.purposeState != PURPOSE_ASSEMBLING || !_bot.purposeAsked || !_situation.city))
            return;
        Place const place = gathering ? _bot.purposePlace : *_situation.city;
        if (!Finite(place))
            return;

        float const rate = BandRate();
        Option option;
        option.kind = GoalKind::Join;
        option.target = _bot.purposeAsker;
        option.place = place;
        option.minutes = MIN_OPTION_MINUTES;
        option.reason = gathering ? GATHERING_REASON : "city";
        option.forced = true;
        option.expected = rate * option.minutes;
        option.value = option.expected;
        option.valuePerMinute = rate;
        ++_ranked.considered;
        _options.push_back(std::move(option));
    }

    // Guilds WGU3b (plan 3.5): the guild's meeting, its minutes the time until the wait there ends (the way lies in
    // it). Worth the band's rate, as a value of its own would not decide anything: its tier does
    void AddGuildMeet()
    {
        GuildMeeting const& meeting = _situation.meeting;
        if (!meeting.guild)
            return;

        GuildRules::AttendFacts facts;
        facts.meeting = {meeting.start, meeting.end};
        facts.now = meeting.now;
        facts.walkMinutes = meeting.walkMinutes;
        facts.setOut = meeting.setOut;
        facts.dead = _situation.dead;
        facts.sick = Sick();
        facts.purpose = _bot.purpose;
        facts.grouped = _bot.groupSize > 0;
        facts.instance = meeting.instance;
        if (_bot.traits)
        {
            facts.sociability = TraitRules::Unit(*_bot.traits, TraitRules::Trait::Sociability);
            facts.loyalty = TraitRules::Unit(*_bot.traits, TraitRules::Trait::Loyalty);
        }
        GuildRules::Attendance const attendance = GuildRules::JudgeAttendance(facts);
        if (attendance == GuildRules::Attendance::Silent)
            return;

        MeetingAnswer answer{meeting.guild, meeting.start, std::string(GuildRules::AttendanceWord(attendance)),
                             meeting.walkMinutes};
        if (attendance == GuildRules::Attendance::Comes)
        {
            Option option;
            option.kind = GoalKind::GuildMeet;
            option.target = meeting.guild;
            option.place = meeting.place;
            option.minutes = std::max(
                static_cast<float>(meeting.start + GuildRules::MEETING_WAIT - meeting.now) / 60.0f, MIN_OPTION_MINUTES);
            option.expected = BandRate() * option.minutes;
            option.reason = GUILD_MEETING_REASON;
            std::size_t const before = _options.size();
            Add(std::move(option), {});
            if (_options.size() == before)
                answer.word = _ranked.dropped.back().reason;
        }
        _ranked.meetingAnswer = std::move(answer);
    }

    // Needs-and-errands-4 NQ1 (NQ.1, plan 3.2): a bind is a side task of a town visit, never a trip of its own. The
    // map thread lists the inns of the town the bot stands in once it did something there (an errand's stop, a
    // hand-in, a take); the bot binds at the best rated (then nearest) when its home is far (BindIsFar, from the bot
    // and from the inn: Inn::usual), the inn is rated HOME_RATING_MIN at least and higher than the home. No price and
    // no stay: a forced stop with a nominal value (Add drops a value of 0; NQ29: no need, so no level), so it breaks
    // into any goal but a pressing errand (none is made beside one) and waits for a running interlude and for an
    // order with little work left (ReplanDecision). Its zone's level is not asked: a capital has no level bracket.
    // Reason `capital` where only the capital's floor makes it qualify, else `home`
    void AddHearth()
    {
        if (!_bot.hasHearthstone || _situation.inns.empty())
            return;

        bool const sameMap = _bot.hearth.map == _bot.position.map;
        float const bindYards = std::hypot(_bot.hearth.x - _bot.position.x, _bot.hearth.y - _bot.position.y);
        if (!std::isfinite(bindYards) || !WorldTravel::BindIsFar(sameMap, bindYards))
            return;
        if (std::any_of(_options.begin(), _options.end(),
                        [](Option const& option) { return option.level >= NeedLevel::Pressing; }))
            return;

        Inn const* best = nullptr;
        for (Inn const& inn : _situation.inns)
        {
            if (inn.usual || !std::isfinite(inn.yards) || inn.rating < HOME_RATING_MIN ||
                inn.rating <= _situation.homeRating)
                continue;
            if (!best || inn.rating > best->rating || (inn.rating == best->rating && inn.yards < best->yards))
                best = &inn;
        }
        if (!best)
            return;
        Inn const& inn = *best;
        constexpr std::uint32_t RATING_ROW_MAX = std::numeric_limits<std::uint16_t>::max();
        Option option;
        option.kind = GoalKind::Hearth;
        option.target = inn.id;
        option.place = inn.place;
        option.minutes = WorldTravel::WalkMinutes(inn.yards, _model.runSpeed);
        option.expected = static_cast<float>(inn.rating);
        option.forced = true;
        option.reason = inn.capital && inn.quests < HOME_RATING_MIN ? "capital" : "home";
        option.innRating = static_cast<std::uint16_t>(std::min<std::uint32_t>(inn.rating, RATING_ROW_MAX));
        option.homeRating = static_cast<std::uint16_t>(std::min<std::uint32_t>(_situation.homeRating, RATING_ROW_MAX));
        // The walk to the inn and the bind start no fight; a sick bot takes it only for an inn in its safe area
        option.peaceful = true;
        option.safeStops = inn.safe;
        Add(std::move(option), {});
    }

    Ranked Finish()
    {
        std::sort(_options.begin(), _options.end(), RankBefore);
        // Questing-4 QU37c: the best trip of the bot's profession, kept beside the first ones for a checkpoint's draw;
        // WOP14: an objective it has a reason of its own for is such a trip too
        auto const trip =
            std::find_if(_options.begin(), _options.end(), [](Option const& option)
                         { return option.profession || (option.kind == GoalKind::Objective && option.ownInterest); });
        if (trip != _options.end())
        {
            _ranked.variation = *trip;
            _ranked.variationChance = VariationChance(static_cast<std::uint32_t>(_bot.bot),
                                                      trip->kind == GoalKind::Fish && FishingInterest());
        }
        std::size_t kept = 0;  // offers take no room: SettleOffers removes them
        for (Option& option : _options)
        {
            if (kept >= RANK_KEEP)
                break;
            bool const seen = std::any_of(_ranked.options.begin(), _ranked.options.end(),
                                          [&option](Option const& kept) { return SameTarget(kept, option); });
            if (seen)
                continue;
            kept += IsOfferJoin(option) ? 0 : 1;
            _ranked.options.push_back(std::move(option));
        }
        // While sick the only rest is the sickness rest (AddSickRest): any other best option passed the sick gate
        _ranked.sickGoal = Sick() && !_ranked.options.empty() && _ranked.options.front().kind != GoalKind::SickWait;
        // GR15 (plan 3.3): the first-ranked outside option is the member's wish when it ranks before every kept one. A
        // sick member's one outside option is its stone (GC5), which its forced rest would else rank before
        if (_outside && (_ranked.options.empty() || Sick() || RankBefore(*_outside, _ranked.options.front())))
            _ranked.wish = std::move(_outside);
        _ranked.ok = true;
        return std::move(_ranked);
    }

    Snapshot const& _bot;
    Situation const& _situation;
    Model const _model;
    TripFor const _tripFor;  // none: a selftest's options without trips
    Ranked _ranked;
    std::vector<Option> _options;
    std::optional<Option> _outside;  // GR15: the first-ranked option the company gate dropped
    bool _routed{false};             // the route's option is kept (AddRoute)
    // WPC29: the laps and fishing trips the profession options offer, for ChooseSession
    struct SessionCandidate
    {
        SessionRules::Candidate candidate;
        GoalKind kind{GoalKind::None};
        std::uint32_t target{0};
    };
    std::vector<SessionCandidate> _sessionCandidates;
};

// The ranked options for the bot. Pure and deterministic: the same input gives the same list, in any input order
inline Ranked Rank(Snapshot const& bot, Situation const& situation, TripFor tripFor = {})
{
    return GoalBuilder(bot, situation, std::move(tripFor)).Run();
}

struct GoalPlan
{
    Ranked ranked;
    std::vector<std::pair<std::uint32_t, float>> classBonus;  // the class quests with the unlock bonus (WU20a)
    std::vector<ClassQuests::Due> classFailed;  // failed doable class quests: the map thread completes them (WU21a)
    std::uint32_t craftNoWay{0};                // WPC45b: Situation::craftNoWay, for the path's next bills
    RoutePlan route;                            // the quest route (questing WQ18a)
    std::uint32_t onlyQuest{0};                 // CN.74: Situation::onlyQuest, the one quest its route holds; 0: any
    // The circuits of the gather goals the plan may start (professions WR13b): each ranked gather option's and the
    // variation's, whose target is the first stop
    struct GatherCircuit
    {
        std::vector<std::uint32_t> stops;  // in walk order
        std::uint32_t herbStops{0};
        std::uint32_t laps{1};
    };
    std::vector<GatherCircuit> gatherCircuits;
    GatherCircuit const* CircuitOf(std::uint32_t target) const
    {
        auto const it = std::find_if(gatherCircuits.begin(), gatherCircuits.end(),
                                     [target](GatherCircuit const& one) { return one.stops.front() == target; });
        return it != gatherCircuits.end() ? &*it : nullptr;
    }
    // Strength SG8: the earning's circuit (Situation::earn), its stops in walk order (walked until the earning ends)
    std::vector<std::uint32_t> earnStops;
    std::uint32_t gatherRefusedItem{0};  // Situation::gatherRefusedItem: the map thread's skip row (WR20c)
    float gatherRefusedLevels{0.0f};
    std::uint32_t gatherBagsFull{0};                // Situation::gatherBagsFull: the map thread's skip row (WPC9)
    std::uint32_t gatherUnarmed{0};                 // Situation::gatherUnarmed: the map thread's skip row (WPC10)
    SessionOffer sessionOffer{SessionOffer::None};  // Situation::sessionOffer: a replaced session's end row (EC57)
    RouteGaps routeGaps;                            // the candidates the plan's goals left out for want of a route
    // NR14: the own stops the plan found due, whose spawns the next snapshot seeks (Planner FillOwnStopsSeen): the
    // trainers for due class training or riding, the mount vendors for due riding. A wanted list its snapshot skipped
    // (ownStopsSkipped) left the due stop without a walk: the map thread asks for the next plan at once
    bool trainersWanted{false};
    bool mountVendorsWanted{false};
    bool ownStopsSkipped{false};
    // NQ32: the wanted stock and training the plan found (Situation::stockWanted, trainingWanted), whose places the
    // next snapshot seeks for Situation::wantedServices: the needs list is the job's, the places the map thread's
    StockMask stockWanted{0};
    bool trainingWanted{false};
    // Planner-9 PR2: the plan's lesson (Situation::lesson), whose trainers the next snapshot lists as places; with the
    // riding rank's trainer the book's key of a lesson at a group's service stop (GoalApply::ServiceErrand)
    UpkeepNeeds::Lesson lesson;
    std::uint32_t ridingTrainer{0};
    std::uint32_t runeSpell{0};  // the due rune: its errand's key in the book of failures
    // PQ15: the due class training and riding apart (trainersWanted joins them), for the group's board (CarryDues)
    bool trainingDue{false};
    bool ridingDue{false};
    // NQ32: the repair's level the plan's snapshot found (UpkeepNeeds::RepairLevel), whose rise the map thread writes
    // at the plan that first finds it (the trigger's look every LOOK_MS came after a repair picked up at hand)
    NeedLevel repairLevel{NeedLevel::None};
    // Strength SG7: asked at a checkpoint whose choice no plan had made (Situation::strengthAsked), even when the parts
    // could not be read; deciding it spends the checkpoint's strength flag (GoalApply::SpendStrength)
    bool strengthAsked{false};
    // Profession coverage WPC29: asked at a checkpoint whose session no plan had chosen (Situation::sessionAsked);
    // deciding it spends the checkpoint's session flag (GoalApply::SpendSession)
    bool sessionAsked{false};
};

// PQ15: what the bot's last plan (null: none; planMs its snapshot's time) found due or wanted, as its group's board
// reads it: the snapshot carries none of it, the job finds it after the board is written. A lesson or riding skill
// taken since that snapshot (trainedMs, riddenMs; 0: none) is done
inline void CarryDues(GoalPlan const* plan, std::uint32_t planMs, std::uint32_t trainedMs, std::uint32_t riddenMs,
                      Situation& situation)
{
    if (!plan)
        return;
    auto const since = [planMs](std::uint32_t takenMs)
    { return takenMs && static_cast<std::int32_t>(takenMs - planMs) >= 0; };
    bool const trained = since(trainedMs);
    situation.training.due = plan->trainingDue && !trained;
    situation.trainingWanted = plan->trainingWanted && !trained;
    situation.riding.due = plan->ridingDue && !since(riddenMs);
    situation.stockWanted = plan->stockWanted;
}

// The next places of a class quest (planner-6 PZ1a), as trips without a way yet. Not in the log: its indexed givers in
// a camp. Held: the usable areas of its open objectives (QuestFields::Needs' reading), or the usable enders of a
// complete step, on the bot's map first and near before far, so few searches find the nearest. `missing`: a place is
// not known (no giver or ender, an open objective without an area)
inline std::vector<ClassTrip> ClassPlaces(Snapshot const& bot, QuestIndex const& quests, QuestRecord const& record,
                                          bool& missing)
{
    missing = false;
    std::vector<ClassTrip> places;
    auto const add = [&places, &record](bool held, std::uint32_t camp, auto const& at)
    { places.push_back({record.id, held, camp, {at.mapId, at.x, at.y, at.z}, 0.0f, 0.0f, 0.0f}); };
    QuestSlot const* slot = SlotOf(bot, record.id);
    if (!slot)
    {
        for (std::uint32_t const index : record.givers)
            if (quests.places[index].camp != NO_CAMP)
                add(false, quests.places[index].camp, quests.places[index]);
        missing = places.empty();
        return places;
    }
    if (slot->state & QuestPlan::SLOT_COMPLETE)
    {
        for (std::uint32_t const index : record.enders)
            if (EnderUsable(quests.places[index], bot.team))
                add(true, quests.places[index].camp, quests.places[index]);
        missing = places.empty();
    }
    else
        for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(record); ++at)
        {
            QuestObjective const& objective = QuestExec::ObjectiveAt(record, at);
            if (!QuestFields::Detail::Worked(record, at) || !QuestFields::Detail::LeftOf(objective, *slot) ||
                QuestFields::Detail::Waits(record, objective, *slot))
                continue;
            std::size_t const before = places.size();
            for (AreaPoint const& area : objective.areas)
                if (AreaUsable(area, bot.team,
                               [&bot](std::uint16_t id, std::uint16_t rank) { return HasSkill(bot, id, rank); }))
                    add(true, NO_CAMP, area);
            missing = missing || places.size() == before;
        }
    auto const yards = [&bot](ClassTrip const& trip)
    {
        return trip.place.map == bot.position.map
                   ? std::hypot(trip.place.x - bot.position.x, trip.place.y - bot.position.y)
                   : std::numeric_limits<float>::max();
    };
    std::stable_sort(places.begin(), places.end(),
                     [&yards](ClassTrip const& a, ClassTrip const& b) { return yards(a) < yards(b); });
    return places;
}

// The ways a held step's places are priced by before the nearest of them is taken: a step has up to a dozen areas, and
// the searches are the whole job's (PlannerRouteCost.h)
constexpr std::uint32_t CLASS_STEP_WAYS = 3;

// The way to the next place of a class quest (upkeep WU39, planner-6 PZ1a) or the path's quest (WPC45b): Yes with the
// trip to the nearest one the travel cost reaches (straight walking on the bot's map without one), No when every search
// found no way (TRAVEL_NO_ROUTE). Unknown when no such place is known (an item starts the quest, an open objective
// without an area), when a search was cut short (TRAVEL_CAPPED), when it says nothing about the way (TRAVEL_UNSURE:
// stuck marks, an instance) or, with no travel cost (the graph not ready), the place is on another map: no verdict, so
// the quest is not failed, and granted, for missing data
inline ClassQuests::Route ClassQuestRoute(Snapshot const& bot, RouteContext const& context, Model const& model,
                                          std::uint32_t quest, RouteCaller caller, RouteGaps& gaps,
                                          std::optional<ClassTrip>& best)
{
    best.reset();
    QuestRecord const* record = context.quests ? context.quests->Find(quest) : nullptr;
    if (!record)
        return ClassQuests::Route::Unknown;
    float const count =
        record->Counts() ? Take::ColourShare(Take::ColourOf(*record, bot.level, bot.craftQuest)) : 0.0f;  // QU38
    bool unknown = false;
    std::vector<ClassTrip> const places = ClassPlaces(bot, *context.quests, *record, unknown);
    std::uint32_t ways = 0;
    for (ClassTrip const& next : places)
    {
        if (next.held && ways >= CLASS_STEP_WAYS)
            break;
        Place const& place = next.place;
        float minutes = 0.0f;
        if (context.travel)
        {
            float const seconds = context.travel(bot.position, place);
            if (!std::isfinite(seconds) || seconds < 0.0f)
            {
                gaps.Note(caller, seconds);
                unknown = unknown || !std::isfinite(seconds) || seconds != TRAVEL_NO_ROUTE;
                continue;
            }
            minutes = seconds / SECONDS_PER_MINUTE;
        }
        else if (place.map == bot.position.map)
            minutes = WorldTravel::WalkMinutes(std::hypot(place.x - bot.position.x, place.y - bot.position.y),
                                               model.runSpeed);
        else
        {
            unknown = true;
            continue;
        }
        ++ways;
        if (!best || minutes < best->travelMinutes)
        {
            best = next;
            best->travelMinutes = minutes;
            best->count = count;
        }
    }
    if (best)
        return ClassQuests::Route::Yes;
    return unknown ? ClassQuests::Route::Unknown : ClassQuests::Route::No;
}

// Whether the route may give a held quest a stop: the route's own filters (QuestFields::Needs), less the quests given
// up, set aside, away or waiting for company. A trip for one it leaves out would end at a place where the bot has no
// order
inline bool RouteWorks(Snapshot const& bot, QuestIndex const& quests, Situation const& situation, QuestSlot const& slot)
{
    if (Take::Holds(situation.setAsideQuests, slot.quest) || Take::Holds(situation.awayQuests, slot.quest) ||
        WaitsForCompany(situation, slot.quest, bot.groupSize))
        return false;
    QuestFields::Pricing pricing;
    pricing.level = bot.level;
    pricing.craftQuest = bot.craftQuest;
    // WS3a: the bot's own fight strength, as its route's listing reads it (GoalRoute::ListingOf)
    pricing.party = EliteQuest::LoneParty(bot.worthHundredths, bot.level);
    return !QuestFields::Needs(quests, {&slot, 1}, bot.team, pricing, bot.groupSize, situation.givenUpQuests).empty();
}

// The class quests of a governed bot (upkeep WU20a, §3.11): the unlock bonus on the route's values and a lone trip
// per bonus quest to its nearest reachable next place (planner-6 PZ1a: the giver, a held step's open field or hand-in)
inline void FillClassQuests(Snapshot const& bot, RouteContext& context, Model const& model, Situation& situation)
{
    situation.classBonus.clear();
    situation.classTrips.clear();
    situation.classCrumbs.clear();
    situation.classFailed.clear();
    if (!situation.governed || !context.quests)
        return;
    QuestIndex const& quests = *context.quests;
    ClassQuests::BotFacts facts;
    facts.cls = bot.cls;
    facts.race = bot.race;
    facts.level = bot.level;
    facts.governed = true;
    facts.rewarded = bot.rewardedQuests;
    if (!std::is_sorted(facts.rewarded.begin(), facts.rewarded.end()))
        std::sort(facts.rewarded.begin(), facts.rewarded.end());
    facts.givenUp = situation.givenUpQuests;
    facts.knownSpells = situation.knownClassQuestSpells;
    for (QuestSlot const& slot : bot.quests)
    {
        // PN30: the core refuses a quest while its breadcrumb is held (Player::SatisfyQuestBreadcrumb)
        QuestRecord const* record = quests.Find(slot.quest);
        if (record && record->breadcrumbFor)
            situation.classCrumbs.emplace_back(record->breadcrumbFor, slot.quest);
    }

    auto const teaches = [&situation](std::uint32_t spell)
    { return std::binary_search(situation.trainerTaught.begin(), situation.trainerTaught.end(), spell); };
    std::vector<ClassTrip> trips;
    std::vector<std::pair<std::uint32_t, ClassQuests::Route>> asked;  // one search per quest for both rules
    auto const route = [&](std::uint32_t quest)
    {
        for (auto const& [id, known] : asked)
            if (id == quest)
                return known;
        std::optional<ClassTrip> best;
        ClassQuests::Route const answer =
            ClassQuestRoute(bot, context, model, quest, RouteCaller::ClassQuest, situation.routeGaps, best);
        // A take whose giver is gone waits as such a step does: no trip, and no failure of the class quest
        if (best && (best->held ? RouteWorks(bot, quests, situation, *SlotOf(bot, quest))
                                : !Take::Holds(situation.awayQuests, quest)))
            trips.push_back(*best);
        asked.emplace_back(quest, answer);
        return answer;
    };
    situation.classBonus = ClassQuests::Bonuses(quests.classRows, facts, teaches, route);
    // Failed (given up twice, or no way to the next place): the job only names them, the map thread completes them
    // (WU21a)
    situation.classFailed = ClassQuests::DueQuests(quests.classRows, facts, ClassQuests::When::Check, teaches, route);
    for (ClassTrip& trip : trips)
        for (auto const& [quest, bonus] : situation.classBonus)
            if (quest == trip.quest)
                trip.bonus = bonus;
    std::sort(trips.begin(), trips.end(), [](ClassTrip const& a, ClassTrip const& b) { return a.quest < b.quest; });
    trips.erase(std::unique(trips.begin(), trips.end(),
                            [](ClassTrip const& a, ClassTrip const& b) { return a.quest == b.quest; }),
                trips.end());
    auto const barred = [&situation](ClassTrip const& trip)
    {
        // the breadcrumb bars the take only
        return trip.bonus <= 0.0f ||
               (!trip.held && std::any_of(situation.classCrumbs.begin(), situation.classCrumbs.end(),
                                          [&trip](auto const& crumb) { return crumb.first == trip.quest; }));
    };
    trips.erase(std::remove_if(trips.begin(), trips.end(), barred), trips.end());
    situation.classTrips = std::move(trips);
    context.unlockBonus = situation.classBonus;
}

// Profession coverage WPC45b: the trip to the next place of the skill path's quest (Snapshot::craftQuest), for a quest
// the bot may take now (Take::May) or one in its log that the route may give a stop; and the quest itself where every
// place is known and no way leads to one
inline void FillCraftQuest(Snapshot const& bot, RouteContext const& context, Model const& model, Situation& situation)
{
    situation.craftTrip.reset();
    situation.craftNoWay = 0;
    QuestRecord const* record = bot.craftQuest && context.quests ? context.quests->Find(bot.craftQuest) : nullptr;
    if (!record)
        return;
    if (QuestSlot const* slot = SlotOf(bot, bot.craftQuest))
    {
        if (!RouteWorks(bot, *context.quests, situation, *slot))
            return;
    }
    else
    {
        Take::Facts const facts{.race = bot.race,
                                .level = bot.level,
                                .party = EliteQuest::LoneParty(bot.worthHundredths, bot.level),
                                .rewarded = bot.rewardedQuests,
                                .inLog = {},
                                .givenUp = situation.givenUpQuests,
                                .takeable = bot.takeable,
                                .supplied = bot.supplied,
                                .craftQuest = bot.craftQuest};
        if (Take::May(*record, facts) || Take::Holds(situation.awayQuests, bot.craftQuest))
            return;
    }
    if (ClassQuestRoute(bot, context, model, bot.craftQuest, RouteCaller::CraftQuest, situation.routeGaps,
                        situation.craftTrip) == ClassQuests::Route::No)
        situation.craftNoWay = bot.craftQuest;
}

// NQ1 (plan 3.2): the home rating of a place: the quests of the bot's log that call it back there (QuestFields::
// QuestsNear within INN_BIND_FAR_YARDS, the index's own tests of what the bot can use), at least HOME_RATING_MIN in
// one of its own side's capitals. Pure over the immutable index and the snapshot
inline std::uint32_t HomeRating(QuestIndex const& index, Snapshot const& bot, std::span<std::uint32_t const> givenUp,
                                Place const& place, bool capital, std::uint32_t* quests = nullptr)
{
    auto const hasSkill = [&bot](std::uint16_t id, std::uint16_t rank) { return HasSkill(bot, id, rank); };
    std::uint32_t const calling =
        QuestFields::QuestsNear(index, bot.quests, bot.team, bot.level, bot.craftQuest, bot.groupSize,
                                EliteQuest::LoneParty(bot.worthHundredths, bot.level), givenUp, place,
                                WorldTravel::INN_BIND_FAR_YARDS, hasSkill);
    if (quests)
        *quests = calling;
    return capital ? std::max(calling, HOME_RATING_MIN) : calling;
}

// NQ1: rates the town's inns and the present home the same way (the job, before Rank)
inline void RateInns(QuestIndex const& index, Snapshot const& bot, Situation& situation)
{
    situation.homeRating =
        HomeRating(index, bot, situation.givenUpQuests, situation.homeInn.value_or(bot.hearth), situation.homeCapital);
    for (Inn& inn : situation.inns)
        inn.rating = HomeRating(index, bot, situation.givenUpQuests, inn.place, inn.capital, &inn.quests);
}

// The way to each offer's meeting place (groups and guilds WS12c), for the offers whose way is not measured yet (NaN:
// the service leaves it to the job): the travel cost, else straight yards at the run speed on the bot's map. No way
// (no route, past the job's searches, another map without a cost) stays negative: the offer is declined no_way
// The way to a place in minutes by the job's travel cost, else straight yards at the run speed on the bot's map; no
// way: -1
inline float WayMinutes(Snapshot const& bot, RouteContext const& context, float runSpeed, Place const& place)
{
    if (context.travel)
    {
        float const seconds = context.travel(bot.position, place);
        return std::isfinite(seconds) && seconds >= 0.0f ? seconds / SECONDS_PER_MINUTE : -1.0f;
    }
    if (place.map == bot.position.map)
        return WorldTravel::WalkMinutes(std::hypot(place.x - bot.position.x, place.y - bot.position.y), runSpeed);
    return -1.0f;
}

inline void FillOfferWays(Snapshot const& bot, RouteContext const& context, float runSpeed, Situation& situation)
{
    for (JoinOffer& offer : situation.offers)
        if (std::isnan(offer.walkMinutes))
            offer.walkMinutes = WayMinutes(bot, context, runSpeed, offer.place);
}

// WOP14: the way to each area the bot wishes for; the refused ones ask no search
inline void FillObjectiveWays(Snapshot const& bot, RouteContext const& context, float runSpeed, Situation& situation)
{
    for (ObjectiveCandidate& candidate : situation.objectives)
        if (std::isnan(candidate.walkMinutes) &&
            Objectives::WhyNot(Objectives::RowOf(candidate.area), ObjectiveFacts(bot, candidate)) ==
                Objectives::Refusal::None)
            candidate.walkMinutes = WayMinutes(bot, context, runSpeed, candidate.place);
}

// Dungeons-2 WE9 (WE.6): the bot may ask for a dungeon for its gear: at a checkpoint with the parts read, gear far
// behind, alive, alone and without a purpose (a questing group's asker asks for its quests)
inline bool GearDungeonAsked(Snapshot const& bot, Situation const& situation)
{
    return situation.strengthAsked && situation.strength.read && !situation.dead && !bot.purpose && !bot.groupSize &&
           Strength::LevelOf(Strength::Part::Gear, bot.strength) == Strength::PartLevel::FarBehind;
}

// Dungeons-2 WE9 (WE.6, plan 3.6): gear's dungeon figure for Choose (ChoiceOf) and AddStrengthDungeon, from the walks
// FillDungeons searched: the candidate DungeonWish::GearOption makes an option for (in band, tier open, offered, a
// way, not blocked by assembly's memory), the soonest the party finishes, ties the lowest id.
// None leaves no dungeon eligible. The job's: the walk is its search, so the map thread fills nothing
inline void FillStrengthDungeon(Snapshot const& bot, Situation& situation)
{
    StrengthInputs& in = situation.strength;
    in.dungeonOk = false;
    in.dungeonId = 0;
    in.dungeonMinutes = std::numeric_limits<float>::infinity();
    if (!GearDungeonAsked(bot, situation))
        return;

    DungeonWish::Tuning const tuning;
    DungeonWish::Bot facts;
    facts.level = bot.level;
    facts.strength = bot.strength;
    for (DungeonCandidate const& candidate : situation.dungeons)
    {
        std::optional<DungeonWish::Option> const wish =
            DungeonWish::GearOption(candidate.facts, facts, candidate.blocked, tuning);
        if (!wish)
            continue;
        if (in.dungeonOk &&
            (wish->minutes > in.dungeonMinutes || (wish->minutes == in.dungeonMinutes && candidate.id > in.dungeonId)))
            continue;
        in.dungeonOk = true;
        in.dungeonId = candidate.id;
        in.dungeonMinutes = wish->minutes;
    }
}

// Dungeons WD5e: each candidate's dungeon quests from the job's quest index (the joiner's collection,
// DungeonWish::QuestsOn), then the walk to its meeting place, as an offer's, only for one with a quest and no block:
// the other candidates ask no search. Dungeons-2 WE9: for a bot asking for its gear (GearDungeonAsked) also one
// without a quest; then gear's figure (FillStrengthDungeon). A harness hands in candidates with both filled
inline void FillDungeons(Snapshot const& bot, RouteContext const& context, float runSpeed, Situation& situation)
{
    // Dungeons WD26: a grouped asker's quests are its group's (its plan's); without that plan it asks nothing, so no
    // walk is searched
    RouteParty const* const party = DungeonPartyOf(bot, situation);
    if (bot.groupSize && !party)
        return;
    bool const gearAsked = GearDungeonAsked(bot, situation);
    for (DungeonCandidate& candidate : situation.dungeons)
    {
        if (candidate.quests.empty() && context.quests)
            candidate.quests = party ? DungeonWish::QuestsOn(*context.quests, party->dungeonQuests, candidate.facts.map)
                                     : DungeonWish::QuestsOn(*context.quests, bot, candidate.facts.map);
        if (std::isnan(candidate.facts.walkMinutes) && !candidate.blocked && (!candidate.quests.empty() || gearAsked))
            candidate.facts.walkMinutes = WayMinutes(bot, context, runSpeed, candidate.place);
    }
    FillStrengthDungeon(bot, situation);
}

// Planner-7 PX2b (PX.2): an answer is no start. The offer's Join that leads the ranking is the plan's take, every other
// one is declined outranked, and all of them leave the ranking: its first option is what the bot does meanwhile. Only
// the seat, its party's own Join to the meeting place (AddOwnJoin), ends what runs
inline void SettleOffers(Ranked& ranked)
{
    if (!ranked.options.empty() && IsOfferJoin(ranked.options.front()))
        ranked.take = ranked.options.front();
    for (OfferAnswer& answer : ranked.offerAnswers)
        if (answer.reason.empty() && !(ranked.take && ranked.take->target == answer.asker))
            answer.reason = "outranked";
    std::erase_if(ranked.options, IsOfferJoin);
}

// Why the bot declines a settled offer; empty: it takes it. A bot that could not come is busy: an earlier take is open
// (its step still runs), it is asking for a party of its own, or a goal from outside holds it
inline std::string_view DeclineWord(OfferAnswer const& answer, bool busy)
{
    if (!answer.reason.empty())
        return answer.reason;
    return busy ? "busy" : "";
}

// Planner-7 PX2b: the bot has its seat and the party gathers: the way to the meeting place leads the plan
inline bool GatheringLeads(Ranked const& ranked)
{
    return !ranked.options.empty() && ranked.options.front().kind == GoalKind::Join &&
           ranked.options.front().reason == GATHERING_REASON;
}

// The option a trip and an errand's walk end for (GoalApply::YieldAtPlan): the way to its party's meeting place, or the
// guild's meeting (guilds WGU3b), which does not end itself (meets: its status runs)
inline bool AwaitedLeads(Ranked const& ranked, bool meets)
{
    return GatheringLeads(ranked) ||
           (!meets && !ranked.options.empty() && ranked.options.front().kind == GoalKind::GuildMeet);
}

// The asker's capital for the step city (WS12e): the nearest of its side's spots by the travel cost, else straight
// yards at the run speed on its map; none reachable leaves it empty
inline void FillCityWay(Snapshot const& bot, RouteContext const& context, float runSpeed, Situation& situation)
{
    std::vector<float> seconds;
    for (Place const& city : bot.cities)
    {
        if (context.travel)
            seconds.push_back(context.travel(bot.position, city));
        else if (city.map == bot.position.map)
            seconds.push_back(
                WorldTravel::WalkMinutes(std::hypot(city.x - bot.position.x, city.y - bot.position.y), runSpeed) *
                SECONDS_PER_MINUTE);
        else
            seconds.push_back(-1.0f);
    }
    if (std::optional<std::size_t> const nearest = AssemblyRules::NearestCity(seconds))
        situation.city = bot.cities[*nearest];
}

// Groups and guilds WS20b (WS.80, one memory): the quests assembly's published memory refuses an asker at `now`: of
// its elite blocks (quest, until; AssemblyMgr::Inbox::EliteBlocksOf) those whose end is after now, sorted, each once
inline std::vector<std::uint32_t> EliteAskedOf(std::span<std::pair<std::uint32_t, std::uint32_t> const> blocks,
                                               std::uint32_t now)
{
    std::vector<std::uint32_t> asked;
    for (auto const& [quest, until] : blocks)
        if (until > now)
            asked.push_back(quest);
    std::sort(asked.begin(), asked.end());
    asked.erase(std::unique(asked.begin(), asked.end()), asked.end());
    return asked;
}

// Planner 9 PR8: the elite goal's start asks the memory again. A plan made before a failure was published can
// still hold the quest, and the desk would refuse its ask only after the walk to the ask's place
inline bool EliteAskBlocked(std::span<std::pair<std::uint32_t, std::uint32_t> const> blocks, std::uint32_t quest,
                            std::uint32_t now)
{
    std::vector<std::uint32_t> const asked = EliteAskedOf(blocks, now);
    return std::binary_search(asked.begin(), asked.end(), quest);
}

// The live job's elite offers (WS3b): the route's, for a bot that may ask, less the ones assembly's memory refuses. A
// questing group's asker reads only its group's plan (`groupPlan`: the board's share the job planned with), priced by
// the party's strength; its own route, built before the group's plan is out, prices the bot alone and asks too many
inline void CopyEliteOffers(Snapshot const& bot, RoutePlan const& route, Situation& situation, bool groupPlan)
{
    if (!situation.eliteLive || !AsksElite(bot) || (bot.groupSize && !groupPlan))
        return;
    for (EliteOffer const& offer : route.eliteOffers)
        if (!std::binary_search(situation.eliteAsked.begin(), situation.eliteAsked.end(), offer.quest))
            situation.eliteOffers.push_back(offer);
}

// The planner job: every goal with the bot's own weights. The ways are asked near before far, so the job's search
// cap (PlannerRouteCost.h) cuts the farthest first: the class quests' next places, the path's quest's, then the route
inline GoalPlan PlanGoals(Snapshot const& bot, RouteContext context, Situation situation,
                          RouteBuild const& buildRoute = {}, TripBuild const& buildTrip = {})
{
    GoalPlan plan;
    Model const model = Prepare(bot, situation);
    // First, so the job's search cap never takes the asker's only way (WS12e)
    FillCityWay(bot, context, model.runSpeed, situation);
    FillClassQuests(bot, context, model, situation);
    FillCraftQuest(bot, context, model, situation);
    plan.craftNoWay = situation.craftNoWay;
    plan.classBonus = situation.classBonus;
    plan.classFailed = situation.classFailed;
    context.weights = RouteWeightsFor(model);
    // The route's searches are the job's first after the class quests' (whose bonus prices it)
    bool const groupPlan = situation.route != nullptr;
    plan.onlyQuest = situation.onlyQuest;
    // CN.78: a group's plan is no route of one quest, so a bot told to do one has no route while a group plans for it
    if (groupPlan && !situation.onlyQuest)
        plan.route = *situation.route;
    else if (!groupPlan && buildRoute)
        plan.route = buildRoute(bot, context, model, situation);
    situation.route = &plan.route;
    CopyEliteOffers(bot, plan.route, situation, groupPlan);
    if (context.quests && !situation.inns.empty())
        RateInns(*context.quests, bot, situation);
    FillOfferWays(bot, context, model.runSpeed, situation);
    FillDungeons(bot, context, model.runSpeed, situation);
    FillObjectiveWays(bot, context, model.runSpeed, situation);
    plan.routeGaps = situation.routeGaps;
    plan.ranked = Rank(
        bot, situation,
        buildTrip ? TripFor([&buildTrip, &plan](Goal const& goal) { return buildTrip(goal, plan.route); }) : TripFor{});
    SettleOffers(plan.ranked);
    // The circuit of every gather goal the plan may start: the ranked ones and the variation
    auto const offered = [&plan](std::uint32_t target)
    {
        auto const is = [target](Option const& option)
        { return option.kind == GoalKind::Gather && option.target == target; };
        return std::any_of(plan.ranked.options.begin(), plan.ranked.options.end(), is) ||
               (plan.ranked.variation && is(*plan.ranked.variation));
    };
    for (GatherNode const& node : situation.nodes)
        if (!node.stops.empty() && offered(node.stops.front()) && !plan.CircuitOf(node.stops.front()))
            plan.gatherCircuits.push_back({node.stops, node.herbStops, std::max<std::uint32_t>(node.laps, 1)});
    if (situation.earn)
        plan.earnStops = situation.earn->stops;
    plan.gatherRefusedItem = situation.gatherRefusedItem;
    plan.gatherRefusedLevels = situation.gatherRefusedLevels;
    plan.gatherBagsFull = situation.gatherBagsFull;
    plan.gatherUnarmed = situation.gatherUnarmed;
    plan.sessionOffer = situation.sessionOffer;
    plan.trainersWanted = situation.training.due || situation.riding.due;
    plan.mountVendorsWanted = situation.riding.due;
    plan.strengthAsked = situation.strengthAsked;
    plan.sessionAsked = situation.sessionAsked;  // WPC29
    plan.ownStopsSkipped = (plan.trainersWanted && situation.trainersSkipped) ||
                           (plan.mountVendorsWanted && situation.mountVendorsSkipped);
    plan.stockWanted = situation.stockWanted;
    plan.trainingWanted = situation.trainingWanted;
    plan.lesson = situation.lesson;
    plan.ridingTrainer = situation.ridingTrainer;
    plan.runeSpell = situation.rune.target;
    plan.trainingDue = situation.training.due;
    plan.ridingDue = situation.riding.due;
    plan.repairLevel =
        UpkeepNeeds::RepairLevel(bot.brokenItems, bot.lowestDurabilityPercent, bot.repairCheapest, bot.money);
    return plan;
}

// Re-planning (3.10): when a goal ends, the situation changes, every few minutes, and on an opportunity
enum class ReplanVerdict : std::uint8_t
{
    Stay,
    Switch,  // leave the current goal
    PickUp   // a short stop (a passing giver, a vendor, a rest), then the current goal goes on
};

inline char const* ReplanWord(ReplanVerdict verdict)
{
    switch (verdict)
    {
        case ReplanVerdict::Switch:
            return "switch";
        case ReplanVerdict::PickUp:
            return "pick_up";
        default:
            return "stay";
    }
}

struct CurrentGoal
{
    GoalKind kind{GoalKind::None};
    std::uint32_t target{0};
    float valuePerMinute{0.0f};  // what is left of it, as last valued
    bool ended{false};
    bool travelling{false};  // on the way to it
    TargetType targetType{TargetType::Default};
    bool craftQuest{false};  // Goal::craftQuest (WPC45b)
};

inline bool IsCurrent(Option const& option, CurrentGoal const& current)
{
    return option.kind == current.kind && option.target == current.target && option.targetType == current.targetType;
}

struct PassingGiver
{
    std::uint32_t giver{0};
    std::uint32_t quest{0};
    float detourMinutes{0.0f};
    float value{0.0f};      // the quest's value in quests (QuestFields::QuestWorth)
    bool wouldTake{false};  // the take rules hold for it
};

struct Delta
{
    bool situation{false};   // level, death, zone, group, offers
    bool needAtHand{false};  // NQ32: the plan's errand serves a need at hand (NeedAtHand)
    bool group{false};       // a group doing the same quest
    std::optional<PassingGiver> giver;
    bool orderEnd{false};    // questing-4 QU34: the order a switch waited for ended
    bool checkpoint{false};  // questing-4 QU35: a checkpoint of the activity (a route order done)
    bool stall{false};       // questing-4 QU35: the stall net asked
    // Planner PN7: a status end held its ask after the order end and checkpoint above (GoalApply::StatusEndAsks): the
    // route walks a later order since, so neither is a stop an errand rides on
    bool passed{false};
};

struct ReplanInput
{
    CurrentGoal current;
    Ranked const* fresh{nullptr};
    Delta delta;
    Weights weights;
    // Questing-4 QU34: a route order is under way, which runs to its own end, and whether its quests have so little
    // work left that a due option waits for that end too
    bool orderRuns{false};
    bool finishFirst{false};
    // Planner PN7: the plan decided replaced the running order, which the bot still walks (not under way for the
    // switch, but no stop either)
    bool orderReplacedNow{false};
    // Groups and guilds WS19b (WS.72): the executor holds a target of the running order (a creature it fights, loot,
    // an object it uses): an awaited goal (IsAwaited) waits for it (PlannerService's JoinWaits)
    bool targetInHand{false};
    // Questing-4 QU37c: the variation's draw: the bot's guid counter, its quest orders done and whether a variation
    // was taken since the last one (GoalApply::BotGoals)
    std::uint32_t botKey{0};
    std::uint32_t ordersDone{0};
    bool variationTaken{false};
};

struct Replan
{
    ReplanVerdict verdict{ReplanVerdict::Stay};
    std::string reason;
    std::optional<Option> chosen;
    std::optional<PassingGiver> giver;
    bool deferred{false};                        // questing-4 QU34: a switch waits for the order under way to end
    std::optional<std::uint32_t> variationSeed;  // questing-4 QU37c: the chosen trip is a variation, drawn by it
};

// The share a new goal must beat the current one by: patience raises it, drive lowers it
inline float ReplanMargin(Weights const& weights)
{
    return std::clamp(
        REPLAN_MARGIN * Factor(weights.patience, PATIENCE_MARGIN_SPAN) * Factor(-weights.drive, DRIVE_MARGIN_SPAN),
        MARGIN_MIN, MARGIN_MAX);
}

// Stay, switch or pick up at a moment. Questing-4 QU37 dropped WU20a's stay test without the class bonus (J1): the
// class quest is a kind above the quest goal, taken at the next moment that may change the goal (WU.16)
inline Replan ReplanDecision(ReplanInput const& in)
{
    Replan replan;
    if (!in.fresh || !in.fresh->ok)
    {
        replan.reason = "no_plan";
        return replan;
    }

    std::vector<Option> const& options = in.fresh->options;
    CurrentGoal const& current = in.current;
    if (current.kind == GoalKind::None || current.ended)
    {
        replan.reason = "goal_ended";
        if (!options.empty())
        {
            replan.verdict = ReplanVerdict::Switch;
            replan.chosen = options.front();
        }
        return replan;
    }

    char const* trigger = nullptr;
    if (in.delta.needAtHand)
        trigger = "opportunity_at_hand";
    else if (in.delta.giver)
        trigger = "opportunity_giver";
    else if (in.delta.group)
        trigger = "opportunity_group";
    else if (in.delta.situation)
        trigger = "situation";
    else if (in.delta.stall)
        trigger = "stall";
    else if (in.delta.orderEnd)
        trigger = "order_end";
    else if (in.delta.checkpoint)
        trigger = "checkpoint";
    if (!trigger)
    {
        replan.reason = "no_trigger";
        return replan;
    }

    // The current goal as the fresh plan values it, else as it was last valued (its kind's place without flags), and
    // the best other option (NQ31: a hurt bot's rest is no goal, the executor's)
    Option now;
    now.kind = current.kind;
    now.target = current.target;
    now.targetType = current.targetType;
    now.craftQuest = current.craftQuest;
    now.valuePerMinute = std::isfinite(current.valuePerMinute) ? std::max(current.valuePerMinute, 0.0f) : 0.0f;
    std::size_t const none = options.size();
    std::size_t best = none;
    for (std::size_t i = 0; i < options.size(); ++i)
    {
        if (IsCurrent(options[i], current))
        {
            now = options[i];
            continue;
        }
        // NQ1: a bind waits for a running interlude (the errand goes first); the plan after it asks again
        if (options[i].kind == GoalKind::Hearth && IsInterlude(current.kind))
            continue;
        if (best == none)
            best = i;
    }

    // Questing-4 QU34: an order under way ends by itself; only a forced option or a pressing or blocking need breaks
    // it, and a pressing one waits for the end of an order whose quests have little work left (NQ29). Its end is a
    // moment of its own (order_end), and so are a checkpoint and the stall net (QU35): the order that ran has ended
    bool const orderRuns = in.orderRuns && !in.delta.orderEnd && !in.delta.checkpoint && !in.delta.stall;

    // A forced goal (a sick bot's rest, a join) replaces any other. A bind is neither a need nor a danger: it waits for
    // the end of an order with little work left, as a pressing need does
    if (best != none && options[best].forced)
    {
        if (options[best].kind == GoalKind::Hearth && orderRuns && in.finishFirst)
        {
            replan.reason = "finish_first";
            replan.deferred = true;
            return replan;
        }
        replan.verdict = ReplanVerdict::Switch;
        replan.reason = options[best].reason;
        replan.chosen = options[best];
        return replan;
    }

    // A pressing or blocking need replaces any goal but itself (it is the only such option, so such a current is it);
    // blocking takes the bot from its order now, and the place decides at the return (GoalApply::NextOrder)
    if (best != none && options[best].level >= NeedLevel::Pressing)
    {
        if (options[best].level == NeedLevel::Pressing && orderRuns && in.finishFirst)
        {
            replan.reason = "finish_first";
            replan.deferred = true;
            return replan;
        }
        replan.verdict = ReplanVerdict::Switch;
        replan.reason = options[best].reason;
        replan.chosen = options[best];
        return replan;
    }

    // A need is picked up as an interlude: the goal goes on after it
    auto const pickUp = [&](Option const& option)
    {
        replan.verdict = ReplanVerdict::PickUp;
        replan.reason = option.kind == GoalKind::Errand && in.delta.needAtHand ? "opportunity_at_hand"
                        : option.kind == GoalKind::SickWait                    ? "situation"
                                                                               : trigger;
        replan.chosen = option;
        return replan;
    };

    // Questing-4 QU37: a forced goal, or a pressing or blocking one running, stays until it ends; every other option
    // ranks below it, an offer ranked above it or not
    if (now.forced || now.level >= NeedLevel::Pressing)
    {
        replan.reason = now.forced ? "outside_goal" : "current_best";
        return replan;
    }

    // Questing-4 QU37 (QU.21, QU.29): the order of kinds decides between kinds. The best option of a higher place
    // than the current goal's is taken at this moment, a need as a pick-up, any other as the new goal; neither breaks
    // an order under way (QU34, Top 2). The best other goal of the current goal's own place needs a
    // clear margin plus the cost of breaking off, so near-equal goals never flap (round 3's near and far route); a
    // lower place stays
    auto const switchTo = [&](Option const& option)
    {
        replan.verdict = ReplanVerdict::Switch;
        if (option.session)  // WPC29: a session at a checkpoint (no order runs there)
            replan.reason = SESSION_REASON;
        else if (in.delta.group)
            replan.reason = "opportunity_group";
        else if (in.delta.giver || current.travelling)
            replan.reason = "opportunity_better";
        else
            replan.reason = trigger;
        replan.chosen = option;
        return replan;
    };
    float const currentRate = now.valuePerMinute;
    KindPlace const place = KindPlaceOf(now);
    bool const higher = best != none && KindPlaceOf(options[best]) < place;
    // Questing-4 QU37c (3.6 rule 4): at a checkpoint of the quest goal, with nothing above it, the trip of the bot's
    // profession by its draw, once between two quest orders done (a checkpoint ends the order that ran)
    if (!higher && in.delta.checkpoint && (place.tier == Tier::Quest || place.tier == Tier::ClassQuest) &&
        !in.variationTaken && in.fresh->variation && !IsCurrent(*in.fresh->variation, current))
    {
        std::uint32_t const seed = VariationSeed(in.botKey, in.ordersDone);
        if (VariationDrawn(seed, in.fresh->variationChance))
        {
            replan.verdict = ReplanVerdict::Switch;
            replan.reason = VARIATION_REASON;
            replan.chosen = *in.fresh->variation;
            replan.variationSeed = seed;
            return replan;
        }
    }
    // Planner PN7 (NQ.17): the at-hand radius has no direction, so an errand (each one here is below pressing) rides on
    // a stop: while an order walks, under way or replaced by this plan, only the stall net or an order's end or
    // checkpoint no held ask passed is one. A replaced walk sets no wait: its end is no stop (EndRouteOrder)
    bool const stops = in.delta.stall || ((in.delta.orderEnd || in.delta.checkpoint) && !in.delta.passed);
    bool orderFirst = false;
    if (higher)
    {
        Option const& next = options[best];
        bool const rides = next.kind == GoalKind::Errand && (in.orderRuns || in.orderReplacedNow) && !stops;
        // Groups and guilds WS19b (WS.72), planner-7 PX2b: an awaited goal (the way to its own party's meeting place,
        // the guild's meeting) leading the rank takes the bot from the running order, unless its target is in hand
        bool const awaited = IsAwaited(next.kind) && !in.targetInHand;
        if ((!orderRuns || awaited) && !rides)
            return IsInterlude(next.kind) ? pickUp(next) : switchTo(next);
        replan.deferred = in.orderRuns;
        orderFirst = true;
    }
    else if (best != none && KindPlaceOf(options[best]) == place && !IsInterlude(options[best].kind))
    {
        Option const& next = options[best];
        float margin = ReplanMargin(in.weights);
        if (in.delta.group)
            margin *= OPPORTUNITY_MARGIN_SHARE;
        float const required = currentRate * (1.0f + margin) +
                               currentRate * BREAK_OFF_MINUTES / std::max(next.minutes, MIN_OPTION_MINUTES);
        if (next.valuePerMinute > required && orderRuns)
            replan.deferred = true;
        else if (next.valuePerMinute > required)
            return switchTo(next);
    }

    // A giver on the way (a harness's input, no live fill): picked up when its quest is worth more than the detour
    // costs at the current goal's rate, a quest against the quest goal it passes on
    if (PassingGiver const* giver = in.delta.giver ? &*in.delta.giver : nullptr;
        giver && giver->wouldTake && std::isfinite(giver->value) && std::isfinite(giver->detourMinutes) &&
        giver->value > std::max(giver->detourMinutes, 0.0f) * currentRate)
    {
        replan.verdict = ReplanVerdict::PickUp;
        replan.reason = "opportunity_giver";
        replan.giver = *giver;
        return replan;
    }

    replan.reason = replan.deferred || orderFirst ? "order_first" : "current_best";
    return replan;
}

// Planner PN24 (PN.32): the checkpoint no job was asked for: the held plan's variation draw, ReplanDecision's own
// with the checkpoint as its only moment, so its conditions, seed and outcome are the fresh plan's. Only a variation
// drawn is taken; any other verdict waits for the next plan
inline std::optional<Replan> HeldVariation(ReplanInput in)
{
    in.delta = {};
    in.delta.checkpoint = true;
    Replan replan = ReplanDecision(in);
    if (!replan.variationSeed)
        return std::nullopt;
    return replan;
}
}  // namespace Goals
}  // namespace Planner

#endif
