/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TankTargetValue.h"

#include <algorithm>
#include <vector>

#include "AiObjectContext.h"
#include "AttackersValue.h"
#include "Group.h"
#include "PlayerTargetPick.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "Strategy.h"
#include "ThreatManager.h"
#include "ThreatValues.h"

class FindTargetForTankStrategy : public FindNonCcTargetStrategy
{
public:
    FindTargetForTankStrategy(PlayerbotAI* botAI) : FindNonCcTargetStrategy(botAI), minThreat(0) {}

    void CheckAttacker(Unit* creature, ThreatManager* threatMgr) override
    {
        if (!creature || !creature->IsAlive())
            return;

        Player* bot = botAI->GetBot();
        float threat = threatMgr->GetThreat(bot);
        if (!result)
        {
            minThreat = threat;
            result = creature;
        }
        // neglect if victim is main tank, or no victim (for untauntable target)
        if (Unit* victim = threatMgr->CanHaveThreatList() ? threatMgr->GetCurrentVictim() : creature->GetVictim())
        {
            if (victim->ToPlayer() && PlayerbotAI::IsMainTank(victim->ToPlayer()))
                return;
        }
        if (minThreat >= threat)
        {
            minThreat = threat;
            result = creature;
        }
    }

protected:
    float minThreat;
};

TankTargetRules::Victim TankVictimOf(Player* bot, Unit* enemy)
{
    Unit* victim = enemy->CanHaveThreatList() ? enemy->GetThreatMgr().GetCurrentVictim() : enemy->GetVictim();
    if (!victim)
        return TankTargetRules::Victim::None;
    if (victim == bot)
        return TankTargetRules::Victim::Me;

    Group const* group = bot->GetGroup();
    if (Player* player = victim->ToPlayer())
    {
        if (!group || player->GetGroup() != group)
            return TankTargetRules::Victim::None;
        if (PlayerbotAI::IsTank(player))
            return TankTargetRules::Victim::OtherTank;
        return PlayerbotAI::IsHeal(player) ? TankTargetRules::Victim::Healer : TankTargetRules::Victim::Member;
    }

    Player* owner = victim->GetCharmerOrOwnerPlayerOrPlayerItself();
    if (owner && (owner == bot || (group && owner->GetGroup() == group)))
        return TankTargetRules::Victim::Pet;
    return TankTargetRules::Victim::None;
}

// Gathers what TankTargetRules picks from; Choose answers after the pass over the attackers
class FindTankTargetSmartStrategy : public FindTargetStrategy
{
public:
    FindTankTargetSmartStrategy(PlayerbotAI* botAI) : FindTargetStrategy(botAI)
    {
        Player* bot = botAI->GetBot();
        currentTarget = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
        // if group has multiple tanks, explicit main tank just focus on the current target
        stay = currentTarget && PlayerbotAI::IsExplicitMainTank(bot) && PlayerbotAI::GetGroupTankNum(bot) > 1;
        for (Player* member : ReachRule::MembersInReach(bot))
        {
            if (member != bot && member->IsAlive() && !PlayerbotAI::IsTank(member))
                others.push_back(member);
        }
    }

    void CheckAttacker(Unit* attacker, ThreatManager* threatMgr) override
    {
        Player* bot = botAI->GetBot();
        if (Group* group = bot->GetGroup())
        {
            ObjectGuid guid = group->GetTargetIcon(4);
            if (guid && attacker->GetGUID() == guid)
                return;
        }

        if (!attacker->IsAlive())
            return;

        TankTargetRules::Enemy enemy;
        enemy.victim = TankVictimOf(bot, attacker);
        enemy.distance = bot->GetDistance(attacker);
        enemy.melee = bot->IsWithinMeleeRange(attacker);
        enemy.present = attacker == currentTarget;

        // The lead counts for a held enemy alone: against the tank that holds it
        if (TankTargetRules::Rank(enemy.victim) != 0)
        {
            Unit* holder = enemy.victim == TankTargetRules::Victim::Me ? bot : threatMgr->GetCurrentVictim();
            float const holderThreat = holder ? threatMgr->GetThreat(holder) : 0.0f;
            bool const inCombat = attacker->IsInCombat();
            bool const fleeing = ThreatFleeing(attacker);
            for (Player* member : others)
                TankTargetRules::AddMember(enemy, threatMgr->GetThreat(member), holderThreat,
                                           !attacker->IsWithinMeleeRange(member), inCombat, fleeing);
        }

        enemies.push_back(enemy);
        units.push_back(attacker);
    }

    Unit* Choose() const
    {
        if (units.empty())
            return nullptr;
        if (stay && std::find(units.begin(), units.end(), currentTarget) != units.end())
            return currentTarget;
        return units[TankTargetRules::Pick(enemies)];
    }

private:
    Unit* currentTarget = nullptr;
    bool stay = false;
    std::vector<Player*> others;  // the members in reach who are no tank
    std::vector<TankTargetRules::Enemy> enemies;
    std::vector<Unit*> units;  // beside enemies
};

Unit* TankTargetValue::Calculate()
{
    // Among enemy players a tank chooses as every bot does: threat means nothing to them (PvP targets VG3)
    GuidSet exclusions;
    if (TargetPick::Answer const pick = TargetPick::Pick(botAI, &exclusions); pick.players)
        return pick.unit;

    exclusions.merge(GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::TankTarget));
    std::string const rti = botAI->GetAiObjectContext()->GetValue<std::string>("rti")->Get();
    Unit* rtiTarget = RtiTargetValue::Calculate();
    if (rtiTarget && exclusions.find(rtiTarget->GetGUID()) == exclusions.end())
    {
        Unit* victim = rtiTarget->GetVictim();

        if (victim && victim != bot)
        {
            if (Player* victimPlayer = victim->ToPlayer())
            {
                // rti target is attacking a non-tank player
                if (!PlayerbotAI::IsTank(victimPlayer))
                    return rtiTarget;
                // rti target is attacking a tank player, check if the tank is a bot and has the same rti setting
                PlayerbotAI* victimBotAI = GET_PLAYERBOT_AI(victimPlayer);
                if (!victimBotAI || victimBotAI->GetAiObjectContext()->GetValue<std::string>("rti")->Get() != rti)
                    return rtiTarget;
            }
        }
    }

    FindTankTargetSmartStrategy strategy(botAI);
    FindTarget(&strategy, exclusions);
    return strategy.Choose();
}
