/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALOFFERHARNESS_H
#define _PLAYERBOT_GOALOFFERHARNESS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "GoalModelHarness.h"

// The goal model's assembly offers (groups and guilds WS12c), run by goal-model-selftest beside SyntheticChecks. A
// header of its own: GoalModelHarness.h is compiled into the server's planner commands, whose object file is near
// MSVC's section limit without /bigobj
namespace Planner
{
namespace GoalHarness
{
// Assembly's offers (groups and guilds WS12c, plan section 3.6): an offer is a Join option the planner ranks by worth
// per minute, the way to the meeting place and the wait included; the bot's own check declines what it may not take
constexpr std::uint32_t OFFER_ASKER = 4021;
constexpr std::uint8_t OFFER_DAMAGE = 1u << 3;  // AssemblyRules::RoleBit(Role::Damage)
constexpr std::uint8_t OFFER_TANK = 1u << 1;
inline float offerWorth = 0.0f;    // the test provider's worth while the offer cases run
inline OfferReasons offerReasons;  // and its reasons

inline float TestOfferWorth(JoinOffer const&, Snapshot const&, OfferReasons& reasons)
{
    reasons = offerReasons;
    return offerWorth;
}

inline JoinOffer OfferOf(float walkMinutes, std::uint8_t role = 3, std::uint8_t minLevel = 8,
                         std::uint8_t maxLevel = 12)
{
    JoinOffer offer;
    offer.asker = OFFER_ASKER;
    offer.serial = 3;
    offer.place = {EASTERN, -9300.0f, 60.0f, 0.0f};
    offer.walkMinutes = walkMinutes;
    offer.waitMinutes = 1.0f;
    offer.slots = {{role, minLevel, maxLevel}};
    return offer;
}

// A damage dealer's situation with the offers, and a grind spot as the bar when asked
inline Situation OfferSituation(std::vector<JoinOffer> offers, bool spot)
{
    Situation situation = Base();
    if (spot)
        situation.spots = {Spot(30, 40.0f, 5.0f)};
    situation.offers = std::move(offers);
    situation.specRoles = OFFER_DAMAGE;
    return situation;
}

inline std::string AnswerOf(Ranked const& ranked, std::size_t index = 0)
{
    return index < ranked.offerAnswers.size() ? ranked.offerAnswers[index].reason : std::string("no answer");
}

inline std::vector<Check> OfferChecks()
{
    std::vector<Check> checks;
    Snapshot const bot = Bot(10, FLUSH);

    // No provider: joining is worth nothing, so nobody joins on his own
    Ranked const unpriced = Rank(bot, OfferSituation({OfferOf(1.0f)}, true));
    Add(checks, "offers: no provider, no Join (no_value)",
        !Has(unpriced, GoalKind::Join) && AnswerOf(unpriced) == "no_value", Summary(unpriced));

    OfferWorth& provider = OfferWorths()[0];
    OfferWorth const kept = provider;
    provider = TestOfferWorth;

    // QU37: an offer ranks above a grind spot whatever their figures (an offer before an interest); its worth over the
    // way and the wait is its figure, so half the spot's rate and twice it are first alike
    Ranked const spotOnly = Rank(bot, OfferSituation({}, true));
    float const rate = spotOnly.options.empty() ? 0.0f : spotOnly.options.front().valuePerMinute;
    float const minutes = 2.0f;
    offerWorth = rate * minutes * 0.5f;
    Ranked const worse = Rank(bot, OfferSituation({OfferOf(1.0f)}, true));
    offerWorth = rate * minutes * 2.0f;
    Ranked const better = Rank(bot, OfferSituation({OfferOf(1.0f)}, true));
    Option const* const best = Top(better);
    Option const* const worseJoin = Find(worse, GoalKind::Join, OFFER_ASKER);
    Add(checks, "offers: an offer ranks above a grind spot earning more or less than it, at its own figure",
        rate > 0.0f && Top(worse) && Top(worse)->kind == GoalKind::Join && worseJoin && best &&
            worseJoin->valuePerMinute < best->valuePerMinute && AnswerOf(worse).empty() &&
            best->kind == GoalKind::Join && best->target == OFFER_ASKER && std::abs(best->minutes - minutes) < 0.01f &&
            AnswerOf(better).empty() && better.offerAnswers.front().serial == 3 &&
            better.offerAnswers.front().worth == offerWorth,
        Summary(worse) + " | " + Summary(better));

    // The way counts: the same worth across a way of 9 minutes is worth less a minute
    Ranked const distant = Rank(bot, OfferSituation({OfferOf(9.0f)}, true));
    Option const* const farJoin = Find(distant, GoalKind::Join, OFFER_ASKER);
    Add(checks, "offers: the way to the meeting place counts in the offer's minutes and figure",
        farJoin && best && std::abs(farJoin->minutes - 10.0f) < 0.01f && farJoin->valuePerMinute < best->valuePerMinute,
        Summary(distant));
    JoinOffer noWay = OfferOf(1.0f);
    noWay.walkMinutes = std::numeric_limits<float>::quiet_NaN();
    Ranked const lost = Rank(bot, OfferSituation({noWay}, true));
    Add(checks, "offers: no way to the meeting place, no Join (no_way)",
        !Has(lost, GoalKind::Join) && AnswerOf(lost) == "no_way", Summary(lost));

    // The bot's own check
    Snapshot held = bot;
    held.purpose = true;
    Ranked const purpose = Rank(held, OfferSituation({OfferOf(1.0f)}, false));
    Add(checks, "offers: a bot with a live purpose takes no offer",
        !Has(purpose, GoalKind::Join) && AnswerOf(purpose) == "purpose", Summary(purpose));
    Ranked const outOfBand = Rank(bot, OfferSituation({OfferOf(1.0f, 3, 15, 20)}, false));
    Ranked const tankSlot = Rank(bot, OfferSituation({OfferOf(1.0f, 1)}, false));
    Situation tankSpec = OfferSituation({OfferOf(1.0f, 1)}, false);
    tankSpec.specRoles = OFFER_TANK;
    Ranked const tank = Rank(bot, tankSpec);
    Ranked const anySlot = Rank(bot, OfferSituation({OfferOf(1.0f, 0)}, false));
    Add(checks, "offers: a level outside the band and a spec that cannot fill the role are declined",
        AnswerOf(outOfBand) == "level" && AnswerOf(tankSlot) == "role" && !Has(outOfBand, GoalKind::Join) &&
            !Has(tankSlot, GoalKind::Join) && Has(tank, GoalKind::Join) && Has(anySlot, GoalKind::Join),
        AnswerOf(outOfBand) + " " + AnswerOf(tankSlot) + " " + Summary(tank));
    Snapshot grouped = bot;
    grouped.groupSize = 2;
    Situation dead = OfferSituation({OfferOf(1.0f)}, false);
    dead.dead = true;
    Ranked const groupedRanked = Rank(grouped, OfferSituation({OfferOf(1.0f)}, false));
    Ranked const deadRanked = Rank(bot, dead);
    Add(checks, "offers: a grouped and a dead bot decline",
        AnswerOf(groupedRanked) == "grouped" && AnswerOf(deadRanked) == "dead" && !Has(groupedRanked, GoalKind::Join) &&
            !Has(deadRanked, GoalKind::Join),
        AnswerOf(groupedRanked) + " " + AnswerOf(deadRanked));
    provider = kept;

    // Dungeons WD5d: a dungeon offer's answer carries its kind, its target and the provider's reasons, taken and
    // declined no_value alike; a refusal carries the kind and target with no reasons (the provider was not asked)
    constexpr std::uint8_t DUNGEON_KIND = 2;  // GroupPurposeRules::Kind::Dungeon
    OfferWorth& dungeonProvider = OfferWorths()[DUNGEON_KIND];
    OfferWorth const keptDungeon = dungeonProvider;
    dungeonProvider = TestOfferWorth;
    auto const dungeonOffer = [](std::uint8_t minLevel)
    {
        JoinOffer offer = OfferOf(1.0f, 3, minLevel, static_cast<std::uint8_t>(minLevel + 4));
        offer.kind = DUNGEON_KIND;
        offer.target = 40;
        return offer;
    };
    auto const carries = [](Ranked const& ranked, float quests, std::uint8_t parts)
    {
        return !ranked.offerAnswers.empty() && ranked.offerAnswers.front().kind == DUNGEON_KIND &&
               ranked.offerAnswers.front().target == 40 && ranked.offerAnswers.front().reasons.quests == quests &&
               ranked.offerAnswers.front().reasons.parts == parts;
    };
    offerWorth = 2.5f;
    offerReasons = {1.5f, OFFER_REASON_QUEST | OFFER_REASON_FIRST_VISIT};
    Ranked const reasoned = Rank(bot, OfferSituation({dungeonOffer(8)}, false));
    offerWorth = 0.0f;
    offerReasons = {};
    Ranked const reasonless = Rank(bot, OfferSituation({dungeonOffer(8)}, false));
    offerWorth = 2.5f;
    offerReasons = {1.5f, OFFER_REASON_QUEST};
    Ranked const refused = Rank(bot, OfferSituation({dungeonOffer(15)}, false));
    Add(checks, "offers: a dungeon offer's answer carries its kind, target and reasons, taken and no_value alike",
        Has(reasoned, GoalKind::Join) && AnswerOf(reasoned).empty() && reasoned.offerAnswers.front().worth == 2.5f &&
            carries(reasoned, 1.5f, OFFER_REASON_QUEST | OFFER_REASON_FIRST_VISIT) &&
            !Has(reasonless, GoalKind::Join) && AnswerOf(reasonless) == "no_value" && carries(reasonless, 0.0f, 0) &&
            AnswerOf(refused) == "level" && carries(refused, 0.0f, 0),
        Summary(reasoned) + " | " + AnswerOf(reasonless) + " " + AnswerOf(refused));
    dungeonProvider = keptDungeon;
    offerWorth = 0.0f;
    offerReasons = {};

    // A test's joins: every offer the bot may take is a forced Join, worth the band's rate without a provider; a
    // sick bot still declines, and an offer it may not take stays declined
    Situation forced = OfferSituation({OfferOf(9.0f), OfferOf(1.0f, 1)}, true);
    forced.offers.back().asker = OFFER_ASKER + 1;
    forced.joinsForced = true;
    Ranked const joins = Rank(bot, forced);
    Option const* const taken = Top(joins);
    Snapshot sick = bot;
    sick.sickMs = 60000;
    Ranked const sickJoins = Rank(sick, forced);
    Add(checks, "offers: joins forces a Join over every goal; a sick bot and a role it cannot fill still decline",
        taken && taken->kind == GoalKind::Join && taken->target == OFFER_ASKER && taken->forced &&
            taken->valuePerMinute > 0.0f && AnswerOf(joins).empty() && joins.offerAnswers.front().worth > 0.0f &&
            AnswerOf(joins, 1) == "role" && !Find(joins, GoalKind::Join, OFFER_ASKER + 1) &&
            !Has(sickJoins, GoalKind::Join) && AnswerOf(sickJoins) == "sick",
        Summary(joins) + " | " + Summary(sickJoins));
    Ranked const none = Rank(bot, OfferSituation({}, true));
    Add(checks, "offers: no offer, no answer", none.offerAnswers.empty() && !Has(none, GoalKind::Join), Summary(none));

    // The job measures the way the service left open (NaN): the travel cost, else straight yards on the bot's map;
    // no route and another map without a cost are no way; a way already measured stays
    float const unmeasured = std::numeric_limits<float>::quiet_NaN();
    Situation ways = OfferSituation({OfferOf(unmeasured), OfferOf(unmeasured), OfferOf(4.0f)}, false);
    ways.offers[1].place.map = EASTERN + 1;
    RouteContext costed;
    costed.travel = [](Place const&, Place const& to) { return to.map == EASTERN ? 120.0f : -1.0f; };
    Situation costedWays = ways;
    FillOfferWays(bot, costed, 7.0f, costedWays);
    Situation straightWays = ways;
    FillOfferWays(bot, RouteContext{}, 7.0f, straightWays);
    float const yards = std::hypot(-9300.0f - bot.position.x, 60.0f - bot.position.y);
    float const straight = straightWays.offers[0].walkMinutes;
    Ranked const noRoute = Rank(bot, costedWays);
    Add(checks, "offers: the job measures the way by the travel cost, else straight yards on the bot's map",
        std::abs(costedWays.offers[0].walkMinutes - 2.0f) < 0.01f && costedWays.offers[1].walkMinutes < 0.0f &&
            costedWays.offers[2].walkMinutes == 4.0f && std::abs(straight - yards / 7.0f / 60.0f) < 0.01f &&
            straightWays.offers[1].walkMinutes < 0.0f && straightWays.offers[2].walkMinutes == 4.0f &&
            AnswerOf(noRoute, 1) == "no_way",
        std::to_string(costedWays.offers[0].walkMinutes) + " " + std::to_string(straight) + " " + AnswerOf(noRoute, 1));

    // A ranked Join the plan did not start is declined: busy when it led the plan, outranked when a higher kind did (a
    // forced or a due goal)
    Ranked led = better;
    Option sickRest = Made(GoalKind::SickWait, 0, 1.0f);
    sickRest.forced = true;
    led.options.insert(led.options.begin(), sickRest);
    Add(checks, "offers: a ranked Join not started is declined busy when it led, else outranked",
        std::string(UntakenWord(better, OFFER_ASKER)) == "busy" &&
            std::string(UntakenWord(worse, OFFER_ASKER)) == "busy" &&
            std::string(UntakenWord(led, OFFER_ASKER)) == "outranked" &&
            std::string(UntakenWord(none, OFFER_ASKER)) == "outranked",
        std::string(UntakenWord(better, OFFER_ASKER)) + " " + UntakenWord(led, OFFER_ASKER));

    // A live purpose (groups and guilds WS12d): a Gathering one's bots, asker and members, get one forced Join to the
    // meeting place; every bot with a live purpose keeps only Join and rest, a sick one the sick gate
    auto const onlyJoinRest = [](Ranked const& ranked)
    {
        return std::all_of(ranked.options.begin(), ranked.options.end(), [](Option const& option)
                           { return option.kind == GoalKind::Join || option.kind == GoalKind::SickWait; });
    };
    auto const droppedFor = [](Ranked const& ranked, char const* reason)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(),
                           [reason](Dropped const& dropped) { return dropped.reason == reason; });
    };
    Snapshot gathering = bot;
    gathering.purpose = true;
    gathering.purposeState = PURPOSE_GATHERING;
    gathering.purposeAsker = OFFER_ASKER;
    gathering.purposePlace = {EASTERN, -9300.0f, 60.0f, 0.0f};
    Situation offered = OfferSituation({OfferOf(1.0f)}, true);
    Ranked const member = Rank(gathering, offered);
    Option const* const own = Top(member);
    Add(checks, "purpose: a gathering bot's top goal is the forced Join to its meeting place; only the Join stays",
        own && own->kind == GoalKind::Join && own->target == OFFER_ASKER && own->forced && own->reason == "gathering" &&
            own->place.x == -9300.0f && member.options.size() == 1 && onlyJoinRest(member) &&
            droppedFor(member, PURPOSE_REASON) && AnswerOf(member) == "purpose",
        Summary(member));

