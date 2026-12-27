/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The plan of a pull (src/Ai/Awareness/PullRules.h; awareness-supervised INTERFACE.md §5): the invariants L1 to L5 over
// made-up camps with the real way round, each plan also carried out among creatures that notice, chase and call for
// help as the core's do; F6 is the plan's form (nearest, floor, sight, the shot, the wait) and Q7 what one call may ask
// (AV.53), C8 an enemy that shoots, drawn round a corner (AV7d). One wrong rule or more for each.

#define PULL_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <vector>

#include "PullRules.h"

namespace
{
using namespace PullRules;
using WayRoundRules::Between;

constexpr int INVARIANTS = 8;
constexpr char const* NAMES = "-LLLLLFQC";
constexpr int WORLDS = 1500;
constexpr float SPEED = 7.0f;
constexpr float CHASE_SPEED = 8.0f;
constexpr float WANDER_SPEED = 2.5f;
constexpr float CALL_YARDS = 10.0f;
constexpr float TICK = 0.1f;
constexpr float ASK_SECONDS = 2.0f;
constexpr float FIGHT_SECONDS = 15.0f;

std::array<long, INVARIANTS + 1> passed{};
std::array<long, INVARIANTS + 1> failed{};
bool quiet = false;
int world = 0;
char const* place = "";

void Check(int invariant, bool ok, char const* what, float a = 0.0f, float b = 0.0f)
{
    ++(ok ? passed : failed)[invariant];
    if (!ok && !quiet && failed[invariant] <= 5)
        std::printf("FAILED %c%d %s %d: %s (%.2f, %.2f)\n", NAMES[invariant], invariant, place, world, what, a, b);
}

struct Dice
{
    std::mt19937 engine;

    float In(float low, float high) { return low + (high - low) * static_cast<float>(engine() % 100001) / 100000.0f; }
    int Of(int n) { return static_cast<int>(engine() % static_cast<unsigned>(n)); }
};

struct Mob
{
    Spot at;
    Spot origin;
    float reach = 15.0f;
    float wander = 0.0f;
    int faction = 0;
    int level = 0;
    bool neutral = false;
    bool casts = false;
    std::vector<Spot> path;                    // walked to its end
    std::optional<Spot> leash = std::nullopt;  // its reset point, when that is not its origin
    // The carrying out
    Spot to;
    float rest = 0.0f;
    bool fights = false;
    float callIn = 0.0f;

    Spot const& Leash() const { return leash ? *leash : origin; }
};

struct Wall
{
    Spot a;
    Spot b;
    bool low = false;    // a ditch: no floor, but seen across
    bool hedge = false;  // walked through, but not seen through; casts go through it
};

struct Camp
{
    std::vector<Mob> mobs;  // the first is the target
    std::vector<Wall> walls;
    Spot bot;
    Spot player{};  // one the bot keeps away from this far, 0: none
    float playerYards = 0.0f;

    enum class For
    {
        Feet,
        Eyes,
        Casts
    };

    float Reach(Spot const& a, Spot const& b, For what = For::Feet) const
    {
        auto const cross = [](Spot const& o, Spot const& p, Spot const& q)
        { return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x); };
        float reach = Yards(a, b);
        float const length = reach;
        for (Wall const& wall : walls)
        {
            if ((what != For::Feet && wall.low) || (what != For::Eyes && wall.hedge))
                continue;
            float const p = cross(wall.a, wall.b, a);
            float const q = cross(wall.a, wall.b, b);
            if ((p > 0.0f) != (q > 0.0f) && (cross(a, b, wall.a) > 0.0f) != (cross(a, b, wall.b) > 0.0f))
                reach = std::min(reach, length * p / (p - q));
        }
        return reach;
    }

    bool Clear(Spot const& a, Spot const& b) const { return Reach(a, b) >= Yards(a, b) - 0.01f; }
    bool Sees(Spot const& a, Spot const& b) const { return Reach(a, b, For::Eyes) >= Yards(a, b) - 0.01f; }
    bool Casts(Spot const& a, Spot const& b) const { return Reach(a, b, For::Casts) >= Yards(a, b) - 0.01f; }
};

float ToSegment(Spot const& a, Spot const& b, Spot const& p)
{
    return Yards(Between(a, b, WayRoundRules::ShareNearest(a, b, p)), p);
}

std::unique_ptr<WayRoundRules::Floor> const theFloor = std::make_unique<WayRoundRules::Floor>();
std::unique_ptr<WayRoundRules::Scratch> const scratch = std::make_unique<WayRoundRules::Scratch>();

struct Asks
{
    Camp const& camp;
    int ways = 0;
    int questions = 0;
    Spot end{};  // of the last way asked

    WayRoundRules::Answer Way(WayRoundRules::Input const& in)
    {
        ++ways;
        end = in.goal;
        WayRoundRules::Walk walk;
        auto const ground = [this](Spot const& a, Spot const& b) { return camp.Reach(a, b); };
        return WayRoundRules::Ask(in, *theFloor, walk, *scratch, ground);
    }
    float Ground(Spot const& a, Spot const& b)
    {
        ++questions;
        return camp.Reach(a, b);
    }
    bool Sees(Spot const& a, Spot const& b)
    {
        ++questions;
        return camp.Sees(a, b);
    }
    bool Casts(Spot const& a, Spot const& b)
    {
        ++questions;
        return camp.Casts(a, b);
    }
    bool Answers(std::int16_t slot) const
    {
        return camp.mobs[static_cast<std::size_t>(slot)].faction == camp.mobs[0].faction;
    }
};

struct Question
{
    Picture picture;
    std::vector<Circle> circles;
    Input in;
    Plan plan;
    int calls = 0;

