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
#include "FarTaste.h"
#include "GatherMemoryState.h"
#include "ItemWorthRules.h"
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
using WorldTravel::NeedLevel;
constexpr std::size_t RANK_KEEP = 5;
constexpr float MIN_OPTION_MINUTES = 0.5f;
constexpr float MIN_FACTOR = 0.1f;  // no trait weight drops a value below this share
constexpr float NOTICEABLE_UNIT = static_cast<float>(TraitRules::NOTICEABLE) / TraitRules::MAX_VALUE;
constexpr float PERCENT_F = 100.0f;
constexpr float SECONDS_PER_MINUTE = 60.0f;

// A minute of the band's usual play in XP; with the band's earning rate e it gives a copper's neutral worth
constexpr std::array<float, WorldTravel::LEVEL_BAND_COUNT> BAND_XP_PER_MINUTE = {150.0f, 450.0f, 900.0f, 1400.0f,
                                                                                 2200.0f};

// The need factor: what a copper is worth in XP, the neutral exchange times a factor of gold against the reserve
constexpr float NEED_BROKE = 4.0f;       // no money at all
constexpr float NEED_AT_RESERVE = 1.0f;  // money equal to the reserve
constexpr float NEED_FLUSH = 0.1f;       // money at FLUSH_RATIO x the reserve or more
constexpr float FLUSH_RATIO = 2.0f;
constexpr float GREED_NEED_SPAN = 1.0f;      // a greedy bot keeps valuing money when flush
constexpr float THRIFT_RESERVE_SPAN = 0.5f;  // a thrifty bot keeps a larger reserve

// Trait weights: factor = 1 + span x trait (-1..+1)
constexpr float CAUTION_SPAN = 0.75f;         // risk weight and the route's caution
constexpr float THOROUGH_ROUTE_SPAN = 0.75f;  // the route's thoroughness
constexpr float CURIOSITY_SPAN = 0.3f;        // unexplored places
constexpr float SOCIAL_SPAN = 0.15f;          // a busy hub: mild attraction or mild dislike
constexpr float CROWD_PER_BOT = 0.05f;        // value lost per bot competing for the same kills or nodes
constexpr float COURTESY_CROWD_SPAN = 0.3f;   // a courteous bot leaves others' mobs alone: crowding costs more
constexpr float PATIENCE_CROWD_SPAN = 0.3f;   // a patient bot waits for contested mobs: crowding costs less
constexpr float GREED_GATHER_SPAN = 0.4f;
constexpr float DRIVE_SESSION_SPAN = 0.5f;  // how long a grinding session lasts

// Risk: raw risk x caution weight; value x 1 / (1 + weighted); refused above RISK_REFUSE
constexpr float RISK_PER_LEVEL_ABOVE = 0.15f;
constexpr float RISK_ELITE = 1.0f;         // per share of elite mobs, solo
constexpr float GROUP_ELITE_SHARE = 0.4f;  // the elite risk left in a group
constexpr float RISK_PER_DEATH = 1.0f;     // per expected death
constexpr float RISK_ENEMY = 0.3f;         // per share of enemy faction presence
constexpr float RISK_REFUSE = 1.0f;

constexpr float GRIND_MINUTES = 20.0f;
constexpr float GATHER_MINUTES = 0.25f;
constexpr std::uint16_t SKILLUP_RANGE = 25;  // a node this close above its requirement still raises the skill
constexpr float SKILLUP_MINUTES = 1.0f;      // a skill point is worth about a minute of the band's play

constexpr float NEAR_VENDOR_MINUTES = 2.0f;
constexpr float VISIT_MINUTES = WorldTravel::STOP_VISIT_MINUTES;
constexpr std::uint32_t ORDER_PRESSURE_PERCENT = 15;  // an orderly bot sells this much earlier, an untidy one later
constexpr std::uint32_t PRESSURE_MIN_PERCENT = 50;    // the floor of the shifted share
constexpr std::uint32_t BAG_BUDGET_PERCENT = 50;

constexpr float DEATH_MINUTES = 5.0f;  // a corpse run
constexpr float REST_MINUTES = 0.5f;
constexpr float MINUTE_MS = 60000.0f;
constexpr char const* CAP_REASON = "cap";    // a dungeon option the party cap held back (dungeons WE4)
constexpr char const* SICK_REASON = "sick";  // a sick bot rests; the sick gate drops what it may not take (NR3)
// NR3 (NR.4, NQ.6): a sick bot with no errand in reach, one wanted and its hearthstone ready:
// it uses the stone, then runs its errand at the inn (the errand option's place is the bind)
constexpr char const* SICK_HEARTH_REASON = "sick_hearth";
// Planner-4 PW1 (PW.1): a bot at the no-option bound (GoalApply::AtBound) goes home by its hearthstone, a forced errand
// to its bind (AddBoundHearthErrand), cast as the sick bot's stone is (StartSickHearth, GoalApply::PlannedEnd)
constexpr char const* BOUND_HEARTH_REASON = "bound_hearth";
// The stone's errands (sick_hearth, bound_hearth): the cast, then a rest that ends at the bind
inline bool HearthErrandReason(std::string_view reason)
{
    return reason == SICK_HEARTH_REASON || reason == BOUND_HEARTH_REASON;
}
// NR14 (NR.14): an errand to a stop of its own (OwnStop), named by the stop it starts with
constexpr char const* TRAINING_REASON = "training";
constexpr char const* RIDING_REASON = "riding";
constexpr char const* PET_REASON = "pet";
// NQ32 (NQ.18): wanted stock bought at a vendor at hand (the repair and the training at hand keep their own words)
constexpr char const* STOCK_REASON = "stock";
constexpr char const* NOFIGHT_REASON = "nofight";  // a test's nofight (Situation::fightsHeld) leaves the tame out
// Strength SG7 (PLAN 3.4): the buy trip Choose named, one stop at the nearest auctioneer of the bot's side
constexpr char const* STRENGTH_GEAR_REASON = "strength_gear";
// Strength SG8 (PLAN 3.6): the earning Choose named, the Money goal on its circuit
constexpr char const* STRENGTH_EARN_REASON = "earn";

inline bool OwnStopReason(std::string_view reason)
{
    return reason == TRAINING_REASON || reason == RIDING_REASON || reason == PET_REASON;
}
constexpr float HEARTH_CAST_MINUTES = 10.0f / 60.0f;  // the hearthstone's cast
// The questing test's setting (Playerbots.Test.QuestingOnly, questing WQ37): an option that does not serve levelling
constexpr char const* QUESTING_ONLY_REASON = "questing_only";
// A bot with a live group purpose (groups and guilds WS12d, plan section 3.6) takes only Join and what keeps it alive
// (rest; a sick bot keeps the sick gate): every other option is dropped with this word. A questing group's member
// (WS13a, WS.33) keeps every option: GroupPurposeRules::Kind::Questing's number (PlannerService checks both agree)
constexpr char const* PURPOSE_REASON = "purpose";
constexpr std::uint8_t PURPOSE_KIND_QUESTING = 1;
// Groups-2 GR12a (GR.6): a company's members keep their planners as a questing group's do, with no group plan
constexpr std::uint8_t PURPOSE_KIND_COMPANY = 4;
constexpr std::uint8_t PURPOSE_KIND_OBJECTIVE = 5;
// Groups-guilds WS18f (WS.65, WS.66): what a questing group's member's own plan leaves to the group's
constexpr char const* QUESTING_GROUP_REASON = "qgroup";
// Groups-2 GR14 (GR.7, plan 3.4): what a company member's own plan leaves outside the company set (LeftToCompany)
constexpr char const* COMPANY_REASON = "company";

// Needs-and-errands-4 NQ1 (NQ.1, plan 3.2): an inn is worth binding at when this many quests of the log call the bot
// back near it (HomeRating; a first value); an inn in the bot's own capital is rated this at least
constexpr std::uint32_t HOME_RATING_MIN = 3;

constexpr float REPLAN_MARGIN = 0.25f;  // a new goal must beat the current one by this share
constexpr float PATIENCE_MARGIN_SPAN = 0.6f;
constexpr float DRIVE_MARGIN_SPAN = 0.3f;
constexpr float MARGIN_MIN = 0.1f;
constexpr float MARGIN_MAX = 0.6f;
constexpr float BREAK_OFF_MINUTES = 2.0f;         // what leaving a goal costs, at the current rate
constexpr float OPPORTUNITY_MARGIN_SHARE = 0.5f;  // a group doing the same quest halves the margin

// Stored in Planner::Goal::kind (WT16): append only
enum class GoalKind : std::uint8_t
{
    None,
    Quest,
    Grind,
    MoveZone,
    Money,
    Errand,
    BuyBag,
    SickWait,  // NQ31: the sick bot's wait (was Rest, word kept); a hurt bot's rest is the executor's (UseFoodStrategy)
    Gather,
    Hearth,
    TravelElsewhere,
    Fish,  // professions WR16b: a fishing trip (GatherNode waters)
    Join,  // groups and guilds WS12c: an assembly offer taken (Situation::offers)
    // groups and guilds WS3a: an elite or group quest the bot's party lacks the fight strength for, the members it
    // lacks asked for (Situation::eliteOffers); WS3b's assembly request carries it out
    EliteQuest,
    Dungeon,  // dungeons WD5e: the asker's party for its dungeon quests (Situation::dungeons)
    // outdoor-pvp-objectives WOP14: a visit to an outdoor PvP area (Situation::objectives), its target the area's zone
    Objective,
    Count
};
// One word per line (clang-format would pack them)
// clang-format off
constexpr std::array<char const*, static_cast<std::size_t>(GoalKind::Count)> KIND_WORDS = {
    "none",
    "quest",
    "grind",
    "move_zone",
    "money",
    "errand",
    "buy_bag",
    "rest",
    "gather",
    "hearth",
    "travel",
    "fish",
    "join",
    "elite_quest",
    "dungeon",
    "objective"};
// clang-format on

inline char const* KindWord(GoalKind kind)
{
    return kind < GoalKind::Count ? KIND_WORDS[static_cast<std::size_t>(kind)] : "none";
}

// What a target id names where the kind alone does not say it: a money goal's spot or node, a move's camp
enum class TargetType : std::uint8_t
{
    Default,  // the kind's own: a hub, spot, node, vendor, item or inn id
    Camp,     // a quest camp without a hub
    Spot,
    Node,
    Quest,  // a delivery: the carried quest
    Route,  // the quest route's orders on the bot's map (questing WQ18a): target 0
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(TargetType::Count)> TARGET_WORDS = {
    "", "camp", "spot", "node", "quest", "route"};

// Short stops after which the current goal goes on
inline bool IsInterlude(GoalKind kind)
{
    return kind == GoalKind::Errand || kind == GoalKind::BuyBag || kind == GoalKind::SickWait ||
           kind == GoalKind::Hearth;
}

// A log word: [a-z0-9_:], anything else becomes '_'
inline std::string LogWord(std::string_view text)
{
    std::string word;
    word.reserve(text.size());
    for (char const c : text)
    {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == ':')
            word.push_back(c);
        else if (c >= 'A' && c <= 'Z')
            word.push_back(static_cast<char>(c - 'A' + 'a'));
        else
            word.push_back('_');
    }
    return word;
}

inline bool Finite(Place const& place)
{
    return std::isfinite(place.x) && std::isfinite(place.y) && std::isfinite(place.z);
}

inline float Factor(float unit, float span) { return std::max(MIN_FACTOR, 1.0f + span * unit); }

// The traits the model reads (-1..+1); a bot without traits is neutral (0, every factor 1)
struct Weights
{
    float drive{0.0f};
    float curiosity{0.0f};
    float caution{0.0f};
    float sociability{0.0f};
    float thrift{0.0f};
    float greed{0.0f};
    float orderliness{0.0f};
    float thoroughness{0.0f};
    float patience{0.0f};
    float courtesy{0.0f};
};

