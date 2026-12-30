/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODEROUTE_H
#define _PLAYERBOT_NODEROUTE_H

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ErrandRules.h"
#include "NodeOffers.h"
#include "NodeTargets.h"
#include "NodeZones.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"
#include "QuestRoute.h"
#include "RouteRules.h"
#include "TraitRules.h"
#include "TravelGraph.h"

// The quest route on travel graph nodes (questing-2 QS24b; decisions QS.17, QS.20, QS.23, QS.24, QS.25; questing-3
// QT28, decisions QT.17, QT.19): from the log's needs and the takes, a short list of orders for the bot's next half
// hour. Each step runs one search from where the bot then is (the bot first, then the node of the stop before, at its
// point and height) and takes the node with the most worth per minute of walk and priced stay, its walk the search's
// seconds; the first stop is that of the best whole route (Build). The offers are those of NodeOffers.h,
// listed need-first once for the route and computed again only for the nodes of the needs a stop served. A node with
// no seconds within the bound is no candidate: there is no radius and no walk budget. A stop's expected credits come
// off the needs (Route::Advance), so a target two nodes hold is taken once; no node is a stop twice; no stop lies in a
// closed square or beside one. The first stop hands in a ready quest when its ender is at place from the bot (150 yd
// at run speed), however little it is worth. The route's rules otherwise are Route's (QuestRoute.h): the horizon, the
// stop limit, the stay, the first stops. Pure rules for a planner worker: no game header, no
// config, no state (the search is injected). tests/node-route-selftest.cpp proves them on planted graphs
namespace Planner
{
namespace NodeRoute
{
constexpr float AT_PLACE_YARDS = 150.0f;  // QS.23: the reach (100 walked yd) and 50
// Questing-3 QT34 (QT.23, the user): the first stop's choices and the whole routes compared for it within this share of
// the best are equal, and the tie's figures decide among them (Tie, Build). QT33's bench: 156 of 197 recorded first
// choices are that close; the tie changed 71 first stops, nearly all to a nearer one, for 1.3 % of the forecast worth
constexpr float TIE_MARGIN = 0.2f;
// Questing-4 QU48 (QU.36): the draw's own margin, a share of the best first-step value (DrawPick), and its numbers:
// each quest's draw from the bot's guid (DrawOf), and the control group, one bot in DRAW_CONTROL that draws nothing
constexpr float DRAW_MARGIN = 0.35f;
constexpr std::uint64_t DRAW_SALT = 0xD4A3C0FFEE5A17EDULL;
constexpr std::uint32_t DRAW_CONTROL_PERCENT = 10;  // Playerbots.Questing.DrawControlPercent's default (QU49)
// Planner PN3: an interact reach, how far from an NPC an order that ends at it leaves the bot (TieKeyOf)
constexpr float VISIT_REACH_YARDS = 5.0f;

// Questing-3 QT45b (QT.38): the bot's own factors on the far places' pick (FarTaste::PickValue): the bot, the numbers,
// each node's zone and the zones the bot has seen (sorted). A node of zone 0 counts as seen
struct FarPick
{
    FarTaste::Bot bot{};
    FarTaste::Numbers numbers{};
    NodeZones const* zones{nullptr};
    std::span<std::uint32_t const> seenZones{};
    std::uint32_t zone{0};  // QT45b round 4 (QT.39): the zone the bot is in, which gives no far place; 0: none known
};

// Questing-4 QU48 (QU.36): the draw's inputs: the bot's guid, the zone it is in, each node's zone and the margin
struct Draw
{
    std::uint64_t guid{0};
    std::uint32_t zone{0};  // 0: none known, no draw
    NodeZones const* zones{nullptr};
    float margin{DRAW_MARGIN};                           // 0: no draw
    std::uint32_t controlPercent{DRAW_CONTROL_PERCENT};  // the control group's share of the guids, 0-100
};

struct Plan;

// Planner-2 PT4 (PT.1): the far move a build's far routes give, as the goal model picks it (GoalRoute::Build: the
// moves GoalRoute::PriceMoves prices, Goals::BestFarRoute): the route's index among them and the move's worth per
// minute, in the routes' worth units. None: no move, so no hand-ins before a trip
struct FarRate
{
    std::size_t route{0};
    float perMinute{0.0f};
};
using FarRater = std::function<std::optional<FarRate>(std::span<Plan const> farRoutes)>;

// Planner-2 PT4: the enders one far move's hand-ins may search from (Detail::FarHandIns), the most promising first;
// each search is bounded by the trip and the hand-ins' worth over the move's rate. The stops taken are at most as many
constexpr std::size_t MAX_FAR_HAND_IN_SEARCHES = 8;

// What a route is asked for: the bot at its point and height, the route's tuning values, and what the plan needs to
// see the log as it will be
struct Ask
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint8_t level{1};
    std::uint8_t team{0};             // 0 Alliance, 1 Horde
    DeadlyAt const* deadly{nullptr};  // awareness's ground at a node's point and height; null: none is deadly
    float runSpeed{0.0f};             // yards per second for the ender at place; 0: QuestPlan::DEFAULT_RUN_SPEED
    std::uint8_t groupSize{0};
    std::span<std::uint32_t const> givenUp;  // sorted: the bot's given-up quests, which give no need
    float stayMinutes{Route::STAY_MINUTES};
    float horizonMinutes{Route::HORIZON_MINUTES};
    float boundMinutes{BOUND_MINUTES};  // each step's search; below the horizon since QS24d
    std::size_t maxStops{Route::MAX_STOPS};
    float allowanceYards{Route::ALLOWANCE_YARDS};
    std::span<std::uint32_t const> dryNodes;  // sorted: nodes whose field work the bot's memory leaves out (NodeMemory)
    std::span<std::uint32_t const> shutNodes;   // sorted: nodes the bot's memory leaves out whole
    std::span<EmptiedNode const> emptiedNodes;  // sorted by node: nodes the bot saw empty, with the seconds since
    std::span<NodeCrowd const> crowd;           // sorted by node: the other bots ordered to a node (QU23a, QU.37)
    // Groups-guilds WS16b (WS.40): sorted by node: the memory's danger entries, whose nodes list fight needs only when
    // `side` holds against them (OfferAsk::dangerNodes); `side` the bot alone (GoalRoute::AskOf) or the group's party
    // (GroupRoute::Build)
    std::span<DangerNode const> dangerNodes;
    EliteQuest::Party side{};
    std::span<QuestCreature const> closedCreatures;  // sorted: NodeMemory::creatures (OfferAsk::closedCreatures)
    QuestFields::Pricing pricing{};
    QuestFields::PlaceTest const* safe{nullptr};  // questing-4 QU39 (QU.33): a sick bot's safe area (Route::Ask::safe)
    // Test inputs, not tuning values: the first stops a whole route is built from, and whether the build reads a
    // search it has made again
    std::size_t firstStops{Route::FIRST_STOPS};
    bool rememberSearches{true};
    // A test input: the look ahead tries every field for every giver, not only those of its own quests
    bool aheadEveryField{false};
    // A test input: the tie's margin (TIE_MARGIN); 0: the larger figure wins by any margin
    float tieMargin{TIE_MARGIN};
    // The stop under way (questing-3 QT36b; QT37: the planner job's, GoalRoute::Build), put after work at hand in the
    // tie's order (TieKey); node 0: none
    UnderWay underWay{};
    // Groups-guilds WS17b (WS.48): the group's held stop (QuestGroupRules::Stop, GroupRoute::Build): while a choice
    // lists its node it is the first stop, before work at hand and the tie (HeldChoice); node 0: none, every lone route
    UnderWay held{};
    // Questing-3 QT2 (QT.31, QT.32): a test input, as firstStops is: the far places Build gives a route of their own
    // beside the near route; 0: none, the build of today (no wide search, the needs listed on the route's map only)
    std::size_t farPlaces{0};
    // Questing-3 QT45b (QT.38): the far places picked by the bot's own factors (Detail::FarRoutes); null: by worth per
    // minute of trip and stay, today's pick
    FarPick const* farPick{nullptr};
    // Planner-2 PT3: sorted: the quests of the far lane's takes (GoalRoute::ListNeeds), whose work the near route's
    // look ahead leaves out (Detail::LookAhead)
    std::span<std::uint32_t const> farTakes;
    // Planner-2 PT4 (PT.1): the far move's rate (FarRater), whose route gets the hand-ins that pay before its trip;
    // null: no far route gets any (the group's route, the tests of the far lane alone)
    FarRater const* farRate{nullptr};
    // Questing-4 QU48 (QU.36): the bot's draw among equal new starts in its zone (DrawPick); null: none, today's build
    Draw const* draw{nullptr};
    // Planner-7 PX9 (PX.4): the area the bot stands in and each node's (TieKey::ownArea); area 0 or null: no such key
    std::uint32_t area{0};
    NodeZones const* areas{nullptr};
    // Questing-4 QU50 (QU.38): the places that serve the bot's wanted needs; a stop whose order ends within reach of
    // one is before the others in the tie (TieKey::servesNeed). Empty: no such key
    std::span<WorldTravel::WantedService const> services;
    // Groups-guilds WS2a: a group's members, by their bit in QuestFields::Need::members (Route::Ask::members); empty:
    // the bot's own route
    std::span<Route::MemberAsk const> members;
    Meter* meter{nullptr};  // null: nothing is counted and no clock is read
};

struct Plan
{
    std::vector<Route::Stop> stops;
    float worth{0.0f};    // the sum of the stops' worth
    float minutes{0.0f};  // the sum of the walks and the priced stays
    // The gap `unreached`: the bot's open needs that are not wide and that no node holds, each quest and objective
    // once, with its count left
    std::vector<QuestOrderNeed> unreached;
    std::uint32_t searches{0};    // asked of the search: one per step of every route built, less those read again
    std::uint32_t remembered{0};  // steps that read a search of the same build again
    // A search failed: at the first step the plan is empty, at a later one the route ends with the stops before it
    TravelRoute::Failure failure{TravelRoute::Failure::None};
    TieWord tie{TieWord::None};  // what the tie decided of the first stop (Build)
    bool ownArea{false};         // the first stop is work in the bot's own area (TieKey::ownArea), tied or not
    // The wanted need's service the tie counted and its largest yards from the NPCs of the stop's order; set when tie
    // is Need
    std::optional<WorldTravel::WantedService> tieService;
    float tieServiceYards{0.0f};
    // Questing-3 QT2: the far places' routes (Ask::farPlaces), best first; each begins with its far stop, whose walk
    // is the trip. Their searches are their own, not the plan's
    std::vector<Plan> farRoutes;
    // Planner-2 PT4 (PT.1): on the far route the move's rate picks only (Ask::farRate, Detail::FarHandIns): the
    // hand-in stops before its trip in walk order, each order's walk from the stop before (the first's from the bot);
    // every ready quest the rule priced, those taken first in walk order, then those left by quest; the searches its
    // enders asked, apart from `searches`
    std::vector<QuestOrder> handInStops;
    std::vector<FarHandIn> handIns;
    std::uint32_t handInSearches{0};
};

// A candidate as the next stop: its worth per minute of the search's walk and its priced stay
struct Choice
{
    Candidate candidate;
    float value{0.0f};
};

// The value order: the larger worth per minute first, ties by node id
inline bool ValueBefore(Choice const& a, Choice const& b)
{
    return a.value != b.value ? a.value > b.value : a.candidate.node < b.candidate.node;
}

// Questing-3 QT24: the print's listing of the first step's choices (Meter::choices)
constexpr std::size_t LISTED_CHOICES = 5;

enum class ChoiceKind : std::uint8_t
{
    Field,
    HandIn,
    Take
};

// A quest's share of a choice's worth (its credits there times their worth per credit) and that share split by the
// quest's worth's terms (Take::WorthParts, scaled to the share): count, followUp and item add up to the share
struct QuestPart
{
    std::uint32_t quest{0};
    float worth{0.0f};
    float count{0.0f};  // with the colour's share
    float followUp{0.0f};
    float item{0.0f};
    float colourShare{0.0f};
};

struct ListedChoice
{
    std::uint32_t node{0};
    ChoiceKind kind{ChoiceKind::Field};
    float worth{0.0f};
    float walkMinutes{0.0f};
    float stayMinutes{0.0f};        // the priced stay
    float value{0.0f};              // Route::StopValue of the worth, the walk and the stay
    bool taken{false};              // the route's first stop
    std::vector<QuestPart> quests;  // in the order of their first need
};

inline void Price(Plan& plan)
{
    plan.worth = 0.0f;
    plan.minutes = 0.0f;
    for (Route::Stop const& stop : plan.stops)
    {
        plan.worth += stop.worth;
        plan.minutes += stop.order.walkMinutes + stop.order.pricedMinutes;
    }
}

inline float WorthPerMinute(Plan const& plan) { return plan.minutes > 0.0f ? plan.worth / plan.minutes : 0.0f; }

namespace Detail
{
inline Route::Ask RouteAskOf(Ask const& ask)
{
    Route::Ask route;
    route.team = ask.team;
    route.groupSize = ask.groupSize;
    route.givenUp = ask.givenUp;
    route.pricing = ask.pricing;
    route.safe = ask.safe;
    route.members = ask.members;
    return route;
}

inline OfferAsk OfferAskOf(Ask const& ask)
{
    OfferAsk offers;
    offers.mapId = ask.mapId;
    offers.level = ask.level;
    offers.team = ask.team;
    offers.deadly = ask.deadly;
    offers.stayMinutes = ask.stayMinutes;
    offers.dryNodes = ask.dryNodes;
    offers.emptiedNodes = ask.emptiedNodes;
    offers.crowdNodes = ask.crowd;
    offers.dangerNodes = ask.dangerNodes;
    offers.side = ask.side;
    offers.closedCreatures = ask.closedCreatures;
    offers.meter = ask.meter;
    offers.rough = ask.pricing.rough;
    offers.everyMap = ask.farPlaces > 0;
    return offers;
}

inline bool HandsIn(Offer const& offer, std::span<Need const> needs)
{
    return std::any_of(offer.needs.begin(), offer.needs.end(),
                       [&needs](NeedCredits const& one) { return needs[one.need].kind == NeedKind::HandIn; });
}
}  // namespace Detail

// Questing-3 QT2 (QT.32): a node within the ask's bound on the route's map is near; another is far
inline bool NearNode(Candidate const& candidate, Ask const& ask)
{
    return candidate.mapId == ask.mapId && candidate.seconds <= ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE;
}

// Questing-4 QU39 (QU.30 E1): what a candidate counts and the stay it is priced by: its offer's own (with the work its
// takes open at its node, QU.32: Candidate::joined), or, when it takes quests, with the next stop they open
// (Candidate::opened) if that is more per minute
struct StopCount
{
    float worth{0.0f};
    float stayMinutes{0.0f};
};

inline StopCount CountOf(Candidate const& candidate)
{
    Offer const& offer = *candidate.offer;
    StopCount const own{offer.worth, offer.pricedMinutes};
    if (!(candidate.opened > 0.0f))
        return own;
    StopCount const ahead{offer.worth + candidate.opened, offer.pricedMinutes + candidate.openedMinutes};
    float const walk = candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
    return Route::StopValue(ahead.worth, walk, ahead.stayMinutes) > Route::StopValue(own.worth, walk, own.stayMinutes)
               ? ahead
               : own;
}

inline float ValueOf(Candidate const& candidate)
{
    StopCount const count = CountOf(candidate);
    return Route::StopValue(count.worth, candidate.seconds / QuestFields::SECONDS_PER_MINUTE, count.stayMinutes);
}

// The choices for the next stop from one search's candidates: best count per minute of walk and priced stay first
// (ValueOf), ties by node id. None far (beyond the ask's bound or on another map: NearNode), none the route used, none
// the bot's memory shuts (a dry node's field work is left out by its offer: Offers::List)
inline std::vector<Choice> Choices(std::span<Candidate const> candidates, Ask const& ask,
                                   std::span<std::uint32_t const> used = {})
{
    std::vector<Choice> choices;
    for (Candidate const& candidate : candidates)
    {
        if (!NearNode(candidate, ask) || std::find(used.begin(), used.end(), candidate.node) != used.end() ||
            std::binary_search(ask.shutNodes.begin(), ask.shutNodes.end(), candidate.node))
            continue;
        float const value = ValueOf(candidate);
        if (value > 0.0f)
            choices.push_back({candidate, value});
    }
    std::sort(choices.begin(), choices.end(), ValueBefore);
    return choices;
}

// The first stop's exception: the best choice that hands in a ready quest within AT_PLACE_YARDS of the bot at run
// speed, or none
inline Choice const* AtHand(std::span<Choice const> choices, std::span<Need const> needs, Ask const& ask)
{
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : QuestPlan::DEFAULT_RUN_SPEED;
    float const within = AT_PLACE_YARDS / speed;
    for (Choice const& choice : choices)
        if (choice.candidate.seconds <= within && Detail::HandsIn(*choice.candidate.offer, needs))
            return &choice;
    return nullptr;
}

// Questing-3 QT34 (QT.23): the tie's order of equal choices, by figures that count. First work at hand (the stop lies
// within AT_PLACE_YARDS of where the route stands and goes on with a quest of the log: a credit that is no take), then
// the stop under way (QT37, QT.25: a bot under way keeps its mind), then a quest with credits (questing-4 QU39, QU.30:
// field work of a quest whose work left is below the whole), then the bot's own area while it has work (planner-7 PX9,
// PX.4: a hand-in or a field there; before a needed service, which else draws the bot out of it with a hand-in left),
// then a needed service (QU.38), then the yellow quests handed in, then the shorter walk to the stop
struct TieKey
{
    bool atHand{false};
    bool underWay{false};  // questing-3 QT36b, QT37: the ask's stop under way
    bool begun{false};
    bool ownArea{false};     // planner-7 PX9 (PX.4): a stop in the bot's area that is no mere take
    bool servesNeed{false};  // questing-4 QU50 (QU.38): the stop's order ends within reach of a wanted need's service
    WorldTravel::WantedService const* service{nullptr};  // the best such service, into Ask::services
    float serviceYards{0.0f};
    std::uint32_t yellowHandIns{0};
    float walkSeconds{0.0f};
};

inline bool TieBefore(TieKey const& a, TieKey const& b)
{
    if (a.atHand != b.atHand)
        return a.atHand;
    if (a.underWay != b.underWay)
        return a.underWay;
    if (a.begun != b.begun)
        return a.begun;
    if (a.ownArea != b.ownArea)
        return a.ownArea;
    if (a.servesNeed != b.servesNeed)
        return a.servesNeed;
    if (a.yellowHandIns != b.yellowHandIns)
        return a.yellowHandIns > b.yellowHandIns;
    return a.walkSeconds < b.walkSeconds;
}

// The first figure in which a key put before another differs from it
inline TieWord TieWordOf(TieKey const& taken, TieKey const& other)
{
    if (taken.atHand != other.atHand)
        return TieWord::AtHand;
    if (taken.underWay != other.underWay)
        return TieWord::UnderWay;
    if (taken.begun != other.begun)
        return TieWord::Begun;
    if (taken.ownArea != other.ownArea)
        return TieWord::OwnArea;
    if (taken.servesNeed != other.servesNeed)
        return TieWord::Need;
    return taken.yellowHandIns != other.yellowHandIns ? TieWord::Yellow : TieWord::Walk;
}

inline bool Yellow(std::uint32_t quest, QuestIndex const& index, std::uint8_t level, std::uint32_t craftQuest)
{
    QuestRecord const* record = index.Find(quest);
    return record && Take::ColourOf(*record, level, craftQuest) == Take::Colour::Yellow;
}

// Questing-3 QT36b: the choice is the ask's stop under way, the same node and word (the node first: the offer is read
// only for the choice at that node)
inline bool IsUnderWay(Choice const& choice, Ask const& ask)
{
    if (!ask.underWay.node || choice.candidate.node != ask.underWay.node)
        return false;
    QuestOrderWord const word = choice.candidate.offer->visitOnly ? QuestOrderWord::HandIn : QuestOrderWord::Field;
    return word == ask.underWay.word;
}

// Groups-guilds WS17b (WS.48): the choice that holds the group's stop: of those at its node the best by value, one of
// its word first. Null when none is held or no choice lists the node (its work done, its node dry, shut or unreached)
inline Choice const* HeldChoice(std::span<Choice const> choices, Ask const& ask)
{
    if (!ask.held.node)
        return nullptr;
    Choice const* atNode = nullptr;
    for (Choice const& choice : choices)
    {
        if (choice.candidate.node != ask.held.node)
            continue;
        QuestOrderWord const word = choice.candidate.offer->visitOnly ? QuestOrderWord::HandIn : QuestOrderWord::Field;
        if (word == ask.held.word)
            return &choice;
        if (!atNode)
            atNode = &choice;
    }
    return atNode;
}

// Planner PN3: where the order of a visit stop can end: the NPCs it visits, per need the usable place nearest the
// node's point. Empty when a need has none
inline std::vector<WorldTravel::ErrandPlace> VisitPlaces(Choice const& choice, std::span<Need const> needs,
                                                         QuestIndex const& index, Ask const& ask)
{
    WorldTravel::ErrandPlace const point{choice.candidate.mapId, choice.candidate.x, choice.candidate.y,
                                         choice.candidate.z};
    std::vector<WorldTravel::ErrandPlace> visits;
    for (NeedCredits const& one : choice.candidate.offer->needs)
    {
        Need const& need = needs[one.need];
        QuestRecord const* quest = index.Find(need.quest);
        if (!quest)
            return {};
        WorldTravel::ErrandPlace nearest;
        float nearestYards = std::numeric_limits<float>::infinity();
        for (std::uint32_t at : need.kind == NeedKind::HandIn ? quest->enders : quest->givers)
        {
            if (at >= index.places.size())
                continue;
            QuestPlace const& place = index.places[at];
            FieldKind const kind = place.isObject ? FieldKind::Object : FieldKind::Creature;
            if (!EnderUsable(place, ask.team) ||
                std::none_of(need.sources.begin(), need.sources.end(), [&](NeedSource const& source)
                             { return source.kind == kind && source.entry == place.entry; }))
                continue;
            WorldTravel::ErrandPlace const here{place.mapId, place.x, place.y, place.z};
            float const yards = WorldTravel::Yards(point, here);  // infinite on another map
            if (yards < nearestYards)
            {
                nearest = here;
                nearestYards = yards;
            }
        }
        if (std::isinf(nearestYards))
            return {};
        visits.push_back(nearest);
    }
    return visits;
}

inline TieKey TieKeyOf(Choice const& choice, std::span<Need const> needs, QuestIndex const& index, Ask const& ask)
{
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : QuestPlan::DEFAULT_RUN_SPEED;
    bool const inReach = choice.candidate.seconds <= AT_PLACE_YARDS / speed;
    TieKey key;
    key.walkSeconds = choice.candidate.seconds;
    key.underWay = IsUnderWay(choice, ask);
    // Planner PN3: a field order ends wherever its last target stood, so only a visit stop has the need key
    if (!ask.services.empty() && choice.candidate.offer->visitOnly)
    {
        std::vector<WorldTravel::ErrandPlace> const visits = VisitPlaces(choice, needs, index, ask);
        for (WorldTravel::WantedService const& service : ask.services)
        {
            float farthest = visits.empty() ? std::numeric_limits<float>::infinity() : 0.0f;
            for (WorldTravel::ErrandPlace const& visit : visits)
                farthest = std::max(farthest, WorldTravel::Yards(visit, service.Place));
            if (farthest <= WorldTravel::STOP_JOIN_YARDS - VISIT_REACH_YARDS &&
                (!key.service || farthest < key.serviceYards))
            {
                key.service = &service;
                key.serviceYards = farthest;
            }
        }
        key.servesNeed = key.service != nullptr;
    }
    bool const inArea = ask.areas && ask.area && ask.areas->AreaOf(choice.candidate.index) == ask.area;
    for (NeedCredits const& one : choice.candidate.offer->needs)
    {
        Need const& need = needs[one.need];
        key.ownArea = key.ownArea || (inArea && need.kind != NeedKind::Take);
        key.atHand = key.atHand || (inReach && need.kind != NeedKind::Take);
        key.begun = key.begun || (need.workPerCredit > 0.0f && need.workLeft < QuestFields::WHOLE_WORK);
        key.yellowHandIns +=
            need.kind == NeedKind::HandIn && Yellow(need.quest, index, ask.level, ask.pricing.craftQuest) ? 1 : 0;
    }
    return key;
}

// The yellow quests a route hands in at the stops it reaches before the minutes (WorthAt's stops)
inline std::uint32_t YellowHandIns(Plan const& plan, float minutes, QuestIndex const& index, std::uint8_t level,
                                   std::uint32_t craftQuest)
{
    std::uint32_t count = 0;
    float at = 0.0f;
    for (Route::Stop const& stop : plan.stops)
    {
        at += stop.order.walkMinutes;
        if (!(at < minutes))
            break;
        for (QuestOrderNeed const& need : stop.order.expected)
            count += need.objective == ORDER_HAND_IN && Yellow(need.quest, index, level, craftQuest) ? 1 : 0;
        at += stop.order.pricedMinutes;
    }
    return count;
}

// The choices within the ask's tie margin of the best, put in the tie's order (stable: an equal key keeps the value
// order); the rest stay behind them. Nothing moves without a margin
inline void Tie(std::vector<Choice>& choices, std::span<Need const> needs, QuestIndex const& index, Ask const& ask)
{
    if (!(ask.tieMargin > 0.0f) || choices.size() < 2)
        return;
    float const floor = choices.front().value * (1.0f - ask.tieMargin);
    std::size_t equal = 1;
    while (equal < choices.size() && choices[equal].value >= floor)
        ++equal;
    if (equal < 2)
        return;
    std::vector<std::pair<TieKey, Choice>> tied;
    tied.reserve(equal);
    for (std::size_t i = 0; i < equal; ++i)
        tied.emplace_back(TieKeyOf(choices[i], needs, index, ask), choices[i]);
    std::stable_sort(tied.begin(), tied.end(),
                     [](auto const& a, auto const& b) { return TieBefore(a.first, b.first); });
    for (std::size_t i = 0; i < equal; ++i)
        choices[i] = tied[i].second;
}

// Questing-4 QU48 (QU.36): the bot's draw for a quest, a number from 0 to 1 from its guid and the quest's id (one step
// of TraitRules' generator, as FarTaste::Taste seeds it), the same on every build and never stored
inline float DrawOf(std::uint64_t guid, std::uint32_t quest)
{
    std::uint64_t state = ((guid << 32) | quest) ^ DRAW_SALT;
    return static_cast<float>(static_cast<double>(TraitRules::NextRandom(state) >> 11) * 0x1.0p-53);
}

// The control group, by the guid's residue: (guid / 10) % 100 below the percent draws nothing (QU49; another residue
// than the plan strength's control group, so the two do not coincide)
inline bool InDrawControl(std::uint64_t guid, std::uint32_t percent = DRAW_CONTROL_PERCENT)
{
    return (guid / 10) % 100 < percent;
}

// The choice starts something new: no work at hand, not the stop under way, no quest with credits and no hand-in
inline bool StartsNew(Choice const& choice, std::span<Need const> needs, QuestIndex const& index, Ask const& ask)
{
    TieKey const key = TieKeyOf(choice, needs, index, ask);
    if (key.atHand || key.underWay || key.begun)
        return false;
    for (NeedCredits const& one : choice.candidate.offer->needs)
        if (needs[one.need].kind == NeedKind::HandIn)
            return false;
    return true;
}

// A choice's draw: the highest of the quests it takes or begins
inline float ChoiceDraw(Choice const& choice, std::span<Need const> needs, std::uint64_t guid)
{
    float drawn = 0.0f;
    for (NeedCredits const& one : choice.candidate.offer->needs)
        drawn = std::max(drawn, DrawOf(guid, needs[one.need].quest));
    return drawn;
}

// Questing-4 QU48 (QU.36, PLAN 3.7 rule 2): the second pick after the first stop is settled. It runs only when that
// stop starts something new and lies in the bot's zone; the candidates are the choices that start something new, lie
// in the bot's zone and are valued at least (1 - margin) of the best, and the highest draw wins (an equal draw keeps
// the first stop). Planner-8 PQ11: where the first stop is own-area work, only own-area work is a candidate, so the
// draw does not take the bot out of an area that has work. The draw is no factor on a quest's worth, decides nothing
// about leaving the zone and never moves work at hand, the stop under way, a begun quest or a hand-in. Returns the
// winner's index, else the choices' count
inline std::size_t DrawPick(std::vector<Choice> const& choices, Choice const& first, std::span<Need const> needs,
                            QuestIndex const& index, Ask const& ask)
{
    Draw const* const draw = ask.draw;
    if (!draw || !draw->zones || !draw->zone || !(draw->margin > 0.0f) ||
        InDrawControl(draw->guid, draw->controlPercent))
        return choices.size();
    auto const inZone = [draw](Choice const& choice)
    { return draw->zones->ZoneOf(choice.candidate.index) == draw->zone; };
    if (!inZone(first) || !StartsNew(first, needs, index, ask))
        return choices.size();
    bool const ownOnly = TieKeyOf(first, needs, index, ask).ownArea;
    float best = 0.0f;
    for (Choice const& choice : choices)
        best = std::max(best, choice.value);
    float const floor = best * (1.0f - draw->margin);
    float most = ChoiceDraw(first, needs, draw->guid);
    std::size_t winner = choices.size();
    for (std::size_t i = 0; i < choices.size(); ++i)
    {
        Choice const& choice = choices[i];
        if (&choice == &first || choice.value < floor || !inZone(choice) || !StartsNew(choice, needs, index, ask) ||
            (ownOnly && !TieKeyOf(choice, needs, index, ask).ownArea))
            continue;
        float const drawn = ChoiceDraw(choice, needs, draw->guid);
        if (drawn > most)
        {
            most = drawn;
            winner = i;
        }
    }
    return winner;
}

// A choice as the print lists it: its values copied (an offer lives only until the next List or Changed), its worth
// split per quest (the work its takes open at the node too: Offer::opened, into `opening`) and by the quest's terms
// at the ask's prices
inline ListedChoice ListedOf(Choice const& choice, std::span<Need const> needs, QuestIndex const& index, Ask const& ask,
                             bool taken, std::span<Need const> opening = {})
{
    Offer const& offer = *choice.candidate.offer;
    ListedChoice listed;
    listed.node = choice.candidate.node;
    listed.kind = !offer.visitOnly                ? ChoiceKind::Field
                  : Detail::HandsIn(offer, needs) ? ChoiceKind::HandIn
                                                  : ChoiceKind::Take;
    listed.worth = offer.worth;
    listed.walkMinutes = choice.candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
    listed.stayMinutes = offer.pricedMinutes;
    listed.value = choice.value;
    listed.taken = taken;
    auto const add = [&listed](Need const& need, float credits)
    {
        auto part = std::find_if(listed.quests.begin(), listed.quests.end(),
                                 [&need](QuestPart const& known) { return known.quest == need.quest; });
        if (part == listed.quests.end())
            part = listed.quests.insert(listed.quests.end(), QuestPart{need.quest});
        part->worth += credits * need.worthPerCredit;
    };
    for (NeedCredits const& one : offer.needs)
        add(needs[one.need], one.credits);
    for (NeedCredits const& one : offer.opened)
        add(opening[one.need], one.credits);
    for (QuestPart& part : listed.quests)
    {
        QuestRecord const* record = index.Find(part.quest);
        if (!record)
            continue;
        Take::WorthParts const whole = QuestFields::QuestParts(*record, ask.pricing, index);
        float const sum = whole.Sum();
        float const scale = sum > 0.0f ? part.worth / sum : 0.0f;
        part.count = whole.colourShare * whole.count * scale;
        part.followUp = whole.followUp * scale;
        part.item = whole.item * scale;
        part.colourShare = whole.colourShare;
    }
    return listed;
}

// The first LISTED_CHOICES choices in the order the first stops are taken from (Tie's within its margin, then value
// order) and the taken one when it ranks below them (AtHand), marked
inline std::vector<ListedChoice> ListChoices(std::span<Choice const> choices, Choice const& taken,
                                             std::span<Need const> needs, QuestIndex const& index, Ask const& ask,
                                             std::span<Need const> opening = {})
{
    std::vector<ListedChoice> listed;
    std::size_t const shown = std::min(choices.size(), LISTED_CHOICES);
    for (std::size_t i = 0; i < shown; ++i)
        listed.push_back(ListedOf(choices[i], needs, index, ask, &choices[i] == &taken, opening));
    if (static_cast<std::size_t>(&taken - choices.data()) >= shown)
        listed.push_back(ListedOf(taken, needs, index, ask, true, opening));
    // Questing-3 QT36b: and the stop under way, so the prototype's print reads its value; groups-guilds WS17b: and the
    // choices at the group's held stop
    for (std::size_t i = shown; i < choices.size(); ++i)
        if (&choices[i] != &taken &&
            (IsUnderWay(choices[i], ask) || (ask.held.node && choices[i].candidate.node == ask.held.node)))
            listed.push_back(ListedOf(choices[i], needs, index, ask, false, opening));
    return listed;
}

// A choice as an order: the node and its point with its height, the point's square as `cell`, the offer's credits
// rounded as Route takes them, hand-ins first; questing-4 QU39 (QU.32): the work its takes open at the node
// (Offer::opened, into `opening`, the look ahead's needs) last, after the takes that open it. The offer's stay bounds
// the order (a stop of hand-ins and takes alone lasts their seconds); its priced time is what the plan expects, and the
// worth per minute is of that
inline QuestOrder OrderOf(Choice const& choice, std::span<Need const> needs, Ask const& ask,
                          std::span<Need const> opening = {})
{
    Candidate const& candidate = choice.candidate;
    Offer const& offer = *candidate.offer;
    QuestOrder order;
    std::vector<QuestOrderNeed> rest;
    for (NeedCredits const& one : offer.needs)
    {
        Need const& need = needs[one.need];
        QuestOrderNeed const expected{need.quest, need.objective, Route::Detail::Taken(need, one.credits),
                                      need.members};
        (need.kind == NeedKind::HandIn ? order.expected : rest).push_back(expected);
    }
    order.expected.insert(order.expected.end(), rest.begin(), rest.end());
    for (NeedCredits const& one : offer.opened)
    {
        Need const& need = opening[one.need];
        order.expected.push_back({need.quest, need.objective, Route::Detail::Taken(need, one.credits), need.members});
    }
    order.word = offer.visitOnly ? QuestOrderWord::HandIn : QuestOrderWord::Field;
    order.end = QuestOrderEnd::Done;
    order.mapId = ask.mapId;
    order.x = candidate.x;
    order.y = candidate.y;
    order.cell = FieldCellKeyAt(ask.mapId, candidate.x, candidate.y);
    order.allowanceYards = ask.allowanceYards;
    order.walkMinutes = candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
    order.minutes = offer.minutes;
    order.pricedMinutes = offer.pricedMinutes;
    order.worthPerMinute = Route::StopValue(offer.worth, 0.0f, order.pricedMinutes);
    order.node = candidate.node;
    order.crowdBots = offer.crowdBots;
    order.spawns = offer.spawns;
    order.z = candidate.z;
    return order;
}

// What a route has earned after the minutes: a walk earns nothing, a stay evenly over its priced time
inline float WorthAt(Plan const& plan, float minutes)
{
    float worth = 0.0f;
    float at = 0.0f;
    for (Route::Stop const& stop : plan.stops)
    {
        at += stop.order.walkMinutes;
        if (!(at < minutes))
            break;
        float const stay = stop.order.pricedMinutes;
        if (stay > 0.0f && at + stay > minutes)
        {
            worth += stop.worth * (minutes - at) / stay;
            break;
        }
        worth += stop.worth;
        at += stay;
    }
    return worth;
}

// Questing-3 QT28: a route compared for the first stop (Meter::compared), by its first stop and its worth at the
// common time, beside its own worth and minutes
struct ComparedRoute
{
    std::uint32_t node{0};
    QuestOrderWord word{QuestOrderWord::Field};
    float worthAtCommon{0.0f};
    float worth{0.0f};
    float minutes{0.0f};
    std::size_t stops{0};
    bool taken{false};
    std::vector<std::uint32_t> nodes;  // planner-3 PV8: every stop's node in order, the first `node`
    float walkMinutes{0.0f};           // the first stop's walk
};

// Planner-3 PV8: the first step's field choice (work on a held quest) with the shortest walk; node 0 for none
struct NearWork
{
    std::uint32_t node{0};
    float minutes{0.0f};
};

struct ComparedRoutes
{
    float commonMinutes{0.0f};  // the shortest route's minutes
    bool atHand{false};         // a hand-in at place was the first stop: one route, no comparison
    std::vector<ComparedRoute> routes;
    NearWork nearWork;
};

inline ComparedRoute ComparedOf(Plan const& plan, float commonMinutes, bool taken)
{
    ComparedRoute route;
    if (!plan.stops.empty())
    {
        route.node = plan.stops.front().order.node;
        route.word = plan.stops.front().order.word;
        route.walkMinutes = plan.stops.front().order.walkMinutes;
    }
    for (Route::Stop const& stop : plan.stops)
        route.nodes.push_back(stop.order.node);
    route.worthAtCommon = WorthAt(plan, commonMinutes);
    route.worth = plan.worth;
    route.minutes = plan.minutes;
    route.stops = plan.stops.size();
    route.taken = taken;
    return route;
}

// Read before the first stop is taken: a take lists the step's offers again, which the choices point into
inline NearWork NearWorkOf(std::span<Choice const> choices)
{
    NearWork nearest;
    for (Choice const& choice : choices)
    {
        if (choice.candidate.offer->visitOnly)
            continue;
        float const minutes = choice.candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
        if (nearest.node && !(minutes < nearest.minutes))
            continue;
        nearest.node = choice.candidate.node;
        nearest.minutes = minutes;
    }
    return nearest;
}

namespace Detail
{
// A route being built: its stops, the log as they leave it, that log's offers, the nodes used, where the bot then is;
// questing-4 QU39: the needs the log's takes not yet taken would open (AheadNeeds) and their offers (LookAhead)
struct Walk
{
    Plan plan;
    Route::Log log;
    Offers offers;
    std::vector<std::uint32_t> used;
    Place from;
    Route::Log ahead;
    Offers aheadOffers;
};

// The needs the takes open; none of the quests `leftOut` (sorted)
inline std::vector<Need> AheadNeeds(QuestIndex const& index, Route::Ask const& advance, std::span<Need const> needs,
                                    std::span<std::uint32_t const> leftOut = {})
{
    std::vector<Need> ahead;
    for (Need const& need : needs)
    {
        if (need.kind != NeedKind::Take || !need.left || std::binary_search(leftOut.begin(), leftOut.end(), need.quest))
            continue;
        std::vector<Need> opened = Route::Detail::Opened(index, advance, need.quest, need.members);
        ahead.insert(ahead.end(), std::make_move_iterator(opened.begin()), std::make_move_iterator(opened.end()));
    }
    return ahead;
}

// One build's searches. Its routes pass the same places (the bot's, a node two of them stop at) with the same bot and
// bound, so a place asked before is read again. An answer is good until the next From. Questing-3 QT2 (QT.31): with
// the far lane the first search has no bound, the wide search that prices every node the bot can reach, on any map;
// within the bound its seconds are those of the bounded search (TravelRoute::CostsFrom ends at the bound), so the
// near steps that read it again see what they see today (Choices)
class Searches
{
public:
    Searches(Search const& search, Ask const& ask)
        : _search(search),
          _bound(ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE),
          _remember(ask.rememberSearches),
          _wide(ask.farPlaces > 0),
          _meter(ask.meter)
    {
    }

