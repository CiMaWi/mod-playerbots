/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// When a bot looks for a pull (src/Ai/Awareness/PullBudgetRules.h; awareness-supervised INTERFACE.md §5, AV.53): drawn
// minutes of a bot that walks and looks for targets among creatures whose plans need one call or more. B1 what a call
// may not do, B2 what is kept and how long, B3 when the bot stands. One wrong rule or more for each

#define PULL_BUDGET_MUTANTS

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "PullBudgetRules.h"

namespace
{
using namespace PullBudgetRules;
using PullRules::NoPull;

constexpr int WORLDS = 400;
constexpr std::uint32_t UPDATE_MS = 100;
constexpr std::uint32_t WORLD_MS = 60000;

long passed[4]{};
long failed[4]{};
bool quiet = false;

void Check(int invariant, bool ok, char const* what, float a = 0.0f)
{
    ++(ok ? passed : failed)[invariant];
    if (!ok && !quiet && failed[invariant] <= 5)
        std::printf("FAILED B%d: %s (%.2f)\n", invariant, what, a);
}

struct Dice
{
    std::mt19937 engine;
    int Of(int n) { return static_cast<int>(engine() % static_cast<unsigned>(n)); }
};

struct Creature
{
    std::uint64_t id = 0;
    Spot at;
    int needs = 1;  // calls until the answer; more than the rule allows: it runs out of time
    NoPull truth = NoPull::None;
    bool moves = false;
    bool holds = true;  // the plan's places still keep their distances
    int calls = 0;      // of the plan under way
    // As the test knows it
    bool answered = false;
    std::uint32_t answeredMs = 0;
    NoPull said = NoPull::Unknown;
    Spot saidAt;
};

// One bot's minute. The clock begins shortly before it wraps
struct World
{
    std::vector<Creature> creatures;
    Budget budget;
    Dice& dice;
    std::uint32_t now = 0xFFFFFFFFu - 20000;
    std::uint32_t lastCall = 0;
    bool called = false;
    bool wayAsked = false;
    long calls = 0;

    explicit World(Dice& d) : dice(d)
    {
        int const count = 1 + dice.Of(6);
        for (int i = 0; i < count; ++i)
        {
            Creature one;
            one.id = 10 + static_cast<std::uint64_t>(i);
            one.at = {static_cast<float>(dice.Of(80)), static_cast<float>(dice.Of(80)), 0.0f};
            one.needs = 1 + dice.Of(5);
            one.truth = dice.Of(2) ? NoPull::None : NoPull::Joins;
            one.moves = one.truth != NoPull::None && dice.Of(2);
            creatures.push_back(one);
        }
    }

    // What is known of it, against what the test knows
    Said Look(Creature& one)
    {
        Said const said = Read(budget, one.id, one.at, now, [&one](Kept const&) { return one.holds; });
        std::uint32_t const age = now - one.answeredMs;
        bool const plan = one.answered && one.said == NoPull::None && Yards(one.saidAt, one.at) <= 3.0f && one.holds;
        bool const refused = one.answered && one.said != NoPull::None && age < (one.moves ? 2000u : 10000u);
        if (budget.openId == one.id)
            Check(2, said == Said::Open, "the plan under way is not told");
        else
        {
            Check(2, (said == Said::Found) == plan,
                  plan ? "a plan is forgotten" : "a plan that no longer holds is told");
            Check(2, (said == Said::Refused) == refused,
                  refused ? "a refusal is forgotten" : "a refusal is told too long", static_cast<float>(age));
        }
        return said;
    }

    void Ask(Creature& one)
    {
        if (!MayCall(budget, one.id, now))
            return;
        ++calls;
        Check(1, !called || now - lastCall >= 500, "two calls in half a second", static_cast<float>(now - lastCall));
        Check(1, !wayAsked, "a call in the step of a way question");
        Check(1, !budget.openId || budget.openId == one.id, "a call while another plan is open");
        bool const moved = budget.openId == one.id && Yards(budget.openAt, one.at) > 3.0f;
        bool const begins = budget.openId != one.id;
        PullRules::Tried& tried = Call(budget, one.id, one.at, now);
        Check(2, (!begins && !moved) || (!tried.sectors && !tried.ways && !tried.calls),
              "what was tried for another place goes along");
        lastCall = now;
        called = true;
        if (begins || moved)
            one.calls = 0;
        ++one.calls;
        PullRules::Plan plan;
        plan.why = one.calls >= one.needs ? one.truth : NoPull::NotYet;
        plan.wait = one.moves;
        if (plan.why == NoPull::NotYet)
        {
            tried.sectors |= 1u;
            ++tried.calls;
            tried.why = NoPull::Way;
            tried.wait = one.moves;
        }
        else
            Note(one, plan.why);
        Answered(budget, plan, now);
    }

