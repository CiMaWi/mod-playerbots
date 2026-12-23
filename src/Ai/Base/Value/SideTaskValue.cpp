/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "SideTaskValue.h"

#include "Playerbots.h"
#include "SidePlan.h"
#include "ValueContext.h"

// Here, so that a change of the side plan's types does not reach everybody who includes ValueContext.h
UntypedValue* ValueContext::side_task(PlayerbotAI* botAI) { return new SideTaskValue(botAI); }

SidePlan* SideTaskValue::Plan()
{
    uint32 const match = SidePlans::MatchOf(bot);
    if (!match)
        _plan.reset();
    else if (!_plan || _plan->Match() != match || _plan->Ended())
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
