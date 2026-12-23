/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The memory of places (economy EC36a, PlaceMemoryRules.h) in the goal model's ranking, run by goal-model-selftest:
// GatherPlaces::Offer's options ranked by Goals::Rank for random bots, memories and laps. A bot without greed and a
// sick bot rank as they do on today's options; a remembered place's value is its measured money and not the
// estimate's; an option above the skill is dropped. The control reads the memory for every bot. A header of the
// tests: the server compiles GoalModelHarness.h
#ifndef _PLAYERBOT_TESTS_GOAL_PLACES_CASES_H
#define _PLAYERBOT_TESTS_GOAL_PLACES_CASES_H

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "GoalModelHarness.h"
#include "PlaceMemoryRules.h"

namespace Planner
{
namespace GoalHarness
{
namespace PlacesBench
{
constexpr std::uint32_t LAP = 71;
constexpr std::uint32_t AWAY = 72;
constexpr std::uint32_t FAR_ZONE = 40;

inline GatherNode NodeOf(Snapshot const& bot, std::uint32_t id, float copper, float minutes)
{
    GatherNode node;
    node.id = id;
    node.skill = HERBALISM;
    node.required = 1;
    node.place = bot.position;
    node.gatherMinutes = minutes;
    node.copperWorth = copper;
    node.skillPoints = 0.0f;
    node.stops = {id, id + 100, id + 200};
    node.herbStops = 3;
    return node;
}

struct World
{
    Snapshot bot;
    GatherPlaces::Memory memory;
    GatherPlaces::Input in;
    std::vector<GatherPlaces::Today> today;
    double rate{0.0};  // the far place's
};

inline World Make(std::mt19937& rng, int generosity, bool sick)
{
    auto const roll = [&rng](std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); };
    World world;
    world.bot = Bot(30, roll(20000));
    world.bot.skills = {{HERBALISM, 150, 225}};
    world.bot.traits = Traits({{TraitRules::Trait::Generosity, generosity}});
    world.bot.sickMs = sick ? 60000 : 0;
    GatherPlaces::Key const far{FAR_ZONE, GatherRate::Way::Herbalism, 0};
    GatherPlaces::Key const near{world.bot.zone, GatherRate::Way::Herbalism, 0};
    world.rate = 60.0 + roll(200);
    auto const remember = [&world](GatherPlaces::Key const& key, double rate)
    {
        GatherPlaces::NoteSession(world.memory, {key, 30.0, 0.0, {{765, 20}}}, 100);
        GatherPlaces::Settle(world.memory, 765, 20, rate * 30.0, 100);
    };
    remember(far, world.rate);
    if (roll(2))
        remember(near, roll(200));
    world.today = {{near, NodeOf(world.bot, LAP, static_cast<float>(roll(4000)) + 50.0f, 15.0f)}};
    GatherPlaces::Input& in = world.in;
    in.greed = FromTraits(world.bot).greed;
    in.ownRate = 20.0;
    in.bot = 1;
    in.now = 110;  // within the draw's span in which the places were found: no try
    in.sick = sick;
    in.skills = {{HERBALISM, 150, 225}};
    in.map = world.bot.position.map;
    in.here = {world.bot.position.x, world.bot.position.y, 0.0f};
    in.runSpeed = 7.0f;
    in.spots = {{{HERBALISM, 1, FAR_ZONE, in.map, {in.here.x + 420.0f * roll(12), in.here.y, 0.0f}}, 0}};
    Snapshot const bot = world.bot;
    in.option = [bot](GatherPlaces::PlaceSpot const&) { return NodeOf(bot, AWAY, 7.0f, 45.0f); };
    return world;
}

inline Ranked RankNodes(World const& world, std::vector<GatherNode> nodes)
{
    Situation situation = Base(30);
    situation.nodes = std::move(nodes);
    return Rank(world.bot, situation);
}

inline Ranked RankToday(World const& world)
{
    std::vector<GatherNode> nodes;
    for (GatherPlaces::Today const& entry : world.today)
        nodes.push_back(entry.option);
    return RankNodes(world, std::move(nodes));
}

inline Ranked RankOffered(World const& world)
{
    return RankNodes(world, GatherPlaces::Offer(world.memory, world.in, world.today).nodes);
}

// The worlds in which a bot that must not read its memory ranks otherwise than on today's options
inline int Changed(bool sick, GatherPlaces::Fault fault)
{
    std::mt19937 rng(20261224);
    int changed = 0;
    for (int i = 0; i < 300; ++i)
    {
        World world = Make(rng, sick ? -60 : static_cast<int>(rng() % 101), sick);
        world.memory.fault = fault;
        changed += SameList(RankToday(world), RankOffered(world)) ? 0 : 1;
    }
    return changed;
}
}  // namespace PlacesBench

inline std::vector<Check> PlacesChecks()
{
    using namespace PlacesBench;
    using GatherPlaces::Fault;
    std::vector<Check> checks;
    int const plain = Changed(false, Fault::None);
    int const sick = Changed(true, Fault::None);
    Add(checks, "places EC36a: a bot without greed ranks as on today's options", plain == 0, std::to_string(plain));
    Add(checks, "places EC36a: a sick bot ranks as on today's options", sick == 0, std::to_string(sick));
    int const read = Changed(false, Fault::GreedIgnored);
    Add(checks, "places EC36a control: a memory read without greed changes the ranking", read > 0,
        std::to_string(read));

    std::mt19937 rng(20261225);
    int offered = 0;
    int wrong = 0;
    int unskilled = 0;
    for (int i = 0; i < 300; ++i)
    {
        World world = Make(rng, -60, false);
        Ranked const ranked = RankOffered(world);
        if (Option const* away = Offered(ranked, AWAY))
        {
            ++offered;
            // the estimate's 7 copper is gone, the measure over the lap is there, the travel in the minutes
            float const walk = world.in.spots[0].spot.at.x - world.in.here.x;
            if (std::abs(away->copper - world.rate * 45.0) > 1.0 || away->itemWorth != 0.0f ||
                std::abs(away->minutes - 45.0f - walk / 7.0f / 60.0f) > 0.01f)
                ++wrong;
        }
        // the skill lost since: the fill offers no spot, and the model drops an option that slips through
        world.bot.skills.clear();
        unskilled += Offered(RankOffered(world), AWAY) != nullptr;
    }
    Add(checks, "places EC36a: a greedy bot's remembered place is ranked at its measured money and travel",
        offered > 50 && !wrong, std::to_string(offered) + " offered, " + std::to_string(wrong) + " wrong");
    Add(checks, "places EC36a: an option for a skill the bot lacks is dropped", !unskilled, std::to_string(unskilled));
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
