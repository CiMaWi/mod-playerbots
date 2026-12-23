/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Action.h"
#include "Playerbots.h"

Value<Unit*>* Action::GetTargetValue() { return context->GetValue<Unit*>(GetTargetName()); }

Unit* Action::GetTarget() { return GetTargetValue()->Get(); }

ActionBasket::ActionBasket(ActionNode* action, float relevance, bool skipPrerequisites, Event event, bool fresh)
    : action(action),
      relevance(relevance),
      kept(fresh ? 0.0f : relevance),
      skipPrerequisites(skipPrerequisites),
      event(event),
      created(getMSTime())
{
}

bool ActionBasket::isExpired(uint32_t msecs) { return getMSTime() - created >= msecs; }

void ActionBasket::Reset(ActionNode* action, float relevance, bool skipPrerequisites, Event const& event, bool fresh)
{
    this->action = action;
    this->relevance = relevance;
    kept = fresh ? 0.0f : relevance;
    this->skipPrerequisites = skipPrerequisites;
    this->event = event;
    created = getMSTime();
    marks = 0;
}
