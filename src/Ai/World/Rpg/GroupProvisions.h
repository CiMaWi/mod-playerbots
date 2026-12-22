/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPPROVISIONS_H
#define _PLAYERBOT_GROUPPROVISIONS_H

#include <utility>

#include "Action.h"
#include "ObjectGuid.h"
#include "Trigger.h"

class Player;
class PlayerbotAI;

// Food and water in a group (needs and errands NQ27, §3.5, NQ.8): a grouped bot wants two full stacks of each kind its
// class uses (UpkeepNeeds::WantedProvision) and fills up at a vendor where the group stands, never on a trip of its own
// (NQ.15)
namespace Provisions
{
// In a group with another member (the buff picker's AheadOf rule)
bool Grouped(Player const* bot);
// Half of the grouped amount of food and of water or more: a dungeon party's set-out (the members' stop at the
// vendor and the wait for them) and a conjured table's use ask it
bool Provisioned(Player* bot);
// The level-usable food and water in the bags
std::pair<uint32, uint32> Held(Player* bot);
}  // namespace Provisions

// A grouped bot outside combat within reach of a vendor it has not met in this visit; a vendor out of reach is
// forgotten. Checked every few seconds; a mage never (it conjures)
class ProvisionVendorTrigger : public Trigger
{
public:
    ProvisionVendorTrigger(PlayerbotAI* botAI);

    bool IsActive() override;
    // Called by the action: only a purchase that ran uses a vendor up. A queued one that a higher action (a cast)
    // let expire is raised again at the next check, so a member that stands at its vendor is not left without food
    void Dealt(GuidVector const& vendors) { _visited = vendors; }

private:
    GuidVector _visited;  // dealt with and still in reach
};

// The purchase at the vendors in reach (UpkeepNeeds::PlanProvisions): the food and water the bot is short of, nothing
// else
class BuyProvisionsAction : public Action
{
public:
    BuyProvisionsAction(PlayerbotAI* botAI) : Action(botAI, "buy provisions") {}

    bool Execute(Event event) override;
};

#endif
