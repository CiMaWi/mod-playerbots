/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALSITUATION_H
#define _PLAYERBOT_GOALSITUATION_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AssemblyRules.h"
#include "AuctionBuyList.h"
#include "CompanyRules.h"
#include "DungeonWishRules.h"
#include "ErrandRules.h"
#include "GoalTypes.h"
#include "MoneyNeedRules.h"
#include "ObjectiveTable.h"
#include "ObjectiveWishRules.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "SessionRules.h"
#include "StrengthRules.h"
#include "TraitRules.h"
#include "UpkeepNeedRules.h"

// What the planner's value model (GoalModel.h) knows of a bot's surroundings: the offers it may answer, its session,
// its strength and its Situation
namespace WorldTravel
{
struct TripFigures;  // ErrandTrip.h
}

namespace Planner
{
namespace Goals
{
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

// The meeting of the bot's guild (guilds WGU3b), copied from the guild book's view on the map thread; times in game
// time
struct GuildMeeting
{
    std::uint32_t guild{0};  // 0: none
    std::uint32_t start{0};
    std::uint32_t end{0};
    std::uint32_t now{0};
    Place place;
    std::optional<float> walkMinutes;  // straight on foot; none: another map
    bool instance{false};              // the bot is in an instance
    bool setOut{false};                // the bot's goal is this meeting already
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

// What a plan's fill had for the gather session under way (economy EC57, the trace of a session replaced): an option of
// the fill, its line's own circuit (OfferSessionGoal), or why neither. A fishing session says only Bags
// (economy-3 EF13)
enum class SessionOffer : std::uint8_t
{
    None,  // no session under way that a fill answers for, as the plan was asked
    Held,
    Offered,
    NoPlace,  // the session's first stop not found again, or on another map
    NoStop,   // no usable stop of the line left worth its walk
    Stalled,  // the zone's gathering ended for danger
    Bags,     // no room for a take, or for a catch
    Count
};
constexpr std::array<std::string_view, static_cast<std::size_t>(SessionOffer::Count)> SESSION_OFFER_WORDS{
    "asked_before", "held", "offered", "no_place", "no_stop", "stalled", "bags"};

// Whether a plan's option (its kind and target; for a gather its line and zone, Option::gatherLine and gatherZone)
// goes on with the session under way
inline bool SessionHolds(SessionGoal const& goal, GoalKind kind, std::uint32_t target, std::uint16_t line,
                         std::uint32_t zone)
{
    if (goal.kind != kind)
        return false;
    return goal.target == target || (kind == GoalKind::Gather && goal.skill && goal.skill == line && goal.zone == zone);
}

// The plan's gather laps from the place verdict's, one per first stop. A lap of the bot's own zone stands where the bot
// does (zone 0), but for one of the line and zone of the session under way: it keeps that zone, so the session holds
// it, and it wins over another lap from the same stop
inline std::vector<GatherNode> SessionLaps(std::vector<GatherNode> laps, std::optional<SessionGoal> const& goal,
                                           std::uint32_t ownZone)
{
    auto const ofSession = [&goal](GatherNode const& lap)
    {
        return goal && goal->kind == GoalKind::Gather && goal->zone && lap.zone == goal->zone &&
               lap.skill == goal->skill;
    };
    std::vector<GatherNode> out;
    for (GatherNode& lap : laps)
    {
        bool const session = ofSession(lap);
        if (!session && lap.zone == ownZone)
            lap.zone = 0;
        auto const same =
            std::find_if(out.begin(), out.end(), [&lap](GatherNode const& other) { return other.id == lap.id; });
        if (same == out.end())
            out.push_back(std::move(lap));
        else if (session && !ofSession(*same))
            *same = std::move(lap);
    }
    return out;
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

// Guilds WGU4e: the walk in minutes to what serves a favour the bot owes its guild (Planner::FavoursNear); negative:
// none owed, or nothing near serves it
struct Favours
{
    float orderMail{-1.0f};  // a mailbox, while an order's mail is to be sent or lies unopened
    float guildBank{-1.0f};  // a guild vault, while the bank is worth a trip of its own (BankMail::GuildBankOffers)
};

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
    // Planner-9 PR2: the training need's lesson (NeedBridge), due or wanted; which trainers serve it
    // (UpkeepNeeds::Serves)
    UpkeepNeeds::Lesson lesson;
    std::uint32_t ridingTrainer{0};  // the due riding rank's trainer (NeedBridge); 0: none, or only its mount is left
    std::vector<GrindSpot> spots;
    std::vector<GatherNode> nodes;
    std::vector<ObjectiveCandidate> objectives;
    std::vector<GatherNode> waters;      // fishing trips (professions WR16b, Fish::TripOption): id the water's area
    std::uint32_t gatherRefusedItem{0};  // a wanted material only creatures the bot may not fight give (WR20c)
    float gatherRefusedLevels{0.0f};     // the least levels those creatures are above the bot
    std::uint32_t gatherBagsFull{0};     // the bag fill in percent that refused the gather circuit (WPC9); 0: none
    std::uint32_t gatherUnarmed{0};      // creature stops a bot without a weapon was not offered (WPC10)
    bool questsHeld{false};              // a test's noquest (TestConstraints): no quest goal is offered
    char const* errandsHeld{nullptr};    // no errand starts here (NewRpgInternal::ErrandsHeld): why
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
    OwnStop rune;             // class combat 2 KD4b: the runeforge for a weapon without its rune (the map thread's due)
    // Guilds WGU1c: the nearest guild master within the errand walk while the bot has something to do there; the map
    // thread's, all of it. It is due only with its price above what the needs keep (bagKept)
    OwnStop guildMaster;
    std::uint32_t guildMasterCopper{0};
    Favours favours;  // the map thread's, all of it; none for a sick bot
    // The stops the own stops' walks come from (NeedBridge::PlaceOwnStops), nearest first: the riding trainers and the
    // vendors that sell a mount for gold within the errand walk; the class trainers of the bot's class on every map,
    // map by map (the bot's map, the bind's, the others), each map's nearest first (NQ7: no walk cut, the job prices
    // the journey)
    std::vector<StopSeen> trainersSeen;
    std::vector<StopSeen> mountVendorsSeen;
    std::vector<StopSeen> classTrainersSeen;
    // KD4b, a due rune's only: each map's nearest runeforge, in the class trainers' map order
    std::vector<StopSeen> forgesSeen;
    // The map thread left the list out: the last plan found none of its stops due (Planner FillOwnStopsSeen)
    bool trainersSkipped{false};
    bool mountVendorsSkipped{false};
    std::vector<BagOffer> bagOffers;
    // What an errand trip is planned from (NewRpgInternal::ReadTripAtSubmit), shared by every copy; null: none read
    std::shared_ptr<WorldTravel::TripFigures const> errandFigures;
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
    // CN.74: the quest the bot was told to do (GoalApply::OnlyQuestOf): the plan's route holds that quest alone, by the
    // rules of every quest (GoalRoute::ListNeeds); 0: none
    std::uint32_t onlyQuest{0};
    // CN.79 (GoalApply::TriedQuestOf): the quest a test ordered, worked although listed as impossible; 0: none
    std::uint32_t triedQuest{0};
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
    std::vector<std::uint32_t> setAsideQuests;                // sorted: the route's alone (FailureBook::QuestsRefused)
    std::vector<std::uint32_t> awayQuests;                    // sorted: an ender or a giver away, targets dead
    std::vector<std::uint32_t> companyQuests;                 // sorted: no work for a lone bot (WaitsForCompany)
    std::vector<std::uint32_t> trainerTaught;                 // sorted: the table's spells the class trainer teaches
    std::vector<std::pair<std::uint32_t, float>> classBonus;  // PlanGoals fills: (quest, bonus in quests), sorted
    std::vector<ClassTrip> classTrips;                        // PlanGoals fills: to the next place of each bonus quest
    std::vector<std::pair<std::uint32_t, std::uint32_t>> classCrumbs;  // PlanGoals: (quest, its breadcrumb in the log)
    std::vector<ClassQuests::Due> classFailed;  // PlanGoals fills: the failed doable quests to complete (WU21a)
    // WPC45b, PlanGoals fills (FillCraftQuest): to the next place of the skill path's quest (Snapshot::craftQuest), and
    // that quest where no way leads to it
    std::optional<ClassTrip> craftTrip;
    std::uint32_t craftNoWay{0};
    RouteGaps routeGaps;  // PlanGoals: the candidates its fills left out for want of a route
    // Assembly (groups and guilds WS12c): the bot's open offers, the roles its spec fills (a mask as OfferRoleFits
    // reads it), whether it is dead, and a test's joins (TestConstraints): each offer it may take is a forced Join
    std::vector<JoinOffer> offers;
    GuildMeeting meeting;
    // Dungeons WD5e: the dungeons the bot may ask a party for (AddDungeons); the spec roles are read beside them
    std::vector<DungeonCandidate> dungeons;
    std::optional<Place> city;  // the asker's step city (WS12e): the nearest of Snapshot::cities by the route
    std::uint8_t specRoles{0};
    bool dead{false};
    bool joinsForced{false};
    bool objectivesForced{false};  // a test's objectives: an area no rule refuses is chosen before any other goal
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
    SessionOffer sessionOffer{SessionOffer::None};  // what the fill had for it (EC57)
    // Strength SG8 (PLAN 3.6): the circuit an earning Choose named walks (Strength::EarnCircuit), kept apart from the
    // profession's gather option in nodes; none when no earning was chosen or no circuit fetches copper
    std::optional<GatherNode> earn;
    bool noDraw{false};      // questing-4 QU49: the constraint nodraw, the route draws nothing of its own
    bool noZoneDraw{false};  // the constraint nozonedraw: the far taste reads no zone balance draws
    bool noFar{false};       // the constraint nofar: no option of a far route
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

// Questing classic QC8 (QC.4): whether the quest's work waits until the bot has a group. Its targets were shut for the
// bot; a route of several lists it like any other, so a group gains by it. Not one the bot was told to do (CN.74)
inline bool WaitsForCompany(Situation const& situation, std::uint32_t quest, std::uint32_t groupSize)
{
    return groupSize <= 1 && quest != situation.onlyQuest &&
           std::binary_search(situation.companyQuests.begin(), situation.companyQuests.end(), quest);
}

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
}  // namespace Goals
}  // namespace Planner

#endif
