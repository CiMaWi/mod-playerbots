/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaturalTurn.h"

#include <algorithm>
#include <cmath>

#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PvpTestCounters.h"
#include "PvpValues.h"
#include "ServerFacade.h"
#include "Unit.h"

// G2a: whether the bot turns naturally now (NaturalTurn.h)
bool NaturalFacingHere(PlayerbotAI* botAI, uint32 nowMs)
{
    TurnConfig const& config = sPlayerbotAIConfig.NaturalFacing;
    if (!config.Enable || !botAI->TacticEnabledHere(TacticId::Natural))
        return false;

    TacticContext const context = botAI->GetTacticContext();
    if (config.Contexts & TacticContextBit(context))
        return true;

    // Out of PvP only in a real player's sight, and never in a dungeon or raid (their scripted facing stays exact)
    Player* const bot = botAI->GetBot();
    Map* const map = bot ? bot->GetMap() : nullptr;
    if (!config.OutsidePvpInSight || context != TacticContext::Pve || !map || map->Instanceable())
        return false;

    TurnBotState& state = botAI->GetTactics().GetTurnState();
    if (state.InSightCheckedMs == 0 || nowMs - state.InSightCheckedMs >= config.InSightCacheMs)
    {
        state.InSight = botAI->HasPlayerNearby(static_cast<float>(config.InSightYards));
        state.InSightCheckedMs = std::max(nowMs, 1u);
    }

    return state.InSight;
}

// G2a: one step of the bot's turn at the pre-gate point. A moving, controlled or dead bot ends it (a moving bot faces
// its path); the correction looks its target up again (same map). True while the turn has work left.
bool StepNaturalTurn(Player* bot, TurnBotState& state, uint32 nowMs)
{
    if (bot->isMoving() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || !bot->IsAlive())
    {
        state.Stop();
        return false;
    }

    bool haveTarget = false;
    float targetRad = 0.0f;
    if (TurnNeedsTarget(state, nowMs))
    {
        WorldObject* const target = ObjectAccessor::GetWorldObject(*bot, ObjectGuid(state.TargetGuid));
        if (target && target != bot && target->IsInWorld() && target->GetMapId() == bot->GetMapId() &&
            bot->CanSeeOrDetect(target))
        {
            haveTarget = true;
            targetRad = bot->GetAngle(target);
        }
    }

    TurnStepOut const out = StepTurn(state, nowMs, bot->GetOrientation(), haveTarget, targetRad);
    if (out.Write)
        bot->SetOrientation(out.Orientation);

    // As the snap: no packet while rooted
    if (out.Packet && !bot->IsRooted())
    {
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalTurn::Packet")
                                                        : nullptr);
        bot->SendMovementFlagUpdate(true);
    }

    return state.Active();
}

namespace
{
// A point's or an orientation's direction turn belongs to its caller; no guid has this high part
uint64 DirectionKeyOf(TurnGoal const& goal, TurnSnapSite site)
{
    constexpr uint64 noGuid = uint64(1) << 63;
    return goal.Target ? goal.Target->GetGUID().GetRawValue() : noGuid | static_cast<uint64>(site);
}

// A new turn of the bot's: planned from the orientation it has now, stepped from the next update on
TurnPlan PlanTurnNow(Player const* bot, TurnBotState& state, float goalRad, uint32 nowMs)
{
    TurnRefreshRules(state.Params, sPlayerbotAIConfig.NaturalFacing);
    return PlanTurn(state.Params, bot->GetOrientation(), goalRad, nowMs,
                    TurnHash(bot->GetGUID().GetCounter(), nowMs, state.Turns));
}
}  // namespace

