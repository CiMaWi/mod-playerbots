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
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "ErrandRules.h"
#include "GatherMemoryState.h"
#include "ItemWorthRules.h"
#include "MoneyNeedRules.h"
#include "QuestPlanTypes.h"
#include "WorldTravelRules.h"

// The planner's goal kinds, reason words and the places its value model (GoalModel.h) reads
namespace Planner
{
namespace Goals
{
using WorldTravel::NeedLevel;
constexpr char const* SICK_REASON = "sick";  // a sick bot rests; the sick gate drops what it may not take (NR3)
// Why the bot goes on an errand (a bag trip: Bag). Rules test the value; its word (PurposeWord) is what logs, rows,
// the bridge and the failure key say
enum class ErrandPurpose : std::uint8_t
{
    None,  // every other goal, and the bridge's errands
    BagsFull,
    Repair,
    Stock,  // NQ32 (NQ.18): wanted stock at a vendor at hand (the repair and the training at hand keep their own words)
    // NR14 (NR.14): an errand to a stop of its own (OwnStop), named by the stop it starts with
    Training,
    Riding,
    Pet,
    Rune,     // class combat 2 KD4b: a runeforge, for a weapon without its rune
    Charter,  // guilds WGU1c: what the guild book has it do at a guild master
    Craft,
    // Guilds WGU4e: a trip only for what a guildmate waits for (Favours): an order's mail, the guild's bank
    OrderMail,
    GuildBank,
    // NR3 (NR.4, NQ.6): a sick bot with no errand in reach, one wanted and its hearthstone ready: it uses the stone,
    // then runs its errand at the inn (the errand option's place is the bind)
    SickHearth,
    // Planner-4 PW1 (PW.1): a bot at the no-option bound (GoalApply::AtBound) goes home by its hearthstone, a forced
    // errand to its bind (AddBoundHearthErrand), cast as the sick bot's stone is (StartSickHearth,
    // GoalApply::PlannedEnd)
    BoundHearth,
    // Strength SG7 (PLAN 3.4): the buy trip Choose named, one stop at the nearest auctioneer of the bot's side
    StrengthGear,
    Bag,
    Count
};

// vendorNear: full bags say by their word that the vendor is near
inline char const* PurposeWord(ErrandPurpose purpose, bool vendorNear = false)
{
    constexpr std::array<char const*, static_cast<std::size_t>(ErrandPurpose::Count)> WORDS = {"",
                                                                                               "bags_full",
                                                                                               "repair",
                                                                                               "stock",
                                                                                               "training",
                                                                                               "riding",
                                                                                               "pet",
                                                                                               "rune",
                                                                                               "charter",
                                                                                               "craft",
                                                                                               "order_mail",
                                                                                               "guild_bank",
                                                                                               "sick_hearth",
                                                                                               "bound_hearth",
                                                                                               "strength_gear",
                                                                                               "bag_worth_price"};
    if (purpose == ErrandPurpose::BagsFull && vendorNear)
        return "bags_full_vendor_near";
    return WORDS[static_cast<std::size_t>(purpose)];
}

// The stone's errands: the cast, then a rest that ends at the bind
inline bool HearthErrand(ErrandPurpose purpose)
{
    return purpose == ErrandPurpose::SickHearth || purpose == ErrandPurpose::BoundHearth;
}
// GC23 (GC.16): a goal whose place is on another map says so with this suffix on its reason (GoalModel's MarkOtherMap)
constexpr char const* OTHER_MAP_SUFFIX = "_other_map";
// The reason without that suffix: the word the goal's kind and its class read (the stored reason keeps it)
inline std::string_view ReasonOnMap(std::string_view reason)
{
    std::string_view const suffix = OTHER_MAP_SUFFIX;
    if (reason.ends_with(suffix))
        reason.remove_suffix(suffix.size());
    return reason;
}
constexpr char const* NOFIGHT_REASON = "nofight";  // a test's nofight (Situation::fightsHeld) leaves the tame out
// Strength SG8 (PLAN 3.6): the earning Choose named, the Money goal on its circuit
constexpr char const* STRENGTH_EARN_REASON = "earn";

inline bool OwnStopErrand(ErrandPurpose purpose)
{
    return purpose == ErrandPurpose::Training || purpose == ErrandPurpose::Riding || purpose == ErrandPurpose::Pet ||
           purpose == ErrandPurpose::Rune || purpose == ErrandPurpose::Charter;
}
constexpr float HEARTH_CAST_MINUTES = 10.0f / 60.0f;  // the hearthstone's cast
constexpr char const* GUILD_MEETING_REASON = "guild_meeting";
// The questing test's setting (Playerbots.Test.QuestingOnly, questing WQ37): an option that does not serve levelling
constexpr char const* QUESTING_ONLY_REASON = "questing_only";
// A bot with a live group purpose (groups and guilds WS12d, plan section 3.6) takes only Join and what keeps it alive
// (rest; a sick bot keeps the sick gate): every other option is dropped with this word. A questing group's member
// (WS13a, WS.33) keeps every option: GroupPurposeRules::Kind::Questing's number (PlannerService checks both agree)
constexpr char const* PURPOSE_REASON = "purpose";
// The reasons of a Join: an assembly offer, one a test forces, the way to its own party's meeting place
constexpr char const* OFFER_REASON = "offer";
constexpr char const* FORCED_OFFER_REASON = "joins";
constexpr char const* GATHERING_REASON = "gathering";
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
    GuildMeet,  // guilds WGU3b: the way to its guild's meeting and the wait there (Situation::meeting)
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
    "objective",
    "guild_meet"};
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
    Step,   // a class quest's step in the log, at its next place (planner-6 PZ1a): the quest
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(TargetType::Count)> TARGET_WORDS = {
    "", "camp", "spot", "node", "quest", "route", "step"};

// Short stops after which the current goal goes on
inline bool IsInterlude(GoalKind kind)
{
    return kind == GoalKind::Errand || kind == GoalKind::BuyBag || kind == GoalKind::SickWait ||
           kind == GoalKind::Hearth;
}

// Others wait for the bot at a time: leading the rank it breaks into the running order instead of waiting for its end
inline bool IsAwaited(GoalKind kind) { return kind == GoalKind::Join || kind == GoalKind::GuildMeet; }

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
    std::uint32_t target{0};   // the need's trainer key, else its mount vendor; the pet's beast entry; the rune's spell
    Place place;               // the beast's spawn; a class trainer's: the spawn the journey was priced to (NQ25)
    std::uint32_t entry{0};    // a class trainer's creature entry, a runeforge's object entry, with `place` (NQ25)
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
    Place place{};                   // its vendor's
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

// A lone trip to the next place of a class quest with the unlock bonus (upkeep WU20a; planner-6 PZ1a), or of the skill
// path's quest (WPC45b): the giver of a step not taken yet, the nearest field with an open objective of a held step, or
// the hand-in of a complete one
struct ClassTrip
{
    std::uint32_t quest{0};
    bool held{false};             // the step is in the log: the goal's target is the quest (TargetType::Step)
    std::uint32_t camp{NO_CAMP};  // else the giver's camp: the goal's target
    Place place;                  // the next place
    float travelMinutes{0.0f};
    float count{0.0f};  // its colour's count in quests (Take::PartsOf; questing-4 QU38)
    float bonus{0.0f};  // in quests (ClassQuests::CLASS_BONUS_QUESTS)
};

struct RoutePlan;
}  // namespace Goals
}  // namespace Planner

#endif
