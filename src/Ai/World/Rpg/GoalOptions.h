/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALOPTIONS_H
#define _PLAYERBOT_GOALOPTIONS_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "CompanyRules.h"
#include "DungeonWishRules.h"
#include "ErrandRules.h"
#include "FarTaste.h"
#include "GoalSituation.h"
#include "GoalTypes.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "StrengthRules.h"
#include "WorldTravelRules.h"

// What the planner's value model (GoalModel.h) writes: a goal, the options it ranks and the quest route's plan
namespace WorldTravel
{
struct PlannedErrands;  // ErrandTrip.h
}

namespace Planner
{
namespace Goals
{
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
    // An errand's or a bag trip's purpose; SetErrand sets it with its word, so the two cannot disagree
    ErrandPurpose errand{ErrandPurpose::None};
    bool vendorNear{false};  // full bags: the vendor is near
    float takes{0.0f};  // a gather circuit's or fishing trip's estimate (GatherNode): the row WR25a writes at its start
    float units{0.0f};  // dungeons WD5e-ii: a Dungeon goal's quests in takes, its worth in units (its request's row)
    float fightMinutes{0.0f};
    bool observed{false};  // GatherNode::observed: the estimate's minutes from the observed rate
    // NQ1: a hearth goal's home ratings, the inn's and the present home's (AddHearth): the bind entry's inn row
    std::uint16_t innRating{0};
    std::uint16_t homeRating{0};
    // NQ25: a training goal's trainer, the creature the journey was priced to (its spawn is `place`): the errand's
    // first stop
    std::uint32_t trainerEntry{0};  // the class trainer's creature, the rune trip's runeforge
    // NQ33: the copper the trip needs (a bag's offer price, the cheapest repair); 0 = none, gold never lifts its hold
    std::uint32_t price{0};
    // Groups and guilds WS3a, WS3b: an EliteQuest goal's request (EliteOffer): the members it lacks, the band's middle
    // level (the party's; WS20b: the band is the level gap below and above it) and the quest's work in minutes, which
    // the request carries to its candidates
    std::uint8_t slots{0};
    std::uint8_t bandLevel{0};
    float workMinutes{0.0f};
    // Profession coverage WPC45b (WPC.44): the trip to the next place of the skill path's quest (AddCraftQuest): it
    // ranks after a profession session, before the next quest order
    bool craftQuest{false};
    std::vector<std::uint32_t> bagSellers;  // a bag's: the vendors in reach that sell it (BagOffer::vendor)
    // An errand to its target alone: the need is only wanted, and the target stands at hand (AtHand)
    bool targetOnly{false};
    // An errand trip's (IsErrandTrip): the trip as the plan's job made it. The planner offers none without one
    std::shared_ptr<WorldTravel::PlannedErrands const> trip;

