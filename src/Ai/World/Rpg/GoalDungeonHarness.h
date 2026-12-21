/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALDUNGEONHARNESS_H
#define _PLAYERBOT_GOALDUNGEONHARNESS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "DungeonWishRules.h"
#include "GoalModelHarness.h"
#include "GoalOfferHarness.h"

// The asker's goal Dungeon (dungeons WD5e, plan section 3.4), run by goal-model-selftest beside OfferChecks. A header
// of its own for GoalOfferHarness.h's reason (GoalModelHarness.h's object file is near MSVC's section limit)
namespace Planner
{
namespace GoalHarness
{
constexpr std::uint32_t DUNGEON_ID = 7;        // a catalogue id: the option's target
constexpr std::uint32_t ASKED_MAP = 9001;      // the dungeon's own map, where its quests' enders stand
constexpr std::uint32_t DUNGEON_QUEST = 5001;  // a dungeon quest ended inside
constexpr std::uint32_t DUNGEON_TAKEN = 5004;  // another, takeable
constexpr std::uint32_t OUTSIDE_QUEST = 5002;  // a dungeon-ender quest whose ender stands on another map
constexpr std::uint32_t PLAIN_ENDER = 5003;    // a quest ended on the dungeon's map without the flag

// The quests and their two places, the index the job reads (ascending ids); built once, so options may point into it
inline QuestIndex const& DungeonIndex()
{
    static QuestIndex const index = []
    {
        QuestIndex built;
        QuestPlace inside;
        inside.mapId = ASKED_MAP;
        QuestPlace outside;
        outside.mapId = EASTERN;
        outside.x = -9000.0f;
        built.places = {inside, outside};
        auto const quest = [](std::uint32_t id, bool flagged, std::uint32_t ender)
        {
            QuestRecord record;
            record.id = id;
            record.level = 10;
            record.xpBase = 100;
            record.copperReward = 500;
            if (flagged)
                record.flags = QuestFlag::DUNGEON_ENDER;
            record.enders = {ender};
            return record;
        };
        built.quests = {quest(DUNGEON_QUEST, true, 0), quest(OUTSIDE_QUEST, true, 1), quest(PLAIN_ENDER, false, 0),
                        quest(DUNGEON_TAKEN, true, 0)};
        return built;
    }();
    return index;
}

inline std::vector<DungeonWish::DungeonQuest> OneDungeonQuest()
{
    return {{DungeonIndex().Find(DUNGEON_QUEST), 0, 0.0f}};
}

// A dungeon of the bot's band (8-14) a walk of `walk` minutes away, its quests handed in as the job fills them
inline DungeonCandidate CandidateOf(std::vector<DungeonWish::DungeonQuest> quests, float walk = 2.0f)
{
    DungeonCandidate candidate;
    candidate.id = DUNGEON_ID;
    candidate.facts.map = ASKED_MAP;
    candidate.facts.minLevel = 8;
    candidate.facts.maxLevel = 14;
    candidate.facts.tierOpen = true;
    candidate.facts.offered = true;
    candidate.facts.walkMinutes = walk;
    candidate.facts.runMinutes = 30.0f;
    candidate.facts.wipeRate = 0.5f;
    candidate.place = {EASTERN, -9300.0f, 60.0f, 0.0f};
    candidate.quests = std::move(quests);
    return candidate;
}

inline Situation DungeonSituation(std::vector<DungeonCandidate> dungeons)
{
    Situation situation = Base();
    situation.dungeons = std::move(dungeons);
    situation.specRoles = OFFER_DAMAGE;
    return situation;
}

// Dungeons WD26 (WD.32): a questing group's asker at Ready asks from its group's plan (Goals::DungeonPartyOf), counting
// the quests its members hold or can take; nobody else in a group asks, nor the asker without that plan, in a full
// group or with a member outside the band
inline void GroupChecks(std::vector<Check>& checks, Snapshot const& bot, DungeonCandidate const& candidate)
{
    Snapshot asker = bot;
    asker.groupSize = 3;
    asker.purpose = true;
    asker.purposeKind = PURPOSE_KIND_QUESTING;
    asker.purposeAsked = true;
    asker.purposeState = PURPOSE_READY;
    RoutePlan groupRoute;
    groupRoute.party.members = 3;
    groupRoute.party.minLevel = bot.level;
    groupRoute.party.maxLevel = 12;
    groupRoute.party.dungeonQuests = {{DUNGEON_TAKEN, 0}};
    auto const ranked = [&candidate](Snapshot const& who, RoutePlan const* route)
    {
        Situation situation = DungeonSituation({candidate});
        situation.route = route;
        return Rank(who, situation);
    };
    auto const party = [&groupRoute](std::uint8_t members, std::uint8_t minLevel, std::uint8_t maxLevel)
    {
        RoutePlan route = groupRoute;
        route.party.members = members;
        route.party.minLevel = minLevel;
        route.party.maxLevel = maxLevel;
        return route;
    };

    Ranked const asks = ranked(asker, &groupRoute);
    Option const* const option = Find(asks, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks, "dungeon WD26: a questing group's asker at Ready with its group's plan asks, as a quest goal",
        option && option->reason == DUNGEON_QUESTS_REASON && KindPlaceOf(*option) == KindPlace{Tier::Quest, 0},
        Summary(asks));

    Snapshot member = asker;
    member.purposeAsked = false;
    Snapshot gathering = asker;
    gathering.purposeState = PURPOSE_GATHERING;
    Snapshot elite = asker;
    elite.purposeKind = PURPOSE_KIND_ELITE;
    Snapshot full = asker;
    full.groupSize = DungeonWish::PARTY_SIZE;
    RoutePlan const own = party(1, bot.level, bot.level);
    RoutePlan const fullRoute = party(DungeonWish::PARTY_SIZE, bot.level, bot.level);
    RoutePlan const tooHigh = party(3, bot.level, 20);
    RoutePlan const tooLow = party(3, 5, bot.level);
    std::string asked;
    for (auto const& [word, result] : {std::pair<char const*, Ranked>{"member", ranked(member, &groupRoute)},
                                       {"gathering", ranked(gathering, &groupRoute)},
                                       {"elite", ranked(elite, &groupRoute)},
                                       {"no plan", ranked(asker, nullptr)},
                                       {"own route", ranked(asker, &own)},
                                       {"full", ranked(full, &fullRoute)},
                                       {"member above the band", ranked(asker, &tooHigh)},
                                       {"member below the band", ranked(asker, &tooLow)}})
        if (Has(result, GoalKind::Dungeon))
            asked += std::string(" ") + word + ": " + Summary(result);
    Add(checks,
        "dungeon WD26: no option for another member, an asker not at Ready or of another kind, without the group's "
        "plan of every member, in a full group, or with a member outside the band",
        asked.empty(), asked);

    // The group's quests: every member's dungeon quests of every dungeon, each once; the job reads the dungeon's
    Snapshot first = bot;
    QuestSlot slot;
    slot.quest = DUNGEON_QUEST;
    first.quests = {slot};
    first.takeable = {DUNGEON_TAKEN};
    Snapshot second = bot;
    second.takeable = {DUNGEON_TAKEN, OUTSIDE_QUEST, PLAIN_ENDER};
    std::vector<DungeonWish::PartyQuest> listed;
    DungeonWish::AddPartyQuests(DungeonIndex(), first, listed);
    DungeonWish::AddPartyQuests(DungeonIndex(), second, listed);
    std::vector<DungeonWish::DungeonQuest> const here = DungeonWish::QuestsOn(DungeonIndex(), listed, ASKED_MAP);
    Add(checks,
        "dungeon WD26: the group lists its members' dungeon quests once each; the dungeon's are those ended on its map",
        listed.size() == 3 && listed[0].quest == DUNGEON_QUEST && listed[1].quest == DUNGEON_TAKEN &&
            listed[2].quest == OUTSIDE_QUEST && here.size() == 2 && here[0].quest &&
            here[0].quest->id == DUNGEON_QUEST && here[1].quest && here[1].quest->id == DUNGEON_TAKEN,
        std::to_string(listed.size()) + " listed, " + std::to_string(here.size()) + " here");

    // The job: an asker that holds no dungeon quest asks for one a member can take; none when no member has one
    RouteContext context;
    context.quests = &DungeonIndex();
    Snapshot empty = asker;
    empty.quests.clear();
    empty.takeable.clear();
    DungeonCandidate const unfilled = CandidateOf({}, std::numeric_limits<float>::quiet_NaN());
    Situation withMembers = DungeonSituation({unfilled});
    withMembers.route = &groupRoute;
    RoutePlan noQuests = groupRoute;
    noQuests.party.dungeonQuests = {{OUTSIDE_QUEST, 0}, {PLAIN_ENDER, 0}};
    Situation withoutQuests = DungeonSituation({unfilled});
    withoutQuests.route = &noQuests;
    GoalPlan const byMembers = Goals::PlanGoals(empty, context, withMembers);
    GoalPlan const byNone = Goals::PlanGoals(empty, context, withoutQuests);
    Option const* const planned = Find(byMembers.ranked, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks,
        "dungeon WD26: the job counts a quest a member can take for an asker that holds none; no member's, no option",
        planned && planned->takes > 0.0f && std::isfinite(planned->minutes) && !Has(byNone.ranked, GoalKind::Dungeon),
        Summary(byMembers.ranked) + " | " + Summary(byNone.ranked));
}

inline std::vector<Check> DungeonChecks()
{
    std::vector<Check> checks;
    Snapshot const bot = Bot(10, FLUSH);
    DungeonWish::Tuning const tuning;
    auto const droppedFor = [](Ranked const& ranked, char const* reason)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [reason](Dropped const& dropped)
                           { return dropped.kind == GoalKind::Dungeon && std::string(dropped.reason) == reason; });
    };