inline Weights FromTraits(Snapshot const& bot)
{
    Weights weights;
    if (!bot.traits)
        return weights;

    TraitRules::BotTraits const& traits = *bot.traits;
    using TraitRules::Trait;
    weights.drive = TraitRules::Unit(traits, Trait::Drive);
    weights.curiosity = TraitRules::Unit(traits, Trait::Curiosity);
    weights.caution = TraitRules::Unit(traits, Trait::Caution);
    weights.sociability = TraitRules::Unit(traits, Trait::Sociability);
    weights.thrift = TraitRules::Unit(traits, Trait::Thrift);
    weights.greed = -TraitRules::Unit(traits, Trait::Generosity);  // LC.47: greed is generosity's low pole
    weights.orderliness = TraitRules::Unit(traits, Trait::Orderliness);
    weights.thoroughness = weights.orderliness;  // LC.47: one trait, the orderly bot is the thorough one
    weights.patience = TraitRules::Unit(traits, Trait::Patience);
    weights.courtesy = TraitRules::Unit(traits, Trait::Courtesy);
    return weights;
}

inline float CautionWeight(Weights const& weights) { return Factor(weights.caution, CAUTION_SPAN); }

// The core's grey level (Acore::XP::GetGrayLevel): mobs at or below it give no XP
inline std::uint32_t GreyLevel(std::uint32_t level)
{
    if (level <= 5)
        return 0;
    if (level <= 39)
        return level - 5 - level / 10;
    if (level <= 59)
        return level - 1 - level / 5;
    return level - 9;
}

struct Need
{
    float exchange{0.0f};  // a copper's neutral worth in XP for the bot's band
    float factor{0.0f};    // the copper weight: exchange x the share for money against the reserve
    std::uint64_t baseReserve{0};
    std::uint64_t reserve{0};    // scaled by thrift
    bool shortOfReserve{false};  // money below the reserve
    float flush{0.0f};           // the share from FLUSH_RATIO x the reserve on (greed's)
};

// The share for money against the reserve (scaled; 0 a real zero, the flush share at any money): NEED_BROKE without
// money, NEED_AT_RESERVE at the reserve, the flush share from FLUSH_RATIO x the reserve on, linear between
inline float NeedShare(std::uint64_t money, std::uint64_t reserve, float flush)
{
    float share = flush;
    if (reserve)
    {
        float const ratio = static_cast<float>(static_cast<double>(money) / static_cast<double>(reserve));
        if (ratio < 1.0f)
            share = NEED_BROKE + (NEED_AT_RESERVE - NEED_BROKE) * ratio;
        else if (ratio < FLUSH_RATIO)
            share = NEED_AT_RESERVE + (flush - NEED_AT_RESERVE) * (ratio - 1.0f) / (FLUSH_RATIO - 1.0f);
    }
    return std::max(share, flush);
}

// e of a bot whose caller holds no measure of it: its band's, through the one reader (an empty measure)
inline float BandEarnCopperPerMinute(std::uint32_t level)
{
    return WorldTravel::CurrentRates(WorldTravel::SlotMeasure{},
                                     WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)])
        .EarnCopperPerMinute;
}

// reserveCopper is upkeep's reserve (NeedGoalBridge), 0 a real zero; earnCopperPerMinute the bot's e as its caller
// holds it (WorldTravel::CurrentRates). A higher e makes a copper worth fewer XP units
inline Need NeedFor(Snapshot const& bot, Weights const& weights, std::uint64_t reserveCopper, float earnCopperPerMinute)
{
    Need need;
    need.exchange = BAND_XP_PER_MINUTE[WorldTravel::LevelBand(bot.level)] / earnCopperPerMinute;
    need.baseReserve = reserveCopper;
    need.reserve =
        static_cast<std::uint64_t>(static_cast<double>(need.baseReserve) * Factor(weights.thrift, THRIFT_RESERVE_SPAN));
    need.shortOfReserve = bot.money < need.reserve;
    need.flush = NEED_FLUSH * Factor(weights.greed, GREED_NEED_SPAN);
    need.factor = need.exchange * NeedShare(bot.money, need.reserve, need.flush);
    return need;
}

// The need at another purse (auction house AH9): the same reserve and traits, the factor for the money the bot holds
// now, so a purchase weighs the gold it has rather than the gold it had when its plan was made
inline Need NeedAt(Need need, std::uint64_t money)
{
    need.shortOfReserve = money < need.reserve;
    need.factor = need.exchange * NeedShare(money, need.reserve, need.flush);
    return need;
}

// Everything the model derives from the bot before it values options
struct Model
{
    Weights weights;
    Need need;
    std::uint32_t band{0};
    float cautionWeight{1.0f};
    float runSpeed{QuestPlan::DEFAULT_RUN_SPEED};
};

// The route's weights from the traits, set on its RouteContext (PlanGoals). A copper
// counts at the band's fixed exchange, never the need factor: a quest's worth does not depend on what the bot owns
// (questing-3 QT.9); being short of money acts through the goal model's options about money
inline RouteWeights RouteWeightsFor(Model const& model)
{
    RouteWeights weights;
    weights.copper = model.need.exchange;
    weights.thoroughness = Factor(model.weights.thoroughness, THOROUGH_ROUTE_SPAN);
    weights.caution = model.cautionWeight;
    return weights;
}

struct GrindSpot
{
    std::uint32_t id{0};
    std::uint32_t zone{0};
    Place place;
    std::uint32_t minLevel{0};
    std::uint32_t maxLevel{0};
    float xpPerKill{0.0f};      // at the bot's level
    float copperPerKill{0.0f};  // coins and vendor loot
    float killsPerMinute{0.0f};
    float eliteShare{0.0f};
    float deathsPerHour{0.0f};
    float enemyShare{0.0f};
    float travelMinutes{0.0f};
    std::uint32_t competingBots{0};
    bool explored{true};
};

// One node, or a gather circuit (professions WR13b, GatherRules.h CircuitOption): its first stop is the target
struct GatherNode
{
    std::uint32_t id{0};
    std::uint16_t skill{0};  // herbalism, mining, skinning ...
    std::uint16_t required{0};
    Place place;
    float walkMinutes{0.0f};              // a catch-up trip's: its travel to the first stop (economy EC6a)
    std::uint32_t zone{0};                // a catch-up trip's zone (CatchUpRules.h); 0: a lap where the bot stands
    float gatherMinutes{GATHER_MINUTES};  // a circuit: its laps' minutes
    float copperWorth{0.0f};              // what its yield sells for
    float itemWorth{0.0f};                // copper the skill path pays for its yield beyond a vendor's price
    float skillPoints{1.0f};              // a circuit: the skill points expected; 0: none
    float levelsAbove{0.0f};              // the place's risk (RiskInput)
    float eliteShare{0.0f};
    std::uint32_t competingBots{0};
    bool explored{true};
    std::vector<std::uint32_t> stops;  // a circuit's spawn ids in walk order; empty: one node
    std::uint32_t herbStops{0};        // of those, the herb nodes (professions WPC13a: the circuit row's way)
    std::uint32_t laps{1};
    float pleasureMinutes{0.0f};  // a fishing trip (Fish::TripOption): the fishing interest's minutes of play
    float xpWorth{0.0f};          // a circuit of creature stops (WR20b): its kills' XP, none for grey
    // The plan's estimate of the trip or circuit (professions WR25a): expected takes (a node harvested, a creature
    // killed, a fish caught), the units those takes give and the fight minutes of the kills, all over the laps
    float takes{0.0f};
    float units{0.0f};
    float fightMinutes{0.0f};
    bool observed{false};  // the circuit's minutes per take are an observed estimate (WPC13b), not the static prior
    // Economy EC11 (NR.4), a sick bot's only: the lap starts no fight and keeps to the bot's safe area (SickSafeLap);
    // a fishing trip's spot lies in that area. Such an option passes the sick gate (AddNodes, AddWaters)
    bool safe{false};
};

// A gather option whose takes are kills (WR20b): a circuit of creature stops, with or without a skin
inline bool GatherFights(GatherNode const& node)
{
    return node.fightMinutes > 0.0f || !node.skill ||
           std::any_of(node.stops.begin(), node.stops.end(), Gather::IsCreatureStop);
}

// Economy EC11 (NR.4): one stop of a sick bot's lap as the fill sees it: whether it lies in the bot's safe area
// (Situation::sickSafePlace) and the hostile creatures around it, the spawn point's danger the stop's risk is read
// from (GatherNodeSpawn: their mean level and elite share)
struct SickStop
{
    bool safeArea{false};
    float mobLevel{0.0f};
    float eliteShare{0.0f};
};

// A sick bot's lap is safe (GatherNode::safe) when it kills nothing and every stop lies in the bot's safe area among
// creatures grey to it (GreyLevel: they attack no bot of the level) with no elite among them. `stops`: one per stop
inline bool SickSafeLap(GatherNode const& lap, std::vector<SickStop> const& stops, std::uint32_t level)
{
    float const grey = static_cast<float>(GreyLevel(level));
    return !GatherFights(lap) && !stops.empty() &&
           std::all_of(stops.begin(), stops.end(), [grey](SickStop const& stop)
                       { return stop.safeArea && stop.mobLevel <= grey && stop.eliteShare <= 0.0f; });
}

struct Vendor
{
    std::uint32_t id{0};
    float walkMinutes{-1.0f};  // < 0: none known
    bool repairs{false};
    bool safe{
        false};  // NR3, a sick bot's only: the walk to it stays in a safe area the bot stands in (Upkeep::SafeLeg)
};

struct Bags
{
    bool ratesSet{false};  // the bot's own (CurrentRates, as the errand trip's); else the band's defaults
    WorldTravel::SlotRates rates;
    std::uint32_t sellableSlots{0};
    float minutesToNextStop{30.0f};  // until the bot passes a vendor anyway
    Vendor vendor;
    Vendor repairer;  // the nearest that repairs (planning WT63c); none known: the vendor's own flag decides
    // Strength SG8 (PLAN 3.6): a running earning waits at full bags (no slot free, Gather::NoSlotFree), so its
    // bags press there whatever the bot's orderliness; an untidy bot's later pressure would leave it waiting
    bool earningHeld{false};
};

// The skill path's craft queue at a station (professions WR14b): what the queue is worth and the walk to the nearest
// station of its first doable craft, the errand trip's; a craft without a station brings none here (it joins a trip
// made anyway, or a lagging line's town run takes it: economy EC15a). No session crafts (economy EC42)
struct CraftQueue
{
    float worth{0.0f};         // value units (SkillPath::QueueWorth); 0: no queued craft the bags allow now
    float walkMinutes{-1.0f};  // to the station; < 0: none within the errand walk
    float minutes{0.0f};       // the visit's casts
    bool safe{false};          // NR3, a sick bot's only: the station lies in the bot's safe area (Vendor::safe)
};

// Economy EC42 (EC.12): a lagging line's town run as the planner's errand reads it, so the lag opens the trip itself:
// the errand trip's own rule (WorldTravel::CraftTownOf) on the snapshot the errand start builds for the run
// (NewRpgInternal::TownRunSnapshot, the map thread's at a plan's fill): its worth in copper and the walk to the
// farthest stop it needs, each the nearest of its kind (the craft's: the town without a station, the station with one;
// the town for a purchase, a mailbox for the mail, a supply vendor, the banker). No casts (no lag, a refusal cause) or
// a stop the snapshot lacks: no run
struct CraftRun
{
    float worthCopper{0.0f};   // WorldTravel::CraftTown::WorthCopper; 0: no run
    float walkMinutes{-1.0f};  // < 0: none
};

