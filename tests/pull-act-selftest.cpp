/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// How a found pull is carried out (src/Ai/Awareness/PullActRules.h; awareness-supervised INTERFACE.md §5): made-up
// pulls of one creature, which stands or wanders, notices the bot or not, or is shot from afar, while plans are found,
// unanswered or refused and other creatures come near or join. A1 it ends in time, A2 where the bot goes and when it
// stands, A3 when the plan is asked again, A4 the fight is where the plan has it. One wrong rule or more for each

#define PULL_ACT_MUTANTS

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "PullActRules.h"

namespace
{
using namespace PullActRules;
using PullRules::NoPull;

constexpr int WORLDS = 3000;
constexpr std::uint32_t STEP_MS = 200;
constexpr float SPEED = 7.0f;

long passed[5]{};
long failed[5]{};
long ended[7]{};
bool quiet = false;

void Check(int invariant, bool ok, char const* what, float a = 0.0f)
{
    ++(ok ? passed : failed)[invariant];
    if (!ok && !quiet && failed[invariant] <= 5)
        std::printf("FAILED A%d: %s (%.2f)\n", invariant, what, a);
}

struct Dice
{
    std::mt19937 engine;
    int Of(int n) { return static_cast<int>(engine() % static_cast<unsigned>(n)); }
};

void Towards(Spot& at, Spot const& to, float yards)
{
    float const apart = Yards(at, to);
    at = apart <= yards ? to : WayRoundRules::Between(at, to, yards / apart);
}

// The creature stands at (0, 0) at first, the bot comes from the west and draws it back there
struct World
{
    Dice& dice;
    std::uint32_t now;
    Spot bot{-45.0f, 0.0f, 0.0f};
    Spot target{};
    float reach = 18.0f;
    bool attentive = true;  // it has a circle
    bool blind = false;     // ... but does not notice the bot
    bool shoots = false;    // the bot attacks from afar
    bool closes = true;     // ... and fights hand to hand
    float runs = 1.0f;      // the creature follows after so many seconds
    int bars = 0;           // so many of its attacks the door refuses
    bool attacks = false;   // a shot is in the air
    std::uint32_t hitsAt = 0;
    std::uint32_t shotAt = 0;
    bool grips = false;  // the creature becomes its victim while it stands to shoot
    bool wanders = false;
    bool holds = true;
    bool noticed = false;
    bool others = false;
    int refuses = 0;  // of 10 questions on the way
    bool refusalMoves = false;
    int late = 0;  // calls a plan takes beyond the first
    State state;
    // What the test knows
    Spot plannedFor{};
    std::uint32_t lastAsk = 0;
    int asks = 0;
    int unanswered = 0;

    explicit World(Dice& d) : dice(d), now(0xFFFFFFFFu - static_cast<std::uint32_t>(d.Of(40000)))
    {
        attentive = dice.Of(6) != 0;
        blind = dice.Of(6) == 0;
        wanders = dice.Of(3) == 0;
        refuses = dice.Of(4) ? 0 : 1 + dice.Of(10);
        refusalMoves = dice.Of(2) == 0;
        late = dice.Of(3) ? 0 : dice.Of(4);
        shoots = dice.Of(3) == 0;
        bars = !shoots || dice.Of(4) ? 0 : dice.Of(200);
        closes = !shoots || dice.Of(2) == 0;
        runs = dice.Of(3) ? 0.0f : 4.0f;
        grips = shoots && closes && dice.Of(8) == 0;
    }

    PullRules::Plan PlanNow() const
    {
        PullRules::Plan plan;
        plan.why = NoPull::None;
        float const away = shoots ? reach + 6.0f : attentive ? reach - 1.0f : PullRules::MELEE_YARDS;
        plan.shoots = shoots;
        plan.comesSeconds = !closes ? 0.0f : shoots || runs > 0.0f ? 8.0f : 3.0f;
        plan.open = {target.x - away, target.y, 0.0f};
        plan.stand = {target.x - away - (shoots && wanders ? 0.0f : 6.0f), target.y, 0.0f};
        plan.way.points[0] = bot;
        plan.way.points[1] = {(bot.x + plan.open.x) / 2.0f, target.y + 6.0f, 0.0f};
        plan.way.points[2] = plan.open;
        plan.way.count = 3;
        return plan;
    }