    explicit Question(Camp const& camp, float shot = 0.0f, float spent = 0.0f, bool closes = false)
    {
        picture.self.guid = 1;
        picture.self.x = camp.bot.x;
        picture.self.y = camp.bot.y;
        picture.self.speed = SPEED;
        for (Mob const& mob : camp.mobs)
        {
            Seen& unit = picture.units[picture.count++];
            unit.guid = 100 + picture.count;
            unit.side = mob.neutral ? AwarenessRules::Side::Neither : AwarenessRules::Side::Enemy;
            unit.levelDiff = static_cast<std::int16_t>(mob.level);
            unit.x = mob.at.x;
            unit.y = mob.at.y;
            unit.z = mob.at.z;
            unit.homeX = mob.origin.x;
            unit.homeY = mob.origin.y;
            unit.casts = mob.casts;
            unit.reachYards = mob.neutral ? 0.0f : mob.reach;
            unit.bandYards = 10.0f;
            unit.inSight = camp.Sees(camp.bot, mob.at);
            unit.wanderYards = mob.wander;
            unit.wanderSpeed = mob.wander > 0.0f ? WANDER_SPEED : 0.0f;
            if (mob.path.empty())
                continue;
            unit.busy = AwarenessRules::Busy::OnPath;
            unit.motion = AwarenessRules::Motion::Path;
            unit.aheadSpeed = WANDER_SPEED;
            Spot const direction = mob.path.front();
            float const share = std::min(1.0f, WANDER_SPEED * 10.0f / std::max(0.1f, Yards(mob.at, direction)));
            Spot const end = Between(mob.at, direction, share);
            unit.aheadCount = 1;
            unit.aheadX[0] = end.x;
            unit.aheadY[0] = end.y;
            unit.moveX = (end.x - mob.at.x) / 10.0f;
            unit.moveY = (end.y - mob.at.y) / 10.0f;
        }
        for (std::size_t i = 0; i < picture.count; ++i)
            if (WayCircleRules::HasCircle(picture.units[i]))
                circles.push_back(WayCircleRules::CircleOf(picture.units[i], nullptr, 0.0f, 0.0f));
        if (camp.playerYards > 0.0f)
        {
            Circle player;
            player.id = 99;
            player.at = camp.player;
            player.radius = camp.playerYards;
            in.way.players = 1u << circles.size();
            circles.push_back(player);
        }
        in.picture = &picture;
        in.target = 0;
        in.leash = camp.mobs[0].Leash();
        in.way.bot = camp.bot;
        in.way.speed = SPEED;
        in.way.circles = circles.data();
        in.way.circleCount = circles.size();
        in.floor = theFloor.get();
        in.shotYards = shot;
        in.shotLeastYards = shot > 0.0f ? 8.0f : 0.0f;
        in.closes = closes;
        in.spentSeconds = spent;
        Ask(camp);
    }

    // Until the plan is answered
    void Ask(Camp const& camp)
    {
        Tried tried;
        std::vector<float> directions;
        do
        {
            Asks asks{camp};
            plan = Find(in, tried, asks);
            ++calls;
            Check(7, asks.ways <= 1, "more than one way asked in a call", static_cast<float>(asks.ways));
            Check(7, asks.questions <= 24, "too many questions in a call", static_cast<float>(asks.questions));
            if (asks.ways != 1)
                continue;
            float const direction = std::atan2(asks.end.y - camp.mobs[0].at.y, asks.end.x - camp.mobs[0].at.x);
            for (float const before : directions)
                Check(7, std::abs(before - direction) > 0.001f, "the same direction asked again", direction);
            directions.push_back(direction);
        } while (plan.why == NoPull::NotYet && calls < 40);
        Check(7, plan.why != NoPull::NotYet && calls <= 4 && directions.size() <= 3, "it asks on and on",
              static_cast<float>(calls), static_cast<float>(directions.size()));
        Check(7, !tried.sectors && !tried.ways, "an answer leaves what was tried");
        AheadOfIt(camp);
        if (plan.Found())
            AsJudged();
    }

    // The tests before any call refuse nothing that has a plan
    void AheadOfIt(Camp const& camp) const
    {
        Asks asks{camp};
        Plan const ahead = PullRules::Ahead(in, asks);
        Check(7, !asks.ways && !asks.questions, "the tests before a call ask the map");
        Check(7, ahead.Found() ? plan.why != NoPull::Company : plan.why == ahead.why,
              "the tests before a call say otherwise", static_cast<float>(ahead.why), static_cast<float>(plan.why));
    }

    // The judgement at the plan's places takes the target alone, and the plan's distances hold when read again
    void AsJudged() const
    {
        std::array<Approach, WayRoundRules::WAY_MAX + 1> pieces;
        std::size_t const count = PiecesOf(plan, SPEED, pieces);
        AwarenessRules::TargetAnswer const there = AwarenessRules::JudgeTarget(
            picture, AwarenessRules::THE_BOT, in.target, {}, in.careful, 0, {pieces.data(), count});
        Check(6, there.take && !there.joins.size, "the judgement at the stand point does not take it",
              static_cast<float>(there.joins.size), static_cast<float>(there.weight));
        std::uint64_t const target = picture.units[static_cast<std::size_t>(in.target)].guid;
        Check(6, Keeps(plan.open, plan.stand, target, circles.data(), circles.size()), "a new plan does not keep");
        std::vector<Circle> moved = circles;
        Circle come;
        come.id = 999;
        come.at = plan.stand;
        come.at.x += 19.0f;
        come.radius = 10.0f;
        moved.push_back(come);
        Check(6, !Keeps(plan.open, plan.stand, target, moved.data(), moved.size()), "a plan beside a new circle keeps");
        moved.back().id = target;
        Check(6, Keeps(plan.open, plan.stand, target, moved.data(), moved.size()), "the target's own circle counts");
    }
};

void ReadFloor(Spot const& bot)
{
    std::vector<WayRoundRules::FloorPoint> points;
    int const i = WayRoundRules::Floor::Index(bot.x);
    int const j = WayRoundRules::Floor::Index(bot.y);
    int const half = WayRoundRules::FLOOR_HALF;
    for (int a = -half; a <= half; ++a)
        for (int b = -half; b <= half; ++b)
        {
            Spot const at{static_cast<float>(i + a) * WayRoundRules::FLOOR_STEP_YARDS,
                          static_cast<float>(j + b) * WayRoundRules::FLOOR_STEP_YARDS, 0.0f};
            if (Yards(at, bot) <= WayRoundRules::FLOOR_RADIUS_YARDS)
                points.push_back({at, 1});
        }
    theFloor->Build(bot, points.data(), points.size());
    theFloor->askedCount = theFloor->askedHere = 0;
}