inline CraftRun CraftRunOf(WorldTravel::ErrandSnapshot const& snapshot, WorldTravel::ErrandPlace const& here,
                           float yardsPerSecond)
{
    WorldTravel::CraftTown const town = WorldTravel::CraftTownOf(snapshot);
    if (!town.Casts || !(town.WorthCopper > 0.0f) || !std::isfinite(town.WorthCopper))
        return {};
    WorldTravel::CraftLine const& line = snapshot.Craft.Line;
    std::array<std::uint32_t, 5> needs{};
    std::size_t count = 0;
    needs[count++] = line.Focus && !line.Carried ? WorldTravel::SERVICE_STATION : WorldTravel::SERVICE_TOWN;
    if (town.Auction)
        needs[count++] = WorldTravel::SERVICE_TOWN;
    if (town.Mail)
        needs[count++] = WorldTravel::SERVICE_MAILBOX;
    if (town.Vendor)
        needs[count++] = WorldTravel::SERVICE_VENDOR | WorldTravel::SERVICE_SUPPLY_VENDOR;
    if (town.Bank)
        needs[count++] = WorldTravel::SERVICE_BANKER;
    float farthest = 0.0f;
    for (std::size_t i = 0; i < count; ++i)
    {
        float nearest = std::numeric_limits<float>::infinity();
        for (WorldTravel::ServiceStop const& stop : snapshot.Stops)
            if ((stop.Services & needs[i]) == needs[i])
                nearest = std::min(nearest, WorldTravel::Yards(here, stop.Place));
        if (!std::isfinite(nearest))
            return {};
        farthest = std::max(farthest, nearest);
    }
    return {town.WorthCopper, WorldTravel::WalkMinutes(farthest, yardsPerSecond)};
}

// NR14 (NR.14): a stop upkeep's need rules make worth a trip of its own once the gold pays it (UpkeepNeedRules.h
// TrainingLevel pressing, RidingErrandDue, PetErrandDue): a pressing need (NQ29). NeedBridge sets due, target and place
// from the needs list; the walk and its safety come from the map thread's facts, a class trainer's minutes from the
// journey (NQ7). The goal model keeps no threshold of its own
struct OwnStop
{
    bool due{false};
    std::uint32_t target{0};   // the need's trainer key, else its mount vendor; the pet's beast entry
    Place place;               // the beast's spawn; a class trainer's: the spawn the journey was priced to (NQ25)
    std::uint32_t entry{0};    // a class trainer's creature entry, with `place` (NQ25)
    float walkMinutes{-1.0f};  // < 0: none known; a class trainer's: the journey's (NQ7)
    bool safe{false};          // NR3, a sick bot's only: the walk stays in the bot's safe area (Vendor::safe)
};

// A trainer's or mount vendor's spawn that trades with the bot (the map thread's)
struct StopSeen
{
    std::uint32_t entry{0};   // the creature entry
    float walkMinutes{0.0f};  // straight at the run speed; < 0 on another map
    bool safe{false};         // NR3, a sick bot's only (Vendor::safe)
    Place place;              // the spawn: the job prices a class trainer's journey to it (NQ7)
};

struct BagOffer
{
    std::uint32_t item{0};
    std::uint32_t vendor{0};
    float walkMinutes{0.0f};
    std::uint32_t price{0};
    std::uint32_t slots{0};
    std::uint32_t replacedSlots{0};  // the smallest bag it replaces, 0 for an empty bag slot
};

struct Inn
{
    std::uint32_t id{0};
    Place place;
    float yards{0.0f};
    bool fits{false};     // its zone fits the bot's level
    bool usual{false};    // the bind is not far from it: a bind there saves nothing (InterludeInputs.h UsualInn)
    bool safe{false};     // NR3, a sick bot's only: the inn lies in the bot's safe area (Vendor::safe)
    bool capital{false};  // NQ1: it stands in one of the bot's own side's capitals (InnSeen::capital)
    // NQ1: the quests that call the bot back near it, and its home rating (that count, a capital's at least
    // HOME_RATING_MIN): RateInns fills both in the planner job, a harness hands them in
    std::uint32_t quests{0};
    std::uint32_t rating{0};
};

// A lone trip to the giver of a class quest with the unlock bonus (upkeep WU20a)
struct ClassTrip
{
    std::uint32_t quest{0};
    std::uint32_t camp{NO_CAMP};  // the giver's camp: the goal's target
    Place place;                  // the giver
    float travelMinutes{0.0f};
    float count{0.0f};  // its colour's count in quests (Take::PartsOf; questing-4 QU38)
    float bonus{0.0f};  // in quests (ClassQuests::CLASS_BONUS_QUESTS)
};

struct RoutePlan;

// Assembly's roles as AssemblyRules numbers them (any 0, tank 1, healer 2, damage 3); a role mask holds bit 1 << role
// per role its spec fills. The model keeps this copy to stay free of the manager's headers (goal-model-selftest checks
// that both agree)
constexpr std::uint8_t OFFER_ROLE_COUNT = 4;
constexpr std::uint8_t OFFER_SPEC_ROLES = 0x0E;  // tank, healer and damage
// GroupPurposeRules::State's numbers (Snapshot::purposeState): Assembling seeks members; Gathering, the party is
// complete and on its way
constexpr std::uint8_t PURPOSE_ASSEMBLING = 0;
constexpr std::uint8_t PURPOSE_GATHERING = 1;
constexpr std::uint8_t PURPOSE_READY = 2;  // a questing party plays (WS3b: its asker may ask for an elite quest)

// Any takes a bot that fills any role
inline bool OfferRoleFits(std::uint8_t role, std::uint8_t roles)
{
    if (role >= OFFER_ROLE_COUNT)
        return false;
    return role == 0 ? (roles & OFFER_SPEC_ROLES) != 0 : (roles & (1u << role)) != 0;
}

// An open slot of an offer: its role and level band
struct OfferSlot
{
    std::uint8_t role{0};
    std::uint8_t minLevel{1};
    std::uint8_t maxLevel{1};
};

// An assembly offer the bot holds (groups and guilds WS12c, plan section 3.6), copied from the manager's inbox: the
// asker recruits for a purpose, and its current step offers the open slots
struct JoinOffer
{
    std::uint32_t asker{0};        // the asker's guid counter: the Join goal's target
    std::uint32_t serial{0};       // the step's: the answer names it
    std::uint8_t kind{0};          // the purpose's kind (GroupPurposeRules' number): its provider prices joining
    std::uint32_t target{0};       // the purpose's target
    Place place;                   // the meeting place
    float walkMinutes{0.0f};       // the way there by the caller's travel cost; not finite or negative: no way
    float waitMinutes{0.0f};       // the wait there for the party
    std::vector<OfferSlot> slots;  // the open ones
    // Dungeons WD5d, read on the map thread for a dungeon offer only: the tier has the dungeon's map open (the core's
    // disables, which global progression writes), and the asker is a friend or a guild mate of the bot
    bool tierOpen{false};
    bool friendAsker{false};
    // Groups and guilds WS3b, an elite request's (AssemblyMgr::OfferNote): the step that offers it
    // (AssemblyRules::Step: friend, guildmate, within earshot), the asker's worth of the quest in value units and its
    // work in minutes (the Join option's minutes add it: the help is part of the time joining takes), and `credit`: the
    // candidate holds the quest or may take it (its map thread's look)
    std::uint8_t step{0};
    float worth{0.0f};
    float workMinutes{0.0f};
    bool credit{false};
    // Groups-2 GR26b (GR.19), an elite request's, which goes on as a questing group: the bot is on a trip of its own to
    // another continent than the meeting place (QuestGroupRules::OwnTripMap; the map thread's)
    bool apart{false};
};

// Groups and guilds WS3a (plan 3.9 point 8): an elite or group quest the route's party does not hold against
// (EliteQuest::Holds), with the members it lacks (EliteQuest::MissingSlots: any role, the band); GoalRoute::ListNeeds
// finds them, one per quest. WS20b (WS.80): only a quest whose target a node of the route's map holds within the near
// route's reach, at the nearest such node (GoalRoute::PlaceEliteOffers)
struct EliteOffer
{
    std::uint32_t quest{0};
    float worth{0.0f};        // in quests (QuestFields::QuestWorth)
    float workMinutes{0.0f};  // its objectives' work (QuestFields::Detail::SecondsOf), without walks
    std::uint8_t slots{0};    // the members it lacks, > 0, counted at the band's floor (EliteQuest::BandFloor)
    std::uint8_t level{0};    // the party's (its lowest member's): the band's middle, the gap below and above
    Place place{};            // WS20b: the target's node nearest by the route's first search: where the bot asks
    float walkMinutes{0.0f};  // WS20b: the first search's way there
};

// The reasons a provider found for joining (dungeons WD5d): the bot's own quests' worth in quests and each reason
// that counted, as OFFER_REASON_* bits; the decision:offer row of a dungeon offer carries them
constexpr std::uint8_t OFFER_REASON_QUEST = 1;
constexpr std::uint8_t OFFER_REASON_GEAR = 2;
constexpr std::uint8_t OFFER_REASON_FIRST_VISIT = 4;
constexpr std::uint8_t OFFER_REASON_FRIEND = 8;
struct OfferReasons
{
    float quests{0.0f};
    std::uint8_t parts{0};
};

// What joining a purpose of its kind is worth to the bot, in value units, registered by the kind's content plan, and
// the reasons it found. A kind without one is worth nothing, so no bot joins on its own (groups and guilds Part A
// registers none; dungeons WD5d the dungeon's, DungeonOffer.cpp)
using OfferWorth = float (*)(JoinOffer const&, Snapshot const&, OfferReasons&);
constexpr std::size_t OFFER_KINDS = 8;

// The providers by kind: written at startup before any planner job runs, then only read
inline std::array<OfferWorth, OFFER_KINDS>& OfferWorths()
{
    static std::array<OfferWorth, OFFER_KINDS> providers{};
    return providers;
}

// GroupPurposeRules::Kind::EliteQuest's number (the planner registers its provider under it; PlannerService.cpp's
// static_assert checks that both agree)
constexpr std::uint8_t PURPOSE_KIND_ELITE = 3;

// A trait as a share from 0 to 1 (its middle 0.5, also for a bot without traits)
inline float TraitShare(Snapshot const& bot, TraitRules::Trait trait)
{
    return bot.traits ? std::clamp(0.5f * (1.0f + TraitRules::Unit(*bot.traits, trait)), 0.0f, 1.0f) : 0.5f;
}

// The elite request's worth provider (groups and guilds WS3b, WS.32, WS.16): a candidate that holds the quest or may
// take it is paid its own credit, the quest's worth; otherwise a friend or guildmate (the steps friends, guild) the
// worth by its loyalty, a stranger within earshot (the step earshot) the worth by its generosity; a stranger farther
// off nothing. A request without its figures (after a restart) is worth nothing
inline float EliteJoinWorth(JoinOffer const& offer, Snapshot const& bot)
{
    float const worth = std::max(offer.worth, 0.0f);
    if (offer.credit)
        return worth;
    switch (static_cast<AssemblyRules::Step>(offer.step))
    {
        case AssemblyRules::Step::Friends:
        case AssemblyRules::Step::Guild:
            return worth * TraitShare(bot, TraitRules::Trait::Loyalty);
        case AssemblyRules::Step::Earshot:
            return worth * TraitShare(bot, TraitRules::Trait::Generosity);
        default:
            return 0.0f;
    }
}

// EliteJoinWorth as the registered provider: an elite request names no reasons (only a dungeon offer's row carries
// them, dungeons WD5d)
inline float EliteJoinOffer(JoinOffer const& offer, Snapshot const& bot, OfferReasons&)
{
    return EliteJoinWorth(offer, bot);
}

// Profession coverage WPC29: the goal of the session under way (GoalApply::SessionRun), which every plan marks as the
// session option while it runs. Economy EC6b: a gather session is its line in its zone (a catch-up trip's zone, 0 for
// a lap where the bot stood), so a plan whose circuit starts elsewhere (the first stop taken, seen down or re-pruned,
// a level-up) still holds it; skill 0 (a fishing trip): the target alone
struct SessionGoal
{
    GoalKind kind{GoalKind::None};
    std::uint32_t target{0};
    std::uint16_t skill{0};
    std::uint32_t zone{0};
};

