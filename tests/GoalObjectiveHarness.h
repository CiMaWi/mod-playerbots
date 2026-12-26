/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALOBJECTIVEHARNESS_H
#define _PLAYERBOT_GOALOBJECTIVEHARNESS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "GoalModelHarness.h"

// The goal model's outdoor PvP areas (outdoor-pvp-objectives WOP14), run by goal-model-selftest beside
// SyntheticChecks. A header of its own for GoalOfferHarness.h's reason
namespace Planner
{
namespace GoalHarness
{
constexpr std::uint32_t PLAGUELANDS_ZONE = 139;

inline Snapshot ObjectiveBot(int aggression, int caution = 0, std::uint8_t level = 60)
{
    Snapshot bot = Bot(level, FLUSH);
    TraitRules::BotTraits traits;
    traits.Values[TraitRules::Index(TraitRules::Trait::Aggression)] = static_cast<std::int8_t>(aggression);
    traits.Values[TraitRules::Index(TraitRules::Trait::Caution)] = static_cast<std::int8_t>(caution);
    bot.traits = traits;
    return bot;
}

inline ObjectiveCandidate Towers(float walkMinutes = 5.0f)
{
    ObjectiveCandidate candidate;
    candidate.area = Objectives::Area::EasternPlaguelands;
    candidate.place = {EASTERN, 1860.0f, -3731.0f, 196.0f};
    candidate.walkMinutes = walkMinutes;
    return candidate;
}

// The area beside a grind spot, and a gather node when asked
inline Situation ObjectiveSituation(ObjectiveCandidate candidate, bool node = false)
{
    Situation situation = Base(60);
    situation.spots = {Spot(30, 40.0f, 5.0f, 59, 61)};
    situation.objectives = {std::move(candidate)};
    if (node)
    {
        GatherNode herb;
        herb.id = 81;
        herb.skill = HERBALISM;
        herb.required = 25;
        herb.walkMinutes = 0.5f;
        herb.copperWorth = 60.0f;
        situation.nodes = {herb};
    }
    return situation;
}

inline Option const* ObjectiveOf(Ranked const& ranked)
{
    auto const found = std::find_if(ranked.options.begin(), ranked.options.end(),
                                    [](Option const& option) { return option.kind == GoalKind::Objective; });
    return found == ranked.options.end() ? nullptr : &*found;
}

inline std::vector<Check> ObjectiveChecks()
{
    std::vector<Check> checks;
    Snapshot const eager = ObjectiveBot(80);
    Snapshot const plain = ObjectiveBot(0);
    Snapshot const peaceable = ObjectiveBot(-80, 80);
    auto const leads = [](Ranked const& ranked, GoalKind kind) { return Top(ranked) && Top(ranked)->kind == kind; };

    Ranked const eagerly = Rank(eager, ObjectiveSituation(Towers()));
    Option const* const chosen = ObjectiveOf(eagerly);
    Add(checks, "objectives: an eager bot takes the area before a grind, by its zone, for the walk and its stay",
        leads(eagerly, GoalKind::Objective) && chosen->target == PLAGUELANDS_ZONE && chosen->reason == "pleasure" &&
            std::fabs(chosen->minutes - 5.0f - Objectives::StayMinutes(0.0f)) < 0.01f,
        Summary(eagerly));

    Ranked const plainly = Rank(plain, ObjectiveSituation(Towers()));
    Ranked const peacefully = Rank(peaceable, ObjectiveSituation(Towers()));
    Situation alone = ObjectiveSituation(Towers());
    alone.spots.clear();
    Ranked const nothingElse = Rank(peaceable, alone);
    Add(checks, "objectives: a bot without a reason of its own keeps it as its last pastime, never as none",
        leads(plainly, GoalKind::Grind) && ObjectiveOf(plainly) && leads(peacefully, GoalKind::Grind) &&
            ObjectiveOf(peacefully) && leads(nothingElse, GoalKind::Objective),
        Summary(plainly) + " / " + Summary(peacefully) + " / " + Summary(nothingElse));

    // A test's objectives: the area leads whatever else there is, but one the wish refuses stays refused
    Situation tested = ObjectiveSituation(Towers(), true);
    RoutePlan const beside = NearRoute(plain, tested, 300.0f, 50.0f, 15.0f);
    tested.route = &beside;
    Ranked const freely = Rank(plain, tested);
    tested.objectivesForced = true;
    Ranked const forced = Rank(plain, tested);
    Ranked const young = Rank(ObjectiveBot(0, 0, 20), tested);
    Add(checks, "objectives: a test's row puts the area before quests and trades, one above the bot's level never",
        !leads(freely, GoalKind::Objective) && leads(forced, GoalKind::Objective) && Top(forced)->forced &&
            !ObjectiveOf(young),
        Summary(freely) + " / " + Summary(forced) + " / " + Summary(young));

    // Quests at hand: no pastime leads, an eager bot keeps the area as a checkpoint's variation
    Situation questing = ObjectiveSituation(Towers());
    RoutePlan const route = NearRoute(eager, questing, 300.0f, 50.0f, 15.0f);
    questing.route = &route;
    Ranked const eagerQuesting = Rank(eager, questing);
    Ranked const peaceQuesting = Rank(peaceable, questing);
    Add(checks, "objectives: quests at hand come first; the area is an eager bot's variation, no peaceable one's",
        leads(eagerQuesting, GoalKind::Quest) && eagerQuesting.variation &&
            eagerQuesting.variation->kind == GoalKind::Objective && eagerQuesting.variationChance > 0.0f &&
            leads(peaceQuesting, GoalKind::Quest) && !peaceQuesting.variation,
        Summary(eagerQuesting) + " / " + Summary(peaceQuesting));

    // The area's own quest is quest work, compared with the route by quests per minute
    Situation quest = questing;
    quest.objectives.front().facts.questWorth = 1.0f;
    Ranked const small = Rank(peaceable, quest);
    quest.objectives.front().facts.questWorth = 1.0e6f;
    Ranked const great = Rank(peaceable, quest);
    quest.route = nullptr;
    quest.objectives.front().facts.questWorth = 1.0f;
    Ranked const only = Rank(peaceable, quest);
    Add(checks, "objectives: an area's quest ranks among the quest goals by its own figure, before every pastime",
        leads(small, GoalKind::Quest) && leads(great, GoalKind::Objective) && Top(great)->reason == "quest" &&
            leads(only, GoalKind::Objective) && !only.variation,
        Summary(small) + " / " + Summary(great) + " / " + Summary(only));

    Situation attacked = ObjectiveSituation(Towers());
    Objectives::AreaState state;
    state.points[0] = {Objectives::SIDE_NEUTRAL, Objectives::SIDE_HORDE};
    attacked.objectives.front().facts.known = state;
    Ranked const defends = Rank(plain, attacked);
    Snapshot attacker = plain;
    attacker.team = 1;
    Ranked const attacks = Rank(attacker, attacked);
    Ranked const shuns = Rank(peaceable, attacked);
    Add(checks, "objectives: an attacked point calls its own side, not the attackers' and no peaceable bot",
        leads(defends, GoalKind::Objective) && Top(defends)->reason == "defend" && leads(attacks, GoalKind::Grind) &&
            leads(shuns, GoalKind::Grind),
        Summary(defends) + " / " + Summary(attacks));

    Ranked const herbs = Rank(
        [&]
        {
            Snapshot bot = eager;
            bot.skills = {{HERBALISM, 40, 75}};
            return bot;
        }(),
        ObjectiveSituation(Towers(), true));
    Add(checks, "objectives: an eager bot's area leads its own profession too", leads(herbs, GoalKind::Objective),
        Summary(herbs));

    // Every refusal by its word, for the most eager bot
    auto const dropped = [&](std::string const& word, auto change)
    {
        Snapshot bot = eager;
        Situation situation = ObjectiveSituation(Towers());
        change(bot, situation);
        Ranked const ranked = Rank(bot, situation);
        bool const named = std::any_of(
            ranked.dropped.begin(), ranked.dropped.end(), [&word](Dropped const& entry)
            { return entry.kind == GoalKind::Objective && entry.target == PLAGUELANDS_ZONE && entry.reason == word; });
        Add(checks, "objectives: refused as " + word, !ObjectiveOf(ranked) && named, Summary(ranked));
    };
    auto const facts = [](Situation& situation) -> Objectives::WishFacts&
    { return situation.objectives.front().facts; };
    dropped("off", [&](Snapshot&, Situation& situation) { facts(situation).usable = false; });
    dropped("closed", [&](Snapshot&, Situation& situation) { facts(situation).open = false; });
    dropped("too_low", [&](Snapshot& bot, Situation&) { bot.level = 54; });
    dropped("unfit", [&](Snapshot&, Situation& situation) { facts(situation).fit = false; });
    dropped("grouped", [&](Snapshot&, Situation& situation) { facts(situation).grouped = true; });
    dropped("left_lately", [&](Snapshot&, Situation& situation) { facts(situation).leftMinutesAgo = 5.0f; });
    dropped("failed_lately", [&](Snapshot&, Situation& situation) { facts(situation).failedMinutesAgo = 90.0f; });
    dropped("nothing_to_do",
            [&](Snapshot&, Situation& situation)
            {
                Objectives::AreaState own;
                for (Objectives::PointState& point : own.points)
                    point.owner = Objectives::SIDE_ALLIANCE;
                facts(situation).known = own;
            });
    dropped("no_way", [](Snapshot&, Situation& situation) { situation.objectives.front().walkMinutes = -1.0f; });
    dropped("too_far", [](Snapshot&, Situation& situation) { situation.objectives.front().walkMinutes = 16.0f; });
    dropped(NOFIGHT_REASON, [](Snapshot&, Situation& situation) { situation.fightsHeld = true; });
    dropped(QUESTING_ONLY_REASON, [](Snapshot&, Situation& situation) { situation.questingOnly = true; });
    dropped(QUESTING_GROUP_REASON,
            [](Snapshot& bot, Situation&)
            {
                bot.purpose = true;
                bot.purposeKind = PURPOSE_KIND_QUESTING;
                bot.groupSize = 2;
            });

    Situation crowded = ObjectiveSituation(Towers());
    crowded.objectives.front().crowding = 10;
    Ranked const full = Rank(eager, crowded);
    Add(checks, "objectives: bots beyond the welcome company lower its worth and leave it the last pastime",
        chosen && ObjectiveOf(full) && ObjectiveOf(full)->valuePerMinute < chosen->valuePerMinute &&
            leads(full, GoalKind::Grind),
        Summary(full));

    // WOP22: an area that takes a party. The asker's option holds the open seats, a candidate joins by its own wish
    auto const town = []
    {
        ObjectiveCandidate candidate = Towers();
        candidate.area = Objectives::Area::Halaa;
        Situation situation = ObjectiveSituation(std::move(candidate));
        situation.spots = {Spot(30, 40.0f, 5.0f, 69, 71)};
        situation.eliteFillMinutes = 4.0f;
        return situation;
    };
    std::uint32_t const zone = Objectives::RowOf(Objectives::Area::Halaa).zone;
    Snapshot const fighter = ObjectiveBot(80, 0, 70);
    Snapshot const pacifist = ObjectiveBot(-80, 80, 70);
    Ranked const asks = Rank(fighter, town());
    Add(checks, "objectives: a town is asked a party for, four seats and the time to fill them",
        ObjectiveOf(asks) && ObjectiveOf(asks)->slots == 4 && ObjectiveOf(asks)->workMinutes > 0.0f &&
            ObjectiveOf(asks)->minutes > ObjectiveOf(asks)->workMinutes + 5.0f && chosen && !chosen->slots,
        Summary(asks));
    auto const offered = [&]
    {
        Situation situation = town();
        JoinOffer offer;
        offer.asker = 9;
        offer.serial = 1;
        offer.kind = PURPOSE_KIND_OBJECTIVE;
        offer.target = zone;
        offer.place = {EASTERN, 0.0f, 0.0f, 0.0f};
        offer.walkMinutes = 3.0f;
        offer.waitMinutes = 1.0f;
        offer.workMinutes = 25.0f;
        offer.slots = {{0, 64, 80}};
        situation.offers = {offer};
        situation.specRoles = 1u << 3;
        situation.objectives.front().facts.askedMinutesAgo = 5.0f;
        return situation;
    };
    Ranked const joins = Rank(fighter, offered());
    Ranked const declines = Rank(pacifist, offered());
    Add(checks, "objectives: an eager bot joins another's party, a peaceable one declines",
        leads(joins, GoalKind::Join) && !joins.offerAnswers.empty() && joins.offerAnswers.front().worth > 0.0f &&
            declines.offerAnswers.size() == 1 && declines.offerAnswers.front().reason == "unwilling",
        Summary(joins) + " / " + Summary(declines));
    Situation lately = offered();
    lately.objectives.front().facts.leftMinutesAgo = 5.0f;
    Ranked const tired = Rank(fighter, lately);
    Add(checks, "objectives: a bot that left the area lately declines by that word",
        tired.offerAnswers.size() == 1 && tired.offerAnswers.front().reason == "left_lately", Summary(tired));
    Snapshot member = fighter;
    member.purpose = true;
    member.purposeKind = PURPOSE_KIND_OBJECTIVE;
    member.purposeState = PURPOSE_READY;
    member.purposeAsker = 9;
    member.purposeTarget = zone;
    member.groupSize = 5;
    Ranked const runs = Rank(member, town());
    Situation just = town();
    just.objectives.front().facts.leftMinutesAgo = 1.0f;
    Ranked const over = Rank(member, just);
    Snapshot waiting = member;
    waiting.purposeState = PURPOSE_ASSEMBLING;
    Add(checks, "objectives: at Ready every member gets the visit and nothing else, not right after its end",
        runs.options.size() == 1 && leads(runs, GoalKind::Objective) && Top(runs)->forced && !Top(runs)->slots &&
            Top(runs)->reason == "party" && !ObjectiveOf(over) && !ObjectiveOf(Rank(waiting, town())),
        Summary(runs) + " / " + Summary(over));

    // The job measures the way of a wanted area only
    std::uint32_t asked = 0;
    RouteContext context;
    context.travel = [&asked](Place const&, Place const&)
    {
        ++asked;
        return 600.0f;
    };
    float const open = std::numeric_limits<float>::quiet_NaN();
    Situation ways = ObjectiveSituation(Towers(open));
    ways.objectives.push_back(Towers(open));
    ways.objectives.back().facts.leftMinutesAgo = 1.0f;
    FillObjectiveWays(eager, context, 7.0f, ways);
    Add(checks, "objectives: the job asks the way of a wanted area alone",
        asked == 1 && ways.objectives.front().walkMinutes == 10.0f && std::isnan(ways.objectives.back().walkMinutes),
        std::to_string(asked));
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
