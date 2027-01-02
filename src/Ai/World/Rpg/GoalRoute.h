/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALROUTE_H
#define _PLAYERBOT_GOALROUTE_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "EliteQuestRules.h"
#include "GoalModel.h"
#include "NodeOffers.h"
#include "NodeRoute.h"
#include "NodeTargets.h"
#include "PlannerRouteCost.h"
#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestLogRules.h"
#include "QuestPlanTypes.h"
#include "QuestRoute.h"
#include "QuestTakeRules.h"

// The quest route for a plan of goals (questing plan WQ18a, WQ.43 point 4): what Goals::PlanGoals calls to build the
// route. It stands after GoalModel.h and NodeRoute.h, which the goal model
// cannot include. From the snapshot's log and the quests the take rules allow the bot on its map it asks
// NodeRoute::Build over the travel graph's node targets (questing-2 QS24c), each step's search the job's, and hands the
// plan on as the goal model's plain data; the planner job calls it and the cost bench times it (QS24d). Pure rules for
// a planner worker: no game header, no config, no state. tests/node-route-selftest.cpp proves the build,
// tests/quest-route-bench-selftest.cpp measures it
namespace Planner
{
namespace GoalRoute
{
// Questing-4 QU23b (QU.37): the crowd the route's offers read (NodeRoute::Ask::crowd), sorted by node, from the bots
// the world thread's pass counted on a field order at each node (CrowdingSnapshot::fieldBots). The bot's own running
// field order at `ownNode` is left out; the snapshot may predate it, so the count errs low, the safe side. Players
// hold no order and are never counted
inline std::vector<NodeCrowd> CrowdOf(std::unordered_map<std::uint32_t, std::uint32_t> const& fieldBots,
                                      std::uint32_t ownNode)
{
    std::vector<NodeCrowd> crowd;
    crowd.reserve(fieldBots.size());
    for (auto const& [node, bots] : fieldBots)
    {
        std::uint32_t const others = node == ownNode && bots ? bots - 1 : bots;
        if (node && others)
            crowd.push_back({node, others});
    }
    std::sort(crowd.begin(), crowd.end(), [](NodeCrowd const& a, NodeCrowd const& b) { return a.node < b.node; });
    return crowd;
}

// A part of the build as its caller times it (questing WQ18b part 3: the service's PerfMonitor rows, where a goals
// job's route time goes; a harness hands none in and no clock is read). Questing-2 QS21: the stops' part split by
// NodeRoute::Meter, each reported once per build
using PartTimer = std::function<void(char const* part, std::uint64_t micros)>;
constexpr char const* PART_NEEDS = "planner route needs";    // the log's needs and the takes listed
constexpr char const* PART_STOPS = "planner route stops";    // the stops chosen, with their searches
constexpr char const* PART_LIST = "planner route list";      // of the stops: the needs' nodes listed
constexpr char const* PART_OFFERS = "planner route offers";  // of the stops: the nodes' offers
constexpr char const* PART_CHOOSE = "planner route choose";  // of the stops: the choice and the log advanced
constexpr char const* PART_SEARCH = "planner route search";  // of the stops: the steps' searches (QS24c)
constexpr char const* PART_FAR = "planner route far";        // the far lane's routes and moves (questing-3 QT3c)
// Logic cost LG5: count rows, the count in the time field, one call per build
constexpr char const* PART_SEARCHES = "planner route searches";  // searches asked (reads of a kept one not counted)
constexpr char const* PART_EXPANDED = "planner route expanded";  // nodes the searches settled
constexpr char const* PART_LISTED = "planner route listed";      // listed nodes the offers' loop read
constexpr char const* PART_HANDIN = "planner route hand-in searches";  // the far lane's hand-in searches

// Questing-2 QS24c: on nodes the takes are listed from every giver of the bot's map, more yards than a map spans
// (QuestIndex::GiversNear keeps to the map's giver bounds): the search's bound decides which of them are reached
constexpr float WHOLE_MAP_YARDS = 40000.0f;

// Questing-2 QS24d: the route's depth, today's constants unless a test asks another (decision QS.17); the planner job
// hands in none
struct Depth
{
    std::size_t maxStops{Route::MAX_STOPS};
    float horizonMinutes{Route::HORIZON_MINUTES};  // a stop is added while the route before it is shorter
    float boundMinutes{NodeRoute::BOUND_MINUTES};  // each step's search
    std::size_t firstStops{Route::FIRST_STOPS};    // questing-3 QT28 (QT.17): a whole route begun at each
    QuestFields::RoughFigures rough{};             // questing-3 QT33: the bench's rough figures (Pricing::rough)
    float tieMargin{NodeRoute::TIE_MARGIN};        // questing-3 QT34: a test input (NodeRoute::Ask::tieMargin)
    bool aheadEveryField{false};                   // a test input (NodeRoute::Ask::aheadEveryField)
    UnderWay underWay{};       // questing-3 QT36b: the bench's stop under way; node 0: the situation's (QT37)
    std::size_t farPlaces{0};  // questing-3 QT2: a test input (NodeRoute::Ask::farPlaces); 0: no far lane
    // questing-3 QT45 (QT.35, QT.36): the zones' taste in the prices (QuestFields::Pricing::taste), a harness's until
    // the user has set its numbers; null: none, today's prices. A bot without traits has none (neutral, as
    // Goals::Weights)
    FarTaste::Numbers const* taste{nullptr};
    // questing-3 QT45b (QT.38): with the taste, the far places are picked by the bot's own factors (NodeRoute::FarPick)
    // over each node's zone and the zones the bot has seen (sorted); no zones: today's pick
    NodeZones const* zones{nullptr};
    std::span<std::uint32_t const> seenZones{};
    // questing-4 QU48 (QU.36): the draw among equal new starts in the bot's zone (NodeRoute::Draw) over each node's
    // zone; no zones: no draw, today's route
    NodeZones const* drawZones{nullptr};
    NodeZones const* areas{nullptr};  // planner-7 PX9: each node's area (NodeRoute::Ask::areas); null: no such key
    float drawMargin{NodeRoute::DRAW_MARGIN};
    std::uint32_t drawControlPercent{NodeRoute::DRAW_CONTROL_PERCENT};
};

// The bot's prices, the route's (Build) and a zone's content's (QuestFields::ZoneContents) alike
inline QuestFields::Pricing PricingOf(Snapshot const& bot, RouteContext const& context, Depth const& depth = {})
{
    return {.weights = context.weights,
            .unlockBonus = context.unlockBonus,
            .level = bot.level,
            .race = bot.race,
            .cls = bot.cls,
            .upgrades = bot.upgrades,
            .rough = depth.rough,
            .taste = bot.traits ? depth.taste : nullptr,
            .tasteBot = FarTaste::BotOf(bot.bot, bot.traits, bot.race, bot.level),
            .chainUpgrades = bot.chainUpgrades,
            .gearBehind = Strength::LevelOf(Strength::Part::Gear, bot.strength) != Strength::PartLevel::Fine,
            .craftQuest = bot.craftQuest};
}

// Questing-3 QT3a (design 4): the worth of the needs the bot holds (the log's open objectives and ready quests, no
// take), each in every zone of the nodes that list it, once per zone (ZoneContents' `held`)
inline std::vector<QuestFields::ZoneWorth> HeldByZone(TravelGraph const& graph, NodeTargets const& targets,
                                                      NodeZones const& zones, std::span<QuestFields::Need const> needs)
{
    std::vector<QuestFields::ZoneWorth> held;
    std::vector<std::uint32_t> needZones;
    for (QuestFields::Need const& need : needs)
    {
        float const worth = need.worthPerCredit * static_cast<float>(need.left);
        if (need.objective == QuestFields::TAKE || worth <= 0.0f)
            continue;
        needZones.clear();
        for (std::uint32_t const id : NodeRoute::NodesOfNeed(targets, need).nodes)
            if (std::uint32_t const zone = zones.ZoneOf(graph.IndexOfId(id)))
                needZones.push_back(zone);
        std::sort(needZones.begin(), needZones.end());
        needZones.erase(std::unique(needZones.begin(), needZones.end()), needZones.end());
        for (std::uint32_t const zone : needZones)
            held.push_back({zone, worth});
    }
    return held;
}

// Questing-3 QT3a (QT.31, QT.36, design 4): each far route's move (Goals::FarMove): the zone of its far stop's node,
// the trip (that stop's walk), whether the bot has not seen the zone, the zone's content (ZoneContents with the held
// needs), the bot's taste for the zone and FarTaste::WorthOfMove at the route's rate from arrival (RateOf), by the
// depth's numbers (the first ones without) and the bot's factors. Without the nodes' zones no move is worth anything.
// QT5a (QT.46 a): the zone the bot stands in (`standZone`, the snapshot's; 0 unknown) divides the destination's bias
inline void PriceMoves(std::vector<Goals::RoutePlan>& farRoutes, TravelGraph const& graph, NodeTargets const& targets,
                       QuestIndex const& index, Take::Facts const& facts, QuestFields::Pricing const& pricing,
                       std::span<QuestFields::Need const> needs, Depth const& depth, std::uint32_t standZone)
{
    if (farRoutes.empty() || !depth.zones)
        return;
    FarTaste::Numbers const& numbers = depth.taste ? *depth.taste : FarTaste::FIRST_NUMBERS;
    std::vector<QuestFields::ZoneWorth> const held = HeldByZone(graph, targets, *depth.zones, needs);
    std::vector<QuestFields::ZoneWorth> const contents = QuestFields::ZoneContents(index, facts, pricing, held);
    for (Goals::RoutePlan& route : farRoutes)
    {
        if (route.orders.empty())
            continue;
        QuestOrder const& first = route.orders.front();
        Goals::FarMove& move = route.move;
        move.zone = first.node ? depth.zones->ZoneOf(graph.IndexOfId(first.node)) : 0;
        move.tripMinutes = first.walkMinutes;
        move.unseen = move.zone && !std::binary_search(depth.seenZones.begin(), depth.seenZones.end(), move.zone);
        move.content = QuestFields::ContentOf(contents, move.zone);
        move.taste = pricing.taste ? FarTaste::Taste(pricing.tasteBot, move.zone, *pricing.taste) : 1.0f;
        FarTaste::MoveWorth const worth =
            FarTaste::WorthOfMove({.rate = FarTaste::RateOf(route.worth, route.minutes, move.tripMinutes),
                                   .content = move.content,
                                   .tripMinutes = move.tripMinutes,
                                   .unseen = move.unseen,
                                   .zone = move.zone,
                                   .standZone = standZone},
                                  pricing.tasteBot, numbers);
        move.standZone = standZone;
        move.countedTrip = worth.countedTrip;
        move.contentMinutes = worth.contentMinutes;
        move.zoneFactor = worth.zoneFactor;
        move.explorer = worth.explorer;
        move.standBias = worth.standBias;
        move.draw = worth.draw;
        move.plainPerMinute = worth.plainPerMinute;
        move.perMinute = worth.perMinute;
    }
}

// Groups-guilds WS2a: what one bot's route lists, the bot's own (Build) and each member's of a group's plan
// (GroupRoute.h): its prices, the quests that give it no need, its log and its remembered nodes (each sorted), and the
// needs ListNeeds lists
struct Listing
{
    QuestFields::Pricing pricing;
    std::vector<std::uint32_t> notWorked;  // given up, set aside, away and waiting for company
    std::vector<std::uint32_t> notTaken;   // given up and away (its giver is gone)
    std::uint32_t triedQuest{0};           // CN.79: Situation::triedQuest
    std::vector<std::uint32_t> inLog;
    NodeMemory remembered;
    std::vector<QuestFields::Need> needs;
    bool safeVisits{false};                      // a sick bot's needs: its safe visits (QuestFields::SafeVisits)
    std::vector<Goals::EliteOffer> eliteOffers;  // WS3a: the elite quests its party lacks the strength for
    std::uint32_t yellowTakes{0};                // PN22: the yellow takes on the bot's map, before any left out
    std::vector<std::uint32_t> farTakes;         // PT3: sorted: the far lane's takes (NodeRoute::Ask::farTakes)
};

// Groups and guilds WS3a: the bot as its fight strength reads it (EliteQuest::FightStrength)
inline EliteQuest::Fighter FighterOf(Snapshot const& bot) { return {bot.worthHundredths, bot.healthPct, bot.level}; }

inline Listing ListingOf(Snapshot const& bot, RouteContext const& context, Goals::Situation const& situation,
                         Depth const& depth)
{
    Listing listing;
    listing.pricing = PricingOf(bot, context, depth);
    listing.triedQuest = situation.triedQuest;
    // WS3a: the bot's own fight strength; a group's plan sets its party's (GroupRoute::Build)
    listing.pricing.party = EliteQuest::LoneParty(bot.worthHundredths, bot.level);
    // Questing-4 QU36: the quests the planner set aside give no need either, for the route alone (the class
    // quests read givenUpQuests, the takes notTaken)
    std::vector<std::uint32_t> notDone;
    std::set_union(situation.givenUpQuests.begin(), situation.givenUpQuests.end(), situation.setAsideQuests.begin(),
                   situation.setAsideQuests.end(), std::back_inserter(notDone));
    // Planner PT5: the quests whose ender or giver is away or whose targets are dead (FailureBook::QuestsRefused)
    std::set_union(notDone.begin(), notDone.end(), situation.awayQuests.begin(), situation.awayQuests.end(),
                   std::back_inserter(listing.notWorked));
    std::set_union(situation.givenUpQuests.begin(), situation.givenUpQuests.end(), situation.awayQuests.begin(),
                   situation.awayQuests.end(), std::back_inserter(listing.notTaken));
    for (QuestSlot const& slot : bot.quests)
        if (slot.quest)
            listing.inLog.push_back(slot.quest);
    std::sort(listing.inLog.begin(), listing.inLog.end());
    listing.remembered = situation.remembered;
    std::sort(listing.remembered.dry.begin(), listing.remembered.dry.end());
    std::sort(listing.remembered.shut.begin(), listing.remembered.shut.end());
    std::sort(listing.remembered.emptied.begin(), listing.remembered.emptied.end(),
              [](EmptiedNode const& a, EmptiedNode const& b) { return a.node < b.node; });
    std::sort(listing.remembered.danger.begin(), listing.remembered.danger.end(),
              [](DangerNode const& a, DangerNode const& b) { return a.node < b.node; });
    std::sort(listing.remembered.creatures.begin(), listing.remembered.creatures.end());
    return listing;
}

// Questing classic QC8 (QC.4): the quests that wait for company give a lone bot's route no need. A route of several
// members never calls it
inline void LeaveForCompany(Listing& listing, Goals::Situation const& situation, std::uint32_t groupSize)
{
    for (std::uint32_t const quest : situation.companyQuests)
        if (Goals::WaitsForCompany(situation, quest, groupSize) && !Take::Holds(listing.notWorked, quest))
            listing.notWorked.insert(std::lower_bound(listing.notWorked.begin(), listing.notWorked.end(), quest),
                                     quest);
}

// The take rules' facts of the bot; elite and group quests only those its listing's party holds against (WS3a)
inline Take::Facts FactsOf(Snapshot const& bot, Listing const& listing)
{
    return {.race = bot.race,
            .level = bot.level,
            .party = listing.pricing.party,
            .rewarded = bot.rewardedQuests,
            .inLog = listing.inLog,
            .givenUp = listing.notTaken,
            .takeable = bot.takeable,
            .supplied = bot.supplied,
            .craftQuest = bot.craftQuest};
}

// Groups and guilds WS3a (plan 3.9 point 8): the elite and group quests the listing's party lacks the fight strength
// for, each once with the members it lacks (EliteQuest::MissingSlots, at most MAX_PARTY in all): of `candidates` those
// the take rules allow with elite quests allowed (Take::May with eliteGroup), and `withLog` the log's open ones (the
// caller's when Needs leaves them out: a group size of 1 or less). Never a dungeon, raid or PvP quest or one ended only
// inside a dungeon. Worth in quests (QuestWorth), work the objectives left by Detail::SecondsOf
inline void ListEliteOffers(Listing& listing, QuestIndex const& index, Snapshot const& bot, Take::Facts const& facts,
                            std::span<std::uint32_t const> candidates, bool withLog, std::uint8_t gap)
{
    EliteQuest::Party const& party = listing.pricing.party;
    if (!party.size)
        return;
    auto const offer = [&listing, &index, &party, gap](QuestRecord const& quest, QuestSlot const* slot)
    {
        if ((quest.flags & EliteQuest::NEVER_FLAGS) ||
            std::any_of(listing.eliteOffers.begin(), listing.eliteOffers.end(),
                        [&quest](Goals::EliteOffer const& held) { return held.quest == quest.id; }))
            return;
        std::uint32_t const slots =
            EliteQuest::MissingSlots(party, EliteQuest::FoeOf(quest), EliteQuest::MAX_PARTY, gap);
        if (!slots)
            return;
        float seconds = 0.0f;
        for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(quest); ++at)
        {
            if (!QuestFields::Detail::Worked(quest, at))
                continue;
            QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
            std::uint32_t const left =
                slot ? QuestFields::Detail::LeftOf(objective, *slot) : std::max<std::uint32_t>(objective.count, 1);
            seconds += static_cast<float>(left) * QuestFields::Detail::SecondsOf(objective);
        }
        listing.eliteOffers.push_back({quest.id, QuestFields::QuestWorth(quest, listing.pricing, index),
                                       seconds / 60.0f, static_cast<std::uint8_t>(slots), party.level});
    };
    Take::Facts open = facts;
    open.eliteGroup = true;
    for (std::uint32_t const id : candidates)
        if (QuestRecord const* quest = index.Find(id))
            if ((quest->flags & Take::GROUP_FLAGS) && !Take::May(*quest, open))
                offer(*quest, nullptr);
    if (!withLog)
        return;
    for (QuestSlot const& slot : bot.quests)
    {
        QuestRecord const* quest = slot.quest ? index.Find(slot.quest) : nullptr;
        if (!quest || (slot.state & QuestPlan::SLOT_COMPLETE) || !(quest->flags & Take::GROUP_FLAGS) ||
            Take::Holds(listing.notWorked, quest->id) || Take::IsRed(*quest, bot.level, bot.craftQuest) ||
            RefusedFor(*quest, bot.team) || Listed(*quest))
            continue;
        offer(*quest, &slot);
    }
}

// CN.74: the needs the log gives for one quest, by the rules of every quest (QuestFields::Needs): none for a quest that
// is not in it, given up, set aside, away, red, or an elite, group or instance quest its party does not hold against
inline std::vector<QuestFields::Need> OnlyQuestNeeds(Listing const& listing, QuestIndex const& index,
                                                     Snapshot const& bot, std::uint32_t groupSize, std::uint32_t quest)
{
    std::vector<QuestSlot> slot;
    std::copy_if(bot.quests.begin(), bot.quests.end(), std::back_inserter(slot),
                 [quest](QuestSlot const& held) { return held.quest == quest; });
    return QuestFields::Needs(index, slot, bot.team, listing.pricing, groupSize, listing.notWorked, listing.triedQuest);
}

// CN.78: whether a route of `quest` alone has something to go to on the bot's map: a need of it (OnlyQuestNeeds; a sick
// bot's safe visits) that is not wide, counts something (a grey quest's does not, and no route goes to one:
// NodeRoute::Offers) and that a node there holds. Read before the order is taken, so that a refusal is told at once; no
// search, so a node no way leads to shows at the plan
inline bool WorksOnlyQuest(TravelGraph const& graph, NodeTargets const& targets, Snapshot const& bot,
                           RouteContext const& context, Goals::Situation const& situation, std::uint32_t quest)
{
    if (!context.quests)
        return false;
    QuestIndex const& index = *context.quests;
    Listing const listing = ListingOf(bot, context, situation, {});
    std::vector<QuestFields::Need> needs = OnlyQuestNeeds(listing, index, bot, bot.groupSize, quest);
    if (situation.sickSafePlace)
        needs = QuestFields::SafeVisits(index, std::move(needs), bot.team, situation.sickSafePlace);
    auto const here = [&graph, mapId = bot.position.map](std::uint32_t id)
    {
        std::uint32_t const node = graph.IndexOfId(id);
        return node != TravelGraph::NO_NODE && graph.GetNode(node).mapId == mapId;
    };
    return std::any_of(needs.begin(), needs.end(),
                       [&targets, &here](QuestFields::Need const& need)
                       {
                           if (need.wide || !(need.worthPerCredit > 0.0f))
                               return false;
                           std::vector<std::uint32_t> const nodes = NodeRoute::NodesOfNeed(targets, need).nodes;
                           return std::any_of(nodes.begin(), nodes.end(), here);
                       });
}

// The needs of the bot's route (Build): the log's open objectives and ready quests by `groupSize` (QuestFields::Needs:
// elite, group and instance quests only above 1, or those its party holds against) and the takes the take rules allow
// the bot of every quest given on the map of the point; with far places the takes of the game's answer given on no
// giver of that map; a sick bot's safe visits of them. Groups-guilds WS2a: one listing for the bot alone and for each
// member of a group; WS3a: the elite offers of its party (ListEliteOffers)
// PN22: a take the log's accept would refuse as green beside yellow is no need (a planned take would end refused)
// CN.74: a bot told to do one quest (Situation::onlyQuest) has that quest's needs only: no take, far lane (AskOf) or
// elite offer. The yellow takes stay counted, for the log's accept reads them
inline void ListNeeds(Listing& listing, QuestIndex const& index, Snapshot const& bot, Goals::Situation const& situation,
                      std::uint32_t groupSize, std::uint32_t mapId, float x, float y, std::size_t farPlaces,
                      NodeRoute::Meter& meter)
{
    std::uint32_t const only = situation.onlyQuest;
    listing.needs =
        only ? OnlyQuestNeeds(listing, index, bot, groupSize, only)
             : QuestFields::Needs(index, bot.quests, bot.team, listing.pricing, groupSize, listing.notWorked);
    Take::Facts const facts = FactsOf(bot, listing);
    std::vector<std::uint32_t> const candidates = QuestFields::TakeCandidates(index, mapId, x, y, WHOLE_MAP_YARDS);
    if (!only)
        ListEliteOffers(listing, index, bot, facts, candidates, groupSize <= 1, situation.eliteGap);
    std::vector<QuestFields::Need> takes = QuestFields::TakeNeeds(index, facts, mapId, candidates, listing.pricing);
    listing.yellowTakes = static_cast<std::uint32_t>(
        std::count_if(takes.begin(), takes.end(), [&index, &bot](QuestFields::Need const& take)
                      { return NodeRoute::Yellow(take.quest, index, bot.level, bot.craftQuest); }));
    auto const green = [&index, &bot, yellow = listing.yellowTakes](QuestFields::Need const& take)
    {
        QuestRecord const* quest = index.Find(take.quest);
        return quest &&
               QuestLog::GreenBesideYellow(
                   QuestLog::GreenWork(*quest, bot.level, bot.craftQuest, QuestFields::WorkLeft(*quest, {})), yellow);
    };
    std::erase_if(takes, green);
    if (only)
        takes.clear();
    for (QuestFields::Need& take : takes)
        listing.needs.push_back(std::move(take));
    meter.takes += static_cast<std::uint32_t>(candidates.size());
    // Questing-3 QT2: the far lane's takes are the quests of the game's answer that no giver of the bot's map gives
    // (one given there is today's take, or none), at their givers on every map; after today's, so the near route's
    // needs are today's. QT3a: a giver the bot's side cannot use gives nothing (EnderUsable, as TakeNeed)
    if (farPlaces && !only)
    {
        auto const givenHere = [&index, mapId, team = bot.team](QuestRecord const& quest)
        {
            return std::any_of(quest.givers.begin(), quest.givers.end(),
                               [&index, mapId, team](std::uint32_t at)
                               {
                                   return at < index.places.size() && index.places[at].mapId == mapId &&
                                          EnderUsable(index.places[at], team);
                               });
        };
        std::vector<std::uint32_t> rest;
        for (std::uint32_t const id : bot.takeable)
            if (QuestRecord const* quest = index.Find(id))
                if (!givenHere(*quest))
                    rest.push_back(id);
        std::vector<QuestFields::Need> farTakes =
            QuestFields::TakeNeeds(index, facts, std::nullopt, rest, listing.pricing);
        std::erase_if(farTakes, green);
        for (QuestFields::Need& take : farTakes)
        {
            listing.farTakes.push_back(take.quest);
            listing.needs.push_back(std::move(take));
        }
        std::sort(listing.farTakes.begin(), listing.farTakes.end());
        listing.farTakes.erase(std::unique(listing.farTakes.begin(), listing.farTakes.end()), listing.farTakes.end());
        ListEliteOffers(listing, index, bot, facts, rest, false, situation.eliteGap);
        meter.takes += static_cast<std::uint32_t>(rest.size());
    }
    // Questing-3 QT8 (NR.4): a sick bot's route holds only what needs no fight in its safe area, the hand-ins and
    // takes at givers and enders its walk reaches inside it (the situation's test); nothing left: no route
    if (situation.sickSafePlace)
    {
        listing.needs = QuestFields::SafeVisits(index, std::move(listing.needs), bot.team, situation.sickSafePlace);
        listing.safeVisits = true;
    }
}

// What the route's ask points into, its caller's for the build
struct AskParts
{
    std::vector<std::uint32_t> dry;
    std::vector<NodeCrowd> crowd;
    NodeRoute::FarPick farPick;
    NodeRoute::Draw draw;
};

// planner-9 PR7: a node's area is voted by the quest places at it, so the bot's own area is its start node's, not the
// map's answer at its position (in a mine another one). 0: no areas, no node on the map, or a node without one
inline void SetOwnArea(NodeRoute::Ask& ask, TravelGraph const& graph)
{
    std::vector<std::uint32_t> const at =
        ask.areas ? graph.NearestNodes(ask.mapId, ask.x, ask.y, ask.z, 1) : std::vector<std::uint32_t>{};
    ask.area = at.empty() ? 0 : ask.areas->AreaOf(at.front());
}

// The bot's ask (Build): at its point and height, its level, side, run speed (the search's, NodeSearchSpeed), its
// memory, crowd, prices and wanted services, the depth's figures, its stop under way, far places, far pick and draw
inline NodeRoute::Ask AskOf(Snapshot const& bot, RouteContext const& context, Goals::Situation const& situation,
                            Depth const& depth, Listing const& listing, AskParts& parts, NodeRoute::Meter* meter)
{
    NodeRoute::Ask ask;
    ask.mapId = bot.position.map;
    ask.x = bot.position.x;
    ask.y = bot.position.y;
    ask.z = bot.position.z;
    ask.level = bot.level;
    ask.team = bot.team;
    ask.deadly = &context.deadly;
    ask.runSpeed = NodeSearchSpeed(bot.route);
    ask.groupSize = bot.groupSize;
    ask.givenUp = listing.notWorked;
    parts.dry = bot.groupSize ? listing.remembered.dry : DryAlone(listing.remembered);
    ask.dryNodes = parts.dry;
    ask.shutNodes = listing.remembered.shut;
    ask.emptiedNodes = listing.remembered.emptied;
    // Groups-guilds WS16b (WS.40): the danger entries against the bot alone, a party of one (ListingOf)
    ask.dangerNodes = listing.remembered.danger;
    ask.side = listing.pricing.party;
    ask.closedCreatures = listing.remembered.creatures;
    // Questing-4 QU23b: the other bots ordered to each node, as the job's snapshot counted them
    if (context.crowding)
        parts.crowd = CrowdOf(context.crowding->fieldBots, situation.fieldOrderNode);
    ask.crowd = parts.crowd;
    ask.pricing = listing.pricing;
    ask.meter = meter;
    ask.services = situation.wantedServices;
    ask.areas = depth.areas;
    ask.maxStops = depth.maxStops;
    ask.horizonMinutes = depth.horizonMinutes;
    ask.boundMinutes = depth.boundMinutes;
    ask.firstStops = depth.firstStops;
    ask.tieMargin = depth.tieMargin;
    ask.aheadEveryField = depth.aheadEveryField;
    // Questing-3 QT37 (QT.25): the stop the bot is walking to, the bench's where its depth names one
    ask.underWay = depth.underWay.node ? depth.underWay : situation.underWay;
    ask.farPlaces = situation.sickSafePlace || situation.onlyQuest ? 0 : depth.farPlaces;
    // Questing-4 QU39 (QU.33): a sick bot's takes open only safe visits
    ask.safe = situation.sickSafePlace ? &situation.sickSafePlace : nullptr;
    // Questing-3 QT45b (QT.38): a bot with a taste and the nodes' zones picks its far places by its own factors, one in
    // each zone other than its own (QT.39)
    if (listing.pricing.taste && depth.zones)
    {
        parts.farPick = {.bot = listing.pricing.tasteBot,
                         .numbers = *listing.pricing.taste,
                         .zones = depth.zones,
                         .seenZones = depth.seenZones,
                         .zone = bot.zone};
        ask.farPick = &parts.farPick;
    }
    // Questing-4 QU48 (QU.36): the bot's draw by its guid in the zone it is in
    if (depth.drawZones && bot.zone && !situation.noDraw)
    {
        parts.draw = {.guid = bot.bot,
                      .zone = bot.zone,
                      .zones = depth.drawZones,
                      .margin = depth.drawMargin,
                      .controlPercent = depth.drawControlPercent};
        ask.draw = &parts.draw;
    }
    return ask;
}

// The node build's plan as the goal model's: its orders (moved out of its stops), figures, gap and far routes. A
// failed first search leaves no stop; a later one keeps the stops found and marks the route cut short
inline Goals::RoutePlan RoutePlanOf(NodeRoute::Plan& plan)
{
    Goals::RoutePlan result;
    result.orders.reserve(plan.stops.size());
    for (Route::Stop& stop : plan.stops)
        result.orders.push_back(std::move(stop.order));
    result.worth = plan.worth;
    result.minutes = plan.minutes;
    result.walkCalls = plan.searches;
    result.unreached = std::move(plan.unreached);
    result.tie = static_cast<std::uint8_t>(plan.tie);
    result.ownArea = plan.ownArea;
    result.tieService = plan.tieService;
    result.tieServiceYards = plan.tieServiceYards;
    bool const failed = plan.failure != TravelRoute::Failure::None;
    result.noWay = failed && result.orders.empty();
    result.cutShort = failed && !result.orders.empty();
    for (NodeRoute::Plan& farPlan : plan.farRoutes)
    {
        Goals::RoutePlan& farRoute = result.farRoutes.emplace_back();
        for (Route::Stop& stop : farPlan.stops)
            farRoute.orders.push_back(std::move(stop.order));
        farRoute.worth = farPlan.worth;
        farRoute.minutes = farPlan.minutes;
        farRoute.walkCalls = farPlan.searches;
        farRoute.cutShort = farPlan.failure != TravelRoute::Failure::None;
        farRoute.handInStops = std::move(farPlan.handInStops);
        farRoute.handIns = std::move(farPlan.handIns);
    }
    return result;
}

// Groups and guilds WS20b (WS.80): where an elite offer's target stands: the graph indexes of the nodes on `mapId`
// that hold a worked objective of the quest the slot has left (every worked one for a quest not in the log), as the
// route finds a need's nodes (NodeRoute::NodesOfNeed over the objective's sources, else its places), ascending
inline std::vector<std::uint32_t> EliteNodes(TravelGraph const& graph, NodeTargets const& targets,
                                             QuestIndex const& index, QuestRecord const& quest, QuestSlot const* slot,
                                             std::uint8_t team, std::uint32_t mapId)
{
    std::vector<std::uint32_t> found;
    for (std::uint32_t at = 0; at < QuestExec::ObjectiveCount(quest); ++at)
    {
        if (!QuestFields::Detail::Worked(quest, at))
            continue;
        QuestObjective const& objective = QuestExec::ObjectiveAt(quest, at);
        if (slot && !QuestFields::Detail::LeftOf(objective, *slot))
            continue;
        QuestFields::Need need;
        need.quest = quest.id;
        need.objective = at;
        need.kind = QuestFields::Detail::KindOf(QuestExec::WorkOf(objective, team));
        need.sources = QuestFields::Detail::SourcesOf(index, quest, at, need.kind);
        need.places = QuestFields::Detail::PlacesOf(objective, team);
        need.wide = need.kind == QuestFields::NeedKind::Loot && need.sources.size() > QuestFields::WIDE_SOURCES;
        need.left = 1;
        for (std::uint32_t const id : NodeRoute::NodesOfNeed(targets, need).nodes)
        {
            std::uint32_t const node = graph.IndexOfId(id);
            if (node != TravelGraph::NO_NODE && graph.GetNode(node).mapId == mapId)
                found.push_back(node);
        }
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

// The near route's reach for a build's elite offers (WS.80): each offer's target nodes on the route's map
// (EliteNodes) and the seconds the build's first search, from the route's point, prices them at. The search is the
// near route's own: a node is within reach when that search reaches it within the ask's bound (NodeRoute::NearNode)
struct EliteReach
{
    std::vector<std::vector<std::uint32_t>> nodes;  // by offer: graph indexes
    std::vector<std::vector<float>> seconds;        // by offer and node: the first search's; empty: none was made
};

// The reach of `offers` for a route on `mapId`: each offer's quest read from the first bot whose log holds it
inline EliteReach EliteReachOf(TravelGraph const& graph, NodeTargets const& targets, QuestIndex const& index,
                               std::span<Goals::EliteOffer const> offers, std::span<Snapshot const* const> bots,
                               std::uint32_t mapId)
{
    EliteReach reach;
    for (Goals::EliteOffer const& offer : offers)
    {
        QuestRecord const* quest = index.Find(offer.quest);
        QuestSlot const* slot = nullptr;
        for (Snapshot const* bot : bots)
            for (QuestSlot const& held : bot->quests)
                if (!slot && held.quest == offer.quest)
                    slot = &held;
        reach.nodes.push_back(quest && !bots.empty()
                                  ? EliteNodes(graph, targets, index, *quest, slot, bots.front()->team, mapId)
                                  : std::vector<std::uint32_t>{});
    }
    return reach;
}

// The route's search, which also keeps the first answer's seconds at the reach's nodes (the build's first step
// searches from the route's point: NodeRoute::Build, Detail::Look); a failed first search keeps none. Logic cost LG18:
// a first search asked for some nodes (the wide one, which ends once its listed nodes are settled) is asked for the
// reach's nodes too, so their seconds are the whole search's; a search asked for every node, and every search after
// the first, goes on as asked. A node left unsettled all the same reads UNREACHED: no offer stands there
inline NodeRoute::Search ReachingSearch(NodeRoute::Search const& search, EliteReach& reach)
{
    return [search, &reach](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
    {
        if (!reach.seconds.empty())
            return search(from, boundSeconds, wanted);
        std::vector<std::uint32_t> asked;
        if (!wanted.empty())
        {
            asked.assign(wanted.begin(), wanted.end());
            for (std::vector<std::uint32_t> const& nodes : reach.nodes)
                asked.insert(asked.end(), nodes.begin(), nodes.end());
        }
        TravelRoute::NodeCosts costs =
            search(from, boundSeconds, asked.empty() ? wanted : std::span<std::uint32_t const>(asked));
        if (costs.failure == TravelRoute::Failure::None)
            for (std::vector<std::uint32_t> const& nodes : reach.nodes)
            {
                std::vector<float>& seconds = reach.seconds.emplace_back();
                for (std::uint32_t const at : nodes)
                {
                    float const priced = at < costs.seconds.size() ? costs.seconds[at] : TravelRoute::UNREACHED;
                    seconds.push_back(TravelRoute::Searched(priced) ? priced : TravelRoute::UNREACHED);
                }
            }
        return costs;
    };
}

// WS.80: an elite offer stays only when a node of its target is within the near route's reach on `mapId` (seconds
// within `boundSeconds`), and stands at the nearest by those seconds (the lower node id at a tie), the way there its
// walk; with no first search none stays
inline void PlaceEliteOffers(std::vector<Goals::EliteOffer>& offers, EliteReach const& reach, TravelGraph const& graph,
                             std::uint32_t mapId, float boundSeconds)
{
    std::vector<Goals::EliteOffer> kept;
    for (std::size_t i = 0; i < offers.size() && i < reach.seconds.size(); ++i)
    {
        std::optional<std::size_t> best;
        for (std::size_t j = 0; j < reach.nodes[i].size(); ++j)
        {
            float const seconds = reach.seconds[i][j];
            if (!(seconds <= boundSeconds))
                continue;
            if (best && (seconds > reach.seconds[i][*best] ||
                         (seconds == reach.seconds[i][*best] &&
                          graph.GetNode(reach.nodes[i][j]).id >= graph.GetNode(reach.nodes[i][*best]).id)))
                continue;
            best = j;
        }
        if (!best)
            continue;
        TravelGraphNode const& node = graph.GetNode(reach.nodes[i][*best]);
        Goals::EliteOffer offer = offers[i];
        offer.place = Place{mapId, node.x, node.y, node.z};
        offer.walkMinutes = reach.seconds[i][*best] / QuestFields::SECONDS_PER_MINUTE;
        kept.push_back(offer);
    }
    offers = std::move(kept);
}

// Questing-2 QS24c: the route of the bot on its map over the travel graph's nodes (NodeRoute::Build; decisions QS.16,
// QS.17). The needs are the log's open objectives and ready quests and the takes the take rules allow the bot of every
// quest given on its map (no radius: a node beyond each step's bound is no stop of the route). Questing-3 QT2 (QT.31,
// QT.32): a depth with far places adds the takes of the game's answer given on other maps, at their givers there, and
// the result carries the far places' routes; a sick bot gets none. Each step's search is the caller's, from the bot at
// its point and height, then from the stop before; the ask's run speed is the one the search walks at, so the ender at
// place reads the search's seconds as yards (NodeSearchSpeed). The gap is `unreached`; no risk is read (DP.23: the
// danger is the search's and awareness's). The meter, the caller's or one of its own, counts the steps' loops, the
// takes asked and the nodes refused for their ground; with a timer the needs, the search, the listing, the offers and
// the choice are timed and each reported once per build (this build's share of a caller's meter). A failed first search
// or no search gives no route, a later failed search one cut short. The depth is the stops, horizon, bound and first
// stops. A sick bot's needs are its safe visits (QuestFields::SafeVisits). The situation's stop under way (questing-3
// QT37) comes after work at hand in the tie's order (NodeRoute::TieKey)
inline Goals::RoutePlan Build(TravelGraph const& graph, NodeTargets const& targets, NodeRoute::Search const& search,
                              Snapshot const& bot, RouteContext const& context, Goals::Situation const& situation,
                              PartTimer const& timer = {}, NodeRoute::Meter* meter = nullptr, Depth const& depth = {})
{
    using Meter = NodeRoute::Meter;
    Goals::RoutePlan result;
    if (!context.quests || !search || !Goals::Finite(bot.position))
        return result;
    Meter own;
    if (!meter)
        meter = &own;
    // Planner-3 PV8: the compared routes go into the result (the `compared` rows), and to a meter that asks for them
    NodeRoute::ComparedRoutes compared;
    NodeRoute::ComparedRoutes* const asked = std::exchange(meter->compared, &compared);
    std::array<std::uint64_t, Meter::PARTS> const nanosBefore = meter->nanos;
    std::uint64_t const farBefore = meter->farNanos;
    std::uint32_t const deadlyBefore = meter->deadlyNodes;
    std::uint32_t const searchesBefore = meter->searches;
    std::uint32_t const expandedBefore = meter->expanded;
    std::uint32_t const listedBefore = meter->listedRead;
    std::optional<Meter::Clock::time_point> begun;
    if (timer)
        begun = Meter::Clock::now();
    QuestIndex const& index = *context.quests;
    Listing listing = ListingOf(bot, context, situation, depth);
    LeaveForCompany(listing, situation, bot.groupSize);
    AskParts parts;
    NodeRoute::Ask ask = AskOf(bot, context, situation, depth, listing, parts, meter);
    SetOwnArea(ask, graph);
    ListNeeds(listing, index, bot, situation, bot.groupSize, ask.mapId, ask.x, ask.y, ask.farPlaces, *meter);
    ask.farTakes = listing.farTakes;
    // Groups and guilds WS20b (WS.80): the elite offers' reach, read from the build's own first search
    std::array<Snapshot const*, 1> const reachBots{&bot};
    EliteReach reach = EliteReachOf(graph, targets, index, listing.eliteOffers, reachBots, ask.mapId);
    NodeRoute::Search const reaching =
        listing.eliteOffers.empty() ? NodeRoute::Search{} : ReachingSearch(search, reach);
    // Planner-2 PT4 (PT.1): the far move the goal model picks (Goals::BestFarRoute over the moves PriceMoves prices),
    // whose route takes the hand-ins that pay before its trip (NodeRoute::Detail::FarHandIns). The moves priced here
    // are the plan's, so no move is priced twice
    std::vector<Goals::FarMove> pricedMoves;
    bool movesPriced = false;
    NodeRoute::FarRater const farRate =
        [&](std::span<NodeRoute::Plan const> farPlans) -> std::optional<NodeRoute::FarRate>
    {
        Goals::RoutePlan moves;
        moves.farRoutes.resize(farPlans.size());
        for (std::size_t i = 0; i < farPlans.size(); ++i)
        {
            Goals::RoutePlan& route = moves.farRoutes[i];
            if (!farPlans[i].stops.empty())
                route.orders.push_back(farPlans[i].stops.front().order);
            route.worth = farPlans[i].worth;
            route.minutes = farPlans[i].minutes;
        }
        PriceMoves(moves.farRoutes, graph, targets, index, FactsOf(bot, listing), listing.pricing, listing.needs, depth,
                   bot.zone);
        pricedMoves.clear();
        for (Goals::RoutePlan const& route : moves.farRoutes)
            pricedMoves.push_back(route.move);
        movesPriced = true;
        Goals::RoutePlan const* const best = Goals::BestFarRoute(moves, bot.race, bot.level);
        if (!best)
            return std::nullopt;
        return NodeRoute::FarRate{static_cast<std::size_t>(best - moves.farRoutes.data()), best->move.perMinute};
    };
    if (ask.farPlaces && depth.zones)
        ask.farRate = &farRate;
    std::uint64_t needsMicros = 0;
    if (begun)
        needsMicros = static_cast<std::uint64_t>(std::max<long long>(
            std::chrono::duration_cast<std::chrono::microseconds>(Meter::Clock::now() - *begun).count(), 0));

    NodeRoute::Plan plan = NodeRoute::Build(graph, targets, index, listing.needs, ask, reaching ? reaching : search);
    PlaceEliteOffers(listing.eliteOffers, reach, graph, ask.mapId, ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE);
    meter->compared = asked;
    result = RoutePlanOf(plan);
    if (compared.routes.size() > 1)
        for (NodeRoute::ComparedRoute const& route : compared.routes)
            result.compared.push_back({route.node, route.nodes.size() > 1 ? route.nodes[1] : 0,
                                       route.nodes.size() > 2 ? route.nodes[2] : 0, route.word, route.worthAtCommon,
                                       route.worth, route.minutes, route.taken});
    if (asked && !compared.routes.empty())
        *asked = std::move(compared);
    result.safeVisits = listing.safeVisits;
    result.yellowTakes = listing.yellowTakes;
    result.eliteOffers = std::move(listing.eliteOffers);
    result.deadlyFields = meter->deadlyNodes - deadlyBefore;
    std::optional<Meter::Clock::time_point> pricingMoves;
    if (timer && ask.farPlaces)
        pricingMoves = Meter::Clock::now();
    if (movesPriced && pricedMoves.size() == result.farRoutes.size())
        for (std::size_t i = 0; i < pricedMoves.size(); ++i)
            result.farRoutes[i].move = pricedMoves[i];
    else
        PriceMoves(result.farRoutes, graph, targets, index, FactsOf(bot, listing), listing.pricing, listing.needs,
                   depth, bot.zone);
    if (pricingMoves)
        meter->farNanos += static_cast<std::uint64_t>(std::max<long long>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Meter::Clock::now() - *pricingMoves).count(), 0));
    if (timer)
    {
        auto const micros = [&](Meter::Part part) { return (meter->nanos[part] - nanosBefore[part]) / 1000; };
        timer(PART_NEEDS, needsMicros);
        timer(PART_STOPS, micros(Meter::SEARCH) + micros(Meter::LIST) + micros(Meter::OFFERS) + micros(Meter::CHOOSE));
        timer(PART_SEARCH, micros(Meter::SEARCH));
        timer(PART_LIST, micros(Meter::LIST));
        timer(PART_OFFERS, micros(Meter::OFFERS));
        timer(PART_CHOOSE, micros(Meter::CHOOSE));
        if (ask.farPlaces)
            timer(PART_FAR, (meter->farNanos - farBefore) / 1000);
        timer(PART_SEARCHES, meter->searches - searchesBefore);
        timer(PART_EXPANDED, meter->expanded - expandedBefore);
        timer(PART_LISTED, meter->listedRead - listedBefore);
        std::uint32_t handInSearches = 0;  // the far routes': the near route makes none
        for (NodeRoute::Plan const& farPlan : plan.farRoutes)
            handInSearches += farPlan.handInSearches;
        timer(PART_HANDIN, handInSearches);
    }
    return result;
}

// Questing-2 QS24c: Goals::PlanGoals' build function over the travel graph's node targets, each step's search the
// job's (PlannerRouteCost.h's NodeSearch over the bot's route snapshot); none while the targets are not published or
// there is no search (the graph not ready). The graph and a meter handed in outlive the build function. Questing-3
// QT3b (design 1): with the nodes' zones, a bot whose far route is its way on (Situation::routeMoves) gets the far
// lane: LIVE_FAR_PLACES places by its own factors, the taste's first numbers and the zones it has seen
constexpr std::size_t LIVE_FAR_PLACES = 4;  // QT.38

// Groups-2 GR24e: the zone draws a far taste reads: none under the constraint nozonedraw (so a case's far choice does
// not hang on where the run's other bots stand), else the last crowding pass's; none without a pass
inline std::vector<FarTaste::ZoneDraw> DrawsFor(bool noZoneDraw, std::vector<FarTaste::ZoneDraw> const* crowding)
{
    return noZoneDraw || !crowding ? std::vector<FarTaste::ZoneDraw>{} : *crowding;
}

inline Goals::RouteBuild Builder(TravelGraph const& graph, std::shared_ptr<NodeTargets const> targets,
                                 std::shared_ptr<NodeZones const> zones, NodeRoute::Search search, PartTimer timer = {},
                                 NodeRoute::Meter* meter = nullptr,
                                 std::uint32_t drawControlPercent = NodeRoute::DRAW_CONTROL_PERCENT)
{
    if (!targets || !search)
        return {};
    return [&graph, targets = std::move(targets), zones = std::move(zones), search = std::move(search),
            timer = std::move(timer), meter, drawControlPercent](Snapshot const& bot, RouteContext const& context,
                                                                 Goals::Model const&, Goals::Situation const& situation)
    {
        Depth depth;
        // Questing-4 QU49 (QU.36): the draw runs wherever the zones are known, apart from the far lane
        if (zones)
        {
            depth.drawZones = zones.get();
            depth.areas = zones.get();
            depth.drawControlPercent = drawControlPercent;
        }
        // The user, 2026-12-14 (zone balance): the first numbers with the zone draws of the job's crowding snapshot
        FarTaste::Numbers numbers = FarTaste::FIRST_NUMBERS;
        numbers.draws = DrawsFor(situation.noZoneDraw, context.crowding ? &context.crowding->zoneDraws : nullptr);
        if (zones && situation.routeMoves)
        {
            depth.farPlaces = LIVE_FAR_PLACES;
            depth.taste = &numbers;
            depth.zones = zones.get();
            depth.seenZones = situation.seenZones;
        }
        return Build(graph, *targets, search, bot, context, situation, timer, meter, depth);
    };
}
}  // namespace GoalRoute
}  // namespace Planner

#endif