    // The option: AskerOption's worth and minutes unconverted, at the meeting place, its kind's place the quest goal's
    std::vector<DungeonWish::DungeonQuest> const quests = OneDungeonQuest();
    DungeonCandidate const candidate = CandidateOf(quests);
    DungeonWish::Bot facts;
    facts.level = bot.level;
    facts.quests = quests;
    std::optional<DungeonWish::Option> const wish = DungeonWish::AskerOption(candidate.facts, facts, false, tuning);
    Ranked const alone = Rank(bot, DungeonSituation({candidate}));
    Option const* const dungeon = Find(alone, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks,
        "dungeon: one quest held is an option worth AskerOption's quests over its minutes, not the band's rate, at "
        "the meeting place, in the quest goal's place of kinds",
        wish && wish->worth > 0.0f && dungeon && dungeon->expected == wish->worth && dungeon->value == wish->worth &&
            dungeon->minutes == wish->minutes && dungeon->place.map == candidate.place.map &&
            dungeon->place.x == candidate.place.x && dungeon->place.y == candidate.place.y &&
            dungeon->reason == DUNGEON_QUESTS_REASON && ChoiceWord(*dungeon) == "dungeon:7" &&
            KindPlaceOf(*dungeon) == KindPlace{Tier::Quest, 0} && !dungeon->peaceful,
        Summary(alone));
    float const rate = dungeon ? dungeon->valuePerMinute : 0.0f;

