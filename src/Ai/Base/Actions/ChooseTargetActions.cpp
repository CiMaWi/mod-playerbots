/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ChooseTargetActions.h"

#include "Awareness.h"
#include "Battleground.h"
#include "ChooseRpgTargetAction.h"
#include "CombatTarget.h"
#include "Event.h"
#include "GrindTargetValue.h"
#include "KillValues.h"
#include "LootObjectStack.h"
#include "NewRpgStrategy.h"
#include "PlaceHoldValue.h"
#include "PlannerBotState.h"
#include "PlayerTargetPick.h"
#include "Playerbots.h"
#include "PossibleRpgTargetsValue.h"
#include "PvpTriggers.h"
#include "PvpValues.h"
#include "ReachTargetActions.h"
#include "RtiTargetValue.h"
#include "ServerFacade.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "WayRoundRules.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
// The grind's walk to the wait's point, never on a quest order: there the executor walks its own wait (AW54d,
// NewRpgDoQuestAction::WaitAside) so its looks go on every 2 s, and this walk would hold the bot from them (AW54c: a
// wait begun before the order held the bot up to 30 s into it)
bool GrindWaitPoint(PlayerbotAI* botAI, Position& point)
{
    NewRpgInfo::DoQuest const* const quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return !(quest && quest->order) && Awareness::WaitPoint(botAI, point);
}
}  // namespace

bool AttackEnemyPlayerAction::isUseful()
{
    if (PlayerHasFlag::IsCapturingFlag(bot))
        return false;

    // A guard is not drawn away from its place
    if (!PlaceHold::MayFollow(botAI, GetTarget()) ||
        (PlaceHold::RidesOn(botAI) && PlaceHold::IsOnTheWay(botAI, GetTarget())))
        return false;

    return !sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId());
}

bool AttackEnemyPlayerAction::NoteStart(Unit* target)
{
    // On a normal realm a pick begins no fight (AW44): refused before the entering row
    if (!WorldPvp::MayTake(botAI, target))
        return false;

    // World PvP (WP39): a rule bot makes its pick here, after every refusal, on an enemy it is not in combat with
    // (being attacked costs nothing): the entering row and, for a start, its cost. A refused note is no
    // attack
    Player* const enemy = target->ToPlayer();
    return !enemy || bot->IsInCombatWith(enemy) || !WorldPvp::StartsByRules(botAI) ||
           WorldPvp::NoteEntering(botAI, enemy, [this, enemy]() { return FindsFightWay(enemy); });
}

bool AttackEnemyFlagCarrierAction::isUseful()
{
    Unit* target = context->GetValue<Unit*>("enemy flag carrier")->Get();
    Battleground* bg = bot->GetBattleground();
    if (bg && bg->GetBgTypeID(true) == BATTLEGROUND_WS)
    {
        if (botAI->GetState() == BOT_STATE_COMBAT && AI_VALUE(Unit*, "current target") == target)
            return false;
        // A queued action can outlive the trigger that selected the carrier. One the bot cannot act on is left to the
        // target pick, or the two would pull in turn (PlayerTargetPick.cpp, CarrierFirst)
        return CanRespondToWsgCarrier(botAI, target) && TargetPick::ActsOn(botAI, target);
    }

    if (!target || !bot->CanSeeOrDetect(target) ||
        !ServerFacade::instance().IsDistanceLessOrEqualThan(ServerFacade::instance().GetDistance2d(bot, target),
                                                            100.0f))
        return false;

    return PlayerHasFlag::IsCapturingFlag(bot);
}

bool AggressiveTargetAction::isUseful()
{
    if (bot->IsInCombat())
        return false;

    return true;
}

