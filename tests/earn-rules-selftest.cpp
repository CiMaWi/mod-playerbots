/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of earning's scope (strength plan SG5, PLAN 3.6, SG.9, src/Ai/World/Rpg/EarnRules.h): progress is
// the purse plus what the goods carried fetch; the three ends (the sum reached, short at one and a half bounds, no
// circuit) and no end for full bags; the copper a lap fetches (what a vendor or a listing pays, a creature's coins and
// hide, never the skill path's price, experience or a skill point) and the circuit with the most of it among three,
// although the others give more experience or skill. SG8: the end words, the bound, the purse an earning counts, its
// laps, its circuit (with or without creature stops, by copper) and the choice after it (SG.5).
// Usage: earn-rules-selftest. Exit code 1 on a failed check.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "EarnRules.h"

using Gather::Circuit;
using Gather::Gatherer;
using Gather::Node;
using Gather::StopKind;
using Gather::Yield;
using Strength::EarnEnd;
using Strength::EarnScope;
using Strength::Part;

namespace
{
constexpr std::uint8_t ALLIANCE = 1;
constexpr double START = 30000000.0;  // minutes on a clock too large for a float's whole minutes

int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAILED: " << name << "\n";
}

bool Near(double a, double b) { return std::abs(a - b) <= 1e-5 * std::max(1.0, std::abs(b)); }

void CheckProgress()
{
    Check(Near(Strength::Progress(400, 0.0), 400.0), "no goods: the purse");
    Check(Near(Strength::Progress(400, 250.5), 650.5), "the purse and the goods carried");
    Check(Near(Strength::Progress(0, 90.0), 90.0), "an empty purse: the goods");
}

void CheckEnds()
{
    // 1000 copper to reach (not the 600 missing from a purse of 400), within 30 minutes
    EarnScope const scope{Part::Training, 1000, START, Strength::TRAIN_BOUND_MINUTES};
    auto const end = [&scope](std::uint32_t purse, double goods, bool circuit, double elapsed)
    { return Strength::EndOf(scope, Strength::Progress(purse, goods), circuit, START + elapsed); };

    Check(end(400, 0.0, true, 0.0) == EarnEnd::Running, "short of the sum at the start: running");
    Check(end(400, 599.0, true, 10.0) == EarnEnd::Running, "one copper short: running");
    Check(end(400, 600.0, true, 10.0) == EarnEnd::Reached, "reached with the goods carried");
    Check(end(1000, 0.0, true, 0.0) == EarnEnd::Reached, "reached at the start");
    Check(end(400, 0.0, true, 44.0) == EarnEnd::Running, "past the bound, within one and a half: running");
    Check(end(400, 0.0, true, 45.0) == EarnEnd::Short, "one and a half bounds: short");
    Check(end(400, 0.0, true, 500.0) == EarnEnd::Short, "long after: short");
    Check(end(400, 600.0, true, 45.0) == EarnEnd::Reached, "reached at the deadline");
    Check(end(400, 600.0, true, 500.0) == EarnEnd::Reached, "reached after the deadline");
    Check(end(400, 0.0, false, 0.0) == EarnEnd::NoCircuit, "no circuit");
    Check(end(400, 0.0, false, 45.0) == EarnEnd::NoCircuit, "no circuit comes before short");
    Check(end(1000, 0.0, false, 0.0) == EarnEnd::Reached, "reached needs no circuit");

    EarnScope const riding{Part::Riding, 1000, START, Strength::RIDE_BOUND_MINUTES};
    Check(Strength::EndOf(riding, 0.0, true, START + 89.0) == EarnEnd::Running, "riding: running at 89 minutes");
    Check(Strength::EndOf(riding, 0.0, true, START + 90.0) == EarnEnd::Short, "riding: short at 90 minutes");

    // Full bags end nothing: EndOf asks for no bag room; goods that fill them are progress like any other
    Check(end(0, 999.0, true, 20.0) == EarnEnd::Running, "full bags end nothing");
}

