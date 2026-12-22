/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "SideTaskValue.h"

#include "Playerbots.h"
#include "SidePlan.h"

SidePlan* SideTaskValue::Plan()
{
    if (!bot->InBattleground())
        _plan.reset();
    else if (!_plan || _plan->Match() != bot->GetBattlegroundId() || _plan->Ended())
        _plan = SidePlans::Of(bot);
    return _plan && !_plan->Ended() ? _plan.get() : nullptr;
}

std::optional<BgSide::Task> SideTaskValue::Calculate()
{
    SidePlan const* plan = Plan();
    return plan ? plan->TaskOf(bot) : std::nullopt;
}

void SideTaskValue::See(GuidVector const& enemies)
{
    if (SidePlan* plan = Plan())
        plan->See(bot, enemies);
}
