/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PaladinBuffStrategies.h"

#include "Playerbots.h"

void PaladinBuffManaStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bwisdom" signals a forced Wisdom assignment
}

void PaladinBuffHealthStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bsanc" signals a forced Sanctuary assignment
}

void PaladinBuffDpsStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bmight" signals a forced Might assignment
}

void PaladinBuffStatsStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bkings" signals a forced Kings assignment
}
