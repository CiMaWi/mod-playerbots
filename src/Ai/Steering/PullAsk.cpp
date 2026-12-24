/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PullAsk.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "Awareness.h"
#include "AwarenessInternal.h"
#include "Creature.h"
#include "GameTime.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SteeringStore.h"
#include "Timer.h"
#include "WalkWay.h"
#include "WayCircleRules.h"
#include "WorldLog.h"

namespace Steering
{
namespace
{
using AwarenessRules::Picture;
using AwarenessRules::Seen;
using PullBudgetRules::Said;
using PullRules::NoPull;
using WayRoundRules::Spot;

// A hunter's shot has a least range
constexpr float SHOT_LEAST_YARDS = 8.0f;

// Stands still within one update of the bot
std::uint32_t Now() { return static_cast<std::uint32_t>(GameTime::GetGameTimeMS().count()); }

// A bot that could begin a pull now
bool MayPull(PlayerbotAI* botAI, Player* bot)
{
    return bot && bot->IsInWorld() && bot->IsAlive() && !bot->IsInCombat() && !bot->IsInFlight() &&
           !bot->GetTransport() && !bot->GetVehicle() && !Awareness::Fleeing(botAI);
}

// What PullRules::Find asks for
struct PullAsks
{
    Player* bot;
    Picture const& picture;
    Creature const* target;
    WayRoundRules::Floor* floor;
    bool hidden;

    WayRoundRules::Answer Way(WayRoundRules::Input const& in) const
    {
        WayRoundRules::Walk walk;
        auto const ground = [this](Spot const& a, Spot const& b) { return Ground(a, b); };
        return WayRoundRules::Ask(in, *floor, walk, SearchScratch(), ground);
    }

    float Ground(Spot const& a, Spot const& b) const { return WayGround(bot, a, b); }