// Whether a plan's option (its kind and target; for a gather its line and zone, Option::gatherLine and gatherZone)
// goes on with the session under way
inline bool SessionHolds(SessionGoal const& goal, GoalKind kind, std::uint32_t target, std::uint16_t line,
                         std::uint32_t zone)
{
    if (goal.kind != kind)
        return false;
    return goal.target == target || (kind == GoalKind::Gather && goal.skill && goal.skill == line && goal.zone == zone);
}

// Profession coverage WPC29 (WPC.22): a checkpoint's session: the verdict (SessionRules::Decide), its candidate and
// the chosen skill's reference and value, for the session's rows and its run (GoalApply::StartSession)
struct SessionPlan
{
    SessionRules::SessionVerdict verdict;
    SessionRules::Candidate chosen;  // the verdict's candidate; default when none was chosen
    std::uint32_t reference{0};
    std::uint32_t value{0};
    std::size_t held{0};  // the held professions weighed (0: the bot holds none, its verdict writes no row)
};

// Strength (SG6, PLAN 3.3): what Strength::Choose reads. The job fills the parts and the prices from its needs list
// (StrengthRead.h CompleteParts, MoneyOf; read unset while it has none: training and riding would read fine), the map
// thread copies the bot's memory in (GoalApply::BotGoals::strength) and, with gear far behind, the walk to the nearest
// auctioneer of the bot's side (SG7, Planner::AuctioneerWalkMinutes; none known stays infinite: the buy is bound).
// Dungeons-2 WE9 (WE.6): the job fills the gear remedy's figure, whether an eligible dungeon exists, the best one and
// its party minutes (FillStrengthDungeon, from its own walks); the map thread fills none of it
struct StrengthInputs
{
    bool read{false};
    Strength::Parts parts;
    Strength::Money money;
    float gearWayMinutes{std::numeric_limits<float>::infinity()};
    Strength::Memory memory{};
    bool dungeonOk{false};
    std::uint32_t dungeonId{0};
    float dungeonMinutes{std::numeric_limits<float>::infinity()};
};

// The choice at a checkpoint from its inputs (SG6): a part that reads fine loses its memory first. The job asks it
// too, for the earning's circuit (SG8), so both read the same choice; WE9: gear's dungeon from the job's figure
inline Strength::Choice ChoiceOf(StrengthInputs const& in)
{
    return Strength::Choose(in.parts, in.money, in.gearWayMinutes, Strength::Forget(in.memory, in.parts), in.dungeonOk);
}

// The inputs the Snapshot lacks; the harness fills them, WT16 fills them live
// Dungeons WD5e (plan section 3.4): a dungeon the bot may ask a party for, listed on the map thread for a bot alone,
// alive and without a purpose, or a questing group's asker at Ready (WD26): the catalogue's offered entries in its
// level band (Planner DungeonsOf). The job fills its quests and its walk (FillDungeons)
struct DungeonCandidate
{
    std::uint32_t id{0};  // the catalogue's id: the Dungeon goal's target
    // ToWish's facts for the bot's faction: the tier by the core's disables, read on the map thread; the walk to the
    // meeting place NaN until the job fills it (negative: no way)
    DungeonWish::Dungeon facts;
    Place place;             // the meeting place (DungeonCatalog::MeetingOf, WD.26)
    bool firstVisit{false};  // no run of it finished yet (DungeonVisits)
    bool blocked{false};     // assembly's memory of a failed request (dungeons WD5e-ii)
    bool capped{false};      // the running parties are at the limit (dungeons WE4): the option drops as `cap`
    // The dungeon quests the bot holds or can take there (DungeonWish::QuestsOn), pointing into the job's quest index
    std::vector<DungeonWish::DungeonQuest> quests;
};

// An outdoor PvP area on the bot's map (outdoor-pvp-objectives WOP14), listed on the map thread while world PvP is on.
// AddObjectives adds the bot's own facts (its side, level and traits) to the wish's; the job measures the way
// (FillObjectiveWays)
struct ObjectiveCandidate
{
    Objectives::Area area{Objectives::Area::EasternPlaguelands};
    Place place;              // its nearest point, or its depot for the bot's side
    float walkMinutes{0.0f};  // NaN until the job fills it; negative: no way
    Objectives::WishFacts facts;
    std::uint32_t crowding{0};  // own-side bots at it or on their way beyond the company its places welcome
};

struct Situation
{
    RoutePlan const* route{nullptr};  // PlanGoals builds it (its build function); a harness hands one in
    // Questing-3 QT3a (QT.31, QT.33): the quest index and the node targets are published, so the route's far option is
    // the bot's way on (GoalRoute's far places)
    bool routeMoves{false};
    // Questing-3 QT3b (QT.38): the zones the bot has seen (its explore bits), sorted, for its far places' pick
    std::vector<std::uint32_t> seenZones;
    // The nodes the bot's failed orders keep it from, and those it saw empty (GoalApply::RememberedNodes)
    NodeMemory remembered;
    // Questing-3 QT37 (QT.25): the stop the bot is walking to (GoalApply::UnderWayOf); node 0: none
    UnderWay underWay;
    // Questing-4 QU23b: the node of the bot's running field order (GoalApply::FieldOrderNode), left out of the crowd
    // its route reads (GoalRoute::CrowdOf); 0: none
    std::uint32_t fieldOrderNode{0};
    // Questing-4 QU50 (QU.38): the places that serve the bot's wanted needs, which the route puts first among equal
    // stops and AddErrand takes at hand (NQ32): the map thread's (Planner FillErrandSeen, FillOwnStopsSeen) from the
    // live bags and repair and the last plan's stock and training (GoalPlan::stockWanted, trainingWanted)
    std::vector<WorldTravel::WantedService> wantedServices;
    // Groups-guilds WS18f (WS.65): a questing group's member's places that serve it, one entry per service and place (a
    // vendor's sale, a repairer, a vendor of its stock, its class or riding trainer), which the group's plan picks its
    // service stop from (GroupRoute::ServiceStopOf); the map thread's (WS18g). Empty: no service stop for it
    std::vector<WorldTravel::WantedService> servicePlaces;
    // NQ32: the needs list's wanted stock kinds the gold pays (UpkeepNeeds::PayableKinds) and wanted training
    // (TrainingLevel wanted), NeedBridge's; the vendors and trainers at hand serve them
    StockMask stockWanted{0};
    bool trainingWanted{false};
    std::vector<GrindSpot> spots;
    std::vector<GatherNode> nodes;
    std::vector<ObjectiveCandidate> objectives;
    std::vector<GatherNode> waters;      // fishing trips (professions WR16b, Fish::TripOption): id the water's area
    std::uint32_t gatherRefusedItem{0};  // a wanted material only creatures the bot may not fight give (WR20c)
    float gatherRefusedLevels{0.0f};     // the least levels those creatures are above the bot
    std::uint32_t gatherBagsFull{0};     // the bag fill in percent that refused the gather circuit (WPC9); 0: none
    std::uint32_t gatherUnarmed{0};      // creature stops a bot without a weapon was not offered (WPC10)
    bool questsHeld{false};              // a test's noquest (TestConstraints): no quest goal is offered
    bool fightsHeld{false};              // a test's nofight (TestConstraints): no creature stop is offered
    bool bound{false};  // planner-4 PW1: at or past the no-option bound (GoalApply::AtBound): the stone home is offered
    // Groups-2 GR15 (GR.9): a company member's own need whose wish is going (CompanyRules::Passes): the options of its
    // kind and reason pass the company gate (LeftToCompany); kind None: none
    struct WishGoing
    {
        GoalKind kind{GoalKind::None};
        std::string reason;
    } wishGoing;
    // The questing test's setting (questing WQ37, WQ.50 item 5), copied from the config on the map thread: only the
    // options that serve levelling are kept (GoalBuilder::Add)
    bool questingOnly{false};
    Bags bags;
    CraftQueue stationCraft;  // the errand trip's station craft (WR14b); no session reads it (economy EC42)
    CraftRun craftRun;        // economy EC42: a lagging line's town run (EC15a's worth); none for a sick bot
    OwnStop training;         // NR14: the class trainer
    OwnStop riding;           // the riding trainer, or the mount vendor for a known rank
    OwnStop pet;              // a hunter's beast to tame
    // The stops the own stops' walks come from (NeedBridge::PlaceOwnStops), nearest first: the riding trainers and the
    // vendors that sell a mount for gold within the errand walk; the class trainers of the bot's class on every map,
    // map by map (the bot's map, the bind's, the others), each map's nearest first (NQ7: no walk cut, the job prices
    // the journey)
    std::vector<StopSeen> trainersSeen;
    std::vector<StopSeen> mountVendorsSeen;
    std::vector<StopSeen> classTrainersSeen;
    // The map thread left the list out: the last plan found none of its stops due (Planner FillOwnStopsSeen)
    bool trainersSkipped{false};
    bool mountVendorsSkipped{false};
    std::vector<BagOffer> bagOffers;
    // NQ1: the inns of the town the bot stands in, once it did something there and while its bind is far (Planner
    // FillInnSeen); the home as an inn (the innkeeper it was bound at, else the bind; unset: the snapshot's hearth),
    // whether it lies in the bot's own capital, and its rating (RateInns)
    std::vector<Inn> inns;
    std::optional<Place> homeInn;
    bool homeCapital{false};
    std::uint32_t homeRating{0};
    // Questing-3 QT8 (NR.4), a sick bot's only: whether its walk to a quest's giver or ender (map, x, y, zone, area)
    // keeps to the safe area it stands in, the errands' test (Planner SafeWalk). The map thread sets it with the bot's
    // facts copied in; the route's build calls it (GoalRoute::Build), a sick bot's route then holds only such visits
    std::function<bool(std::uint32_t, float, float, std::uint32_t, std::uint32_t)> sickSafePlace;
    std::uint64_t reserveCopper{0};  // upkeep's reserve (NeedGoalBridge, WU16), unscaled: the model scales it by thrift
    std::uint64_t shortfallCopper{0};  // upkeep's shortfall against its reserve; 0 = none
    // PN32: what a stop's bag purchase keeps back (NeedGoalBridge, UpkeepNeeds::MarketKept), thrift already in it
    std::uint64_t bagKept{0};
    std::string shortKind;  // the largest unpaid need's kind word (NeedShort's src)
    std::string shortText;  // "12g 0s 0c short for journeyman riding", for the goal view
    std::uint32_t bagBudgetPercent{BAG_BUDGET_PERCENT};
    // Class quests (upkeep WU20a, §3.11): the governed rule's inputs, from the map thread and the job
    bool governed{false};                                     // the bot keeps its possessions (GoalInterface.h)
    std::vector<std::uint32_t> knownClassQuestSpells;         // sorted: the table's spells the bot knows
    std::vector<std::uint32_t> givenUpQuests;                 // sorted: QuestLog::Record::givenUp (WU21a, WQ34)
    std::vector<std::uint32_t> setAsideQuests;                // sorted: the route's alone (QuestAside::Returns, QU36)
    std::vector<std::uint32_t> awayQuests;                    // sorted: the route's alone (QuestAway::Held, PT5)
    std::vector<std::uint32_t> trainerTaught;                 // sorted: the table's spells the class trainer teaches
    std::vector<std::pair<std::uint32_t, float>> classBonus;  // PlanGoals fills: (quest, bonus in quests), sorted
    std::vector<ClassTrip> classTrips;                        // PlanGoals fills: one per bonus quest not in the log
    std::vector<std::pair<std::uint32_t, std::uint32_t>> classCrumbs;  // PlanGoals: (quest, its breadcrumb in the log)
    std::vector<ClassQuests::Due> classFailed;  // PlanGoals fills: the failed doable quests to complete (WU21a)
    RouteGaps routeGaps;                        // PlanGoals: the candidates its fills left out for want of a route
    // Assembly (groups and guilds WS12c): the bot's open offers, the roles its spec fills (a mask as OfferRoleFits
    // reads it), whether it is dead, and a test's joins (TestConstraints): each offer it may take is a forced Join
    std::vector<JoinOffer> offers;
    // Dungeons WD5e: the dungeons the bot may ask a party for (AddDungeons); the spec roles are read beside them
    std::vector<DungeonCandidate> dungeons;
    std::optional<Place> city;  // the asker's step city (WS12e): the nearest of Snapshot::cities by the route
    std::uint8_t specRoles{0};
    bool dead{false};
    bool joinsForced{false};
    // Strength SG7 (SG.5): the plan is asked at a checkpoint whose strength choice no plan has made yet
    // (GoalApply::BotGoals::strengthDue); strength is chosen only then
    bool strengthAsked{false};
    StrengthInputs strength;
    // Profession coverage WPC29 (WPC.22): the plan is asked at a checkpoint whose session no plan has chosen yet
    // (GoalApply::BotGoals::sessionDue); a session is chosen only then (GoalBuilder::ChooseSession). The map thread
    // and the job fill the orders since the last session and the held professions with their references; the
    // builder adds the level, the drive, the interest, sickness, the bags and the candidates from its own options
    bool sessionAsked{false};
    SessionRules::SessionInput session;
    // The session under way (GoalApply::SessionRun): its goal stays the session option in every plan until it ends
    std::optional<SessionGoal> sessionGoal;
    // Strength SG8 (PLAN 3.6): the circuit an earning Choose named walks (Strength::EarnCircuit), kept apart from the
    // profession's gather option in nodes; none when no earning was chosen or no circuit fetches copper
    std::optional<GatherNode> earn;
    bool noDraw{false};     // questing-4 QU49: the constraint nodraw, the route draws nothing
    bool nearSpent{false};  // groups and guilds WS18h-c: the constraint nearspent, the group's near route reads spent
    // Groups and guilds WS3a: the route's elite offers (RoutePlan::eliteOffers) and the expected wait for the members
    // they lack (Playerbots.QuestGroup.EliteFillSeconds); the live planner job hands in none until WS3b's executor
    std::vector<EliteOffer> eliteOffers;
    float eliteFillMinutes{0.0f};
    // WS3b: the live job copies the route's elite offers into eliteOffers (PlanGoals, AsksElite), but none of the
    // quests assembly's memory refuses the bot (eliteAsked, sorted; WS20b: EliteAskedOf the published FailedMemory
    // blocks, the one memory), so a failed ask is not made again until that memory ends
    bool eliteLive{false};
    std::vector<std::uint32_t> eliteAsked;
    // WS20b (WS.80): the band's gap below and above the party's level, the join rule's
    // (Playerbots.QuestGroup.LevelGap, the live job's; its default here): the slots are counted at its floor
    std::uint8_t eliteGap{4};
};