    // Logic cost LG18: the nodes the first, wide search is read for (Build: the first look's listings); it ends once
    // they are settled (TravelRoute::NodeCosts::wanted)
    void Want(std::vector<std::uint32_t> nodes) { _wanted = std::move(nodes); }

    TravelRoute::NodeCosts const& From(Place const& from, Plan& plan)
    {
        TravelRoute::NodeCosts* costs = nullptr;
        if (_remember)
            for (auto& [place, known] : _seen)
                if (place.map == from.map && place.x == from.x && place.y == from.y && place.z == from.z)
                    costs = &known;
        bool const read = costs != nullptr;
        std::uint32_t searched = 0;  // the nodes this call settled
        if (!read)
        {
            if (!_remember)
                _seen.clear();
            costs = &_seen
                         .emplace_back(from, _search(from, _wide ? TravelRoute::UNREACHED : _bound,
                                                     _wide ? std::span<std::uint32_t const>(_wanted)
                                                           : std::span<std::uint32_t const>()))
                         .second;
            _wide = false;
            searched = costs->expandedNodes;
        }
        else if (costs->cut)
        {
            // Logic cost LG18: the wide search (the only one asked for its nodes) read again, by a walk at the bot's
            // place, knows only the first look's nodes: it is made whole, as it was before, and still counted as read
            *costs = _search(from, TravelRoute::UNREACHED, {});
            searched = costs->expandedNodes;
        }
        ++(read ? plan.remembered : plan.searches);
        if (_meter)
        {
            ++(read ? _meter->remembered : _meter->searches);
            _meter->expanded += searched;
            _meter->Lap(Meter::SEARCH);
        }
        return *costs;
    }

private:
    Search const& _search;
    float _bound;
    bool _remember;
    bool _wide;  // the next search is the first, the wide one
    Meter* _meter;
    std::vector<std::uint32_t> _wanted;  // logic cost LG18: the wide search's (Want); empty: every node
    std::deque<std::pair<Place, TravelRoute::NodeCosts>> _seen;
};

// Questing-4 QU39 (QU.32): an ahead need as a take's stay leaves it (Route::Advance's reading): its count left after
// the stay's credits and its pull read anew over its quest's work left
struct LeftAhead
{
    std::uint32_t need{0};  // into Walk::ahead
    float left{0.0f};
    float worthPerCredit{0.0f};
};

// The ahead needs of each quest a take's stay worked (Offer::opened), as the stay leaves them
inline void LeftByStay(Offer const& stay, std::span<Need const> ahead, std::vector<LeftAhead>& left)
{
    left.clear();
    for (NeedCredits const& opened : stay.opened)
    {
        std::uint32_t const quest = ahead[opened.need].quest;
        if (std::any_of(left.begin(), left.end(),
                        [&ahead, quest](LeftAhead const& known) { return ahead[known.need].quest == quest; }))
            continue;
        std::size_t const first = left.size();
        float workLeft = 0.0f;
        std::array<float, QuestFields::MEMBER_BITS> held{};  // by member, as QuestFields::Repull
        for (std::uint32_t i = 0; i < ahead.size(); ++i)
        {
            Need const& need = ahead[i];
            if (need.quest != quest)
                continue;
            std::uint32_t taken = 0;
            for (NeedCredits const& one : stay.opened)
                taken += one.need == i ? Route::Detail::Taken(need, one.credits) : 0;
            float const count = static_cast<float>(need.left - std::min(taken, need.left));
            float const work = count * need.workPerCredit;
            workLeft += work;
            for (std::uint32_t member = 0; member < held.size(); ++member)
                if (need.members & (1u << member))
                    held[member] += work;
            left.push_back({i, count, need.worthPerCredit});
        }
        for (std::size_t k = first; k < left.size(); ++k)
        {
            Need const& need = ahead[left[k].need];
            if (!(need.workPerCredit > 0.0f))
                continue;
            float mine = need.members ? 0.0f : workLeft;
            for (std::uint32_t member = 0; member < held.size(); ++member)
                if (need.members & (1u << member))
                    mine += held[member] / static_cast<float>(std::popcount(need.members));
            left[k].worthPerCredit = QuestFields::PullPerCredit(need.worth, need.workPerCredit, mine);
        }
    }
}

// Questing-4 QU39 (QU.30 E1, QU.32): a take counts nothing itself, so a candidate that takes quests is priced with the
// work the takes open at its own node, done in the same stay (Offers::Opening; the candidate's offer is then that
// stay's: Candidate::joined), and judged one stop ahead: the best next stop of the quests it takes (their needs as
// Route::Advance opens them, Walk::ahead, at the nodes this search priced: not its own, none the route used or the
// memory shuts, on its map within the bound), counting what the stay leaves of each need (LeftByStay), by both stops'
// count over both stops' minutes. The walk between them is the longer of the straight line at run speed and the
// search's walk beyond the candidate, neither longer than the walk itself, so no search is made from it. Planner-2
// PT3: the near route's look (not `farLane`) judges only a near giver, and only by stops within the bound from the
// bot, as the bounded search prices them (the far lane's first search has no bound)
inline void LookAhead(Walk& walk, std::span<Candidate> candidates, TravelRoute::NodeCosts const& costs, Ask const& ask,
                      bool farLane = false)
{
    if (walk.ahead.needs.empty() ||
        std::none_of(candidates.begin(), candidates.end(), [](Candidate const& one) { return one.offer->takes; }))
        return;
    float const elapsed = walk.plan.minutes * QuestFields::SECONDS_PER_MINUTE;
    std::vector<Candidate> const next = walk.aheadOffers.Priced(walk.ahead.needs, costs, elapsed);
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : QuestPlan::DEFAULT_RUN_SPEED;
    float const bound = ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE;
    std::vector<std::uint32_t> quests;
    std::vector<LeftAhead> left;
    // The fields a stop may be judged by, and by their quests. A giver tries only its own quests' fields: any other
    // counts 0 for it, which the test below drops without a trace, and those tried keep `next`'s order, so ties fall
    // as they would over every field
    std::vector<std::pair<std::uint32_t, std::uint32_t>> questFields;  // quest, index into `next`
    std::vector<std::uint32_t> fields;                                 // indices into `next`, rising
    for (std::uint32_t at = 0; at < next.size(); ++at)
    {
        Candidate const& field = next[at];
        if ((!farLane && field.seconds > bound) ||
            std::find(walk.used.begin(), walk.used.end(), field.node) != walk.used.end() ||
            std::binary_search(ask.shutNodes.begin(), ask.shutNodes.end(), field.node))
            continue;
        if (ask.aheadEveryField)
            fields.push_back(at);
        else
            for (NeedCredits const& one : field.offer->needs)
                questFields.emplace_back(walk.ahead.needs[one.need].quest, at);
    }
    std::sort(questFields.begin(), questFields.end());
    questFields.erase(std::unique(questFields.begin(), questFields.end()), questFields.end());
    for (Candidate& giver : candidates)
    {
        if (!giver.offer->takes || (!farLane && !NearNode(giver, ask)))
            continue;
        quests.clear();
        for (NeedCredits const& one : giver.offer->needs)
            if (walk.log.needs[one.need].kind == NeedKind::Take)
                quests.push_back(walk.log.needs[one.need].quest);
        if (std::optional<Offer> stay = walk.offers.Opening(giver.node, walk.log.needs, walk.aheadOffers,
                                                            walk.ahead.needs, quests, elapsed + giver.seconds))
        {
            giver.joined = std::make_shared<Offer const>(std::move(*stay));
            giver.offer = giver.joined.get();
        }
        LeftByStay(*giver.offer, walk.ahead.needs, left);
        float const walkMinutes = giver.seconds / QuestFields::SECONDS_PER_MINUTE;
        float best = 0.0f;
        if (!ask.aheadEveryField)
        {
            fields.clear();
            for (std::uint32_t const quest : quests)
                for (auto known = std::lower_bound(questFields.begin(), questFields.end(), std::make_pair(quest, 0u));
                     known != questFields.end() && known->first == quest; ++known)
                    fields.push_back(known->second);
            std::sort(fields.begin(), fields.end());
            fields.erase(std::unique(fields.begin(), fields.end()), fields.end());
        }
        for (std::uint32_t const at : fields)
        {
            Candidate const& field = next[at];
            if (field.node == giver.node || field.mapId != giver.mapId)
                continue;
            float const between =
                std::max(std::hypot(field.x - giver.x, field.y - giver.y) / speed, field.seconds - giver.seconds);
            if (between > bound)
                continue;
            float count = 0.0f;
            for (NeedCredits const& one : field.offer->needs)
            {
                Need const& need = walk.ahead.needs[one.need];
                if (std::find(quests.begin(), quests.end(), need.quest) == quests.end())
                    continue;
                auto const after = std::find_if(left.begin(), left.end(),
                                                [&one](LeftAhead const& known) { return known.need == one.need; });
                count += after == left.end() ? one.credits * need.worthPerCredit
                                             : std::min(one.credits, after->left) * after->worthPerCredit;
            }
            float const minutes = between / QuestFields::SECONDS_PER_MINUTE + field.offer->pricedMinutes;
            float const value =
                Route::StopValue(giver.offer->worth + count, walkMinutes, giver.offer->pricedMinutes + minutes);
            if (!(count > 0.0f) || !(value > best))
                continue;
            best = value;
            giver.opened = count;
            giver.openedMinutes = minutes;
        }
    }
}

// One step's look from where the route stands: its search, the offers it prices as the bot will find them (a take's
// one stop ahead: LookAhead), the choices; `priced`, when asked, the candidates the choices came from as the far lane
// prices them (FarRoutes): judged ahead by `farWalk`'s look ahead (null: the walk's) over the whole search
inline std::vector<Choice> Look(Walk& walk, Searches& searches, Ask const& ask, TravelRoute::Failure& failure,
                                std::vector<Candidate>* priced = nullptr, Walk* farWalk = nullptr)
{
    TravelRoute::NodeCosts const& costs = searches.From(walk.from, walk.plan);
    failure = costs.failure;
    if (failure != TravelRoute::Failure::None)
        return {};
    std::vector<Candidate> candidates =
        walk.offers.Priced(walk.log.needs, costs, walk.plan.minutes * QuestFields::SECONDS_PER_MINUTE);
    if (priced)
    {
        *priced = candidates;
        LookAhead(farWalk ? *farWalk : walk, *priced, costs, ask, true);
    }
    LookAhead(walk, candidates, costs, ask);
    return Choices(candidates, ask, walk.used);
}

// The choice becomes the route's next stop: the log is advanced as the plan expects it, the offers of the needs it
// changed (a count left, a pull) are computed anew and the needs it opened are listed; a quest it took is no longer
// judged ahead
inline void Take(Walk& walk, Choice const& choice, QuestIndex const& index, Route::Ask const& advance, Ask const& ask)
{
    Route::Stop stop{OrderOf(choice, walk.log.needs, ask, walk.ahead.needs), choice.candidate.offer->worth};
    std::vector<std::pair<std::uint32_t, float>> before;
    before.reserve(walk.log.needs.size());
    for (Need const& need : walk.log.needs)
        before.emplace_back(need.left, need.worthPerCredit);
    Route::Advance(index, advance, walk.log, stop.order);
    for (std::uint32_t i = 0; i < before.size(); ++i)
        if (walk.log.needs[i].left != before[i].first || walk.log.needs[i].worthPerCredit != before[i].second)
            walk.offers.Changed(i);
    for (QuestOrderNeed const& expected : stop.order.expected)
        for (std::uint32_t i = 0; expected.objective == ORDER_TAKE && i < walk.ahead.needs.size(); ++i)
            if (walk.ahead.needs[i].quest == expected.quest && walk.ahead.needs[i].left &&
                !(walk.ahead.needs[i].members & ~expected.members))
            {
                walk.ahead.needs[i].left = 0;
                walk.aheadOffers.Changed(i);
            }
    if (ask.meter)
        ask.meter->Lap(Meter::CHOOSE);
    walk.offers.List(walk.log.needs);
    walk.used.push_back(stop.order.node);
    walk.from = {ask.mapId, stop.order.x, stop.order.y, stop.order.z};
    walk.plan.stops.push_back(std::move(stop));
    Price(walk.plan);
}

// The stops after the first, each the best choice of its own step, to the horizon or the stop limit. A failed search
// ends the route with the stops found and is named
inline void Extend(Walk& walk, Searches& searches, QuestIndex const& index, Route::Ask const& advance, Ask const& ask)
{
    while (walk.plan.stops.size() < ask.maxStops && walk.plan.minutes < ask.horizonMinutes)
    {
        TravelRoute::Failure failure = TravelRoute::Failure::None;
        std::vector<Choice> choices = Look(walk, searches, ask, failure);
        if (failure != TravelRoute::Failure::None)
        {
            walk.plan.failure = failure;
            break;
        }
        if (choices.empty())
            break;
        Take(walk, choices.front(), index, advance, ask);
    }
}

// Questing-3 QT2 (QT.31, QT.32): the far places of the first step's candidates and the route begun at each. A far
// candidate is one Choices leaves out as far (NearNode) and would take otherwise: not shut, its ground not deadly (its
// offer is the search's: Offers::Priced), worth something per minute of trip and stay. The far places are the best of
// them by that value (ties by node id), each one not reached by an earlier far place's own search, so each lies in
// another area. A far route is the trip there, the far stop (Take) and the route the bot would have on arrival: each
// further stop its step's best choice on the far node's map within the bound, while the route is shorter than the
// trip plus the horizon and its stops fewer than the limit (Extend). Its searches are its own (`searches`, bounded),
// so the near routes' memo and counts stay today's. Questing-3 QT45b (QT.38): with the ask's FarPick the value is the
// bot's own (FarPickValue). QT45b round 4 (QT.39, a move may go to any other zone): with the pick's zones a far
// candidate is any node of another zone than the bot's (FarPick::zone), near or far (the bound limits the route search
// only), and each zone gives one far place, its best node; a node without a zone is none
inline float FarPickValue(Candidate const& candidate, FarPick const& pick)
{
    std::uint32_t const zone = pick.zones ? pick.zones->ZoneOf(candidate.index) : 0;
    bool const unseen = zone && !std::binary_search(pick.seenZones.begin(), pick.seenZones.end(), zone);
    StopCount const count = CountOf(candidate);
    return FarTaste::PickValue(count.worth, candidate.seconds / QuestFields::SECONDS_PER_MINUTE, count.stayMinutes,
                               zone, unseen, pick.bot, pick.numbers);
}

inline std::vector<Plan> FarRoutes(TravelGraph const& graph, Walk const& base, std::span<Candidate const> candidates,
                                   Search const& search, QuestIndex const& index, Route::Ask const& advance,
                                   Ask const& ask)
{
    std::vector<Plan> routes;
    std::vector<Choice> farChoices;
    NodeZones const* const zones = ask.farPick ? ask.farPick->zones : nullptr;
    for (Candidate const& candidate : candidates)
    {
        if (zones)
        {
            // LT1a: a zone the bot may not move to costs no route search (Goals::BestFarRoute holds the same rule)
            std::uint32_t const zone = zones->ZoneOf(candidate.index);
            if (!zone || zone == ask.farPick->zone ||
                !FarTaste::FarDestination(zone, ask.farPick->bot.race, ask.farPick->bot.level))
                continue;
        }
        else if (NearNode(candidate, ask))
            continue;
        if (std::binary_search(ask.shutNodes.begin(), ask.shutNodes.end(), candidate.node))
            continue;
        float const value = ask.farPick ? FarPickValue(candidate, *ask.farPick) : ValueOf(candidate);
        if (value > 0.0f)
            farChoices.push_back({candidate, value});
    }
    if (farChoices.empty())
        return routes;
    std::sort(farChoices.begin(), farChoices.end(), ValueBefore);
    // A print's meter lists every far candidate (Meter::farSeen), the far places marked taken
    std::vector<ListedChoice>* const seen = ask.meter ? ask.meter->farSeen : nullptr;
    if (seen)
        for (Choice const& place : farChoices)
            seen->push_back(ListedOf(place, base.log.needs, index, ask, false, base.ahead.needs));
    Ask farAsk = ask;
    farAsk.farPlaces = 0;
    Searches searches(search, farAsk);
    float const bound = ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE;
    std::vector<bool> reached(graph.NodeCount(), false);
    std::vector<std::uint32_t> zonesTaken;  // with the pick's zones: the zones that have their far place
    for (Choice const& place : farChoices)
    {
        if (routes.size() >= ask.farPlaces)
            break;
        if (zones)
        {
            std::uint32_t const zone = zones->ZoneOf(place.candidate.index);
            if (std::find(zonesTaken.begin(), zonesTaken.end(), zone) != zonesTaken.end())
                continue;
            zonesTaken.push_back(zone);
        }
        else if (place.candidate.index < reached.size() && reached[place.candidate.index])
            continue;
        float const trip = place.candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
        farAsk.mapId = place.candidate.mapId;
        farAsk.x = place.candidate.x;
        farAsk.y = place.candidate.y;
        farAsk.z = place.candidate.z;
        farAsk.horizonMinutes = trip + ask.horizonMinutes;
        Walk walk = base;
        walk.plan.searches = 0;
        walk.plan.remembered = 0;
        Take(walk, place, index, advance, farAsk);
        // The far place's own search: what it reaches is no later far place (without the pick's zones)
        TravelRoute::NodeCosts const& costs = searches.From(walk.from, walk.plan);
        for (std::size_t node = 0; !zones && node < costs.seconds.size() && node < reached.size(); ++node)
            if (costs.seconds[node] <= bound)
                reached[node] = true;
        if (place.candidate.index < reached.size())
            reached[place.candidate.index] = true;
        Extend(walk, searches, index, advance, farAsk);
        routes.push_back(std::move(walk.plan));
        if (seen)
            (*seen)[static_cast<std::size_t>(&place - farChoices.data())].taken = true;
    }
    return routes;
}

// Planner-2 PT4 (PT.1): the hand-ins a far move takes before its trip. On the far route the ask's rate picks
// (Ask::farRate), a ready quest's ender is a stop when its hand-ins' worth is at least the move's worth per minute
// times the minutes the stop adds: the walk there from where the bot then is and on to the far place, less the walk
// from there straight to the far place (never below none), plus the visit. One rule, no radius. The enders are the
// first search's candidates (`candidates`, the bot's wide search) on the bot's map with hand-ins, neither shut nor the
// far place; a hand-in the far route makes after the far place is one too (it would walk back for it). The best
// paying stop is taken first (the most worth beyond its minutes at the rate, ties by node id) and the rest are priced
// again from there, until none pays. An ender's walks on are its own search's, bounded by the trip and every searched
// ender's worth over the rate, beyond which no stop pays. At most MAX_FAR_HAND_IN_SEARCHES enders are searched, the
// most slack first (their worth over the rate less the least their stop adds: the walk there beyond the trip and the
// visit); a hand-in only at enders beyond them is left unpriced. The routes' searches are neither read nor counted
struct FarEnder
{
    Candidate const* candidate{nullptr};
    std::vector<NeedCredits> handIns;  // its credits of the ready quests priced
    float slack{0.0f};
    std::optional<TravelRoute::NodeCosts> costs;  // its own search; none: unsearched
};

inline void FarHandIns(TravelGraph const& graph, Walk const& walk, std::span<Candidate const> candidates,
                       Search const& search, Ask const& ask, std::vector<Plan>& farRoutes)
{
    if (!ask.farRate || !*ask.farRate || farRoutes.empty())
        return;
    std::optional<FarRate> const rate = (*ask.farRate)(std::span<Plan const>(farRoutes));
    if (!rate || rate->route >= farRoutes.size() || !(rate->perMinute > 0.0f) || farRoutes[rate->route].stops.empty())
        return;
    Plan& chosen = farRoutes[rate->route];
    QuestOrder const& head = chosen.stops.front().order;
    std::uint32_t const farIndex = graph.IndexOfId(head.node);
    if (farIndex == TravelGraph::NO_NODE)
        return;
    float const perMinute = rate->perMinute;
    float const trip = head.walkMinutes;
    std::vector<Need> const& needs = walk.log.needs;
    float const floor = std::min(Route::STAY_FLOOR_MINUTES, ask.stayMinutes);
    auto const worthOf = [&needs](std::span<NeedCredits const> credits)
    {
        float worth = 0.0f;
        for (NeedCredits const& one : credits)
            worth += one.credits * needs[one.need].worthPerCredit;
        return worth;
    };
    // The visit as Detail::Stay prices hand-ins alone
    auto const stayOf = [&needs, &ask, floor](std::span<NeedCredits const> credits)
    {
        float seconds = 0.0f;
        for (NeedCredits const& one : credits)
            seconds += one.credits * needs[one.need].seconds;
        return std::min(ask.stayMinutes, std::max(floor, seconds / QuestFields::SECONDS_PER_MINUTE));
    };
    std::vector<FarEnder> enders;
    for (Candidate const& candidate : candidates)
    {
        if (candidate.mapId != ask.mapId || candidate.node == head.node || !candidate.offer ||
            !std::isfinite(candidate.seconds) ||
            std::binary_search(ask.shutNodes.begin(), ask.shutNodes.end(), candidate.node))
            continue;
        FarEnder ender;
        ender.candidate = &candidate;
        for (NeedCredits const& one : candidate.offer->needs)
            if (one.need < needs.size() && needs[one.need].kind == NeedKind::HandIn && one.credits > 0.0f)
                ender.handIns.push_back(one);
        if (ender.handIns.empty())
            continue;
        float const least =
            std::max(candidate.seconds / QuestFields::SECONDS_PER_MINUTE - trip, 0.0f) + stayOf(ender.handIns);
        ender.slack = worthOf(ender.handIns) / perMinute - least;
        enders.push_back(std::move(ender));
    }
    if (enders.empty())
        return;
    std::sort(enders.begin(), enders.end(), [](FarEnder const& a, FarEnder const& b)
              { return a.slack != b.slack ? a.slack > b.slack : a.candidate->node < b.candidate->node; });
    std::size_t const searched = std::min(enders.size(), MAX_FAR_HAND_IN_SEARCHES);
    float boundMinutes = trip;
    for (std::size_t i = 0; i < searched; ++i)
        boundMinutes += worthOf(enders[i].handIns) / perMinute;
    float const bound = boundMinutes * QuestFields::SECONDS_PER_MINUTE;
    // Each search ends once the far place and every ender are settled: all that is read of one below (secondsAt, the
    // unsearched enders included), and a settled node's time is the whole search's. One out of reach leaves the search
    // running to its bound. Nothing else may be read: a node left unsettled reads NOT_SEARCHED, which is finite
    std::vector<std::uint32_t> wanted{farIndex};
    for (FarEnder const& ender : enders)
        wanted.push_back(ender.candidate->index);
    if (ask.meter)
        ask.meter->Lap(Meter::CHOOSE);
    for (std::size_t i = 0; i < searched; ++i)
    {
        Candidate const& at = *enders[i].candidate;
        enders[i].costs = search(Place{at.mapId, at.x, at.y, at.z}, bound, wanted);
        if (ask.meter)
            ask.meter->expanded += enders[i].costs->expandedNodes;
        ++chosen.handInSearches;
    }
    if (ask.meter)
        ask.meter->Lap(Meter::SEARCH);
    std::vector<bool> handedIn(needs.size(), false);
    auto const rest = [&handedIn](FarEnder const& ender)
    {
        std::vector<NeedCredits> left;
        for (NeedCredits const& one : ender.handIns)
            if (!handedIn[one.need])
                left.push_back(one);
        return left;
    };
    auto const secondsAt = [](TravelRoute::NodeCosts const& costs, std::uint32_t at)
    { return at < costs.seconds.size() ? costs.seconds[at] : TravelRoute::UNREACHED; };
    // The minutes a stop at the ender adds from `from` (null: the bot), exact when each walk is within the searches'
    // reach; else the least it adds: a walk beyond the bound read as the bound, the walk on from an unsearched ender
    // as none
    struct Added
    {
        float minutes{0.0f};
        bool exact{false};
    };
    auto const addedAt = [&](FarEnder const* from, FarEnder const& ender, float stay)
    {
        float to = from ? secondsAt(*from->costs, ender.candidate->index) : ender.candidate->seconds;
        float on = ender.costs ? secondsAt(*ender.costs, farIndex) : 0.0f;
        float const straight = from ? secondsAt(*from->costs, farIndex) : trip * QuestFields::SECONDS_PER_MINUTE;
        bool const exact = ender.costs && std::isfinite(to) && std::isfinite(on);
        to = std::isfinite(to) ? to : bound;
        on = std::isfinite(on) ? on : bound;
        return Added{std::max(to + on - straight, 0.0f) / QuestFields::SECONDS_PER_MINUTE + stay, exact};
    };
    FarEnder const* from = nullptr;
    while (chosen.handInStops.size() < searched)
    {
        FarEnder const* best = nullptr;
        float bestGain = 0.0f;
        float bestMinutes = 0.0f;
        std::vector<NeedCredits> bestCredits;
        for (std::size_t i = 0; i < searched; ++i)
        {
            std::vector<NeedCredits> left = rest(enders[i]);
            if (left.empty())
                continue;
            float const worth = worthOf(left);
            Added const added = addedAt(from, enders[i], stayOf(left));
            if (!added.exact || worth < perMinute * added.minutes)
                continue;
            float const gain = worth - perMinute * added.minutes;
            if (best && (gain < bestGain || (gain == bestGain && enders[i].candidate->node > best->candidate->node)))
                continue;
            best = &enders[i];
            bestGain = gain;
            bestMinutes = added.minutes;
            bestCredits = std::move(left);
        }
        if (!best)
            break;
        Candidate const& at = *best->candidate;
        QuestOrder order;
        for (NeedCredits const& one : bestCredits)
        {
            Need const& need = needs[one.need];
            order.expected.push_back(
                {need.quest, need.objective, Route::Detail::Taken(need, one.credits), need.members});
            chosen.handIns.push_back(
                {need.quest, at.node, one.credits * need.worthPerCredit, bestMinutes, true, false});
            handedIn[one.need] = true;
        }
        order.word = QuestOrderWord::HandIn;
        order.end = QuestOrderEnd::Done;
        order.mapId = at.mapId;
        order.x = at.x;
        order.y = at.y;
        order.z = at.z;
        order.cell = FieldCellKeyAt(at.mapId, at.x, at.y);
        order.allowanceYards = ask.allowanceYards;
        order.walkMinutes = (from ? secondsAt(*from->costs, at.index) : at.seconds) / QuestFields::SECONDS_PER_MINUTE;
        order.minutes = stayOf(bestCredits);
        order.pricedMinutes = order.minutes;
        order.worthPerMinute = Route::StopValue(worthOf(bestCredits), 0.0f, order.pricedMinutes);
        order.node = at.node;
        chosen.handInStops.push_back(std::move(order));
        from = best;
    }
    // Each hand-in left at its best ender from where the last stop leaves the bot, a searched one before another
    std::size_t const taken = chosen.handIns.size();
    for (std::uint32_t need = 0; need < needs.size(); ++need)
    {
        if (handedIn[need])
            continue;
        std::optional<FarHandIn> left;
        float leftGain = 0.0f;
        for (FarEnder const& ender : enders)
        {
            auto const credit = std::find_if(ender.handIns.begin(), ender.handIns.end(),
                                             [need](NeedCredits const& one) { return one.need == need; });
            if (credit == ender.handIns.end())
                continue;
            std::vector<NeedCredits> const others = rest(ender);
            Added const added = addedAt(from, ender, stayOf(others));
            float const gain = worthOf(others) - perMinute * added.minutes;
            bool const unpriced = !ender.costs;
            if (left && (left->unpriced != unpriced
                             ? unpriced
                             : gain < leftGain || (gain == leftGain && ender.candidate->node > left->node)))
                continue;
            left = FarHandIn{needs[need].quest,
                             ender.candidate->node,
                             credit->credits * needs[need].worthPerCredit,
                             added.minutes,
                             false,
                             unpriced};
            leftGain = gain;
        }
        if (left)
            chosen.handIns.push_back(*left);
    }
    std::sort(chosen.handIns.begin() + static_cast<std::ptrdiff_t>(taken), chosen.handIns.end(),
              [](FarHandIn const& a, FarHandIn const& b)
              { return a.quest != b.quest ? a.quest < b.quest : a.node < b.node; });
}
}  // namespace Detail

// The route. Each step: one search from where the bot then is, the listed offers it prices, the choices by worth per
// minute of walk and priced stay. The first stop is the choice that hands in at place (AtHand); else a whole route is
// built from each of the best first stops (Route::FIRST_STOPS), and the first stop of the route that has earned the
// most when the shortest of them ends is taken (WorthAt). Questing-3 QT34 (QT.23): there the tie decides among what is
// within the ask's margin of the best: the first step's choices are put in its order before the first stops are taken
// (Tie), and of the routes compared the first in its order (the route's yellow hand-ins before the common time), then
// the larger worth, is taken; the plan names the tie's key where it took another than the larger figure (TieWord). A
// further stop is its step's best choice, added while the route before it is shorter than the horizon and its stops
// are fewer than the limit: nothing else ends a route. Each stop's order ends when its expected needs are done or its
// stay has passed. The routes of one build read a search again for a place asked before (Detail::Searches). A failed
// search at the first step gives an empty plan; at a later one its route ends with the stops found, whose walks their
// own searches priced (QS24c), and the route taken names its own failure. No search function gives an empty plan. A
// print's meter keeps the routes compared (Meter::compared). Questing-3 QT2 (QT.31, QT.32): with Ask::farPlaces the
// needs are listed on every map, the first search has no bound (Detail::Searches) and the plan carries, beside the
// near route of today, the far places' routes (Detail::FarRoutes), built from the first step's candidates before the
// near routes
inline Plan Build(TravelGraph const& graph, NodeTargets const& targets, QuestIndex const& index,
                  std::span<Need const> needs, Ask const& ask, Search const& search)
{
    if (!search)
        return {};
    if (ask.meter)
        ask.meter->Start();
    Detail::Searches searches(search, ask);
    Route::Ask const advance = Detail::RouteAskOf(ask);
    Detail::Walk base{{},
                      Route::Log{std::vector<Need>(needs.begin(), needs.end())},
                      Offers(targets, graph, Detail::OfferAskOf(ask)),
                      {},
                      Place{ask.mapId, ask.x, ask.y, ask.z},
                      Route::Log{Detail::AheadNeeds(index, advance, needs, ask.farTakes)},
                      Offers(targets, graph, Detail::OfferAskOf(ask))};
    base.offers.List(base.log.needs);
    base.aheadOffers.ShareGround(base.offers);
    base.aheadOffers.List(base.ahead.needs);
    // Planner-2 PT3: the far lane's walk looks ahead at its takes' work too; the near route's does not, so with the
    // far lane its stays are priced as without it
    std::optional<Detail::Walk> farBase;
    if (ask.farPlaces && !ask.farTakes.empty())
    {
        farBase.emplace(Detail::Walk{{},
                                     base.log,
                                     base.offers,
                                     {},
                                     base.from,
                                     Route::Log{Detail::AheadNeeds(index, advance, needs)},
                                     Offers(targets, graph, Detail::OfferAskOf(ask))});
        farBase->aheadOffers.ShareGround(farBase->offers);
        farBase->aheadOffers.List(farBase->ahead.needs);
    }
    // Logic cost LG18: the wide search is read by the first look alone (Look: the offers, the look ahead's, the far
    // walk's look ahead), at the nodes listed now; a later read at the same place searches whole (Searches::From)
    if (ask.farPlaces)
    {
        std::vector<std::uint32_t> wanted;
        base.offers.ListedNodes(wanted);
        base.aheadOffers.ListedNodes(wanted);
        if (farBase)
        {
            farBase->offers.ListedNodes(wanted);
            farBase->aheadOffers.ListedNodes(wanted);
        }
        searches.Want(std::move(wanted));
    }
    std::vector<Detail::Walk> walks;
    std::optional<Detail::Walk> drawnWalk;  // questing-4 QU48: the draw's route from a stop none was begun at
    Detail::Walk* taken = &base;
    TieWord tie = TieWord::None;
    bool ownArea = false;
    std::optional<WorldTravel::WantedService> tieService;
    float tieServiceYards = 0.0f;
    std::vector<Plan> farRoutes;
    if (ask.maxStops > 0 && ask.horizonMinutes > 0.0f)
    {
        TravelRoute::Failure failure = TravelRoute::Failure::None;
        // The first step's choices point into the base's offers, which no route begun from a copy changes
        std::vector<Candidate> priced;
        std::vector<Choice> choices = Detail::Look(base, searches, ask, failure, ask.farPlaces ? &priced : nullptr,
                                                   farBase ? &*farBase : nullptr);
        if (failure != TravelRoute::Failure::None)
        {
            Plan failed;
            failed.searches = base.plan.searches;
            failed.failure = failure;
            return failed;
        }
        if (ask.farPlaces)
        {
            Meter::Clock::time_point const begun = ask.meter ? Meter::Clock::now() : Meter::Clock::time_point{};
            farRoutes = Detail::FarRoutes(graph, farBase ? *farBase : base, priced, search, index, advance, ask);
            // Planner-2 PT4 (PT.1): the picked far route's hand-ins before its trip; the near route reads none of it
            Detail::FarHandIns(graph, farBase ? *farBase : base, priced, search, ask, farRoutes);
            if (ask.meter)
                ask.meter->farNanos += static_cast<std::uint64_t>(std::max<long long>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Meter::Clock::now() - begun).count(), 0));
        }
        if (!choices.empty())
        {
            // Groups-guilds WS17b: the group's held stop, then work at hand, is the first stop with no comparison
            Choice const* const held = HeldChoice(choices, ask);
            Choice const* const atHand = held ? nullptr : AtHand(choices, base.log.needs, ask);
            Choice const* const fixed = held ? held : atHand;
            NearWork const nearWork = ask.meter && ask.meter->compared ? NearWorkOf(choices) : NearWork{};
            std::size_t const firsts = fixed ? 1 : std::min(choices.size(), std::max<std::size_t>(ask.firstStops, 1));
            // The last first stop of the value order, to tell a first stop the tie brought in
            Choice const lastByValue = choices[firsts - 1];
            if (!fixed)
                Tie(choices, base.log.needs, index, ask);
            Choice const* first = fixed ? fixed : &choices.front();
            // Questing-4 QU48 (QU.36): the draw's second pick, after the first stop is settled (DrawPick)
            if (firsts == 1 && !held)
            {
                std::size_t const drawn = DrawPick(choices, *first, base.log.needs, index, ask);
                if (drawn < choices.size())
                {
                    first = &choices[drawn];
                    tie = TieWord::Draw;
                }
            }
            if (firsts > 1)
            {
                walks.reserve(firsts);
                std::uint32_t searched = base.plan.searches;
                std::uint32_t remembered = base.plan.remembered;
                float common = 0.0f;
                for (std::size_t i = 0; i < firsts; ++i)
                {
                    Detail::Walk& walk = walks.emplace_back(base);
                    walk.plan.searches = 0;
                    walk.plan.remembered = 0;
                    Detail::Take(walk, choices[i], index, advance, ask);
                    Detail::Extend(walk, searches, index, advance, ask);
                    searched += walk.plan.searches;
                    remembered += walk.plan.remembered;
                    common = i ? std::min(common, walk.plan.minutes) : walk.plan.minutes;
                }
                float best = 0.0f;
                std::size_t most = 0;
                for (std::size_t i = 0; i < firsts; ++i)
                {
                    float const earned = WorthAt(walks[i].plan, common);
                    if (i && !(earned > best))
                        continue;
                    taken = &walks[i];
                    first = &choices[i];
                    best = earned;
                    most = i;
                }
                // The tie: the routes within the margin of the best are equal; the tie's order (the route's own
                // yellow hand-ins before the common time), then the larger worth decide among them (questing-4 QU.31,
                // QU.33: a begun quest's route among them after work at hand and the stop under way; planner-7 PX.4:
                // then a route that begins with work in the bot's own area)
                if (ask.tieMargin > 0.0f && best > 0.0f)
                {
                    float const floor = best * (1.0f - ask.tieMargin);
                    TieKey chosen{};
                    float chosenEarned = 0.0f;
                    bool any = false;
                    for (std::size_t i = 0; i < firsts; ++i)
                    {
                        float const earned = WorthAt(walks[i].plan, common);
                        if (earned < floor)
                            continue;
                        TieKey key = TieKeyOf(choices[i], base.log.needs, index, ask);
                        key.yellowHandIns =
                            YellowHandIns(walks[i].plan, common, index, ask.level, ask.pricing.craftQuest);
                        if (any && !TieBefore(key, chosen) && (TieBefore(chosen, key) || !(earned > chosenEarned)))
                            continue;
                        taken = &walks[i];
                        first = &choices[i];
                        chosen = key;
                        chosenEarned = earned;
                        any = true;
                    }
                    // A route taken before the one that earned the most is before it in the tie's order
                    if (taken != &walks[most])
                    {
                        TieKey displaced = TieKeyOf(choices[most], base.log.needs, index, ask);
                        displaced.yellowHandIns =
                            YellowHandIns(walks[most].plan, common, index, ask.level, ask.pricing.craftQuest);
                        tie = TieWordOf(chosen, displaced);
                    }
                }
                std::size_t const drawn = DrawPick(choices, *first, base.log.needs, index, ask);
                if (drawn < choices.size())
                {
                    if (drawn < firsts)
                        taken = &walks[drawn];
                    else
                    {
                        Detail::Walk& walk = drawnWalk.emplace(base);
                        walk.plan.searches = 0;
                        walk.plan.remembered = 0;
                        Detail::Take(walk, choices[drawn], index, advance, ask);
                        Detail::Extend(walk, searches, index, advance, ask);
                        searched += walk.plan.searches;
                        remembered += walk.plan.remembered;
                        taken = &walk;
                    }
                    first = &choices[drawn];
                    tie = TieWord::Draw;
                }
                taken->plan.searches = searched;
                taken->plan.remembered = remembered;
                if (ask.meter && ask.meter->compared)
                {
                    ComparedRoutes compared;
                    compared.commonMinutes = common;
                    for (Detail::Walk const& walk : walks)
                        compared.routes.push_back(ComparedOf(walk.plan, common, &walk == taken));
                    if (drawnWalk)
                        compared.routes.push_back(ComparedOf(drawnWalk->plan, common, true));
                    compared.nearWork = nearWork;
                    *ask.meter->compared = std::move(compared);
                }
            }
            // A first stop the value order would not have built from: the tie's order put it before the best choice
            // by value that the cut left out (an equal key keeps the value order)
            if (tie == TieWord::None && !fixed && ValueBefore(lastByValue, *first))
            {
                Choice const* displaced = nullptr;
                for (std::size_t i = firsts; i < choices.size(); ++i)
                    if (!displaced || ValueBefore(choices[i], *displaced))
                        displaced = &choices[i];
                if (displaced)
                    tie = TieWordOf(TieKeyOf(*first, base.log.needs, index, ask),
                                    TieKeyOf(*displaced, base.log.needs, index, ask));
            }
            if (tie == TieWord::Need)
            {
                TieKey const key = TieKeyOf(*first, base.log.needs, index, ask);
                if (key.service)
                {
                    tieService = *key.service;
                    tieServiceYards = key.serviceYards;
                }
            }
            // Before Take, which relists the offers the choices point into
            ownArea = TieKeyOf(*first, base.log.needs, index, ask).ownArea;
            if (ask.meter && ask.meter->choices)
                *ask.meter->choices = ListChoices(choices, *first, base.log.needs, index, ask, base.ahead.needs);
            if (firsts == 1)
            {
                Detail::Take(base, *first, index, advance, ask);
                Detail::Extend(base, searches, index, advance, ask);
                if (ask.meter && ask.meter->compared)
                {
                    ComparedRoutes compared;
                    compared.commonMinutes = base.plan.minutes;
                    compared.atHand = atHand != nullptr;
                    compared.routes.push_back(ComparedOf(base.plan, base.plan.minutes, true));
                    compared.nearWork = nearWork;
                    *ask.meter->compared = std::move(compared);
                }
            }
        }
    }
    Plan plan = std::move(taken->plan);
    plan.tie = tie;
    plan.ownArea = ownArea;
    plan.tieService = tieService;
    plan.tieServiceYards = tieServiceYards;
    plan.farRoutes = std::move(farRoutes);
    if (ask.meter)
    {
        for (Route::Stop const& stop : plan.stops)
            ask.meter->fieldStops += stop.order.word == QuestOrderWord::Field ? 1 : 0;
        ask.meter->tied[static_cast<std::size_t>(tie)] += plan.stops.empty() ? 0 : 1;
    }
    for (std::uint32_t const at : taken->offers.Unreached(std::span<Need const>(taken->log.needs.data(), needs.size())))
        plan.unreached.push_back({taken->log.needs[at].quest, taken->log.needs[at].objective, needs[at].left});
    if (ask.meter)
        ask.meter->Lap(Meter::CHOOSE);
    return plan;
}

