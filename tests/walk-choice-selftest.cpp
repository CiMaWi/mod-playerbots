/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The walk's choice (src/Ai/Steering/WalkChoiceRules.h; awareness-supervised INTERFACE.md §2): the invariants C1 to C7
// over made-up walks with the real way round, among creatures that stand, wander, or close every gap, and over ways
// told by hand; one wrong rule or more for each. C8: the layer (SteeringRules::Decide) walks the way that was found,
// past a creature at another height and with a pet out (§3, 2b; AV.35). C9: running past (§4, P1 to P3; AV.42 to
// AV.44, AV.46): when it begins and ends, and the flight's rows walked by the layer. K1 to K7: players on the way (§9).

#define WALK_CHOICE_RULES_MUTANTS
#define WAY_ROUND_RULES_MUTANTS
#define WAY_CIRCLE_RULES_MUTANTS
#define AWARENESS_FLIGHT_MUTANTS
#define STEERING_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <new>
#include <queue>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include "AwarenessRules.h"
#include "LastOrderRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"
#include "ThreatWalkRules.h"
#include "WalkChoiceRules.h"
#include "WayCircleRules.h"
#include "WayRouteRules.h"

namespace
{
std::size_t allocations = 0;
}

void* operator new(std::size_t size)
{
    ++allocations;
    if (void* memory = std::malloc(size ? size : 1))
        return memory;
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept { std::free(memory); }

void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace
{
using namespace WalkChoiceRules;
using WayRoundRules::Between;
using WayRoundRules::Circle;
using WayRoundRules::Entry;
using WayRoundRules::NO_WAY;
using WayRoundRules::Result;
using WayRoundRules::Spot;
using WayRoundRules::Yards;

std::uint32_t seed = 20261223;  // another as argument: the made-up walks alone, without the wrong rules
constexpr int WORLDS = 60;      // of each kind
constexpr int INVARIANTS = 9;
constexpr int K1 = INVARIANTS + 1;  // the players', counted after the walk's own
constexpr int K2 = K1 + 1;
constexpr int K3 = K1 + 2;
constexpr int K4 = K1 + 3;
constexpr int K5 = K1 + 4;
constexpr int K6 = K1 + 5;
constexpr int K7 = K1 + 6;
constexpr float SPEED = 7.0f;
constexpr std::uint32_t TICK_MS = 100;
constexpr float THERE_YARDS = 1.5f;

struct Tally
{
    std::array<long, K7 + 1> passed{};
    std::array<long, K7 + 1> failed{};
};

Tally tally;
bool quiet = false;
char const* place = "";
int world = 0;

char LetterOf(int invariant) { return invariant < K1 ? 'C' : 'K'; }
int NumberOf(int invariant) { return invariant < K1 ? invariant : invariant - INVARIANTS; }

void Check(int invariant, bool ok, char const* what, float a = 0.0f, float b = 0.0f)
{
    ++(ok ? tally.passed : tally.failed)[invariant];
    if (!ok && !quiet && tally.failed[invariant] <= 5)
        std::printf("FAILED %c%d %s %d: %s (%.2f, %.2f)\n", LetterOf(invariant), NumberOf(invariant), place, world,
                    what, a, b);
}

struct Dice
{
    std::mt19937 engine;

    float In(float low, float high) { return low + (high - low) * static_cast<float>(engine() % 100001) / 100000.0f; }
    int Of(int n) { return static_cast<int>(engine() % static_cast<unsigned>(n)); }
};

bool Found(WayRoundRules::Answer const& answer)
{
    return answer.result == Result::Clear || answer.result == Result::Round;
}

bool Same(WalkOut const& a, WalkOut const& b)
{
    return a.answer == b.answer && a.why == b.why && a.creature == b.creature && a.cost == b.cost &&
           a.struck == b.struck && Yards(a.aim, b.aim) == 0.0f;
}

// What the checks know of a walk, kept apart from the rule's own clocks
struct Witness
{
    int cutShort = 0;
    bool round = false;  // the last answer, looks cut short aside, was a way round
    std::uint32_t standAllMs = 0;
};

// One answer against the table of §2, from what the search said
void CheckTable(WalkIn const& in, WalkState const& state, WalkOut const& out, WayRoundRules::Answer const& said,
                WalkState const& before, int searches, Witness& witness)
{
    Check(1, searches == (out.asked ? 1 : 0), "not one search for one answer", static_cast<float>(searches));
    if (!out.asked)
        return;
    bool const unsure = said.result == Result::Bounds || (witness.round && !Found(said) && !(said.shuts & in.players));
    witness.cutShort = unsure ? witness.cutShort + 1 : 0;
    bool const cutShort = witness.cutShort > 0 && witness.cutShort < 4;
    if (out.kept)
    {
        Check(1,
              (out.answer == Answer::Round || out.answer == Answer::Fight) && out.answer == before.answer &&
                  out.why == before.why && out.creature == before.creature && Found(before.found) && !Found(said),
              "a kept way that was not walked", static_cast<float>(out.answer), static_cast<float>(before.answer));
        Check(1, !(before.struck & Bit(out.answer)), "a struck way is kept");
        Check(4, cutShort, "a way kept beyond three looks", static_cast<float>(witness.cutShort));
        Check(2, state.triedMs >= before.triedMs && state.leastCost == before.leastCost, "a kept way is progress");
        return;
    }
    if (out.why != Why::CutShort)
        witness.round = out.answer == Answer::Round;
    // A strike falls with the question that shows the bot got on, and counts from the look after it is made
    std::uint8_t const struck = before.struck & state.struck;
    bool mover = false;
    for (std::size_t c = 0; c < in.way.circleCount; ++c)
        mover = mover || (said.shuts & in.moves & (1u << c));
    bool const waitedOut = witness.standAllMs >= WAIT_ALL_MS;

    bool named = false;
    for (std::size_t c = 0; c < in.way.circleCount; ++c)
        named = named || in.way.circles[c].id == out.creature;
    switch (out.answer)
    {
        case Answer::Nothing:
            Check(4, !Found(said) && !said.shuts && !cutShort && !in.unit, "the route is walked though it is shut");
            Check(2, !(struck & (Bit(Answer::Nothing) | Bit(Answer::Round) | Bit(Answer::Fight))),
                  "a route tried in vain is walked again", static_cast<float>(struck));
            break;
        case Answer::Round:
            Check(1, Found(said) && out.why == Why::Free && !out.creature && out.cost < NO_WAY,
                  "round without its way");
            Check(1, !(struck & Bit(Answer::Round)), "a struck round");
            break;
        case Answer::Fight:
            Check(1, out.why == Why::Enters && named && (out.cost < NO_WAY) == Found(said),
                  "a fight without its creature");
            Check(4, Found(said) || !cutShort, "a fight on the route while a search cut short may find a way");
            break;
        case Answer::Wait:
            Check(1, (out.why == Why::CutShort) != (out.why == Why::Moves && named), "a wait without its reason");
            Check(3, cutShort || mover, "a wait and nothing that shuts the way moves");
            Check(3, cutShort || !Found(said) || in.unit, "a wait beside a struck way");
            Check(3, cutShort || !waitedOut, "a wait beyond its time", static_cast<float>(witness.standAllMs));
            break;
        case Answer::RunPast:
            Check(5, !Found(said) || (struck & Bit(Answer::Round)), "a run past a way");
            Check(5, !cutShort && (!mover || waitedOut || (Found(said) && !in.unit)), "a run past before the wait",
                  static_cast<float>(witness.standAllMs));
            break;
        case Answer::GiveUp:
            Check(4, !Found(said) || (struck & Bit(Answer::Round)), "given up while there is a way");
            Check(4, !cutShort, "given up on a search cut short", static_cast<float>(witness.cutShort));
            Check(4, !mover || waitedOut || (Found(said) && !in.unit), "given up while a wait could open a way");
            Check(4, out.noPast != NoPast::None && out.noPast != NoPast::Unasked, "given up while a run past holds");
            Check(4, out.why != Why::StaysPut || said.shuts || struck || out.noPast != NoPast::Clear,
                  "given up though nothing shuts the route");
            break;
        case Answer::WalkOn:
            Check(4, false, "walks on outside an instance");
            break;
    }
}

// ---- Ways told by hand

struct Told
{
    Result result = Result::Round;
    float cost = 100.0f;
    std::uint32_t shuts = 0;
    NoPast past = NoPast::Off;
    std::uint64_t passes = 0;  // the creature and the way last asked about
    WayRoundRules::Way passed;
    int searches = 0;
    int fightsSeen = 0;   // the circles marked as a fight at the last search
    bool through = true;  // the way leads straight on, into the circle ahead when that may be fought
    bool shutWhenStruck = true;
    float dodgeYards = 50.0f;  // how far to the side a way round goes
    float ground = NO_WAY;     // the ground goes no farther than this
    bool kept = false;         // the way is the one kept

    WayRoundRules::Answer Way(WayRoundRules::Input const& in, WayRoundRules::Walk&)
    {
        ++searches;
        fightsSeen = 0;
        for (std::size_t c = 0; c < in.circleCount; ++c)
            fightsSeen += in.circles[c].entry == Entry::Fight;
        WayRoundRules::Answer answer;
        answer.result = result;
        answer.shuts = shuts;
        if (through && !fightsSeen && shutWhenStruck)
        {
            answer.result = Result::None;
            answer.shuts = 1;
        }
        if (!Found(answer))
            return answer;
        answer.cost = cost;
        answer.kept = kept;
        answer.way.points[0] = in.bot;
        answer.way.points[1] = through ? in.goal : Spot{in.bot.x, in.bot.y + dodgeYards, 0.0f};
        answer.way.points[2] = in.goal;
        answer.way.count = through ? 2 : 3;
        return answer;
    }

    float Ground(Spot const& a, Spot const& b) const { return std::min(Yards(a, b), ground); }

    NoPast RunPast(std::uint64_t creature, WayRoundRules::Way const& way)
    {
        passes = creature;
        passed = way;
        return past;
    }

    std::uint32_t JudgeAll() const { return 0; }
};

// A walk of 100 yd with one creature 30 yd ahead, stepped by hand
struct Hand
{
    Told told;
    WalkState state;
    WalkIn in;
    WalkOut out;
    std::array<Spot, 2> route{Spot{}, Spot{100.0f, 0.0f, 0.0f}};
    Circle circle;

    explicit Hand(Entry entry, bool through)
    {
        circle.id = 7;
        circle.at = {30.0f, 0.0f, 0.0f};
        circle.radius = 15.0f;
        circle.entry = entry;
        circle.fightSeconds = 12.0f;
        told.through = through;
        in.nowMs = 0xFFFFF000u;  // the clock wraps on the way
        in.way.speed = SPEED;
        in.way.goal = route[1];
        in.way.route = route.data();
        in.way.routeCount = route.size();
        in.way.circles = &circle;
        in.way.circleCount = 1;
    }

    WalkOut const& Step(std::uint32_t passed = TICK_MS)
    {
        in.nowMs += passed;
        in.way.bot = route[0];
        out = WalkChoiceRules::Step(state, in, told);
        return out;
    }

    void Goes(std::uint32_t ms)
    {
        for (; ms; ms -= TICK_MS)
            Step();
    }

    // Steps until so many looks in a row were cut short; returns how long
    std::uint32_t UntilCut(int looks)
    {
        std::uint32_t passed = 0;
        for (; out.cutShort != looks && passed < 10000; passed += TICK_MS)
            Step();
        return passed;
    }

    void Closes() { circle.at = {10.0f, 14.0f, 0.0f}; }  // onto the way round and the route

    // Steps while the answer stays, at most `most` ms; returns how long
    std::uint32_t While(Answer answer, std::uint32_t most = 120000)
    {
        std::uint32_t passed = 0;
        while (out.answer == answer && passed < most)
        {
            Step();
            passed += TICK_MS;
        }
        return passed;
    }
};

// A follower behind one creature: its end jumps 4 yd at every look
void Follows()
{
    Hand hand(Entry::Shut, false);
    hand.in.unit = 5;
    hand.Step();
    hand.in.hidden = 1;
    std::uint32_t passed = 0;
    bool known = true;
    while (hand.out.answer != Answer::GiveUp && passed < 60000)
    {
        if (passed % WATCH_MS == 0)
            hand.in.way.goal.y = hand.route[1].y = hand.route[1].y > 0.0f ? 0.0f : 4.0f;
        hand.Step();
        passed += TICK_MS;
        known = known && hand.state.knownCount == 1;
    }
    Check(2, hand.out.answer == Answer::GiveUp && passed <= PROGRESS_MS + 2 * WayRoundRules::ASK_MS,
          "a follower's walk does not end", static_cast<float>(passed));
    Check(7, known, "a follower forgets the creature it saw");
    Check(1, hand.told.searches <= static_cast<int>(passed / 1000), "a follower asks at every look",
          static_cast<float>(hand.told.searches));
    hand.in.unit = 6;
    hand.Step();
    Check(2, !hand.state.knownCount && !hand.state.struck && hand.state.triedMs <= TICK_MS,
          "another unit's walk begins with the last one's clocks", static_cast<float>(hand.state.triedMs));
}

// A follower with a shut creature every `gap` yd beside its straight line and always a way round of the straight way's
// length, save while `closed`: there the creatures shut the line and move
struct Train
{
    float gap = 40.0f;
    bool closed = false;
    int giveUps = 0;
    std::uint32_t firstMs = 0;
    Why why = Why::Clear;

    // `at(ms, bot, unit)` tells the two places on the line
    template <class At>
    void Run(std::uint32_t lastMs, At&& at)
    {
        Told told;
        told.through = false;
        WalkState state;
        WalkIn in;
        in.unit = 5;
        in.way.speed = SPEED;
        std::array<Circle, 4> circles;
        std::array<Spot, 2> route;
        bool given = false;
        for (std::uint32_t ms = 0; ms < lastMs; ms += TICK_MS)
        {
            at(ms, route[0].x, route[1].x);
            float const first = (std::floor(route[0].x / gap) - 1.0f) * gap;
            for (std::size_t i = 0; i < circles.size(); ++i)
            {
                circles[i].at = {first + static_cast<float>(i) * gap, 3.0f, 0.0f};
                circles[i].id = static_cast<std::uint64_t>(100000.0f + circles[i].at.x);
                circles[i].radius = 12.0f;
                circles[i].entry = Entry::Shut;
            }
            told.result = closed ? Result::None : Result::Round;
            told.shuts = closed ? 0xFu : 0u;
            told.cost = Yards(route[0], route[1]) + 5.0f;
            in.moves = told.shuts;
            in.nowMs = ms + 1;
            in.way.bot = route[0];
            in.way.goal = route[1];
            in.way.route = route.data();
            in.way.routeCount = route.size();
            in.way.circles = circles.data();
            in.way.circleCount = circles.size();
            WalkOut const out = WalkChoiceRules::Step(state, in, told);
            bool const gives = out.answer == Answer::GiveUp;
            if (gives && !given && !giveUps++)
            {
                firstMs = ms;
                why = out.why;
            }
            given = gives;
        }
    }
};

// The unit's own way counts as progress (AV.31)
void FollowsOn()
{
    auto const behind = [](float speed)
    {
        return [speed](std::uint32_t ms, float& bot, float& unit)
        {
            bot = speed * static_cast<float>(ms) / 1000.0f;
            unit = bot + 25.0f;
        };
    };
    struct Row
    {
        float speed;
        float gap;
    };
    for (Row const& row : {Row{7.0f, 200.0f}, Row{7.0f, 40.0f}, Row{2.5f, 40.0f}})
    {
        ++world;
        Train train;
        train.gap = row.gap;
        train.Run(200000, behind(row.speed));
        Check(4, !train.giveUps, "a follower that keeps up gives up", static_cast<float>(train.firstMs));
    }
    {
        // Each minute the way is shut for 8 s
        ++world;
        Train train;
        train.Run(400000,
                  [&train](std::uint32_t ms, float& bot, float& unit)
                  {
                      std::uint32_t const part = ms % 60000;
                      train.closed = part >= 52000;
                      bot = 7.0f * static_cast<float>(ms / 60000 * 52000 + std::min(part, 52000u)) / 1000.0f;
                      unit = bot + 25.0f;
                  });
        Check(4, !train.giveUps, "a follower's waits of a long way end its walk", static_cast<float>(train.firstMs));
    }
    auto const struck = [](char const* what, Train const& train)
    {
        Check(2, train.giveUps && train.why == Why::Struck && train.firstMs <= 30000, what,
              static_cast<float>(train.firstMs));
    };
    // One creature group at 0, the next out of sight
    ++world;
    Train inAndOut;
    inAndOut.gap = 400.0f;
    inAndOut.Run(200000,
                 [](std::uint32_t ms, float& bot, float& unit)
                 {
                     float const part = static_cast<float>(ms % 12000) / 1000.0f;
                     bot = -90.0f + 5.0f * std::min(part, 12.0f - part);
                     unit = 40.0f;
                 });
    struck("a follower that goes in and out of the source behind a unit that stands", inAndOut);
    ++world;
    Train left;
    left.Run(60000,
             [](std::uint32_t ms, float& bot, float& unit)
             {
                 bot = 20.0f;
                 unit = 45.0f + 7.0f * static_cast<float>(ms) / 1000.0f;
             });
    struck("a stuck follower whose unit walks off", left);
    ++world;
    Train stirs;
    stirs.Run(60000,
              [](std::uint32_t ms, float& bot, float& unit)
              {
                  bot = 20.0f;
                  unit = ms / 1000 % 2 ? 104.0f : 100.0f;
              });
    struck("a stuck follower whose unit stirs on the spot", stirs);
}

// A party member behind its leader in an instance, 40 yd on, with a creature on the route
struct Member : Hand
{
    explicit Member(Result result, bool moves = false) : Hand(Entry::Shut, false)
    {
        told.result = result;
        told.shuts = result == Result::Round ? 0 : 1;
        in.unit = 5;
        in.follows = in.instance = true;
        in.unitYards = 40.0f;
        in.moves = moves ? 1 : 0;
    }

    // Steps until it walks on, at most a minute; returns how long
    std::uint32_t UntilOn()
    {
        std::uint32_t passed = 0;
        for (; out.answer != Answer::WalkOn && passed < 60000; passed += TICK_MS)
            Step();
        return passed;
    }
};

// A party member in an instance does not stand for a creature its leader has passed (awareness-9 BE.1)
void WalksOnInside()
{
    constexpr std::uint32_t ASKS_MS = WayRoundRules::ASK_MS + 2 * WATCH_MS;
    auto const waits = [](char const* what, std::uint32_t passed)
    { Check(4, passed >= UNIT_WAIT_MS && passed <= UNIT_WAIT_MS + ASKS_MS, what, static_cast<float>(passed)); };
    // The three ends: no way for 10 s, a way tried in vain, the searches cut short
    ++world;
    {
        Member member(Result::None);
        waits("a member without a way does not walk on after 10 s", member.UntilOn());
        Check(1, member.out.why == Why::UnitShut, "walks on without its reason", static_cast<float>(member.out.why));
        int const asked = member.told.searches;
        member.Goes(60000);
        Check(4, member.out.answer == Answer::WalkOn && member.told.searches == asked, "asks while it walks on",
              static_cast<float>(member.told.searches - asked));
    }
    ++world;
    {
        Member member(Result::None, true);
        waits("a member behind a creature that moves does not walk on after 10 s", member.UntilOn());
    }
    ++world;
    {
        // The leader stands in the creature's circle: the route is cut at its edge
        Member member(Result::Round);
        member.circle.at = {100.0f, 0.0f, 0.0f};
        member.circle.radius = 95.0f;
        waits("a member at the edge of its leader's circle does not walk on after 10 s", member.UntilOn());
    }
    ++world;
    {
        Member member(Result::Round);
        std::uint32_t const passed = member.UntilOn();
        Check(4, member.out.why == Why::Struck && passed >= PROGRESS_MS && passed <= PROGRESS_MS + ASKS_MS,
              "a member gives up a way tried in vain", static_cast<float>(passed));
        // With its leader the way round is the first answer again, once the bot got on
        member.Goes(WayRoundRules::ASK_MS);
        member.in.unitYards = 9.0f;
        member.told.cost = 60.0f;
        member.Step();
        Check(4, member.out.asked && member.out.answer == Answer::Round, "walks on though it is with its leader",
              static_cast<float>(member.out.answer));
    }
    ++world;
    {
        Member member(Result::Bounds);
        std::uint32_t const passed = member.UntilOn();
        Check(4, member.out.why == Why::CutShort && member.told.searches == CUT_SHORT_MAX && passed < 5000,
              "a member waits on though the searches find no end", static_cast<float>(passed));
    }
    // A leader that fights keeps it where it is, for both ends; it walks on once the fight is over
    ++world;
    for (Result const result : {Result::None, Result::Bounds, Result::Round})
    {
        Member member(result);
        member.in.unitFights = true;
        bool gaveUp = false;
        for (std::uint32_t ms = 0; ms < 60000; ms += TICK_MS)
            gaveUp = gaveUp || member.Step().answer == Answer::GiveUp;
        Check(4, member.out.answer != Answer::WalkOn, "a member walks on while its leader fights");
        Check(4, !gaveUp, "a member gives its walk up while its leader fights", static_cast<float>(result));
        member.in.unitFights = false;
        Check(4, member.UntilOn() <= WayRoundRules::ASK_MS + TICK_MS, "a member stands on after its leader's fight");
        member.in.unitFights = true;
        member.Goes(5000);
        Check(4, member.out.answer == Answer::WalkOn, "stops on its way as its leader begins a fight");
    }
    // The driver leads a member that is behind up the leader's trail, by places that change; the follow comes and goes
    ++world;
    {
        Member member(Result::None);
        auto const orders = [&member](bool follow, float x)
        {
            BotMotionRules::Moves now;
            now.runs = now.own = true;
            now.record.asked.after = follow ? 0 : 5;
            member.in.unit = WalkRules::WalksAfter(follow ? 5 : 0, now);
            member.route[1].x = member.in.way.goal.x = x;
        };
        orders(true, 100.0f);
        member.UntilOn();
        bool stays = true;
        for (int i = 0; i < 20; ++i)
        {
            orders(i % 3 == 2, 60.0f + 9.0f * static_cast<float>(i % 7));
            member.Goes(1000);
            stays = stays && member.out.answer == Answer::WalkOn;
        }
        Check(4, stays, "a member led up the trail no longer walks on");
    }
    ++world;
    for (Result const result : {Result::None, Result::Bounds, Result::Round})
    {
        Member member(result);
        BotMotionRules::Moves now;
        now.runs = now.own = true;
        now.record.asked.after = 5;
        member.in.unit = WalkRules::WalksAfter(0, now);
        bool gaveUp = false;
        for (std::uint32_t ms = 0; ms < 60000 && member.out.answer != Answer::WalkOn; ms += TICK_MS)
            gaveUp = gaveUp || member.Step().answer == Answer::GiveUp;
        Check(4, !gaveUp && member.out.answer == Answer::WalkOn, "a member on the trail gives its walk up",
              static_cast<float>(result));
    }
    // It ends with the follow, with another unit and with a fight; the next wait has its 10 s again
    ++world;
    for (int const end : {0, 1, 2})
    {
        Member member(Result::None);
        member.UntilOn();
        if (end == 0)
            member.in.follows = false;
        else if (end == 1)
            member.in.unit = 6;
        else
            member.in.busy = Busy::Fights;
        member.Step();
        Check(4, member.out.answer != Answer::WalkOn, "walks on though the follow is over", static_cast<float>(end));
        member.in.follows = true;
        member.in.busy = Busy::No;
        member.Step();
        waits("the next wait is not 10 s", member.UntilOn() + (end == 2 ? 0 : TICK_MS));
    }
    // A way walked in between gives the next wait its 10 s
    ++world;
    {
        Member member(Result::None);
        member.Goes(8000);
        member.told.result = Result::Round;
        member.told.shuts = 0;
        member.Goes(3000);
        Check(4, member.out.answer == Answer::Round, "a member waits beside a way");
        member.told.result = Result::None;
        member.told.shuts = 1;
        member.UntilCut(1);
        Check(4,
              member.UntilOn() <= CUT_SHORT_MAX * WATCH_MS + UNIT_WAIT_MS + ASKS_MS &&
                  member.state.waitAllMs >= UNIT_WAIT_MS,
              "the time before a walked way counts", static_cast<float>(member.state.waitAllMs));
    }
    // In the open world, and without a follow, every answer is as before
    ++world;
    for (Result const result : {Result::None, Result::Bounds, Result::Round})
        for (bool const moves : {false, true})
            for (bool const open : {false, true})
            {
                Member before(result, moves);
                before.in.follows = before.in.instance = false;
                Member now(result, moves);
                (open ? now.in.instance : now.in.follows) = false;
                bool same = true;
                for (std::uint32_t ms = 0; ms < 90000; ms += TICK_MS)
                {
                    before.Step();
                    now.Step();
                    same = same && Same(before.out, now.out) && before.out.waitAllMs == now.out.waitAllMs &&
                           before.told.searches == now.told.searches;
                }
                Check(4, same && now.out.answer != Answer::WalkOn, "another answer outside an instance or a follow",
                      static_cast<float>(result), static_cast<float>(open));
            }
}

Circle ReachAt(float x, float y, float radius, Entry entry = Entry::Shut)
{
    Circle circle;
    circle.at = {x, y, 0.0f};
    circle.radius = radius;
    circle.entry = entry;
    circle.fightSeconds = 12.0f;
    return circle;
}

// A walk of 200 yd with a shut creature 30 yd ahead, its circle from 15 to 45 yd, that the caller lets the bot run
// past; `others` beside it
struct Pass : Hand
{
    std::array<Circle, 3> circles{};

    explicit Pass(std::vector<Circle> const& others = {}, float length = 200.0f) : Hand(Entry::Shut, false)
    {
        told.result = Result::None;
        told.past = NoPast::None;
        route[1].x = length;
        in.way.goal = route[1];
        circles[0] = circle;
        std::copy(others.begin(), others.end(), circles.begin() + 1);
        in.way.circles = circles.data();
        in.way.circleCount = 1 + others.size();
        for (std::size_t c = 1; c < in.way.circleCount; ++c)
            circles[c].id = 7 + c;
    }

    NoPast Asked()
    {
        Step();
        Check(9, (out.answer == Answer::RunPast) == (out.noPast == NoPast::None), "the reason is not the answer's");
        return out.noPast;
    }

    void Notice()
    {
        in.busy = Busy::Fights;
        in.attacker = 7;
        Step();
        in.busy = Busy::No;
    }
};

void RunsPast()
{
    ++world;
    {
        // P1: the second circle, by its place
        auto const second = [](float x, float y, float radius = 15.0f) { return ReachAt(x, y, radius); };
        std::array<Spot, 4> places{};
        Pass alone;
        Check(9, alone.Asked() == NoPast::None && alone.out.creature == 7 && alone.told.passes == 7,
              "no run past one alone");
        Check(9, alone.out.aim.x == 200.0f && PlacesAhead(alone.state, {}, places) == 2,
              "a run past does not walk the route", alone.out.aim.x);
        Check(9, std::abs(LengthOf(alone.told.passed.points.data(), alone.told.passed.count) - PAST_YARDS) < 0.01f,
              "the caller is not asked about the next 85 yd");
        Check(9, Pass({second(70.0f, 0.0f)}).Asked() == NoPast::Second, "a second circle on the route");
        Check(9, Pass({second(80.0f, 17.0f)}).Asked() == NoPast::Second, "a second circle 2 yd beside the route");
        Check(9, Pass({second(80.0f, 18.5f)}).Asked() == NoPast::None, "one 3.5 yd beside the route refuses");
        Check(9, Pass({second(120.0f, 0.0f)}).Asked() == NoPast::None, "one beyond the 85 yd refuses");
        Check(9, Pass({second(102.0f, 0.0f)}).Asked() == NoPast::Second, "one that begins 2 yd beyond the 85 yd");
        // One that was never seen does not count, until it is
        Pass unseen({second(70.0f, 0.0f)});
        unseen.in.hidden = 2;
        Check(9, unseen.Asked() == NoPast::None, "one the bot never saw refuses");
        unseen.in.hidden = 0;
        for (std::uint32_t ms = 0; ms < WATCH_MS; ms += TICK_MS)
            unseen.Step();
        Check(9, unseen.out.answer == Answer::GiveUp && unseen.out.noPast == NoPast::Second,
              "a run past goes on when the second is seen");
        // One that comes onto the route is asked about at the next look; the creature itself is not
        Pass comes({second(70.0f, 40.0f)});
        comes.Step();
        int const searches = comes.told.searches;
        for (std::uint32_t ms = 0; ms < 2 * WATCH_MS; ms += TICK_MS)
            comes.Step();
        Check(9, comes.told.searches == searches, "the creature it runs past is asked about at every look");
        comes.circles[1].at.y = 0.0f;
        for (std::uint32_t ms = 0; ms < WATCH_MS; ms += TICK_MS)
            comes.Step();
        Check(9, comes.out.answer == Answer::GiveUp, "a run past goes on into another circle");
    }
    ++world;
    {
        // The end, the known length, the ground, the caller
        Check(9, Pass({}, 40.0f).Asked() == NoPast::Ends, "a run past that ends in the circle");
        Check(9, Pass({}, 47.0f).Asked() == NoPast::Ends, "a run past that ends 2 yd beside the circle");
        Check(9, Pass({}, 50.0f).Asked() == NoPast::None, "no run past to an end outside");
        Pass far;
        far.circles[0].at.x = 74.0f;
        Check(9, far.Asked() == NoPast::Ends, "a run past when the 85 yd end in the circle");
        Pass brief({}, 60.0f);
        brief.in.way.final = false;
        Check(9, brief.Asked() == NoPast::Short, "a run past on 60 yd of a longer route");
        Pass known({}, 90.0f);
        known.in.way.final = false;
        Check(9, known.Asked() == NoPast::None, "no run past on 90 yd of a longer route");
        Pass wall;
        wall.told.ground = 10.0f;
        Check(9, wall.Asked() == NoPast::Ground, "a run past through a wall");
        Pass helped;
        helped.told.past = NoPast::Helper;
        Check(9, helped.Asked() == NoPast::Helper && helped.out.answer == Answer::GiveUp,
              "the caller's no is not told");
        // AV.46: the creature need not stand on the route; with "round" struck it is the nearest one beside it
        auto const besides = [](std::vector<Circle> const& others, float y)
        {
            Pass pass(others);
            pass.told.result = Result::Round;
            pass.Step();
            pass.circles[0].at.y = y;
            pass.While(Answer::Round);
            return pass;
        };
        Pass const beside = besides({}, 17.0f);
        Check(9, beside.out.answer == Answer::RunPast && beside.out.creature == 7 && beside.out.struck,
              "no run past a circle 2 yd beside the route", static_cast<float>(beside.out.noPast));
        Pass const two = besides({ReachAt(70.0f, -17.0f, 15.0f)}, 17.0f);
        Check(9, two.out.answer == Answer::GiveUp && two.out.noPast == NoPast::Second,
              "a run past between two circles 2 yd beside the route", static_cast<float>(two.out.noPast));
        Pass const nearer = besides({ReachAt(70.0f, -20.0f, 15.0f)}, 23.0f);
        Check(9, nearer.out.answer == Answer::RunPast && nearer.out.creature == 8,
              "the creature is not the one the route comes nearest to", static_cast<float>(nearer.out.creature));
        WayRoundRules::Way bend;
        bend.points[bend.count++] = {0.0f, 0.0f, 0.0f};
        bend.points[bend.count++] = {30.0f, 0.0f, 0.0f};
        bend.points[bend.count++] = {30.0f, 40.0f, 0.0f};
        Check(9, YardsTo(bend, {40.0f, 20.0f, 0.0f}) == 10.0f && YardsTo(bend, {-3.0f, -4.0f, 0.0f}) == 5.0f,
              "the nearest pass");
        Check(9,
              MayHelp(bend, {0.0f, 30.0f, 0.0f}, {-12.0f, 30.0f, 0.0f}, 10.0f) &&
                  MayHelp(bend, {90.0f, 0.0f, 0.0f}, {42.0f, 20.0f, 0.0f}, 10.0f) &&
                  !MayHelp(bend, {90.0f, 0.0f, 0.0f}, {44.0f, 20.0f, 0.0f}, 10.0f),
              "who stands within a call of the creature or of the way");
    }
    ++world;
    {
        // C2: a bot that stands is struck after 20 s; the other answers' clock stands meanwhile
        Pass stands;
        stands.Step();
        std::uint32_t const passed = stands.While(Answer::RunPast);
        Check(9, passed >= PROGRESS_MS && passed <= PROGRESS_MS + WayRoundRules::ASK_MS, "a run past that never ends",
              static_cast<float>(passed));
        Check(9, stands.out.answer == Answer::GiveUp && stands.out.noPast == NoPast::Struck, "no end after it");
        Check(9, stands.out.triedMs <= TICK_MS, "the clock of the ways runs under a run past",
              static_cast<float>(stands.out.triedMs));
        // One that gets on is not
        Pass goes({}, 400.0f);
        goes.circles[0].radius = 0.5f;
        bool runs = true;
        for (std::uint32_t ms = 0; ms < 40000; ms += TICK_MS)
        {
            goes.route[0].x += 0.6f * TICK_MS / 1000.0f;
            goes.Step();
            runs = runs && goes.out.answer == Answer::RunPast;
        }
        Check(9, runs, "a slow run past that gets on is struck", goes.route[0].x);
    }
    ++world;
    {
        // One notice, one run past: not again on the same spot, but 10 yd farther on than it brought the bot
        Pass once;
        once.Step();
        once.route[0].x = 2.0f;
        once.Notice();
        once.route[0].x = 5.0f;
        once.Notice();
        auto const at = [&once](float x)
        {
            once.route[0].x = x;
            for (std::uint32_t ms = 0; ms < WayRoundRules::ASK_MS + TICK_MS; ms += TICK_MS)
                once.Step();
            return once.out.noPast;
        };
        Check(9, at(5.0f) == NoPast::Struck, "a run past begins again on the same spot");
        Check(9, at(14.0f) == NoPast::Struck, "a run past begins again 9 yd farther on");
        Check(9, at(15.5f) == NoPast::None, "no run past 10 yd farther on");
        // The strikes of the ways fall by their own cost and leave this one
        Pass cheaper;
        cheaper.told.result = Result::Round;
        cheaper.Step();
        cheaper.told.result = Result::None;
        cheaper.While(Answer::Round);
        cheaper.While(Answer::Wait);
        Check(9, cheaper.out.answer == Answer::RunPast, "no run past once the way is gone");
        cheaper.Notice();
        cheaper.told.result = Result::Round;
        cheaper.told.cost = 60.0f;
        cheaper.Step();
        cheaper.told.result = Result::None;
        cheaper.While(Answer::Round);
        cheaper.While(Answer::Wait);
        Check(9, cheaper.out.noPast == NoPast::Struck, "a cheaper way lifts the strike of a run past");
        // Eating or a pause in the calls is no notice
        Pass eats;
        eats.Step();
        eats.in.busy = Busy::Eats;
        eats.Step();
        eats.in.busy = Busy::No;
        Check(9, eats.Asked() == NoPast::None, "a pause strikes a run past");
    }
}

// AV.48: no question inside the circle of the creature it runs past. The search finds a way there, out of that circle
void HoldsInside()
{
    ++world;
    auto const at = [](Pass& pass, float x, std::uint32_t ms = 2 * WayRoundRules::ASK_MS)
    {
        pass.route[0].x = x;
        for (std::uint32_t passed = 0; passed < ms; passed += TICK_MS)
            pass.Step();
        return pass.out.answer;
    };
    // At `x`, 3 yd inside unless told, after a run past began at 0
    auto const inside = [&at](float x = 18.0f, std::vector<Circle> const& others = {})
    {
        Pass pass(others);
        pass.Step();
        pass.told.result = Result::Round;
        at(pass, x, TICK_MS);
        return pass;
    };
    // A copy's pointers show the original: each case steps its own
    auto const own = [](Pass& pass)
    {
        pass.in.way.route = pass.route.data();
        pass.in.way.circles = pass.circles.data();
    };
    {
        Pass pass = inside();
        own(pass);
        Check(9, at(pass, 18.0f) == Answer::RunPast && pass.out.creature == 7, "goes round inside the circle");
        Pass edge = inside(14.5f);
        own(edge);
        Check(9, at(edge, 14.5f) == Answer::RunPast, "goes round 0.5 yd before the edge");
        for (NoPast const refused : {NoPast::Health, NoPast::Helper})
        {
            Pass weak = inside();
            own(weak);
            weak.told.result = Result::None;
            weak.told.past = refused;
            Check(9, at(weak, 18.0f) == Answer::RunPast, "gives up inside the circle", static_cast<float>(refused));
        }
    }
    {
        // A second circle: on the way ahead, over the bot, right beside it
        struct Second
        {
            Spot to;
            char const* what;
        };
        for (Second const& second : {Second{{70.0f, 0.0f, 0.0f}, "runs on into a second circle"},
                                     Second{{18.0f, 14.0f, 0.0f}, "runs on in two circles"},
                                     Second{{18.0f, 15.5f, 0.0f}, "runs on right beside a second circle"}})
        {
            Pass pass = inside(18.0f, {ReachAt(70.0f, 40.0f, 15.0f)});
            own(pass);
            Check(9, at(pass, 18.0f) == Answer::RunPast, "one far off the way ends a run past");
            pass.circles[1].at = second.to;
            Check(9, at(pass, 18.0f, WATCH_MS + TICK_MS) == Answer::Round, second.what);
        }
    }
    {
        Pass stands = inside();
        own(stands);
        std::uint32_t const passed = stands.While(Answer::RunPast);
        Check(9, passed >= PROGRESS_MS - WATCH_MS && passed <= PROGRESS_MS + WayRoundRules::ASK_MS,
              "a bot that stands in the circle runs past for ever", static_cast<float>(passed));
        Check(9, stands.out.struck == Bit(Answer::RunPast), "no strike for a stand in the circle",
              static_cast<float>(stands.out.struck));
        Pass slow = inside(16.0f);
        own(slow);
        bool runs = true;
        for (std::uint32_t ms = 0; ms < 25000; ms += TICK_MS)
            runs = at(slow, slow.route[0].x + 0.6f * TICK_MS / 1000.0f, TICK_MS) == Answer::RunPast && runs;
        Check(9, runs && !slow.out.struck, "a slow bot that gets on in the circle is struck", slow.route[0].x);
    }
    {
        Pass out = inside();
        own(out);
        at(out, 18.0f);
        Check(9, at(out, 46.5f, WATCH_MS + TICK_MS) == Answer::Round, "asks nothing on the far side");
        Pass noticed = inside();
        own(noticed);
        noticed.Notice();
        Check(9, at(noticed, 18.0f, TICK_MS) == Answer::Round, "runs on after the notice");
    }
}

// Two circles that overlap on the route, 15 yd each, the first at 30, and no way at all
struct Two : Hand
{
    std::array<Circle, 2> circles{};

    Two(Entry first, Entry second, float x, float y, float goal) : Hand(first, false)
    {
        circles = {circle, circle};
        circles[1].id = 8;
        circles[1].at = {x, y, 0.0f};
        circles[1].entry = second;
        in.way.circles = circles.data();
        in.way.circleCount = circles.size();
        in.way.goal = route[1] = {goal, 0.0f, 0.0f};
        told.result = Result::None;
        told.shuts = 3;
    }
};

// Nothing else leads on: the first creature on the route that the judgement takes is fought, beside another too (AX.16)
void NoWayRound()
{
    for (float const goal : {100.0f, 33.0f})
    {
        Two both(Entry::Fight, Entry::Fight, 36.0f, 0.0f, goal);
        both.Step();
        Check(4, both.out.answer == Answer::Fight && both.out.why == Why::Enters && both.out.creature == 7,
              "given up before two that may be fought", static_cast<float>(both.out.answer), goal);
        Check(7, both.state.found.leastEdge[0] < 0.0f && both.state.found.leastEdge[1] > 4.0f,
              "the second loses its keep-out before the fight", both.state.found.leastEdge[0],
              both.state.found.leastEdge[1]);
        Check(4, both.told.searches == 1, "two searches for a fight on the route",
              static_cast<float>(both.told.searches));
        std::uint32_t const tried = both.While(Answer::Fight);
        Check(2, tried >= PROGRESS_MS && tried <= PROGRESS_MS + 2500, "a fight on the route has no clock",
              static_cast<float>(tried), goal);
        Check(2, both.out.answer == Answer::GiveUp && !both.told.fightsSeen, "a struck fight on the route is offered",
              static_cast<float>(both.out.answer), goal);

        // One of the two is shut, on the route or beside it
        for (Two shut :
             {Two(Entry::Fight, Entry::Shut, 36.0f, 0.0f, goal), Two(Entry::Shut, Entry::Fight, 36.0f, 0.0f, goal),
              Two(Entry::Fight, Entry::Shut, 30.0f, 15.5f, goal)})
        {
            shut.in.way.route = shut.route.data();
            shut.in.way.circles = shut.circles.data();
            shut.Step();
            Check(1, shut.out.answer == Answer::GiveUp && shut.out.why == Why::StaysPut,
                  "a fight on the route beside a shut circle", static_cast<float>(shut.out.answer), goal);
        }
    }
    // While its search is cut short it waits; the fourth in a row is no way
    Two unknown(Entry::Fight, Entry::Fight, 36.0f, 0.0f, 100.0f);
    unknown.told.result = Result::Bounds;
    unknown.Step();
    Check(4, unknown.out.answer == Answer::Wait && unknown.out.why == Why::CutShort, "a fight on a search cut short",
          static_cast<float>(unknown.out.answer));
    unknown.While(Answer::Wait);
    Check(4, unknown.out.answer == Answer::Fight, "no fight after four searches cut short",
          static_cast<float>(unknown.out.answer));
    // One that gets on, 12 yd in 20 s, is not struck; a wanderer is fought, not waited for
    Two goes(Entry::Fight, Entry::Fight, 76.0f, 0.0f, 200.0f);
    goes.circles[0].at.x = 70.0f;
    goes.in.moves = 3;
    goes.Step();
    std::uint32_t went = 0;
    for (; goes.out.answer == Answer::Fight && went < 60000; went += TICK_MS)
    {
        goes.route[0].x += 0.06f;
        goes.Step();
    }
    Check(4, went == 60000, "a fight on the route that gets on is struck", static_cast<float>(went));
    // Inside the first one's circle, or both: that one, never the second out of it
    for (float const at : {17.0f, 24.0f})
        for (float const goal : {100.0f, 33.0f})
        {
            Two inside(Entry::Fight, Entry::Fight, 36.0f, 0.0f, goal);
            inside.route[0].x = at;
            inside.Step();
            Check(7, inside.out.answer == Answer::Fight && inside.out.creature == 7,
                  "not the first of two out of its own circle", static_cast<float>(inside.out.creature), at);
        }
}

// No wait for a creature when the way there is was tried in vain (AZ.14)
void NoWaitBesideAStruckWay()
{
    auto const moving = [](Hand& hand)
    {
        hand.told.result = Result::Round;
        hand.told.shuts = 1;
        hand.in.moves = 1;
        hand.Step();
        hand.While(Answer::Round);
    };
    ++world;
    Hand hand(Entry::Shut, false);
    moving(hand);
    Check(3, hand.out.answer == Answer::GiveUp && hand.out.why == Why::Struck, "a wait beside a struck way",
          static_cast<float>(hand.out.why));
    ++world;
    Pass pass;
    pass.told.past = NoPast::None;
    moving(pass);
    Check(3, pass.out.answer == Answer::RunPast, "a wait before the run past beside a struck way",
          static_cast<float>(pass.out.answer));
    // A follower waits for the creature as before
    ++world;
    Hand follower(Entry::Shut, false);
    follower.in.unit = 5;
    moving(follower);
    Check(3, follower.out.answer == Answer::Wait && follower.out.why == Why::Moves,
          "a follower with a struck way does not wait", static_cast<float>(follower.out.why));
}

// A search cut short stops no bot whose way is still open (AZ.13)
void KeepsItsWay()
{
    for (Result const lost : {Result::Bounds, Result::None})
    {
        // Three looks on the way, the fourth is no way; no look is progress
        ++world;
        Hand hand(Entry::Shut, false);
        hand.Step();
        hand.told.result = lost;
        Spot const aim = hand.out.aim;
        std::uint32_t const walked = hand.While(Answer::Round);
        Check(4, walked == WayRoundRules::ASK_MS + 3 * WATCH_MS, "a bot stops though its way is open",
              static_cast<float>(walked));
        Check(4, hand.out.answer == Answer::GiveUp && hand.out.cutShort == 4 && hand.told.searches == 5,
              "the looks on a kept way never end", static_cast<float>(hand.told.searches));
        Check(2, hand.out.triedMs == walked, "the clock of a kept way stands", static_cast<float>(hand.out.triedMs));
        // The layer keeps the edges of the look that found the way
        Hand edges(Entry::Shut, false);
        edges.Step();
        edges.state.found.leastEdge[0] = 3.0f;
        edges.told.result = lost;
        edges.told.shuts = 1;
        edges.UntilCut(1);
        Check(7,
              edges.out.kept && edges.out.asked && edges.state.found.leastEdge[0] == 3.0f &&
                  edges.state.found.shuts == 1 && Yards(edges.out.aim, aim) == 0.0f,
              "a kept way with another's edges", edges.state.found.leastEdge[0]);
        edges.told.result = Result::Round;
        edges.UntilCut(0);
        Check(7, edges.out.asked && !edges.out.kept, "a way found is told as kept");

        // A creature on the way: it stops at the next look, on a kept way as well
        for (bool const kept : {false, true})
        {
            Hand closed(Entry::Shut, false);
            closed.Step();
            closed.told.result = lost;
            if (kept)
                closed.UntilCut(1);
            closed.Closes();
            std::uint32_t const on = closed.While(Answer::Round);
            Check(7, on <= WATCH_MS && closed.out.answer == Answer::Wait && closed.out.why == Why::CutShort,
                  "a closed way is kept", static_cast<float>(on), static_cast<float>(closed.out.answer));
        }
    }
    {
        // A fight on the way goes on; the fourth look takes the route itself, without a way
        ++world;
        Hand hand(Entry::Fight, true);
        hand.Step();
        hand.told.result = Result::Bounds;
        for (int looks = 1; looks < CUT_SHORT_MAX; ++looks)
        {
            hand.UntilCut(looks);
            Check(4, hand.out.answer == Answer::Fight && hand.out.kept && hand.out.creature == 7,
                  "a bot stops on its way to a fight", static_cast<float>(hand.out.answer), static_cast<float>(looks));
        }
        hand.UntilCut(CUT_SHORT_MAX);
        Check(4, hand.out.answer == Answer::Fight && !hand.out.kept && hand.out.cost == NO_WAY,
              "a fight's way is kept beyond three looks", static_cast<float>(hand.out.answer));
        // One the bot no longer takes shuts the way
        Hand taken(Entry::Fight, true);
        taken.Step();
        taken.told.result = Result::Bounds;
        taken.told.shutWhenStruck = false;
        taken.circle.entry = Entry::Shut;
        taken.UntilCut(1);
        Check(7, taken.out.answer == Answer::Wait, "a way to a fight no longer taken is kept",
              static_cast<float>(taken.out.answer));
    }
    {
        // Ways found between looks cut short, and no yard got on: struck after 20 s. A struck way is not kept
        ++world;
        Hand hand(Entry::Shut, false);
        std::uint32_t passed = 0;
        for (; !hand.out.struck && passed < 60000; passed += TICK_MS)
        {
            hand.told.result = hand.out.cutShort == CUT_SHORT_MAX - 1 || !passed ? Result::Round : Result::Bounds;
            hand.Step();
        }
        Check(2, passed >= PROGRESS_MS && passed <= PROGRESS_MS + 4000, "a way kept again and again has no clock",
              static_cast<float>(passed));
        Check(1, hand.out.answer == Answer::Round, "the strike is not from the next look on",
              static_cast<float>(hand.out.answer));
        hand.told.result = Result::Bounds;
        hand.Goes(WATCH_MS);
        Check(1, hand.out.answer == Answer::Wait && hand.out.why == Why::CutShort, "a struck way is kept",
              static_cast<float>(hand.out.answer));
    }
}

void ByHand()
{
    place = "by hand";
    world = 1;
    Follows();
    FollowsOn();
    NoWayRound();
    NoWaitBesideAStruckWay();
    ++world;
    {
        // A ramp that turns back above itself: the next point is the lower piece's end
        WayRoundRules::Way ramp;
        ramp.points[ramp.count++] = {0.0f, 0.0f, 5.0f};
        ramp.points[ramp.count++] = {40.0f, 0.0f, 9.0f};
        ramp.points[ramp.count++] = {40.0f, 2.0f, 9.5f};
        ramp.points[ramp.count++] = {0.0f, 2.0f, 18.0f};
        Check(7, NextOn(ramp, {20.0f, 1.2f, 7.0f}) == 1, "a bot below a ramp walks on from the piece above");
        Check(7, NextOn(ramp, {20.0f, 0.8f, 13.7f}) == 3, "a bot on the upper piece goes back to the lower one");
    }
    ++world;
    {
        // Three looks after a search cut short, half a second apart, then none; nothing moves
        Hand hand(Entry::Shut, false);
        hand.told.result = Result::Bounds;
        hand.Step();
        Check(4, hand.out.answer == Answer::Wait && hand.out.why == Why::CutShort, "a search cut short is no wait");
        Check(1, hand.told.searches == 1, "two searches in one look", static_cast<float>(hand.told.searches));
        std::uint32_t const stood = hand.While(Answer::Wait);
        Check(3, stood == 3 * WATCH_MS, "not three looks after a search cut short", static_cast<float>(stood));
        Check(4, hand.out.answer == Answer::GiveUp && hand.told.searches == 4, "not the fourth in a row",
              static_cast<float>(hand.told.searches));
    }
    ++world;
    {
        // On a way round, "none" is a look cut short: the old way stands, four looks in a row are no way (AY.3)
        Hand hand(Entry::Shut, false);
        hand.Step();
        Check(1, hand.out.answer == Answer::Round, "no way round to drop", static_cast<float>(hand.out.answer));
        hand.told.result = Result::None;
        hand.Closes();
        hand.While(Answer::Round);
        Check(4, hand.out.answer == Answer::Wait && hand.out.why == Why::CutShort, "a way round dropped on one look",
              static_cast<float>(hand.out.answer));
        // One counter for both: a search cut short among them goes on counting
        hand.told.result = Result::Bounds;
        for (int i = 0; i < 100 && hand.out.cutShort < 2; ++i)
            hand.Step();
        hand.told.result = Result::None;
        std::uint32_t const stood = hand.While(Answer::Wait);
        Check(3, stood == 2 * WATCH_MS, "not four looks on a way round", static_cast<float>(stood));
        Check(4, hand.out.answer == Answer::GiveUp && hand.out.cutShort == 4, "the looks on a way round never end",
              static_cast<float>(hand.out.cutShort));
    }
    ++world;
    {
        // A way found ends the count, and the next look may be lost again; one that never went round gives up at once
        Hand hand(Entry::Shut, false);
        hand.Step();
        hand.told.result = Result::None;
        hand.UntilCut(1);
        hand.told.result = Result::Round;
        hand.UntilCut(0);
        Check(4, hand.out.answer == Answer::Round && !hand.out.cutShort, "a way found again does not end the count");
        hand.told.result = Result::None;
        hand.UntilCut(1);
        Check(4, hand.out.answer == Answer::Round && hand.out.cutShort == 1, "the second loss is not counted anew",
              static_cast<float>(hand.out.cutShort));
        Hand never(Entry::Shut, false);
        never.told.result = Result::None;
        never.Step();
        Check(4, never.out.answer == Answer::GiveUp, "a walk that never went round waits for a way",
              static_cast<float>(never.out.answer));
    }
    ++world;
    {
        // Two bots side by side, the same facts: the same answers
        std::array<Hand, 2> hands{Hand(Entry::Shut, false), Hand(Entry::Shut, false)};
        for (Hand& hand : hands)
        {
            hand.in.way.route = hand.route.data();
            hand.in.way.circles = &hand.circle;
            hand.Step();
            hand.told.result = Result::Bounds;
        }
        for (int i = 0; i < 40; ++i)
            Check(6, Same(hands[0].Step(), hands[1].Step()), "two bots, the same facts, two answers");
    }
    ++world;
    {
        // A way 0.3 yd beside the circle of a creature to fight is that fight; 1.2 yd beside it is a way round. A bot
        // that is so near already goes on beside it
        Hand hand(Entry::Fight, true);
        hand.circle.at.y = hand.circle.radius + 0.3f;
        hand.Step();
        Check(1, hand.out.answer == Answer::Fight && hand.out.why == Why::Enters && hand.out.creature == 7,
              "a way beside a creature to fight is no fight", static_cast<float>(hand.out.answer));
        Hand apart(Entry::Fight, true);
        apart.circle.at.y = apart.circle.radius + 1.2f;
        apart.Step();
        Check(1, apart.out.answer == Answer::Round, "a way outside every circle is a fight",
              static_cast<float>(apart.out.answer));
        Hand near(Entry::Fight, true);
        near.circle.at = {0.0f, near.circle.radius + 0.3f, 0.0f};
        near.Step();
        Check(1, near.out.answer == Answer::Round, "a bot beside a circle that goes on enters it",
              static_cast<float>(near.out.answer));
    }
    ++world;
    {
        // Another result starts the count anew
        Hand hand(Entry::Shut, false);
        hand.told.result = Result::Bounds;
        hand.Step();
        for (int i = 0; i < 10; ++i)
            hand.Step();
        hand.told.result = Result::Round;
        hand.While(Answer::Wait);
        Check(4, hand.out.answer == Answer::Round && !hand.out.cutShort, "a way found does not end the count");
        hand.told.result = Result::Bounds;
        hand.UntilCut(1);
        Check(4, hand.out.answer == Answer::Round && hand.out.cutShort == 1, "the count goes on after a way");
    }
    KeepsItsWay();
    ++world;
    {
        // A creature that stays put shuts the way: no wait. One that moves: 30 s, then run past, else give up
        Hand still(Entry::Shut, false);
        still.told.result = Result::None;
        still.told.shuts = 1;
        still.Step();
        Check(3, still.out.answer == Answer::GiveUp && still.out.why == Why::StaysPut, "a wait for one that stays put");
        Hand wall(Entry::Shut, false);
        wall.told.result = Result::None;
        wall.told.ground = 10.0f;
        wall.Step();
        Check(1, wall.out.answer == Answer::GiveUp && wall.out.why == Why::Ground, "a give up by ground",
              static_cast<float>(wall.out.why));
        Check(1, RowCreature(wall.out, wall.in.way, 0) == 0, "a give up by ground names a creature");
        // Two on the route, the farther one shuts it: a row names that one, not the nearest
        Hand two(Entry::Fight, false);
        std::array<Circle, 2> both{two.circle, two.circle};
        both[1].id = 8;
        both[1].at = {70.0f, 0.0f, 0.0f};
        both[1].entry = Entry::Shut;
        two.in.way.circles = both.data();
        two.in.way.circleCount = 2;
        WalkOut given;
        given.answer = Answer::GiveUp;
        given.why = Why::StaysPut;
        Check(1, RowCreature(given, two.in.way, 2) == 8, "a give up does not name what shuts the way",
              static_cast<float>(RowCreature(given, two.in.way, 2)));
        // The route only passes beside the shut one: nothing is in shuts, it is still the one named
        both[1].at = {60.0f, 15.5f, 0.0f};
        Check(1, RowCreature(given, two.in.way, 0) == 8, "a give up beside a shut circle names another",
              static_cast<float>(RowCreature(given, two.in.way, 0)));
        Hand hand(Entry::Shut, false);
        hand.told.result = Result::None;
        hand.told.shuts = 1;
        hand.told.past = NoPast::None;
        hand.in.moves = 1;
        hand.Step();
        std::uint32_t const stood = hand.While(Answer::Wait);
        Check(3, stood == WAIT_ALL_MS, "not 30 s before the run past", static_cast<float>(stood));
        Check(5, hand.out.answer == Answer::RunPast && stood > 0, "no run past after the wait");
        hand.told.past = NoPast::Off;
        hand.While(Answer::RunPast);
        Check(4, hand.out.answer == Answer::GiveUp && hand.out.why == Why::WaitedAll, "no end after the wait");
    }
    ++world;
    {
        // One that leaves after 20 s at one place: the walk goes on
        Hand hand(Entry::Shut, false);
        hand.told.result = Result::None;
        hand.told.shuts = 1;
        hand.told.past = NoPast::None;
        hand.in.moves = 1;
        hand.Step();
        std::uint32_t stood = 0;
        for (; hand.out.answer == Answer::Wait && stood < 20000; stood += TICK_MS)
            hand.Step();
        hand.told.result = Result::Round;
        hand.While(Answer::Wait);
        Check(3, stood == 20000 && hand.out.answer == Answer::Round, "a wait ends before one that leaves is gone",
              static_cast<float>(stood));
    }
    ++world;
    {
        // Driven on: 30 s in all, counted anew 25 yd on
        Hand hand(Entry::Shut, false);
        hand.told.cost = 100.0f;
        hand.in.moves = 1;
        hand.Step();
        hand.told.result = Result::None;
        hand.told.shuts = 1;
        hand.While(Answer::Round);
        std::uint32_t stood = 0;
        while (hand.out.answer == Answer::Wait && stood < 90000)
        {
            hand.route[0].x -= 0.13f;  // 1.3 yd a second, away
            hand.Step();
            stood += TICK_MS;
        }
        Check(3, stood == WAIT_ALL_MS && hand.out.why == Why::WaitedAll, "not 30 s in one walk",
              static_cast<float>(stood));
        hand.told.result = Result::Round;
        hand.told.cost = 74.0f;
        hand.While(Answer::GiveUp);
        hand.told.result = Result::None;
        hand.route[0].x += 20.0f;
        hand.While(Answer::Round);
        Check(4, hand.out.answer == Answer::Wait, "the waits do not count anew 25 yd on");
    }
    ++world;
    {
        // A way round that gets nowhere leads to the fight on the route, when there is a single one
        Hand hand(Entry::Fight, false);
        hand.Step();
        hand.While(Answer::Round);
        Check(4, hand.out.answer == Answer::Fight && hand.out.creature == 7 && hand.out.struck == Bit(Answer::Round),
              "given up while the route leads to a fight");
        Check(4,
              Yards(hand.out.aim, hand.route[1]) == 0.0f && hand.state.found.leastEdge[0] < 0.1f - hand.circle.radius,
              "the route is not the way to its fight", hand.state.found.leastEdge[0]);
        hand.While(Answer::Fight);
        Check(2, hand.out.answer == Answer::GiveUp && !hand.told.fightsSeen, "a struck fight on the route goes on");

        // A second circle on the route (15 yd each, the first at 30): only a shut one refuses the fight
        struct Second
        {
            Entry entry;
            float x;
            Answer answer;
            char const* what;
        };
        for (Second const& second :
             {Second{Entry::Shut, 70.0f, Answer::GiveUp, "a fight on a route that is shut"},
              Second{Entry::Shut, 50.0f, Answer::GiveUp, "a fight on the route right before a shut circle"},
              Second{Entry::Fight, 50.0f, Answer::Fight, "no fight on the route with another beside it"},
              Second{Entry::Fight, 62.0f, Answer::Fight, "no fight on the route with another behind it"}})
        {
            Hand both(Entry::Fight, false);
            std::array<Circle, 2> circles{both.circle, both.circle};
            circles[1].id = 8;
            circles[1].entry = second.entry;
            circles[1].at.x = second.x;
            both.in.way.circles = circles.data();
            both.in.way.circleCount = circles.size();
            both.told.dodgeYards = 120.0f;
            both.Step();
            both.While(Answer::Round);
            Check(second.answer == Answer::Fight ? 4 : 1,
                  both.out.answer == second.answer && (both.out.answer != Answer::Fight || both.out.creature == 7),
                  second.what, second.x);
        }

        // A wall across the route, 30 yd ahead; behind the yards the search asks, nobody knows it
        for (float ground : {30.0f, WayRoundRules::GROUND_AHEAD_YARDS})
        {
            Hand walled(Entry::Fight, false);
            walled.told.ground = ground;
            walled.Step();
            walled.While(Answer::Round);
            Check(7, (walled.out.answer == Answer::Fight) == (ground >= WayRoundRules::GROUND_AHEAD_YARDS),
                  "the fight on the route and the ground up to its aim disagree", ground);
        }
    }
    ++world;
    {
        // A follower without a way: 30 s for the creature that moves, then for the unit as long as it takes
        Hand hand(Entry::Shut, false);
        hand.in.unit = 5;
        hand.told.result = Result::None;
        hand.told.shuts = 1;
        hand.in.moves = 1;
        hand.Step();
        std::uint32_t moves = 0;
        for (; hand.out.why == Why::Moves && moves < 60000; moves += TICK_MS)
            hand.Step();
        Check(3, moves == WAIT_ALL_MS, "a follower waits longer than 30 s for a creature", static_cast<float>(moves));
        WalkState const before = hand.state;
        int const asked = hand.told.searches;
        std::uint32_t const stood = hand.While(Answer::Wait);
        Check(4, stood == 120000 && hand.out.why == Why::UnitShut, "a follower gives up without a way",
              static_cast<float>(stood));
        Check(4, hand.state.triedMs == before.triedMs && hand.state.waitAllMs == before.waitAllMs,
              "a clock runs while a follower waits for its unit");
        Check(1, hand.told.searches - asked <= 1 + static_cast<int>(stood / WayRoundRules::ASK_MS),
              "a follower that waits asks more often than every 2 s", static_cast<float>(hand.told.searches - asked));
        hand.told.result = Result::Round;
        std::uint32_t const goes = hand.While(Answer::Wait);
        Check(4, goes <= WayRoundRules::ASK_MS && hand.out.answer == Answer::Round, "a follower waits on beside a way",
              static_cast<float>(goes));
    }
    ++world;
    {
        // A fight that gets nowhere: struck after 20 s, then every creature is shut
        Hand hand(Entry::Fight, true);
        hand.Step();
        Check(1, hand.out.answer == Answer::Fight && hand.out.creature == 7, "the creature on the way is not named");
        std::uint32_t const tried = hand.While(Answer::Fight);
        Check(2, tried >= PROGRESS_MS && tried <= PROGRESS_MS + 2500, "a fight that gets nowhere is not struck",
              static_cast<float>(tried));
        Check(2, hand.out.answer == Answer::GiveUp && !hand.told.fightsSeen, "a struck fight is offered again",
              static_cast<float>(hand.told.fightsSeen));
    }
    ++world;
    {
        // A way round that gets nowhere is struck, and comes back once the cost left is 10 yd below the least
        Hand hand(Entry::Shut, false);
        hand.Step();
        std::uint32_t const tried = hand.While(Answer::Round);
        Check(2, tried >= PROGRESS_MS && tried <= PROGRESS_MS + 2500, "a way that gets nowhere is not struck",
              static_cast<float>(tried));
        Check(4, hand.out.answer == Answer::GiveUp && hand.out.why == Why::Struck, "a struck way is walked on");
        Check(1, hand.out.strikeLeast == 100.0f && hand.out.strikeWalked == 0.0f,
              "a give-up of a bot that stood names other numbers", hand.out.strikeLeast, hand.out.strikeWalked);
        hand.told.cost = 91.0f;
        hand.While(Answer::GiveUp, 5000);
        Check(2, hand.out.answer == Answer::GiveUp, "a strike falls before 10 yd");
        hand.told.cost = 90.0f;
        hand.While(Answer::GiveUp, 5000);
        Check(4, hand.out.answer == Answer::Round && !hand.out.struck, "a strike stays when the bot got on");
    }
    ++world;
    {
        // A strike names the least its clock compared with and the yards the bot went in that time, those of a fight
        // left out (AV.39)
        Hand hand(Entry::Shut, false);
        hand.Step();
        float walked = 0.0f;
        for (int i = 0; hand.out.answer == Answer::Round && i < 1000; ++i)
        {
            bool const fights = i >= 20 && i < 40;
            hand.in.busy = fights ? Busy::Fights : Busy::No;
            hand.route[0].y += i % 2 ? -1.0f : 1.0f;
            hand.told.cost = i < 10 ? 95.0f : 97.0f;
            hand.Step();
            if (fights)
                hand.out.answer = Answer::Round;
            else if (!hand.state.strikeWalked)
                walked += 1.0f;
        }
        Check(1, hand.out.why == Why::Struck && hand.out.strikeLeast == 100.0f && hand.out.cost == 97.0f,
              "a strike does not name the least of its clock", hand.out.strikeLeast, hand.out.cost);
        Check(1, std::abs(hand.out.strikeWalked - walked) <= 1.0f, "a strike names other yards than the bot went",
              hand.out.strikeWalked, walked);
    }
    ++world;
    {
        // The clocks stand while the bot fights or eats, and outlive the walk source
        Hand hand(Entry::Shut, false);
        hand.Step();
        for (int i = 0; i < 100; ++i)
            hand.Step();
        std::uint32_t const before = hand.out.triedMs;
        hand.in.busy = Busy::Fights;
        hand.in.attacker = 9;
        for (int i = 0; i < 300; ++i)
            hand.Step();
        Check(1, hand.out.answer == Answer::Fight && hand.out.creature == 9 && !hand.out.asked,
              "what fights the bot is not the answer");
        hand.in.busy = Busy::Eats;
        int const searches = hand.told.searches;
        for (int i = 0; i < 300; ++i)
            hand.Step();
        Check(1, !hand.out.asked && hand.told.searches == searches, "a question while the bot eats");
        Check(2, hand.out.triedMs == before, "the clock runs in a fight", static_cast<float>(hand.out.triedMs));
        hand.in.busy = Busy::No;
        hand.Step();
        Check(1, hand.out.asked, "no question after the fight");
        hand.circle.at.y = 200.0f;
        hand.While(Answer::Round);
        Check(2, hand.out.answer == Answer::Nothing && hand.out.leastCost == 100.0f, "the clocks end with the source");
        hand.circle.at.y = 0.0f;
        hand.told.cost = 110.0f;
        hand.While(Answer::Nothing);
        std::uint32_t const tried = hand.While(Answer::Round);
        Check(2, tried + before <= PROGRESS_MS + 2500, "the clock begins anew with the source",
              static_cast<float>(tried + before));
    }
    ++world;
    {
        // A bot that stands in the circle of one it could fight leaves it; one that went there to fight goes on
        Hand hand(Entry::Fight, false);
        hand.told.shutWhenStruck = false;
        hand.circle.at = {5.0f, 0.0f, 0.0f};
        hand.Step();
        Check(7, hand.out.answer == Answer::Round, "a bot in a circle does not leave it");
        Hand going(Entry::Fight, true);
        going.Step();
        for (int i = 0; i < 40; ++i)
        {
            going.route[0].x += SPEED * 0.1f;
            going.Step();
        }
        Check(7, going.out.answer == Answer::Fight && going.out.creature == 7, "a bot leaves the one it goes to fight",
              going.route[0].x);
    }
    ++world;
    {
        // A creature that comes onto the way, one the bot takes no longer and one seen again: asked at the next look
        Hand hand(Entry::Shut, false);
        hand.Step();
        for (int i = 0; i < 5; ++i)
            hand.Step();
        int searches = hand.told.searches;
        hand.circle.at = {0.0f, 20.0f, 0.0f};
        hand.circle.radius = 12.0f;
        for (int i = 0; i < 5; ++i)
            hand.Step();
        Check(7, hand.told.searches == searches + 1, "a closed way is walked on");
        // The same with one that a hill hides since it was seen
        Hand gone(Entry::Shut, false);
        gone.Step();
        searches = gone.told.searches;
        gone.in.hidden = 1;
        gone.circle.at = {0.0f, 20.0f, 0.0f};
        gone.circle.radius = 12.0f;
        for (int i = 0; i < 5; ++i)
            gone.Step();
        Check(7, gone.told.searches == searches + 1, "a way closed by one it saw a moment ago is walked on");
        Hand taken(Entry::Fight, true);
        taken.Step();
        searches = taken.told.searches;
        taken.circle.entry = Entry::Shut;
        for (int i = 0; i < 5; ++i)
            taken.Step();
        Check(7, taken.told.searches == searches + 1, "a fight the bot no longer takes goes on");
        Hand hidden(Entry::Unseen, false);
        hidden.Step();
        searches = hidden.told.searches;
        hidden.circle.entry = Entry::Shut;
        for (int i = 0; i < 5; ++i)
            hidden.Step();
        Check(7, hidden.told.searches == searches + 1, "a creature seen again is not asked about");
    }
    ++world;
    {
        // Another end is another walk; an end that wanders is the same one
        Hand hand(Entry::Shut, false);
        hand.Step();
        for (int i = 0; i < 50; ++i)
        {
            hand.in.way.goal.x += 0.2f;
            hand.Step();
        }
        Check(2, hand.out.triedMs == 5000, "a wandering end begins a new walk", static_cast<float>(hand.out.triedMs));
        hand.in.way.goal.x += 20.0f;
        hand.Step();
        Check(2, hand.out.triedMs == 0 && hand.out.asked, "another end does not begin a new walk");
    }
}

// ---- Walks in made-up worlds

struct Wall
{
    Spot a;
    Spot b;
};

float Cross(Spot const& a, Spot const& b, Spot const& c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

enum class Habit : std::uint8_t
{
    Stands,
    Wanders,
    Paths,
    Closes  // goes where the bot's way leads, as fast as the bot
};

struct Creature
{
    Circle circle;  // as the caller marks it once the creature is seen
    Habit habit = Habit::Stands;
    Spot homeAt;
    Spot to;
    bool evades = false;  // the fight never begins
    bool dead = false;
    bool player = false;  // one the bot keeps away from
    Spot velocity;        // its yards a second
    float pet = 0.0f;     // the part of its circle that is the bot's pet's
};

struct Kind
{
    char const* name = "";
    float nearest = 60.0f;  // the walk's end
    float farthest = 160.0f;
    int circles = 10;
    int walls = 0;
    int fights = 0;  // one in so many may be fought
    int moves = 0;   // one in so many moves
    Habit habit = Habit::Wanders;
    bool evades = false;
    bool stuck = false;  // from somewhere on, steering refuses every step under the way
    bool runs = false;   // the caller lets the bot run past; its creatures stand in a row in a corridor
};

struct Walked
{
    long worlds = 0;
    long arrived = 0;
    long gaveUp = 0;
    long fought = 0;
    long passed = 0;
    long questions = 0;
    long none = 0;
    long bounds = 0;
    long kept = 0;
    long unjudged = 0;  // circles left out where that was compared
    long forced = 0;    // questions a look brought forward with some left out
    double seconds = 0.0;
    double stood = 0.0;
    float nearest = 0.0f;  // the largest share of its bound a walk took
    std::map<Why, long> ends;
};

struct Trip
{
    std::vector<Creature> creatures;
    std::vector<Wall> walls;
    std::vector<Spot> path;
    std::vector<Spot> route;
    std::vector<Circle> circles;
    std::unique_ptr<WayRoundRules::Floor> floor = std::make_unique<WayRoundRules::Floor>();
    std::unique_ptr<WayRoundRules::Scratch> scratch = std::make_unique<WayRoundRules::Scratch>();
    bool floored = false;
    Spot bot;
    WalkState state;
    WayRoundRules::Answer said;
    int searches = 0;
    bool runs = false;
    std::uint32_t moves = 0;
    std::uint32_t hidden = 0;        // bit i: walls hide circle i now
    std::set<std::uint64_t> known;   // seen on this walk
    bool passes = false;             // the bot goes past the players ...
    bool straight = false;           // ... and straight on
    std::set<std::uint64_t> judged;  // by the marks that hold now, when only what is read is judged
    std::uint32_t markedMs = 0;
    bool asksAll = false;

    float Reach(Spot const& a, Spot const& b) const
    {
        float const length = Yards(a, b);
        float reach = length;
        for (Wall const& wall : walls)
        {
            float const p = Cross(wall.a, wall.b, a);
            float const q = Cross(wall.a, wall.b, b);
            if ((p > 0.0f) != (q > 0.0f) && (Cross(a, b, wall.a) > 0.0f) != (Cross(a, b, wall.b) > 0.0f))
                reach = std::min(reach, length * p / (p - q));
        }
        return reach;
    }

    void Ground()
    {
        if (floored && Yards(floor->middle, bot) <= WayRoundRules::FLOOR_MOVE_YARDS)
            return;
        floored = true;
        std::vector<WayRoundRules::FloorPoint> points;
        int const i = WayRoundRules::Floor::Index(bot.x);
        int const j = WayRoundRules::Floor::Index(bot.y);
        constexpr int HALF = WayRoundRules::FLOOR_HALF;
        for (int a = -HALF; a <= HALF; ++a)
            for (int b = -HALF; b <= HALF; ++b)
            {
                Spot const at{static_cast<float>(i + a) * WayRoundRules::FLOOR_STEP_YARDS,
                              static_cast<float>(j + b) * WayRoundRules::FLOOR_STEP_YARDS, 0.0f};
                if (Yards(at, bot) <= WayRoundRules::FLOOR_RADIUS_YARDS)
                    points.push_back({at, 1});
            }
        floor->Build(bot, points.data(), points.size());
    }

    // The rest of the route from the bot on, and the circles as the caller marks them
    WalkIn In(std::uint32_t nowMs)
    {
        float least = NO_WAY;
        std::size_t next = 1;
        Spot nearest = path.back();
        for (std::size_t i = 0; i + 1 < path.size(); ++i)
        {
            Spot const at = Between(path[i], path[i + 1], WayRoundRules::ShareNearest(path[i], path[i + 1], bot));
            if (float const off = Yards(at, bot); off < least)
            {
                least = off;
                nearest = at;
                next = i + 1;
            }
        }
        route.assign(1, bot);
        if (least > WayRoundRules::SAME_PLACE_YARDS)
            route.push_back(nearest);
        route.insert(route.end(), path.begin() + static_cast<std::ptrdiff_t>(next), path.end());

        circles.clear();
        moves = hidden = 0;
        std::uint32_t players = 0;
        for (Creature const& creature : creatures)
        {
            if (creature.dead || (creature.player && straight))
                continue;
            if (creature.player)
                players |= 1u << circles.size();
            if (creature.habit != Habit::Stands)
                moves |= 1u << circles.size();
            circles.push_back(creature.circle);
            Circle& circle = circles.back();
            if (creature.habit == Habit::Paths)
            {
                circle.aheadCount = 1;
                circle.ahead[0] = creature.to;
                circle.aheadSeconds[0] = std::max(0.1f, Yards(circle.at, creature.to) / 2.5f);
            }
            if (Reach(bot, circle.at) < Yards(bot, circle.at) - 0.01f)
                hidden |= 1u << (circles.size() - 1);
            else
                known.insert(circle.id);
        }
        WalkIn in;
        in.nowMs = nowMs;
        in.moves = moves;
        in.hidden = hidden;
        in.way.bot = bot;
        in.way.speed = SPEED;
        in.way.goal = path.back();
        in.way.route = route.data();
        in.way.routeCount = route.size();
        in.way.circles = circles.data();
        in.way.circleCount = circles.size();
        in.players = players;
        in.passes = passes;
        std::size_t c = 0;
        for (Creature const& creature : creatures)
        {
            if (creature.dead || (creature.player && straight))
                continue;
            Circle& circle = circles[c++];
            if (!creature.player)
                continue;
            MovesOn(circle, creature.velocity.x, creature.velocity.y, in.way);
            if (passes)
                circle.radius = SteeringRules::THREAT_PASS_YARDS + creature.pet;
        }
        return in;
    }

    float Ground(Spot const& a, Spot const& b) const { return Reach(a, b); }

    WayRoundRules::Answer Way(WayRoundRules::Input const& in, WayRoundRules::Walk& walk)
    {
        ++searches;
        auto const ground = [this](Spot const& a, Spot const& b) { return Reach(a, b); };
        said = WayRoundRules::Ask(in, *floor, walk, *scratch, ground);
        return said;
    }

    NoPast RunPast(std::uint64_t, WayRoundRules::Way const&) const { return runs ? NoPast::None : NoPast::Off; }

    std::uint32_t JudgeAll()
    {
        asksAll = true;
        return 0;
    }

    // The route's first piece, as far as the rule asks its ground, has no wall in it
    bool RouteOpen() const
    {
        Spot const& on =
            *std::find_if(route.begin(), route.end() - 1, [&](Spot const& at) { return Yards(at, bot) > 0.5f; });
        float const length = std::max(Yards(bot, on), 0.01f);
        float const yards = std::min(length, WayRoundRules::GROUND_AHEAD_YARDS);
        return Reach(bot, Between(bot, on, yards / length)) >= yards - 0.1f;
    }

    // §4's conditions, read here at each quarter yard: whether the bot may run past `creature`; 0: past whichever the
    // route comes nearest to. spare: the yards by which the two readings may differ
    bool MayPass(float spare, std::uint64_t creature = 0) const
    {
        std::array<float, WayRoundRules::CIRCLES_MAX> least;
        least.fill(NO_WAY);
        std::array<float, WayRoundRules::CIRCLES_MAX> last = least;
        float yards = 0.0f;
        for (std::size_t i = 0; i + 1 < route.size(); ++i)
        {
            float const length = Yards(route[i], route[i + 1]);
            for (float on = 0.0f; on < length + 0.25f && yards + on <= 85.0f; on += 0.25f)
                for (std::size_t c = 0; c < circles.size(); ++c)
                {
                    Spot const at = Between(route[i], route[i + 1], std::min(1.0f, on / length));
                    last[c] = Yards(at, circles[c].at) - circles[c].radius;
                    least[c] = std::min(least[c], last[c]);
                }
            yards += length;
        }
        float nearest = NO_WAY;
        for (std::size_t c = 0; c < circles.size(); ++c)
            if (known.count(circles[c].id))
                nearest = std::min(nearest, least[c]);
        int beside = 0;
        bool found = false;
        for (std::size_t c = 0; c < circles.size(); ++c)
        {
            if (!known.count(circles[c].id))
                continue;
            beside += least[c] < 3.0f - spare ? 1 : 0;
            if (least[c] > nearest + std::abs(spare) || (creature && circles[c].id != creature))
                continue;
            found = true;
            if (last[c] < 3.0f - spare)
                return false;
        }
        return found && beside < 2;
    }

    Creature* Of(std::uint64_t id)
    {
        for (Creature& creature : creatures)
            if (creature.circle.id == id)
                return &creature;
        return nullptr;
    }
};

// A follower behind a unit that walks ahead on a straight line, by the real search (AV.32)
struct Pursuit
{
    char const* name = "";
    std::vector<Circle> circles;
    float (*unit)(float seconds) = nullptr;  // where on the line it is
    bool follows = true;
    bool waits = true;    // it stands at the last open place for the unit
    bool arrives = true;  // it is with the unit in the end
};

void Pursue(Pursuit const& pursuit)
{
    constexpr std::uint32_t LAST_MS = 150000;
    Trip trip;
    for (Circle const& circle : pursuit.circles)
    {
        Creature& creature = trip.creatures.emplace_back();
        creature.circle = circle;
        creature.circle.id = trip.creatures.size();
    }
    int giveUps = 0;
    int waits = 0;
    std::uint32_t firstMs = 0;
    std::uint32_t openMs = 0;  // since the unit's place is open and the bot waits
    std::uint32_t slowestMs = 0;
    float nearest = NO_WAY;  // to a circle, over the walk; the wait's nearest and farthest
    float waitNear = NO_WAY;
    float waitFar = 0.0f;
    float leastCost = NO_WAY;  // no way is shorter than the straight line
    WalkOut out;
    auto const edge = [&trip](Spot const& at)
    {
        float least = NO_WAY;
        for (Creature const& creature : trip.creatures)
            least = std::min(least, WayRoundRules::EdgeAt(creature.circle, at, 0.0f));
        return least;
    };
    bool waited = false;
    for (std::uint32_t ms = 0; ms < LAST_MS; ms += TICK_MS)
    {
        Spot const unit{pursuit.unit(static_cast<float>(ms) / 1000.0f), 0.0f, 0.0f};
        trip.path = {trip.bot, unit};
        trip.Ground();
        WalkIn in = trip.In(ms + 1);
        in.unit = pursuit.follows ? 5 : 0;
        std::size_t const before = allocations;
        out = Step(trip.state, in, trip);
        Check(1, allocations == before, "a follower's step allocates");
        leastCost = std::min(leastCost, Yards(trip.bot, unit) - trip.state.unitYards);
        if (out.leastCost < NO_WAY)
            Check(2, out.leastCost >= leastCost - 1.0f, "the yards cut off are no cost", out.leastCost, leastCost);
        if (out.answer == Answer::GiveUp)
        {
            if (!giveUps++)
                firstMs = ms;
            break;
        }
        // The looks after a way round is lost are no wait for the unit
        bool const waiting = out.answer == Answer::Wait && out.why != Why::CutShort;
        if (waiting)
        {
            Check(3, out.why == Why::UnitShut && pursuit.follows, "a wait that is not for the unit",
                  static_cast<float>(out.why));
            waits += !waited;
            waitNear = std::min(waitNear, edge(trip.bot));
            waitFar = std::max(waitFar, edge(trip.bot));
        }
        waited = waiting;
        openMs = waiting && edge(unit) > WayRoundRules::CELL_MARGIN_YARDS ? openMs + TICK_MS : 0;
        slowestMs = std::max(slowestMs, openMs);
        nearest = std::min(nearest, edge(trip.bot));
        Spot const aim = out.answer == Answer::Nothing ? unit : out.aim;
        float const left = Yards(trip.bot, aim);
        if (!waiting && left > 0.0f && Yards(trip.bot, unit) > 2.0f)
            trip.bot = Between(trip.bot, aim, std::min(1.0f, SPEED * TICK_MS / 1000.0f / left));
    }
    Spot const last{pursuit.unit(static_cast<float>(LAST_MS) / 1000.0f), 0.0f, 0.0f};
    if (!quiet)
        std::printf(
            "follower, %s: gave up %d, %d waits %.1f to %.1f yd outside, goes on after %.1f s, nearest %.1f yd, "
            "%.0f yd from its unit at the end\n",
            pursuit.name, giveUps, waits, waits ? waitNear : 0.0f, waitFar, static_cast<float>(slowestMs) / 1000.0f,
            nearest, Yards(trip.bot, last));
    Check(7, nearest >= 0.0f, "a follower walks into a reach", nearest);
    if (!pursuit.follows)
    {
        Check(2, giveUps == 1 && !waits, "a walk to a shut end does not end", static_cast<float>(waits));
        return;
    }
    Check(4, !giveUps, "a follower gives up", static_cast<float>(firstMs));
    Check(3, waits == (pursuit.waits ? 1 : 0), "not one wait for the unit", static_cast<float>(waits));
    if (waits)
        Check(2, waitNear >= WAIT_KEEP_YARDS && waitFar <= WAIT_KEEP_YARDS + UNIT_PLACE_YARDS,
              "a follower waits elsewhere than 5 to 8 yd outside", waitNear, waitFar);
    Check(4, slowestMs <= WayRoundRules::ASK_MS + TICK_MS, "a follower waits on when there is a way",
          static_cast<float>(slowestMs));
    if (pursuit.arrives)
        Check(2, Yards(trip.bot, last) <= 3.0f, "a follower does not come to its unit", Yards(trip.bot, last));
}

void Pursuits()
{
    place = "a follower";
    world = 0;
    // 50 yd ahead, as fast as the bot; it stands at 150 for a minute, then goes to 300
    auto const stands = [](float s)
    { return s < 60.0f ? std::min(150.0f, 50.0f + SPEED * s) : std::min(300.0f, 150.0f + SPEED * (s - 60.0f)); };
    auto const paces = [](float s)
    { return 50.0f + SPEED * s < 150.0f ? 50.0f + SPEED * s : 150.0f + 6.0f * std::sin(s / 2.0f); };
    auto const through = [](float s) { return std::min(300.0f, 50.0f + SPEED * s); };
    for (Pursuit const& pursuit :
         {Pursuit{"the unit stands in a reach for a while", {ReachAt(150.0f, 0.0f, 25.0f)}, stands},
          Pursuit{"the unit walks through a reach", {ReachAt(150.0f, 0.0f, 25.0f)}, through, true, false},
          Pursuit{"a second reach on the way", {ReachAt(150.0f, 0.0f, 25.0f), ReachAt(95.0f, 5.0f, 20.0f)}, stands},
          Pursuit{"the unit paces in a reach", {ReachAt(150.0f, 0.0f, 25.0f)}, paces, true, true, false},
          Pursuit{"the unit stands where two may be fought",
                  {ReachAt(145.0f, 0.0f, 20.0f, Entry::Fight), ReachAt(155.0f, 0.0f, 20.0f, Entry::Fight)},
                  stands},
          Pursuit{"no unit, the same goal", {ReachAt(150.0f, 0.0f, 25.0f)}, [](float) { return 150.0f; }, false}})
    {
        ++world;
        Pursue(pursuit);
    }
}

Trip Make(Dice& dice, Kind const& kind)
{
    Trip trip;
    trip.runs = kind.runs;
    float const length = dice.In(kind.nearest, kind.farthest);
    trip.path = {Spot{},
                 {length * 0.35f, dice.In(-8.0f, 8.0f), 0.0f},
                 {length * 0.7f, dice.In(-8.0f, 8.0f), 0.0f},
                 {length, 0.0f, 0.0f}};
    if (kind.runs)
    {
        float x = dice.In(30.0f, 50.0f);
        while (x < length - 25.0f)
        {
            Creature creature;
            creature.circle.id = trip.creatures.size() + 1;
            creature.circle.at = {x, dice.In(-3.0f, 3.0f), 0.0f};
            creature.circle.radius = dice.In(15.0f, 20.0f);
            trip.creatures.push_back(creature);
            x += dice.In(35.0f, 130.0f);
        }
        trip.walls = {{{-20.0f, -13.0f, 0.0f}, {length + 20.0f, -13.0f, 0.0f}},
                      {{-20.0f, 13.0f, 0.0f}, {length + 20.0f, 13.0f, 0.0f}}};
        return trip;
    }
    int const circles = 2 + dice.Of(kind.circles);
    for (int tries = 0; static_cast<int>(trip.creatures.size()) < circles && tries < 300; ++tries)
    {
        Creature creature;
        Circle& circle = creature.circle;
        circle.id = trip.creatures.size() + 1;
        circle.at = {dice.In(-10.0f, length + 15.0f), dice.In(-32.0f, 32.0f), 0.0f};
        circle.radius = dice.In(6.0f, 20.0f);
        if (Yards(circle.at, trip.bot) < circle.radius + 2.0f)
            continue;
        if (kind.fights && dice.Of(kind.fights) == 0)
        {
            circle.entry = Entry::Fight;
            circle.fightSeconds = dice.In(8.0f, 20.0f);
        }
        if (kind.moves && dice.Of(kind.moves) == 0)
            creature.habit = kind.habit;
        creature.homeAt = creature.to = circle.at;
        creature.evades = kind.evades;
        trip.creatures.push_back(creature);
    }
    for (int i = 0; i < kind.walls; ++i)
    {
        Spot const a{dice.In(0.0f, length), dice.In(-30.0f, 30.0f), 0.0f};
        float const turn = dice.In(0.0f, 6.283f);
        float const yards = dice.In(5.0f, 25.0f);
        trip.walls.push_back({a, {a.x + std::cos(turn) * yards, a.y + std::sin(turn) * yards, 0.0f}});
        bool clear = true;
        for (std::size_t p = 0; p + 1 < trip.path.size(); ++p)
            clear = clear && trip.Reach(trip.path[p], trip.path[p + 1]) >= Yards(trip.path[p], trip.path[p + 1]);
        if (!clear)
            trip.walls.pop_back();
    }
    return trip;
}

void MoveCreatures(Dice& dice, Trip& trip, WalkOut const& out)
{
    constexpr float SECONDS = static_cast<float>(TICK_MS) / 1000.0f;
    for (Creature& creature : trip.creatures)
    {
        if (creature.dead || creature.habit == Habit::Stands)
            continue;
        Spot& at = creature.circle.at;
        float speed = 2.5f;
        if (creature.habit == Habit::Closes)
        {
            // Onto the bot's way, never onto the bot
            speed = SPEED;
            float const keep = creature.circle.radius + 2.0f;
            float const ahead = std::max(Yards(trip.bot, out.aim), 0.1f);
            creature.to = Between(trip.bot, out.aim, (keep + 1.0f) / ahead);
        }
        else if (Yards(at, creature.to) < 0.5f)
        {
            if (creature.habit == Habit::Wanders && dice.Of(30))
                continue;  // it pauses
            creature.to = {creature.homeAt.x + dice.In(-14.0f, 14.0f), creature.homeAt.y + dice.In(-14.0f, 14.0f),
                           0.0f};
        }
        float const left = Yards(at, creature.to);
        if (left < 0.01f)
            continue;
        Spot const next = Between(at, creature.to, std::min(1.0f, speed * SECONDS / left));
        if (creature.habit != Habit::Closes || Yards(next, trip.bot) > creature.circle.radius + 0.5f)
            at = next;
    }
}

// The way that is walked for the next look enters nobody's circle but the one it goes to fight
void CheckKept(Trip const& trip, WalkIn const& in, WalkOut const& out)
{
    constexpr float NEXT_YARDS = SPEED * static_cast<float>(WATCH_MS) / 1000.0f;
    constexpr float SLACK = 0.3f;  // the rule looks at each yard of the way
    constexpr float STEP = 0.5f;
    float const length = Yards(trip.bot, out.aim);
    // The first yards in the circle of each creature on the way, NO_WAY for none
    std::array<float, WayRoundRules::CIRCLES_MAX> enters;
    enters.fill(NO_WAY);
    float fight = NO_WAY;
    bool stands = false;
    for (std::size_t c = 0; c < in.way.circleCount; ++c)
    {
        Circle const& circle = in.way.circles[c];
        bool const goes = out.answer == Answer::Fight && circle.id == out.creature;
        float const slack = goes ? BESIDE_YARDS + SLACK : -SLACK;
        float const until = std::min(length, goes ? NEXT_YARDS + 1.0f + STEP : NEXT_YARDS);
        for (float yards = 0.0f; yards <= until && enters[c] == NO_WAY; yards += STEP)
            if (WayRoundRules::EdgeAt(circle, Between(trip.bot, out.aim, length > 0.0f ? yards / length : 0.0f),
                                      yards / SPEED) < slack)
                enters[c] = yards;
        if (goes)
            fight = enters[c];
        else
            stands = stands || (trip.known.count(circle.id) && WayRoundRules::EdgeAt(circle, trip.bot, 0.0f) < 0.0f);
    }
    for (std::size_t c = 0; c < in.way.circleCount; ++c)
    {
        Circle const& circle = in.way.circles[c];
        // On its way out of one circle a bot may touch another it stands beside
        float const edge = WayRoundRules::EdgeAt(circle, trip.bot, 0.0f);
        if (!trip.known.count(circle.id) || circle.id == out.creature ||
            edge < (stands ? WayRoundRules::CELL_MARGIN_YARDS : 0.0f))
            continue;
        Check(7, enters[c] == NO_WAY || enters[c] + 1.0f + STEP >= fight, "a walk into a circle", enters[c],
              static_cast<float>(circle.id));
    }
}

// The looks cut short on a walked way: it is kept while no circle that is shut now lies on it, which the stop would
// keep the bot out of, and only then
void CheckKeptWay(Trip const& trip, WalkIn const& in, WalkState const& before, WalkOut const& out)
{
    constexpr float SLACK = 0.3f;
    constexpr float STEP = 0.5f;
    bool const walked = (before.answer == Answer::Round || before.answer == Answer::Fight) && Found(before.found);
    if (!out.asked || !walked || !(out.kept || out.why == Why::CutShort) || (before.struck & Bit(before.answer)))
        return;
    WayRoundRules::Way const& way = before.found.way;
    bool enters = false;  // clearly
    bool close = false;   // or nearly
    for (Circle const& circle : trip.circles)
    {
        if (!trip.known.count(circle.id) || !WayRoundRules::InSight(in.way, circle) ||
            WayRoundRules::EdgeAt(circle, trip.bot, 0.0f) < 0.0f)
            continue;
        bool const shut = circle.entry == Entry::Shut || (before.struck & Bit(Answer::Fight));
        Spot from = trip.bot;
        float yards = 0.0f;
        for (std::size_t i = std::max(before.ahead, NextOn(way, trip.bot)); i < way.count; ++i)
        {
            float const length = Yards(from, way.points[i]);
            for (float along = 0.0f; along <= length; along += STEP)
            {
                float const edge =
                    WayRoundRules::EdgeAt(circle, Between(from, way.points[i], length > 0.0f ? along / length : 0.0f),
                                          (yards + along) / SPEED);
                enters = enters || (shut && edge < -SLACK);
                close = close || edge < BESIDE_YARDS + SLACK;
            }
            yards += length;
            from = way.points[i];
        }
    }
    if (out.kept)
        Check(7, !enters, "a kept way enters a shut circle", static_cast<float>(before.answer));
    else if (before.answer == Answer::Round)
        Check(4, close, "a bot stops though its way is open", static_cast<float>(before.answer));
}

// AV.48: a bot that ran past one creature as `before` was left, and stands in its circle or within the margin the
// search counts as inside, still runs past it
void CheckHeld(Trip const& trip, WalkIn const& in, WalkState const& before, WalkOut const& out)
{
    if (before.answer != Answer::RunPast || (before.struck & Bit(Answer::RunPast)) ||
        before.pastMs + TICK_MS >= PROGRESS_MS)
        return;
    std::vector<Circle> circles = trip.circles;
    bool inside = false;
    for (Circle& circle : circles)
    {
        if (!trip.known.count(circle.id))
            circle.entry = Entry::Unseen;
        else if (WayRoundRules::EdgeAt(circle, trip.bot, 0.0f) < WayRoundRules::CELL_MARGIN_YARDS)
        {
            if (circle.id != before.creature)
                return;
            inside = true;
        }
    }
    WayRoundRules::Input way = in.way;
    way.circles = circles.data();
    std::size_t const ahead = std::max(before.ahead, NextOn(before.found.way, trip.bot));
    Entered const entered = EnteredBy(way, before.found.way, ahead, 0, before.creature);
    if (inside && !entered.shut && !entered.fight)
        Check(9, out.answer == Answer::RunPast && out.creature == before.creature,
              "another answer inside the circle it runs through", static_cast<float>(out.answer),
              static_cast<float>(before.creature));
}

// The same step with only the circles judged that WalkChoiceRules::Reads names: one that is not says the opposite, and
// that it does not move, until the step has it judged
struct Unjudged
{
    Trip& trip;
    std::array<Circle, WayRoundRules::CIRCLES_MAX> circles{};
    std::uint32_t moves = 0;
    int left = 0;

    explicit Unjudged(Trip& of, WalkIn& in) : trip(of), moves(in.moves)
    {
        std::copy_n(in.way.circles, in.way.circleCount, circles.begin());
        for (std::size_t c = 0; c < in.way.circleCount; ++c)
        {
            if (in.players >> c & 1u || trip.judged.count(circles[c].id))
                continue;
            ++left;
            circles[c].entry = circles[c].entry == Entry::Fight ? Entry::Shut : Entry::Fight;
            circles[c].fightSeconds = 1.0f;
            in.moves &= ~(1u << c);
        }
        in.way.circles = circles.data();
    }

    float Ground(Spot const& a, Spot const& b) const { return trip.Ground(a, b); }
    WayRoundRules::Answer Way(WayRoundRules::Input const& in, WayRoundRules::Walk& walk) { return trip.Way(in, walk); }
    NoPast RunPast(std::uint64_t id, WayRoundRules::Way const& way) const { return trip.RunPast(id, way); }

    std::uint32_t JudgeAll()
    {
        for (std::size_t c = 0; c < trip.circles.size(); ++c)
            circles[c] = trip.circles[c];
        return moves;
    }
};

// What the marks of this step hold, as MarkCircles does it
void JudgeRead(Trip& trip, WalkIn const& in)
{
    if (in.busy != Busy::No)
        return;
    if (!trip.state.on || in.nowMs - trip.markedMs >= WATCH_MS)
    {
        trip.judged.clear();
        trip.markedMs = in.nowMs;
    }
    std::uint32_t const reads = Reads(trip.state, in, WATCH_MS - (in.nowMs - trip.markedMs));
    for (std::size_t c = 0; c < in.way.circleCount; ++c)
        if (reads >> c & 1u)
            trip.judged.insert(in.way.circles[c].id);
}

Walked Walk(Dice& dice, Kind const& kind, int worlds)
{
    place = kind.name;
    Walked walked;
    for (world = 0; world < worlds; ++world)
    {
        ++walked.worlds;
        Trip trip = Make(dice, kind);
        Witness witness;
        WalkOut out;
        out.aim = trip.path.back();
        float firstCost = NO_WAY;
        float anewCost = NO_WAY;  // the least at the first of the waits that count
        std::uint32_t clockMs = 0;
        std::uint32_t busyMs = 0;
        std::uint32_t const stuckMs = kind.stuck ? 1000u * static_cast<std::uint32_t>(dice.Of(15)) : 0xFFFFFFFFu;
        std::uint32_t boundMs = 60000;
        if (kind.runs)  // C2 without a way: the walk itself, and a wait, a stand and a flight each 10 yd
            boundMs =
                static_cast<std::uint32_t>(Yards(trip.path.front(), trip.path.back()) / PROGRESS_YARDS * 25000.0f);
        std::uint32_t runMs = 0;     // of a flight from one it ran past
        std::uint32_t noticeMs = 0;  // until that one notices the bot in its circle, later than the circle says
        std::uint64_t notices = 0;
        bool ended = false;
        for (std::uint32_t nowMs = 0; !ended; nowMs += TICK_MS)
        {
            trip.Ground();
            WalkIn in = trip.In(nowMs);
            if (noticeMs && !busyMs)
            {
                if (WayRoundRules::EdgeAt(trip.Of(notices)->circle, trip.bot, 0.0f) >= 0.0f)
                    noticeMs = 0;
                else if (!(noticeMs -= TICK_MS))
                {
                    runMs = 8000;
                    out.creature = notices;
                }
            }
            Creature* foe = nullptr;
            if (out.answer == Answer::Fight || out.answer == Answer::RunPast)
                foe = trip.Of(out.creature);
            if (runMs)
            {
                runMs -= TICK_MS;
                in.busy = Busy::Fights;
                in.attacker = out.creature;
            }
            else if (busyMs)
            {
                busyMs -= TICK_MS;
                in.busy = Busy::Fights;
                in.attacker = out.creature;
                if (!busyMs && foe)
                    foe->dead = true;
            }
            else
                clockMs += TICK_MS;

            bool const replays = dice.Of(8) == 0;
            WalkState again = trip.state;
            std::unique_ptr<WayRoundRules::Floor> const floor =
                replays ? std::make_unique<WayRoundRules::Floor>(*trip.floor) : nullptr;
            float const leastBefore = trip.state.leastCost;
            WalkState const stateBefore = trip.state;
            trip.searches = 0;
            JudgeRead(trip, in);
            trip.asksAll = false;
            std::size_t const before = allocations;
            out = Step(trip.state, in, trip);
            Check(1, allocations == before, "a step allocates");
            WayRoundRules::Answer const said = trip.said;
            int const searches = trip.searches;
            if (replays)
            {
                bool const asksAll = trip.asksAll;
                WalkState fewer = again;
                WayRoundRules::Floor const fresh = *floor;
                std::swap(*trip.floor, *floor);
                WalkOut const same = Step(again, in, trip);
                Check(6, Same(out, same), "the same facts, another answer", static_cast<float>(out.answer),
                      static_cast<float>(same.answer));
                *trip.floor = fresh;
                WalkIn read = in;
                Unjudged asks(trip, read);
                WalkOut const judged = Step(fewer, read, asks);
                Check(6, Same(out, judged) && out.asked == judged.asked && out.kept == judged.kept,
                      "judging what is read alone, another answer", static_cast<float>(out.answer),
                      static_cast<float>(judged.answer));
                walked.unjudged += asks.left;
                walked.forced += asks.left && asksAll;
                std::swap(*trip.floor, *floor);
                trip.asksAll = asksAll;
            }
            if (trip.asksAll)
                for (Circle const& circle : trip.circles)
                    trip.judged.insert(circle.id);
            if (in.busy != Busy::No && runMs)
            {
                // The flight goes on along the route
                Spot const& on = *std::find_if(trip.route.begin(), trip.route.end() - 1,
                                               [&](Spot const& at) { return Yards(at, trip.bot) > 0.5f; });
                if (float const yards = Yards(trip.bot, on); yards > 0.0f)
                    trip.bot = Between(trip.bot, on, std::min(1.0f, SPEED * TICK_MS / 1000.0f / yards));
            }
            if (busyMs || in.busy != Busy::No)
                continue;
            CheckHeld(trip, in, stateBefore, out);
            Check(K5, out.why != Why::Threat && !out.straight, "a player's answer without a player");
            if (out.asked && kind.runs)
            {
                constexpr float SPARE = 0.3f;
                Check(9, out.answer != Answer::RunPast || trip.MayPass(SPARE, out.creature),
                      "a run past against the conditions", static_cast<float>(out.creature));
                Check(9,
                      out.answer != Answer::GiveUp || !trip.MayPass(-SPARE) || !trip.RouteOpen() ||
                          out.noPast == NoPast::Struck,
                      "given up though a run past holds", static_cast<float>(out.noPast));
            }
            // The waits count anew 25 yd farther along the way
            if (witness.standAllMs && std::min(leastBefore, trip.state.leastCost) <= anewCost - WAIT_ANEW_YARDS &&
                anewCost < NO_WAY && out.asked && !Found(said))
                witness.standAllMs = 0;
            CheckTable(in, trip.state, out, said, stateBefore, searches, witness);
            CheckKeptWay(trip, in, stateBefore, out);
            walked.kept += out.kept;
            if (out.answer == Answer::Wait)
            {
                if (!witness.standAllMs || anewCost == NO_WAY)
                    anewCost = trip.state.leastCost;
                witness.standAllMs += TICK_MS;
                walked.stood += TICK_MS / 1000.0;
            }
            if (out.asked)
            {
                ++walked.questions;
                walked.none += said.result == Result::None;
                walked.bounds += said.result == Result::Bounds;
                Check(2, trip.state.leastCost <= leastBefore, "the least cost left rises", trip.state.leastCost,
                      leastBefore);
            }
            if (firstCost == NO_WAY && trip.state.leastCost < NO_WAY)
            {
                // Each 10 yd at most two answers struck; each 25 yd the waits; looks after a search cut short beside
                firstCost = trip.state.leastCost;
                float const falls = firstCost / PROGRESS_YARDS + 1.0f;
                float const waits = firstCost / WAIT_ANEW_YARDS + 2.0f;
                boundMs = clockMs + static_cast<std::uint32_t>(falls * 3.0f * 2.0f * (PROGRESS_MS + 2500.0f) +
                                                               waits * (WAIT_ALL_MS + 2500.0f));
            }

            bool const walks = out.answer == Answer::Round || out.answer == Answer::Fight;
            if (walks && trip.state.lookMs == WATCH_MS)
                CheckKept(trip, in, out);
            if (out.answer == Answer::GiveUp)
            {
                ++walked.gaveUp;
                ++walked.ends[out.why];
                ended = true;
            }
            else if (Yards(trip.bot, trip.path.back()) <= THERE_YARDS)
            {
                ++walked.arrived;
                ended = true;
            }
            else if (clockMs > boundMs)
                break;

            // Under the way each step is steering's to refuse; it keeps out of the circles
            Spot aim = out.aim;
            if (out.answer == Answer::Nothing)
                aim = *std::find_if(trip.route.begin(), trip.route.end() - 1,
                                    [&](Spot const& at) { return Yards(at, trip.bot) > 0.5f; });
            float const left = Yards(trip.bot, aim);
            if (out.answer == Answer::Wait || left <= 0.0f)
            {
                MoveCreatures(dice, trip, out);
                continue;
            }
            Spot const next = Between(trip.bot, aim, std::min(1.0f, SPEED * TICK_MS / 1000.0f / left));
            bool refused = walks && clockMs > stuckMs;
            for (Circle const& circle : trip.circles)
            {
                if (WayRoundRules::EdgeAt(circle, trip.bot, 0.0f) < 0.0f || Yards(next, circle.at) >= circle.radius)
                    continue;
                Creature* const met = trip.Of(circle.id);
                if (circle.id == out.creature && out.answer == Answer::RunPast)
                {
                    notices = circle.id;
                    noticeMs = TICK_MS * static_cast<std::uint32_t>(dice.Of(31));
                    if (!noticeMs)
                        runMs = 8000;
                    ++walked.passed;
                    continue;
                }
                if (circle.id == out.creature && !met->evades && !refused)
                {
                    busyMs = static_cast<std::uint32_t>(met->circle.fightSeconds) * 1000;
                    ++walked.fought;
                }
                refused = refused || trip.known.count(circle.id);
            }
            if (!refused)
                trip.bot = next;
            MoveCreatures(dice, trip, out);
        }
        Check(2, ended, "a walk without an end", static_cast<float>(clockMs) / 1000.0f,
              static_cast<float>(boundMs) / 1000.0f);
        walked.seconds += clockMs / 1000.0;
        walked.nearest = std::max(walked.nearest, static_cast<float>(clockMs) / static_cast<float>(boundMs));
    }
    return walked;
}

// ---- The way and the layer: the real search, the real SteeringRules::Decide, made-up hills

constexpr std::uint8_t WALK_RANK = 3;

enum class Layer : std::uint8_t
{
    Off,       // no creature keeps the bot off: the way alone
    AsBuilt,   // as Steering.cpp has it
    LeftRoute  // wrong: heights along the route the bot left
};
Layer layer = Layer::AsBuilt;

struct Hills
{
    float (*height)(Hills const& hills, float x, float y) = nullptr;
    // What `height` reads
    float high = 0.0f;
    float wide = 0.0f;
    float along = 0.0f;
    float side = 0.0f;
    float tilt = 0.0f;
    float edge = 0.0f;
    bool up = false;

    float goalY = 100.0f;
    float reach = 32.0f;
    float petYards = 0.0f;
    std::vector<Spot> creatures{};

    static constexpr float BAND_YARDS = 6.0f;
    float At(float x, float y) const { return height ? height(*this, x, y) : 0.0f; }
    Spot On(float x, float y) const { return {x, y, At(x, y)}; }
};

struct Crossed
{
    bool arrived = false;
    float stood = 0.0f;       // the longest stand, in seconds
    float nearest = 1000.0f;  // to a reach, inside the creature's band
};

void HillFloor(Hills const& hills, Spot const& bot, WayRoundRules::Floor& floor)
{
    constexpr int HALF = WayRoundRules::FLOOR_HALF;
    std::vector<WayRoundRules::FloorPoint> points;
    int const i = WayRoundRules::Floor::Index(bot.x);
    int const j = WayRoundRules::Floor::Index(bot.y);
    for (int a = -HALF; a <= HALF; ++a)
        for (int b = -HALF; b <= HALF; ++b)
        {
            Spot const at = hills.On(static_cast<float>(i + a) * WayRoundRules::FLOOR_STEP_YARDS,
                                     static_cast<float>(j + b) * WayRoundRules::FLOOR_STEP_YARDS);
            if (Yards(at, bot) <= WayRoundRules::FLOOR_RADIUS_YARDS)
                points.push_back({at, 1});
        }
    floor.Build(bot, points.data(), points.size());
}

std::vector<Circle> CirclesOf(Hills const& hills)
{
    std::vector<Circle> circles;
    for (Spot const& at : hills.creatures)
    {
        AwarenessRules::Seen seen;
        seen.guid = circles.size() + 1;
        seen.x = at.x;
        seen.y = at.y;
        seen.z = at.z;
        seen.reachYards = hills.reach;
        seen.bandYards = Hills::BAND_YARDS;
        circles.push_back(WayCircleRules::CircleOf(seen, nullptr, 0.0f, hills.petYards));
    }
    return circles;
}

// The near picture as FillNear makes it while the walk source holds the bot
std::vector<SteeringRules::Unit> UnitsOf(Hills const& hills, Trip const& trip)
{
    std::array<Spot, SteeringRules::WAY_POINTS> places{};
    std::size_t placeCount = PlacesAhead(trip.state, trip.bot, places);
    if (layer == Layer::LeftRoute)
    {
        placeCount = std::min(trip.route.size(), places.size());
        std::copy_n(trip.route.begin(), placeCount, places.begin());
    }
    std::array<SteeringRules::Point, SteeringRules::WAY_POINTS> points{};
    std::array<float, SteeringRules::WAY_POINTS> heights{};
    for (std::size_t i = 0; i < placeCount; ++i)
    {
        points[i] = {places[i].x, places[i].y};
        heights[i] = places[i].z;
    }
    std::vector<SteeringRules::Unit> units;
    for (Circle const& circle : trip.circles)
    {
        SteeringRules::Unit unit;
        unit.id = circle.id;
        unit.side = SteeringRules::Side::Enemy;
        unit.x = circle.at.x;
        unit.y = circle.at.y;
        unit.z = circle.at.z;
        unit.aggroReach = hills.reach;
        unit.bandYards = Hills::BAND_YARDS;
        unit.heightToBot = SteeringRules::HeightToWay({unit.x, unit.y}, unit.z,
                                                      hills.reach + SteeringRules::AGGRO_MARGIN_YARDS + hills.petYards,
                                                      points.data(), heights.data(), placeCount);
        if (layer != Layer::Off)
            units.push_back(unit);
    }
    return units;
}

SteeringRules::Output Decided(Hills const& hills, Trip const& trip, std::vector<SteeringRules::Unit> const& units,
                              SteeringRules::Entry const* entries, std::size_t entryCount, std::uint32_t nowMs,
                              SteeringRules::Memory const& memory)
{
    SteeringRules::Input input;
    input.bot.x = trip.bot.x;
    input.bot.y = trip.bot.y;
    input.bot.speed = SPEED;
    input.bot.petYards = hills.petYards;
    input.nowMs = nowMs;
    input.entries = entries;
    input.entryCount = entryCount;
    input.defaultRank = WALK_RANK - 1;
    input.units = units.data();
    input.unitCount = units.size();
    input.memory = memory;
    auto const ground = [&trip](float angle, float yards)
    {
        SteeringRules::GroundAnswer answer;
        answer.status = SteeringRules::Ground::Floor;
        answer.reached = yards;
        answer.endX = trip.bot.x + yards * std::cos(angle);
        answer.endY = trip.bot.y + yards * std::sin(angle);
        return answer;
    };
    return SteeringRules::Decide(input, ground);
}

// A walk from (0, 0) to (0, goalY), both on one straight route, among creatures the bot cannot take
Crossed Cross(Hills const& hills)
{
    constexpr std::uint32_t STEP_MS = 200;
    Crossed crossed;
    Trip trip;
    trip.bot = hills.On(0.0f, 0.0f);
    Spot const goal = hills.On(0.0f, hills.goalY);
    SteeringRules::Memory memory;
    std::vector<SteeringRules::WayEdge> edges;
    float stands = 0.0f;
    for (std::uint32_t ms = 0; ms < 90000; ms += STEP_MS)
    {
        if (!trip.floored || Yards(trip.floor->middle, trip.bot) > WayRoundRules::FLOOR_MOVE_YARDS)
            HillFloor(hills, trip.bot, *trip.floor);
        trip.floored = true;
        float const left = goal.y - trip.bot.y;
        trip.route.assign(1, trip.bot);
        for (float y = trip.bot.y + 4.0f; y < goal.y - 1.0f; y += std::max(4.0f, left / 40.0f))
            trip.route.push_back(hills.On(trip.bot.x * (goal.y - y) / std::max(left, 1.0f), y));
        trip.route.push_back(goal);
        trip.circles = CirclesOf(hills);
        WalkIn in;
        in.nowMs = ms + 1;
        in.way.bot = trip.bot;
        in.way.speed = SPEED;
        in.way.goal = goal;
        in.way.route = trip.route.data();
        in.way.routeCount = trip.route.size();
        in.way.circles = trip.circles.data();
        in.way.circleCount = trip.circles.size();
        WalkOut const out = Step(trip.state, in, trip);
        if (out.asked && !out.kept)
        {
            edges.clear();
            for (std::size_t c = 0; c < trip.circles.size(); ++c)
                edges.push_back({trip.circles[c].id, trip.state.found.leastEdge[c]});
        }
        if (out.answer == Answer::GiveUp)
            return crossed;

        bool const walks = out.answer == Answer::Round;
        SteeringRules::Point to{goal.x, goal.y};
        bool goes = out.answer == Answer::Nothing;
        if (walks)
        {
            // As FillNear and SetWalk do
            std::vector<SteeringRules::Unit> const units = UnitsOf(hills, trip);
            for (std::size_t c = 0; c < edges.size(); ++c)
                edges[c].passed = WayRoundRules::PassedAtHeight(trip.circles[c], *trip.floor, trip.bot, out.aim);
            std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
            std::size_t const count = SteeringRules::WayEntries({out.aim.x, out.aim.y}, edges.data(), edges.size(),
                                                                WALK_RANK, entries.data(), entries.size());
            SteeringRules::Output const decided = Decided(hills, trip, units, entries.data(), count, in.nowMs, memory);
            memory = decided.memory;
            goes = decided.decision.move == SteeringRules::Move::Go;
            to = {decided.decision.endX, decided.decision.endY};
        }
        else
            memory = {};
        stands = goes ? 0.0f : stands + STEP_MS / 1000.0f;
        crossed.stood = std::max(crossed.stood, stands);
        float const far = std::hypot(to.x - trip.bot.x, to.y - trip.bot.y);
        if (goes && far > 0.0f)
        {
            float const share = std::min(1.0f, SPEED * STEP_MS / 1000.0f / far);
            trip.bot = hills.On(trip.bot.x + (to.x - trip.bot.x) * share, trip.bot.y + (to.y - trip.bot.y) * share);
        }
        for (Spot const& at : hills.creatures)
            if (std::abs(at.z - trip.bot.z) <= Hills::BAND_YARDS)
                crossed.nearest = std::min(crossed.nearest, Yards(at, trip.bot) - hills.reach);
        if (Yards(trip.bot, goal) < 2.0f)
        {
            crossed.arrived = true;
            return crossed;
        }
    }
    return crossed;
}

struct HillTally
{
    int walks = 0;
    int arrived = 0;
    float stood = 0.0f;
    float nearer = 0.0f;  // the most yards nearer inside a band than by the way alone

    void Add(Hills const& hills)
    {
        Crossed const crossed = Cross(hills);
        Layer const now = std::exchange(layer, Layer::Off);
        Crossed const alone = Cross(hills);
        layer = now;
        ++walks;
        arrived += crossed.arrived;
        stood = std::max(stood, crossed.stood);
        nearer = std::max(nearer, alone.nearest - crossed.nearest);
        Check(8, crossed.arrived, "the layer does not walk the way", hills.high, hills.along);
        Check(8, crossed.stood <= 2.0f, "a stand on a free way", crossed.stood, hills.high);
        Check(8, crossed.nearest >= alone.nearest - 0.5f, "the layer comes nearer than the way", crossed.nearest,
              alone.nearest);
    }

    void Print(char const* name) const
    {
        if (!quiet)
            std::printf(
                "%s: %d of %d arrived, the longest stand %.1f s, at most %.2f yd nearer than by the way alone\n", name,
                arrived, walks, stood, nearer);
    }
};

// A creature on a ridge that the route runs over; the way passes it on the low ground beside
float Ridge(Hills const& h, float x, float y)
{
    return h.high * std::exp(-x * x / (2.0f * h.wide * h.wide)) *
               std::exp(-(y - h.along) * (y - h.along) / (2.0f * 35.0f * 35.0f)) +
           h.tilt * x;
}

// High ground that falls away at `edge`; the creature beyond it on a mound as high. up: walked the other way
float Falls(Hills const& h, float x, float y)
{
    float const at = h.up ? h.goalY - y : y;
    float const off = (x - h.side) * (x - h.side) + (at - h.along) * (at - h.along);
    return h.high / (1.0f + std::exp((at - h.edge) / (h.wide / 2.0f))) + h.high * std::exp(-off / (2.0f * 9.0f * 9.0f));
}

void HillWalks()
{
    place = "a ridge";
    world = 0;
    HillTally ridges;
    for (float high : {9.0f, 12.0f, 15.0f})
        for (float wide : {14.0f, 18.0f, 22.0f})
            for (float side : {-6.0f, 0.0f, 6.0f})
                for (float along : {45.0f, 55.0f, 65.0f})
                    for (float tilt : {0.0f, 0.08f})
                    {
                        ++world;
                        Hills hills{Ridge, high, wide, along, side, tilt};
                        hills.goalY = 110.0f;
                        hills.creatures = {hills.On(side, along)};
                        ridges.Add(hills);
                    }
    ridges.Print("a creature on a ridge over the route");

    place = "falling ground";
    world = 0;
    HillTally falls;
    for (float high : {9.0f, 12.0f, 15.0f})
        for (float drop : {-2.0f, 0.0f, 3.0f, 6.0f})
            for (float steep : {4.0f, 6.0f, 9.0f})
                for (float side : {-6.0f, 0.0f, 6.0f})
                    for (bool up : {false, true})
                    {
                        ++world;
                        Hills hills{Falls, high, steep, 50.0f, side, 0.0f, 0.0f, up};
                        hills.edge = hills.along - hills.reach - drop;
                        hills.creatures = {hills.On(side, up ? hills.goalY - hills.along : hills.along)};
                        falls.Add(hills);
                    }
    falls.Print("ground that falls away beside a reach");
}

// Two creatures that leave a gap 72 yd wide between them, with a pet out
void PetGap()
{
    place = "a gap with a pet";
    world = 0;
    HillTally gaps;
    for (float gap : {72.0f, 74.0f, 76.0f})
    {
        ++world;
        Hills hills;
        hills.reach = 30.0f;
        hills.petYards = 3.5f;
        hills.creatures = {{8.0f + gap / 2.0f, 45.0f, 0.0f}, {8.0f - gap / 2.0f, 45.0f, 0.0f}};
        gaps.Add(hills);
    }
    // Too narrow for the pet: round the outside, no stand before it
    ++world;
    Hills narrow;
    narrow.reach = 30.0f;
    narrow.petYards = 3.5f;
    narrow.creatures = {{40.0f, 45.0f, 0.0f}, {-24.0f, 45.0f, 0.0f}};
    gaps.Add(narrow);
    gaps.Print("a gap with a pet out");
}

// One step by hand, 24 yd due north past a creature 12 yd up, whose circle is 20 yd wide
void PassedByHand()
{
    place = "a step by hand";
    world = 0;
    auto const passed = [](float (*height)(Hills const&, float, float), float side, float ahead)
    {
        ++world;
        Hills const hills{height};
        auto const floor = std::make_unique<WayRoundRules::Floor>();
        HillFloor(hills, hills.On(0.0f, 0.0f), *floor);
        Circle circle = ReachAt(side, ahead, 20.0f);
        circle.at.z = 12.0f;
        circle.bandYards = 6.0f;
        return WayRoundRules::PassedAtHeight(circle, *floor, hills.On(0.0f, 0.0f), hills.On(0.0f, 24.0f));
    };
    auto const flat = [](Hills const&, float, float) { return 0.0f; };
    auto const level = [](Hills const&, float, float) { return 12.0f; };
    // A hump on the way, as high as the creature: only the floor between the two ends shows it
    auto const hump = [](Hills const&, float, float y) { return std::max(0.0f, 12.0f - std::abs(y - 12.0f)); };
    Check(8, passed(flat, 15.0f, 12.0f), "a creature high above the step keeps the bot off");
    Check(8, passed(flat, 22.0f, 12.0f), "the layer's margin is not passed below it");
    Check(8, !passed(flat, 24.0f, 12.0f), "a creature the step does not come near is passed");
    Check(8, !passed(level, 15.0f, 12.0f), "a creature at the bot's height is passed");
    Check(8, !passed(hump, 15.0f, 12.0f), "a step that climbs into the band is passed");
}

// A bot that waits under a ridge, below the band of a creature on it. The route it left runs over the ridge
void WaitUnder()
{
    place = "a wait under a ridge";
    world = 1;
    Hills hills{Ridge, 12.0f, 10.0f, 40.0f};
    hills.creatures = {hills.On(0.0f, 40.0f)};
    Trip trip;
    trip.bot = hills.On(22.0f, 40.0f);
    trip.route = {trip.bot, hills.On(0.0f, 50.0f), hills.On(0.0f, 100.0f)};
    trip.circles = CirclesOf(hills);
    trip.state.answer = Answer::Wait;
    std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
    std::size_t const count =
        SteeringRules::WalkEntries({trip.bot.x, trip.bot.y}, nullptr, 0, WALK_RANK, entries.data(), entries.size());
    SteeringRules::Output const decided = Decided(hills, trip, UnitsOf(hills, trip), entries.data(), count, 1, {});
    Check(8, decided.decision.move != SteeringRules::Move::Go, "a wait below a creature is moved off");
}

// Two creatures to fight whose circles shut a corridor together (AX.16)
struct Fought
{
    bool arrived = false;
    bool gaveUp = false;
    std::vector<std::uint64_t> fights{};
    std::vector<Why> whys{};
    float nearest = NO_WAY;  // to the second's circle while the first lives
    float deepest = NO_WAY;  // to the first's
};

// begins: a fight starts once the bot is well inside the circle of the creature it goes to; else it never does
Fought TwoInARow(bool begins, float secondAt = 34.0f, float goalAt = 50.0f, float insideYards = 6.0f)
{
    constexpr std::uint32_t STEP_MS = 200;
    constexpr std::uint32_t FIGHT_MS = 5000;
    constexpr std::uint64_t FIRST = 1;
    constexpr std::uint64_t SECOND = 2;
    Hills const flat{};
    Spot const goal{0.0f, goalAt, 0.0f};
    Fought fought;
    Trip trip;
    trip.circles = {ReachAt(0.0f, 20.0f, 12.0f, Entry::Fight), ReachAt(0.0f, secondAt, 12.0f, Entry::Fight)};
    for (float const side : {-38.0f, 38.0f})
        for (float y = -10.0f; y <= 56.0f; y += 22.0f)
            trip.circles.push_back(ReachAt(side, y, 30.0f));
    for (std::size_t c = 0; c < trip.circles.size(); ++c)
        trip.circles[c].id = c + 1;
    SteeringRules::Memory memory;
    std::vector<SteeringRules::WayEdge> edges;
    std::uint64_t fights = 0;
    std::uint32_t busyMs = 0;
    for (std::uint32_t ms = 0; ms < 90000; ms += STEP_MS)
    {
        if (!trip.floored)
            HillFloor(flat, trip.bot, *trip.floor);
        trip.floored = true;
        if (busyMs && !(busyMs -= STEP_MS))
            std::erase_if(trip.circles, [&](Circle const& circle) { return circle.id == fights; });
        trip.route = {trip.bot, goal};
        WalkIn in;
        in.nowMs = ms + 1;
        in.busy = busyMs ? Busy::Fights : Busy::No;
        in.attacker = fights;
        in.way.bot = trip.bot;
        in.way.speed = SPEED;
        in.way.goal = goal;
        in.way.route = trip.route.data();
        in.way.routeCount = trip.route.size();
        in.way.circles = trip.circles.data();
        in.way.circleCount = trip.circles.size();
        WalkOut const out = Step(trip.state, in, trip);
        if (busyMs)
            continue;
        if (out.asked && !out.kept)
        {
            edges.clear();
            for (std::size_t c = 0; c < trip.circles.size(); ++c)
                edges.push_back({trip.circles[c].id, trip.state.found.leastEdge[c]});
        }
        if (out.answer == Answer::GiveUp)
        {
            fought.gaveUp = true;
            return fought;
        }
        if (out.answer == Answer::Wait)
            continue;

        auto const foe = std::ranges::find(trip.circles, out.creature, &Circle::id);
        bool const goes = out.answer == Answer::Fight && foe != trip.circles.end();
        if (goes && (fought.fights.empty() || fought.fights.back() != out.creature))
        {
            fought.fights.push_back(out.creature);
            fought.whys.push_back(out.why);
        }
        if (goes && begins && Yards(trip.bot, foe->at) <= foe->radius - insideYards)
        {
            fights = out.creature;
            busyMs = FIGHT_MS;
            memory = {};
            continue;
        }
        // The creature to fight has no keep-out, every other one keeps its own (SetWalk)
        std::vector<SteeringRules::Unit> units;
        for (Circle const& circle : trip.circles)
        {
            if (goes && circle.id == out.creature)
                continue;
            SteeringRules::Unit unit;
            unit.id = circle.id;
            unit.side = SteeringRules::Side::Enemy;
            unit.x = circle.at.x;
            unit.y = circle.at.y;
            unit.aggroReach = circle.radius;
            unit.bandYards = Hills::BAND_YARDS;
            units.push_back(unit);
        }
        std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
        Spot const aim = out.answer == Answer::Nothing ? goal : out.aim;
        std::size_t const count = SteeringRules::WayEntries({aim.x, aim.y}, edges.data(), edges.size(), WALK_RANK,
                                                            entries.data(), entries.size());
        SteeringRules::Output const decided = Decided(flat, trip, units, entries.data(), count, in.nowMs, memory);
        memory = decided.memory;
        float const far = std::hypot(decided.decision.endX - trip.bot.x, decided.decision.endY - trip.bot.y);
        if (decided.decision.move == SteeringRules::Move::Go && far > 0.0f)
            trip.bot = Between(trip.bot, {decided.decision.endX, decided.decision.endY, 0.0f},
                               std::min(1.0f, SPEED * STEP_MS / 1000.0f / far));
        if (trip.circles.front().id == FIRST)
        {
            fought.deepest = std::min(fought.deepest, WayRoundRules::EdgeAt(trip.circles[0], trip.bot, 0.0f));
            fought.nearest = std::min(fought.nearest, WayRoundRules::EdgeAt(trip.circles[SECOND - 1], trip.bot, 0.0f));
        }
        if (Yards(trip.bot, goal) < 2.0f)
        {
            fought.arrived = true;
            return fought;
        }
    }
    return fought;
}

void OneByOne()
{
    place = "two that shut the way";
    world = 1;
    Fought const both = TwoInARow(true);
    Check(8, both.fights == std::vector<std::uint64_t>{1, 2} && both.arrived, "two in a row are not fought one by one",
          static_cast<float>(both.fights.size()), both.arrived ? 1.0f : 0.0f);
    Check(8, both.whys == std::vector<Why>{Why::Enters, Why::Enters}, "the first of two is not named so");
    Check(8, both.nearest > 1.0f, "within a yard of the second while the first lives", both.nearest);
    ++world;
    Fought const never = TwoInARow(false);
    Check(8, never.gaveUp && never.fights == std::vector<std::uint64_t>{1}, "a fight that never begins does not end",
          static_cast<float>(never.fights.size()));
    Check(8, never.deepest < 0.0f && never.nearest > 1.0f, "a walk on into the second's circle", never.nearest,
          never.deepest);
}

// Two that stand in each other's circle, the goal beyond both or in both (AX.16)
void Together()
{
    place = "two together";
    world = 0;
    for (float const goalAt : {50.0f, 23.0f})
    {
        ++world;
        Fought const both = TwoInARow(true, 26.0f, goalAt, 2.0f);
        Check(8, both.fights == std::vector<std::uint64_t>{1, 2} && both.arrived, "two together are not fought",
              static_cast<float>(both.fights.size()), goalAt);
        Check(8, both.nearest > 1.0f, "within a yard of the second of two together", both.nearest, goalAt);
        Fought const never = TwoInARow(false, 26.0f, goalAt, 2.0f);
        Check(8, never.gaveUp && never.fights == std::vector<std::uint64_t>{1}, "a fight with two together has no end",
              static_cast<float>(never.fights.size()), goalAt);
        Check(8, never.nearest > 1.0f, "a walk on into the second of two together", never.nearest, goalAt);
    }
}

// A bot that stands in the first one's circle with no fight answered yet, as after a fight beside it: the first is the
// one to fight, never the second out of the first one's circle
void FirstFromInside()
{
    place = "inside the first of two";
    world = 0;
    for (float const y : {9.0f, 13.0f, 18.0f, 21.0f})
    {
        ++world;
        Trip trip;
        Spot const goal{0.0f, 50.0f, 0.0f};
        trip.circles = {ReachAt(0.0f, 20.0f, 12.0f, Entry::Fight), ReachAt(0.0f, 34.0f, 12.0f, Entry::Fight)};
        for (float const side : {-38.0f, 38.0f})
            for (float ahead = -10.0f; ahead <= 56.0f; ahead += 22.0f)
                trip.circles.push_back(ReachAt(side, ahead, 30.0f));
        for (std::size_t c = 0; c < trip.circles.size(); ++c)
            trip.circles[c].id = c + 1;
        trip.bot = {0.0f, y, 0.0f};
        HillFloor(Hills{}, trip.bot, *trip.floor);
        trip.floored = true;
        trip.route = {trip.bot, goal};
        WalkIn in;
        in.nowMs = 1;
        in.way.bot = trip.bot;
        in.way.speed = SPEED;
        in.way.goal = goal;
        in.way.route = trip.route.data();
        in.way.routeCount = trip.route.size();
        in.way.circles = trip.circles.data();
        in.way.circleCount = trip.circles.size();
        WalkOut const out = Step(trip.state, in, trip);
        Check(7, out.answer == Answer::Fight && out.why == Why::Enters && out.creature == 1,
              "the second of two is fought out of the first one's circle", static_cast<float>(out.creature), y);
    }
}

// The flight of a run past as Awareness.cpp hands it to the layer, on a route north past a creature whose home lies on
// it. The bot runs from `bot`, the creature after it
struct Passed
{
    float north = 0.0f;  // how far on along the route it came
    float back = 0.0f;   // the farthest it went back
    int still = 0;       // steps in which it did not flee or stood
    int points = 0;      // passed
};

Passed RunFrom(Spot const& bot, Spot const& creature, std::uint32_t lastMs)
{
    constexpr std::uint32_t STEP_MS = 200;
    constexpr float CHASE = 8.0f;
    constexpr float REACH = 5.0f;
    using AwarenessRules::FlightKind;
    Hills const flat{};
    Trip trip;
    trip.bot = bot;
    std::array<Spot, 2> const route{Spot{}, Spot{0.0f, 200.0f, 0.0f}};
    AwarenessRules::Trail const trail = AwarenessRules::TrailAhead(0, std::span<Spot const>(route), 1);
    AwarenessRules::FlightChasers chasers;
    AwarenessRules::FlightChaser& chaser = chasers.units[chasers.count++];
    chaser.guid = 7;
    chaser.homeX = creature.x;
    chaser.homeY = creature.y;
    chaser.reachYards = REACH;
    SteeringRules::Unit unit;
    unit.id = 7;
    unit.x = unit.homeX = creature.x;
    unit.y = unit.homeY = creature.y;
    unit.aggroReach = 20.0f;
    unit.moving = unit.targetsBot = true;
    unit.allowedSpeed = CHASE;
    unit.state = SteeringRules::UnitState::FightsBot;
    SteeringRules::Memory memory;
    Passed passed;
    std::uint8_t step = 0;
    float farthest = bot.y;
    for (std::uint32_t ms = 1; ms < lastMs; ms += STEP_MS)
    {
        step = AwarenessRules::PassTrailStep(trail, step, route[0].x, route[0].y, trip.bot.x, trip.bot.y);
        AwarenessRules::FlightEntries flight;
        AwarenessRules::Spot const here{trip.bot.x, trip.bot.y};
        AwarenessRules::FlightEntriesOf(flight, chasers, trail, step, 0, 1, 0, &here);
        std::array<SteeringRules::Entry, SteeringRules::LIST_MAX> entries{};
        for (std::size_t i = 0; i < flight.count; ++i)
        {
            AwarenessRules::FlightEntry const& from = flight.entries[i];
            entries[i].anchor = from.anchor == AwarenessRules::FlightAnchor::Unit ? SteeringRules::Anchor::Unit
                                                                                  : SteeringRules::Anchor::Point;
            entries[i].unitId = from.unitId;
            entries[i].x = from.x;
            entries[i].y = from.y;
            entries[i].kind = from.kind == FlightKind::Within     ? SteeringRules::Kind::Within
                              : from.kind == FlightKind::AwayFrom ? SteeringRules::Kind::AwayFrom
                                                                  : SteeringRules::Kind::FartherThan;
            entries[i].range = from.range;
            entries[i].rank =
                Steering::RankValue(from.rank == AwarenessRules::FlightRank::Home    ? Steering::Rank::FlightHome
                                    : from.rank == AwarenessRules::FlightRank::Reach ? Steering::Rank::FlightReach
                                                                                     : Steering::Rank::FlightTrail);
            entries[i].source = Steering::SourceValue(Steering::Source::Flight);
        }
        SteeringRules::Output const decided = Decided(flat, trip, {unit}, entries.data(), flight.count, ms, memory);
        memory = decided.memory;
        float const far = std::hypot(decided.decision.endX - trip.bot.x, decided.decision.endY - trip.bot.y);
        bool const goes = decided.decision.move == SteeringRules::Move::Go && far > 0.0f;
        passed.still += !goes || !decided.report.flees;
        if (goes)
            trip.bot = Between(trip.bot, {decided.decision.endX, decided.decision.endY, 0.0f},
                               std::min(1.0f, SPEED * STEP_MS / 1000.0f / far));
        Spot const at{unit.x, unit.y, 0.0f};
        unit.moveAngle = std::atan2(trip.bot.y - at.y, trip.bot.x - at.x);
        float const gap = Yards(at, trip.bot);
        Spot const next = gap > 2.0f ? Between(at, trip.bot, std::min(1.0f, CHASE * STEP_MS / 1000.0f / gap)) : at;
        unit.x = next.x;
        unit.y = next.y;
        farthest = std::max(farthest, trip.bot.y);
        passed.back = std::max(passed.back, farthest - trip.bot.y);
    }
    passed.north = trip.bot.y - bot.y;
    passed.points = step;
    return passed;
}

void RunsOn()
{
    place = "the flight of a run past";
    world = 1;
    // Straight ahead, and beside the route
    for (float const side : {0.0f, 8.0f, -12.0f})
    {
        Passed const on = RunFrom({}, {side, 20.0f, 0.0f}, 9000);
        Check(9, on.north > 45.0f && on.back < 3.0f, "a run past turns back from the creature ahead", on.north,
              on.back);
        Check(9, !on.still && on.points >= 3, "a run past stands or does not flee", static_cast<float>(on.still),
              static_cast<float>(on.points));
        ++world;
    }
    // A bot 6 yd aside of the first point, 1 yd on from it
    for (float const side : {6.0f, -6.0f})
    {
        Passed const pushed = RunFrom({side, 13.0f, 0.0f}, {-side, 13.0f, 0.0f}, 6000);
        Check(9, pushed.north > 30.0f && pushed.back < 0.5f, "a bot pushed aside turns back to the point", pushed.north,
              pushed.back);
        ++world;
    }
}

void LayerWalks()
{
    RunsOn();
    OneByOne();
    Together();
    PassedByHand();
    WaitUnder();
    HillWalks();
    PetGap();
}

void Walks(Dice& dice, int worlds)
{
    std::array<Kind, 9> kinds{};
    for (Kind& kind : kinds)
        kind.fights = kind.moves = 3;
    kinds[0].name = "standing";
    kinds[0].moves = 0;
    kinds[1].name = "wandering";
    kinds[1].moves = 1;
    kinds[2].name = "on paths, walls";
    kinds[2].moves = 1;
    kinds[2].habit = Habit::Paths;
    kinds[2].walls = 8;
    kinds[3].name = "crowded, walls";
    kinds[3].circles = 26;
    kinds[3].walls = 14;
    kinds[3].fights = 4;
    kinds[4].name = "closing every gap";
    kinds[4].moves = 1;
    kinds[4].habit = Habit::Closes;
    kinds[4].fights = 0;
    kinds[5].name = "closing, some to fight";
    kinds[5].moves = 2;
    kinds[5].habit = Habit::Closes;
    kinds[6].name = "fights that never begin";
    kinds[6].moves = 2;
    kinds[6].fights = 1;
    kinds[6].evades = true;
    kinds[6].circles = 20;
    kinds[7].name = "steering refuses";
    kinds[7].stuck = true;
    kinds[8].name = "running past";
    kinds[8].runs = true;
    kinds[8].farthest = 300.0f;
    for (Kind const& kind : kinds)
    {
        Walked const walked = Walk(dice, kind, worlds);
        if (quiet)
            continue;
        std::printf("%s: %ld of %ld arrived, %ld gave up", kind.name, walked.arrived, walked.worlds, walked.gaveUp);
        for (auto const& [why, count] : walked.ends)
            std::printf(" %s %ld", WordOf(why), count);
        std::printf(
            "; %ld fights, %ld run past, %ld questions (%ld none, %ld bounds, %ld kept), %.0f s a walk, %.1f s stood, "
            "%.0f %% of "
            "the "
            "bound at most\n",
            walked.fought, walked.passed, walked.questions, walked.none, walked.bounds, walked.kept,
            walked.seconds / static_cast<double>(walked.worlds), walked.stood / static_cast<double>(walked.worlds),
            walked.nearest * 100.0f);
    }
}

// A walk that reached its end (awareness-7 AZ21c): the bot 2 yd short of it, a creature beside the last yards, the end
// itself free. The last yards' own test refused "arrived", the walk began, stood and was struck
void AtItsEnd()
{
    place = "at its end";
    world = 1;
    Trip trip;
    Spot const goal{50.0f, 0.0f, 0.0f};
    trip.path = {Spot{}, goal};
    trip.bot = {48.0f, 0.0f, 0.0f};
    Creature beside;
    beside.circle = ReachAt(46.0f, 12.5f, 12.0f);
    beside.circle.id = 1;
    trip.creatures = {beside};
    WalkIn in = trip.In(1);
    WayRouteRules::Route const route = WayRouteRules::RouteOf(trip.bot, &goal, 1, true, nullptr);
    Check(4,
          WayRouteRules::Arrived(route) && WayRoundRules::EdgeAt(beside.circle, goal, 0.0f) > 0.0f &&
              WayRoundRules::Meets(in.way, WayRoundRules::CELL_MARGIN_YARDS, WayRouteRules::ARRIVED_YARDS),
          "no creature beside the last yards to a free end");
    trip.Ground();
    bool round = false;
    bool struck = false;
    for (std::uint32_t ms = 1; ms < 30000 && !struck; ms += TICK_MS)
    {
        in = trip.In(ms);
        WalkOut const out = WalkChoiceRules::Step(trip.state, in, trip);
        round = round || out.answer == Answer::Round;
        struck = out.answer == Answer::GiveUp;
    }
    Check(4, round && struck, "a walk begun at its end is not struck where it stands", static_cast<float>(round));
    in = trip.In(1);
    Check(4, WayRouteRules::Over(route, in.way.circles, in.way.circleCount, true),
          "a held walk at its end is not over");
    Check(4, WayRouteRules::Over(route, in.way.circles, in.way.circleCount, false), "a walk at its end begins again");
}

// A walk along the x axis by the real search among creatures that do not move (awareness-8 BA8)
struct Led
{
    bool arrived = false;
    bool gaveUp = false;
    bool open = false;  // it walked the route itself
    WalkOut last;
    std::uint32_t shuts = 0;
    float aside = 0.0f;      // the farthest it went from the route
    float nearest = NO_WAY;  // to a known shut circle
    Spot end;
};

// hides: bit i, the bot does not see creature i
Led LeadOn(Trip& trip, std::uint32_t hides = 0)
{
    Led led;
    for (std::uint32_t ms = 1; ms < 120000; ms += TICK_MS)
    {
        trip.Ground();
        WalkIn in = trip.In(ms);
        in.hidden |= hides;
        led.last = WalkChoiceRules::Step(trip.state, in, trip);
        for (std::size_t c = 0; c < trip.circles.size(); ++c)
            if (trip.circles[c].entry == Entry::Shut && !(in.hidden >> c & 1u))
                led.nearest = std::min(led.nearest, WayRoundRules::EdgeAt(trip.circles[c], trip.bot, 0.0f));
        led.aside = std::max(led.aside, std::abs(trip.bot.y));
        led.end = trip.bot;
        led.gaveUp = led.last.answer == Answer::GiveUp;
        led.arrived = Yards(trip.bot, trip.path.back()) <= THERE_YARDS;
        led.shuts = trip.said.shuts;
        if (led.gaveUp || led.arrived)
            break;
        led.open = led.open || (led.last.answer == Answer::Nothing && trip.state.on);
        Spot aim = led.last.aim;
        if (led.last.answer == Answer::Nothing)
            aim = *std::find_if(trip.route.begin(), trip.route.end() - 1,
                                [&](Spot const& at) { return Yards(at, trip.bot) > 0.5f; });
        float const left = Yards(trip.bot, aim);
        if (led.last.answer != Answer::Wait && left > 0.0f)
            trip.bot = Between(trip.bot, aim, std::min(1.0f, SPEED * TICK_MS / 1000.0f / left));
    }
    return led;
}

// No give-up without a creature or ground that shuts the way (awareness-8 BA8, BA.2)
void OpenRoute()
{
    place = "an open route";
    world = 0;
    auto const trip = [](std::initializer_list<Circle> circles)
    {
        Trip made;
        made.path = {Spot{}, Spot{50.0f, 0.0f, 0.0f}};
        for (Circle const& circle : circles)
        {
            Creature& creature = made.creatures.emplace_back();
            creature.circle = circle;
            creature.circle.id = made.creatures.size();
        }
        return made;
    };
    auto const at = [](float x, float y, float radius, float z = 0.0f, Entry entry = Entry::Shut)
    {
        Circle circle = ReachAt(x, y, radius);
        circle.at.z = z;
        circle.bandYards = 6.0f;
        circle.entry = entry;
        return circle;
    };
    {
        // The creature on a floor above the walk's end, outside its height band
        Trip above = trip({at(50.0f, 4.0f, 15.0f, 12.0f)});
        Led const led = LeadOn(above);
        Check(4, led.arrived && led.aside < 1.0f, "a creature on another floor ends a walk",
              static_cast<float>(led.last.why), static_cast<float>(led.last.noPast));
    }
    ++world;
    {
        // On the floor above, inside the band and out of sight: the bot sets out under it
        Trip above = trip({at(50.0f, 4.0f, 15.0f, 5.0f)});
        above.bot = above.path.front() = {38.0f, 0.0f, 0.0f};
        Led const led = LeadOn(above, 1);
        Check(4, led.arrived, "a creature out of sight over the walk's end ends the walk",
              static_cast<float>(led.last.why), static_cast<float>(led.last.noPast));
    }
    ++world;
    {
        // The note of an earlier give-up over the walk's end: the bot stands where it gave up
        Trip noted = trip({at(50.0f, 4.0f, 15.0f, 0.0f, Entry::Unseen)});
        noted.bot = noted.path.front() = {33.0f, 0.0f, 0.0f};
        Led const led = LeadOn(noted);
        Check(4, led.arrived, "a note alone ends the walk", static_cast<float>(led.last.why),
              static_cast<float>(led.last.noPast));
    }
    ++world;
    {
        // The same, and a creature on the way with room beside it
        Trip noted = trip({at(50.0f, 4.0f, 10.0f, 0.0f, Entry::Unseen), at(24.0f, 2.0f, 10.0f)});
        Led const led = LeadOn(noted);
        Check(4, led.arrived && led.nearest >= 0.0f, "a note over the end hides the way round another creature",
              static_cast<float>(led.last.why), led.nearest);
    }
    ++world;
    {
        // A creature that does shut the end still ends the walk, outside its circle
        Trip shut = trip({at(50.0f, 4.0f, 15.0f)});
        Led const led = LeadOn(shut);
        Check(4, led.gaveUp && led.last.why == Why::StaysPut && led.shuts && !led.open && led.nearest >= 0.0f,
              "a shut end does not end the walk", static_cast<float>(led.last.why), led.nearest);
    }
    ++world;
    {
        // The search finds no way, for the ground ends farther on than the next look asks
        Trip wall = trip({at(46.0f, 12.0f, 10.0f)});
        wall.path.back().x = 58.0f;
        wall.walls = {{{50.0f, -200.0f, 0.0f}, {50.0f, 200.0f, 0.0f}}};
        Led const led = LeadOn(wall);
        Check(4, led.open && led.gaveUp && led.last.why == Why::Ground,
              "a wall farther on ends the walk before its place", static_cast<float>(led.last.why), led.end.x);
    }
    ++world;
    {
        // Where the bot gets no yard on along it, the open route is struck and the walk ends; 10 yd on it is open again
        Hand stands(Entry::Shut, false);
        stands.told.shutWhenStruck = false;
        stands.told.result = Result::None;
        stands.circle.at.y = 17.0f;
        stands.Step();
        bool const open = stands.out.answer == Answer::Nothing && stands.state.on;
        std::uint32_t const passed = stands.While(Answer::Nothing);
        Check(2,
              open && stands.out.answer == Answer::GiveUp && passed >= PROGRESS_MS &&
                  passed <= PROGRESS_MS + WayRoundRules::ASK_MS + WATCH_MS + TICK_MS,
              "an open route the bot stands on has no end", static_cast<float>(passed));
        stands.Goes(10000);
        Check(2, stands.out.answer == Answer::GiveUp && (stands.out.struck & Bit(Answer::Nothing)),
              "an open route is walked again where it was tried in vain", static_cast<float>(stands.out.struck));
        stands.route[0].x = 12.0f;
        stands.Goes(WayRoundRules::ASK_MS + TICK_MS);
        Check(4, stands.out.answer == Answer::Nothing, "an open route stays struck 10 yd on",
              static_cast<float>(stands.out.answer));
    }
    ++world;
    {
        // A creature the bot knew beside its open route comes onto it: asked at the next look, as on any way
        Hand comes(Entry::Shut, false);
        comes.told.shutWhenStruck = false;
        comes.told.result = Result::None;
        comes.circle.at.y = 17.0f;
        comes.Step();
        bool const open = comes.out.answer == Answer::Nothing && comes.state.on;
        comes.circle.at.y = 0.0f;
        comes.told.shuts = 1;
        std::uint32_t const passed = comes.While(Answer::Nothing);
        Check(4, open && passed <= WATCH_MS + TICK_MS, "a creature that comes onto an open route is seen late",
              static_cast<float>(passed));
    }
    ++world;
    {
        // The open route is read to its end: here it bends, 90 yd along it a creature in sight stands beside it
        std::array<Spot, 3> const bent{Spot{}, Spot{40.0f, 0.0f, 0.0f}, Spot{40.0f, 50.0f, 0.0f}};
        Hand far(Entry::Shut, false);
        far.told.shutWhenStruck = false;
        far.told.result = Result::None;
        far.circle.at.y = -17.0f;
        far.in.way.goal = bent.back();
        far.in.way.route = bent.data();
        far.in.way.routeCount = bent.size();
        far.Step();
        bool const open = far.out.answer == Answer::Nothing && far.state.on;
        far.circle.at = {24.5f, 50.0f, 0.0f};
        Check(6, open && (Reads(far.state, far.in, WATCH_MS) & 1u), "a creature far along an open route is not judged");
    }
    ++world;
    {
        // Four searches out of their limits, and nothing on the route: it is walked. A shut circle there is not
        for (bool const shut : {false, true})
        {
            Hand hand(Entry::Shut, false);
            hand.told.shutWhenStruck = false;
            hand.told.result = Result::Bounds;
            hand.told.shuts = shut ? 1 : 0;
            hand.circle.at.y = shut ? 0.0f : 17.0f;
            hand.Step();
            hand.While(Answer::Wait);
            Check(4, hand.out.answer == (shut ? Answer::GiveUp : Answer::Nothing) && hand.out.cutShort == 4,
                  "four searches cut short on an open route", static_cast<float>(hand.out.answer),
                  static_cast<float>(hand.out.why));
        }
    }
}

void All(int worlds)
{
    Dice dice{std::mt19937(seed)};
    outside = 0;
    ByHand();
    WalksOnInside();
    AtItsEnd();
    OpenRoute();
    RunsPast();
    HoldsInside();
    Pursuits();
    FirstFromInside();
    Walks(dice, worlds);
}

// ---- Players on the way (INTERFACE.md §9)

// By hand: circle 0 is a player 40 yd ahead, its reach 28.5 yd and in the way; 1 and 2 are creatures
struct Met : Hand
{
    std::array<Circle, 3> circles{};

    explicit Met(std::vector<Circle> const& creatures = {}, float length = 200.0f) : Hand(Entry::Shut, false)
    {
        told.result = Result::None;
        told.shuts = 1;
        told.shutWhenStruck = false;
        told.dodgeYards = 100.0f;
        route[1].x = length;
        in.way.goal = route[1];
        circles[0] = ReachAt(40.0f, 0.0f, 28.5f);
        std::copy(creatures.begin(), creatures.end(), circles.begin() + 1);
        in.way.circles = circles.data();
        in.way.circleCount = 1 + creatures.size();
        in.players = 1;
        for (std::size_t c = 0; c < circles.size(); ++c)
            circles[c].id = 7 + c;
    }

    void Goes()  // the player
    {
        in.way.circles = circles.data() + 1;
        --in.way.circleCount;
        in.players = 0;
        in.moves >>= 1;
        told.shuts >>= 1;
    }

    void Passes()
    {
        in.passes = true;
        circles[0].radius = SteeringRules::THREAT_PASS_YARDS;
    }

    // The bot walks 10 yd of its way, and the next question's way leads back
    void TurnsBack()
    {
        route[0].y += std::copysign(10.0f, told.dodgeYards);
        told.dodgeYards = -told.dodgeYards;
        Asks();
    }

    void Asks()
    {
        for (int const before = told.searches; told.searches == before;)
            Step();
    }

    // Steps for so long while the player holds the walk: no clock runs, nothing is struck, no other answer comes
    void Holds(std::uint32_t lastMs, Answer answer, char const* what)
    {
        bool same = true;
        WalkState const before = state;
        for (std::uint32_t ms = 0; ms < lastMs; ms += TICK_MS)
        {
            Step();
            same = same && out.answer == answer && out.why == Why::Threat && out.creature == 7 && !out.straight &&
                   out.triedMs == before.triedMs && out.waitAllMs == before.waitAllMs && out.pastMs == before.pastMs &&
                   out.struck == before.struck;
        }
        Check(K2, same, what, static_cast<float>(out.answer), static_cast<float>(out.why));
    }

    // Until the next question tells that a player holds the walk, or that none does
    void Until(bool holds)
    {
        for (std::uint32_t ms = 0; ms <= WayRoundRules::ASK_MS && (out.why == Why::Threat) != holds; ms += TICK_MS)
            Step();
    }

    // The time until the walk is to go straight on
    std::uint32_t UntilStraight()
    {
        std::uint32_t passed = 0;
        do
        {
            Step();
            passed += TICK_MS;
        } while (!out.straight && passed < 60000);
        return passed;
    }
};

void PlayersByHand()
{
    place = "players by hand";
    world = 1;
    for (std::uint32_t const patienceMs : {60000u, 180000u, 5000u})
    {
        // A player and a creature that moves shut the route together
        Met met({ReachAt(70.0f, 0.0f, 15.0f)});
        met.told.shuts = 3;
        met.told.past = NoPast::None;
        met.in.moves = 2;
        met.Step();
        met.Holds(patienceMs, Answer::Wait, "a wait before a player and a creature is not the player's");
        met.Goes();
        met.Until(false);
        Check(K2, met.out.answer == Answer::Wait && met.out.why == Why::Moves && met.out.creature == 8,
              "no wait for the creature once the player is gone", static_cast<float>(met.out.why));
        std::uint32_t const stood = met.While(Answer::Wait);
        Check(K2, stood == WAIT_ALL_MS, "the creature's 30 s do not begin once the player is gone",
              static_cast<float>(stood));

        Met passes({ReachAt(70.0f, 0.0f, 15.0f)});
        passes.told.shuts = 3;
        passes.in.moves = 2;
        passes.Step();
        passes.Holds(patienceMs, Answer::Wait, "a wait before two");
        passes.Passes();
        Check(K3, passes.UntilStraight() == TICK_MS, "no way past, and not straight on at once");
        passes.Goes();
        passes.told.result = Result::Round;
        passes.told.shuts = 0;
        passes.Step();
        Check(K3, passes.out.answer == Answer::Round, "the walk does not go straight on in the next step",
              static_cast<float>(passes.out.answer));
    }
    ++world;
    {
        // A search cut short does not say that no way leads past: asked again, it finds one, or is none the fourth time
        Met met;
        met.Step();
        met.Passes();
        met.told.result = Result::Bounds;
        met.Asks();
        Check(K3, met.out.why == Why::CutShort && !met.out.straight, "straight on after a search cut short");
        met.told.result = Result::Round;
        met.Asks();
        Check(K3, met.out.answer == Answer::Round && !met.out.straight, "no way past after a search cut short",
              static_cast<float>(met.out.answer));

        Met never;
        never.Step();
        never.Passes();
        never.told.result = Result::Bounds;
        never.Asks();
        int const first = never.told.searches;
        std::uint32_t const passed = never.UntilStraight();
        Check(K3, never.told.searches - first == CUT_SHORT_MAX - 1 && passed <= CUT_SHORT_MAX * WATCH_MS,
              "four searches cut short do not end in straight on", static_cast<float>(passed));

        // ... also with a way found between them
        Met now;
        now.Step();
        now.Passes();
        int cuts = 0;
        for (int asked = 0; asked < 20 && !now.out.straight; ++asked)
        {
            now.told.result = asked % 2 ? Result::Round : Result::Bounds;
            now.Asks();
            cuts += now.out.why == Why::CutShort;
        }
        Check(K3, now.out.straight && cuts == CUT_SHORT_MAX, "a pass goes on over searches cut short",
              static_cast<float>(cuts));
    }
    ++world;
    {
        // A way round that the bot does not get along
        Met met;
        met.told.result = Result::Round;
        met.Step();
        met.Holds(60000, Answer::Round, "a way round a player is struck");
        met.Passes();
        std::uint32_t const passed = met.UntilStraight();
        Check(K3, passed >= PROGRESS_MS && passed <= PROGRESS_MS + WayRoundRules::ASK_MS + TICK_MS,
              "not 20 to 22 s on a way past that leads nowhere", static_cast<float>(passed));
        met.Goes();
        met.Step();
        Check(K3, met.out.answer == Answer::Nothing, "straight on is not the route",
              static_cast<float>(met.out.answer));
    }
    ++world;
    {
        // What was struck and tried before the player came
        Met met({ReachAt(70.0f, 0.0f, 15.0f)});
        met.told.result = Result::Round;
        met.told.shuts = 2;
        met.Step();
        met.While(Answer::Round);
        Check(K2, met.out.struck == Bit(Answer::Round), "no strike to begin with");
        met.told.shuts = 3;
        met.Until(true);
        met.Holds(30000, Answer::Round, "an old strike ends the way round a player");

        Met tried({ReachAt(70.0f, 0.0f, 15.0f)});
        tried.told.result = Result::Round;
        tried.told.shuts = 2;
        for (std::uint32_t ms = 0; ms < 15000; ms += TICK_MS)
            tried.Step();
        tried.told.shuts = 3;
        tried.Until(true);
        tried.Holds(10000, Answer::Round, "a way round a player is struck");
        tried.Goes();
        tried.Until(false);
        std::uint32_t const passed = tried.While(Answer::Round);
        Check(K2, passed >= PROGRESS_MS && passed <= PROGRESS_MS + WayRoundRules::ASK_MS,
              "the way's 20 s do not begin once the player is gone", static_cast<float>(passed));
    }
    ++world;
    {
        // A follower whose unit stands in the player's circle, at the last open place before it and farther off with a
        // creature in the way
        Met met({}, 100.0f);
        met.in.unit = 5;
        met.told.shuts = 0;
        met.circles[0].at.x = 105.0f;
        met.route[0].x = 70.0f;
        met.Step();
        Check(K1,
              met.out.answer == Answer::Wait &&
                  WayRoundRules::EdgeAt(met.circles[0], met.route[0], 0.0f) >= WAIT_KEEP_YARDS,
              "a follower does not wait outside the reach", static_cast<float>(met.out.answer));
        met.Holds(60000, Answer::Wait, "a follower waits for its unit, not for the player");
        Check(K2, !met.told.searches, "a search to a unit in a reach", static_cast<float>(met.told.searches));
        met.Passes();
        met.circles[0].at.x = 100.0f;
        met.told.result = Result::Round;
        met.Step();
        Check(K3, met.out.answer == Answer::Round && !met.out.straight, "a follower goes no nearer when it passes",
              static_cast<float>(met.out.answer));
        met.route[0].x = 92.0f;
        Check(K3, met.UntilStraight() <= WayRoundRules::ASK_MS + TICK_MS,
              "a follower stands before a player it passes");

        Met far({ReachAt(40.0f, 0.0f, 15.0f)}, 100.0f);
        far.in.unit = 5;
        far.in.moves = 2;
        far.told.shuts = 2;
        far.circles[0].at.x = 105.0f;
        far.Step();
        far.Holds(60000, Answer::Wait, "a creature before a unit in a player's reach");
    }
    ++world;
    {
        // A creature to fight in the reach and one outside it; the way leads through it when it may be fought
        auto const fights = [](Spot const& at)
        {
            Met met({ReachAt(at.x, at.y, 15.0f, Entry::Fight)});
            met.circles[0].at = {60.0f, 35.0f, 0.0f};
            met.told.through = met.told.shutWhenStruck = true;
            met.told.result = Result::Round;
            met.told.shuts = 0;
            return met;
        };
        auto const own = [](Met& met)
        {
            met.in.way.route = met.route.data();
            met.in.way.circles = met.circles.data();
            met.Step();
        };
        Met inside = fights({60.0f, 10.0f, 0.0f});
        own(inside);
        Check(K4, !inside.told.fightsSeen && inside.out.answer == Answer::Wait, "a fight in a player's reach",
              static_cast<float>(inside.out.answer));
        inside.Passes();
        inside.Step();
        Check(K4, inside.told.fightsSeen == 1 && inside.out.answer == Answer::Fight && inside.out.creature == 8,
              "no fight there once the bot passes", static_cast<float>(inside.out.answer));
        Met outside = fights({30.0f, 0.0f, 0.0f});
        own(outside);
        Check(K4, outside.out.answer == Answer::Fight && outside.out.why == Why::Enters && outside.out.creature == 8,
              "no fight outside every reach", static_cast<float>(outside.out.answer));
        Met both = fights({30.0f, 0.0f, 0.0f});
        both.told.shuts = 1;
        own(both);
        Check(K4, both.out.answer == Answer::Fight && both.out.why == Why::Threat && both.out.creature == 8,
              "a fight while a player shuts the route is not told so", static_cast<float>(both.out.why));
    }
    ++world;
    {
        // Running past: a creature in the reach, a player beside the route, a player alone beside it, all clear
        struct Row
        {
            Spot player;
            Spot creature;
            NoPast past;
            char const* what;
        };
        for (Row const& row : {Row{{60.0f, 35.0f}, {60.0f, 10.0f}, NoPast::Second, "a run past in a player's reach"},
                               Row{{80.0f, 30.0f}, {35.0f, 0.0f}, NoPast::Second, "a run past beside a player"},
                               Row{{60.0f, 30.0f}, {20.0f, 20.0f}, NoPast::Second, "a run past a player"},
                               Row{{60.0f, 45.0f}, {60.0f, 10.0f}, NoPast::None, "no run past outside every reach"}})
        {
            Met met({ReachAt(row.creature.x, row.creature.y, 15.0f)});
            met.circles[0].at = row.player;
            met.told.shuts = 2;
            met.told.past = NoPast::None;
            met.Step();
            Check(K4, met.out.noPast == row.past && (met.out.answer == Answer::RunPast) == (row.past == NoPast::None),
                  row.what, static_cast<float>(met.out.noPast), static_cast<float>(met.out.answer));
        }
        Met alone;
        alone.circles[0].at = {60.0f, 30.0f, 0.0f};
        alone.told.shuts = 0;
        alone.told.past = NoPast::None;
        alone.Step();
        Check(K4, alone.out.noPast == NoPast::Second, "a run past a player alone",
              static_cast<float>(alone.out.noPast));
    }
    ++world;
    {
        // Without players the pass changes nothing, and no answer is theirs
        Hand hand(Entry::Shut, false);
        Hand passes(Entry::Shut, false);
        passes.in.passes = true;
        bool same = true;
        bool theirs = false;
        for (Hand* one : {&hand, &passes})
        {
            one->told.result = Result::None;
            one->told.shuts = one->in.moves = 1;
        }
        for (std::uint32_t ms = 0; ms < 60000; ms += TICK_MS)
        {
            if (ms == 5000 || ms == 40000)
                hand.told.result = passes.told.result = ms == 5000 ? Result::Round : Result::None;
            same = Same(hand.Step(), passes.Step()) && same;
            theirs = theirs || hand.out.why == Why::Threat || passes.out.straight;
        }
        Check(K5, same, "the pass changes an answer without a player");
        Check(K5, !theirs, "a player's answer without a player");
    }
}

// The ways round a player only turn the bot back (AV.52): the fourth time it stands
void TurnsByHand()
{
    place = "turns by hand";
    world = 1;
    auto const turned = [](Met& met, int turns, bool kept = false)
    {
        met.in.way.route = met.route.data();
        met.in.way.circles = met.circles.data();
        met.told.result = Result::Round;
        met.told.kept = kept;
        if (!met.told.searches)
            met.Step();
        for (int i = 0; i < turns; ++i)
            met.TurnsBack();
    };
    auto const goes = [](Met const& met) { return met.out.answer == Answer::Round && met.out.why == Why::Threat; };
    auto const stands = [](Met const& met)
    { return met.out.answer == Answer::Wait && met.out.why == Why::Threat && met.out.creature == 7; };
    {
        Met met;
        turned(met, 3);
        Check(K2, goes(met), "stands at the third turn", static_cast<float>(met.out.answer));
        turned(met, 1);
        Check(K2, stands(met), "goes round after the fourth turn", static_cast<float>(met.out.answer));
        met.Holds(60000, Answer::Wait, "a stand after four turns is no wait for the player");
        // A way that got shorter opens nothing: only the player does
        met.told.cost = 50.0f;
        met.Asks();
        Check(K2, stands(met), "a shorter way ends the stand", static_cast<float>(met.out.answer));
        met.circles[0].at.x += 9.0f;
        met.Asks();
        Check(K2, stands(met), "a player's move of 9 yd ends the stand", static_cast<float>(met.out.answer));
        met.circles[0].at.x += 1.5f;
        met.Asks();
        Check(K2, goes(met), "a player's move of 10 yd does not end the stand", static_cast<float>(met.out.answer));
        turned(met, 3);
        Check(K2, goes(met), "the turns do not begin anew after the player's move");
        turned(met, 1);
        Check(K2, stands(met), "no second stand");
    }
    ++world;
    {
        Met kept;
        turned(kept, 12, true);
        Check(K2, goes(kept), "the bends of a kept way are turns");
        // Small steps to and fro before the first yards of a way are none
        Met still;
        turned(still, 0);
        for (int i = 0; i < 12; ++i)
        {
            still.route[0].y = i % 2 ? 0.0f : 1.0f;
            still.told.dodgeYards = -still.told.dodgeYards;
            still.Asks();
        }
        Check(K2, goes(still), "a bot that did not walk turned round");
    }
    ++world;
    {
        // 10 yd shorter counts anew, 9 yd does not
        for (float const shorter : {9.0f, 10.0f})
        {
            Met met;
            turned(met, 3);
            met.told.cost -= shorter;
            turned(met, 1);
            Check(K2, shorter < PROGRESS_YARDS ? stands(met) : goes(met), "a shorter way counts wrong", shorter);
            if (shorter < PROGRESS_YARDS)
                continue;
            turned(met, 3);
            Check(K2, goes(met), "a way 10 yd shorter does not begin the count anew");
            turned(met, 1);
            Check(K2, stands(met), "no stand after a way 10 yd shorter");
        }
    }
    ++world;
    {
        // The source is given back and the player comes again: at its old place, and elsewhere
        for (float const moved : {0.0f, 30.0f})
        {
            Met met;
            turned(met, 4);
            met.told.shuts = 0;
            met.told.result = Result::Clear;
            met.in.way.circleCount = 0;
            met.in.players = 0;
            met.route[0].y = 60.0f;
            for (std::uint32_t ms = 0; ms < 15000; ms += TICK_MS)
                met.Step();
            Check(K2, met.out.answer == Answer::Nothing, "the source is not given back",
                  static_cast<float>(met.out.answer));
            met.told.shuts = 1;
            met.told.result = Result::Round;
            met.in.way.circleCount = 1;
            met.in.players = 1;
            met.route[0].y = 0.0f;
            met.circles[0].at.x += moved;
            met.Step();
            met.Until(true);
            Check(K2, moved > 0.0f ? goes(met) : stands(met), "a stand after the source was given back", moved);
        }
        // A count that had not reached the stand begins anew
        Met met;
        turned(met, 3);
        met.told.shuts = 0;
        met.Until(false);
        met.told.shuts = 1;
        met.Until(true);
        turned(met, 3);
        Check(K2, goes(met), "a new hold goes on with the old count");
    }
    ++world;
    {
        // Past the player at last
        Met met;
        turned(met, 4);
        met.Passes();
        met.Step();
        met.Asks();
        Check(K3, met.out.answer == Answer::Round && !met.out.straight, "a stand outlasts the patience",
              static_cast<float>(met.out.answer));
    }
}

// The real search: a player that walks ahead, away, on to the bot; and out of a reach by the shortest way
void PlayersMove()
{
    struct Row
    {
        float at;
        float speed;  // along the route, away from the bot
        bool shuts;
        char const* what;
    };
    place = "players that walk";
    for (float const reach : {28.5f, 43.5f})
        for (Row const& row : {Row{reach + 5.0f, 7.0f, false, "one that walks ahead at the bot's speed shuts"},
                               Row{reach + 25.0f, 9.0f, false, "one that walks away shuts"},
                               Row{reach + 25.0f, -7.0f, true, "one that comes on shuts nothing"},
                               Row{reach + 15.0f, 0.0f, true, "one that stands on the route shuts nothing"}})
        {
            ++world;
            Trip trip;
            trip.path = {Spot{}, {300.0f, 0.0f, 0.0f}};
            trip.creatures.resize(2);
            Creature& player = trip.creatures[0];
            player.player = true;
            player.circle = ReachAt(row.at, 0.0f, reach);
            player.circle.id = 7;
            player.velocity = {row.speed, 0.0f, 0.0f};
            // Beside the route: the walk asks because of it
            trip.creatures[1].circle = ReachAt(30.0f, 17.0f, 15.0f);
            trip.creatures[1].circle.id = 8;
            bool shuts = false;
            for (std::uint32_t ms = 0; ms < (row.shuts ? 100u : 30000u); ms += TICK_MS)
            {
                trip.Ground();
                WalkIn const in = trip.In(ms + 1);
                WalkOut const out = Step(trip.state, in, trip);
                shuts = shuts || (out.asked && (trip.said.shuts & in.players)) || out.why == Why::Threat;
                trip.bot.x += SPEED * TICK_MS / 1000.0f;
                player.circle.at.x += row.speed * TICK_MS / 1000.0f;
            }
            Check(K6, shuts == row.shuts, row.what, trip.bot.x);
        }
    place = "out of a reach";
    for (float const reach : {28.5f, 43.5f})
        for (float const share : {0.3f, 0.6f, 0.9f})
            for (float turn = 0.2f; turn < 6.2f; turn += 0.7f)
            {
                ++world;
                Trip trip;
                trip.path = {Spot{}, {200.0f, 0.0f, 0.0f}};
                Creature& player = trip.creatures.emplace_back();
                player.player = true;
                player.circle = ReachAt(std::cos(turn) * reach * share, std::sin(turn) * reach * share, reach);
                player.circle.id = 7;
                trip.Ground();
                WalkIn const in = trip.In(1);
                WalkOut const out = Step(trip.state, in, trip);
                float inside = 0.0f;
                EachYard(trip.state.found.way, NO_WAY,
                         [&](Spot const& spot, float yards)
                         {
                             inside = yards;
                             return WayRoundRules::EdgeAt(player.circle, spot, 0.0f) < 0.0f;
                         });
                float const shortest = reach * (1.0f - share);
                Check(K1, out.answer == Answer::Round && inside <= shortest * 1.25f + WayRoundRules::FLOOR_STEP_YARDS,
                      "not the shortest way out of a reach", inside, shortest);
            }
}

struct PlayerKind
{
    Kind kind;
    float speed = 0.0f;
    bool crosses = false;  // across the route, not along it
    std::uint32_t patienceMs = 60000;
    int players = 1;
};

// Whole walks with the caller's part: its patience, its small circles, and none once it is to go straight on
void PlayerWalks(Dice& dice, PlayerKind const& kind, int worlds)
{
    constexpr std::uint32_t LAST_MS = 1200000;
    constexpr std::uint32_t FREE_MS = 10000;
    constexpr float NEAR_YARDS = 100.0f;
    constexpr float SLACK = 0.3f;
    place = kind.kind.name;
    long arrived = 0;
    long gaveUp = 0;
    long passes = 0;
    long straights = 0;
    long fights = 0;
    long pasts = 0;
    double seconds = 0.0;
    double held = 0.0;
    std::uint32_t longest = 0;
    for (world = 0; world < worlds; ++world)
    {
        Trip trip = Make(dice, kind.kind);
        trip.runs = true;
        float const length = trip.path.back().x;
        for (int i = 0; i < kind.players; ++i)
        {
            Creature player;
            player.player = true;
            player.pet = dice.Of(2) ? 3.5f : 0.0f;
            player.circle =
                ReachAt(dice.In(50.0f, length), dice.In(-15.0f, 15.0f), (dice.Of(2) ? 25.0f : 40.0f) + player.pet);
            player.circle.id = 100 + static_cast<std::uint64_t>(i);
            player.homeAt = player.circle.at;
            player.velocity = kind.crosses ? Spot{0.0f, kind.speed, 0.0f} : Spot{-kind.speed, 0.0f, 0.0f};
            trip.creatures.insert(trip.creatures.begin(), player);
        }
        bool on = false;  // the caller's stop
        std::uint32_t sinceMs = 0;
        std::uint32_t lastMs = 0;
        std::uint32_t nearMs = 0;
        std::uint32_t busyMs = 0;
        std::uint32_t passMs = 0;  // since the last 10 yd on a way past, or the pass
        float passCost = NO_WAY;
        bool led = false;  // at the last question
        bool ended = false;
        WalkOut out;
        for (std::uint32_t nowMs = 1; !ended && nowMs < LAST_MS; nowMs += TICK_MS)
        {
            seconds += TICK_MS / 1000.0;
            trip.Ground();
            WalkIn in = trip.In(nowMs);
            if (busyMs)
            {
                in.busy = Busy::Fights;
                in.attacker = out.creature;
                if (!(busyMs -= TICK_MS))
                    trip.Of(out.creature)->dead = true;
            }
            WalkState const before = trip.state;
            std::uint64_t const target = out.creature;
            trip.searches = 0;
            trip.said.shuts = 0;
            out = Step(trip.state, in, trip);
            if (in.busy != Busy::No)
            {
                out.creature = target;
                continue;
            }
            bool const wasLed = led;
            bool const searched = trip.searches > 0;
            if (searched)
                led = trip.said.shuts & in.players;
            else if (!trip.state.on)
                led = false;
            bool const holds = led && !trip.passes;
            held += holds ? TICK_MS / 1000.0 : 0.0;
            // One set back by the yards the bot got on does not run
            if (holds && wasLed && before.held)
                Check(K2,
                      trip.state.triedMs <= before.triedMs && trip.state.waitAllMs == before.waitAllMs &&
                          trip.state.pastMs <= before.pastMs,
                      "a clock runs while a player shuts the route");
            if (holds && searched)
            {
                // With a way there it waits only from the fourth turn on, while a player stands where the leader did
                bool turned = trip.state.roundTurns >= ROUND_TURNS;
                if (turned)
                    turned = std::any_of(trip.creatures.begin(), trip.creatures.end(),
                                         [&](Creature const& creature)
                                         {
                                             return creature.player && Yards(creature.circle.at, trip.state.roundAt) <
                                                                           PROGRESS_YARDS + SLACK;
                                         });
                Check(K2,
                      out.answer == Answer::Round || out.answer == Answer::Fight ||
                          (out.answer == Answer::Wait && (!Found(trip.said) || turned)),
                      "another answer while a player shuts the route", static_cast<float>(out.answer));
                Check(K2, out.why == Why::Threat || (out.why == Why::CutShort && trip.said.result == Result::Bounds),
                      "another reason while a player shuts the route", static_cast<float>(out.why));
                Check(K2, !(trip.state.struck & ~before.struck), "a strike while a player shuts the route");
            }
            Check(K3, !out.straight || trip.passes, "straight on before the patience is over");
            if (searched && (out.answer == Answer::Round || out.answer == Answer::Fight))
            {
                bool stands = false;
                for (std::size_t c = 0; c < trip.circles.size(); ++c)
                    stands = stands || (in.players >> c & 1u && WayRoundRules::EdgeAt(trip.circles[c], trip.bot, 0.0f) <
                                                                    WayRoundRules::CELL_MARGIN_YARDS);
                float least = NO_WAY;
                EachYard(trip.state.found.way, 60.0f,
                         [&](Spot const& spot, float yards)
                         {
                             for (std::size_t c = 0; c < trip.circles.size(); ++c)
                                 if (yards <= 60.0f && in.players >> c & 1u &&
                                     WayRoundRules::InSight(in.way, trip.circles[c]))
                                     least =
                                         std::min(least, WayRoundRules::EdgeAt(trip.circles[c], spot, yards / SPEED));
                             return true;
                         });
                Check(K1, stands || least >= -SLACK, "a way in a player's circle", least);
            }
            if (searched && !trip.passes && (out.answer == Answer::Fight || out.answer == Answer::RunPast))
            {
                Spot const at = trip.Of(out.creature)->circle.at;
                bool reached = false;
                for (std::size_t c = 0; c < trip.circles.size(); ++c)
                    reached =
                        reached || (in.players >> c & 1u && Yards(trip.circles[c].at, at) < trip.circles[c].radius);
                Check(K4, !reached, "a creature in a player's reach is met", static_cast<float>(out.answer));
                Check(K4, out.creature < 100, "a player is fought or run past");
            }

            // K3: the pass
            if (trip.passes && !trip.straight && led && !out.straight)
            {
                if (searched && Found(trip.said) && trip.said.cost <= passCost - PROGRESS_YARDS)
                {
                    passCost = trip.said.cost;
                    passMs = 0;
                }
                passMs += TICK_MS;
                longest = std::max(longest, passMs);
                Check(K3, passMs <= PROGRESS_MS + WayRoundRules::ASK_MS + 2 * TICK_MS,
                      "a walk does not go on once the patience is over", static_cast<float>(passMs));
            }
            else
            {
                passMs = 0;
                passCost = NO_WAY;
            }
            if (passCost == NO_WAY && searched && Found(trip.said))
                passCost = trip.said.cost;

            // The caller
            if (out.straight)
            {
                ++straights;
                trip.straight = true;
            }
            if (out.why == Why::Threat && !trip.passes)
            {
                if (!on || nowMs - lastMs >= FREE_MS)
                    sinceMs = nowMs;
                on = true;
                lastMs = nowMs;
                if (nowMs - sinceMs >= kind.patienceMs)
                {
                    trip.passes = true;
                    nearMs = nowMs;
                    ++passes;
                }
            }
            for (Creature& creature : trip.creatures)
            {
                if (!creature.player)
                    continue;
                if (Yards(creature.circle.at, trip.bot) < NEAR_YARDS)
                    nearMs = nowMs;
                Spot& at = creature.circle.at;
                Spot& velocity = creature.velocity;
                at.x += velocity.x * TICK_MS / 1000.0f;
                at.y += velocity.y * TICK_MS / 1000.0f;
                if (Yards(at, creature.homeAt) > 50.0f &&
                    (at.x - creature.homeAt.x) * velocity.x + (at.y - creature.homeAt.y) * velocity.y > 0.0f)
                    velocity = {-velocity.x, -velocity.y, 0.0f};
            }
            if (trip.passes && nowMs - nearMs >= FREE_MS)
                trip.passes = trip.straight = on = false;

            if (out.answer == Answer::GiveUp && !out.straight)
            {
                ++gaveUp;
                ended = true;
            }
            else if (Yards(trip.bot, trip.path.back()) <= THERE_YARDS)
            {
                ++arrived;
                ended = true;
            }
            Spot aim = out.aim;
            if (out.answer == Answer::Nothing || out.answer == Answer::GiveUp)
                aim = *std::find_if(trip.route.begin(), trip.route.end() - 1,
                                    [&](Spot const& at) { return Yards(at, trip.bot) > 0.5f; });
            float const left = Yards(trip.bot, aim);
            if (out.answer == Answer::Wait || left <= 0.0f)
                continue;
            Spot const next = Between(trip.bot, aim, std::min(1.0f, SPEED * TICK_MS / 1000.0f / left));
            bool refused = false;
            for (Circle const& circle : trip.circles)
            {
                if (WayRoundRules::EdgeAt(circle, trip.bot, 0.0f) < 0.0f || Yards(next, circle.at) >= circle.radius)
                    continue;
                bool const goes = circle.id == out.creature;
                if (goes && out.answer == Answer::Fight)
                {
                    busyMs = static_cast<std::uint32_t>(circle.fightSeconds) * 1000;
                    ++fights;
                }
                bool const past = goes && out.answer == Answer::RunPast;
                pasts += past;
                refused = refused || (!past && trip.known.count(circle.id));
            }
            if (!refused)
                trip.bot = next;
        }
        Check(K3, ended, "a walk among players without an end");
    }
    if (!quiet)
        std::printf(
            "%s: %ld of %d arrived, %ld gave up; %ld fights, %ld run past, %ld passes, %ld straight on, %.0f s "
            "a walk, %.0f s held, %.1f s without gain in a pass at most\n",
            kind.kind.name, arrived, worlds, gaveUp, fights, pasts, passes, straights, seconds / worlds, held / worlds,
            static_cast<float>(longest) / 1000.0f);
}

// A player in a gap between two walls, at its side or in its middle: the bot waits before the gap, and once its
// patience is over it gets past the player or is to go straight on, both within the 20 s of progress and one question
void PassGaps(Dice& dice, int worlds)
{
    constexpr std::uint32_t PATIENCE_MS = 5000;
    constexpr std::uint32_t LAST_MS = 120000;
    constexpr float PAST_YARDS = 5.0f;
    place = "a player in a gap";
    for (float const gap : {8.0f, 15.0f, 30.0f})
        for (bool const middle : {true, false})
            for (float const pet : {0.0f, 3.5f})
            {
                int through = 0;
                int straights = 0;
                std::uint32_t longest = 0;
                for (world = 0; world < worlds; ++world)
                {
                    Trip trip;
                    float const half = gap * 0.5f;
                    float const off = dice.In(-2.0f, 2.0f);  // against the lattice
                    float const at = dice.In(90.0f, 110.0f);
                    trip.path = {Spot{0.0f, off, 0.0f}, Spot{200.0f, off, 0.0f}};
                    trip.bot = trip.path.front();
                    trip.walls = {{{at - 40.0f, off + half, 0.0f}, {at + 40.0f, off + half, 0.0f}},
                                  {{at - 40.0f, off - half, 0.0f}, {at + 40.0f, off - half, 0.0f}},
                                  {{at - 40.0f, off + half, 0.0f}, {at - 40.0f, off + 150.0f, 0.0f}},
                                  {{at - 40.0f, off - half, 0.0f}, {at - 40.0f, off - 150.0f, 0.0f}}};
                    Creature& player = trip.creatures.emplace_back();
                    player.player = true;
                    player.pet = pet;
                    player.circle = ReachAt(at, off + (middle ? 0.0f : half - 1.0f), 25.0f + pet);
                    player.circle.id = 7;
                    std::uint32_t heldMs = 0;
                    std::uint32_t passMs = 0;
                    bool past = false;
                    bool asked = false;
                    for (std::uint32_t nowMs = 1; nowMs < LAST_MS; nowMs += TICK_MS)
                    {
                        trip.Ground();
                        WalkOut const out = Step(trip.state, trip.In(nowMs), trip);
                        heldMs += out.why == Why::Threat ? TICK_MS : 0;
                        past = past || trip.bot.x > at + PAST_YARDS;
                        asked = asked || out.straight;
                        if (trip.passes && !past && !asked)
                            passMs += TICK_MS;
                        trip.straight = trip.straight || out.straight;
                        trip.passes = trip.passes || heldMs >= PATIENCE_MS;
                        if (Yards(trip.bot, trip.path.back()) <= THERE_YARDS)
                            break;
                        Spot aim = out.aim;
                        if (out.answer == Answer::Nothing || out.answer == Answer::GiveUp)
                            aim = *std::find_if(trip.route.begin(), trip.route.end() - 1,
                                                [&](Spot const& one) { return Yards(one, trip.bot) > 0.5f; });
                        if (float const left = Yards(trip.bot, aim); out.answer != Answer::Wait && left > 0.0f)
                            trip.bot = Between(trip.bot, aim, std::min(1.0f, SPEED * TICK_MS / 1000.0f / left));
                    }
                    Check(K3, trip.passes, "a gap holds no walk up", gap, pet);
                    Check(K3, (past || asked) && passMs <= PROGRESS_MS + WayRoundRules::ASK_MS + 2 * TICK_MS,
                          "not past a player in a gap", static_cast<float>(passMs), gap);
                    Check(K3, Yards(trip.bot, trip.path.back()) <= THERE_YARDS, "a walk through a gap does not arrive",
                          trip.bot.x, gap);
                    through += !asked;
                    straights += asked;
                    longest = std::max(longest, passMs);
                }
                if (!quiet)
                    std::printf(
                        "a gap of %.0f yd, the player %s, circle %.1f yd: %d past, %d straight on, %.1f s at most\n",
                        gap, middle ? "in its middle" : "at its side", SteeringRules::THREAT_PASS_YARDS + pet, through,
                        straights, static_cast<float>(longest) / 1000.0f);
            }
}

void Players(int worlds)
{
    Dice dice{std::mt19937(seed + 1)};
    PlayersByHand();
    TurnsByHand();
    PlayersMove();
    std::array<PlayerKind, 7> kinds{};
    for (PlayerKind& kind : kinds)
    {
        kind.kind.nearest = 120.0f;
        kind.kind.farthest = 200.0f;
        kind.kind.circles = 6;
        kind.kind.fights = 2;
    }
    kinds[0].kind.name = "a player stands";
    kinds[1].kind.name = "a player stands, walls";
    kinds[1].kind.walls = 14;
    kinds[2].kind.name = "a player walks to and fro";
    kinds[2].speed = SPEED;
    kinds[3].kind.name = "two players cross";
    kinds[3].speed = 5.0f;
    kinds[3].crosses = true;
    kinds[3].players = 2;
    kinds[4].kind.name = "two players, crowded, walls, flag up";
    kinds[4].kind.circles = 20;
    kinds[4].kind.walls = 14;
    kinds[4].players = 2;
    kinds[4].patienceMs = 180000;
    kinds[5].kind.name = "at a contested place";
    kinds[5].players = 2;
    kinds[5].patienceMs = 5000;
    kinds[6].kind.name = "running past, a player";
    kinds[6].kind.runs = true;
    kinds[6].kind.farthest = 300.0f;
    kinds[6].speed = 2.5f;
    for (PlayerKind const& kind : kinds)
        PlayerWalks(dice, kind, worlds);
    PassGaps(dice, worlds / 3);
}

// ---- K7: whole walks round one player, read as what a player sees (AV.51)

enum class Motion : std::uint8_t
{
    Stands,
    Ahead,
    On,
    Crosses
};

struct Scene
{
    char const* name = "";
    int walls = 0;  // 1: across the shorter way round, from the circle outward; 2: and back toward the bot, a pocket
    Motion motion = Motion::Stands;
};

struct Seen
{
    int walks = 0;
    int stands = 0;     // longer than STAND_SECONDS at a time while the grid finds a way
    int patiences = 0;  // ended by the patience
    int turns = 0;      // turned round more than 3 times in 60 s
    float longest = 0.0f;

    void Add(Seen const& other)
    {
        walks += other.walks;
        stands += other.stands;
        patiences += other.patiences;
        turns += other.turns;
        longest = std::max(longest, other.longest);
    }
};

constexpr float STAND_SECONDS = 2.5f;

// Whether a grid of 1 yd finds a way outside every circle, each where it is when the bot gets there: out of the 60 yd
// of sight, or to a nearer end
bool GridFinds(Trip const& trip, float speed)
{
    struct Node
    {
        float yards;
        int at;
        bool operator<(Node const& other) const { return yards > other.yards; }
    };
    constexpr int HALF = 61;
    constexpr int WIDE = 2 * HALF + 1;
    constexpr float SIGHT = 60.0f;
    Spot const& goal = trip.path.back();
    float const straight = Yards(trip.bot, goal);
    Spot const ahead{(goal.x - trip.bot.x) / straight, (goal.y - trip.bot.y) / straight, 0.0f};
    auto const spotOf = [&](int at)
    {
        float const x = static_cast<float>(at / WIDE - HALF);
        float const y = static_cast<float>(at % WIDE - HALF);
        return Spot{trip.bot.x + ahead.x * x - ahead.y * y, trip.bot.y + ahead.y * x + ahead.x * y, 0.0f};
    };
    auto const shut = [&](Spot const& spot, float yards)
    {
        return std::any_of(
            trip.circles.begin(), trip.circles.end(), [&](Circle const& circle)
            { return WayRoundRules::EdgeAt(circle, spot, yards / speed) < WayRoundRules::CELL_MARGIN_YARDS; });
    };
    std::vector<float> least(static_cast<std::size_t>(WIDE) * WIDE, NO_WAY);
    std::priority_queue<Node> queue;
    queue.push({0.0f, HALF * WIDE + HALF});
    least[HALF * WIDE + HALF] = 0.0f;
    while (!queue.empty())
    {
        Node const node = queue.top();
        queue.pop();
        if (node.yards > least[static_cast<std::size_t>(node.at)])
            continue;
        Spot const at = spotOf(node.at);
        float const left = Yards(at, goal);
        if (straight > SIGHT ? Yards(at, trip.bot) > SIGHT - 1.5f : left <= 1.0f && trip.Reach(at, goal) >= left)
            return true;
        for (int i = -2; i <= 2; ++i)
            for (int j = -2; j <= 2; ++j)
            {
                // The 16 directions of a knight's and a king's step
                int const a = node.at / WIDE + i;
                int const b = node.at % WIDE + j;
                if (std::max(std::abs(i), std::abs(j)) - std::min(std::abs(i), std::abs(j)) > 1 ||
                    std::abs(i * j) == 4 || (!i && !j) || a < 0 || b < 0 || a >= WIDE || b >= WIDE)
                    continue;
                int const next = a * WIDE + b;
                Spot const to = spotOf(next);
                float const yards = node.yards + Yards(at, to);
                if (yards >= least[static_cast<std::size_t>(next)] || Yards(to, trip.bot) > SIGHT || shut(to, yards) ||
                    shut(Between(at, to, 0.5f), (node.yards + yards) * 0.5f) || trip.Reach(at, to) < Yards(at, to))
                    continue;
                least[static_cast<std::size_t>(next)] = yards;
                queue.push({yards, next});
            }
    }
    return false;
}

// One walk of 150 to 200 yd with the caller's part: its patience, its small circle, the floor freed with the source,
// and the player as the game knows it: taken within 70 yd, let go past 90, and on the walk known a while where it was
// last
void SeenWalk(Dice& dice, Scene const& scene, float radius, float aside, float speed, Seen& sum)
{
    constexpr float SEEN_YARDS = 70.0f;
    constexpr float LET_GO_YARDS = 90.0f;
    constexpr float NEAR_YARDS = 45.0f;
    constexpr float TICK = static_cast<float>(TICK_MS) / 1000.0f;
    constexpr std::uint32_t FREE_MS = 10000;
    constexpr std::uint32_t LAST_MS = 900000;
    float const length = dice.In(150.0f, 200.0f);
    Spot const off{dice.In(-2.0f, 2.0f), dice.In(-2.0f, 2.0f), 0.0f};  // against the lattice
    float const angle = dice.In(0.0f, 6.283f);
    float const side = dice.Of(2) ? 1.0f : -1.0f;
    auto const along = [&](float a, float b)
    {
        return Spot{std::cos(angle) * a - std::sin(angle) * b * side, std::sin(angle) * a + std::cos(angle) * b * side,
                    0.0f};
    };
    auto const at = [&](float a, float b)
    {
        Spot const spot = along(a, b);
        return Spot{off.x + spot.x, off.y + spot.y, 0.0f};
    };
    Trip trip;
    trip.path = {at(0.0f, 0.0f), at(length, 0.0f)};
    trip.bot = trip.path.front();
    float const middle = dice.In(SEEN_YARDS + 5.0f, length - radius - 5.0f);
    float const goes = std::array<float, 3>{2.5f, 7.0f, 14.0f}[static_cast<std::size_t>(dice.Of(3))];
    Creature player;
    player.player = true;
    player.pet = 3.5f;
    Spot stands = at(middle, aside);
    if (scene.motion == Motion::Ahead)
        player.velocity = along(goes, 0.0f);
    else if (scene.motion == Motion::On)
    {
        stands = at(middle + goes * middle / speed, aside);
        player.velocity = along(-goes, 0.0f);
    }
    else if (scene.motion == Motion::Crosses)
    {
        stands = at(middle, aside - goes * middle / speed);
        player.velocity = along(0.0f, goes);
    }
    player.circle = ReachAt(stands.x, stands.y, radius);
    player.circle.id = 100;
    if (scene.walls)
    {
        float const outer = aside - radius - dice.In(10.0f, 40.0f);
        trip.walls.push_back({at(middle, -3.0f), at(middle, outer)});
        if (scene.walls > 1)
            trip.walls.push_back({at(middle, outer), at(middle - dice.In(15.0f, 45.0f), outer)});
    }
    std::uint32_t const patienceMs = radius > 40.0f ? 180000 : 60000;
    bool known = false;
    std::uint32_t seenMs = 0;
    Creature last = player;
    // A turn: 5 yd on against the 5 yd before
    std::array<Spot, 2> steps{trip.bot, trip.bot};
    bool walks = false;
    std::vector<std::uint32_t> turned;
    bool on = false;  // the caller's stop
    bool way = false;
    bool patience = false;
    bool ended = false;
    std::uint32_t sinceMs = 0;
    std::uint32_t lastMs = 0;
    std::uint32_t nearMs = 0;
    float run = 0.0f;
    float most = 0.0f;
    for (std::uint32_t nowMs = 1; !ended && nowMs < LAST_MS; nowMs += TICK_MS)
    {
        if (Yards(player.circle.at, trip.bot) <= (known ? LET_GO_YARDS : SEEN_YARDS))
        {
            known = true;
            seenMs = nowMs;
            last = player;
        }
        else
        {
            last.velocity = {};
            known = known && trip.state.on && !trip.passes &&
                    SteeringRules::StaysKnown({last.circle.at.x, last.circle.at.y}, {trip.bot.x, trip.bot.y},
                                              SEEN_YARDS, nowMs - seenMs);
        }
        trip.creatures.clear();
        if (known)
            trip.creatures.push_back(last);
        trip.Ground();
        WalkIn in = trip.In(nowMs);
        in.way.speed = speed;
        for (Circle& circle : trip.circles)
            MovesOn(circle, last.velocity.x, last.velocity.y, in.way);
        trip.searches = 0;
        WalkOut const out = Step(trip.state, in, trip);
        if (!trip.state.on && trip.floored)
        {
            trip.floor = std::make_unique<WayRoundRules::Floor>();
            trip.floored = false;
        }
        bool const waits = out.answer == Answer::Wait;
        if (trip.searches)
            way = waits && GridFinds(trip, speed);
        trip.straight = trip.straight || out.straight;
        if (out.why == Why::Threat && !trip.passes)
        {
            if (!on || nowMs - lastMs >= FREE_MS)
                sinceMs = nowMs;
            on = true;
            lastMs = nowMs;
            if (nowMs - sinceMs >= patienceMs)
            {
                trip.passes = patience = true;
                nearMs = nowMs;
            }
        }
        if (Yards(player.circle.at, trip.bot) < NEAR_YARDS)
            nearMs = nowMs;
        player.circle.at.x += player.velocity.x * TICK;
        player.circle.at.y += player.velocity.y * TICK;
        if (trip.passes && nowMs - nearMs >= FREE_MS)
            trip.passes = trip.straight = on = false;
        ended = (out.answer == Answer::GiveUp && !out.straight) || Yards(trip.bot, trip.path.back()) <= THERE_YARDS;
        run = waits && way ? run + TICK : 0.0f;
        most = std::max(most, run);
        if (waits)
            continue;
        Spot aim = out.aim;
        if (out.answer == Answer::Nothing || out.answer == Answer::GiveUp)
            aim = *std::find_if(trip.route.begin(), trip.route.end() - 1,
                                [&](Spot const& one) { return Yards(one, trip.bot) > 0.5f; });
        if (float const left = Yards(trip.bot, aim); left > 0.0f)
            trip.bot = Between(trip.bot, aim, std::min(1.0f, speed * TICK / left));
        if (float const on = Yards(steps[1], trip.bot); on >= 5.0f)
        {
            Spot const a{steps[1].x - steps[0].x, steps[1].y - steps[0].y, 0.0f};
            Spot const b{trip.bot.x - steps[1].x, trip.bot.y - steps[1].y, 0.0f};
            if (walks && a.x * b.x + a.y * b.y < -0.5f * std::hypot(a.x, a.y) * on)
                turned.push_back(nowMs);
            walks = true;
            steps = {steps[1], trip.bot};
        }
    }
    Check(K7, ended, "a walk round a player without an end");
    ++sum.walks;
    sum.stands += most > STAND_SECONDS + 0.5f * TICK;
    sum.patiences += patience;
    for (std::size_t i = 3; i < turned.size(); ++i)
        if (turned[i] - turned[i - 3] < 60000)
        {
            ++sum.turns;
            break;
        }
    sum.longest = std::max(sum.longest, most);
}

Seen SeenWalks(Dice& dice, Scene const& scene, float radius, int walks)
{
    Seen sum;
    for (world = 0; world < walks; ++world)
        SeenWalk(dice, scene, radius, 10.0f * static_cast<float>(world % 4), world / 4 % 2 ? 14.0f : 7.0f, sum);
    if (!quiet)
        std::printf(
            "round one player, %s, circle %.1f yd: %d walks, %d stand over %.1f s with a way there, %.1f s at "
            "most, %d ended by the patience, %d turn round more than 3 times a minute\n",
            scene.name, radius, sum.walks, sum.stands, STAND_SECONDS, sum.longest, sum.patiences, sum.turns);
    return sum;
}

void AtMost(int most, int count, int of, char const* what)  // `most` of a hundred
{
    Check(K7, count * 100 <= most * of, what, static_cast<float>(count), static_cast<float>(of));
}

// A pocket between two walls beside the reach. Many walks: the wrong rules fail 3 to 10 of 100
void Pocket()
{
    constexpr int POCKET_WALKS = 800;
    place = "a pocket";
    Dice dice{std::mt19937(seed + 2)};
    for (float const radius : {28.5f, 43.5f})
    {
        Seen const seen = SeenWalks(dice, Scene{place, 2}, radius, POCKET_WALKS);
        AtMost(2, seen.stands, seen.walks, "walks stand in a pocket though there is a way");
        AtMost(2, seen.patiences, seen.walks, "walks in a pocket are ended by the patience");
        AtMost(1, seen.turns, seen.walks, "walks in a pocket turn round more than 3 times a minute");
    }
}

void RoundOnePlayer()
{
    constexpr int SCENE_WALKS = 80;
    Pocket();
    Dice dice{std::mt19937(seed + 3)};
    Seen all;
    Seen standing;
    for (Scene const& scene :
         {Scene{"it stands"}, Scene{"it stands, a wall", 1}, Scene{"it walks ahead", 0, Motion::Ahead},
          Scene{"it comes on", 0, Motion::On}, Scene{"it crosses", 0, Motion::Crosses},
          Scene{"it crosses, a wall", 1, Motion::Crosses}, Scene{"it comes on, a pocket", 2, Motion::On}})
        for (float const radius : {28.5f, 43.5f})
        {
            place = scene.name;
            Seen const seen = SeenWalks(dice, scene, radius, SCENE_WALKS);
            all.Add(seen);
            if (scene.motion == Motion::Stands)
                standing.Add(seen);
        }
    place = "round one player";
    AtMost(1, all.stands, all.walks, "walks stand though there is a way");
    AtMost(1, standing.patiences, standing.walks, "walks round one that stands are ended by the patience");
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 59> MUTANTS{{
    {Mutant::InstanceNotAsked, "walks on after its unit in the open world too", 4},
    {Mutant::UnitWaitNotAsked, "walks on without the 10 s", 4},
    {Mutant::WayNotJudged, "leaves out the circles on the way it walks", 6},
    {Mutant::QuestionNotJudged, "asks among circles it did not judge", 6},
    {Mutant::OpenRouteNotJudged, "leaves out the circles far along a route it walks open", 6},
    {Mutant::RowNamesTheNearest, "names the nearest circle where a farther one shut the way", 1},
    {Mutant::SearchesTwice, "searches twice in one look", 1},
    {Mutant::NothingStruck, "strikes no answer", 2},
    {Mutant::StruckLeastRises, "forgets the least cost with a strike", 2},
    {Mutant::ForgottenGivenBack, "begins anew with the walk source", 2},
    {Mutant::WaitsForStayer, "waits for one that stays put", 3},
    {Mutant::NoWaitClock, "waits longer than 30 s in one walk", 3},
    {Mutant::WaitsBesideStruck, "waits for a creature beside a struck way", 3},
    {Mutant::GivesUpCutShort, "takes a search cut short for no way", 4},
    {Mutant::DropsRoundOnOneLook, "drops a way round on one look", 4},
    {Mutant::LostForever, "never ends the looks on a way round", 4},
    {Mutant::StruckForever, "strikes for the whole walk", 4},
    {Mutant::RunsBeforeWait, "runs past before it waited", 5},
    {Mutant::CountsOutsideTheWalk, "counts outside the walk's state", 6},
    {Mutant::AskedByTheClockOnly, "walks a closed way until the next question", 7},
    {Mutant::ForgetsTheHidden, "walks into one it saw a moment ago", 7},
    {Mutant::StruckRoundEnds, "gives up when the way round is struck", 4},
    {Mutant::RouteThroughShut, "fights on a route that a shut circle lies on or beside", 1},
    {Mutant::RouteNoClock, "keeps no clock of a fight on the route without a way", 2},
    {Mutant::RouteOpensAll, "opens the second one's circle before the fight with the first", 7},
    {Mutant::EntersAtTheEdge, "goes round inside the yard the layer keeps", 1},
    {Mutant::NextInThePlane, "goes on from the piece above the bot", 7},
    {Mutant::FollowsAPlace, "takes a follower's walk for one to a place", 2},
    {Mutant::AnyUnitIsTheSame, "goes on with the walk after another unit", 2},
    {Mutant::UnitYardsLeftOut, "counts no yard of the unit's", 4},
    {Mutant::AnewWhenGivenBack, "begins a follower's clocks anew when given back", 2},
    {Mutant::EveryStirCounts, "counts every small move of the unit", 2},
    {Mutant::RouteNotAsked, "fights on the route through a wall", 7},
    {Mutant::RouteNotCut, "asks a follower's whole route when its unit stands in a reach", 2},
    {Mutant::CutYardsLeftOut, "leaves the yards cut off out of the cost", 2},
    {Mutant::UnitWaitEnds, "ends the wait for the unit after 30 s", 4},
    {Mutant::AnyWalkIsCut, "waits for a goal in a reach without a unit", 2},
    {Mutant::RouteNamesTheSecond, "fights the second of two out of the first one's circle", 7},
    {Mutant::PastBesideAnother, "runs past with a second circle on the way", 9},
    {Mutant::PastEndsInside, "runs past to an end in the creature's circle", 9},
    {Mutant::PastShortRoute, "runs past on a route it knows too little of", 9},
    {Mutant::PastNotStruck, "runs past again where it was noticed", 9},
    {Mutant::PastNoClock, "runs past for ever where it stands", 9},
    {Mutant::PastLiftedByProgress, "lifts a run past's strike with the ways'", 9},
    {Mutant::PastMustEnter, "runs past only a creature whose circle the route enters", 9},
    {Mutant::HeldNever, "asks anew inside the circle it runs through", 9},
    {Mutant::HeldThoughClosed, "runs on inside though a second circle closes the way", 9},
    {Mutant::HeldWithoutClock, "keeps no clock while it asks nothing inside", 9},
    {Mutant::HeldToTheEdge, "asks anew within the margin before the edge", 9},
    {Mutant::HeldThoughStruck, "runs on inside after the notice", 9},
    {Mutant::KeptThoughClosed, "does not look at a kept way again", 7},
    {Mutant::KeptIsProgress, "counts a kept look as progress", 2},
    {Mutant::KeptWithoutEnd, "keeps its way look after look without end", 4},
    {Mutant::KeptThoughStruck, "keeps a struck way", 1},
    {Mutant::OpenRouteGivenUp, "gives up a route that nothing shuts", 4},
    {Mutant::OpenThroughShut, "ignores a shut circle at the bot's own height", 4},
    {Mutant::OpenNoClock, "keeps no clock of an open route", 2},
    {Mutant::OpenThoughStruck, "walks an open route again that it tried in vain", 2},
    {Mutant::OpenNotWatched, "looks at no creature that comes onto an open route", 4},
}};

// The players' wrong rules: caught by Players
struct PlayerRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
    WayRoundRules::Mutant way = WayRoundRules::Mutant::None;
    void (*drawn)() = nullptr;  // the walks that catch it; else Players
    SteeringRules::Mutant known = SteeringRules::Mutant::None;
};

constexpr std::array<PlayerRow, 20> PLAYER_MUTANTS{{
    {Mutant::PlayerUnseen, "walks through a player's circle behind a wall", K1},
    {Mutant::PlayerClocksRun, "runs its clocks while a player shuts the route", K2},
    {Mutant::PlayerNoReason, "answers a player as a creature", K2},
    {Mutant::PlayerRoundStruck, "goes round no player after an old strike", K2},
    {Mutant::PlayerTimeCounts, "counts the time before the player came", K2},
    {Mutant::PlayerAtUnitLeftOut, "waits for a unit in a player's circle", K2},
    {Mutant::PassHeld, "runs no clock on the way past", K3},
    {Mutant::PassNeverStraight, "never goes straight on", K3},
    {Mutant::StraightWhenCutShort, "goes straight on when a search was cut short", K3},
    {Mutant::FightsInReach, "fights in a player's reach", K4},
    {Mutant::PastInReach, "runs past a creature in a player's reach", K4},
    {Mutant::PastThePlayer, "runs past a player", K4},
    {Mutant::AnyCircleIsAPlayer, "takes a creature for a player", K5},
    {Mutant::KeptAtAPlayer, "keeps its way though a player shuts the route", K2},
    {Mutant::PlayerStandsAtTheRim, "has a player stand at the rim of the sight", K6},
    {Mutant::None, "has a player stand where it is", K6, WayRoundRules::Mutant::CirclesStandStill},
    {Mutant::GivenBackInSight, "gives the source back when the next 60 yd are clear", K7, WayRoundRules::Mutant::None,
     Pocket},
    {Mutant::RoundWithoutEnd, "turns back at a player without end", K2, WayRoundRules::Mutant::None, TurnsByHand},
    {Mutant::RoundShutForGood, "stands though the player has moved", K2, WayRoundRules::Mutant::None, TurnsByHand},
    {Mutant::None, "forgets a player it goes round 90 yd off", K7, WayRoundRules::Mutant::None, Pocket,
     SteeringRules::Mutant::ThreatLetGo},
}};

// The wrong rules of the layer under a way and in a run past: caught by LayerWalks
struct LayerRow
{
    char const* rule;
    Layer layer;
    WayRoundRules::Mutant way;
    WayCircleRules::Mutant circle;
    AwarenessRules::FlightMutant flight = AwarenessRules::FlightMutant::None;
    int invariant = 8;
};

constexpr std::array<LayerRow, 7> LAYER_MUTANTS{{
    {"compares heights with the route the bot left", Layer::LeftRoute, WayRoundRules::Mutant::None,
     WayCircleRules::Mutant::None},
    {"passes no creature at another height", Layer::AsBuilt, WayRoundRules::Mutant::NonePassed,
     WayCircleRules::Mutant::None},
    {"passes a creature though the step enters its band", Layer::AsBuilt, WayRoundRules::Mutant::PassedInTheBand,
     WayCircleRules::Mutant::None},
    {"searches a way without the pet", Layer::AsBuilt, WayRoundRules::Mutant::None,
     WayCircleRules::Mutant::PetForgotten},
    {"runs past away from the creature's home", Layer::AsBuilt, WayRoundRules::Mutant::None,
     WayCircleRules::Mutant::None, AwarenessRules::FlightMutant::PassHomeKept, 9},
    {"runs past from nothing", Layer::AsBuilt, WayRoundRules::Mutant::None, WayCircleRules::Mutant::None,
     AwarenessRules::FlightMutant::PassNothingBehind, 9},
    {"turns back to a point it was pushed aside of", Layer::AsBuilt, WayRoundRules::Mutant::None,
     WayCircleRules::Mutant::None, AwarenessRules::FlightMutant::PassPointsReached, 9},
}};
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    All(WORLDS);
    LayerWalks();
    Players(WORLDS);
    RoundOnePlayer();
    long failed = 0;
    long passed = 0;
    for (int i = 1; i <= K7; ++i)
    {
        std::printf("%c%d: %ld checks passed, %ld failed\n", LetterOf(i), NumberOf(i), tally.passed[i],
                    tally.failed[i]);
        failed += tally.failed[i];
        passed += tally.passed[i];
        if (!tally.passed[i])
        {
            std::printf("FAILED %c%d: no check of its own\n", LetterOf(i), NumberOf(i));
            ++failed;
        }
    }
    if (argc > 1)
    {
        std::printf("walk-choice, seed %u: %ld passed, %ld failed\n", seed, passed, failed);
        return failed ? 1 : 0;
    }
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        tally = {};
        mutant = row.mutant;
        All(row.invariant == 6 ? WORLDS : WORLDS / 4);  // a question among unjudged circles differs in few worlds
        mutant = Mutant::None;
        bool const caught = tally.failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by C%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught", row.invariant,
                    tally.failed[row.invariant]);
        ++(caught ? passed : failed);
    }
    for (PlayerRow const& row : PLAYER_MUTANTS)
    {
        tally = {};
        mutant = row.mutant;
        WayRoundRules::mutant = row.way;
        SteeringRules::mutant = row.known;
        if (row.drawn)
            row.drawn();
        else
            Players(WORLDS / 6);
        mutant = Mutant::None;
        SteeringRules::mutant = SteeringRules::Mutant::None;
        WayRoundRules::mutant = WayRoundRules::Mutant::None;
        bool const caught = tally.failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by K%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught",
                    NumberOf(row.invariant), tally.failed[row.invariant]);
        ++(caught ? passed : failed);
    }
    for (LayerRow const& row : LAYER_MUTANTS)
    {
        tally = {};
        layer = row.layer;
        WayRoundRules::mutant = row.way;
        WayCircleRules::mutant = row.circle;
        AwarenessRules::flightMutant = row.flight;
        LayerWalks();
        layer = Layer::AsBuilt;
        WayRoundRules::mutant = WayRoundRules::Mutant::None;
        WayCircleRules::mutant = WayCircleRules::Mutant::None;
        AwarenessRules::flightMutant = AwarenessRules::FlightMutant::None;
        bool const caught = tally.failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by C%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught", row.invariant,
                    tally.failed[row.invariant]);
        ++(caught ? passed : failed);
    }
    std::printf("walk-choice: %ld passed, %ld failed\n", passed, failed);
    return failed ? 1 : 0;
}
