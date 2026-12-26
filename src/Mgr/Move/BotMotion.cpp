/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotMotion.h"

#include <memory>

#include "Action.h"
#include "EventLog.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectDefines.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Timer.h"

namespace BotMotion
{
namespace
{
MovementSlot SlotOf(BotMotionRules::Word word)
{
    return word == BotMotionRules::Word::Jump ? MOTION_SLOT_CONTROLLED : MOTION_SLOT_ACTIVE;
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

Store& Made(PlayerbotAI* botAI, Unit const& mover)
{
    if (!botAI->motion)
        botAI->motion = std::make_unique<Store>();

    Store& store = *botAI->motion;
    store.mover = mover.GetGUID().GetRawValue();
    store.mapId = mover.GetMapId();
    store.instanceId = mover.GetInstanceId();
    return store;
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
    look.slot = motion.GetOrderNumber(SlotOf(store.record.asked.word));
    look.controlled = motion.GetOrderNumber(MOTION_SLOT_CONTROLLED);
    look.spline = mover->movespline->GetId();
    look.splineRuns = !mover->movespline->Finalized();
    if (look.splineRuns)
    {
        G3D::Vector3 const end = mover->movespline->FinalDestination();
        look.walks = mover->GetExactDist2d(end.x, end.y) > CONTACT_DISTANCE;
    }
    return look;
}

void NoteLaunch(PlayerbotAI* botAI, Unit const& mover, BotMotionRules::Order const& order, std::string_view wrapper)
{
    if (!Taken(mover, order))
        return;

    BotMotionRules::Launch launch;
    launch.order = mover.GetMotionMaster()->GetOrderNumber(SlotOf(order.word));
    if (!launch.order)
        return;

    launch.spline = mover.movespline->GetId();
    launch.atMs = getMSTime();

    Store& store = Made(botAI, mover);
    // The innermost action that runs; the record copies its name, since the action can be gone at the reading
    Action* const running = EventLog::currentSourceState.action;
    // Note reads the look for a stop alone
    BotMotionRules::Note(store.record, order, running ? std::string_view(running->getName()) : wrapper,
                         BotMotionRules::Answer::Made, BotMotionRules::Look{}, launch);
    MotionCompare::Launched(botAI);
}

void NoteGlide(PlayerbotAI* botAI, Player const& bot, BotMotionRules::Order const& order)
{
    if (!botAI)
        return;

    BotMotionRules::Launch const launch{0, bot.movespline->GetId(), getMSTime()};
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

void Update(Store& store, Player const& bot)
{
    if (store.record.end == BotMotionRules::End::Runs)
        BotMotionRules::Settle(store.record, LookAt(store, bot));
}
}  // namespace BotMotion
