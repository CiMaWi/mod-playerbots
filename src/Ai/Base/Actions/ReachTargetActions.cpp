/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ReachTargetActions.h"
#include "Awareness.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "BotMotion.h"
#include "Event.h"
#include "HealRules.h"
#include "LastMovementValue.h"
#include "MoveSpline.h"
#include "NoWayRules.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpValues.h"
#include "RefusedMove.h"
#include "ServerFacade.h"
#include "Steering.h"
#include "SteeringStore.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
// The reach row's yards: the rule measures flat from the centres (FightPlaceRules: inReach = yards <= reach), the
// action's own test (IsWithinCombatRange, as ReachCombatTo) in 3D from the centres with both combat reaches added and
// a strict bound. So the flat yards that give that 3D reach at today's height difference, less the contact distance,
// or the layer would stop where the action still finds the bot short. A height the reach cannot bridge gives the
// margin alone, which the step's height test sends to the path (FP4). In water the rule measures in space (inSpace), so
// the height takes nothing from the reach (WM12b)
float ReachYards(Player* bot, Unit* anchor, float distance, bool inSpace)
{
    float const dz = inSpace ? 0.0f : bot->GetPositionZ() - anchor->GetPositionZ();
    return FightPlaceRules::FlatReach(distance, bot->GetCombatReach() + anchor->GetCombatReach(), dz,
                                      sPlayerbotAIConfig.ContactDistance);
}

// CF.326 (casttrace): PlayerbotAI::CanMove's first refusal, in its order
std::string_view CannotMoveCause(PlayerbotAI* botAI, Player* bot)
{
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return "control";
    if ((bot->isDead() && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST)) || bot->HasSpiritOfRedemptionAura())
        return "dead";
    if (!bot->GetVehicle() && bot->IsRooted())
        return "rooted";
    if (!bot->GetVehicle() && RefusedMove::HasNoSpeed(*bot))
        return "no_speed";
    if (!bot->GetVehicle() && bot->IsCharmed())
        return "charmed";
    if (bot->isFrozen() || bot->IsPolymorphed())
        return "frozen";
    if (bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE)
        return "controlled";
    if (bot->IsInFlight() || bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE ||
        bot->IsBeingTeleported())
        return "flight";
    if (bot->GetVehicle() && !botAI->IsInVehicle(true))
        return "vehicle";
    return "none";
}

// CF.326 (casttrace): the fight layer's last why for the anchor (FightPlaceRules::Why); `elsewhere` when its last
// step with the reach row on had another anchor
std::string_view LayerWhyOf(PlayerbotAI* botAI, std::uint64_t anchor)
{
    Steering::Store const* store = botAI->steering.get();
    if (!store || !store->fightArmed)
        return "unarmed";
    if (store->fightWhyAnchor != anchor)
        return "elsewhere";
    return FightPlaceRules::WhyWord(store->fightWhy);
}

// The layer's last sight of the anchor (AnchorInSight): 1 seen, 0 unseen, -1 not asked for this anchor
float LayerSightOf(PlayerbotAI* botAI, std::uint64_t anchor)
{
    Steering::Store const* store = botAI->steering.get();
    if (!store || store->fightSightId != anchor)
        return -1.0f;
    return store->fightSight ? 1.0f : 0.0f;
}
}  // namespace

void StopReachPath(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    Steering::Store* const store = botAI->steering.get();
    if (!store || !store->moves.path || !BotMotionRules::PathMoves(store->moves, BotMotion::Read(botAI)))
        return;
    botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get().clear();
    BotMotion::NoteStop(botAI, *bot, BotMotionRules::Owner::Layer, Steering::SourceValue(Steering::Source::Fight));
    bot->GetMotionMaster()->Clear(false);
    bot->StopMoving();
    // The layer's own stop: a foreign one would switch its rows off, the harmful areas' with them (FP3)
    ++store->stops;
    store->moves.path = false;
}

// FP2 (CF13c): in a fight the action is a permission. It switches the fight source's reach row on for its anchor (the
// target; a healer's patient) and the layer moves the bot there at its own step; the action orders today's path only
// where the step left the approach to it (FP4: far, out of sight, a height, no floor, or the layer cannot order).
// Outside a fight, and for the actions not converted, it moves as before
bool ReachTargetAction::Execute(Event /*event*/)
{
    granted = false;
    refusal = Refusal::None;
    Unit* target = AI_VALUE(Unit*, GetTargetName());
    bool const done = Reach(target);
    // World PvP: an enemy player the approach never finds a way to is given up
    if (!done && refusal == Refusal::Mesh && target && target->IsPlayer())
        WorldPvp::NoteNoWay(botAI, target);
    // WM12b: a creature too deep for the bot's breath is let go as one out of reach
    if (!done && refusal == Refusal::Mesh && tooDeep && target)
        CombatTarget::LeaveTooDeep(botAI, target);
    // BA.10: the engine rule lets a creature go that the approach finds no way to. A bot off the floor learns nothing
    // about the creature
    if (target && target->IsCreature())
    {
        bool const noWay = !done && refusal == Refusal::Mesh &&
                           !NoWay::HasWay(false, (refusalDetail & PATHFIND_FARFROMPOLY_START) != 0);
        if (!noWay || !bot->IsFriendlyTo(target))
            botAI->NoteWay(target->GetGUID(), noWay);
    }
    if (traceBranches && target && CombatRecord::Any() && botAI->combatRecord)
        TraceBranch(target, done);
    return done;
}