// Where the creature is after `seconds` as the bot can know it
Spot KnownPlace(Mob const& mob, float seconds)
{
    if (mob.path.empty())
        return mob.at;
    float const length = Yards(mob.at, mob.path.front());
    return Between(mob.at, mob.path.front(), std::min(1.0f, WANDER_SPEED * seconds / std::max(0.1f, length)));
}

// One plan against §5, from the camp and not from the rule's own sums
void CheckPlan(Camp const& camp, Plan const& plan, float shot, bool closes)
{
    Mob const& target = camp.mobs[0];
    bool near = false;
    for (std::size_t m = 1; m < camp.mobs.size(); ++m)
        near = near || (camp.mobs[m].faction == target.faction && !camp.mobs[m].neutral &&
                        Yards(camp.mobs[m].at, target.at) <= CALL_YARDS + 3.0f);
    Check(5, !near || !plan.Found(), "a pull though another would answer the call");
    if (!plan.Found())
        return;

    // L2: the call reaches nobody all the way from its place to the stand point
    for (std::size_t m = 1; m < camp.mobs.size(); ++m)
        if (camp.mobs[m].faction == target.faction && !camp.mobs[m].neutral)
            Check(2, ToSegment(target.at, plan.stand, camp.mobs[m].at) > CALL_YARDS + 2.99f,
                  "its call reaches another on the way", ToSegment(target.at, plan.stand, camp.mobs[m].at));

    // One that shoots is drawn out of its sight, by a bot that must strike it, or fought where it stands
    bool const corner = target.casts && (closes || shot <= 0.0f);
    bool const here = corner && Yards(plan.stand, target.at) <= 4.01f;
    Check(8, plan.corner == (corner && !here), "a corner told where there is none");
    if (corner && !here)
    {
        Check(8, !camp.Casts(target.at, plan.stand), "the stand point is in its sight");
        Check(8, !camp.Casts(target.origin, plan.stand), "the stand point is in sight of its home");
        Check(8, Yards(plan.open, plan.stand) <= 15.01f, "the corner is far from the notice point",
              Yards(plan.open, plan.stand));
        for (std::size_t m = 1; m < camp.mobs.size(); ++m)
            if (camp.mobs[m].faction == target.faction && !camp.mobs[m].neutral)
                Check(8,
                      ToSegment(plan.open, plan.stand, camp.mobs[m].at) > CALL_YARDS + 2.99f &&
                          ToSegment(target.at, plan.open, camp.mobs[m].at) > CALL_YARDS + 2.99f,
                      "its call reaches another on its way round the corner");
    }
    float const comes = !closes && shot > 0.0f ? 0.0f : (corner && !here) || (shot > 0.0f && !here) ? 8.0f : 3.0f;
    Check(8, plan.comesSeconds == comes, "waited for too long or too short at the stand point", plan.comesSeconds);

    // L1: walked at the bot's pace, the wait at the notice point and the steps nearer included
    std::vector<Spot> places(plan.way.points.begin(), plan.way.points.begin() + plan.way.count);
    // Of a way to the rim of the sight only that way is walked: the rest is asked again there
    if (!plan.outOfSight)
        places.push_back(plan.stand);
    for (std::size_t m = 1; m < camp.mobs.size(); ++m)
    {
        Mob const& mob = camp.mobs[m];
        if (mob.neutral || !camp.Sees(camp.bot, mob.at) || Yards(mob.at, camp.bot) <= mob.reach + 1.0f)
            continue;
        float seconds = 0.0f;
        float least = 1000.0f;
        for (std::size_t i = 0; i + 1 < places.size(); ++i)
        {
            float const length = Yards(places[i], places[i + 1]);
            for (float s = 0.0f; s <= length; s += 0.5f)
            {
                Spot const at = Between(places[i], places[i + 1], length > 0.0f ? s / length : 0.0f);
                least = std::min(least, Yards(at, KnownPlace(mob, std::min(10.0f, seconds + s / SPEED))) - mob.reach);
            }
            seconds += length / SPEED;
        }
        Check(1, least >= 0.0f, "another's circle holds the bot on the way", least);
        Spot const end = KnownPlace(mob, 10.0f);
        Check(1, ToSegment(mob.at, end, plan.stand) >= mob.reach + 9.99f, "the stand point is near another's circle",
              ToSegment(mob.at, end, plan.stand) - mob.reach);
        Check(1, ToSegment(mob.at, end, plan.open) >= mob.reach + 5.99f, "the notice point is near another's circle",
              ToSegment(mob.at, end, plan.open) - mob.reach);
        // L2: a wanderer that can be there in time does not come near enough on the way back
        float const from = ToSegment(plan.open, plan.stand, mob.at) - mob.reach;
        if (mob.wander > 0.0f && from < WANDER_SPEED * (seconds - 0.5f))
            Check(2, ToSegment(plan.open, plan.stand, mob.origin) > mob.reach + mob.wander, "a wanderer can come there",
                  ToSegment(plan.open, plan.stand, mob.origin) - mob.reach, mob.wander);
    }

    Check(3, Yards(plan.stand, target.Leash()) <= 25.01f, "the stand point is beyond the leash",
          Yards(plan.stand, target.Leash()));
    Check(3, Yards(plan.open, target.Leash()) <= 25.01f, "the notice point is beyond the leash",
          Yards(plan.open, target.Leash()));
    Check(4, plan.seconds <= 30.0f, "the plan takes too long", plan.seconds);

    Spot const& last = plan.way.points[plan.way.count - 1];
    float const sight = WayRoundRules::Numbers{}.sightYards;
    Check(6, Yards(plan.way.points[0], camp.bot) < 0.01f, "the way begins elsewhere");
    if (plan.outOfSight)
    {
        // The way's own end is OUTSIDE_YARDS farther out than the notice point
        Check(6, Yards(camp.bot, plan.open) > sight - OUTSIDE_YARDS - 1.0f,
              "a way ends short of a notice point in sight", Yards(camp.bot, plan.open));
        Check(6, Yards(camp.bot, last) <= sight + 4.0f, "the way leads beyond the sight", Yards(camp.bot, last));
    }
    else
        Check(6, Yards(last, plan.open) < 0.51f, "the way leads elsewhere", Yards(last, plan.open));
    // The way round asks the floor of the first 40 yd
    float ahead = 0.0f;
    for (std::size_t i = 0; i + 1 < plan.way.count && ahead < WayRoundRules::GROUND_AHEAD_YARDS; ++i)
    {
        Spot const& a = plan.way.points[i];
        Spot const& b = plan.way.points[i + 1];
        float const asked = std::min(Yards(a, b), WayRoundRules::GROUND_AHEAD_YARDS - ahead);
        Check(6, camp.Reach(a, b) >= asked - 0.05f, "no floor on the way", camp.Reach(a, b), Yards(a, b));
        ahead += Yards(a, b);
    }
    Check(6, camp.Clear(plan.open, plan.stand), "no floor on the way back");
    Check(6, camp.Sees(plan.open, target.at), "the target is not seen from the notice point");
    Check(6, camp.Sees(plan.stand, plan.open), "the way back is not seen from the stand point");
    float const open = Yards(plan.open, target.at);
    if (shot > 0.0f)
    {
        Check(6, plan.shoots && open <= shot + 0.01f && open >= 7.99f, "no shot from there", open);
        if (!target.neutral && target.reach + 2.0f < shot)
            Check(6, open > std::min(target.reach, 20.9f), "it is noticed before it shoots", open, target.reach);
    }
    else
        Check(6, !plan.shoots && (target.neutral || open < target.reach), "it is not noticed there", open,
              target.reach);
    Check(6, corner || Yards(plan.stand, target.at) >= open - 0.01f, "the stand point is nearer than the notice point");
}

