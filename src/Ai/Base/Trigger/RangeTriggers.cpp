/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RangeTriggers.h"
#include "MoveSplineInit.h"
#include "PartyMemberValue.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "ReachRule.h"
#include "Steering.h"

// The victim condition of a ranged bot's step out of an enemy's reach (Steering::BackEnemy, the flee action,
// FightBack): the enemy is after another unit or held, as before, or (AU60a) it casts (a caster that casts stands, F7)
// or an interrupt of the bot's needs distance, or (AU60c) it is slower than the bot; FightPlaceRules' FightBack then
// decides whether a step gains and how far it goes. Held is what its facts call so: rooted, stunned, confused or
// fleeing
static bool StepMayGain(PlayerbotAI* botAI, Player* bot, Unit* enemy)
{
    return enemy->GetVictim() != bot || enemy->isFrozen() || enemy->HasRootAura() ||
           enemy->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT) || Steering::EnemyCasts(enemy) ||
           Steering::NeedsDistance(botAI, getMSTime()) || enemy->GetSpeed(MOVE_RUN) < bot->GetSpeed(MOVE_RUN);
}

bool EnemyTooCloseForSpellTrigger::IsActive()
{
    Unit* enemy = Steering::BackEnemy(botAI);
    if (Steering::HeldNear(bot, enemy))
        return true;

    return enemy && StepMayGain(botAI, bot, enemy) && enemy->GetObjectSize() <= 10.0f &&
           enemy->IsWithinCombatRange(bot, MIN_MELEE_REACH);
    //     Unit* target = AI_VALUE(Unit*, "current target");
    //     if (!target)
    //     {
    //         return false;
    //     }

    //     if (target->GetTarget() == bot->GetGUID() && !bot->GetGroup() && !target->HasUnitState(UNIT_STATE_ROOT) &&
    //     GetSpeedInMotion(target) > GetSpeedInMotion(bot) * 0.65f)
    //         return false;

    //     bool isBoss = false;
    //     bool isRaid = false;
    //     float combatReach = bot->GetCombatReach() + target->GetCombatReach();
    //     float targetDistance = ServerFacade::instance().GetDistance2d(bot, target) + combatReach;
    //     if (target->IsCreature())
    //     {
    //         Creature* creature = botAI->GetCreature(target->GetGUID());
    //             if (creature)
    //             {
    //                 isBoss = creature->isWorldBoss();
    //             }
    //     }

    //     if (bot->GetMap() && bot->GetMap()->IsRaid())
    //         isRaid = true;

    // //    if (isBoss || isRaid)
    // //        return ServerFacade::instance().IsDistanceLessThan(targetDistance, (sPlayerbotAIConfig.TooCloseDistance +
    // combatReach) / 2);

    //     return ServerFacade::instance().IsDistanceLessOrEqualThan(targetDistance, (sPlayerbotAIConfig.TooCloseDistance +
    //     combatReach / 2));
}

// A hunter lays its Immolation Trap before it steps away. The trap's row asks for the current target in melee
// ("enemy within melee"), so for any other enemy, or without the mana, no trap comes and nothing waits for it
static bool TrapToCast(PlayerbotAI* botAI, Player* bot, Unit* enemy)
{
    if (bot->getClass() != CLASS_HUNTER)
        return false;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (enemy != AI_VALUE(Unit*, "current target"))
        return false;

    uint32 const spellId = AI_VALUE2(uint32, "spell id", "immolation trap");
    SpellInfo const* const trap = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    return trap && !bot->GetSpellHistory()->HasCooldown(spellId) &&
           static_cast<int32>(bot->GetPower(POWER_MANA)) >= trap->CalcPowerCost(bot, trap->GetSchoolMask());
}

bool EnemyTooCloseForAutoShotTrigger::IsActive()
{
    Unit* enemy = Steering::BackEnemy(botAI);
    if (!enemy)
        return false;

    return !TrapToCast(botAI, bot, enemy) &&
           (Steering::HeldNear(bot, enemy) || (StepMayGain(botAI, bot, enemy) && bot->IsWithinMeleeRange(enemy)));

    // if (target->GetTarget() == bot->GetGUID() && !bot->GetGroup() && !target->HasUnitState(UNIT_STATE_ROOT) &&
    // GetSpeedInMotion(target) > GetSpeedInMotion(bot) * 0.65f)
    //     return false;

    // bool isBoss = false;
    // bool isRaid = false;
    // float combatReach = bot->GetCombatReach() + target->GetCombatReach();
    // float targetDistance = ServerFacade::instance().GetDistance2d(bot, target) + combatReach;
    // if (target->IsCreature())
    // {
    //     Creature* creature = botAI->GetCreature(target->GetGUID());
    //     if (creature)
    //     {
    //         isBoss = creature->isWorldBoss();
    //     }
    // }

    // if (bot->GetMap() && bot->GetMap()->IsRaid())
    //     isRaid = true;

    // return ServerFacade::instance().IsDistanceLessOrEqualThan(targetDistance, 5.0f);
}