Gatherer Bot(std::uint32_t herb, std::uint32_t skin)
{
    Gatherer bot;
    bot.skills = {{Gather::HERBALISM, herb, 300}, {Gather::SKINNING, skin, 300}};
    bot.rates.exchange = 1.0f;
    bot.rates.factor = 1.0f;
    bot.rates.minuteValue = 20.0f;
    bot.rates.cautionWeight = 1.0f;
    bot.level = 20;
    bot.side = ALLIANCE;
    return bot;
}

Node HerbAt(std::uint32_t id, std::uint32_t required, std::vector<Yield> yields, float share = 1.0f)
{
    Node node;
    node.id = id;
    node.skill = Gather::HERBALISM;
    node.required = required;
    node.respawnSecs = 300;
    node.share = share;
    node.yields = std::move(yields);
    return node;
}

Node CreatureAt(std::uint32_t id, float xp, double coins, std::vector<Yield> loot, std::vector<Yield> hide = {})
{
    Node node;
    node.kind = StopKind::Creature;
    node.id = id;
    node.respawnSecs = 300;
    node.yields = std::move(loot);
    node.creature = {18, 18, 0.0f, 0, xp, coins, std::move(hide)};
    return node;
}

Circuit CircuitOf(std::vector<Node> const& stops)
{
    Circuit circuit;
    for (Node const& node : stops)
        circuit.stops.push_back(Gather::Key(node));
    return circuit;
}

void CheckCopper()
{
    Gatherer const bot = Bot(100, 100);

    // A yield: item, units, the skill path's price, a vendor's, a listing's
    std::vector<Node> const herbs = {HerbAt(1, 50, {{10, 2.0, 9000, 30, 0}}),     // 60: the path's price counts nothing
                                     HerbAt(2, 50, {{11, 1.0, 0, 20, 70}}),       // 70: the listing beats the vendor
                                     HerbAt(3, 50, {{12, 4.0, 0, 25, 0}}, 0.5f),  // 50: half the time
                                     HerbAt(4, 200, {{13, 1.0, 0, 5000, 0}})};    // above the skill
    Check(Near(Strength::CopperPerLap(CircuitOf(herbs), herbs, bot), 180.0), "herbs: vendor or listing, by share");

    std::vector<Node> const kills = {CreatureAt(1, 100.0f, 40.0, {{20, 0.5, 0, 100, 0}}, {{21, 1.0, 0, 500, 0}})};
    Check(Near(Strength::CopperPerLap(CircuitOf(kills), kills, bot), 590.0), "a kill: loot, coins and hide");
    Check(Near(Strength::CopperPerLap(CircuitOf(kills), kills, Bot(100, 0)), 90.0), "no skinning: no hide");

    Node strong = kills.front();
    strong.creature.minLevel = strong.creature.maxLevel = 60;
    std::vector<Node> const refused = {strong};
    Check(Near(Strength::CopperPerLap(CircuitOf(refused), refused, bot), 0.0), "a creature it may not fight");

    Circuit twice = CircuitOf(herbs);
    twice.worthPerLap = 100000.0;
    Check(Near(Strength::CopperPerLap(twice, herbs, bot), 180.0), "the circuit's worth counts nothing");
}

