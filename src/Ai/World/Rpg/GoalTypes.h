/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALTYPES_H
#define _PLAYERBOT_GOALTYPES_H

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
#include "MoneyNeedRules.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"
#include "SessionRules.h"
#include "StrengthRules.h"
#include "TraitRules.h"
#include "UpkeepNeedRules.h"
#include "WorldTravelRules.h"

// The planner's goal kinds, reason words and the types its value model (GoalModel.h) reads and writes
namespace Planner
{
namespace Goals
{
using WorldTravel::NeedLevel;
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
// Groups-guilds WS18f (WS.65, WS.66): what a questing group's member's own plan leaves to the group's
constexpr char const* QUESTING_GROUP_REASON = "qgroup";
// Groups-2 GR14 (GR.7, plan 3.4): what a company member's own plan leaves outside the company set (LeftToCompany)
constexpr char const* COMPANY_REASON = "company";

// Needs-and-errands-4 NQ1 (NQ.1, plan 3.2): an inn is worth binding at when this many quests of the log call the bot
// back near it (HomeRating; a first value); an inn in the bot's own capital is rated this at least
constexpr std::uint32_t HOME_RATING_MIN = 3;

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
    "dungeon"};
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
    bool noDraw{false};      // questing-4 QU49: the constraint nodraw, the route draws nothing of its own
    bool noZoneDraw{false};  // the constraint nozonedraw: the far taste reads no zone balance draws
    bool nearSpent{false};   // groups and guilds WS18h-c: the constraint nearspent, the group's near route reads spent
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
    // gathers, the fishing skill or the Fishing interest its fishing trips): it leads the kinds without quest work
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
}  // namespace Goals
}  // namespace Planner

#endif
