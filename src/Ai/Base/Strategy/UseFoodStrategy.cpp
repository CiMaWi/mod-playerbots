/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "UseFoodStrategy.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Upkeep.h"

void UseFoodStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    Strategy::InitTriggers(triggers);
    // AW9: a risen bot recovers before it takes up its work (awareness INTERFACE.md §3.6), above every status action
    // of the RPG (`new rpg visit` 13.0 is the highest)
    triggers.push_back(new TriggerNode("recovering", {NextAction("recover", 14.0f)}));
    // AW37b: a trip's new route is judged before the follower walks it (awareness INTERFACE.md §4.8)
    triggers.push_back(new TriggerNode("way danger", {NextAction("way danger", 14.5f)}));
    // AW38b: a risen bot judges once whether it leaves (INTERFACE.md §3.6), before the way, the recovery and the
    // sickness rule (`new rpg status update` 11.0): a sick bot's trip goal is recorded before that rule ends the trip
    triggers.push_back(new TriggerNode("leaving", {NextAction("leave danger", 15.0f)}));
    // NQ27: a grouped bot fills up its food and water at a vendor where the group stands, after a meal it needs
    triggers.push_back(new TriggerNode("provision vendor", {NextAction("buy provisions", 4.0f)}));
    // Decided when the strategies are built; a master joining or leaving rebuilds them (ResetStrategies)
    if (Upkeep::FoodCheat(botAI))
    {
        triggers.push_back(new TriggerNode("medium health", { NextAction("eat", 4.1f) }));
        triggers.push_back(new TriggerNode("high mana", { NextAction("drink", 4.2f) }));
    }
    else
    {
        // NQ31 (NQ.19): below the one threshold a hurt bot eats and drinks to full, its order waits (RestToFullAction)
        triggers.push_back(new TriggerNode("rest to full", {NextAction("rest to full", 4.2f)}));
    }
}