struct Outcome
{
    bool begun = false;   // the target fights the bot
    bool joined = false;  // another one does, too
    bool left = false;
    float seconds = 0.0f;  // until the fight at the stand point, or left
    float leash = 0.0f;    // the target's farthest place from its home
    float came = 0.0f;     // how near it was when the bot's wait at the stand point was over
};

void Step(Spot& at, Spot const& to, float yards)
{
    float const length = Yards(at, to);
    at = length <= yards ? to : Between(at, to, yards / length);
}

// The plan carried out: the question is asked again every 2 s on the way, as the walk does
Outcome CarryOut(Camp camp, Dice& dice, float shot, bool closes)
{
    Outcome out;
    Question first(camp, shot, 0.0f, closes);
    float unseen = 0.0f;
    bool follows = false;
    Plan plan = first.plan;
    std::size_t next = 1;
    float ask = ASK_SECONDS;
    float waited = 0.0f;
    float fought = 0.0f;
    bool there = false;
    std::vector<std::pair<float, std::size_t>> called;
    Mob& target = camp.mobs[0];
    for (float now = 0.0f; now < 60.0f && fought < FIGHT_SECONDS; now += TICK)
    {
        // The bot
        if (target.fights)
        {
            Step(camp.bot, plan.stand, SPEED * TICK);
            if (Yards(camp.bot, plan.stand) < 0.1f)
            {
                if (fought == 0.0f)
                    out.seconds = now;
                fought += TICK;
                if (fought <= plan.comesSeconds)
                    out.came = Yards(camp.bot, target.at);
            }
        }
        else if (!there)
        {
            if (ask <= 0.0f)
            {
                Question again(camp, shot, now, closes);
                if (!again.plan.Found())
                {
                    out.left = true;
                    out.seconds = now;
                    return out;
                }
                plan = again.plan;
                next = 1;
                ask = ASK_SECONDS;
            }
            ask -= TICK;
            float yards = SPEED * TICK;
            while (next < plan.way.count && yards > 0.0f)
            {
                float const length = Yards(camp.bot, plan.way.points[next]);
                Step(camp.bot, plan.way.points[next], yards);
                yards -= length;
                if (yards >= 0.0f)
                    ++next;
            }
            there = next >= plan.way.count;
        }
        else if (waited < 3.0f && !plan.shoots)
            waited += TICK;
        else
        {
            if (!plan.shoots && Yards(camp.bot, target.at) > MELEE_YARDS)
                Step(camp.bot, target.at, SPEED * TICK);
            if (plan.shoots || Yards(camp.bot, target.at) <= MELEE_YARDS + 0.5f)
                target.fights = out.begun = true;
        }
        // The creatures
        for (std::size_t m = 0; m < camp.mobs.size(); ++m)
        {
            Mob& mob = camp.mobs[m];
            if (!mob.fights && !mob.neutral && Yards(mob.at, camp.bot) < mob.reach && camp.Sees(mob.at, camp.bot))
                mob.fights = true;
            if (mob.fights)
            {
                if (m)
                {
                    out.joined = true;
                    return out;
                }
                out.begun = true;
                // One that casts follows once the bot has been out of its sight for 4 s (AV7d's fact)
                unseen = camp.Casts(mob.at, camp.bot) ? 0.0f : unseen + TICK;
                follows = follows || !mob.casts || unseen >= 4.0f;
                if (follows && Yards(mob.at, camp.bot) > 3.0f)
                    Step(mob.at, camp.bot, CHASE_SPEED * TICK);
                out.leash = std::max(out.leash, Yards(mob.at, mob.Leash()));
                if (mob.callIn <= 0.0f)
                {
                    for (std::size_t other = 1; other < camp.mobs.size(); ++other)
                        if (camp.mobs[other].faction == mob.faction && !camp.mobs[other].neutral &&
                            Yards(camp.mobs[other].at, mob.at) <= CALL_YARDS)
                            called.emplace_back(now + 2.0f, other);
                    mob.callIn = 3.0f;
                }
                mob.callIn -= TICK;
                continue;
            }
            if (!mob.path.empty())
            {
                Step(mob.at, mob.path.front(), WANDER_SPEED * TICK);
                if (Yards(mob.at, mob.path.front()) < 0.1f && mob.path.size() > 1)
                    mob.path.erase(mob.path.begin());
            }
            else if (mob.wander > 0.0f && (mob.rest -= TICK) <= 0.0f)
            {
                Step(mob.at, mob.to, WANDER_SPEED * TICK);
                if (Yards(mob.at, mob.to) < 0.1f)
                {
                    mob.rest = dice.In(0.0f, 6.0f);
                    float const angle = dice.In(0.0f, 6.28f);
                    float const yards = dice.In(0.0f, mob.wander);
                    mob.to = {mob.origin.x + yards * std::cos(angle), mob.origin.y + yards * std::sin(angle), 0.0f};
                }
            }
        }
        for (auto const& [when, who] : called)
            if (when <= now)
            {
                out.joined = true;
                return out;
            }
    }
    return out;
}