    bool Sees(Spot const& a, Spot const& b) const
    {
        float const eyes = bot->GetCollisionHeight();
        return bot->GetMap()->isInLineOfSight(a.x, a.y, a.z + eyes, b.x, b.y, b.z + eyes, bot->GetPhaseMask(),
                                              LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
    }

    bool Answers(std::int16_t slot) const
    {
        Creature const* const callee =
            ObjectAccessor::GetCreature(*bot, ObjectGuid(picture.units[static_cast<std::size_t>(slot)].guid));
        return callee && Awareness::AnswersUnsighted(target, callee, bot, hidden);
    }
};

PullRules::Input InputOf(PlayerbotAI* botAI, Player* bot, Picture const& picture, std::int16_t slot)
{
    PullRules::Input in;
    in.picture = &picture;
    in.target = slot;
    in.way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    in.way.speed = std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    in.callRadius = Awareness::AssistRadius();
    in.careful = Awareness::CareStretch(botAI);
    if (AwarenessRules::OpensFromRange(picture.self.role))
    {
        bool const shoots = bot->getClass() == CLASS_HUNTER;
        in.shotYards = botAI->GetRange(shoots ? "shoot" : "spell");
        in.shotLeastYards = shoots ? SHOT_LEAST_YARDS : 0.0f;
    }
    return in;
}

// Whoever joins the target's fight by its call or its formation while the bot draws it off: asked where the target
// stands, with the bot where it opens, and where it is fought. PullRules asked the line between
AwarenessRules::UnitList PullJoiners(Player* bot, Picture const& picture, std::int16_t slot,
                                     PullRules::Plan const& plan)
{
    Picture there = picture;
    there.self.x = plan.open.x;
    there.self.y = plan.open.y;
    there.self.z = plan.open.z;
    AwarenessRules::UnitList joins = Awareness::JoinersIn(bot, there, slot, AwarenessRules::CallReach::Chain);
    Seen& target = there.units[static_cast<std::size_t>(slot)];
    there.self.x = target.x = plan.stand.x;
    there.self.y = target.y = plan.stand.y;
    there.self.z = target.z = plan.stand.z;
    AwarenessRules::UnitList const more = Awareness::JoinersIn(bot, there, slot, AwarenessRules::CallReach::Chain);
    joins.formation |= more.formation;
    for (std::uint8_t i = 0; i < more.size && joins.size < AwarenessRules::PICTURE_SIZE; ++i)
        if (std::find(joins.refs.begin(), joins.refs.begin() + joins.size, more.refs[i]) ==
            joins.refs.begin() + joins.size)
            joins.refs[joins.size++] = more.refs[i];
    return joins;
}

// The fight judged at the plan's places
bool TakenThere(Player* bot, PullRules::Input const& in, PullRules::Plan const& plan)
{
    std::array<AwarenessRules::Approach, WayRoundRules::WAY_MAX + 1> pieces;
    std::size_t const count = PullRules::PiecesOf(plan, in.way.speed, pieces);
    return AwarenessRules::JudgeTarget(*in.picture, AwarenessRules::THE_BOT, in.target,
                                       PullJoiners(bot, *in.picture, in.target, plan), in.careful, 0,
                                       {pieces.data(), count})
        .take;
}

// The circles of the walk's question at the bot's place, the creatures the walk does not know as unseen
void CirclesFor(PlayerbotAI* botAI, Player* bot, Store const& store, WayStore& around, WayRoundRules::Input& in)
{
    in.goal = in.bot;
    ReadCircles(botAI, bot, store, {}, around, in, getMSTime());
    in.circles = around.circles.data();
    in.circleCount = around.circleCount;
    in.players = around.players;
    std::span<std::uint64_t const> known;
    if (store.way)
        known = std::span(store.way->state.known).first(store.way->state.knownCount);
    for (std::size_t c = 0; c < around.circleCount; ++c)
        if (((around.hidden & ~around.players) >> c & 1u) && !std::ranges::count(known, around.circles[c].id))
            around.circles[c].entry = WayRoundRules::Entry::Unseen;
}

// How a plan that took more than one call ended: seconds the bot stood for it, the calls, and the yards it went
void AnsweredRow(Player* bot, PullStore const& pull, std::uint64_t target, NoPull why, std::uint32_t now)
{
    PullBudgetRules::Budget const& budget = pull.budget;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "pull_asked", PullRules::Word(why),
                       static_cast<float>(now - budget.openMs) / 1000.0f,
                       {{"calls", static_cast<float>(budget.openCalls)},
                        {"yards", bot->GetExactDist2d(pull.begunAt.x, pull.begunAt.y)}},
                       ObjectGuid(target).GetEntry());
}

// One call about this creature: PullRules::Find once
void Call(PlayerbotAI* botAI, Player* bot, Store& store, std::uint64_t target)
{
    static PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_VALUE, "awareness pull");
    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? row : nullptr);
    std::uint32_t const now = Now();
    WayStore around;
    WayRoundRules::Input way;
    way.bot = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    CirclesFor(botAI, bot, store, around, way);
    // The circles may have made the picture anew
    Picture const& picture = Awareness::Look(botAI);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, target);
    Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(target));
    PullStore& pull = *store.pull;
    if (slot < 0 || !creature)
    {
        if (pull.budget.openId == target)
            PullBudgetRules::Drop(pull.budget);
        return;
    }
    Seen const& seen = picture.units[slot];
    if (pull.budget.openId != target)
        pull.begunAt = way.bot;
    PullRules::Tried& tried = PullBudgetRules::Call(pull.budget, target, {seen.x, seen.y, seen.z}, now);
    if (store.way && store.way->floor)
        pull.floor = store.way->floor;
    FloorAt(bot, way.bot, pull.floor);

    PullRules::Input in = InputOf(botAI, bot, picture, slot);
    in.way.circles = way.circles;
    in.way.circleCount = way.circleCount;
    in.way.players = way.players;
    in.floor = pull.floor.get();
    PullAsks const asks{bot, picture, creature, pull.floor.get(), Awareness::Hidden(bot)};
    PullRules::Plan plan = PullRules::Find(in, tried, asks);
    if (plan.Found() && !TakenThere(bot, in, plan))
    {
        plan.why = NoPull::Joins;
        plan.wait = false;
    }
    if (plan.why == NoPull::NotYet)
    {
        // The bot stands from now on, not from the next look
        store.nextWatchMs = getMSTime();
        botAI->AddWork(BotWork::Steer);
        return;
    }
    if (pull.budget.openCalls > 1)
        AnsweredRow(bot, pull, target, plan.why, now);
    PullBudgetRules::Answered(pull.budget, plan, now);
    botAI->AddWork(BotWork::Steer);  // until the floor is freed
}