    void SetErrand(ErrandPurpose purpose, bool nearVendor = false)
    {
        errand = purpose;
        vendorNear = nearVendor;
        reason = PurposeWord(purpose, nearVendor);
    }
};

// Every errand but the stone's, and a bag
inline bool IsErrandTrip(Goal const& goal)
{
    return goal.kind == GoalKind::BuyBag || (goal.kind == GoalKind::Errand && !HearthErrand(goal.errand));
}

// What a planner's goal orders its trip to hold. A stop of its own (NR14) names a trainer key, a mount vendor or a
// beast: only the class trainer and the runeforge are ordered, the others the trip plans as the due needs they are
inline WorldTravel::TripOrder TripOrderOf(Goal const& goal)
{
    WorldTravel::TripOrder order;
    WorldTravel::ErrandPlace const place{goal.place.map, goal.place.x, goal.place.y, goal.place.z};
    if (goal.kind == GoalKind::BuyBag)
        order.Vendors = goal.bagSellers;
    else if (goal.errand == ErrandPurpose::BagsFull && !goal.targetOnly)
        order.VendorNeed = WorldTravel::ErrandKind::Sell;
    else if (goal.errand == ErrandPurpose::Repair && !goal.targetOnly)
        order.VendorNeed = WorldTravel::ErrandKind::Repair;
    else if (!OwnStopErrand(goal.errand) && goal.target)
        order.Vendors = {goal.target};
    else if (goal.errand == ErrandPurpose::Training && goal.trainerEntry)
    {
        order.Trainer = goal.trainerEntry;
        order.TrainerPlace = place;
    }
    else if (goal.errand == ErrandPurpose::Rune && goal.trainerEntry)
    {
        order.Forge = goal.trainerEntry;
        order.ForgePlace = place;
    }
    return order;
}

// The trip an errand goal gets (GoalTrip.h's OfferOf)
struct TripOffer
{
    std::shared_ptr<WorldTravel::PlannedErrands const> trip;
    char const* refused{nullptr};  // why no trip serves the goal's purpose; null: this one does
    float minutes{0.0f};           // the whole tour (WorldTravel::TripMinutes)
    float needMinutes{0.0f};       // the straight walk to the stop that serves the purpose
    std::uint32_t vendor{0};       // that stop's vendor, when the purpose is a vendor's
    Place place;                   // that stop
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
    // An errand's: the walk to the stop that serves its purpose, for NeedAtHand; its minutes are the whole tour's
    float needMinutes{-1.0f};
    std::vector<std::string> traitNotes;
};

// NQ8 (NQ.10): a vendor within a stop's join distance of the bot (WorldTravel::STOP_JOIN_YARDS at its run speed)
// opens no trip: the errand trip prices it by its walk and visit, so its sale needs no bag pressure
inline bool AtHand(float walkMinutes, float runSpeed)
{
    return runSpeed > 0.0f && walkMinutes >= 0.0f &&
           walkMinutes <= WorldTravel::WalkMinutes(WorldTravel::STOP_JOIN_YARDS, runSpeed);
}

// A ranked errand for a need whose service stands at hand: the opportunity a replan picks up (Delta::needAtHand), so a
// bot handing in beside a vendor, a repairer or its trainer sells, repairs, restocks or trains before its route goes on
// (NQ32; a sale's alone before)
inline bool NeedAtHand(Option const& option, float runSpeed)
{
    return option.kind == GoalKind::Errand && option.level >= NeedLevel::Wanted && AtHand(option.needMinutes, runSpeed);
}

constexpr char const* ROUTE_REASON = "route";  // the option of the quest route (its target type is its own)
// Questing-3 QT3a (QT.31): the option of the best far route, its target the far node (the near route's is 0)
constexpr char const* ROUTE_FAR_REASON = "route_far";
// Profession coverage WPC45b: the trip to the next place of the skill path's quest (Goal::craftQuest)
constexpr char const* CRAFT_QUEST_REASON = "craft_quest";
// Dungeons WD5e: the asker's Dungeon option, its reason of its own its dungeon quests (the gear reason is strength's)
constexpr char const* DUNGEON_QUESTS_REASON = "quests";
// Dungeons-2 WE9 (WE.6): strength's gear remedy, gear far behind; equals DungeonAsk::REASON_GEAR
constexpr char const* DUNGEON_GEAR_REASON = "gear";
// LT1a: a grind or a kill circuit a bot in its first zone is not offered (FarTaste::InFirstZone)
constexpr char const* FIRST_ZONE_REASON = "first_zone";
constexpr char const* LEFT_AREA_REASON = "left_area";  // the bot gave its ground up because of a player (WP68)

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

// A Join made for an assembly offer, not the way to the bot's own party
inline bool IsOfferJoin(Option const& option)
{
    return option.kind == GoalKind::Join && (option.reason == OFFER_REASON || option.reason == FORCED_OFFER_REASON);
}

// A plan's answer to one offer (groups and guilds WS12c): no reason when its Join option stands in the ranking (the
// plan's take once SettleOffers ran), else why the bot declines: OfferRefusal's, no_way, or what Add dropped it for
// (no_value: no provider prices the kind)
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

// A plan's answer to the guild's meeting (guilds WGU3b)
struct MeetingAnswer
{
    std::uint32_t guild{0};
    std::uint32_t start{0};
    std::string word;                  // GuildRules::AttendanceWord, or what Add dropped the option for
    std::optional<float> walkMinutes;  // the situation's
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
    std::vector<OfferAnswer> offerAnswers;       // one per offer of the situation, in its order
    std::optional<Option> take;                  // planner-7 PX2b: the offer's Join the plan takes (SettleOffers)
    std::optional<MeetingAnswer> meetingAnswer;  // none: nothing to decide now
    // Questing-4 QU37c: the best option of the bot's profession (Option::profession), kept beside the first RANK_KEEP,
    // and the bot's chance to take it as variation at a checkpoint (VariationChance); none: no draw
    std::optional<Option> variation;
    float variationChance{0.0f};
    // Groups-2 GR15 (GR.9, plan 3.3): a company member's first-ranked option outside the company set, when it ranks
    // before every kept option: the member's wish (WantOf, CompanyRules::WishOf); none: no wish from its own plan
    std::optional<Option> wish;
    std::optional<StrengthPlan> strength;  // asked at a checkpoint with the parts read (GoalBuilder::ChooseStrength)
    std::optional<SessionPlan> session;    // WPC29: asked at a checkpoint, chosen or why none (ChooseSession)
    // WPC45b: the path's quest whose trip takes longer than the quest is worth (Snapshot::craftMinutes), and its
    // minutes; 0: none
    std::uint32_t craftTooFar{0};
    float craftFarMinutes{0.0f};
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
    // hand-ins, 3 the shorter walk, and on), the `route` row's ref
    std::uint8_t tie{0};
    bool ownArea{false};  // NodeRoute::Plan::ownArea: the first stop is work in the bot's own area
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