Camp MadeUp(Dice& dice, bool casts)
{
    Camp camp;
    int const count = 1 + dice.Of(8);
    float const spread = dice.In(12.0f, 45.0f);
    for (int m = 0; m < count; ++m)
    {
        Mob mob;
        mob.origin = {dice.In(-spread, spread), dice.In(-spread, spread), 0.0f};
        mob.reach = dice.In(5.0f, 17.0f);
        mob.faction = dice.Of(5) == 0;
        mob.neutral = dice.Of(12) == 0;
        mob.at = mob.origin;
        int const kind = dice.Of(10);
        if (kind < 4)
        {
            mob.wander = dice.In(3.0f, 8.0f);
            float const angle = dice.In(0.0f, 6.28f);
            float const yards = dice.In(0.0f, mob.wander);
            mob.at = {mob.origin.x + yards * std::cos(angle), mob.origin.y + yards * std::sin(angle), 0.0f};
        }
        else if (kind == 4 && m)
            mob.path = {{dice.In(-spread, spread), dice.In(-spread, spread), 0.0f},
                        {dice.In(-spread, spread), dice.In(-spread, spread), 0.0f}};
        mob.to = mob.at;
        camp.mobs.push_back(mob);
    }
    for (int w = dice.Of(4) - 1; w > 0; --w)
    {
        Spot const a{dice.In(-spread, spread), dice.In(-spread, spread), 0.0f};
        camp.walls.push_back({a, {a.x + dice.In(-20.0f, 20.0f), a.y + dice.In(-20.0f, 20.0f), 0.0f}, dice.Of(2) == 0});
    }
    camp.mobs[0].casts = casts;
    // Houses about it
    for (int h = casts ? 2 + dice.Of(3) : 0; h > 0; --h)
    {
        float const angle = dice.In(0.0f, 6.28f);
        float const yards = dice.In(8.0f, 18.0f);
        Spot const low{camp.mobs[0].at.x + yards * std::cos(angle) - 4.0f,
                       camp.mobs[0].at.y + yards * std::sin(angle) - 3.0f, 0.0f};
        Spot const high{low.x + dice.In(6.0f, 10.0f), low.y + dice.In(5.0f, 8.0f), 0.0f};
        Spot const left{low.x, high.y, 0.0f};
        Spot const right{high.x, low.y, 0.0f};
        for (Wall const& wall : {Wall{low, left}, Wall{left, high}, Wall{high, right}, Wall{right, low}})
            camp.walls.push_back(wall);
    }
    // The bot stands outside every circle, 25 to 50 yd from the target
    for (int tries = 0; tries < 200; ++tries)
    {
        float const angle = dice.In(0.0f, 6.28f);
        float const yards = dice.In(25.0f, 50.0f);
        camp.bot = {camp.mobs[0].at.x + yards * std::cos(angle), camp.mobs[0].at.y + yards * std::sin(angle), 0.0f};
        if (std::all_of(camp.mobs.begin(), camp.mobs.end(),
                        [&](Mob const& mob) { return Yards(mob.at, camp.bot) > mob.reach + 4.0f; }))
            break;
    }
    return camp;
}

struct Table
{
    std::array<long, static_cast<std::size_t>(NoPull::Count)> why{};
    long begun = 0;
    long joined = 0;
    long left = 0;
    long mayWait = 0;  // no plan now, but the one in the way moves
    long corners = 0;  // drawn out of its sight
    long came = 0;     // ... and there when the bot had waited for it
};

struct Bot
{
    char const* name;
    float shot;
    bool closes;
    bool atCaster;
};
constexpr Bot BOTS[] = {{"made-up camp", 0.0f, false, false},
                        {"made-up camp, shot,", 30.0f, false, false},
                        {"made-up camp, caster,", 0.0f, false, true},
                        {"made-up camp, shot by a melee bot,", 28.5f, true, false},
                        {"made-up camp, caster shot by a melee bot,", 28.5f, true, true}};

void MadeUpCamps(int worlds, std::uint32_t seed, Bot const& bot, Table& table)
{
    float const shot = bot.shot;
    place = bot.name;
    for (world = 0; world < worlds; ++world)
    {
        Dice dice{std::mt19937(seed + static_cast<std::uint32_t>(world))};
        Camp const camp = MadeUp(dice, bot.atCaster);
        ReadFloor(camp.bot);
        Question const question(camp, shot, 0.0f, bot.closes);
        CheckPlan(camp, question.plan, shot, bot.closes);
        ++table.why[static_cast<std::size_t>(question.plan.why)];
        table.mayWait += question.plan.wait;
        if (!question.plan.Found())
            continue;
        Outcome const out = CarryOut(camp, dice, shot, bot.closes);
        table.begun += out.begun || out.joined;
        table.joined += out.joined;
        table.left += out.left;
        if (out.joined)
            continue;
        bool const corner = bot.atCaster && Yards(question.plan.stand, camp.mobs[0].at) > 4.01f;
        table.corners += corner && out.begun;
        table.came += corner && out.begun && out.came <= 5.0f;
        Check(3, out.leash <= 30.0f, "the target is led beyond its leash", out.leash);
        Check(4, out.seconds <= 30.0f, "the pull takes too long", out.seconds, question.plan.seconds);
    }
    // On another way it may be out of its sight before it is noticed, and near when it is
    Check(8, !bot.atCaster || (table.corners > 0 && table.came * 10 >= table.corners * 9),
          "one that shoots does not come to the stand point", static_cast<float>(table.came),
          static_cast<float>(table.corners));
    Check(2, table.joined * 20 < table.begun, "a second enemy in too many pulls", static_cast<float>(table.joined),
          static_cast<float>(table.begun));
}