// The one door through which a fighting bot turns (VP24), to an object, a point or a direction (TurnGoal). TurnWayOf
// says how: not at all (stunned; a hidden enemy player), with the natural flick (G2a, where NaturalFacingHere says
// so), or at once. A flick under way to the same goal goes on, anything else starts a new one. The answer: whether a
// cast that needs the goal may go now. For an object that is the core's 180-degree arc (Spell.cpp CheckCast), so the
// cast may go while the flick finishes; for a direction the end of its flick, and at once for a bot that cannot turn
// (CF.194: its leap goes the way it faces). While a direction turn waits for its cast, a turn to an object leaves it
// alone (TurnDirectionHolds). A direction that is not reached within TURN_DIRECTION_GIVE_UP_MS is written at once.
bool PlayerbotAI::Face(TurnGoal const& goal, TurnSnapSite site)
{
    if (goal.NeedsTarget() && !goal.Target)
        return false;

    uint32 const nowMs = getMSTime();
    bool const isObject = goal.What == TurnGoal::Kind::Object;
    Unit const* const unit = goal.Target ? goal.Target->ToUnit() : nullptr;
    TurnFacts facts;
    facts.Controlled = bot->HasUnitState(UNIT_STATE_CONTROLLED);
    facts.Hidden = unit && IsHiddenEnemyPlayer(bot, unit);
    facts.Airborne = bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
    facts.Moving = bot->isMoving();
    facts.Here = NaturalFacingHere(this, nowMs);
    TurnWay const way = TurnWayOf(facts);
    if (way == TurnWay::Keep)
    {
        if (!isObject && tactics->turnState)
            TurnDirectionEnd(*tactics->turnState);

        return !isObject || (!facts.Hidden && bot->HasInArc(static_cast<float>(M_PI), goal.Target));
    }

    float const bearing = goal.Target                          ? bot->GetAngle(goal.Target)
                          : goal.What == TurnGoal::Kind::Point ? bot->GetAngle(goal.X, goal.Y)
                                                               : 0.0f;
    float const goalRad = goal.GoalRad(bearing);
    // Why and from where the bot snapped, so a run can attribute its half turns (LOG_TRACE's arguments are lazy)
    auto const snap = [&](char const* why)
    {
        if (tactics->turnState)
        {
            tactics->turnState->Stop();
            ++tactics->turnState->Snaps;
            // A leap goes now: an earlier attempt holds nothing
            if (!isObject)
                TurnDirectionEnd(*tactics->turnState);
        }

        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalTurn::Snap")
                                                        : nullptr);
        LOG_TRACE("playerbots", "Turn: {} snaps {} deg to {} ({}, {}), at {} ms", bot->GetName(),
                  static_cast<int32>(std::fabs(TurnDelta(bot->GetOrientation(), goalRad)) / TURN_RAD_PER_DEG + 0.5f),
                  goal.Target ? goal.Target->GetName() : "a direction", why, TurnSnapSiteName(site), nowMs);
        ServerFacade::instance().SetFacingTo(bot, goalRad);
        return true;
    };
    if (way == TurnWay::Instant)
        return snap(TurnSnapWhyName(!facts.Here    ? TurnSnapWhy::NotHere
                                    : facts.Moving ? TurnSnapWhy::Moving
                                                   : TurnSnapWhy::NoControl));

    TurnBotState& state = tactics->GetTurnState();
    uint64 const key = DirectionKeyOf(goal, site);
    if (isObject)
    {
        if (state.TurningTo(key) || TurnDirectionHolds(state, nowMs))
            return bot->HasInArc(static_cast<float>(M_PI), goal.Target);
    }
    else
    {
        switch (TurnDirectionNext(state, key, bot->GetOrientation(), goalRad, nowMs))
        {
            case TurnDirectionStep::Wait:
                return false;
            case TurnDirectionStep::Ready:
                TurnDirectionEnd(state);
                return true;
            case TurnDirectionStep::Snap:
                return snap("gave up");
            case TurnDirectionStep::Turn:
                break;
        }
    }

    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalTurn::Face")
                                                    : nullptr);
    TurnPlan const plan = PlanTurnNow(bot, state, goalRad, nowMs);
    if (isObject)
        state.Begin(plan, key, nowMs);
    else
        TurnDirectionBegin(state, plan, key, nowMs);

    tactics->SetNaturalPreGate(true);
    CountTactic(TacticCounter::TurnFlicks);
    LOG_TRACE("playerbots",
              "Turn: {} turns {} deg to {} ({}) in {} ms ({}), error {:.1f} deg, correction in {} ms (0: none), "
              "skill {}, at {} ms",
              bot->GetName(), state.LastTurnDeg, goal.Target ? goal.Target->GetName() : "a direction",
              TurnSnapSiteName(site), plan.Leg.DurMs, plan.Leg.Keyboard ? "keyboard" : "flick", state.LastErrorDeg,
              isObject && plan.Correct ? plan.CorrectDelayMs : 0u, GetPvpSkill(), nowMs);
    return isObject && bot->HasInArc(static_cast<float>(M_PI), goal.Target);
}

bool NaturalTurnForCast(PlayerbotAI* botAI, Unit* target, float offsetRad)
{
    return botAI->Face(TurnGoal::OffFrom(target, offsetRad), TurnSnapSite::Leap);
}

bool NaturalDirectionTurnHolds(PlayerbotAI* botAI)
{
    return sPlayerbotAIConfig.NaturalFacing.Enable &&
           TurnDirectionHolds(botAI->GetTactics().GetTurnState(), getMSTime());
}

bool NaturalTurnRunsTo(PlayerbotAI* botAI, Unit const* target)
{
    return target && sPlayerbotAIConfig.NaturalFacing.Enable &&
           botAI->GetTactics().GetTurnState().TurningTo(target->GetGUID().GetRawValue());
}