void CheckChoice()
{
    Gatherer const bot = Bot(100, 0);
    // 0: much experience, little copper; 1: skill points (a node at the bot's skill), little copper; 2: copper
    std::vector<Node> const nodes = {CreatureAt(1, 5000.0f, 40.0, {{30, 1.0, 0, 10, 0}}),
                                     HerbAt(2, 100, {{31, 1.0, 5000, 60, 0}}), HerbAt(3, 1, {{32, 1.0, 0, 200, 0}})};
    Circuit const xp = CircuitOf({nodes[0]});
    Circuit skill = CircuitOf({nodes[1]});
    skill.worthPerLap = 100000.0;
    Circuit const copper = CircuitOf({nodes[2]});

    Check(Strength::CircuitByCopper({xp, skill, copper}, nodes, bot) == 2u, "the most copper wins, last");
    Check(Strength::CircuitByCopper({copper, xp, skill}, nodes, bot) == 0u, "the most copper wins, first");
    Check(Strength::CircuitByCopper({xp, copper, skill}, nodes, bot) == 1u, "the most copper wins, middle");
    Check(Strength::CircuitByCopper({xp, copper, copper}, nodes, bot) == 1u, "a tie: the first");

    Check(!Strength::CircuitByCopper({}, nodes, bot), "no circuits: none");
    Check(!Strength::CircuitByCopper({Circuit{}, Circuit{}}, nodes, bot), "empty circuits: none");
    Check(!Strength::CircuitByCopper({skill, copper}, nodes, Bot(0, 0)), "nothing the bot may take: none");
}

// SG8: the words of the ends, the bound alone, the purse an earning counts, the laps the executor walks
void CheckRun()
{
    Check(Strength::EarnEndWord(EarnEnd::Reached) == "reached" && Strength::EarnEndWord(EarnEnd::Short) == "short" &&
              Strength::EarnEndWord(EarnEnd::NoCircuit) == "no_circuit" &&
              Strength::EarnEndWord(EarnEnd::Running) == "ended",
          "the strength row's end words; an earning that ends otherwise is ended");
    Check(std::string(Strength::EarnStatusWord(EarnEnd::Reached)) == "earn_reached" &&
              std::string(Strength::EarnStatusWord(EarnEnd::Short)) == "earn_short" &&
              !Strength::EarnStatusWord(EarnEnd::NoCircuit) && !Strength::EarnStatusWord(EarnEnd::Running),
          "the status row's words: the executor's own two ends only");

    EarnScope const scope{Part::Training, 1000, START, Strength::TRAIN_BOUND_MINUTES};
    Check(!Strength::BoundPassed(scope, START + 44.9) && Strength::BoundPassed(scope, START + 45.0) &&
              Strength::BoundPassed(scope, START + 500.0),
          "the bound passes at one and a half bounds");
    EarnScope const aged{Part::Training, 1000, -45.0, Strength::TRAIN_BOUND_MINUTES};
    Check(Strength::BoundPassed(aged, 0.0), "a start moved back (the test's age) passes the bound at once");

    EarnScope const gear{Part::Gear, 1000, 0.0, Strength::GEAR_BOUND_MINUTES};
    Check(Strength::EarnPurse(gear, 1000, 300) == 700 && Strength::EarnPurse(gear, 200, 300) == 0,
          "gear counts the money above the reserve");
    EarnScope const riding{Part::Riding, 1000, 0.0, Strength::RIDE_BOUND_MINUTES};
    Check(Strength::EarnPurse(scope, 1000, 300) == 1000 && Strength::EarnPurse(riding, 200, 300) == 200,
          "training and riding count all the money held");

    // Nothing but the sum and the clock ends an earning (PLAN 3.6): full bags or a circuit with no stop back hold its
    // progress where it was; it runs until one and a half bounds have passed, then it is short
    EarnScope const waiting{Part::Gear, 1000, 0.0, Strength::GEAR_BOUND_MINUTES};
    Check(Strength::EndOf(waiting, 400.0, true, 30.0) == EarnEnd::Running &&
              Strength::EndOf(waiting, 400.0, true, 44.9) == EarnEnd::Running &&
              Strength::EndOf(waiting, 400.0, true, 45.0) == EarnEnd::Short,
          "a held progress (full bags, a circuit given out) runs until one and a half bounds, then short");
}

Node Placed(Node node, float x)
{
    node.at = {x, 0.0f, 0.0f};
    return node;
}

bool HasCreature(Circuit const& circuit)
{
    return std::any_of(circuit.stops.begin(), circuit.stops.end(), Gather::IsCreatureStop);
}