    // Against the route: the figure decides inside Tier::Quest, both in quests over minutes
    RoutePlan const poorRoute = SampleRoute(bot, rate * 6.0f * 0.5f);
    RoutePlan const richRoute = SampleRoute(bot, rate * 6.0f * 2.0f);
    Situation poorSituation = DungeonSituation({candidate});
    poorSituation.route = &poorRoute;
    Situation richSituation = DungeonSituation({candidate});
    richSituation.route = &richRoute;
    Ranked const beatsRoute = Rank(bot, poorSituation);
    Ranked const routeBeats = Rank(bot, richSituation);
    Option const* const poorOption =
        Top(beatsRoute) && beatsRoute.options.size() > 1 ? &beatsRoute.options[1] : nullptr;
    Option const* const richOption = Top(routeBeats);
    Option const* const behind = Find(routeBeats, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks, "dungeon: worth more per minute than the route it leads; worth less, the route leads and it follows",
        rate > 0.0f && TopIs(beatsRoute, GoalKind::Dungeon, DUNGEON_ID) && poorOption && IsRoute(*poorOption) &&
            poorOption->valuePerMinute < rate && richOption && IsRoute(*richOption) &&
            richOption->valuePerMinute > rate && behind && behind->valuePerMinute == rate,
        Summary(beatsRoute) + " | " + Summary(routeBeats));

