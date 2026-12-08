/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALOFFERHARNESS_H
#define _PLAYERBOT_GOALOFFERHARNESS_H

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
inline float offerWorth = 0.0f;  // the test provider's worth while the offer cases run

inline float TestOfferWorth(JoinOffer const&, Snapshot const&) { return offerWorth; }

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

    // The grind spot's rate is the bar: half of it loses, twice of it wins; the minutes are the way and the wait
    Ranked const spotOnly = Rank(bot, OfferSituation({}, true));
    float const rate = spotOnly.options.empty() ? 0.0f : spotOnly.options.front().valuePerMinute;
    float const minutes = 2.0f;
    offerWorth = rate * minutes * 0.5f;
    Ranked const worse = Rank(bot, OfferSituation({OfferOf(1.0f)}, true));
    offerWorth = rate * minutes * 2.0f;
    Ranked const better = Rank(bot, OfferSituation({OfferOf(1.0f)}, true));
    Option const* const best = Top(better);
    Add(checks, "offers: an offer loses to a better goal and wins against a worse one",
        rate > 0.0f && Top(worse) && Top(worse)->kind != GoalKind::Join && Find(worse, GoalKind::Join, OFFER_ASKER) &&
            AnswerOf(worse).empty() && best && best->kind == GoalKind::Join && best->target == OFFER_ASKER &&
            std::abs(best->minutes - minutes) < 0.01f && AnswerOf(better).empty() &&
            better.offerAnswers.front().serial == 3 && better.offerAnswers.front().worth == offerWorth,
        Summary(worse) + " | " + Summary(better));

    // The way counts: the same worth across a way of 9 minutes loses to the spot
    Ranked const distant = Rank(bot, OfferSituation({OfferOf(9.0f)}, true));
    Option const* const farJoin = Find(distant, GoalKind::Join, OFFER_ASKER);
    Add(checks, "offers: the way to the meeting place counts",
        Top(distant) && Top(distant)->kind != GoalKind::Join && farJoin && std::abs(farJoin->minutes - 10.0f) < 0.01f,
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

    // A test's joins: every offer the bot may take is a forced Join, worth the reference rate without a provider; a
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
    CircuitContext costed;
    costed.travel = [](Place const&, Place const& to) { return to.map == EASTERN ? 120.0f : -1.0f; };
    Situation costedWays = ways;
    FillOfferWays(bot, costed, 7.0f, costedWays);
    Situation straightWays = ways;
    FillOfferWays(bot, CircuitContext{}, 7.0f, straightWays);
    float const yards = std::hypot(-9300.0f - bot.position.x, 60.0f - bot.position.y);
    float const straight = straightWays.offers[0].walkMinutes;
    Ranked const noRoute = Rank(bot, costedWays);
    Add(checks, "offers: the job measures the way by the travel cost, else straight yards on the bot's map",
        std::abs(costedWays.offers[0].walkMinutes - 2.0f) < 0.01f && costedWays.offers[1].walkMinutes < 0.0f &&
            costedWays.offers[2].walkMinutes == 4.0f && std::abs(straight - yards / 7.0f / 60.0f) < 0.01f &&
            straightWays.offers[1].walkMinutes < 0.0f && straightWays.offers[2].walkMinutes == 4.0f &&
            AnswerOf(noRoute, 1) == "no_way",
        std::to_string(costedWays.offers[0].walkMinutes) + " " + std::to_string(straight) + " " + AnswerOf(noRoute, 1));

    // A ranked Join the plan did not start is declined: busy when it led the plan, outranked when a better goal did
    Add(checks, "offers: a ranked Join not started is declined busy when it led, else outranked",
        std::string(UntakenWord(better, OFFER_ASKER)) == "busy" &&
            std::string(UntakenWord(worse, OFFER_ASKER)) == "outranked" &&
            std::string(UntakenWord(none, OFFER_ASKER)) == "outranked",
        std::string(UntakenWord(better, OFFER_ASKER)) + " " + UntakenWord(worse, OFFER_ASKER));
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