Mob At(float x, float y, float reach = 15.0f)
{
    Mob mob;
    mob.at = mob.origin = mob.to = {x, y, 0.0f};
    mob.reach = reach;
    return mob;
}

Plan Drawn(char const* name, Camp const& camp, float shot = 0.0f, float spent = 0.0f, bool closes = false)
{
    place = name;
    world = 0;
    ReadFloor(camp.bot);
    Question const question(camp, shot, spent, closes);
    CheckPlan(camp, question.plan, shot, closes);
    return question.plan;
}

// A way search that ends halfway, whatever it is asked
struct ShortAsks : Asks
{
    WayRoundRules::Answer Way(WayRoundRules::Input const& in)
    {
        ++ways;
        WayRoundRules::Answer answer;
        answer.result = WayRoundRules::Result::Clear;
        answer.way.points[0] = in.bot;
        answer.way.points[1] = Between(in.bot, in.goal, 0.5f);
        answer.way.count = 2;
        return answer;
    }
};

// The notice point out of sight (AV.59): a plan to the rim of the sight; in sight a way that ends short is none
void FarCamps()
{
    auto const begun = [](char const* name, Camp const& camp)
    {
        Plan const plan = Drawn(name, camp);
        float const yards = Yards(plan.open, camp.bot);
        Check(6, plan.Found() && plan.outOfSight && yards >= 58.0f && yards <= 70.0f, "no pull begun out of sight",
              static_cast<float>(plan.why), yards);
    };
    // Alone, its near side taken by two others: the notice point lies behind it, nothing between
    for (float const away : {56.0f, 60.0f, 64.0f})
        begun("out of sight, behind it",
              {{At(0.0f, 0.0f), At(20.0f, 18.0f, 12.0f), At(20.0f, -18.0f, 12.0f)}, {}, {away, 0.0f, 0.0f}});
    // The camp of the live case pull-rim, from the far side of the way round it
    for (Spot const& from : {Spot{19.8f, -36.0f, 0.0f}, Spot{22.0f, -40.0f, 0.0f}})
        begun("out of sight, round a camp",
              {{At(34.2f, 16.5f), At(30.0f, 0.0f), At(33.0f, -3.0f), At(28.0f, 3.5f)}, {}, from});

    Camp const seen{{At(0.0f, 0.0f)}, {}, {40.0f, 0.0f, 0.0f}};
    ReadFloor(seen.bot);
    Question question(seen);
    Tried tried;
    Plan cut;
    do
    {
        ShortAsks asks{{seen}};
        cut = Find(question.in, tried, asks);
    } while (cut.why == NoPull::NotYet);
    place = "a way cut short in sight";
    Check(6, cut.why == NoPull::Way, "a way that ends short in sight is a plan", static_cast<float>(cut.why));
}

