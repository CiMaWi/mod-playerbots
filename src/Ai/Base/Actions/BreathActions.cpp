/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BreathActions.h"

#include <algorithm>
#include <limits>

#include "BotMotion.h"
#include "Playerbots.h"
#include "PricedEnds.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
// A place with air farther off than this is not the way back: the bot did not swim from there
constexpr float DRY_REACH_YARDS = 100.0f;

// A chase or a follow that was under way would go on beneath the wait for a full breath
void HaltPursuit(PlayerbotAI* botAI, Player& bot)
{
    MovementGeneratorType const type = bot.GetMotionMaster()->GetCurrentMovementGeneratorType();
    if (type == CHASE_MOTION_TYPE || type == FOLLOW_MOTION_TYPE)
        BotMotion::ForceStop(botAI, bot, BotMotion::Clearing::Spline);
}

// Whether nothing is between the bot's middle and the air over its head
bool OpenAbove(Player const& bot, float level)
{
    float const x = bot.GetPositionX();
    float const y = bot.GetPositionY();
    return bot.GetMap()->isInLineOfSight(x, y, bot.GetPositionZ() + bot.GetCollisionHeight() / 2.0f, x, y, level + 0.5f,
                                         bot.GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
}
}  // namespace

bool BreathTrigger::IsActive()
{
    BotMotion::Breathing& state = BotMotion::StoreOf(*botAI).breath;
    state.order = Breath::Order::None;
    state.lookMs = std::numeric_limits<uint32>::max();
    if (!bot->IsAlive())
    {
        state.holding = false;
        state.dry.reset();
        return false;
    }

    bool const under = Steering::UnderSurface(bot);
    NearMoveRules::Place const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (!under && bot->IsInWater())
    {
        state.dry = here;
        state.dryMap = bot->GetMapId();
    }

    float const level = bot->GetLiquidData().Level;
    // A bot with a player for its master follows that player's lead; one whose own errands a test holds keeps its place
    uint32 const now = getMSTime();
    bool const nothingToDo = under && !state.holding && !bot->IsInCombat() && !bot->isMoving() &&
                             !bot->IsNonMeleeSpellCast(false) && !bot->GetLootGUID() && !botAI->HasGameClientMaster() &&
                             TestConstraints::ErrandAllowed(botAI->testConstraints);
    state.idleSinceMs = Breath::IdleSince(state.idleSinceMs, nothingToDo, now);
    auto const idle = [&]
    {
        if (!state.idleSinceMs)
            return false;

        if (uint32 const wait = Breath::IdleLeftMs(state.idleSinceMs, now))
        {
            state.lookMs = std::min(state.lookMs, wait);
            return false;
        }

        state.order = Breath::Order::Idle;
        state.to = {here.x, here.y, level};
        return true;
    };

    std::optional<uint32> const left = bot->GetBreathLeft();
    if (!left && !state.holding)
        return idle();

    // The boxes know the way; the rest of the reading is for water without them
    std::optional<Steering::AirYards> const way = under ? Steering::YardsToAir(bot) : std::nullopt;
    state.charted = way.has_value();
    float const depth = under ? std::max(level - here.z, 0.0f) : 0.0f;
    float backYards = 0.0f;
    if (under && state.dry && state.dryMap == bot->GetMapId())
    {
        backYards = bot->GetExactDist(state.dry->x, state.dry->y, state.dry->z);
        if (backYards > DRY_REACH_YARDS)
            backYards = 0.0f;
    }

    Breath::Reading reading{left, under, state.holding, way ? way->yards : std::max(depth, backYards),
                            bot->GetSpeed(MOVE_SWIM)};
    Breath::Order order = Breath::Decide(reading);
    if (way)
        state.back = !way->straight;
    else if (order == Breath::Order::Up)
    {
        // Only now is the line up asked: the longer way has said that it is time
        state.back = backYards > 0.0f && !OpenAbove(*bot, level);
        reading.yardsToAir = state.back ? backYards : depth;
        order = Breath::Decide(reading);
        state.to = state.back ? NearMoveRules::Place{state.dry->x, state.dry->y, level}
                              : NearMoveRules::Place{here.x, here.y, level};
    }

    state.lookMs = Breath::NextLookMs(reading);
    // WM19: the last resort, asked only of a bot under water on its way up
    if (order == Breath::Order::Up && reading.under && BotMotion::HasBreathMeans(*bot))
    {
        if (Breath::TakesLast(reading))
            order = Breath::Order::Take;
        else
            state.lookMs = std::min(state.lookMs, Breath::LastLookMs(reading));
    }

    state.order = order;
    return order != Breath::Order::None || idle();
}

bool BreathAction::Execute(Event /*event*/)
{
    BotMotion::Breathing& state = BotMotion::StoreOf(*botAI).breath;
    float const seconds = bot->GetBreathLeft().value_or(0) / static_cast<float>(IN_MILLISECONDS);
    auto const note = [&](char const* choice, char const* reason)
    { WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, choice, reason, seconds); };

    Breath::Order order = state.order;
    if (order == Breath::Order::Take)
    {
        if (BotMotion::TakeBreath(*botAI, *bot, "breath_last"))
            return true;

        order = Breath::Order::Up;
    }

    switch (order)
    {
        case Breath::Order::Up:
            if (!state.holding)
            {
                state.holding = true;
                state.held = false;
                bot->InterruptNonMeleeSpells(false);
                note("breath_up", !state.back ? "up" : state.charted ? "way" : "back");
            }
            HaltPursuit(botAI, *bot);
            if (Steering::WishAir(botAI))
                return !Steering::HeldByFlight(botAI);
            // Short of breath, any way to air is better than none: the breath left is no limit to it
            swimLimit = static_cast<float>(Acore::PricedEnds::FARTHEST);
            // A refused or repeated order changes nothing: the tick stays with the breath
            MoveTo(bot->GetMapId(), state.to.x, state.to.y, state.to.z, false, false, false, false,
                   MovementPriority::MOVEMENT_FORCED);
            swimLimit.reset();
            return true;
        case Breath::Order::Idle:
            // Counted anew: a refused order is given again only after the same wait
            state.idleSinceMs = 0;
            note("breath_up", "idle");
            MoveTo(bot->GetMapId(), state.to.x, state.to.y, state.to.z);
            return true;
        case Breath::Order::Hold:
            if (!state.held)
            {
                state.held = true;
                note("breath_hold", "air");
            }
            HaltPursuit(botAI, *bot);
            Steering::WishAir(botAI);
            return !Steering::HeldByFlight(botAI);
        case Breath::Order::Done:
            state.holding = false;
            Steering::DropAir(botAI);
            note("breath_done", "full");
            return true;
        default:
            return false;
    }
}
