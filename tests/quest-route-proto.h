/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTROUTEPROTO_H
#define _PLAYERBOT_QUESTROUTEPROTO_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "GoalRoute.h"

// The route's price as questing-3 QT27 tries it (PLAN 3.6; decisions QT.9 to QT.16): NodeRoute::Build with the
// candidate rules as switches, for tests/quest-route-bench-selftest.cpp alone. No bot's planner reaches it; with every
// switch off it gives NodeRoute::Build's plan (the bench checks that on every state). QT28 builds the picked rules
// into NodeRoute.h and deletes this file
namespace Planner
{
namespace RouteProto
{
using NodeRoute::Candidate;
using NodeRoute::Choice;
using NodeRoute::Offer;
using NodeRoute::Offers;
using QuestFields::Need;
using QuestFields::NeedKind;

struct Rules
{
    // Point 1: whole routes are built from the best this many first stops and the best route's first stop is taken
    std::size_t firstStops{1};
    // Points 1 and 5: those routes run to the horizon and the stop limit and are compared by what each has earned at
    // the shortest one's end; off: each ends as today (a stop below the route's worth per minute) and the best worth
    // per minute wins
    bool common{false};
    // Point 1, the user's rule (QT.10): a stop's walk counts twice when work within reach of where the bot stands
    // (field work or a hand-in the stop does not do) stays behind
    bool walkTwice{false};
    // Point 3: a field stop's time is its work's (the kills' seconds, or the wait for the respawns it counts on),
    // at most the stay
    bool workTime{false};
    std::size_t maxStops{Route::MAX_STOPS};
    // Point 2: the shares of a quest's worth, as factors on today's (take 0.1, credits 0.4, hand-in 0.5)
    float takeScale{1.0f};
    float creditsScale{1.0f};
    float handInScale{1.0f};
    // Point 4: a node the bot has just seen empty gives what respawns there; 0: none
    std::uint32_t emptied{0};
    // The cost: a build asks each place's search once and reads it again for every route that passes there (the
    // same bot and the same bound, so the same answer)
    bool memo{false};
    std::uint32_t forceFirst{0};  // the bench's yardstick: the first stop is this node when it is a choice
};

struct Built
{
    NodeRoute::Plan plan;                 // the route taken
    std::vector<NodeRoute::Plan> routes;  // the whole routes compared, in the first stops' order
    std::uint32_t memoHits{0};            // searches read again
    float commonMinutes{0.0f};            // the shortest of them
};

// A route being built: what NodeRoute::Build keeps in its loop
struct Walk
{
    NodeRoute::Plan plan;
    Route::Log log;
    Offers offers;
    std::vector<std::uint32_t> used;
    Place from;
};

struct Run
{
    TravelGraph const& graph;
    NodeTargets const& targets;
    QuestIndex const& index;
    NodeRoute::Ask const& ask;
    NodeRoute::Search const& search;
    Rules const& rules;
    Route::Ask advance;
};

struct Pick
{
    Choice choice;
    float stay{0.0f};  // minutes, as the rules price the stop
};

inline bool Scales(Rules const& rules)
{
    return rules.takeScale != 1.0f || rules.creditsScale != 1.0f || rules.handInScale != 1.0f;
}

inline void Scale(std::span<Need> needs, Rules const& rules)
{
    for (Need& need : needs)
        need.worthPerCredit *= need.kind == NeedKind::HandIn ? rules.handInScale
                               : need.kind == NeedKind::Take ? rules.takeScale
                                                             : rules.creditsScale;
}

inline float Within(NodeRoute::Ask const& ask)
{
    return NodeRoute::AT_PLACE_YARDS / (ask.runSpeed > 0.0f ? ask.runSpeed : Circuit::DEFAULT_RUN_SPEED);
}

// The share of an emptied node's spawns that stand again after the seconds
inline float StandingShare(NodeSupply const& row, float seconds)
{
    return row.medianRespawn ? std::min(1.0f, seconds / static_cast<float>(row.medianRespawn)) : 0.0f;
}

// What the listed needs earn in one stay at a node seen empty `seconds` ago: Stay's rules over the spawns that stand
// again by then and those that respawn in the stay
inline Offer EmptiedOffer(Run const& run, Offers const& offers, std::span<Need const> needs, std::uint32_t node,
                          float seconds)
{
    std::span<NodeSupply const> const real = run.targets.SupplyOf(node);
    std::vector<NodeSupply> supply(real.begin(), real.end());
    float const stay = run.ask.stayMinutes * QuestFields::SECONDS_PER_MINUTE;
    for (NodeSupply& row : supply)
    {
        float const respawns = row.medianRespawn ? stay / static_cast<float>(row.medianRespawn) : 0.0f;
        row.weight *= (StandingShare(row, seconds) + respawns) / (1.0f + respawns);
    }
    std::vector<NodeRoute::Detail::Working> listed;
    for (std::uint32_t const at : offers.NeedsAt(node))
        listed.push_back(
            {at, NodeRoute::WorkedAlone(needs[at], NodeRoute::NodesOfNeed(run.targets, needs[at]).atPlaces)});
    return NodeRoute::Detail::Stay(node, supply, needs, listed, NodeRoute::Detail::HitsOf(supply, needs, listed),
                                   run.ask.stayMinutes);
}

// A stop's stay as the rules price it. Its work's time: the offer's seconds, or the wait for the last respawn the
// offer counts on when that is longer (a full node: the first kill's respawn, then one per kill; an emptied one: the
// spawns come back evenly over their respawn time); never above the stay the offer was made for
inline float StayMinutes(Run const& run, Offer const& offer, bool emptied, float seconds)
{
    if (!run.rules.workTime || offer.visitOnly)
        return offer.minutes;
    float work = offer.seconds;
    for (NodeRoute::KindKills const& kill : offer.kills)
        for (NodeSupply const& row : run.targets.SupplyOf(offer.node))
        {
            if (row.kind != kill.kind || row.entry != kill.entry || !row.medianRespawn || !(row.weight > 0.0f))
                continue;
            float const respawn = static_cast<float>(row.medianRespawn);
            float const standing = emptied ? row.weight * StandingShare(row, seconds) : row.weight;
            if (!(kill.kills > standing))
                continue;
            float const more = kill.kills - standing;
            work = std::max(
                work, emptied ? more * respawn / row.weight : respawn + more * QuestFields::SecondsPerTarget(row.kind));
        }
    return std::clamp(work / QuestFields::SECONDS_PER_MINUTE, Route::NPC_STAY_FLOOR_MINUTES, offer.minutes);
}

// NodeRoute::Choices with the rules' prices; `minutes`: the route so far
inline std::vector<Pick> Picks(Run const& run, std::span<Candidate const> candidates, std::span<Need const> needs,
                               std::span<std::uint32_t const> used, float minutes)
{
    NodeRoute::Ask const& ask = run.ask;
    float const bound = ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE;
    float const within = Within(ask);
    auto const out = [&ask, used](Candidate const& candidate)
    {
        return std::find(used.begin(), used.end(), candidate.node) != used.end() ||
               std::binary_search(ask.shutNodes.begin(), ask.shutNodes.end(), candidate.node);
    };
    std::vector<std::uint32_t> atHand;  // the needs worked within reach, takes apart
    if (run.rules.walkTwice)
        for (Candidate const& candidate : candidates)
            if (candidate.seconds <= within && !out(candidate))
                for (NodeRoute::NeedCredits const& one : candidate.offer->needs)
                    if (needs[one.need].kind != NeedKind::Take)
                        atHand.push_back(one.need);
    std::vector<Pick> picks;
    for (Candidate const& candidate : candidates)
    {
        if (!(candidate.seconds <= bound) || out(candidate))
            continue;
        Offer const& offer = *candidate.offer;
        bool const emptied = run.rules.emptied && candidate.node == run.rules.emptied;
        float const stay =
            StayMinutes(run, offer, emptied, minutes * QuestFields::SECONDS_PER_MINUTE + candidate.seconds);
        float walk = candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
        if (candidate.seconds > within && std::any_of(atHand.begin(), atHand.end(),
                                                      [&offer](std::uint32_t need)
                                                      {
                                                          return std::none_of(offer.needs.begin(), offer.needs.end(),
                                                                              [need](NodeRoute::NeedCredits const& one)
                                                                              { return one.need == need; });
                                                      }))
            walk *= 2.0f;
        float const value = Route::StopValue(offer.worth, walk, stay);
        if (value > 0.0f)
            picks.push_back({{candidate, value}, stay});
    }
    std::sort(picks.begin(), picks.end(),
              [](Pick const& a, Pick const& b)
              {
                  return a.choice.value != b.choice.value ? a.choice.value > b.choice.value
                                                          : a.choice.candidate.node < b.choice.candidate.node;
              });
    return picks;
}

// One step's search and its picks; `own` keeps an emptied node's offer alive
inline std::vector<Pick> Look(Run const& run, Walk& walk, std::unique_ptr<Offer>& own, TravelRoute::Failure& failure)
{
    NodeRoute::Ask const& ask = run.ask;
    TravelRoute::NodeCosts const costs = run.search(walk.from, ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE);
    ++walk.plan.searches;
    if (ask.meter)
    {
        ++ask.meter->searches;
        ask.meter->Lap(NodeRoute::Meter::SEARCH);
    }
    failure = costs.failure;
    if (failure != TravelRoute::Failure::None)
        return {};
    std::vector<Candidate> candidates = walk.offers.Priced(walk.log.needs, costs);
    if (run.rules.emptied)
        for (auto it = candidates.begin(); it != candidates.end(); ++it)
        {
            if (it->node != run.rules.emptied)
                continue;
            own = std::make_unique<Offer>(
                EmptiedOffer(run, walk.offers, walk.log.needs, it->node,
                             walk.plan.minutes * QuestFields::SECONDS_PER_MINUTE + it->seconds));
            if (own->worth > 0.0f)
                it->offer = own.get();
            else
                candidates.erase(it);
            break;
        }
    return Picks(run, candidates, walk.log.needs, walk.used, walk.plan.minutes);
}

// The stop is added and the log advanced, as NodeRoute::Build's loop does
inline void Take(Run const& run, Walk& walk, Pick const& pick)
{
    NodeRoute::Ask const& ask = run.ask;
    Offer const& offer = *pick.choice.candidate.offer;
    Route::Stop stop{NodeRoute::OrderOf(pick.choice, walk.log.needs, ask), offer.worth};
    if (run.rules.workTime)
    {
        stop.order.minutes = pick.stay;
        stop.order.worthPerMinute = Route::StopValue(stop.worth, 0.0f, pick.stay);
    }
    if (ask.meter && !offer.visitOnly)
    {
        ++ask.meter->fieldStops;
        if (offer.seconds < stop.order.minutes * QuestFields::SECONDS_PER_MINUTE)
            ++ask.meter->shortStays;
    }
    std::vector<std::uint32_t> left;
    for (Need const& need : walk.log.needs)
        left.push_back(need.left);
    Route::Advance(run.index, run.advance, walk.log, stop.order);
    if (Scales(run.rules))
        Scale(std::span<Need>(walk.log.needs).subspan(left.size()), run.rules);
    for (std::uint32_t i = 0; i < left.size(); ++i)
        if (walk.log.needs[i].left != left[i])
            walk.offers.Changed(i);
    if (ask.meter)
        ask.meter->Lap(NodeRoute::Meter::CHOOSE);
    walk.offers.List(walk.log.needs);
    walk.used.push_back(stop.order.node);
    walk.from = {ask.mapId, stop.order.x, stop.order.y, stop.order.z};
    walk.plan.stops.push_back(std::move(stop));
    NodeRoute::Price(walk.plan);
}

// The stops after the first, each the best pick of its own search
inline void Extend(Run const& run, Walk& walk, bool rateHolds)
{
    NodeRoute::Ask const& ask = run.ask;
    while (walk.plan.stops.size() < ask.maxStops && walk.plan.minutes < ask.horizonMinutes)
    {
        std::unique_ptr<Offer> own;
        TravelRoute::Failure failure = TravelRoute::Failure::None;
        std::vector<Pick> const picks = Look(run, walk, own, failure);
        if (failure != TravelRoute::Failure::None)
        {
            walk.plan.failure = failure;
            break;
        }
        if (picks.empty())
            break;
        Pick const& next = picks.front();
        if (rateHolds && next.choice.value < NodeRoute::WorthPerMinute(walk.plan))
            break;
        walk.plan.stops.back().order.leaveBelow = next.choice.value;
        Take(run, walk, next);
    }
}

// What a route has earned after the minutes: a walk earns nothing, a stay evenly
inline float WorthAt(NodeRoute::Plan const& plan, float minutes)
{
    float worth = 0.0f;
    float at = 0.0f;
    for (Route::Stop const& stop : plan.stops)
    {
        at += stop.order.walkMinutes;
        if (!(at < minutes))
            break;
        float const stay = stop.order.minutes;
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

inline Built Build(TravelGraph const& graph, NodeTargets const& targets, QuestIndex const& index,
                   std::span<Need const> needs, NodeRoute::Ask const& ask, NodeRoute::Search const& search,
                   Rules const& rules)
{
    Built built;
    if (!search)
        return built;
    if (ask.meter)
        ask.meter->Start();
    std::vector<std::pair<Place, TravelRoute::NodeCosts>> seen;
    NodeRoute::Search const remembered = [&seen, &search, &built](Place const& from, float bound)
    {
        for (auto const& [place, costs] : seen)
            if (place.map == from.map && place.x == from.x && place.y == from.y && place.z == from.z)
            {
                ++built.memoHits;
                return costs;
            }
        seen.emplace_back(from, search(from, bound));
        return seen.back().second;
    };
    NodeRoute::Search const& asked = rules.memo ? remembered : search;
    Run const run{graph, targets, index, ask, asked, rules, NodeRoute::Detail::RouteAskOf(ask)};
    Walk base{NodeRoute::Plan{},
              Route::Log{std::vector<Need>(needs.begin(), needs.end())},
              Offers(targets, graph, NodeRoute::Detail::OfferAskOf(ask)),
              {},
              Place{ask.mapId, ask.x, ask.y, ask.z}};
    base.offers.List(base.log.needs);
    bool const rateHolds = !rules.common && ask.stopRule == Route::StopRule::RateHolds;
    std::vector<Walk> walks;
    Walk* taken = &base;
    std::unique_ptr<Offer> own;
    if (ask.maxStops > 0 && ask.horizonMinutes > 0.0f)
    {
        TravelRoute::Failure failure = TravelRoute::Failure::None;
        std::vector<Pick> const picks = Look(run, base, own, failure);
        if (failure != TravelRoute::Failure::None)
        {
            built.plan.searches = base.plan.searches;
            built.plan.failure = failure;
            return built;
        }
        std::vector<Pick const*> firsts;
        float const within = Within(ask);
        for (Pick const& pick : picks)
            if (rules.forceFirst && pick.choice.candidate.node == rules.forceFirst)
                firsts.push_back(&pick);
        // NodeRoute::AtHand: a ready quest's ender at place comes first, however little it is worth
        for (Pick const& pick : picks)
            if (firsts.empty() && pick.choice.candidate.seconds <= within &&
                NodeRoute::Detail::HandsIn(*pick.choice.candidate.offer, base.log.needs))
                firsts.push_back(&pick);
        if (firsts.empty())
            for (std::size_t i = 0; i < picks.size() && i < std::max<std::size_t>(rules.firstStops, 1); ++i)
                firsts.push_back(&picks[i]);
        if (firsts.size() == 1)
        {
            Take(run, base, *firsts.front());
            Extend(run, base, rateHolds);
        }
        else if (!firsts.empty())
        {
            walks.reserve(firsts.size());
            std::uint32_t searches = base.plan.searches;
            for (Pick const* first : firsts)
            {
                walks.push_back(base);
                Walk& walk = walks.back();
                walk.plan.searches = 0;
                Take(run, walk, *first);
                Extend(run, walk, rateHolds);
                searches += walk.plan.searches;
            }
            float common = walks.front().plan.minutes;
            for (Walk const& walk : walks)
                common = std::min(common, walk.plan.minutes);
            float best = 0.0f;
            for (Walk& walk : walks)
            {
                float const score = rules.common ? WorthAt(walk.plan, common) : NodeRoute::WorthPerMinute(walk.plan);
                if (taken == &base || score > best)
                {
                    taken = &walk;
                    best = score;
                }
                built.routes.push_back(walk.plan);
            }
            built.commonMinutes = common;
            taken->plan.searches = searches;
        }
    }
    built.plan = std::move(taken->plan);
    for (std::uint32_t const at : taken->offers.Unreached(std::span<Need const>(taken->log.needs.data(), needs.size())))
        built.plan.unreached.push_back({taken->log.needs[at].quest, taken->log.needs[at].objective, needs[at].left});
    if (built.routes.empty())
    {
        built.routes.push_back(built.plan);
        built.commonMinutes = built.plan.minutes;
    }
    if (ask.meter)
        ask.meter->Lap(NodeRoute::Meter::CHOOSE);
    return built;
}

struct Routed
{
    Goals::RoutePlan plan;
    Built built;
};

// GoalRoute::Build with the rules: the same needs, takes and ask, then this file's Build
inline Routed RouteOf(TravelGraph const& graph, NodeTargets const& targets, NodeRoute::Search const& search,
                      Snapshot const& bot, CircuitContext const& context, Goals::Situation const& situation,
                      Rules const& rules)
{
    Routed routed;
    if (!context.quests || !search || !Goals::Finite(bot.position))
        return routed;
    NodeRoute::Meter meter;
    QuestIndex const& index = *context.quests;
    float const questItemShare =
        bot.bagSlots ? static_cast<float>(std::min(bot.questItemSlots, bot.bagSlots)) / bot.bagSlots : 0.0f;
    QuestFields::Pricing const pricing{context.weights, context.unlockBonus, questItemShare, bot.level, bot.race,
                                       bot.cls,         bot.upgrades};
    std::vector<Need> needs =
        QuestFields::Needs(index, bot.quests, bot.team, pricing, bot.groupSize, situation.givenUpQuests);
    std::vector<std::uint32_t> inLog;
    for (QuestSlot const& slot : bot.quests)
        if (slot.quest)
            inLog.push_back(slot.quest);
    std::sort(inLog.begin(), inLog.end());
    NodeMemory remembered = situation.remembered;
    std::sort(remembered.dry.begin(), remembered.dry.end());
    std::sort(remembered.shut.begin(), remembered.shut.end());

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
    ask.givenUp = situation.givenUpQuests;
    ask.dryNodes = remembered.dry;
    ask.shutNodes = remembered.shut;
    ask.pricing = pricing;
    ask.meter = &meter;
    ask.maxStops = rules.maxStops;

    Take::Facts const facts{.race = bot.race,
                            .level = bot.level,
                            .eliteGroup = false,
                            .rewarded = bot.rewardedQuests,
                            .inLog = inLog,
                            .givenUp = situation.givenUpQuests,
                            .takeable = bot.takeable};
    std::vector<std::uint32_t> const candidates =
        QuestFields::TakeCandidates(index, ask.mapId, ask.x, ask.y, GoalRoute::WHOLE_MAP_YARDS);
    for (Need& take : QuestFields::TakeNeeds(index, facts, ask.mapId, candidates, pricing))
        needs.push_back(std::move(take));
    if (Scales(rules))
        Scale(needs, rules);

    routed.built = Build(graph, targets, index, needs, ask, search, rules);
    NodeRoute::Plan const& plan = routed.built.plan;
    routed.plan.orders.reserve(plan.stops.size());
    for (Route::Stop const& stop : plan.stops)
        routed.plan.orders.push_back(stop.order);
    routed.plan.worth = plan.worth;
    routed.plan.minutes = plan.minutes;
    routed.plan.walkCalls = plan.searches;
    routed.plan.unreached = plan.unreached;
    bool const failed = plan.failure != TravelRoute::Failure::None;
    routed.plan.noWay = failed && routed.plan.orders.empty();
    routed.plan.cutShort = failed && !routed.plan.orders.empty();
    routed.plan.deadlyFields = meter.deadlyNodes;
    return routed;
}
}  // namespace RouteProto
}  // namespace Planner

#endif