// The member that asks for its questing group (WS3b, dungeons WD26): the asker of the group's purpose at Ready
// (assembly adds to its group); never another member, so one group asks once
inline bool AsksForGroup(Snapshot const& bot)
{
    return bot.purpose && bot.purposeKind == PURPOSE_KIND_QUESTING && bot.purposeAsked &&
           bot.purposeState == PURPOSE_READY;
}

// Who may ask for an elite quest's missing members (groups and guilds WS3b): a lone bot without a purpose, or its
// questing group's asker
inline bool AsksElite(Snapshot const& bot)
{
    if (!bot.purpose)
        return bot.groupSize == 0;
    return AsksForGroup(bot);
}

// Groups-guilds WS20a (WS.77): the bot's questing group plays (Questing at Ready) and holds it against no offer: the
// member, its asker too, takes one like a lone bot and leaves the group at the take. A questing group that asks for
// itself (reopened as an elite request) is no longer at Ready
inline bool PlaysInQuestingGroup(Snapshot const& bot)
{
    return bot.purpose && bot.purposeKind == PURPOSE_KIND_QUESTING && bot.purposeState == PURPOSE_READY;
}

// The candidate's own check of an offer (groups and guilds WS12c, plan section 3.6): nullptr when the bot may take it,
// else the decline's reason. Alive and not sick, held by no purpose, in no group (assembly never adds a grouped bot)
// but a questing group that plays (PlaysInQuestingGroup), on no trip of its own apart from an elite request's place,
// and one open slot holds both the bot's level and a role its spec fills
inline char const* OfferRefusal(JoinOffer const& offer, Snapshot const& bot, Situation const& situation)
{
    if (situation.dead)
        return "dead";
    if (bot.sickMs > 0)
        return "sick";
    bool const playing = PlaysInQuestingGroup(bot);
    if (bot.purpose && !playing)
        return "purpose";
    if (bot.groupSize && !playing)
        return "grouped";
    if (offer.apart)
        return "apart";

    bool inBand = false;
    for (OfferSlot const& slot : offer.slots)
    {
        if (bot.level < slot.minLevel || bot.level > slot.maxLevel)
            continue;
        inBand = true;
        if (OfferRoleFits(slot.role, situation.specRoles))
            return nullptr;
    }
    return inBand ? "role" : "level";
}

// What a bot sets out to do: the one value an option, a goal in a slot and a bridge order all carry
struct Goal
{
    GoalKind kind{GoalKind::None};
    std::uint32_t target{0};
    TargetType targetType{TargetType::Default};
    Place place;
    float minutes{0.0f};  // travel and action
    float valuePerMinute{0.0f};
    std::string reason;
    float takes{0.0f};  // a gather circuit's or fishing trip's estimate (GatherNode): the row WR25a writes at its start
    float units{0.0f};  // dungeons WD5e-ii: a Dungeon goal's quests in takes, its worth in units (its request's row)
    float fightMinutes{0.0f};
    bool observed{false};  // GatherNode::observed: the estimate's minutes from the observed rate
    // NQ1: a hearth goal's home ratings, the inn's and the present home's (AddHearth): the bind entry's inn row
    std::uint16_t innRating{0};
    std::uint16_t homeRating{0};
    // NQ25: a training goal's trainer, the creature the journey was priced to (its spawn is `place`): the errand's
    // first stop
    std::uint32_t trainerEntry{0};
    // NQ33: the copper the trip needs (a bag's offer price, the cheapest repair); 0 = none, gold never lifts its hold
    std::uint32_t price{0};
    // Groups and guilds WS3a, WS3b: an EliteQuest goal's request (EliteOffer): the members it lacks, the band's middle
    // level (the party's; WS20b: the band is the level gap below and above it) and the quest's work in minutes, which
    // the request carries to its candidates
    std::uint8_t slots{0};
    std::uint8_t bandLevel{0};
    float workMinutes{0.0f};
};

// A goal with the numbers that rank it
struct Option : Goal
{
    float xp{0.0f};
    float copper{0.0f};     // valued by the need factor
    float itemWorth{0.0f};  // copper, valued at the neutral exchange
    float expected{0.0f};   // already in value units: a circuit's value, saved time, avoided risk
    float risk{1.0f};       // multiplier
    float crowd{1.0f};      // multiplier
    float traitFactor{1.0f};
    float value{0.0f};
    float bonus{0.0f};  // the class-quest unlock bonus in valuePerMinute (AddClassQuests): a class quest's option
    // Ranks above everything and replaces any goal; no need: a sick bot's rest (AddSickRest), a test's or a purpose's
    // join (AddOffers, AddOwnJoin), a bind in the town the bot visits (NQ1, AddHearth: it waits for a running
    // interlude)
    bool forced{false};
    // NQ29 (NQ.17): the level of the needs the option answers (an errand: the highest of its parts). Pressing and
    // blocking rank right after forced and replace any goal but themselves: blocking ends an order under way now,
    // pressing unless little of its quest is left (ReplanDecision). Wanted ranks by its kind and is made only where it
    // rides on a stop at hand (AddErrand: the sale at hand). AddErrand makes one errand option, so one option at most
    // is pressing or blocking, and AddHearth makes none beside it
    NeedLevel level{NeedLevel::None};
    // The sick gate's facts (NR3, NR.4): the option starts no fight, and every stop of its route keeps to the safe area
    // (Upkeep::SafeLeg). Only the options that set both pass while the bot is sick; a healthy bot's ignore them
    bool peaceful{false};
    bool safeStops{false};
    // Questing-4 QU37 (Top 4): the bot's profession or interest names the option's kind (a gathering profession its
    // gathers, the fishing skill or the Fishing interest its fishing trips, its liking for a fight an objective): it
    // leads the kinds without quest work
    bool ownInterest{false};
    // The sickness rest while another option passed the sick gate (AddSickRest, NR.4): the plan's fallback, last
    bool fallback{false};
    // Questing-4 QU37c: a gather of the bot's gathering profession or a fishing trip of its fishing skill, which a
    // checkpoint may take as variation (Ranked::variation)
    bool profession{false};
    // Strength (SG6): the option is the remedy Strength::Choose named at this checkpoint (Ranked::strength). The needs'
    // own trainer or riding trip keeps its due place; a buy trip (SG7) or an earning (SG8) ranks as Tier::Strength
    bool strength{false};
    // Profession coverage WPC29 (WPC.22): the profession session the checkpoint chose (Ranked::session), or the one
    // under way (Situation::sessionGoal): it ranks as Tier::Session, above the quest goal
    bool session{false};
    // Economy EC6b: a gather's line and zone (GatherNode::skill, zone), the session's identity (SessionHolds)
    std::uint16_t gatherLine{0};
    std::uint32_t gatherZone{0};
    std::vector<std::string> traitNotes;
};

// NQ8 (NQ.10): a vendor within a stop's join distance of the bot (WorldTravel::STOP_JOIN_YARDS at its run speed)
// opens no trip: the errand trip prices it by its walk and visit, so its sale needs no bag pressure
inline bool AtHand(float walkMinutes, float runSpeed)
{
    return runSpeed > 0.0f && walkMinutes >= 0.0f &&
           walkMinutes <= WorldTravel::WalkMinutes(WorldTravel::STOP_JOIN_YARDS, runSpeed);
}

// A ranked errand for a need whose service stands at hand (an errand's minutes are its walk and visit): the
// opportunity a replan picks up (Delta::needAtHand), so a bot handing in beside a vendor, a repairer or its trainer
// sells, repairs, restocks or trains before its route goes on (NQ32; a sale's alone before)
inline bool NeedAtHand(Option const& option, float runSpeed)
{
    return option.kind == GoalKind::Errand && option.level >= NeedLevel::Wanted &&
           AtHand(option.minutes - VISIT_MINUTES, runSpeed);
}

constexpr char const* ROUTE_REASON = "route";  // the option of the quest route (its target type is its own)
// Questing-3 QT3a (QT.31): the option of the best far route, its target the far node (the near route's is 0)
constexpr char const* ROUTE_FAR_REASON = "route_far";
// Dungeons WD5e: the asker's Dungeon option, its reason of its own its dungeon quests (the gear reason is strength's)
constexpr char const* DUNGEON_QUESTS_REASON = "quests";
// Dungeons-2 WE9 (WE.6): strength's gear remedy, gear far behind; equals DungeonAsk::REASON_GEAR
constexpr char const* DUNGEON_GEAR_REASON = "gear";
// LT1a: a grind or a kill circuit a bot in its first zone is not offered (FarTaste::InFirstZone)
constexpr char const* FIRST_ZONE_REASON = "first_zone";

// <kind>:<target>, the target with its type where the kind does not say it (money:spot_7, move_zone:camp_21)
inline std::string ChoiceWord(Goal const& option)
{
    std::string word = std::string(KindWord(option.kind)) + ":";
    if (option.targetType != TargetType::Default && option.targetType < TargetType::Count)
        word += std::string(TARGET_WORDS[static_cast<std::size_t>(option.targetType)]) + "_";
    return word + std::to_string(option.target);
}