// SG8: the earning's circuit around the bot, with its creature stops and without them, the one with more copper
void CheckEarnCircuit()
{
    Planner::QuestPlan::Point const anchor{0.0f, 0.0f, 0.0f};
    Gatherer const bot = Bot(100, 0);
    std::vector<Node> const herbs = {Placed(HerbAt(1, 1, {{40, 1.0, 0, 60, 0}}), 300.0f),
                                     Placed(HerbAt(2, 1, {{40, 1.0, 0, 60, 0}}), 320.0f)};

    // A creature with coins beside the herbs: the circuit with it fetches more
    std::vector<Node> rich = herbs;
    rich.push_back(Placed(CreatureAt(50, 100.0f, 400.0, {}), 100.0f));
    std::optional<Circuit> const withKills = Strength::EarnCircuit(anchor, rich, bot);
    Check(withKills && HasCreature(*withKills) && Strength::CopperPerLap(*withKills, rich, bot) > 120.0,
          "a creature's coins: the circuit keeps its creature stop");

    // A camp of creatures worth experience and no copper nearer than the herbs fills the circuit's stops; without
    // them the herbs fetch the copper: the plain circuit
    std::vector<Node> camp = herbs;
    for (std::uint32_t i = 0; i < Gather::CIRCUIT_STOPS; ++i)
        camp.push_back(Placed(CreatureAt(100 + i, 5000.0f, 0.0, {}), 10.0f + 5.0f * i));
    std::optional<Circuit> const plain = Strength::EarnCircuit(anchor, camp, bot);
    Check(plain && !HasCreature(*plain) && Strength::CopperPerLap(*plain, camp, bot) > 0.0,
          "creatures worth no copper: the circuit without them");

    Check(!Strength::EarnCircuit(anchor, herbs, Bot(0, 0)), "nothing the bot may take: no circuit");
}

// SG.5 after an earning (SG8): its end remembers the price it lacked; the next checkpoint names the part's own remedy
// once the purse covers that price, and holds it back (not_again) before
void CheckAfterEarning()
{
    Strength::Parts parts;
    parts.level = 20;
    parts.trainWaiting = 4;
    parts.trainLag = 2;
    auto const purse = [](std::uint32_t held)
    {
        Strength::Money money = Strength::Purses(held, 0);
        money.trainCost = 300;
        money.earnRate = 10.0f;
        return money;
    };
    Strength::Choice const earn = Strength::Choose(parts, purse(50), 0.0f, {});
    Strength::Memory const memory = Strength::Remember({}, earn, parts);
    Strength::Choice const shortOf = Strength::Choose(parts, purse(50), 0.0f, memory);
    Strength::Choice const covered = Strength::Choose(parts, purse(300), 0.0f, memory);
    Check(earn.remedy == Strength::Remedy::Earn && earn.cost == 300 &&
              memory[static_cast<std::size_t>(Part::Training)].lacked == 300,
          "an earning's end remembers the price it lacked");
    Check(shortOf.reason == Strength::Reason::NotAgain && shortOf.remedy == Strength::Remedy::None,
          "the purse still short: not chosen again");
    Check(covered.remedy == Strength::Remedy::Train, "the purse covers the price: the trainer");
}

void CheckFullBagsAsk()
{
    bool asked = false;
    bool const first = Strength::AskAtFullBags(asked, true);
    bool const again = Strength::AskAtFullBags(asked, true);
    bool const room = Strength::AskAtFullBags(asked, false);
    bool const fullAgain = Strength::AskAtFullBags(asked, true);
    Check(first && !again, "full bags: the planner is asked once, not at every tick");
    Check(!room && fullAgain, "bags below the limit arm it again: the next full spell asks once more");
    bool idle = false;
    Check(!Strength::AskAtFullBags(idle, false) && !idle, "room in the bags: no ask");
}
}  // namespace

int main()
{
    CheckProgress();
    CheckEnds();
    CheckCopper();
    CheckChoice();
    CheckRun();
    CheckEarnCircuit();
    CheckAfterEarning();
    CheckFullBagsAsk();

    std::cout << "earn-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
