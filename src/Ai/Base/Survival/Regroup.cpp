/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Regroup.h"

#include <algorithm>
#include <memory>

#include "Awareness.h"
#include "FleeAttackersAction.h"
#include "GroupIntentsBot.h"
#include "ItemUsable.h"
#include "Live.h"
#include "ObjectAccessor.h"
#include "PartyMemberValue.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ReachTargetActions.h"
#include "Timer.h"
#include "WorldLog.h"

namespace Survival
{
namespace
{
constexpr float HEALER_YARDS = 60.0f;  // a healer farther off is no help in time
constexpr float ROUND_YARDS = 10.0f;   // the way round a corner that hides him, a guess
constexpr float KILL_PCT = 15.0f;      // a target this low falls before the bot is at its healer
constexpr uint32 GOAL_MS = 3000;

Regroup* StateOf(PlayerbotAI* botAI)
{
    ItemUse::BotUsable* const usable = botAI->botUsable.get();
    if (!usable)
        return nullptr;
    if (!usable->regroup)
        usable->regroup = std::make_shared<Regroup>();
    return usable->regroup.get();
}

// The nearest living healer of the group; the one of a running state stays
Player* HealerOf(Player* bot, Regroup const& regroup)
{
    Player* nearest = nullptr;
    float yards = HEALER_YARDS;
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        if (!member || member == bot || !member->IsAlive() || !member->IsInMap(bot) || !PlayerbotAI::IsHeal(member))
            continue;
        float const away = bot->GetDistance(member);
        if (regroup.state.On() && member->GetGUID() == regroup.healer)
            return member;
        if (away < yards)
        {
            nearest = member;
            yards = away;
        }
    }
    return nearest;
}

bool UnderMelee(Player const* player)
{
    for (Unit* const attacker : player->getAttackers())
        if (attacker && attacker->IsPlayer() && !PlayerbotAI::IsRanged(attacker->ToPlayer()) &&
            attacker->IsWithinMeleeRange(player))
            return true;
    return false;
}

RegroupRules::Facts Read(PlayerbotAI* botAI, Player* healer)
{
    Player* const bot = botAI->GetBot();
    RegroupRules::Facts facts;
    facts.nowMs = getMSTime();
    facts.liveS = Live::Of(botAI, bot).liveS;
    facts.healer = healer && !healer->HasUnitState(UNIT_STATE_CONTROLLED);
    facts.held = bot->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT);
    if (healer)
    {
        facts.healerYards = bot->GetDistance(healer);
        facts.healerSees = PartyMemberValue::CastSees(bot, healer);
        float const way = std::max(facts.healerYards - RegroupRules::HEAL_YARDS, facts.healerSees ? 0.0f : ROUND_YARDS);
        facts.walkSeconds = way / std::max(bot->GetSpeed(MOVE_RUN), 1.0f);
    }
    facts.flees = Flees(botAI);
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    facts.killInReach =
        target && target->IsPlayer() && target->IsAlive() && target->GetHealthPct() < KILL_PCT &&
        (PlayerbotAI::IsRanged(bot) ? PartyMemberValue::CastSees(bot, target) : bot->IsWithinMeleeRange(target));
    return facts;
}
}  // namespace

bool Flees(PlayerbotAI* botAI)
{
    return Awareness::Fleeing(botAI) ||
           botAI->GetAiObjectContext()->GetValue<FleeRules::Flight&>("flee flight")->Get().active;
}

bool RegroupTrigger::IsActive()
{
    Regroup* const regroup = StateOf(botAI);
    if (!regroup)
        return false;
    // the gates in the order of their cost; a running state ends by its own rule
    if (!regroup->state.On() && (!bot->GetGroup() || !Live::FightsPlayers(bot) || PlayerbotAI::IsHeal(bot) ||
                                 Live::Of(botAI, bot).liveS >= RegroupRules::TROUBLE_SECONDS))
        return false;

    Player* const healer = HealerOf(bot, *regroup);
    RegroupRules::Facts const facts = Read(botAI, healer);
    bool const before = regroup->state.On();
    bool const now = regroup->state.Step(facts);
    if (before != now)
    {
        if (now)
            regroup->healer = healer->GetGUID();
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Survive, now ? "regroup" : "regroup_end",
                           now ? "trouble" : RegroupRules::Word(regroup->state.LastEnd()), facts.liveS,
                           {{"yards", facts.healerYards}}, 0);
    }
    if (!now)
        return false;
    GroupIntents::WriteRetreat(botAI, healer, GOAL_MS);
    regroup->walks = RegroupRules::PatientWalks(UnderMelee(bot), healer && UnderMelee(healer));
    return regroup->walks && !RegroupRules::Reaches(facts);
}

Unit* RegroupAction::GetTarget()
{
    Regroup const* const regroup = StateOf(botAI);
    return regroup && regroup->state.On() ? ObjectAccessor::GetPlayer(*bot, regroup->healer) : nullptr;
}

bool RegroupAction::isUseful() { return GetTarget() != nullptr; }

bool RegroupAction::Execute(Event /*event*/)
{
    Unit* const healer = GetTarget();
    if (!healer)
        return false;
    if (!PartyMemberValue::CastSees(bot, healer))
        return MoveToLOS(healer, true);
    return MoveTo(healer, RegroupRules::HEAL_YARDS - 5.0f, MovementPriority::MOVEMENT_COMBAT);
}

float RegroupMultiplier::GetValue(Action* action)
{
    ItemUse::BotUsable const* const usable = botAI->botUsable.get();
    if (!action || !usable || !usable->regroup || !usable->regroup->state.On() || !usable->regroup->walks)
        return 1.0f;
    return dynamic_cast<ReachTargetAction*>(action) || dynamic_cast<CombatFormationMoveAction*>(action) ? 0.0f : 1.0f;
}

// Below the defensives and the freeing tools (90 and more), above every heal and attack: a tool goes first, and a walk
// under way lets the instants behind it run
void RegroupStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("regroup", {NextAction("regroup", ACTION_EMERGENCY - 1)}));
}

void RegroupStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new RegroupMultiplier(botAI));
}
}  // namespace Survival