inline bool SameTarget(Goal const& a, Goal const& b)
{
    return a.kind == b.kind && a.target == b.target && a.targetType == b.targetType;
}

struct Dropped
{
    GoalKind kind{GoalKind::None};
    std::uint32_t target{0};
    std::string reason;
};

// A plan's answer to one offer (groups and guilds WS12c): no reason when its Join option stands in the ranking (a take
// when the plan follows it), else why the bot declines: OfferRefusal's, no_way, or what Add dropped it for (no_value:
// no provider prices the kind)
struct OfferAnswer
{
    std::uint32_t asker{0};
    std::uint32_t serial{0};
    float worth{0.0f};  // the provider's; a test's joins: the forced option's value
    std::string reason;
    std::uint8_t kind{0};  // the offer's purpose kind and target, set for every answer (dungeons WD5d)
    std::uint32_t target{0};
    OfferReasons reasons;  // the provider's; none where it was not asked (a refusal, no_way, a test's joins)
};

// Strength (SG6): a checkpoint's choice and the parts it read. The plan taken forgets the parts that read fine in the
// bot's own memory too (GoalApply::TakePlan), the strength goal's end remembers the choice with these parts
struct StrengthPlan
{
    Strength::Choice choice;
    Strength::Parts parts;
};

struct Ranked
{
    bool ok{false};
    std::string failure;
    Need need;
    std::uint64_t shortfallCopper{0};  // the situation's, carried for NeedShort and the goal view
    std::string shortKind;
    std::string shortText;
    std::uint32_t considered{0};
    std::vector<Option> options;  // the first RANK_KEEP in the order of kinds (RankBefore), best first
    std::vector<Dropped> dropped;
    // A sick bot's plan whose best option passed the sick gate (NR3): the sickness rest yields to it
    // (GoalApply::OnFreshPlan)
    bool sickGoal{false};
    std::vector<OfferAnswer> offerAnswers;  // one per offer of the situation, in its order
    // Questing-4 QU37c: the best option of the bot's profession (Option::profession), kept beside the first RANK_KEEP,
    // and the bot's chance to take it as variation at a checkpoint (VariationChance); none: no draw
    std::optional<Option> variation;
    float variationChance{0.0f};
    // Groups-2 GR15 (GR.9, plan 3.3): a company member's first-ranked option outside the company set, when it ranks
    // before every kept option: the member's wish (WantOf, CompanyRules::WishOf); none: no wish from its own plan
    std::optional<Option> wish;
    std::optional<StrengthPlan> strength;  // asked at a checkpoint with the parts read (GoalBuilder::ChooseStrength)
    std::optional<SessionPlan> session;    // WPC29: asked at a checkpoint, chosen or why none (ChooseSession)
};

struct RiskInput
{
    float levelsAbove{0.0f};
    float eliteShare{0.0f};
    float deaths{0.0f};
    float enemyShare{0.0f};
};

// Questing-3 QT3a (QT.31, QT.36, PLAN 3.2 point 10): a far route's move as the bot counts it (FarTaste::WorthOfMove),
// GoalRoute::Build's: the zone of its far stop's node (NodeZones), the trip (the far stop's walk), whether the bot has
// not seen the zone, the zone's content in worth (QuestFields::ZoneContents), the bot's taste for the zone, and the
// move's figures. perMinute 0: a move worth nothing (no zone, no content or no stay), no option. QT5a (QT.46): the zone
// the bot stands in and its race bias (the divisor of the destination's), the explorer's factor (the choice's only)
// and the worth per minute without the zone's factors (the `near` option row's reading)
struct FarMove
{
    std::uint32_t zone{0};
    std::uint32_t standZone{0};
    float tripMinutes{0.0f};
    float countedTrip{0.0f};  // the trip as the bot counts it (FarTaste::CountedTrip)
    float content{0.0f};
    float contentMinutes{0.0f};  // T: the minutes the content lasts at the route's rate, capped
    float taste{1.0f};
    float zoneFactor{1.0f};  // FarTaste::MoveFactor: unseen, the race biases of the destination over the stand
    float explorer{1.0f};    // FarTaste::ExplorerFactor: AddFarRoute's choice, not the worth
    float standBias{1.0f};
    float draw{1.0f};  // planner-4 PW5: zoneFactor's zone draws (FarTaste::MoveWorth::draw), for the option rows
    bool unseen{false};
    float plainPerMinute{0.0f};
    float perMinute{0.0f};
};

// Dungeons WD26 (WD.32): what a questing group's plan (GroupRoute::Build) tells its asker's dungeon option: the members
// it planned, their level range and the dungeon quests any of them holds or can take. A bot's own route has none
struct RouteParty
{
    std::uint8_t members{0};
    std::uint8_t minLevel{0};
    std::uint8_t maxLevel{0};
    std::vector<DungeonWish::PartyQuest> dungeonQuests;
};

// Planner-3 PV8: a route compared for the first stop (NodeRoute::ComparedRoute), for the `compared` rows: its first
// stop, the next two (node 0 for none), its worth at the common time, its whole worth and minutes
struct RouteCompared
{
    std::uint32_t node{0};
    std::uint32_t next{0};
    std::uint32_t next2{0};
    QuestOrderWord word{QuestOrderWord::Field};
    float worthAtCommon{0.0f};
    float worth{0.0f};
    float minutes{0.0f};
    bool taken{false};
};