    // Below an offer, whatever their figures (an offer worth almost nothing leads)
    OfferWorth& provider = OfferWorths()[0];
    OfferWorth const kept = provider;
    provider = TestOfferWorth;
    offerWorth = 0.01f;
    offerReasons = {};
    Situation offered = DungeonSituation({candidate});
    offered.offers = {OfferOf(1.0f)};
    Ranked const withOffer = Rank(bot, offered);
    provider = kept;
    Option const* const join = Find(withOffer, GoalKind::Join, OFFER_ASKER);
    Option const* const underOffer = Find(withOffer, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks, "dungeon: an assembly offer earning less a minute ranks above it",
        TopIs(withOffer, GoalKind::Join, OFFER_ASKER) && join && underOffer &&
            join->valuePerMinute < underOffer->valuePerMinute,
        Summary(withOffer));

    // Below the class quest's lone trip, whatever their figures
    ClassTrip trip;
    trip.quest = 630;
    trip.camp = 77;
    trip.place = {EASTERN, bot.position.x + 400.0f, bot.position.y, bot.position.z};
    trip.travelMinutes = 4.0f;
    trip.count = 0.0f;
    trip.bonus = 0.01f;
    Situation classed = DungeonSituation({candidate});
    classed.classBonus = {{trip.quest, trip.bonus}};
    classed.classTrips = {trip};
    Ranked const withClass = Rank(bot, classed);
    Option const* const classTop = Top(withClass);
    Option const* const underClass = Find(withClass, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks, "dungeon: the class quest's trip earning less a minute ranks above it",
        classTop && classTop->kind == GoalKind::Quest && classTop->targetType == TargetType::Camp && underClass &&
            classTop->valuePerMinute < underClass->valuePerMinute,
        Summary(withClass));

    // Above every interest, whatever their figures: a grind spot earning far more a minute follows it
    Situation spotted = DungeonSituation({candidate});
    spotted.spots = {Spot(30, 40.0f, 5.0f)};
    Ranked const withSpot = Rank(bot, spotted);
    Option const* const spot = Find(withSpot, GoalKind::Grind, 30);
    Add(checks, "dungeon: a grind spot earning more a minute ranks below it",
        TopIs(withSpot, GoalKind::Dungeon, DUNGEON_ID) && spot && spot->valuePerMinute > rate, Summary(withSpot));

    // The order of kinds for each flag the builder sets: an option a hair's worth a minute of an offer, a class quest
    // (its trip, a route carrying one) or strength's remedy leads the dungeon at a huge figure; the dungeon at a hair
    // leads every interest kind at a huge figure, named by an interest or not
    if (dungeon)
    {
        auto const flagged = [](GoalKind kind, TargetType type, float perMinute)
        {
            Option option;
            option.kind = kind;
            option.targetType = type;
            option.target = 1;
            option.valuePerMinute = perMinute;
            return option;
        };
        constexpr float HAIR = 1e-6f;
        constexpr float HUGE_FIGURE = 1e6f;
        Option high = *dungeon;
        high.valuePerMinute = HUGE_FIGURE;
        Option low = *dungeon;
        low.valuePerMinute = HAIR;
        std::vector<Option> above = {
            flagged(GoalKind::Join, TargetType::Default, HAIR), flagged(GoalKind::Quest, TargetType::Camp, HAIR),
            flagged(GoalKind::Quest, TargetType::Route, HAIR), flagged(GoalKind::Money, TargetType::Node, HAIR)};
        above[2].bonus = HAIR;
        above[3].strength = true;
        std::vector<Option> below;
        for (GoalKind const kind : {GoalKind::Grind, GoalKind::Money, GoalKind::Gather, GoalKind::Fish})
            for (bool const own : {false, true})
            {
                Option option = flagged(kind, TargetType::Default, HUGE_FIGURE);
                option.ownInterest = own;
                below.push_back(option);
            }
        std::string wrong;
        for (Option const& option : above)
            if (!RankBefore(option, high) || RankBefore(high, option))
                wrong += " above:" + ChoiceWord(option);
        for (Option const& option : below)
            if (!RankBefore(low, option) || RankBefore(option, low))
                wrong += " below:" + ChoiceWord(option);
        Add(checks,
            "dungeon: below an offer, the class quest and strength's remedy, above every interest, whatever the "
            "figures",
            wrong.empty(), wrong);
    }