// QS24d: an open need that no order of a route expects and that is no gap: a wide one, or one a node holds and the
// route did not take (not worth its stop, beyond the bound, on deadly ground, on another map)
struct LeftOut
{
    std::uint32_t need{0};      // into the needs
    std::uint32_t mapNodes{0};  // the nodes of the route's map that hold it; 0: held on other maps only, or wide
    bool wide{false};           // QS.24: in no offer
};

// The needs left out, each quest and objective once, in the needs' order: with the orders' expected needs and the
// gap `unreached` they are every open need. For a console print: it walks each need's nodes, no planner job calls it
inline std::vector<LeftOut> LeftOutNeeds(NodeTargets const& targets, TravelGraph const& graph,
                                         std::span<Need const> needs, std::span<QuestOrder const> orders,
                                         std::uint32_t mapId)
{
    std::vector<LeftOut> left;
    std::vector<QuestOrderNeed> seen;
    for (QuestOrder const& order : orders)
        seen.insert(seen.end(), order.expected.begin(), order.expected.end());
    for (std::uint32_t i = 0; i < needs.size(); ++i)
    {
        Need const& need = needs[i];
        QuestOrderNeed const key{need.quest, need.objective, need.left};
        if (!need.left || std::find(seen.begin(), seen.end(), key) != seen.end())
            continue;
        LeftOut one{i, 0, need.wide};
        if (!need.wide)
        {
            std::vector<std::uint32_t> const nodes = NodesOfNeed(targets, need).nodes;
            if (nodes.empty())
                continue;  // `unreached`
            for (std::uint32_t const id : nodes)
            {
                std::uint32_t const index = graph.IndexOfId(id);
                one.mapNodes += index != TravelGraph::NO_NODE && graph.GetNode(index).mapId == mapId ? 1 : 0;
            }
        }
        seen.push_back(key);
        left.push_back(one);
    }
    return left;
}
}  // namespace NodeRoute
}  // namespace Planner

#endif