// Camps drawn by hand: what must be found, and why there is none
void DrawnCamps()
{
    Spot const bot{40.0f, 0.0f, 0.0f};
    auto const why = [](Plan const& plan) { return static_cast<float>(plan.why); };

    Plan plan = Drawn("alone", {{At(0.0f, 0.0f)}, {}, bot});
    Check(6, plan.Found(), "no pull of a creature alone", why(plan));
    Check(6, Yards(plan.stand, {}) <= 18.0f, "a stand point farther than it need be", Yards(plan.stand, {}));
    Check(6, plan.stand.x > 10.0f, "led to the far side of the target", plan.stand.x);

    place = "without floor";
    theFloor->Build(bot, nullptr, 0);
    Question const nowhere({{At(0.0f, 0.0f)}, {}, bot});
    Check(6, nowhere.plan.why == NoPull::Leash, "a stand point without floor", why(nowhere.plan));

    // It takes about 9 s
    plan = Drawn("asked again after 12 s", {{At(0.0f, 0.0f)}, {}, bot}, 0.0f, 12.0f);
    Check(4, plan.Found(), "given up too soon", why(plan));
    plan = Drawn("asked again after 26 s", {{At(0.0f, 0.0f)}, {}, bot}, 0.0f, 26.0f);
    Check(4, plan.why == NoPull::Late, "it goes on past its time", why(plan));

    // All the floor lies 25 yd below it
    Mob above = At(0.0f, 0.0f);
    above.at.z = above.origin.z = 25.0f;
    place = "above the floor";
    Question const below({{above}, {}, bot});
    Check(6, below.plan.why == NoPull::Notice, "noticed from far below", why(below.plan));

    Mob neutral = At(0.0f, 0.0f);
    neutral.neutral = true;
    plan = Drawn("neutral", {{neutral}, {}, bot});
    Check(6, plan.Found() && Yards(plan.open, {}) <= 5.0f, "one that attacks nobody is not walked up to",
          Yards(plan.open, {}));

    // One 15 yd from three others: pulled away from them
    Camp camp{
        {At(0.0f, 0.0f, 12.0f), At(-15.0f, 0.0f, 12.0f), At(-20.0f, 5.0f, 12.0f), At(-20.0f, -5.0f, 12.0f)}, {}, bot};
    plan = Drawn("at the rim", camp);
    Check(6, plan.Found() && plan.stand.x > 0.0f, "no pull from the rim of a camp", why(plan), plan.stand.x);
    // The bot comes from the other side: round the camp
    camp.bot = {-42.0f, 0.0f, 0.0f};
    plan = Drawn("round the camp", camp);
    Check(6, plan.Found() && plan.way.count > 3, "no way round the camp", why(plan));

    // Its neighbour answers at 9 yd and at 12: a group; a wanderer is waited for, one that stands is not
    for (float const yards : {9.0f, 12.0f})
    {
        camp = {{At(0.0f, 0.0f), At(-yards, 0.0f)}, {}, bot};
        plan = Drawn("a pair", camp);
        Check(5, plan.why == NoPull::Company && !plan.wait, "a pair is no group", why(plan), yards);
        camp.mobs[1].wander = 5.0f;
        plan = Drawn("a wanderer beside it", camp);
        Check(6, plan.why == NoPull::Company && plan.wait && plan.creature == 102, "a wanderer is not waited for",
              why(plan));
        camp.mobs.push_back(At(0.0f, -yards));
        plan = Drawn("a wanderer and one that stands", camp);
        Check(6, plan.why == NoPull::Company && !plan.wait && plan.creature == 103, "it waits for one that stands",
              why(plan));
        // The target itself walks off (AV.56)
        camp.mobs[0].wander = 5.0f;
        camp.mobs[1].wander = 0.0f;
        plan = Drawn("it wanders beside two that stand", camp);
        Check(6, plan.why == NoPull::Company && plan.wait, "a target that wanders is not waited for", why(plan), yards);
        camp = {{At(0.0f, 0.0f), At(-yards, 0.0f)}, {}, bot};
        camp.mobs[1].faction = 1;
        camp.mobs[1].reach = 3.0f;
        plan = Drawn("a stranger beside it", camp);
        Check(6, plan.Found(), "one that answers nobody makes a group", why(plan));
    }

    // Others on all sides, out of its call: no stand point
    camp = {{At(0.0f, 0.0f)}, {}, bot};
    for (int k = 0; k < 8; ++k)
        camp.mobs.push_back(At(22.0f * std::cos(k * 0.785f), 22.0f * std::sin(k * 0.785f)));
    camp.bot = {60.0f, 0.0f, 0.0f};
    plan = Drawn("in the middle of a camp", camp);
    Check(6, plan.why == NoPull::Stand && !plan.wait, "a pull out of the middle of a camp", why(plan));

    // Three that hardly notice anybody but answer its call, a yard out of it: whichever way it is led, one hears it
    camp = {{At(0.0f, 0.0f, 12.0f), At(13.5f, 0.0f, 1.0f), At(-6.75f, 11.7f, 1.0f), At(-6.75f, -11.7f, 1.0f)}, {}, bot};
    plan = Drawn("led past another", camp);
    Check(6, plan.why == NoPull::Call, "a pull past one that hears its call", why(plan));

    // The nearest ground is behind a wall, or a ditch, on all sides but one
    for (bool const low : {false, true})
    {
        camp = {{At(0.0f, 0.0f)}, {}, bot};
        for (float const side : {-1.0f, 1.0f})
        {
            camp.walls.push_back({{15.5f * side, -15.5f, 0.0f}, {15.5f * side, 15.5f, 0.0f}, low});
            camp.walls.push_back({{-15.5f, 15.5f * side, 0.0f}, {6.0f * side, 15.5f * side, 0.0f}, low});
        }
        plan = Drawn(low ? "in a ditch" : "in a walled yard", camp);
        Check(6, plan.Found(), "no pull where the ground is cut", why(plan));
    }

    // A hedge round it: from no place on any side is it seen, which takes more questions than one call has
    camp = {{At(0.0f, 0.0f)}, {}, bot};
    for (float const side : {-6.0f, 6.0f})
    {
        camp.walls.push_back({{side, -6.0f, 0.0f}, {side, 6.0f, 0.0f}, false, true});
        camp.walls.push_back({{-6.0f, side, 0.0f}, {6.0f, side, 0.0f}, false, true});
    }
    plan = Drawn("behind a hedge", camp, 30.0f);
    Check(6, plan.why == NoPull::Sight, "a shot through a hedge", why(plan));

    // A player beside the lane the bot stands in; the way back out of it is long
    camp = {{At(0.0f, 0.0f)},
            {{{28.0f, -6.0f, 0.0f}, {100.0f, -6.0f, 0.0f}}, {{28.0f, 6.0f, 0.0f}, {100.0f, 6.0f, 0.0f}}},
            {50.0f, 0.0f, 0.0f}};
    plan = Drawn("through a lane", camp);
    Check(6, plan.Found(), "no pull through a lane", why(plan));
    camp.player = {36.0f, 5.0f, 0.0f};
    camp.playerYards = 10.0f;
    plan = Drawn("a player at the lane", camp);
    for (std::size_t i = 0; i + 1 < plan.way.count; ++i)
        Check(1, ToSegment(plan.way.points[i], plan.way.points[i + 1], camp.player) >= camp.playerYards,
              "a pull through a player's circle", why(plan));

    camp = {{At(0.0f, 0.0f)}, {}, bot};
    camp.mobs[0].level = 8;
    plan = Drawn("strong", camp);
    Check(6, plan.why == NoPull::Strong, "a pull of one too strong", why(plan));

    // From afar: outside its circle, and nearer than the shot where a neighbour's call would be reached
    plan = Drawn("shot", {{At(0.0f, 0.0f)}, {}, bot}, 30.0f);
    Check(6, plan.Found() && Yards(plan.open, plan.stand) < 0.01f, "no shot at one alone", why(plan));
    // Its circle and the bot's pet leave no place outside within the leash
    plan = Drawn("wide circle", {{At(0.0f, 0.0f, 24.0f)}, {}, bot}, 28.5f);
    Check(6, plan.Found() && Yards(plan.open, {}) >= 20.9f, "no shot at one with a wide circle", why(plan));
    // Its circle is wider than the shot
    plan = Drawn("short shot", {{At(0.0f, 0.0f, 22.0f)}, {}, bot}, 15.0f);
    Check(6, plan.Found() && Yards(plan.open, {}) <= 15.0f, "no shot from inside its circle", why(plan));

    // One that shoots, a house between it and the bot: behind it, the notice point beside it
    auto const here = [](Plan const& made) { return Yards(made.stand, {}) <= 4.01f; };
    Mob caster = At(0.0f, 0.0f);
    caster.casts = true;
    for (float const shot : {0.0f, 28.5f})
    {
        camp = {{caster}, {}, bot};
        plan = Drawn("a caster in the open", camp, shot, 0.0f, true);
        Check(8, plan.Found() && here(plan), "one that shoots is left in the open though nobody joins", why(plan));
        for (bool const hedge : {false, true})
        {
            Spot const low{9.0f, -4.0f, 0.0f};
            Spot const high{15.0f, 4.0f, 0.0f};
            Spot const left{low.x, high.y, 0.0f};
            Spot const right{high.x, low.y, 0.0f};
            camp.walls = {{low, left, false, hedge},
                          {left, high, false, hedge},
                          {high, right, false, hedge},
                          {right, low, false, hedge}};
            plan = Drawn(hedge ? "a caster behind a hedge" : "a caster beside a house", camp, shot, 0.0f, true);
            Check(8, plan.Found() && here(plan) == hedge, "no corner, or one it casts through", why(plan),
                  plan.stand.x);
        }
        // Others beside it: not fought where it stands
        camp = {{caster, At(-19.0f, 0.0f, 14.0f)}, {}, bot};
        plan = Drawn("a caster beside another", camp, shot, 0.0f, true);
        Check(8, !plan.Found(), "one that shoots is fought beside another");
        // Away from its home: not fought where it stands, beyond the leash; nearer, only on the side of its home
        for (float const away : {40.0f, 23.0f})
        {
            Mob strayed = caster;
            strayed.origin.x = -away;
            plan = Drawn("a caster away from its home", {{strayed}, {}, bot}, shot, 0.0f, true);
            Check(3, plan.Found() == (away < 25.0f), "a caster beyond its leash", why(plan), away);
            // CN23a: the leash hangs on its reset point, not on its spawn
            Mob reset = strayed;
            reset.leash = reset.at;
            plan = Drawn("a caster far from its spawn at its reset point", {{reset}, {}, bot}, shot, 0.0f, true);
            Check(3, plan.Found(), "a leash measured from the spawn", why(plan), away);
        }
    }
    // A bot that attacks from afar needs no corner
    plan = Drawn("a caster shot at", {{caster}, {}, bot}, 28.5f);
    Check(8, plan.Found() && Yards(plan.open, plan.stand) < 0.01f, "a shooter goes up to one that shoots", why(plan));
}