    // No dungeon quest held or takeable: no option, the first visit alone makes none; the first visit adds to quests
    DungeonCandidate questless = CandidateOf({});
    questless.firstVisit = true;
    DungeonCandidate visited = candidate;
    visited.firstVisit = true;
    Ranked const noQuest = Rank(bot, DungeonSituation({questless}));
    Ranked const firstVisit = Rank(bot, DungeonSituation({visited}));
    Option const* const firstOption = Find(firstVisit, GoalKind::Dungeon, DUNGEON_ID);
    Add(checks, "dungeon: no dungeon quest, no option, a first visit or not; a first visit adds to the quests' worth",
        !Has(noQuest, GoalKind::Dungeon) && wish && firstOption &&
            std::abs(firstOption->expected - (wish->worth + tuning.firstVisitQuests)) < 0.0001f,
        Summary(noQuest) + " | " + Summary(firstVisit));

    // Each refusal: a request assembly blocks, a closed tier, outside the band, no way, unoffered
    DungeonCandidate blocked = candidate;
    blocked.blocked = true;
    DungeonCandidate closed = candidate;
    closed.facts.tierOpen = false;
    DungeonCandidate unoffered = candidate;
    unoffered.facts.offered = false;
    DungeonCandidate noWay = CandidateOf(quests, -1.0f);
    Snapshot outOfBand = bot;
    outOfBand.level = 20;
    std::string refusals;
    for (auto const& [word, ranked] :
         {std::pair<char const*, Ranked>{"blocked", Rank(bot, DungeonSituation({blocked}))},
          {"tier", Rank(bot, DungeonSituation({closed}))},
          {"unoffered", Rank(bot, DungeonSituation({unoffered}))},
          {"no_way", Rank(bot, DungeonSituation({noWay}))},
          {"band", Rank(outOfBand, DungeonSituation({candidate}))}})
        if (Has(ranked, GoalKind::Dungeon))
            refusals += std::string(" ") + word + ": " + Summary(ranked);
    Add(checks, "dungeon: no option when blocked, the tier closed, unoffered, no way, or the bot outside the band",
        refusals.empty(), refusals);

    // WE4: a candidate the party cap holds back drops as `cap` (a real option only); uncapped it builds; a capped one
    // that would be no option anyway (memory) drops nothing
    DungeonCandidate capped = candidate;
    capped.capped = true;
    DungeonCandidate cappedBlocked = capped;
    cappedBlocked.blocked = true;
    Ranked const cappedRanked = Rank(bot, DungeonSituation({capped}));
    Ranked const cappedBlockedRanked = Rank(bot, DungeonSituation({cappedBlocked}));
    Add(checks, "dungeon WE4: a capped candidate drops as cap, builds none; uncapped it builds; blocked drops none",
        !Has(cappedRanked, GoalKind::Dungeon) && droppedFor(cappedRanked, CAP_REASON) && dungeon &&
            !droppedFor(alone, CAP_REASON) && !droppedFor(cappedBlockedRanked, CAP_REASON),
        Summary(cappedRanked));
    // The bot's own state: sick (the sick gate), a live purpose (Add's), grouped or dead (none built)
    Snapshot sick = bot;
    sick.sickMs = 60000;
    Snapshot purposed = bot;
    purposed.purpose = true;
    Snapshot grouped = bot;
    grouped.groupSize = 2;
    Situation deadSituation = DungeonSituation({candidate});
    deadSituation.dead = true;
    Ranked const sickRanked = Rank(sick, DungeonSituation({candidate}));
    Ranked const purposeRanked = Rank(purposed, DungeonSituation({candidate}));
    Ranked const groupedRanked = Rank(grouped, DungeonSituation({candidate}));
    Ranked const deadRanked = Rank(bot, deadSituation);
    Add(checks, "dungeon: none while sick (the sick gate), with a live purpose, grouped or dead",
        !Has(sickRanked, GoalKind::Dungeon) && droppedFor(sickRanked, SICK_REASON) &&
            !Has(purposeRanked, GoalKind::Dungeon) && droppedFor(purposeRanked, PURPOSE_REASON) &&
            !Has(groupedRanked, GoalKind::Dungeon) && !Has(deadRanked, GoalKind::Dungeon),
        Summary(sickRanked) + " | " + Summary(purposeRanked) + " | " + Summary(groupedRanked) + " | " +
            Summary(deadRanked));

