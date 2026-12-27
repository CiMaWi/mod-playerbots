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

// The goal model's assembly offers (groups and guilds WS12c), run by goal-model-selftest beside SyntheticChecks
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

    // Groups-2 GR26b (GR.19): a bot on its own trip to another continent declines an elite request here
    JoinOffer apart = OfferOf(1.0f);
    apart.apart = true;
    Ranked const apartRanked = Rank(bot, OfferSituation({apart}, false));
    Add(checks, "offers: a bot on a trip of its own apart from the request declines",
        AnswerOf(apartRanked) == "apart" && !Has(apartRanked, GoalKind::Join), Summary(apartRanked));

    // Groups-guilds WS20a (WS.77): a questing group that plays (Questing at Ready) holds nobody: its member, its asker
    // too, takes an offer like a lone bot (the take leaves the group). Every other kind and state holds its members, a
    // questing group that asks for itself (reopened as an elite request) too; a group without a purpose stays grouped
    Snapshot playing = bot;
    playing.groupSize = 2;
    playing.purpose = true;
    playing.purposeKind = PURPOSE_KIND_QUESTING;
    playing.purposeState = PURPOSE_READY;
    Snapshot playingAsker = playing;
    playingAsker.purposeAsked = true;
    Ranked const plays = Rank(playing, OfferSituation({OfferOf(1.0f)}, true));
    Ranked const asksToo = Rank(playingAsker, OfferSituation({OfferOf(1.0f)}, true));
    bool othersHold = true;
    for (std::uint8_t kind = 0; kind < OFFER_KINDS; ++kind)
        for (std::uint8_t state = PURPOSE_ASSEMBLING; state <= PURPOSE_READY; ++state)
        {
            if (kind == PURPOSE_KIND_QUESTING && state == PURPOSE_READY)
                continue;
            Snapshot other = playing;
            other.purposeKind = kind;
            other.purposeState = state;
            Ranked const ranked = Rank(other, OfferSituation({OfferOf(1.0f)}, false));
            othersHold = othersHold && AnswerOf(ranked) == "purpose" && !Has(ranked, GoalKind::Join);
        }
    Add(checks,
        "WS20a: a questing group's member that plays, its asker too, takes an offer like a lone bot; every other "
        "purpose and a group that asks for itself decline purpose, a group without one grouped (mutant: purpose holds)",
        Top(plays) && Top(plays)->kind == GoalKind::Join && Top(plays)->target == OFFER_ASKER &&
            AnswerOf(plays).empty() && Has(asksToo, GoalKind::Join) && AnswerOf(asksToo).empty() && othersHold &&
            AnswerOf(groupedRanked) == "grouped",
        Summary(plays) + " | " + Summary(asksToo));

    // WS20a, invariant 5: an offer the bot may not take (another band, a role its spec cannot fill) leaves its plan as
    // it is without the offer, a lone bot's and a playing member's alike
    std::vector<JoinOffer> const unrelated = {OfferOf(1.0f, 3, 15, 20), OfferOf(1.0f, 1)};
    Ranked const loneAlone = Rank(bot, OfferSituation({}, true));
    Ranked const loneOffered = Rank(bot, OfferSituation(unrelated, true));
    Ranked const memberAlone = Rank(playing, OfferSituation({}, true));
    Ranked const memberOffered = Rank(playing, OfferSituation(unrelated, true));
    Add(checks, "WS20a: an offer the bot may not take changes nothing in a lone bot's or a playing member's plan",
        SameOptions(loneAlone, loneOffered) && SameOptions(memberAlone, memberOffered) &&
            AnswerOf(loneOffered) == "level" && AnswerOf(loneOffered, 1) == "role" &&
            AnswerOf(memberOffered) == "level" && AnswerOf(memberOffered, 1) == "role",
        Summary(loneOffered) + " | " + Summary(memberOffered));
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

    // Planner-7 PX2b (PX.2): an answer is no start. The settled plan names the take and holds the options it would hold
    // without the offers, also when the ranking is full; an offer behind another is declined outranked, and with a take
    // open a second one busy
    auto const settled = [](Ranked ranked)
    {
        SettleOffers(ranked);
        return ranked;
    };
    Situation twoForced = OfferSituation({OfferOf(9.0f), OfferOf(1.0f)}, false);
    twoForced.offers.back().asker = OFFER_ASKER + 1;
    twoForced.joinsForced = true;
    for (std::uint32_t spot = 0; spot < RANK_KEEP + 1; ++spot)
        twoForced.spots.push_back(Spot(30 + spot, 40.0f + 10.0f * static_cast<float>(spot), 5.0f));
    Situation noOffer = twoForced;
    noOffer.offers.clear();
    Ranked const full = settled(Rank(bot, twoForced));
    Ranked const fullAlone = Rank(bot, noOffer);
    Ranked const one = settled(better);
    bool const secondTaken = AnswerOf(full, 1).empty();
    Add(checks,
        "PX2b: a take leaves the plan's options as without the offer, a full ranking too (mutant: the take stays an "
        "option)",
        one.take && one.take->target == OFFER_ASKER && one.take->reason == OFFER_REASON &&
            SameOptions(one, settled(spotOnly)) && full.take && fullAlone.options.size() == RANK_KEEP &&
            SameOptions(full, fullAlone) && !settled(spotOnly).take,
        Summary(one) + " | " + Summary(full) + " | " + Summary(fullAlone));
    Ranked led = better;
    Option sickRest = Made(GoalKind::SickWait, 0, 1.0f);
    sickRest.forced = true;
    led.options.insert(led.options.begin(), sickRest);
    Ranked const behindRest = settled(led);
    Add(checks, "PX2b: one offer is taken at a time: the others are outranked, and busy while a take is open",
        AnswerOf(full, secondTaken ? 0 : 1) == "outranked" && AnswerOf(full, secondTaken ? 1 : 0).empty() &&
            full.take->target == full.offerAnswers[secondTaken ? 1 : 0].asker && !behindRest.take &&
            AnswerOf(behindRest) == "outranked" && !Has(behindRest, GoalKind::Join) &&
            DeclineWord(one.offerAnswers.front(), false).empty() &&
            DeclineWord(one.offerAnswers.front(), true) == "busy" &&
            DeclineWord(behindRest.offerAnswers.front(), true) == "outranked",
        AnswerOf(full) + " " + AnswerOf(full, 1) + " " + AnswerOf(behindRest));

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
    // PX2b: only the seat's way to the meeting place ends what runs, never an offer's Join, and settling keeps it
    Add(checks, "PX2b: the way to its party's meeting place leads the plan of a gathering bot only",
        GatheringLeads(member) && GatheringLeads(settled(member)) && !GatheringLeads(better) &&
            !GatheringLeads(settled(better)) && !GatheringLeads(none) && !GatheringLeads(spotOnly),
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

    // Groups-2 GR12a (GR.6): a company's member keeps its planner; an offer it declines. GR14 (GR.7): what is outside
    // its company set (a healthy bot's options here: none is its share) is dropped for the company, none for the
    // purpose
    Snapshot inCompany = bot;
    inCompany.purpose = true;
    inCompany.purposeKind = PURPOSE_KIND_COMPANY;
    inCompany.purposeState = PURPOSE_READY;
    inCompany.groupSize = 2;
    Ranked const companyIdle = Rank(inCompany, healthy);
    Ranked const companyOffered = Rank(inCompany, offered);
    Add(checks,
        "GR12a, GR14: a company's member drops nothing for the purpose, the options outside its company set for the "
        "company, and declines an offer",
        !companyIdle.dropped.empty() && !droppedFor(companyIdle, PURPOSE_REASON) &&
            droppedFor(companyIdle, COMPANY_REASON) && AnswerOf(companyOffered) == "purpose",
        Summary(companyIdle) + " | " + Summary(companyOffered));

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
            onlyJoinRest(walking) && !GatheringLeads(walking) && !Has(Rank(notAsked, way), GoalKind::Join) &&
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

    // Groups and guilds WS3a: an elite offer is an EliteQuest option with its missing members; an offer that lacks no
    // member gives none. WS20b (WS.80) invariant 2: at the offer's place (the target's node), its minutes the way
    // there, the work and the expected fill
    constexpr std::uint32_t ELITE_QUEST = 4031;
    Place const elitePlace{bot.position.map, bot.position.x + 400.0f, bot.position.y, bot.position.z};
    Situation elite = Base();
    elite.eliteOffers = {{ELITE_QUEST, 1.0f, 4.0f, 2, 10, elitePlace, 3.0f},
                         {ELITE_QUEST + 1, 1.0f, 4.0f, 0, 10, elitePlace, 3.0f}};
    elite.eliteFillMinutes = 5.0f;
    Ranked const eliteRanked = Rank(bot, elite);
    auto const eliteOption = std::find_if(eliteRanked.options.begin(), eliteRanked.options.end(),
                                          [](Option const& option) { return option.kind == GoalKind::EliteQuest; });
    bool const eliteShaped = eliteOption != eliteRanked.options.end() && eliteOption->target == ELITE_QUEST &&
                             eliteOption->slots == 2 && std::fabs(eliteOption->minutes - 12.0f) < 1e-4f &&
                             eliteOption->place.map == elitePlace.map && eliteOption->place.x == elitePlace.x &&
                             eliteOption->place.y == elitePlace.y;
    bool const oneElite = std::count_if(eliteRanked.options.begin(), eliteRanked.options.end(),
                                        [](Option const& option) { return option.kind == GoalKind::EliteQuest; }) == 1;
    Add(checks,
        "elite: an offer lacking two members is an EliteQuest option with 2 slots at the target's node, the way, work "
        "and fill in its minutes",
        eliteShaped && oneElite && std::string(KindWord(GoalKind::EliteQuest)) == "elite_quest", Summary(eliteRanked));
    // WS20b invariant 2: of two offers alike but for the way, the nearer is worth more per minute and ranks first
    {
        Situation ways = Base();
        ways.eliteFillMinutes = 5.0f;
        ways.eliteOffers = {{ELITE_QUEST + 3, 1.0f, 4.0f, 1, 10, elitePlace, 20.0f},
                            {ELITE_QUEST + 4, 1.0f, 4.0f, 1, 10, elitePlace, 1.0f}};
        Ranked const ranked = Rank(bot, ways);
        auto const at = [&ranked](std::uint32_t quest)
        {
            return std::find_if(ranked.options.begin(), ranked.options.end(), [quest](Option const& option)
                                { return option.kind == GoalKind::EliteQuest && option.target == quest; });
        };
        auto const farOption = at(ELITE_QUEST + 3);
        auto const nearOption = at(ELITE_QUEST + 4);
        Add(checks,
            "elite (WS20b): the way to the target counts: a far node's offer costs more minutes and ranks "
            "below a near one",
            farOption != ranked.options.end() && nearOption != ranked.options.end() && nearOption < farOption &&
                std::fabs(farOption->minutes - 29.0f) < 1e-4f && nearOption->valuePerMinute > farOption->valuePerMinute,
            Summary(ranked));
    }

    // WS3b: the option carries its request (the band's level, the work) to the executor; a test's noquest drops it
    Add(
        checks, "elite: the option carries the band's level and the work; noquest drops it",
        eliteOption != eliteRanked.options.end() && eliteOption->bandLevel == 10 &&
            std::fabs(eliteOption->workMinutes - 4.0f) < 1e-4f &&
            [&]
            {
                Situation held = elite;
                held.questsHeld = true;
                Ranked const ranked = Rank(bot, held);
                return !Has(ranked, GoalKind::EliteQuest) && droppedFor(ranked, "noquest");
            }(),
        Summary(eliteRanked));

    // WS19d: an elite offer and an open route rank in one tier by worth per minute, whichever is higher first
    float const elitePerMinute = eliteOption != eliteRanked.options.end() ? eliteOption->valuePerMinute : 0.0f;
    auto const withRoute = [&](float worth)
    {
        RoutePlan const plan = SampleRoute(bot, worth);
        Situation both = elite;
        both.route = &plan;
        return Rank(bot, both);
    };
    float constexpr PROBE_WORTH = 1000.0f;
    auto const firstOf = [](Ranked const& ranked)
    {
        return std::find_if(ranked.options.begin(), ranked.options.end(), [](Option const& option)
                            { return option.kind == GoalKind::EliteQuest || IsRoute(option); });
    };
    Ranked const probed = withRoute(PROBE_WORTH);
    auto const probe = std::find_if(probed.options.begin(), probed.options.end(), IsRoute);
    float const routePerMinute = probe != probed.options.end() ? probe->valuePerMinute : 0.0f;
    // The route's worth per minute is linear in its worth: these two stand at half and twice the elite offer's
    float const even = routePerMinute > 0.0f ? PROBE_WORTH * elitePerMinute / routePerMinute : 0.0f;
    Ranked const poorRoute = withRoute(even * 0.5f);
    Ranked const richRoute = withRoute(even * 2.0f);
    auto const poorFirst = firstOf(poorRoute);
    auto const richFirst = firstOf(richRoute);
    Add(checks, "elite: against an open route the higher worth per minute goes first, either way",
        even > 0.0f && poorFirst != poorRoute.options.end() && poorFirst->kind == GoalKind::EliteQuest &&
            std::any_of(poorRoute.options.begin(), poorRoute.options.end(), IsRoute) &&
            richFirst != richRoute.options.end() && IsRoute(*richFirst) && Has(richRoute, GoalKind::EliteQuest),
        Summary(poorRoute) + " | " + Summary(richRoute));

    // WS3b: who asks. A lone bot, or the asker of a questing group's purpose at Ready; never a member, a bot in a
    // group without a purpose or one whose purpose assembles. The live copy takes the route's offers for such a bot,
    // less the quests it asked for lately; the harness's own offers (eliteLive false) stay as given. A group's asker
    // copies only from its group's plan: its own route prices it alone (WS3b part 3, lab11 run 1: a pair asked two)
    Snapshot questMember = bot;
    questMember.groupSize = 3;
    questMember.purpose = true;
    questMember.purposeKind = PURPOSE_KIND_QUESTING;
    questMember.purposeState = PURPOSE_READY;
    Snapshot groupAsker = questMember;
    groupAsker.purposeAsked = true;
    Snapshot assembling = groupAsker;
    assembling.purposeKind = PURPOSE_KIND_ELITE;
    assembling.purposeState = PURPOSE_ASSEMBLING;
    Snapshot otherGroup = bot;
    otherGroup.groupSize = 2;
    RoutePlan offering;
    offering.eliteOffers = {{ELITE_QUEST, 1.0f, 4.0f, 2, 10}, {ELITE_QUEST + 2, 1.0f, 4.0f, 1, 10}};
    auto const copied =
        [&offering](Snapshot const& who, bool live, std::vector<std::uint32_t> asked, bool groupPlan = true)
    {
        Situation situation;
        situation.eliteLive = live;
        situation.eliteAsked = std::move(asked);
        CopyEliteOffers(who, offering, situation, groupPlan);
        std::vector<std::uint32_t> quests;
        for (EliteOffer const& offer : situation.eliteOffers)
            quests.push_back(offer.quest);
        return quests;
    };
    bool const whoAsks = AsksElite(bot) && AsksElite(groupAsker) && !AsksElite(questMember) && !AsksElite(assembling) &&
                         !AsksElite(otherGroup);
    bool const copies = copied(bot, true, {}) == std::vector<std::uint32_t>{ELITE_QUEST, ELITE_QUEST + 2} &&
                        copied(groupAsker, true, {ELITE_QUEST}) == std::vector<std::uint32_t>{ELITE_QUEST + 2} &&
                        copied(questMember, true, {}).empty() && copied(bot, false, {}).empty() &&
                        copied(groupAsker, true, {}, false).empty() && copied(bot, true, {}, false).size() == 2;
    Add(checks,
        "elite: a lone bot or a questing group's asker at Ready asks, no questMember; the asked are left out; a "
        "group's asker only from its group's plan",
        whoAsks && copies, "");
    // WS20b (WS.80) invariant 4, one memory: the planner leaves out exactly the quests assembly's published memory
    // refuses the bot now, and offers one again once its block has ended. A handed-over ask leaves no block
    // (FailedMemory remembers failed and deadline ends only): the asker is then in a group, which asks only while its
    // party still lacks strength (AsksElite, the group's plan)
    {
        constexpr std::uint32_t NOW = 5000;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> const blocks = {
            {ELITE_QUEST + 2, NOW + 1}, {ELITE_QUEST, NOW}, {ELITE_QUEST + 2, NOW + 30}};
        std::vector<std::uint32_t> const blocked = EliteAskedOf(blocks, NOW);
        std::vector<std::uint32_t> const later = EliteAskedOf(blocks, NOW + 30);
        Add(checks,
            "elite (WS20b): the published memory's blocks leave out the refused quest and give it back at its "
            "end; an ended block refuses nothing",
            blocked == std::vector<std::uint32_t>{ELITE_QUEST + 2} &&
                copied(bot, true, blocked) == std::vector<std::uint32_t>{ELITE_QUEST} && later.empty() &&
                copied(bot, true, later) == std::vector<std::uint32_t>{ELITE_QUEST, ELITE_QUEST + 2},
            "");
        // Planner 9 PR8: the start refuses what the memory holds now, whatever the applied plan was made with
        Add(checks,
            "elite (PR8): a goal's start is refused for a blocked quest only, and no longer once the block has ended",
            EliteAskBlocked(blocks, ELITE_QUEST + 2, NOW) && !EliteAskBlocked(blocks, ELITE_QUEST + 1, NOW) &&
                !EliteAskBlocked(blocks, ELITE_QUEST, NOW) && !EliteAskBlocked(blocks, ELITE_QUEST + 2, NOW + 30),
            "");
    }

    // WS3b, the worth provider (WS.32, WS.16): own credit is the quest's worth; a friend or guildmate is paid by its
    // loyalty, a stranger within earshot by its generosity, a stranger farther off nothing; no figures, no worth
    JoinOffer credit = OfferOf(1.0f, 0);
    credit.kind = PURPOSE_KIND_ELITE;
    credit.worth = 600.0f;
    credit.workMinutes = 6.0f;
    credit.step = static_cast<std::uint8_t>(AssemblyRules::Step::Zone);
    JoinOffer stranger = credit;
    credit.credit = true;
    JoinOffer earshot = stranger;
    earshot.step = static_cast<std::uint8_t>(AssemblyRules::Step::Earshot);
    JoinOffer friendly = stranger;
    friendly.step = static_cast<std::uint8_t>(AssemblyRules::Step::Friends);
    JoinOffer guild = stranger;
    guild.step = static_cast<std::uint8_t>(AssemblyRules::Step::Guild);
    JoinOffer restarted = credit;
    restarted.worth = 0.0f;
    Snapshot loyal = bot;
    loyal.traits = TraitRules::BotTraits{};
    loyal.traits->Values[TraitRules::Index(TraitRules::Trait::Loyalty)] = TraitRules::MAX_VALUE;
    loyal.traits->Values[TraitRules::Index(TraitRules::Trait::Generosity)] = -TraitRules::MAX_VALUE;
    Snapshot generous = bot;
    generous.traits = TraitRules::BotTraits{};
    generous.traits->Values[TraitRules::Index(TraitRules::Trait::Loyalty)] = -TraitRules::MAX_VALUE;
    generous.traits->Values[TraitRules::Index(TraitRules::Trait::Generosity)] = TraitRules::MAX_VALUE;
    bool const paid = EliteJoinWorth(credit, loyal) == 600.0f && EliteJoinWorth(credit, generous) == 600.0f &&
                      EliteJoinWorth(stranger, generous) == 0.0f && EliteJoinWorth(restarted, bot) == 0.0f &&
                      EliteJoinWorth(friendly, loyal) == 600.0f && EliteJoinWorth(guild, loyal) == 600.0f &&
                      EliteJoinWorth(friendly, generous) == 0.0f && EliteJoinWorth(earshot, generous) == 600.0f &&
                      EliteJoinWorth(earshot, loyal) == 0.0f &&
                      std::fabs(EliteJoinWorth(earshot, bot) - 300.0f) < 1e-3f;
    Add(checks, "elite: credit pays the quest, a friend or guildmate by loyalty, earshot by generosity, else nothing",
        paid, "");

    // The registered provider prices the Join: its minutes the way, the wait and the help's work; a stranger beyond
    // earshot declines (no_value), one that holds the quest takes it
    OfferWorth& eliteProvider = OfferWorths()[PURPOSE_KIND_ELITE];
    OfferWorth const keptElite = eliteProvider;
    eliteProvider = EliteJoinOffer;
    Ranked const takes = Rank(bot, OfferSituation({credit}, false));
    Ranked const declines = Rank(bot, OfferSituation({stranger}, false));
    eliteProvider = keptElite;
    Option const* const helped = Find(takes, GoalKind::Join, OFFER_ASKER);
    Add(checks, "elite: the provider prices the Join over the way, the wait and the work; beyond earshot no_value",
        helped && std::fabs(helped->minutes - 8.0f) < 1e-3f && AnswerOf(takes).empty() &&
            !Has(declines, GoalKind::Join) && AnswerOf(declines) == "no_value",
        Summary(takes) + " | " + Summary(declines));

    // WS20a (WS.77): a questing member that plays ranks a dungeon's and an elite's Join against its share of the
    // group's route. The offer's tier is above the quest tier: a Join its provider prices leads and the share stays
    // ranked behind it; one priced at nothing is declined no_value and the share leads
    RoutePlan const share = SampleRoute(playing);
    auto const againstShare = [&](JoinOffer const& offer)
    {
        Situation situation = OfferSituation({offer}, false);
        situation.route = &share;
        return Rank(playing, situation);
    };
    auto const joinThenShare = [](Ranked const& ranked)
    {
        return Top(ranked) && Top(ranked)->kind == GoalKind::Join && Top(ranked)->target == OFFER_ASKER &&
               AnswerOf(ranked).empty() && std::any_of(ranked.options.begin(), ranked.options.end(), IsRoute);
    };
    auto const shareFirst = [](Ranked const& ranked)
    {
        return !ranked.options.empty() && IsRoute(ranked.options.front()) && !Has(ranked, GoalKind::Join) &&
               AnswerOf(ranked) == "no_value";
    };
    dungeonProvider = TestOfferWorth;
    offerWorth = 2.5f;
    Ranked const dungeonLeads = againstShare(dungeonOffer(8));
    offerWorth = 0.0f;
    Ranked const dungeonUnpriced = againstShare(dungeonOffer(8));
    dungeonProvider = keptDungeon;
    eliteProvider = EliteJoinOffer;
    Ranked const eliteLeads = againstShare(credit);
    Ranked const eliteUnpriced = againstShare(stranger);
    eliteProvider = keptElite;
    Add(checks,
        "WS20a: a playing member's dungeon and elite Joins rank against its share: priced, the Join leads and the "
        "share "
        "follows; priced at nothing, no_value and the share leads (mutant: purpose holds)",
        joinThenShare(dungeonLeads) && shareFirst(dungeonUnpriced) && joinThenShare(eliteLeads) &&
            shareFirst(eliteUnpriced),
        Summary(dungeonLeads) + " | " + Summary(dungeonUnpriced) + " | " + Summary(eliteLeads) + " | " +
            Summary(eliteUnpriced));

    // Groups and guilds WS20f (WS.84): the none row names how many options each reason dropped, the most first (then
    // by first drop), as <reason> at its count, at most GoalLog::DROP_REASONS of them
    Ranked dropping;
    dropping.ok = true;
    for (char const* reason : {"no_value", QUESTING_GROUP_REASON, "no_value", SICK_REASON, "no_value",
                               QUESTING_GROUP_REASON, "too_risky", "bad_input", "noquest"})
        dropping.dropped.push_back({GoalKind::Quest, 0, reason});
    std::vector<GoalLog::Row> const dropRows = GoalLog::Rows(dropping);
    std::vector<std::pair<std::string, float>> const counted = {{"no_value", 3.0f},
                                                                {LogWord(QUESTING_GROUP_REASON), 2.0f},
                                                                {LogWord(SICK_REASON), 1.0f},
                                                                {"too_risky", 1.0f},
                                                                {"bad_input", 1.0f}};
    // GR1a: the group's two drops also follow as one skipped:qgroup row
    bool namesDrops = dropRows.size() == 2 && dropRows[0].choice == "none:0" && dropRows[0].reason == "no_options" &&
                      dropRows[0].alternatives.size() == counted.size() && counted.size() == GoalLog::DROP_REASONS &&
                      dropRows[1].choice == "skipped:qgroup" && dropRows[1].value == 2.0f;
    for (std::size_t i = 0; namesDrops && i < counted.size(); ++i)
        namesDrops = dropRows[0].alternatives[i].choice == counted[i].first &&
                     dropRows[0].alternatives[i].value == counted[i].second;
    std::string dropText;
    for (GoalLog::Row const& row : dropRows)
        for (GoalLog::Alt const& alt : row.alternatives)
            dropText += " " + alt.choice + ":" + std::to_string(alt.value);
    Ranked const quiet = []
    {
        Ranked ranked;
        ranked.ok = true;
        return ranked;
    }();
    std::vector<GoalLog::Row> const quietRows = GoalLog::Rows(quiet);
    Add(checks, "WS20f: the none:0 row names how many options each reason dropped, the most first; none, no names",
        namesDrops && quietRows.size() == 1 && quietRows[0].alternatives.empty(), dropText);
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