bool DropTargetAction::Execute(Event /*event*/)
{
    Unit* target = context->GetValue<Unit*>("current target")->Get();
    // The drop row's unit and cause, asked before the target is cleared (CF.89); the cause only for a traced bot
    droppedUnit = target ? target->GetGUID().GetCounter() : 0;
    droppedCause = target && TestConstraints::CombatTraced(botAI->testConstraints)
                       ? CombatTarget::InvalidCause(botAI, target).Word()
                       : "none";
    if (target && target->isDead())
    {
        ObjectGuid guid = target->GetGUID();
        if (guid)
            context->GetValue<LootObjectStack*>("available loot")->Get()->AddKill(guid);
    }

    // ObjectGuid pullTarget = context->GetValue<ObjectGuid>("pull target")->Get();
    // GuidVector possible = botAI->GetAiObjectContext()->GetValue<GuidVector>("possible targets no los")->Get();

    // if (pullTarget && find(possible.begin(), possible.end(), pullTarget) == possible.end())
    // {
    //     context->GetValue<ObjectGuid>("pull target")->Set(ObjectGuid::Empty);
    // }

    // Before the engine's change, which forgets the fight's path
    if (IsHiddenEnemyPlayer(bot, target))
        StopReachPath(botAI);

    context->GetValue<Unit*>("current target")->Set(nullptr);

    bot->SetTarget(ObjectGuid::Empty);
    bot->SetSelection(ObjectGuid());
    botAI->ChangeEngine(BOT_STATE_NON_COMBAT);
    if (bot->getClass() == CLASS_HUNTER) // Check for Hunter Class
    {
        Spell const* spell = bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL); // Get the current spell being cast by the bot
        if (spell && spell->m_spellInfo->Id == 75) //Check spell is not nullptr before accessing m_spellInfo
            bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL); // Interrupt Auto Shot
    }
    bot->AttackStop();

    // A kill with no enemy left: the bot lets its last swing play out before it turns to the loot (QT39)
    if (target && target->isDead())
        botAI->HoldAfterKill(target->GetGUID());

    // if (Pet* pet = bot->GetPet())
    // {
    //     if (CreatureAI* creatureAI = ((Creature*)pet)->AI())
    //     {
    //         pet->SetReactState(REACT_PASSIVE);
    //         pet->GetCharmInfo()->SetCommandState(COMMAND_FOLLOW);
    //         pet->GetCharmInfo()->SetIsCommandFollow(true);
    //         pet->AttackStop();
    //         pet->GetCharmInfo()->IsReturning();
    //         pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
    //     }
    // }

    return true;
}

bool TargetRequesterAction::Execute(Event event)
{
    Player* requester = event.getOwner();

    if (!requester)
        return false;

    bot->SetSelection(requester->GetGUID());

    botAI->TellMasterNoFacing(
        PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "target_requester_success",
            "Targeting %target",
            {{"%target", requester->GetName()}}));

    return true;
}

bool AttackAnythingAction::Execute(Event event)
{
    // AW54: no grind target while the pick waits: to the wait's clear point, and stay there while the wait lasts (else
    // the status action walks the bot off)
    if (!GetTarget())
    {
        Position point;
        if (!GrindWaitPoint(botAI, point))
            return false;
        if (bot->GetExactDist2d(point.GetPositionX(), point.GetPositionY()) > AwarenessRules::WAIT_ARRIVED_YARDS)
            MoveTo(bot->GetMapId(), point.GetPositionX(), point.GetPositionY(), point.GetPositionZ());
        return true;
    }

    // Awareness-supervised AV8: nothing is attacked while a pull is carried out, and a target to pull never plainly:
    // the pull begins; too far off for its plan, the bot walks up to within that distance of it, not to its place,
    // which may lie inside its camp (INTERFACE.md §5); else the next pick asks again
    if (Steering::Pulls(botAI))
        return true;
    Unit* const picked = GetTarget();
    if (dynamic_cast<GrindTargetValue*>(context->GetValue<Unit*>("grind target"))->Pulls(picked))
    {
        if (Steering::BeginPull(botAI, picked->GetGUID().GetRawValue()))
            return true;
        float const sight = WayRoundRules::Numbers{}.sightYards;
        float const yards = bot->GetExactDist(picked);
        // MoveTo counts between the two edges, the sight between the centres: a large creature would else be left
        // out of sight
        return yards > sight && MoveTo(picked, sight - 5.0f - (yards - bot->GetDistance(picked)));
    }

    bool result = AttackAction::Execute(event);
    if (result)
    {
        if (Unit* grindTarget = GetTarget())
        {
            context->GetValue<ObjectGuid>("pull target")->Set(grindTarget->GetGUID());
            if (!Steering::Refuses(botAI))
                bot->GetMotionMaster()->Clear();
            // bot->StopMoving();
            // Questing-2 QS25b: `decision target grind <value|plain>`, the creature entry as its value, when grind
            // attacks (not when its value is read): `value` when the kind is worth something to the bot's quests
            if (Creature const* const creature = grindTarget->ToCreature())
            {
                Planner::QuestFields::KillValues const* const values = botAI->planner.killValues.get();
                bool const valued = values && values->Of(Planner::FieldKind::Creature, creature->GetEntry()) > 0.0f;
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "grind", valued ? "value" : "plain",
                                   static_cast<float>(creature->GetEntry()), {}, Awareness::WorthHundredths(botAI));
            }
        }
    }

    return result;
}