bool ReachTargetAction::MayGrant()
{
    if (!permission || !botAI->steering || !botAI->steering->fightArmed)
        return false;

    Unit* const target = AI_VALUE(Unit*, GetTargetName());
    return target && !Steering::FightWantsPath(botAI, target->GetGUID().GetRawValue());
}

bool ReachTargetAction::Reach(Unit* target)
{
    if (IsHiddenEnemyPlayer(bot, target))
    {
        StopReachPath(botAI);
        return false;
    }
    if (!permission || !target)
        return ReachCombatTo(target, distance);
    if (!IsMovingAllowed(target))
        return false;
    std::uint64_t const anchor = target->GetGUID().GetRawValue();
    bool const inSpace = Steering::MeasuresInSpace(bot, target->GetPositionZ());
    float const reach = ReachYards(bot, target, distance, inSpace);
    // CF.122: beyond a melee reach the gate refuses the casts a move breaks from this pass on
    bool const beyond = melee && (inSpace ? bot->GetExactDist(target) : bot->GetExactDist2d(target)) > reach;
    if (!Steering::FightAllow(botAI, Steering::FightRow::Reach, true, anchor, reach, melee, beyond))
        return ReachCombatTo(target, distance);
    if (Steering::FightWantsPath(botAI, anchor))
    {
        // CF13f: the path's move is Fight's own while it runs (FP3 counts it as no other code's order)
        Steering::FightPathMoving(botAI, true);
        bool const moved = ReachCombatTo(target, distance);
        Steering::FightPathMoving(botAI, false, moved);
        return moved;
    }
    granted = true;
    grantedRow = Steering::FightRow::Reach;
    return true;
}

// CF.326 (casttrace): combat_sample traceLabel, the branch the Execute ended in: `granted` (the fight layer moves the
// bot), `path` (a move ordered; `end`: the yards to its end), or the refusal (`move`, `sees`, `range`, `mesh`, `nolos`,
// `moveto`, `none`); then the layer's why and sight for the anchor, and last the height to it (`dz`) where room is left
void ReachTargetAction::TraceBranch(Unit* target, bool done)
{
    uint32 const nowMs = getMSTime();
    if (nowMs < traceMs)
        return;
    traceMs = nowMs + 1000;
    float const reach = distance + bot->GetCombatReach() + target->GetCombatReach();
    std::uint64_t const anchor = target->GetGUID().GetRawValue();
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({LayerWhyOf(botAI, anchor), reach});
    alternatives.Add({"sight", LayerSightOf(botAI, anchor)});
    std::string_view branch = granted ? "granted" : "path";
    if (done && !granted && !bot->movespline->Finalized())
    {
        G3D::Vector3 const end = bot->movespline->FinalDestination();
        alternatives.Add({"end", bot->GetExactDist(end.x, end.y, end.z)});
    }
    if (!done)
    {
        switch (refusal)
        {
            case Refusal::Map:
                branch = "move";
                alternatives.Add({"map", 0.0f});
                break;
            case Refusal::CannotMove:
                branch = "move";
                alternatives.Add({CannotMoveCause(botAI, bot), 0.0f});
                break;
            case Refusal::Sees:
                branch = "sees";
                break;
            case Refusal::Range:
                branch = "range";
                break;
            case Refusal::Mesh:
                branch = "mesh";
                alternatives.Add({"type", static_cast<float>(refusalDetail)});
                break;
            case Refusal::NoLos:
                branch = "nolos";
                alternatives.Add({"points", static_cast<float>(refusalDetail)});
                alternatives.Add({"type", static_cast<float>(refusalPathType)});
                alternatives.Add({"last", refusalYards});
                break;
            case Refusal::Refused:
                branch = "moveto";
                alternatives.Add({"refused", 0.0f});
                break;
            case Refusal::Duplicate:
                branch = "moveto";
                alternatives.Add({"duplicate", 0.0f});
                break;
            case Refusal::Waiting:
                branch = "moveto";
                alternatives.Add({"waiting", 0.0f});
                break;
            case Refusal::Passenger:
                branch = "moveto";
                alternatives.Add({"passenger", 0.0f});
                break;
            case Refusal::NoHeight:
                branch = "moveto";
                alternatives.Add({"noheight", 0.0f});
                break;
            case Refusal::Here:
                branch = "moveto";
                alternatives.Add({"here", 0.0f});
                break;
            case Refusal::DiveBlocked:
                branch = "moveto";
                alternatives.Add({"dive_blocked", 0.0f});
                break;
            case Refusal::None:
                branch = "none";
                break;
        }
    }
    alternatives.Add({"dz", bot->GetPositionZ() - target->GetPositionZ()});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatSample, traceLabel, branch, bot->GetExactDist(target),
                       alternatives, target->GetGUID().GetCounter());
}