void All(int worlds, std::uint32_t seed, bool print)
{
    DrawnCamps();
    FarCamps();
    for (Bot const& bot : BOTS)
    {
        Table table;
        MadeUpCamps(worlds, seed, bot, table);
        if (!print)
            continue;
        std::printf("%s %d: %ld pulls begun, %ld with a second enemy, %ld left on the way, %ld to wait for;", place,
                    worlds, table.begun, table.joined, table.left, table.mayWait);
        if (bot.atCaster)
            std::printf(" %ld of %ld came round a corner;", table.came, table.corners);
        for (std::size_t w = 0; w < table.why.size(); ++w)
            if (table.why[w])
                std::printf(" %s %ld", Word(static_cast<NoPull>(w)), table.why[w]);
        std::printf("\n");
    }
}

struct MutantRow
{
    Mutant mutant;
    int invariant;
    char const* rule;
};

constexpr MutantRow MUTANTS[] = {
    {Mutant::OthersOpen, 1, "the others' circles are open"},
    {Mutant::NoticeAnywhere, 1, "noticed beside another's circle"},
    {Mutant::StandAnywhere, 1, "stands beside another's circle"},
    {Mutant::CallsAtItsPlaceOnly, 2, "the call is asked at the target's place only"},
    {Mutant::NoticedAnyHeight, 6, "noticed from any height"},
    {Mutant::JoinsNotAsked, 2, "who joins on the way is not asked"},
    {Mutant::NoLeash, 3, "no leash"},
    {Mutant::NoTime, 4, "no bound of time"},
    {Mutant::CompanyIgnored, 5, "a neighbour is no company"},
    {Mutant::CompanyNoMargin, 5, "the call without its margin"},
    {Mutant::WaitsForStanding, 6, "waits for one that stands"},
    {Mutant::OnlyNeighbourMoves, 6, "does not wait when only the target moves"},
    {Mutant::GroundNotAsked, 6, "the floor is not asked"},
    {Mutant::SightNotAsked, 6, "the sight is not asked"},
    {Mutant::AnyStrength, 6, "the strength is not judged"},
    {Mutant::FarthestStand, 6, "the farthest stand point"},
    {Mutant::ShootsNoticed, 6, "shoots from inside its circle"},
    {Mutant::WaysAtOnce, 7, "asks for all ways at once"},
    {Mutant::QuestionsNotCounted, 7, "the questions are not counted"},
    {Mutant::TriedForgotten, 7, "forgets the directions it tried"},
    {Mutant::CallsNotCounted, 7, "asks as often as it likes"},
    {Mutant::ShooterFollows, 8, "one that shoots is drawn like any other"},
    {Mutant::CornerAnywhere, 8, "a corner in its sight"},
    {Mutant::NeverAtItsPlace, 8, "one that shoots is left where there is no corner"},
    {Mutant::AtItsPlaceFirst, 8, "one that shoots is fought where it stands though there is a corner"},
    {Mutant::NeverFar, 6, "no pull whose notice point is out of sight"},
    {Mutant::FarInSight, 6, "a way that ends short of a notice point in sight"},
};
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::atoi(argv[1])) : 20261225u;
    All(WORLDS, seed, true);
    long good = 0;
    long bad = 0;
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        std::printf("%c%d: %ld passed, %ld failed\n", NAMES[i], i, passed[i], failed[i]);
        good += passed[i];
        bad += failed[i] + (passed[i] == 0);
    }
    if (argc > 1)
    {
        std::printf("pull-rules, seed %u: %ld passed, %ld failed\n", seed, good, bad);
        return bad ? 1 : 0;
    }
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        passed = failed = {};
        mutant = row.mutant;
        All(WORLDS / 3, seed, false);
        mutant = Mutant::None;
        bool const caught = failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by %c%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught",
                    NAMES[row.invariant], row.invariant, failed[row.invariant]);
        ++(caught ? good : bad);
    }
    std::printf("pull-rules: %ld passed, %ld failed\n", good, bad);
    return bad ? 1 : 0;
}
