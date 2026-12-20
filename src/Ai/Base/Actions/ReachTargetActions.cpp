/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ReachTargetActions.h"
#include "Event.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "Steering.h"

namespace
{
// The reach row's yards: the rule measures flat from the centres (FightPlaceRules: inReach = yards <= reach), the
// action's own test (IsWithinCombatRange, as ReachCombatTo) in 3D from the centres with both combat reaches added and
// a strict bound. So the flat yards that give that 3D reach at today's height difference, less the contact distance,
// or the layer would stop where the action still finds the bot short. A height the reach cannot bridge gives the
// margin alone, which the step's height test sends to the path (FP4)
float FlatReach(Player* bot, Unit* anchor, float distance)
{
    float const reach = distance + bot->GetCombatReach() + anchor->GetCombatReach();
    float const dz = bot->GetPositionZ() - anchor->GetPositionZ();
    float const flat2 = reach * reach - dz * dz;
    float const flat = flat2 > 0.0f ? std::sqrt(flat2) : 0.0f;
    return std::max(flat - sPlayerbotAIConfig.ContactDistance, sPlayerbotAIConfig.ContactDistance);
}
}  // namespace

// FP2 (CF13c): in a fight the action is a permission. It switches the fight source's reach row on for its anchor (the
// target; a healer's patient) and the layer moves the bot there at its own step; the action orders today's path only
// where the step left the approach to it (FP4: far, out of sight, a height, no floor, or the layer cannot order).
// Outside a fight, and for the actions not converted, it moves as before
bool ReachTargetAction::Execute(Event /*event*/)
{
    granted = false;
    Unit* target = AI_VALUE(Unit*, GetTargetName());
    if (!permission || !target)
        return ReachCombatTo(target, distance);
    if (!IsMovingAllowed(target))
        return false;
    std::uint64_t const anchor = target->GetGUID().GetRawValue();
    float const reach = FlatReach(bot, target, distance);
    // CF.122: beyond a melee reach the gate refuses the casts a move breaks from this pass on
    bool const beyond = melee && bot->GetExactDist2d(target) > reach;
    if (!Steering::FightAllow(botAI, Steering::FightRow::Reach, true, anchor, reach, melee, beyond))
        return ReachCombatTo(target, distance);
    if (Steering::FightWantsPath(botAI, anchor))
    {
        // CF13f: the path's move is Fight's own while it runs (FP3 counts it as no other code's order)
        Steering::FightPathOrdering(botAI, true);
        bool const moved = ReachCombatTo(target, distance);
        Steering::FightPathOrdering(botAI, false, moved);
        return moved;
    }
    granted = true;
    grantedRow = Steering::FightRow::Reach;
    return true;
}

bool ReachTargetAction::isUseful()
{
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

ReachPartyMemberToHealAction::ReachPartyMemberToHealAction(PlayerbotAI* botAI)
    : ReachTargetAction(botAI, "reach party member to heal", botAI->GetRange("heal"))
{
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