    Snapshot asking = gathering;
    asking.purposeState = 0;  // Assembling: the asker waits for its party
    Ranked const asker = Rank(asking, offered);
    Situation healthy = OfferSituation({}, true);
    Ranked const idle = Rank(asking, healthy);
    Add(checks, "purpose: an Assembling asker keeps no option, no Join of its own",
        asker.options.empty() && droppedFor(asker, PURPOSE_REASON) && idle.options.empty() &&
            droppedFor(idle, PURPOSE_REASON),
        Summary(asker) + " | " + Summary(idle));

    // The step city (WS12e): the asker alone gets the forced Join, to the nearest capital by the route
    Snapshot seeking = asking;
    seeking.purposeAsked = true;
    seeking.cities = {{EASTERN, -8000.0f, 60.0f, 0.0f}, {EASTERN, -4900.0f, -990.0f, 0.0f}};
    RouteContext routes;
    routes.travel = [](Place const&, Place const& to) { return to.x > -6000.0f ? 40.0f : 400.0f; };
    Situation way = offered;
    FillCityWay(seeking, routes, 7.0f, way);
    Ranked const walking = Rank(seeking, way);
    Option const* const trip = Top(walking);
    Snapshot notAsked = seeking;
    notAsked.purposeAsked = false;
    Situation deadWay = way;
    deadWay.dead = true;
    Snapshot sickSeeking = seeking;
    sickSeeking.sickMs = 60000;
    RouteContext noWays;
    noWays.travel = [](Place const&, Place const&) { return -1.0f; };
    Situation noCity = offered;
    FillCityWay(seeking, noWays, 7.0f, noCity);
    Add(checks, "purpose: the step city's asker gets the forced Join to the nearest capital by route, no one else",
        trip && trip->kind == GoalKind::Join && trip->forced && trip->reason == "city" && trip->place.x == -4900.0f &&
            onlyJoinRest(walking) && !Has(Rank(notAsked, way), GoalKind::Join) &&
            !Has(Rank(seeking, deadWay), GoalKind::Join) && !Has(Rank(sickSeeking, way), GoalKind::Join) &&
            !noCity.city && !Has(Rank(seeking, noCity), GoalKind::Join),
        Summary(walking));

    Snapshot sickMember = gathering;
    sickMember.sickMs = 60000;
    Situation deadSituation = offered;
    deadSituation.dead = true;
    Snapshot noAsker = gathering;
    noAsker.purposeAsker = 0;
    Ranked const sickRanked = Rank(sickMember, offered);
    Ranked const deadMember = Rank(gathering, deadSituation);
    Ranked const askerless = Rank(noAsker, offered);
    Add(checks, "purpose: no own Join while sick (the sick rest and gate stay), dead, or without an asker",
        !Has(sickRanked, GoalKind::Join) && TopIs(sickRanked, GoalKind::SickWait, 0) &&
            droppedFor(sickRanked, SICK_REASON) && !droppedFor(sickRanked, PURPOSE_REASON) &&
            !Has(deadMember, GoalKind::Join) && !Has(askerless, GoalKind::Join),
        Summary(sickRanked) + " | " + Summary(deadMember) + " | " + Summary(askerless));
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