    // A test's noquest drops the route, not the dungeon (no quest goal of its own); the questing test drops it
    Situation held = richSituation;
    held.questsHeld = true;
    Situation questingOnly = DungeonSituation({candidate});
    questingOnly.questingOnly = true;
    Ranked const heldRanked = Rank(bot, held);
    Ranked const questingRanked = Rank(bot, questingOnly);
    Add(checks, "dungeon: kept under noquest while the route goes; dropped by the questing test as questing_only",
        TopIs(heldRanked, GoalKind::Dungeon, DUNGEON_ID) &&
            std::none_of(heldRanked.options.begin(), heldRanked.options.end(), IsRoute) &&
            !Has(questingRanked, GoalKind::Dungeon) && droppedFor(questingRanked, QUESTING_ONLY_REASON),
        Summary(heldRanked) + " | " + Summary(questingRanked));

    // The shared collection (DungeonWish::QuestsOn, the joiner's too): held and takeable dungeon-ender quests whose
    // ender stands on the dungeon's map, each once; not one ended elsewhere or one without the flag
    Snapshot holder = bot;
    QuestSlot slot;
    slot.quest = DUNGEON_QUEST;
    holder.quests = {slot};
    holder.takeable = {DUNGEON_TAKEN, DUNGEON_QUEST, PLAIN_ENDER, OUTSIDE_QUEST};
    std::vector<DungeonWish::DungeonQuest> const collected = DungeonWish::QuestsOn(DungeonIndex(), holder, ASKED_MAP);
    Snapshot unrelated = bot;
    unrelated.takeable = {PLAIN_ENDER, OUTSIDE_QUEST};
    Add(checks,
        "dungeon: the quests counted are the held and takeable dungeon-ender quests ended on its map, each once",
        collected.size() == 2 && collected[0].quest && collected[0].quest->id == DUNGEON_QUEST && collected[1].quest &&
            collected[1].quest->id == DUNGEON_TAKEN &&
            DungeonWish::QuestsOn(DungeonIndex(), unrelated, ASKED_MAP).empty(),
        std::to_string(collected.size()) + " collected");

    // The job's fill: quests from the index and the walk (straight yards on the bot's map); a quest only takeable makes
    // the option, none makes none, and a candidate on another map without the finder has no way
    RouteContext context;
    context.quests = &DungeonIndex();
    Snapshot taker = bot;
    taker.takeable = {DUNGEON_TAKEN};
    DungeonCandidate unfilled = CandidateOf({}, std::numeric_limits<float>::quiet_NaN());
    DungeonCandidate farAway = unfilled;
    farAway.place.map = ASKED_MAP;
    GoalPlan const filled = Goals::PlanGoals(taker, context, DungeonSituation({unfilled}));
    GoalPlan const empty = Goals::PlanGoals(unrelated, context, DungeonSituation({unfilled}));
    GoalPlan const unreachable = Goals::PlanGoals(taker, context, DungeonSituation({farAway}));
    Option const* const planned = Find(filled.ranked, GoalKind::Dungeon, DUNGEON_ID);
    float const waitRun = tuning.partyWaitMinutes + 30.0f + 0.5f * tuning.wipeMinutes;
    Add(checks,
        "dungeon: the job fills a takeable quest and the walk to the meeting place; no quest or no way, no option",
        planned && planned->minutes > waitRun && std::isfinite(planned->minutes) &&
            !Has(empty.ranked, GoalKind::Dungeon) && !Has(unreachable.ranked, GoalKind::Dungeon),
        Summary(filled.ranked) + " | " + Summary(empty.ranked) + " | " + Summary(unreachable.ranked));

    GroupChecks(checks, bot, candidate);
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