bool AttackAnythingAction::isUseful()
{
    if (!bot || !botAI)  // Prevents invalid accesses
        return false;

    if (!botAI->AllowActivity(GRIND_ACTIVITY))  // Bot cannot be active
        return false;

    if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT))
        return false;

    if (bot->IsInCombat())
        return false;

    Unit* target = GetTarget();
    if (!target)
    {
        Position point;
        return GrindWaitPoint(botAI, point);
    }
    if (!target->IsInWorld())
        return false;

    std::string const name = std::string(target->GetName());
    if (!name.empty() &&
        (name.find("Dummy") != std::string::npos ||
         name.find("Charge Target") != std::string::npos ||
         name.find("Melee Target") != std::string::npos ||
         name.find("Ranged Target") != std::string::npos))
    {
        return false;
    }

    return true;
}

bool AttackAnythingAction::isPossible()
{
    Position point;
    return GetTarget() ? AttackAction::isPossible() : GrindWaitPoint(botAI, point);
}

bool DpsAssistAction::isUseful()
{
    if (PlayerHasFlag::IsCapturingFlag(bot))
        return false;

    return !PlaceHold::RidesOn(botAI, true) || !PlaceHold::IsOnTheWay(botAI, GetTarget());
}

bool TankAssistAction::isUseful()
{
    return AttackAction::isUseful() && (!PlaceHold::RidesOn(botAI, true) || !PlaceHold::IsOnTheWay(botAI, GetTarget()));
}

bool AttackRtiTargetAction::Execute(Event /*event*/)
{
    Unit* rtiTarget = AI_VALUE(Unit*, "rti target");

    // Fallback: if the "rti target" value did not resolve a valid unit yet,
    // try to resolve the raid icon directly from the group.
    if (!rtiTarget)
    {
        if (Group* group = bot->GetGroup())
        {
            std::string const rti = AI_VALUE(std::string, "rti");
            int32 const index = RtiTargetValue::GetRtiIndex(rti);
            if (index >= 0)
            {
                ObjectGuid const guid = group->GetTargetIcon(index);
                if (!guid.IsEmpty())
                    rtiTarget = botAI->GetUnit(guid);
            }
        }
    }

    if (rtiTarget && rtiTarget->IsInWorld() && rtiTarget->GetMapId() == bot->GetMapId())
    {
        botAI->GetAiObjectContext()->GetValue<GuidVector>("prioritized targets")->Set({rtiTarget->GetGUID()});
        // The marked unit is an explicit order (CF.88): exempt from the control clause and the drop's mark
        if (AI_VALUE(ObjectGuid, "ordered target") != rtiTarget->GetGUID())
            Steering::NoteOrder(botAI, getName());
        context->GetValue<ObjectGuid>("ordered target")->Set(rtiTarget->GetGUID());
        bool result = Attack(botAI->GetUnit(rtiTarget->GetGUID()));
        if (result)
        {
            context->GetValue<ObjectGuid>("pull target")->Set(rtiTarget->GetGUID());
            return true;
        }
    }
    else
        botAI->TellError("I dont see my rti attack target");

    return false;
}

bool AttackRtiTargetAction::isUseful()
{
    if (botAI->ContainsStrategy(STRATEGY_TYPE_HEAL))
        return false;

    return true;
}