bool ReachTargetAction::isUseful()
{
    // Positioning VP17: behind cover from a cast, out of sight is where the bot wants to be
    if (Steering::StandHolds(botAI))
        return false;

    // do not move while staying
    if (botAI->HasStrategy("stay", botAI->GetState()))
    {
        return false;
    }

    // do not move while casting
    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
    {
        return false;
    }
    Unit* target = GetTarget();
    // CF13f (FP4): out of range, or in range but out of sight (the layer's paced answer)
    return target && (!bot->IsWithinCombatRange(target, distance) || !Steering::Sees(botAI, target));
}

std::string const ReachTargetAction::GetTargetName() { return "current target"; }

bool CastReachTargetSpellAction::isUseful()
{
    if (Steering::StandHolds(botAI))
        return false;

    // do not move while staying
    if (botAI->HasStrategy("stay", botAI->GetState()))
    {
        return false;
    }

    return ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "current target"),
                                                (distance + sPlayerbotAIConfig.ContactDistance));
}

ReachSpellAction::ReachSpellAction(PlayerbotAI* botAI)
    : ReachTargetAction(botAI, "reach spell", botAI->GetRange("spell"))
{
}

ReachHoldTargetAction::ReachHoldTargetAction(PlayerbotAI* botAI)
    : ReachTargetAction(botAI, "reach hold target", botAI->GetRange("spell"))
{
    permission = false;
}

bool ReachHoldTargetAction::isUseful()
{
    // The bot stops inside the range, not on its rim
    constexpr float marginYards = 2.0f;
    distance = std::max(Awareness::HoldToCome(botAI).reach - marginYards, 0.0f);
    return ReachTargetAction::isUseful();
}

bool ReachHoldTargetAction::Execute(Event event)
{
    // The turn stays here also when no move was ordered: any lower row would begin the fight without the hold
    if (ReachTargetAction::Execute(event))
        return true;
    switch (refusal)
    {
        case Refusal::Map:
        case Refusal::Range:
        case Refusal::Mesh:
        case Refusal::NoLos:
        case Refusal::Passenger:
        case Refusal::NoHeight:
        case Refusal::Here:
        case Refusal::DiveBlocked:
            Awareness::HoldFoundNoWay(botAI);
            break;
        default:  // a passing one: the bot cannot move now, or its last move still runs
            break;
    }
    return true;
}

ReachPartyMemberToHealAction::ReachPartyMemberToHealAction(PlayerbotAI* botAI)
    : ReachTargetAction(botAI, "reach party member to heal", botAI->GetRange("heal"))
{
    traceBranches = true;
}

bool ReachPartyMemberToHealAction::Execute(Event event)
{
    bool const done = ReachTargetAction::Execute(event);
    if (done && !granted)
        _orderedMs = AI_VALUE(LastMovement&, "last movement").msTime;
    return done;
}

bool ReachPartyMemberToHealAction::Walks() const
{
    bool const heldByLastMove = refusal == Refusal::Duplicate || refusal == Refusal::Waiting;
    return heldByLastMove && HealRules::ReachWalks(heldByLastMove, _orderedMs,
                                                   AI_VALUE(LastMovement&, "last movement").msTime, bot->isMoving());
}

// CF.324: the pick's draw, else its patient
std::string const ReachPartyMemberToHealAction::GetTargetName() { return "party member to heal reach"; }

ReachPartyMemberToResurrectAction::ReachPartyMemberToResurrectAction(PlayerbotAI* botAI)
    : ReachTargetAction(botAI, "reach party member to resurrect", botAI->GetRange("spell"))
{
    // A short point move to a body (a combat resurrection) stays raw: the fight's one latched anchor would leave the
    // target for it, and FP3 lets such a move have the bot until it ends
    permission = false;
}

std::string const ReachPartyMemberToResurrectAction::GetTargetName() { return "party member to resurrect"; }
