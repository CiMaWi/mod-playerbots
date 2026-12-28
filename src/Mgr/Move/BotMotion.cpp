/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotMotion.h"

#include <algorithm>
#include <memory>

#include "Action.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "LastMovementValue.h"
#include "Map.h"
#include "MapCollisionData.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectDefines.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PricedEnds.h"
#include "Steering.h"
#include "Timer.h"
#include "WaterBoxes.h"
#include "WaterWay.h"

namespace BotMotion
{
namespace
{
MovementSlot SlotOf(BotMotionRules::Order const& order)
{
    return BotMotionRules::InControlledSlot(order) ? MOTION_SLOT_CONTROLLED : MOTION_SLOT_ACTIVE;
}

// Whether the engine took the order. It drops an order in silence, and the slot can then hold the order of another
bool Taken(Unit const& mover, BotMotionRules::Order const& order)
{
    // Only a jump goes past the flag
    if (order.word != BotMotionRules::Word::Jump && mover.HasUnitFlag(UNIT_FLAG_DISABLE_MOVE))
        return false;

    return BotMotionRules::HasPlace(order.word) || (order.target && order.target != mover.GetGUID().GetRawValue());
}

// The unit that got the recorded order, while it is the bot or carries the bot
Unit const* FindMover(Store const& store, Player const& bot)
{
    if (store.mover == bot.GetGUID().GetRawValue())
        return &bot;

    Unit const* const base = bot.GetVehicleBase();
    return base && store.mover == base->GetGUID().GetRawValue() ? base : nullptr;
}

// Where the way that the launch found ends. A vessel's points are its own, and a jump's first spline can be the walk to
// its take-off
BotMotionRules::Place WayEnd(Unit const& mover, BotMotionRules::Order const& order)
{
    if (order.word == BotMotionRules::Word::Jump || mover.movespline->Finalized() || mover.movespline->onTransport)
        return order.place;

    G3D::Vector3 const end = mover.movespline->FinalDestination();
    return {end.x, end.y, end.z};
}

Store& Made(PlayerbotAI* botAI, Unit const& mover)
{
    Store& store = StoreOf(*botAI);
    store.mover = mover.GetGUID().GetRawValue();
    store.mapId = mover.GetMapId();
    store.instanceId = mover.GetInstanceId();
    return store;
}

// The record and the engine as they stand now
struct Settled
{
    BotMotionRules::MoveRecord record;
    BotMotionRules::Look look;
};

Settled SettledNow(PlayerbotAI* botAI)
{
    Settled now;
    if (!botAI->motion)
        return now;
    now.look = LookAt(*botAI->motion, *botAI->GetBot());
    now.record = botAI->motion->record;
    BotMotionRules::Settle(now.record, now.look);
    return now;
}

// ... without a walk that an action gave up since (LastMovement::Release)
Settled SettledWalk(PlayerbotAI* botAI, LastMovement const& last)
{
    Settled now = SettledNow(botAI);
    if (last.walk != now.record.launch)
        BotMotionRules::Release(now.record);
    return now;
}
}  // namespace

BotMotionRules::Look LookAt(Store const& store, Player const& bot)
{
    BotMotionRules::Look look;
    Unit const* const mover = FindMover(store, bot);
    Unit const& stands = mover ? *mover : bot;
    look.place = {stands.GetPositionX(), stands.GetPositionY(), stands.GetPositionZ()};
    look.otherMap = bot.GetMapId() != store.mapId || bot.GetInstanceId() != store.instanceId;
    // The bot left the vehicle: the numbers of another unit say nothing about the order
    if (!mover)
        return look;

    MotionMaster const& motion = *mover->GetMotionMaster();
    look.running = motion.GetRunningOrderNumber();
    look.slot = motion.GetOrderNumber(SlotOf(store.record.asked));
    look.controlled = motion.GetOrderNumber(MOTION_SLOT_CONTROLLED);
    look.arc = motion.IsArcInFlight();
    look.spline = mover->movespline->GetId();
    look.splineRuns = !mover->movespline->Finalized();
    // The core's name says the opposite: this is the time that is left
    look.leftMs = look.splineRuns ? static_cast<std::uint32_t>(std::max(mover->movespline->timeElapsed(), 0)) : 0;
    look.walks = Walks(*mover);
    return look;
}

Store& StoreOf(PlayerbotAI& botAI)
{
    if (!botAI.motion)
        botAI.motion = std::make_unique<Store>();

    return *botAI.motion;
}

float StandHeight(Player const& bot, float x, float y, float z)
{
    float const ground = bot.GetMapHeight(x, y, z);
    // The bed of the deep sea lies below the search for the ground: the water is looked for at the point itself then
    bool const hasGround = ground > INVALID_HEIGHT;
    LiquidData const water =
        bot.GetMap()->GetLiquidData(bot.GetPhaseMask(), x, y, hasGround ? ground : z, bot.GetCollisionHeight(),
                                    MAP_LIQUID_TYPE_WATER | MAP_LIQUID_TYPE_OCEAN);
    if (water.Status == LIQUID_MAP_NO_WATER || water.Level <= INVALID_HEIGHT ||
        (hasGround ? water.Status != LIQUID_MAP_UNDER_WATER : z - water.Level > DEFAULT_HEIGHT_SEARCH))
        return ground;

    return bot.HasWaterWalkAura() ? water.Level : std::max(ground, water.Level - bot.GetMinHeightInWater());
}

void StateSwimLimits(PathGenerator& path, Player const& bot)
{
    // No place to come up is looked for farther off
    constexpr float FARTHEST = static_cast<float>(Acore::PricedEnds::FARTHEST);
    std::optional<uint32> const full = bot.GetFullBreath();
    if (!full)
    {
        path.SetSwimLimits(FARTHEST, FARTHEST);
        return;
    }

    float const speed = bot.GetSpeed(MOVE_SWIM);
    path.SetSwimLimits(std::min(Breath::RiseYards(bot.GetBreathLeft().value_or(*full), speed), FARTHEST),
                       std::min(Breath::DiveYards(*full, speed), FARTHEST));
}

bool WaterHolds(Map const& map, std::uint32_t phaseMask, float x, float y, float z)
{
    Acore::WaterBoxes::Water const* const water = map.GetMapCollisionData().GetWater();
    return water && map.IsUnderWater(phaseMask, x, y, z, DEFAULT_COLLISION_HEIGHT) &&
           water->Near({x, y, z}, Acore::WaterWay::BOX_REACH).has_value();
}

std::optional<NearMoveRules::Place> DiveStart(PathGenerator const& way)
{
    for (Acore::PathStretches::Stretch const& stretch : way.GetStretches())
        if (stretch.kind == Acore::PathStretches::StretchKind::Dive && stretch.from < way.GetPath().size())
        {
            G3D::Vector3 const& at = way.GetPath()[stretch.from];
            return NearMoveRules::Place{at.x, at.y, at.z};
        }
    return std::nullopt;
}

void NoteDive(PlayerbotAI& botAI, Player const& bot, PathGenerator const* way, bool pointUnder)
{
    DiveRules::Dive& dive = StoreOf(botAI).dive;
    std::optional<NearMoveRules::Place> const start =
        way ? DiveStart(*way)
            : std::optional(NearMoveRules::Place{bot.GetPositionX(), bot.GetPositionY(), bot.GetPositionZ()});
    // A ghost's dive is none of the bot's: it breathes, rides and reports nothing, and may rise under water
    dive.ordered = pointUnder && start && bot.IsAlive();
    if (!dive.ordered)
        return;
    dive.start = *start;
    dive.mapId = bot.GetMapId();
}

void NoteDiveReached(PlayerbotAI& botAI)
{
    if (Steering::UnderSurface(botAI.GetBot()))
        StoreOf(botAI).dive.reached = true;
}

bool FillsBreath(PlayerbotAI& botAI, Player const& bot)
{
    bool& filling = StoreOf(botAI).dive.filling;
    filling = filling && bot.GetBreathLeft() && !Steering::UnderSurface(&bot);
    return filling;
}

bool FillFirst(PlayerbotAI& botAI, Player const& bot, float yardsToDive)
{
    bool& filling = StoreOf(botAI).dive.filling;
    filling = Breath::FillsFirst(bot.GetBreathLeft(), bot.GetFullBreath().value_or(0), Steering::UnderSurface(&bot),
                                 yardsToDive, bot.GetSpeed(bot.IsInWater() ? MOVE_SWIM : MOVE_RUN));
    return filling;
}

bool NearDive(PlayerbotAI const& botAI, Player const& bot)
{
    return botAI.motion && DiveRules::NearStart(botAI.motion->dive, bot.GetMapId(),
                                                {bot.GetPositionX(), bot.GetPositionY(), bot.GetPositionZ()});
}

bool Walks(Unit const& unit)
{
    if (unit.movespline->Finalized())
        return false;

    G3D::Vector3 const end = unit.movespline->FinalDestination();
    return unit.GetExactDist2d(end.x, end.y) > CONTACT_DISTANCE;
}

BotMotionRules::Moves Read(PlayerbotAI* botAI)
{
    BotMotionRules::Moves now;
    if (!botAI)
        return now;

    Player const& bot = *botAI->GetBot();
    MovementGeneratorType const generator = bot.GetMotionMaster()->GetCurrentMovementGeneratorType();
    now.generator = generator != IDLE_MOTION_TYPE;
    now.generatorType = static_cast<std::uint8_t>(generator);
    now.spline = !bot.movespline->Finalized();
    now.walks = Walks(bot);
    if (!botAI->motion)
        return now;

    Store const& store = *botAI->motion;
    BotMotionRules::Look const look = LookAt(store, bot);
    now.record = store.record;
    BotMotionRules::Settle(now.record, look);
    now.runs = BotMotionRules::Runs(now.record, look);
    now.own = store.mover == bot.GetGUID().GetRawValue();
    return now;
}

bool WaitsForLast(PlayerbotAI* botAI, LastMovement const& last, MovementPriority priority)
{
    Settled const now = SettledWalk(botAI, last);
    return BotMotionRules::WaitsForLast(now.record, last.hold, priority, now.look, getMSTime());
}

bool LaunchWaits(PlayerbotAI* botAI, LastMovement const& last, MovementPriority priority, bool renews)
{
    Settled const now = SettledWalk(botAI, last);
    return BotMotionRules::LaunchWaits(now.record, last.hold, priority, now.look, getMSTime(),
                                       sPlayerbotAIConfig.MaxWaitForMove, renews);
}

void HoldForWalk(PlayerbotAI* botAI, LastMovement& last)
{
    Settled const now = SettledWalk(botAI, last);
    last.hold =
        BotMotionRules::HoldForWalk(now.record, last.hold, now.look, getMSTime(), sPlayerbotAIConfig.MaxWaitForMove);
}

bool FollowGoesOn(PlayerbotAI* botAI, BotMotionRules::Order const& order, bool atPlace)
{
    Settled const now = SettledNow(botAI);
    return BotMotionRules::FollowGoesOn(now.record, order, now.look, atPlace, getMSTime());
}

bool LayerMoves(PlayerbotAI* botAI) { return BotMotionRules::LayerMoves(Read(botAI)); }

std::uint32_t NoteLaunch(PlayerbotAI* botAI, Unit const& mover, BotMotionRules::Order const& order,
                         std::string_view wrapper)
{
    if (!Taken(mover, order))
        return 0;

    BotMotionRules::Launch launch;
    launch.order = mover.GetMotionMaster()->GetOrderNumber(SlotOf(order));
    if (!launch.order)
        return 0;

    launch.spline = mover.movespline->GetId();
    launch.atMs = getMSTime();
    launch.wayEnd = WayEnd(mover, order);

    Store& store = Made(botAI, mover);
    // One order serves a follower until its place changes; "again" is one that did not (scenario follow-walk)
    if (order.word == BotMotionRules::Word::Follow && EventLog::Wanted(EventLog::EventType::Motion))
        EventLog::Emit(botAI->GetBot(), EventLog::EventType::Motion,
                       BotMotionRules::FollowsAgain(store.record, order, launch.atMs) ? "follow again" : "follow", 0,
                       static_cast<std::int64_t>(launch.order));
    // The innermost action that runs; the record copies its name, since the action can be gone at the reading
    Action* const running = EventLog::currentSourceState.action;
    // Note reads the look for a stop alone
    BotMotionRules::Note(store.record, order, running ? std::string_view(running->getName()) : wrapper,
                         BotMotionRules::Answer::Made, BotMotionRules::Look{}, launch);
    return store.record.launch;
}

void NoteGlide(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Order const& order)
{
    if (!botAI)
        return;

    BotMotionRules::Launch const launch{0, bot.movespline->GetId(), getMSTime(), WayEnd(bot, order)};
    BotMotionRules::Note(Made(botAI, bot).record, order, {}, BotMotionRules::Answer::Made, BotMotionRules::Look{},
                         launch);
}

void NoteStop(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Owner owner, std::uint8_t source)
{
    // The stop is the bot's own: an order of its vehicle goes on
    if (!botAI || !botAI->motion || botAI->motion->mover != bot.GetGUID().GetRawValue())
        return;

    Store& store = *botAI->motion;
    BotMotionRules::Order stop;
    stop.word = BotMotionRules::Word::Stop;
    stop.owner = owner;
    stop.source = source;
    BotMotionRules::Note(store.record, stop, {}, BotMotionRules::Answer::Made, LookAt(store, bot),
                         BotMotionRules::Launch{});
}

bool Stop(PlayerbotAI* botAI, Player& bot, Clearing clearing)
{
    if (Steering::Refuses(botAI, Steering::Raw::Move))
        return false;
    ForceStop(botAI, bot, clearing);
    return true;
}

void ForceStop(PlayerbotAI* botAI, Player& bot, Clearing clearing)
{
    NoteStop(botAI, bot, BotMotionRules::Owner::Action, 0);
    MotionMaster* const motion = bot.GetMotionMaster();
    if (clearing == Clearing::All || clearing == Clearing::Orders)
        motion->Clear();
    else if (clearing == Clearing::Active)
        motion->Clear(false);
    else
    {
        // A follow or a chase would launch its next spline: its slot goes with the stop, also from below an arc on its
        // way, which itself flies on to its landing
        MovementGeneratorType const type = motion->IsArcInFlight() ? motion->GetMotionSlotType(MOTION_SLOT_ACTIVE)
                                                                   : motion->GetCurrentMovementGeneratorType();
        if (type == FOLLOW_MOTION_TYPE || type == CHASE_MOTION_TYPE)
            motion->MovementExpiredOnSlot(MOTION_SLOT_ACTIVE, false);
    }
    if (clearing != Clearing::Orders)
        bot.StopMoving();
}

void SeeUnrecorded(Store const* store, Player& bot, std::uint32_t& seen)
{
    if (!EventLog::Wanted(EventLog::EventType::Motion))
        return;

    MotionMaster const& motion = *bot.GetMotionMaster();
    std::uint32_t const number = motion.GetRunningOrderNumber();
    // The controlled slot is the engine's (fear, charge, knockback, fall), and so are the idle and the taxi
    if (!number || number == seen || number == motion.GetOrderNumber(MOTION_SLOT_CONTROLLED))
        return;
    MovementGeneratorType const type = motion.GetCurrentMovementGeneratorType();
    if (type == IDLE_MOTION_TYPE || type == FLIGHT_MOTION_TYPE)
        return;

    // Also a recorded order is noted, which runs again once an engine's order above it ends
    seen = number;
    if (store && store->mover == bot.GetGUID().GetRawValue() && store->record.order == number)
        return;
    EventLog::Emit(&bot, EventLog::EventType::Motion, "unrecorded", type, number);
}

void Update(Store& store, Player const& bot)
{
    if (store.record.end == BotMotionRules::End::Runs)
        BotMotionRules::Settle(store.record, LookAt(store, bot));
}
}  // namespace BotMotion