    bool Ask(PullRules::Plan& plan)
    {
        Check(3, now - lastAsk >= SOON_MS, "two calls in half a second", static_cast<float>(now - lastAsk));
        lastAsk = now;
        ++asks;
        plan = PullRules::Plan{};
        if (unanswered < late)
        {
            ++unanswered;
            plan.why = NoPull::NotYet;
            return true;
        }
        unanswered = 0;
        if (dice.Of(10) < refuses)
        {
            plan.why = NoPull::Joins;
            plan.wait = refusalMoves;
            return true;
        }
        plan = PlanNow();
        plannedFor = target;
        holds = true;
        return true;
    }

    void Run()
    {
        Begin(state, 7, PlanNow(), target, now);
        plannedFor = target;
        lastAsk = now;
        std::uint32_t const began = now;
        std::uint32_t standsMs = 0;
        std::uint32_t waitedMs = 0;
        std::uint32_t showsMs = 0;
        std::uint32_t noticedMs = 0;
        std::uint32_t shootsMs = 0;
        std::uint32_t idleMs = 0;
        for (;;)
        {
            now += STEP_MS;
            // The world
            if (noticed)
            {
                if (Yards(bot, target) > 2.0f && static_cast<float>(now - noticedMs) >= runs * 1000.0f)
                    Towards(target, bot, (SPEED + 1.0f) * 0.2f);
            }
            else if (wanders && !dice.Of(15))
                target = {target.x + static_cast<float>(dice.Of(5) - 2), target.y + static_cast<float>(dice.Of(5) - 2)};
            if (!noticed && !dice.Of(150))
                holds = false;
            others = others || !dice.Of(600);
            if (!noticed && attentive && !blind && Yards(bot, target) <= reach)
            {
                noticed = true;
                noticedMs = now;
            }

            if (attacks && !noticed && now - hitsAt < 1u << 31)
            {
                noticed = true;
                noticedMs = now;
            }

            attacks = attacks && now - shotAt < 2000;

            Facts f;
            f.nowMs = now;
            f.bot = bot;
            f.target = target;
            f.noticed = noticed;
            f.shot = attacks;
            f.victim = grips && state.phase == Phase::Shoots;
            f.others = others;
            f.attentive = attentive;
            f.holds = holds;
            bool const fresh = Yards(target, plannedFor) <= MOVED_YARDS && holds;
            Phase const before = state.phase;
            Spot const stand = state.plan.stand;
            std::uint32_t const askedBefore = lastAsk;
            std::uint8_t const missedBefore = state.missed;
            Result const r = Step(state, f, [this](PullRules::Plan& plan) { return Ask(plan); });
            bool const asked = lastAsk != askedBefore;
            waitedMs += before == Phase::Waits ? STEP_MS : 0;

            float const seconds = static_cast<float>(now - began) / 1000.0f;
            float const waited = static_cast<float>(waitedMs) / 1000.0f;
            Check(1, seconds - waited <= (noticed ? 62.0f : 30.5f), "a pull without an end", seconds - waited);
            Check(1, waited <= 30.5f, "its waits together have no end", waited);
            if (seconds > 120.0f)
                return;
            Check(4, !others || r.end == End::Joined, "the pull goes on with a second enemy");
            if (r.end != End::None)
            {
                ++ended[static_cast<std::size_t>(r.end)];
                Check(1, !state.Runs(), "a pull that has ended runs");
                if (r.end == End::Fight && !(f.victim && !f.shot && before == Phase::Shoots && !noticed))
                {
                    Check(4, Yards(bot, stand) <= THERE_YARDS, "fought elsewhere", Yards(bot, stand));
                    Check(4, !closes || Yards(bot, target) <= STRIKES_YARDS, "a melee bot fights one that is not there",
                          Yards(bot, target));
                }
                if (r.end == End::Left)
                    Check(3, asked || waited >= 30.0f || missedBefore + 1 == PLACES_TRIED, "left without an answer");
                if (r.end == End::Late)
                    Check(1, seconds - waited >= 29.9f, "its waits use up its time", seconds - waited);
                return;
            }
            float const goes = Yards(bot, r.aim);
            if (noticed)
            {
                Check(2, Yards(r.aim, stand) < 0.01f, "a noticed bot goes elsewhere than back");
                Check(4, now - noticedMs <= 15000, "the way back takes too long");
            }
            else
            {
                Check(2, fresh || asked || goes < 0.01f, "the bot walks on though its plan no longer holds", goes);
                Check(3, !fresh || state.phase != Phase::Approach || now - lastAsk <= AGAIN_MS + STEP_MS,
                      "a plan is not asked again", static_cast<float>(now - lastAsk));
                std::uint32_t const stoodMs = standsMs;
                standsMs = state.phase != Phase::Shoots && (goes < 0.01f || state.phase == Phase::Noticed)
                               ? standsMs + STEP_MS
                               : 0;
                Check(2, standsMs <= WAIT_MS + 3500, "the bot stands too long", static_cast<float>(standsMs));
                // With a plan that has gone stale it stands until that is answered
                showsMs = state.phase == Phase::Noticed ? showsMs + STEP_MS : 0;
                Check(2, showsMs <= NOTICE_MS + 3000, "the bot goes no nearer", static_cast<float>(showsMs));
                Check(2, !r.strikes || shoots || Yards(bot, target) <= 5.0f, "attacked from afar");
                Check(2, !r.strikes || !shoots || Yards(bot, state.plan.open) <= THERE_YARDS + 0.01f,
                      "shot from another place than the plan's", Yards(bot, state.plan.open));
                Check(2, !r.strikes || !shoots || goes < 0.01f, "a shooter walks while it shoots", goes);
                Check(2, !shoots || Yards(r.aim, target) > reach || goes < 0.01f, "a shooter goes into the circle",
                      Yards(r.aim, target));
                bool const placed = shoots && fresh && !asked && Yards(bot, state.plan.open) <= THERE_YARDS;
                idleMs = placed && state.phase != Phase::Waits && !r.strikes && !attacks ? idleMs + STEP_MS : 0;
                Check(2, !f.victim || f.shot || before != Phase::Shoots,
                      "a pull goes on with the creature as the victim");
                Check(2, idleMs <= NOTICE_MS / 2, "a shooter at its place does not attack", static_cast<float>(idleMs));
                shootsMs = r.strikes && !asked ? shootsMs + STEP_MS : 0;
                Check(3, !shoots || shootsMs <= NOTICE_MS + SOON_MS, "an attack the door refuses asks no new plan",
                      static_cast<float>(shootsMs));
                Check(2, !(before == Phase::Noticed && state.phase == Phase::Nearer) || !attentive || stoodMs >= 2800,
                      "the bot does not wait to be noticed", static_cast<float>(stoodMs));
            }
            Towards(bot, r.aim, SPEED * 0.2f);
            if (r.strikes && shoots && !noticed && !attacks)
            {
                attacks = bars-- <= 0;
                shotAt = now;
                hitsAt = now + 1000 + static_cast<std::uint32_t>(dice.Of(900));
            }
            else if (r.strikes && !shoots && !noticed)
            {
                noticed = true;
                noticedMs = now;
            }
        }
    }
};

void Named()
{
    PullRules::Plan plan;
    plan.why = NoPull::None;
    plan.open = {-17.0f, 0.0f, 0.0f};
    plan.stand = {-23.0f, 0.0f, 0.0f};
    plan.way.points[1] = plan.open;
    plan.way.count = 2;
    auto const none = [](PullRules::Plan&) { return false; };
    auto const with = [&](auto change)
    {
        State state;
        Begin(state, 7, plan, {}, 1000);
        Facts f;
        f.nowMs = 1200;
        f.bot = {-40.0f, 0.0f, 0.0f};
        change(f);
        return Step(state, f, none).end;
    };
    Check(1, with([](Facts& f) { f.canAct = false; }) == End::Stopped, "a bot that flees goes on");
    Check(1, with([](Facts& f) { f.gone = true; }) == End::Gone, "a dead creature is pulled");
    Check(1, with([](Facts& f) { f.nowMs = 32000; }) == End::Late, "a pull that takes too long goes on");
    Check(1, with([](Facts&) {}) == End::None, "a pull ends at its first step");
    // 20 s of waiting lie behind it
    auto const waited = [&](std::uint32_t now, bool waits)
    {
        State state;
        Begin(state, 7, plan, {}, 1000);
        state.waitedMs = 20000;
        if (waits)
        {
            state.phase = Phase::Waits;
            state.waitsMs = now - 11000;
        }
        Facts f;
        f.nowMs = now;
        f.bot = {-40.0f, 0.0f, 0.0f};
        return Step(state, f, none).end;
    };
    Check(1, waited(40000, false) == End::None, "its waits use up its time");
    Check(1, waited(52000, false) == End::Late, "a pull that waited has no end");
    Check(1, waited(40000, true) == End::Left, "its waits together have no end");
    Check(1, Failed(End::Late) && Failed(End::Left) && Failed(End::Gone) && !Failed(End::Fight) && !Failed(End::Joined),
          "what counts as a failed pull");

    // The end of a way to the rim of the sight is no notice point, and the plan is due at once (AV.59)
    {
        PullRules::Plan rim = plan;
        rim.outOfSight = true;
        rim.way.points[1] = {-38.0f, 0.0f, 0.0f};
        State state;
        Begin(state, 7, rim, {}, 1000);
        Facts f;
        f.nowMs = 1000 + SOON_MS;
        f.bot = rim.way.points[1];
        bool asked = false;
        Result const r = Step(state, f,
                              [&](PullRules::Plan&)
                              {
                                  asked = true;
                                  return false;
                              });
        Check(2, state.phase == Phase::Approach && !r.strikes && Yards(r.aim, f.bot) < 0.01f,
              "the rim of the sight is taken for the notice point");
        Check(3, asked, "at the rim the plan is not asked at once");
    }
    // A pull without a way whose first question is refused has tried nothing; one that had a way has
    for (bool const hadWay : {false, true})
    {
        PullRules::Plan begun = plan;
        if (!hadWay)
            begun.way.count = 0;
        State state;
        Begin(state, 7, begun, {}, 1000);
        State const before = state;
        Facts f;
        f.nowMs = 1000 + AGAIN_MS;
        f.bot = {-40.0f, 0.0f, 0.0f};
        End const end = Step(state, f,
                             [](PullRules::Plan& answer)
                             {
                                 answer.why = NoPull::Joins;
                                 return true;
                             })
                            .end;
        Check(1, end == End::Left && Failed(before, end, f.nowMs) == hadWay, "a refused first question counts wrongly");
    }
    // One without a way that waited its 30 s out has tried (AV.59)
    {
        PullRules::Plan none = plan;
        none.way.count = 0;
        State state;
        Begin(state, 7, none, {}, 1000);
        state.waitedMs = 20000;
        state.phase = Phase::Waits;
        state.waitsMs = 30000;
        State const before = state;
        Facts f;
        f.nowMs = 41000;
        f.bot = {-40.0f, 0.0f, 0.0f};
        End const end = Step(state, f, [](PullRules::Plan&) { return false; }).end;
        Check(1, end == End::Left && Failed(before, end, f.nowMs), "a wait in vain refuses nothing");
    }
}

// A pull without a shot ends: a second place is asked once, and a victim without a shot is the fight's
void NoShot()
{
    PullRules::Plan first;
    first.why = NoPull::None;
    first.shoots = true;
    first.comesSeconds = 8.0f;
    first.open = {-24.0f, 0.0f, 0.0f};
    first.stand = {-30.0f, 0.0f, 0.0f};
    first.way.points[1] = first.open;
    first.way.count = 2;
    PullRules::Plan second = first;
    second.open = {-19.0f, 0.0f, 0.0f};
    second.way.points[1] = second.open;

    State state;
    Begin(state, 7, first, {}, 1000);
    Facts f;
    f.bot = first.open;
    End end = End::None;
    int places = 0;
    State before;
    for (f.nowMs = 1000; f.nowMs < 1000 + PULL_MS && end == End::None; f.nowMs += STEP_MS)
    {
        before = state;
        end = Step(state, f,
                   [&](PullRules::Plan& plan)
                   {
                       plan = places++ % 2 ? first : second;
                       return true;
                   })
                  .end;
        f.bot = state.Runs() ? state.plan.open : f.bot;
    }
    Check(3, end == End::Left && Failed(before, end, f.nowMs) && places == 1, "two places without a shot go on",
          static_cast<float>(places));
    Check(3, NearerShot(28.5f, 8.0f, 24.0f) == 19.0f && NearerShot(28.5f, 8.0f, 10.0f) == 8.0f,
          "the second place is no nearer");

    for (bool const inAir : {false, true})
    {
        State shooting;
        Begin(shooting, 7, first, {}, 1000);
        Facts at;
        at.nowMs = 1200;
        at.bot = first.open;
        at.victim = true;
        at.shot = inAir;
        // The first step arrives, the next judges
        Step(shooting, at, [](PullRules::Plan&) { return false; });
        at.nowMs += STEP_MS;
        End const ended = Step(shooting, at, [](PullRules::Plan&) { return false; }).end;
        Check(2, ended == (inAir ? End::None : End::Fight), "a victim without a shot is not the fight's");
    }
    // A bot that attacks from afar by its role has the creature as its victim between its casts
    {
        PullRules::Plan afar = first;
        afar.comesSeconds = 0.0f;
        State shooting;
        Begin(shooting, 7, afar, {}, 1000);
        Facts at;
        at.nowMs = 1200;
        at.bot = first.open;
        at.victim = true;
        Step(shooting, at, [](PullRules::Plan&) { return false; });
        at.nowMs += STEP_MS;
        Check(2, Step(shooting, at, [](PullRules::Plan&) { return false; }).end == End::None,
              "a caster's pull is ended by its own attack");
    }
}

void All(int worlds, std::uint32_t seed)
{
    Named();
    NoShot();
    for (int w = 0; w < worlds; ++w)
    {
        Dice dice{std::mt19937(seed + static_cast<std::uint32_t>(w))};
        World world(dice);
        world.Run();
    }
}

struct MutantRow
{
    Mutant mutant;
    int invariant;
    char const* rule;
};

constexpr MutantRow MUTANTS[] = {
    {Mutant::NoEnd, 1, "a pull has no end"},
    {Mutant::WalksOnOldPlan, 2, "the bot walks on though its plan no longer holds"},
    {Mutant::StaysNoticed, 2, "a noticed bot stays where it is"},
    {Mutant::NeverNearer, 2, "a bot that nobody notices goes no nearer"},
    {Mutant::WaitsForEver, 1, "the wait for a gap has no end"},
    {Mutant::EachWaitItsOwn, 1, "each wait has its own 30 s"},
    {Mutant::WaitsUseUpTheTime, 1, "the waits use up the pull's time"},
    {Mutant::NeverAskedAgain, 3, "the plan is not asked again"},
    {Mutant::AsksAtOnce, 3, "the plan is asked at every step"},
    {Mutant::OthersIgnored, 4, "a second enemy does not end the pull"},
    {Mutant::FightsOnTheWay, 4, "the bot fights where it was noticed"},
    {Mutant::ShooterWaits, 2, "a shooter waits to be noticed"},
    {Mutant::ShooterGoesNearer, 2, "a shooter goes up to the creature"},
    {Mutant::ShootsForEver, 3, "a shot the door refuses is tried for ever"},
    {Mutant::ShooterClosesUp, 2, "a shooter takes its last step while it shoots"},
    {Mutant::NotAwaited, 4, "the creature is not waited for at the stand point"},
    {Mutant::RimIsNotice, 2, "the rim of the sight is the notice point"},
    {Mutant::RefusedIsFailed, 1, "a pull refused before its first step is failed"},
    {Mutant::WaitedIsUntried, 1, "a pull without a way that waited in vain is not failed"},
    {Mutant::MissNotKept, 3, "the count of places without a shot is not kept"},
    {Mutant::VictimWaits, 2, "a pull waits on with the creature as the victim"},
};
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::atoi(argv[1])) : 20261225u;
    All(WORLDS, seed);
    long good = 0;
    long bad = 0;
    for (int i = 1; i <= 4; ++i)
    {
        std::printf("A%d: %ld passed, %ld failed\n", i, passed[i], failed[i]);
        good += passed[i];
        bad += failed[i] + (passed[i] == 0);
    }
    for (End const end : {End::Fight, End::Joined, End::Left, End::Late})
    {
        std::printf("ended %s: %ld\n", Word(end), ended[static_cast<std::size_t>(end)]);
        bad += ended[static_cast<std::size_t>(end)] == 0;
    }
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        for (int i = 1; i <= 4; ++i)
            passed[i] = failed[i] = 0;
        mutant = row.mutant;
        All(WORLDS / 4, seed);
        mutant = Mutant::None;
        bool const caught = failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by A%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught", row.invariant,
                    failed[row.invariant]);
        ++(caught ? good : bad);
    }
    std::printf("pull-act: %ld passed, %ld failed\n", good, bad);
    return bad ? 1 : 0;
}