// The quest route (questing WQ18a): NodeRoute.h's plan as a plan of goals carries it, plain data (GoalRoute.h makes
// the one from the other). Its orders in walk order; none: no route
struct RoutePlan
{
    std::vector<QuestOrder> orders;
    float worth{0.0f};              // the stops' worth, in the plan's value units
    float minutes{0.0f};            // the walks and the stays
    std::uint32_t walkCalls{0};     // the route searches it asked (one per step)
    std::uint32_t yellowTakes{0};   // PN22: the yellow quests to take on the bot's map (the log's green rule)
    std::uint32_t deadlyFields{0};  // QS16b: nodes priced with a needed row on deadly ground
    // Questing-2 QS24c: the route's gap (NodeRoute::Plan): the open needs that are not wide and that no node holds,
    // each quest and objective once, with its count left
    std::vector<QuestOrderNeed> unreached;
    bool noWay{false};     // QS24c: the first step's search failed (no graph node near the bot, ...): no route
    bool cutShort{false};  // QS24d: a later step's search failed: the orders are the stops found before it
    // Questing-3 QT8: built for a sick bot (Situation::sickSafePlace): its orders are only hand-ins and takes at givers
    // and enders in the bot's safe area, so the route starts no fight and keeps to that area (the sick gate's facts)
    bool safeVisits{false};
    // Questing-3 QT34: what the tie decided of the first stop (NodeRoute::TieWord: 0 nothing, 1 work at hand, 2 yellow
    // hand-ins, 3 the shorter walk), the `route` row's ref
    std::uint8_t tie{0};
    // NodeRoute::Plan::tieService and its yards: what a tie decided by a wanted need counted on
    std::optional<WorldTravel::WantedService> tieService;
    float tieServiceYards{0.0f};
    std::vector<RouteCompared> compared;  // planner-3 PV8: the routes compared for the first stop, none without one
    // Questing-3 QT2 (QT.31, QT.32): the far places' routes (NodeRoute::Plan::farRoutes; no member is named `far`, an
    // empty macro of the Windows headers), best first; each one's first order is its far stop, whose walk is the trip.
    // Only a test's depth asks for them (GoalRoute::Depth::farPlaces)
    std::vector<RoutePlan> farRoutes;
    FarMove move;  // a far route's (QT3a); the near route's stays empty
    // Planner-2 PT4 (PT.1): on the far route the move's rate picks only (NodeRoute::Plan): the hand-in stops before
    // its trip in walk order, and the ready quests priced for them, those taken first, then those left
    std::vector<QuestOrder> handInStops;
    std::vector<FarHandIn> handIns;
    // Groups and guilds WS3a: the elite and group quests the route's party lacks the strength for (EliteOffer)
    std::vector<EliteOffer> eliteOffers;
    RouteParty party;  // dungeons WD26: a group's plan's members
};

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
    Offer,       // an assembly offer taken (Join)
    Need,        // a need its own rule offers, in a fixed order: rest, errand, bag, hearth
    ClassQuest,  // the near route that takes a class quest, a lone trip to a class quest's giver (QT.36)
    Strength,    // the remedy Strength::Choose names at a checkpoint (strength SG.5, QU.25): Option::strength
    Session,     // a profession session a checkpoint chose, ahead of the next quest order (WPC.22): Option::session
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
    {Tier::Interest, 0}}};  // objective: first with a reason of the bot's own, else last (KindPlaceOf)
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
    if (option.kind == GoalKind::Quest && (option.targetType == TargetType::Camp || option.bonus > 0.0f))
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
            if (option.reason == ClassQuests::REASON_WORD)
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
    GoalBuilder(Snapshot const& bot, Situation const& situation)
        : _bot(bot), _situation(situation), _model(Prepare(bot, situation))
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
        AddOffers();
        AddEliteQuests();
        AddOwnJoin();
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
            option.reason == BOUND_HEARTH_REASON || PassesGroup(option))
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
    // group). O(1)
    bool LeftToCompany(Option const& option) const
    {
        if (!_bot.purpose || _bot.purposeKind != PURPOSE_KIND_COMPANY || Sick() || option.kind == GoalKind::SickWait)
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
                return option.reason == "bags_full" || option.reason == "bags_full_vendor_near" ||
                       option.reason == "repair" || option.reason == STOCK_REASON || OwnStopReason(option.reason) ||
                       option.reason == BOUND_HEARTH_REASON;
            default:
                return false;
        }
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
    // QT.36), so its figure counts among class quests only. The kept near route carries the class quests it takes
    // (questing-3 QT5a part D: an order expects the quest's take), its figure raised by their unlock bonus over its
    // minutes; a quest it does not take is a lone trip to the giver's camp, worth its colour's count and bonus (in
    // quests, questing-4 QU38) over the trip. A quest whose breadcrumb is in the log has no trip, and the route that
    // hands the breadcrumb in carries it (planner PN30; FillClassQuests). Sick bots drop both (Add)
    void AddClassQuests()
    {
        if (_situation.classBonus.empty())
            return;
        RoutePlan const* route = _routed ? _situation.route : nullptr;
        auto const& crumbs = _situation.classCrumbs;
        // the route takes the quest, or hands in the breadcrumb that opens it
        auto const takes = [route, &crumbs](std::uint32_t quest)
        {
            auto const meets = [quest, &crumbs](QuestOrderNeed const& need)
            {
                if (need.objective == ORDER_TAKE)
                    return need.quest == quest;
                return need.objective == ORDER_HAND_IN &&
                       std::find(crumbs.begin(), crumbs.end(), std::make_pair(quest, need.quest)) != crumbs.end();
            };
            return route && std::any_of(route->orders.begin(), route->orders.end(), [&meets](QuestOrder const& order)
                                        { return std::any_of(order.expected.begin(), order.expected.end(), meets); });
        };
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
            if (takes(trip.quest) || std::find(camps.begin(), camps.end(), trip.camp) != camps.end())
                continue;
            camps.push_back(trip.camp);
            Option option;
            option.kind = GoalKind::Quest;
            option.target = trip.camp;
            option.targetType = TargetType::Camp;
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

    // A place on another map says so in the option's reason (planning WN1b; delivery_other_map is the delivery's)
    void MarkOtherMap(Option& option) const
    {
        if (option.place.map != _bot.position.map)
            option.reason += "_other_map";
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
    // closed tier, an unoffered one, a lockout, no way, and a request assembly's memory or the party cap blocks. Its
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
            if (candidate.capped)
            {
                // WE4: a wish the party cap held back, counted as a drop (only a real option: no count of candidates)
                option.target = candidate.id;
                Drop(option, CAP_REASON);
                continue;
            }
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
        RoutePlan const* best = BestFarRoute(route, _bot.race, _bot.level);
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
    WorldTravel::WantedService const* ServiceAtHand(NeedLevel repairLevel) const
    {
        std::pair<WorldTravel::ErrandKind, bool> const wanted[] = {
            {WorldTravel::ErrandKind::Repair, repairLevel >= NeedLevel::Wanted},
            {WorldTravel::ErrandKind::Shop, _situation.stockWanted != 0},
            {WorldTravel::ErrandKind::Train, _situation.trainingWanted}};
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

    void AddErrand()
    {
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
        bool const repair = known(repairer) && repairer.repairs && repairLevel >= NeedLevel::Pressing &&
                            repairer.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES;
        // The craft queue counts only when the errand rules would take its station stop: its worth in copper above the
        // round trip of a trip of its own (WorldTravel::RoundTripCost, the most PlanTrip prices it by; WR14b run 2: a
        // chosen craft errand whose stop the errand plan then refused as detour_not_worth)
        WorldTravel::SlotRates const rates = Rates();
        CraftQueue const& queue = _situation.stationCraft;
        bool const craft = queue.worth > 0.0f && queue.walkMinutes >= 0.0f &&
                           queue.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES && _model.need.exchange > 0.0f &&
                           queue.worth / _model.need.exchange > WorldTravel::RoundTripCost(rates, queue.walkMinutes) &&
                           (!sick || queue.safe);
        // Economy EC42 (EC.12): a lagging line's town run opens its trip by the same rule, its worth (EC15a's
        // CraftTownOf) above the round trip to the farthest stop it needs; it takes the station queue's place (the
        // queued craft is the run's fallback, ProvideCraft's Held). Not for a sick bot (the fill gives it none)
        CraftRun const& run = _situation.craftRun;
        bool const townRun = !sick && run.worthCopper > 0.0f && run.walkMinutes >= 0.0f &&
                             run.walkMinutes <= WorldTravel::ERRAND_MAX_WALK_MINUTES && _model.need.exchange > 0.0f &&
                             run.worthCopper > WorldTravel::RoundTripCost(rates, run.walkMinutes);
        NeedLevel const bagsLevel = ErrandBagsLevel(_bot, bags, W());
        // The level a sick bot's stone errand answers (AddSickHearthErrand): bags with nothing to sell ask no trip
        NeedLevel const sickLevel = std::max(repairLevel, bags.sellableSlots ? bagsLevel : NeedLevel::None);
        // NR14 (NR.14): the stops of their own upkeep makes due, in the needs' fixed order (training, riding, the pet);
        // the first known one names the trip when nothing above does, the trip takes the others as any trip does. The
        // tame fights: a sick bot or one under a test's nofight is not offered it (NR.4)
        OwnStop const* const owns[] = {&_situation.training, &_situation.riding, &_situation.pet};
        char const* const ownReasons[] = {TRAINING_REASON, RIDING_REASON, PET_REASON};
        std::size_t first = std::size(owns);
        std::uint32_t ownDue = 0;
        bool strengthStop = false;  // the trip takes the visit Choose named (SG6): it is the strength option
        for (std::size_t i = 0; i < std::size(owns); ++i)
        {
            OwnStop const& stop = *owns[i];
            if (!stop.due)
                continue;
            if (owns[i] == &_situation.pet && (sick || _situation.fightsHeld))
            {
                ++_ranked.considered;
                _ranked.dropped.push_back({GoalKind::Errand, stop.target, sick ? SICK_REASON : NOFIGHT_REASON});
                continue;
            }
            if (stop.walkMinutes < 0.0f || !std::isfinite(stop.walkMinutes) || (sick && !stop.safe))
                continue;
            ++ownDue;
            first = std::min(first, i);
            strengthStop = strengthStop || StrengthStop(i);
        }
        // NQ32 (NQ.18): a wanted need whose service stands at hand rides on the stop the bot makes anyway: an errand at
        // the level wanted, picked up at an order's end and never ending one (ReplanDecision). The sale is the branch
        // below (its slots pay the stop); a sick bot's stops are its safe ones above
        WorldTravel::WantedService const* const atHand = sick ? nullptr : ServiceAtHand(repairLevel);
        if (!known(bags.vendor) && !repair && !craft && !townRun && !ownDue && !atHand)
        {
            if (sick)
                AddSickHearthErrand(sickLevel, rates);
            return;
        }

        Option option;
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
        if (known(bags.vendor) &&
            (bagsLevel >= NeedLevel::Pressing || (vendorAtHand && bagsLevel >= NeedLevel::Wanted)))
        {
            WorldTravel::TripInput in;
            in.Rates = rates;
            in.FreeSlots = _bot.bagFree;
            in.SellableSlots = bags.sellableSlots;
            in.WalkMinutes = bags.vendor.walkMinutes;
            in.MinutesToNextStop = bags.minutesToNextStop;
            bool const worth =
                vendorAtHand ? bags.sellableSlots &&
                                   BagsSaved(rates) > WorldTravel::DetourCost(rates, bags.vendor.walkMinutes, false)
                             : WorldTravel::TripWorthIt(in);
            if (worth)
            {
                option.expected += BagsSaved(rates) * _model.need.exchange;
                option.level = bagsLevel;
                option.reason = bags.vendor.walkMinutes <= NEAR_VENDOR_MINUTES ? "bags_full_vendor_near" : "bags_full";
                if (std::abs(W().orderliness) >= NOTICEABLE_UNIT)
                    option.traitNotes.emplace_back(W().orderliness > 0.0f ? "orderly" : "untidy");
            }
        }
        if (repair)
        {
            option.level = std::max(option.level, repairLevel);
            if (option.reason.empty())
            {
                option.reason = "repair";
                option.price = _bot.repairCheapest ? _bot.repairCheapest : _bot.repairCost;
                option.target = repairer.id;
                option.minutes = repairer.walkMinutes + VISIT_MINUTES;
            }
        }
        // A lagging line's town run (economy EC42): its worth in value units; a trip of its own names no vendor, the
        // errand entry plans the run's stops (CraftTownOf there too)
        if (townRun)
        {
            option.expected += run.worthCopper * _model.need.exchange;
            if (option.reason.empty())
            {
                option.reason = "craft";
                option.target = 0;
                option.minutes = run.walkMinutes + VISIT_MINUTES;
            }
        }
        // The craft queue (professions WR14b): its net worth; a trip of its own names no vendor, the errand entry plans
        // the station stop (the craft errand's own detour rule)
        else if (craft)
        {
            option.expected += queue.worth;
            if (option.reason.empty())
            {
                option.reason = "craft";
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
                option.reason = ownReasons[first];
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
            // It ranks by its level (Tier::Need); its worth is the errand rules' for a need that joins a stop
            // (JOIN_WORTH), no price in experience (NQ.16)
            option.expected = std::max(option.expected, WorldTravel::JOIN_WORTH * _model.need.exchange);
            option.target = atHand->Entry;
            option.minutes =
                WorldTravel::WalkMinutes(WorldTravel::Yards(Here(), atHand->Place), _bot.runSpeed) + VISIT_MINUTES;
            if (atHand->Kind == WorldTravel::ErrandKind::Repair)
            {
                option.reason = "repair";
                option.price = _bot.repairCheapest ? _bot.repairCheapest : _bot.repairCost;
            }
            else if (atHand->Kind == WorldTravel::ErrandKind::Shop)
                option.reason = STOCK_REASON;
            else
            {
                option.reason = TRAINING_REASON;
                option.trainerEntry = atHand->Entry;
                option.place = {atHand->Place.MapId, atHand->Place.X, atHand->Place.Y, atHand->Place.Z};
            }
        }
        if (!option.reason.empty())
            Add(std::move(option), {});
        else if (sick)
            AddSickHearthErrand(sickLevel, rates);
    }

    // Strength SG7 (PLAN 3.4): the buy trip Choose named, an errand of its own with one stop, the nearest auctioneer of
    // the bot's side (the errand entry plans it, ErrandOrder::strengthGear), its way the choice's. Its tier ranks it;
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
        option.reason = STRENGTH_GEAR_REASON;
        option.minutes = _ranked.strength->choice.minutes + VISIT_MINUTES;
        option.peaceful = true;
        option.expected = BandRate() * option.minutes;
        Add(std::move(option), {});
    }

    // Dungeons-2 WE9 (WE.6, plan 3.6): the dungeon Choose named for gear far behind, the candidate of the job's figure
    // (FillStrengthDungeon), asked through the request entry the quest reason uses with the reason `gear`. Its worth is
    // the joiner's gear part (DungeonWish::GearOption, no loot worth), its minutes the party's. A lone bot's alone:
    // none with a live purpose (a questing one too) or in a group, dead or sick. The rule is checked again here, so a
    // figure that no longer holds (capped, blocked, outside Eligible) makes no option
    void AddStrengthDungeon()
    {
        if (!_ranked.strength || _ranked.strength->choice.remedy != Strength::Remedy::Dungeon || Sick() ||
            _situation.dead || _bot.purpose || _bot.groupSize)
            return;

        std::uint32_t const id = _situation.strength.dungeonId;
        auto const candidate = std::find_if(_situation.dungeons.begin(), _situation.dungeons.end(),
                                            [id](DungeonCandidate const& listed) { return listed.id == id; });
        if (candidate == _situation.dungeons.end() || candidate->capped)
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
        option.reason = SICK_HEARTH_REASON;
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
        option.reason = BOUND_HEARTH_REASON;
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
        for (BagOffer const& offer : _situation.bagOffers)
        {
            Option option;
            option.kind = GoalKind::BuyBag;
            option.target = offer.item;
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
            option.reason = "bag_worth_price";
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
    // meeting place, its minutes the way there and the wait, its worth the kind's provider's, so it competes with the
    // bot's other goals by worth per minute. A test's joins makes each a forced option at the band's rate (a value
    // without a provider). Every offer gets its answer (Ranked::offerAnswers)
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
            option.reason = "offer";
            if (char const* const refusal = OfferRefusal(offer, _bot, _situation))
                answer.reason = refusal;
            else if (!std::isfinite(offer.walkMinutes) || offer.walkMinutes < 0.0f || !std::isfinite(option.minutes))
                answer.reason = "no_way";
            else if (_situation.joinsForced)
            {
                float const rate = BandRate();
                option.forced = true;
                option.reason = "joins";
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
        option.reason = gathering ? "gathering" : "city";
        option.forced = true;
        option.expected = rate * option.minutes;
        option.value = option.expected;
        option.valuePerMinute = rate;
        ++_ranked.considered;
        _options.push_back(std::move(option));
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
        for (Option& option : _options)
        {
            if (_ranked.options.size() >= RANK_KEEP)
                break;
            bool const seen = std::any_of(_ranked.options.begin(), _ranked.options.end(),
                                          [&option](Option const& kept) { return SameTarget(kept, option); });
            if (!seen)
                _ranked.options.push_back(std::move(option));
        }
        // While sick the only rest is the sickness rest (AddSickRest): any other best option passed the sick gate
        _ranked.sickGoal = Sick() && !_ranked.options.empty() && _ranked.options.front().kind != GoalKind::SickWait;
        // GR15 (plan 3.3): the first-ranked outside option is the member's wish when it ranks before every kept one
        if (_outside && (_ranked.options.empty() || RankBefore(*_outside, _ranked.options.front())))
            _ranked.wish = std::move(_outside);
        _ranked.ok = true;
        return std::move(_ranked);
    }

    Snapshot const& _bot;
    Situation const& _situation;
    Model const _model;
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
inline Ranked Rank(Snapshot const& bot, Situation const& situation) { return GoalBuilder(bot, situation).Run(); }

struct GoalPlan
{
    Ranked ranked;
    std::vector<std::pair<std::uint32_t, float>> classBonus;  // the class quests with the unlock bonus (WU20a)
    std::vector<ClassQuests::Due> classFailed;  // failed doable class quests: the map thread completes them (WU21a)
    RoutePlan route;                            // the quest route (questing WQ18a)
    // The gather circuit offered (professions WR13b): its stops in walk order, herb stops among them and laps
    std::vector<std::uint32_t> gatherStops;
    std::uint32_t gatherHerbStops{0};
    std::uint32_t gatherLaps{1};
    // Strength SG8: the earning's circuit (Situation::earn), its stops in walk order (walked until the earning ends)
    std::vector<std::uint32_t> earnStops;
    std::uint32_t gatherRefusedItem{0};  // Situation::gatherRefusedItem: the map thread's skip row (WR20c)
    float gatherRefusedLevels{0.0f};
    std::uint32_t gatherBagsFull{0};  // Situation::gatherBagsFull: the map thread's skip row (WPC9)
    std::uint32_t gatherUnarmed{0};   // Situation::gatherUnarmed: the map thread's skip row (WPC10)
    RouteGaps routeGaps;              // the candidates the plan's goals left out for want of a route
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

// The way to a class quest's giver (upkeep WU39): Yes with the trip to the nearest indexed giver in a camp the travel
// cost reaches (straight walking on the bot's map without one), No when the quest has no such giver or every search
// found no way (TRAVEL_NO_ROUTE), Unknown when a search was cut short (TRAVEL_CAPPED) or, with no travel cost (the
// graph not ready), the giver is on another map: no verdict, so the quest is not failed for it
inline ClassQuests::Route ClassQuestRoute(Snapshot const& bot, RouteContext const& context, Model const& model,
                                          std::uint32_t quest, RouteGaps& gaps, std::optional<ClassTrip>& best)
{
    best.reset();
    QuestRecord const* record = context.quests ? context.quests->Find(quest) : nullptr;
    if (!record)
        return ClassQuests::Route::No;
    float const count = record->xpBase ? Take::ColourShare(Take::ColourOf(*record, bot.level)) : 0.0f;  // QU38
    bool unknown = false;
    for (std::uint32_t const index : record->givers)
    {
        QuestPlace const& giver = context.quests->places[index];
        if (giver.camp == NO_CAMP)
            continue;
        Place const place{giver.mapId, giver.x, giver.y, giver.z};
        float minutes = 0.0f;
        if (context.travel)
        {
            float const seconds = context.travel(bot.position, place);
            if (!std::isfinite(seconds) || seconds < 0.0f)
            {
                gaps.Note(RouteCaller::ClassQuest, seconds);
                unknown = unknown || !std::isfinite(seconds) || seconds == TRAVEL_CAPPED;
                continue;
            }
            minutes = seconds / SECONDS_PER_MINUTE;
        }
        else if (giver.mapId == bot.position.map)
            minutes = WorldTravel::WalkMinutes(std::hypot(giver.x - bot.position.x, giver.y - bot.position.y),
                                               model.runSpeed);
        else
        {
            unknown = true;
            continue;
        }
        if (!best || minutes < best->travelMinutes)
            best = ClassTrip{quest, giver.camp, place, minutes, count, 0.0f};
    }
    if (best)
        return ClassQuests::Route::Yes;
    return unknown ? ClassQuests::Route::Unknown : ClassQuests::Route::No;
}

// The class quests of a governed bot (upkeep WU20a, §3.11): the unlock bonus on the route's values and a lone trip
// per bonus quest to its nearest reachable giver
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
    std::vector<std::uint32_t> log;
    for (QuestSlot const& slot : bot.quests)
    {
        log.push_back(slot.quest);
        // PN30: the core refuses a quest while its breadcrumb is held (Player::SatisfyQuestBreadcrumb)
        QuestRecord const* record = quests.Find(slot.quest);
        if (record && record->breadcrumbFor)
            situation.classCrumbs.emplace_back(record->breadcrumbFor, slot.quest);
    }
    std::sort(log.begin(), log.end());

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
        ClassQuests::Route const answer = ClassQuestRoute(bot, context, model, quest, situation.routeGaps, best);
        if (best && !std::binary_search(log.begin(), log.end(), quest))
            trips.push_back(*best);
        asked.emplace_back(quest, answer);
        return answer;
    };
    situation.classBonus = ClassQuests::Bonuses(quests.classRows, facts, teaches, route);
    // Failed (given up twice, or no way to a giver): the job only names them, the map thread completes them (WU21a)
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
        return trip.bonus <= 0.0f || std::any_of(situation.classCrumbs.begin(), situation.classCrumbs.end(),
                                                 [&trip](auto const& crumb) { return crumb.first == trip.quest; });
    };
    trips.erase(std::remove_if(trips.begin(), trips.end(), barred), trips.end());
    situation.classTrips = std::move(trips);
    context.unlockBonus = situation.classBonus;
}

// NQ1 (plan 3.2): the home rating of a place: the quests of the bot's log that call it back there (QuestFields::
// QuestsNear within INN_BIND_FAR_YARDS, the index's own tests of what the bot can use), at least HOME_RATING_MIN in
// one of its own side's capitals. Pure over the immutable index and the snapshot
inline std::uint32_t HomeRating(QuestIndex const& index, Snapshot const& bot, std::span<std::uint32_t const> givenUp,
                                Place const& place, bool capital, std::uint32_t* quests = nullptr)
{
    auto const hasSkill = [&bot](std::uint16_t id)
    {
        return std::any_of(bot.skills.begin(), bot.skills.end(),
                           [id](Skill const& skill) { return skill.id == id && skill.value > 0; });
    };
    std::uint32_t const calling = QuestFields::QuestsNear(index, bot.quests, bot.team, bot.level, bot.groupSize,
                                                          givenUp, place, WorldTravel::INN_BIND_FAR_YARDS, hasSkill);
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
// way, not blocked by assembly's memory) and the party cap does not hold back, the soonest the party finishes, ties
// the lowest id. None leaves no dungeon eligible. The job's: the walk is its search, so the map thread fills nothing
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
        if (candidate.capped)
            continue;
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
// without a quest, not capped; then gear's figure (FillStrengthDungeon). A harness hands in candidates with both filled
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
        if (std::isnan(candidate.facts.walkMinutes) && !candidate.blocked &&
            (!candidate.quests.empty() || (gearAsked && !candidate.capped)))
            candidate.facts.walkMinutes = WayMinutes(bot, context, runSpeed, candidate.place);
    }
    FillStrengthDungeon(bot, situation);
}

// The decline's word of an offer whose Join the plan ranked but did not start (groups and guilds WS12c): busy when
// the Join led the plan (target when the running order's target is in hand (WS19b) or a trip keeps it aboard or with
// the errand's target in hand (WS20a, GoalApply::YieldAtPlan), busy when the bot's status kept it or its start was
// refused), else outranked (a goal worth more led)
inline char const* UntakenWord(Ranked const& ranked, std::uint32_t asker, bool targetInHand = false)
{
    Option const* const best = ranked.options.empty() ? nullptr : &ranked.options.front();
    if (!best || best->kind != GoalKind::Join || best->target != asker)
        return "outranked";
    return targetInHand ? "target" : "busy";
}

// Groups-guilds WS20a (WS.78): the plan's first option is the Join of an offer it took (its answer has no reason),
// which may end a trip or an errand's walk; a purpose's own Join to its meeting place is none
inline bool OfferJoinLeads(Ranked const& ranked)
{
    if (ranked.options.empty() || ranked.options.front().kind != GoalKind::Join)
        return false;
    std::uint32_t const asker = ranked.options.front().target;
    return std::any_of(ranked.offerAnswers.begin(), ranked.offerAnswers.end(),
                       [asker](OfferAnswer const& answer) { return answer.asker == asker && answer.reason.empty(); });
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
// cap (PlannerRouteCost.h) cuts the farthest first: the class quests' givers, then the route
inline GoalPlan PlanGoals(Snapshot const& bot, RouteContext context, Situation situation,
                          RouteBuild const& buildRoute = {})
{
    GoalPlan plan;
    Model const model = Prepare(bot, situation);
    // First, so the job's search cap never takes the asker's only way (WS12e)
    FillCityWay(bot, context, model.runSpeed, situation);
    FillClassQuests(bot, context, model, situation);
    plan.classBonus = situation.classBonus;
    plan.classFailed = situation.classFailed;
    context.weights = RouteWeightsFor(model);
    // The route's searches are the job's first after the class quests' (whose bonus prices it)
    bool const groupPlan = situation.route != nullptr;
    if (situation.route)
        plan.route = *situation.route;
    else if (buildRoute)
        plan.route = buildRoute(bot, context, model, situation);
    situation.route = &plan.route;
    CopyEliteOffers(bot, plan.route, situation, groupPlan);
    if (context.quests && !situation.inns.empty())
        RateInns(*context.quests, bot, situation);
    FillOfferWays(bot, context, model.runSpeed, situation);
    FillDungeons(bot, context, model.runSpeed, situation);
    FillObjectiveWays(bot, context, model.runSpeed, situation);
    plan.routeGaps = situation.routeGaps;
    plan.ranked = Rank(bot, situation);
    // The circuit of the gather goal the plan may start (the executor runs it only when its first stop is the goal's
    // target): the session's gather option, else the best ranked one, else the variation's; the first node with stops
    // when none matches. Economy EC6b: a checkpoint offers a lap and catch-up trips side by side, so the first node
    // need not be the chosen one
    std::uint32_t gatherTarget = 0;
    for (Option const& option : plan.ranked.options)
        if (option.kind == GoalKind::Gather && (!gatherTarget || option.session))
        {
            gatherTarget = option.target;
            if (option.session)
                break;
        }
    if (!gatherTarget && plan.ranked.variation && plan.ranked.variation->kind == GoalKind::Gather)
        gatherTarget = plan.ranked.variation->target;
    GatherNode const* gatherNode = nullptr;
    for (GatherNode const& node : situation.nodes)
        if (!node.stops.empty() && (!gatherNode || node.stops.front() == gatherTarget))
        {
            gatherNode = &node;
            if (node.stops.front() == gatherTarget)
                break;
        }
    if (gatherNode)
    {
        plan.gatherStops = gatherNode->stops;
        plan.gatherHerbStops = gatherNode->herbStops;
        plan.gatherLaps = std::max<std::uint32_t>(gatherNode->laps, 1);
    }
    if (situation.earn)
        plan.earnStops = situation.earn->stops;
    plan.gatherRefusedItem = situation.gatherRefusedItem;
    plan.gatherRefusedLevels = situation.gatherRefusedLevels;
    plan.gatherBagsFull = situation.gatherBagsFull;
    plan.gatherUnarmed = situation.gatherUnarmed;
    plan.trainersWanted = situation.training.due || situation.riding.due;
    plan.mountVendorsWanted = situation.riding.due;
    plan.strengthAsked = situation.strengthAsked;
    plan.sessionAsked = situation.sessionAsked;  // WPC29
    plan.ownStopsSkipped = (plan.trainersWanted && situation.trainersSkipped) ||
                           (plan.mountVendorsWanted && situation.mountVendorsSkipped);
    plan.stockWanted = situation.stockWanted;
    plan.trainingWanted = situation.trainingWanted;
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
    // an object it uses): an offer's Join waits for the order's end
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
    // blocking ends the order now, the bot returns to it after (GoalApply::BreakOrder, ResumeRoute)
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
        // Groups and guilds WS19b (WS.72): an offer's Join leading the rank replaces the running order as a route
        // change does (GoalApply::NoteReplan), unless its target is in hand
        bool const joins = next.kind == GoalKind::Join && !in.targetInHand;
        if ((!orderRuns || joins) && !rides)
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