bool EnemyTooCloseForShootTrigger::IsActive()
{
    Unit* enemy = Steering::BackEnemy(botAI);

    return enemy && (enemy->GetVictim() != bot || enemy->isFrozen() || enemy->HasRootAura()) &&
           enemy->IsWithinCombatRange(bot, MIN_MELEE_REACH);

    //     Unit* target = AI_VALUE(Unit*, "current target");
    //     if (!target)
    //         return false;

    //     if (target->GetTarget() == bot->GetGUID() && !bot->GetGroup() && !target->HasUnitState(UNIT_STATE_ROOT) &&
    //     GetSpeedInMotion(target) > GetSpeedInMotion(bot) * 0.65f)
    //         return false;

    //     bool isBoss = false;
    //     bool isRaid = false;
    //     float combatReach = bot->GetCombatReach() + target->GetCombatReach();
    //     float targetDistance = ServerFacade::instance().GetDistance2d(bot, target) + combatReach;
    //     if (target->IsCreature())
    //     {
    //         Creature* creature = botAI->GetCreature(target->GetGUID());
    //         if (creature)
    //         {
    //             isBoss = creature->isWorldBoss();
    //         }
    //     }

    //     if (bot->GetMap() && bot->GetMap()->IsRaid())
    //         isRaid = true;

    // //    if (isBoss || isRaid)
    // //        return ServerFacade::instance().IsDistanceLessThan(targetDistance, botAI->GetRange("shoot") + combatReach);

    //     return ServerFacade::instance().IsDistanceLessOrEqualThan(targetDistance, (botAI->GetRange("shoot") + combatReach /
    //     2));
}

bool EnemyTooCloseForMeleeTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (target && target->IsPlayer())
        return false;

    return target && AI_VALUE2(bool, "inside target", "current target");
}

bool EnemyIsCloseTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    return target && ServerFacade::instance().IsDistanceLessOrEqualThan(AI_VALUE2(float, "distance", "current target"),
                                                              sPlayerbotAIConfig.TooCloseDistance);
}

bool EnemyWithinMeleeTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    return target && bot->IsWithinMeleeRange(target);
}

bool OutOfRangeTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, GetTargetName());
    // increase contact distance to prevent calculation error
    float dis = distance + CONTACT_DISTANCE;
    return target &&
           !bot->IsWithinCombatRange(
               target,
               dis);  // ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", GetTargetName()), distance);
}

EnemyOutOfSpellRangeTrigger::EnemyOutOfSpellRangeTrigger(PlayerbotAI* botAI)
    : OutOfRangeTrigger(botAI, "enemy out of spell range", botAI->GetRange("spell"))
{
}

// CF13f (FP4): out of the spell's range, or in it but out of the bot's sight (the layer's paced answer, no ray at each
// check)
bool EnemyOutOfSpellRangeTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, GetTargetName());
    return target && (!bot->IsWithinCombatRange(target, distance + CONTACT_DISTANCE) || !Steering::Sees(botAI, target));
}

// bool EnemyOutOfSpellRangeTrigger::IsActive()
// {
//     Unit* target = AI_VALUE(Unit*, GetTargetName());
//     if (!target)
//         return false;

//     float combatReach = bot->GetCombatReach() + target->GetCombatReach();
//     return target && (ServerFacade::instance().GetDistance2d(bot, target) > (distance + combatReach +
//     sPlayerbotAIConfig.ContactDistance) || !bot->IsWithinLOSInMap(target));
// }

// bool EnemyOutOfMeleeTrigger::IsActive()
// {
//     Unit* target = AI_VALUE(Unit*, GetTargetName());
//     if (!target)
//         return false;

//     float targetDistance = ServerFacade::instance().GetDistance2d(bot, target);
//     return target && (targetDistance > std::max(5.0f, bot->GetCombatReach() + target->GetCombatReach()) ||
//     (!bot->IsWithinLOSInMap(target) && targetDistance > 5.0f));
// }

bool PartyMemberToHealOutOfSpellRangeTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, GetTargetName());
    if (!target)
        return false;

    return target &&
           (ServerFacade::instance().GetDistance2d(bot, target) > (distance + sPlayerbotAIConfig.ContactDistance) ||
            !PartyMemberValue::CastSees(bot, target));
}

PartyMemberToHealOutOfSpellRangeTrigger::PartyMemberToHealOutOfSpellRangeTrigger(PlayerbotAI* botAI)
    : OutOfRangeTrigger(botAI, "party member to heal out of spell range", botAI->GetRange("heal") + 1.0f)
{
}

bool FarFromMasterTrigger::IsActive()
{
    return ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "group leader"), distance);
}

bool TooCloseToCreatureTrigger::TooCloseToCreature(uint32 creatureId, float range, bool alive)
{
    Creature* nearestCreature = bot->FindNearestCreature(creatureId, range, alive);
    return nearestCreature != nullptr;
}

bool TooCloseToPlayerWithDebuffTrigger::TooCloseToPlayerWithDebuff(uint32 spellId, float range)
{
    Group* group = bot->GetGroup();
    if (!group)
    {
        return false;
    }

    std::vector<Player*> debuffedPlayers;

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (player && player->IsAlive() && player->HasAura(spellId))
        {
            debuffedPlayers.push_back(player);
        }
    }

    if (debuffedPlayers.empty())
    {
        return false;
    }

    for (Unit* debuffedPlayer : debuffedPlayers)
    {
        float dist = debuffedPlayer->GetExactDist2d(bot->GetPositionX(), bot->GetPositionY());
        if (dist < range)
        {
            return true;
        }
    }

    return false;
}

bool TooFarFromPlayerWithAuraTrigger::TooFarFromPlayerWithAura(uint32 spellId, float range, bool selfInclude)
{
    Group* group = bot->GetGroup();
    if (!group)
    {
        return false;
    }

    std::vector<Player*> debuffedPlayers;

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (player && player->IsAlive() && player->HasAura(spellId) &&
            (selfInclude || (!selfInclude && player->GetGUID() != bot->GetGUID())))
        {
            debuffedPlayers.push_back(player);
        }
    }

    return !debuffedPlayers.empty();

    if (debuffedPlayers.empty())
    {
        return false;
    }

    for (Unit* debuffedPlayer : debuffedPlayers)
    {
        float dist = debuffedPlayer->GetExactDist2d(bot->GetPositionX(), bot->GetPositionY());
        if (dist > range)
        {
            return true;
        }
    }

    return false;
}