    void Note(Creature& one, NoPull why)
    {
        one.answered = true;
        one.answeredMs = now;
        one.said = why;
        one.saidAt = budget.openAt;
    }

    void Run()
    {
        std::uint32_t openMs = 0;
        std::uint64_t open = 0;
        std::uint32_t wayIn = 0;
        std::uint32_t lookIn = 0;
        std::uint32_t standMs = 0;
        // A bot whose map stood still for a while gets its calls late
        int const slow = dice.Of(4) ? 1 : 8;
        for (std::uint32_t passes = 0; passes < WORLD_MS; passes += UPDATE_MS, now += UPDATE_MS)
        {
            wayAsked = false;
            std::uint64_t const before = budget.openId;
            if (Expire(budget, now))
                for (Creature& one : creatures)
                    if (one.id == before)
                        Note(one, NoPull::Way);
            for (Creature& one : creatures)
            {
                if (!dice.Of(60))
                    one.at.x += static_cast<float>(1 + dice.Of(6));
                if (!dice.Of(80))
                    one.holds = !one.holds;
            }
            bool const stands = Stands(budget, now);
            if (budget.openId)
            {
                Check(3, stands, "the bot walks on while its plan is open");
                if (!dice.Of(slow))
                    for (Creature& one : creatures)
                        if (one.id == budget.openId)
                        {
                            Ask(one);
                            break;
                        }
            }
            else
                Check(3, !stands, "the bot stands without a plan");
            standMs = stands ? standMs + UPDATE_MS : 0;
            Check(3, standMs <= 3000, "the bot stands too long for one plan", static_cast<float>(standMs));

            // The walk, which asks nothing while the bot stands
            if (!stands)
            {
                wayAsked = !wayIn;
                wayIn = wayIn ? wayIn - UPDATE_MS : 2000;
                if (wayAsked)
                    NoteWay(budget, now);
                std::vector<Wish> wishes;
                for (Creature& one : creatures)
                    if (Look(one) == Said::Unasked)
                        wishes.push_back({one.id, Yards(one.at, {})});
                std::uint64_t const next = Next(wishes);
                Check(1, (next != 0) == !wishes.empty(), "nobody gets the call");
                for (Creature& one : creatures)
                    if (one.id == next)
                    {
                        for (Wish const& wish : wishes)
                            Check(1, wish.yards >= Yards(one.at, {}), "a farther one gets the call");
                        Ask(one);
                    }
            }
            // An order's look asks of everyone, whatever the walk does in this step
            lookIn = lookIn ? lookIn - UPDATE_MS : 2000;
            if (!lookIn)
                for (Creature& one : creatures)
                    if (Look(one) == Said::Unasked)
                        Ask(one);
            if (budget.openId != open)
            {
                open = budget.openId;
                openMs = now;
            }
            Check(3, !open || now - openMs <= 3000, "a plan stays open", static_cast<float>(now - openMs));
        }
        // Nobody asks any more: what is open ends, then all of it may go
        for (int i = 0; i < 30; ++i, now += UPDATE_MS)
            Expire(budget, now);
        Check(2, budget.openId == 0, "a plan stays open for ever");
        now = budget.calledMs + 9900;
        Check(2, !calls || !Idle(budget, now), "the floor goes too soon");
        now += UPDATE_MS;
        Check(2, budget.openId || Idle(budget, now), "the floor is kept");
    }
};

void Named()
{
    // More answers than there is room for: the oldest goes
    Budget budget;
    for (std::uint64_t id = 1; id <= KEPT_MAX + 1; ++id)
    {
        std::uint32_t const now = static_cast<std::uint32_t>(id) * 500;
        if (!MayCall(budget, id, now))
            break;
        Call(budget, id, {}, now);
        PullRules::Plan plan;
        plan.why = NoPull::None;
        plan.open = {1.0f, 2.0f, 3.0f};
        plan.stand = {4.0f, 5.0f, 6.0f};
        Answered(budget, plan, now);
    }
    auto const holds = [](Kept const&) { return true; };
    Kept const* kept = nullptr;
    Check(2,
          budget.keptCount == KEPT_MAX && Read(budget, KEPT_MAX + 1, {}, 0, holds, &kept) == Said::Found &&
              kept->open.y == 2.0f && kept->stand.z == 6.0f,
          "the newest answer is not kept with its places");
    Check(2, Read(budget, 1, {}, 0, holds) == Said::Unasked && Read(budget, 2, {}, 0, holds) == Said::Found,
          "another than the oldest answer goes");
    Drop(budget);
    Check(1, MayCall(Budget{}, 1, 0), "the first call has to wait");

    // A pull that ended without a fight
    Budget tried;
    std::uint32_t const at = 0xFFFFFFF0u;
    Call(tried, 5, {}, at);
    Fail(tried, 5, {}, at);
    Check(2, Read(tried, 5, {}, at + 59900, holds) == Said::Refused, "a failed pull is tried again too soon");
    Check(2, Read(tried, 5, {}, at + 60000, holds) == Said::Unasked, "a failed pull is refused for ever");
    Check(2, Idle(tried, at + 10000) && !Forgets(tried, at + 59900) && Forgets(tried, at + 60000),
          "a failed pull is forgotten with the floor");
}

void All(int worlds, std::uint32_t seed)
{
    Named();
    long calls = 0;
    for (int w = 0; w < worlds; ++w)
    {
        Dice dice{std::mt19937(seed + static_cast<std::uint32_t>(w))};
        World world(dice);
        world.Run();
        calls += world.calls;
    }
    if (!quiet)
        std::printf("%d minutes: %ld calls\n", worlds, calls);
}

struct MutantRow
{
    Mutant mutant;
    int invariant;
    char const* rule;
};

constexpr MutantRow MUTANTS[] = {
    {Mutant::CallsAtOnce, 1, "two calls in one half-second"},
    {Mutant::CallsBesideTheWay, 1, "a call in the step of a way question"},
    {Mutant::OthersWhileOpen, 1, "another creature's call while a plan is open"},
    {Mutant::FarthestFirst, 1, "the farthest creature first"},
    {Mutant::RefusedForEver, 2, "a refusal is kept for ever"},
    {Mutant::MovingRefusedLong, 2, "a refusal for one that moves is kept as long as any"},
    {Mutant::PlanOfAnotherPlace, 2, "the plan is told though the target has gone on"},
    {Mutant::PlanNotRead, 2, "the plan's distances are not read again"},
    {Mutant::UnaskedIsRefused, 2, "nobody asked is a refusal"},
    {Mutant::TriedGoesAlong, 2, "the directions tried go along with the target"},
    {Mutant::FailedRefusedShort, 2, "a failed pull is refused no longer than any"},
    {Mutant::FailedForgotten, 2, "a failed pull is forgotten with the floor"},
    {Mutant::WalksOn, 3, "the bot walks on while its plan is open"},
    {Mutant::StandsOn, 3, "a plan without an answer has no end"},
};
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::atoi(argv[1])) : 20261225u;
    All(WORLDS, seed);
    long good = 0;
    long bad = 0;
    for (int i = 1; i <= 3; ++i)
    {
        std::printf("B%d: %ld passed, %ld failed\n", i, passed[i], failed[i]);
        good += passed[i];
        bad += failed[i] + (passed[i] == 0);
    }
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        for (int i = 1; i <= 3; ++i)
            passed[i] = failed[i] = 0;
        mutant = row.mutant;
        All(WORLDS / 4, seed);
        mutant = Mutant::None;
        bool const caught = failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by B%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught", row.invariant,
                    failed[row.invariant]);
        ++(caught ? good : bad);
    }
    std::printf("pull-budget: %ld passed, %ld failed\n", good, bad);
    return bad ? 1 : 0;
}