// What is known of the creature's pull; false: nothing
bool Tell(Player* bot, Picture const& picture, Seen const& seen, PullStore const* pull,
          AwarenessRules::TargetAnswer& answer)
{
    if (!pull)
        return false;
    auto const holds = [&](PullBudgetRules::Kept const& kept)
    {
        std::array<WayRoundRules::Circle, AwarenessRules::PICTURE_SIZE> circles;
        std::size_t count = 0;
        float const petYards = PetYards(bot);
        float const age = static_cast<float>(getMSTimeDiff(picture.builtMs, getMSTime())) / 1000.0f;
        for (std::size_t i = 0; i < picture.count; ++i)
            if (WayCircleRules::HasCircle(picture.units[i]))
                circles[count++] = WayCircleRules::CircleOf(picture.units[i], nullptr, age, petYards);
        return PullRules::Keeps(kept.open, kept.stand, kept.id, circles.data(), count);
    };
    PullBudgetRules::Kept const* kept = nullptr;
    Said const said = PullBudgetRules::Read(pull->budget, seen.guid, {seen.x, seen.y, seen.z}, Now(), holds, &kept);
    if (said == Said::Unasked)
        return false;
    if (said == Said::Open)
    {
        answer.asks = true;
        answer.reason = AwarenessRules::TargetReason::Unknown;
    }
    else if (said == Said::Found)
    {
        answer.pull = answer.planned = true;
        answer.points = {kept->shoots,  kept->open.x,  kept->open.y, kept->open.z,
                         kept->stand.x, kept->stand.y, kept->stand.z};
    }
    return true;
}
}  // namespace

void AnswerPull(PlayerbotAI* botAI, std::uint64_t target, AwarenessRules::TargetAnswer& answer, bool mayCall)
{
    Player* const bot = botAI->GetBot();
    // With mates beside it the bot does not pull: they would go to the creature. A formation comes from any distance
    if (answer.mates || answer.joins.formation || !MayPull(botAI, bot))
        return;
    // Once more after a call, with its answer
    for (bool called : {false, true})
    {
        Picture const& picture = Awareness::Look(botAI);
        std::int16_t const slot = AwarenessRules::SlotOf(picture, target);
        Creature const* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(target));
        if (slot < 0 || !creature)
            return;
        Seen const& seen = picture.units[slot];
        if (Tell(bot, picture, seen, botAI->steering ? botAI->steering->pull.get() : nullptr, answer))
            return;
        PullRules::Input const in = InputOf(botAI, bot, picture, slot);
        PullAsks const asks{bot, picture, creature, nullptr, Awareness::Hidden(bot)};
        if (!PullRules::Ahead(in, asks).Found())
            return;
        // Too far off for the points: the call comes when the bot is nearer
        if (WayRoundRules::Yards(in.way.bot, {seen.x, seen.y, seen.z}) > in.way.numbers.sightYards)
        {
            answer.pull = true;
            return;
        }
        Store* const store = mayCall && !called ? StoreForPull(botAI, bot) : nullptr;
        if (!store)
            break;
        if (!store->pull)
        {
            store->pull = std::make_unique<PullStore>();
            if (store->wayAsked)
                PullBudgetRules::NoteWay(store->pull->budget, store->wayAskedMs);
        }
        if (!PullBudgetRules::MayCall(store->pull->budget, target, Now()))
            break;
        Call(botAI, bot, *store, target);
    }
    answer.asks = true;
    answer.reason = AwarenessRules::TargetReason::Unknown;
}

void NoteWayAsked(Store& store)
{
    store.wayAsked = true;
    store.wayAskedMs = Now();
    if (store.pull)
        PullBudgetRules::NoteWay(store.pull->budget, store.wayAskedMs);
}

std::uint64_t StandsForPull(PlayerbotAI const* botAI)
{
    PullStore const* const pull = botAI->steering ? botAI->steering->pull.get() : nullptr;
    return pull && PullBudgetRules::Stands(pull->budget, Now()) ? pull->budget.openId : 0;
}

bool StepPull(PlayerbotAI* botAI, Player* bot, Store& store)
{
    if (!store.pull)
        return false;
    PullBudgetRules::Budget& budget = store.pull->budget;
    std::uint32_t const now = Now();
    if (std::uint64_t const target = budget.openId)
    {
        if (!MayPull(botAI, bot))
            PullBudgetRules::Drop(budget);
        else if (PullBudgetRules::Expire(budget, now))
            AnsweredRow(bot, *store.pull, target, budget.tried.why, now);
        else if (PullBudgetRules::MayCall(budget, target, now))
            if (StoreForPull(botAI, bot))
                Call(botAI, bot, store, target);
    }
    if (!PullBudgetRules::Idle(budget, now))
        return true;
    store.pull.reset();
    return false;
}
}  // namespace Steering
