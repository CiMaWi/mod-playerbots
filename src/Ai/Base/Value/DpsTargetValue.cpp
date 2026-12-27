/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DpsTargetValue.h"

#include <vector>

#include "CreatureTargets.h"
#include "PlayerTargetPick.h"
#include "Playerbots.h"
#include "Strategy.h"

namespace
{
// The living attackers but the one marked for control
class CollectCreaturesStrategy : public FindTargetStrategy
{
public:
    CollectCreaturesStrategy(PlayerbotAI* botAI) : FindTargetStrategy(botAI)
    {
        if (Group const* group = botAI->GetBot()->GetGroup())
            moon = group->GetTargetIcon(4);
    }

    void CheckAttacker(Unit* attacker, ThreatManager* /*threatMgr*/) override
    {
        if (attacker->IsAlive() && (!moon || attacker->GetGUID() != moon))
            creatures.push_back(attacker);
    }

    std::vector<Unit*> creatures;

private:
    ObjectGuid moon;
};
}  // namespace

Unit* DpsTargetValue::Calculate()
{
    // An enemy player is chosen by one rule for every chooser (PvP targets VG2); below only creatures are left
    GuidSet exclusions;
    if (TargetPick::Answer const pick = TargetPick::Pick(botAI, &exclusions); pick.players)
        return pick.unit;

    exclusions.merge(GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::DpsTarget));
    Unit* rti = RtiTargetValue::Calculate();
    if (rti && exclusions.find(rti->GetGUID()) == exclusions.end())
        return rti;

    CollectCreaturesStrategy strategy(botAI);
    TargetValue::FindTarget(&strategy, exclusions);
    return PickCreatureTarget(botAI, strategy.creatures);
}

class FindMaxHpTargetStrategy : public FindTargetStrategy
{
public:
    FindMaxHpTargetStrategy(PlayerbotAI* botAI) : FindTargetStrategy(botAI), maxHealth(0) {}

    void CheckAttacker(Unit* attacker, ThreatManager*) override
    {
        if (Group* group = botAI->GetBot()->GetGroup())
        {
            ObjectGuid guid = group->GetTargetIcon(4);
            if (guid && attacker->GetGUID() == guid)
                return;
        }

        if (!result || result->GetHealth() < attacker->GetHealth())
            result = attacker;
    }

protected:
    float maxHealth;
};

Unit* DpsAoeTargetValue::Calculate()
{
    GuidSet const exclusions = GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::DpsTarget);
    Unit* rti = RtiTargetValue::Calculate();
    if (rti && exclusions.find(rti->GetGUID()) == exclusions.end())
        return rti;

    FindMaxHpTargetStrategy strategy(botAI);
    return TargetValue::FindTarget(&strategy, exclusions);
}
