/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ThreatValues.h"

#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellAuraDefines.h"
#include "ThreatManager.h"
#include "ThreatRules.h"

uint8 ThreatValue::Calculate()
{
    if (qualifier == "aoe")
    {
        uint8 maxThreat = 0;
        GuidVector attackers = context->GetValue<GuidVector>("attackers")->Get();
        for (ObjectGuid const guid : attackers)
        {
            Unit* unit = botAI->GetUnit(guid);
            if (!unit || !unit->IsAlive())
                continue;

            uint8 threat = Calculate(unit);
            if (!maxThreat || threat > maxThreat)
                maxThreat = threat;
        }

        return maxThreat;
    }

    Unit* target = AI_VALUE(Unit*, qualifier);
    return Calculate(target);
}

uint8 ThreatValue::Calculate(Unit* target)
{
    if (!target)
        return 0;

    if (target->GetGUID().IsPlayer())
        return 0;

    Group* group = bot->GetGroup();
    if (!group)
        return 0;

    float botThreat = target->GetThreatMgr().GetThreat(bot);
    float maxThreat = -1.0f;
    bool hasTank = false;

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* player = gref->GetSource();
        if (!ThreatAbleTank(bot, player))
            continue;

        hasTank = true;
        float threat = target->GetThreatMgr().GetThreat(player);
        if (maxThreat < threat)
            maxThreat = threat;
    }

    return ThreatRules::Percent(botThreat, maxThreat, hasTank, target->IsInCombat(), ThreatFleeing(target));
}

bool AbleTankValue::Calculate()
{
    Group* group = bot->GetGroup();
    if (!group)
        return false;

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        if (ThreatAbleTank(bot, gref->GetSource()))
            return true;
    }
    return false;
}

bool ThreatAbleTank(Player* bot, Player* member)
{
    return member && member != bot && ReachRule::InReach(bot, member) && member->IsAlive() && member->IsInCombat() &&
           PlayerbotAI::IsTank(member);
}

static_assert(ThreatRules::MOTION_FLEEING == FLEEING_MOTION_TYPE &&
                  ThreatRules::MOTION_ASSISTANCE == ASSISTANCE_MOTION_TYPE &&
                  ThreatRules::MOTION_TIMED_FLEEING == TIMED_FLEEING_MOTION_TYPE,
              "ThreatRules holds the core's movement types");

bool ThreatFleeing(Unit* enemy)
{
    return ThreatRules::Runs(enemy->GetMotionMaster()->GetCurrentMovementGeneratorType());
}

bool RunsByItself(Unit* enemy)
{
    return ThreatRules::RunsByItself(enemy->GetMotionMaster()->GetCurrentMovementGeneratorType(),
                                     enemy->HasAuraType(SPELL_AURA_MOD_FEAR));
}
