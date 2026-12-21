/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_GIVEITEMACTION_H
#define PLAYERBOTS_GIVEITEMACTION_H

#include "InventoryAction.h"
#include "UpkeepNeedRules.h"

class PlayerbotAI;

// A mage hands a bot member a conjured stack (needs and errands NQ28): the fullest one it can use, never the mage's
// last
class GiveItemAction : public InventoryAction
{
public:
    GiveItemAction(PlayerbotAI* botAI, std::string const name, Planner::UpkeepStock kind)
        : InventoryAction(botAI, name), kind(kind)
    {
    }

    bool Execute(Event event) override;
    bool isUseful() override;

protected:
    Planner::UpkeepStock const kind;
};

class GiveFoodAction : public GiveItemAction
{
public:
    GiveFoodAction(PlayerbotAI* botAI) : GiveItemAction(botAI, "give food", Planner::UpkeepStock::Food) {}

    Unit* GetTarget() override;
};

class GiveWaterAction : public GiveItemAction
{
public:
    GiveWaterAction(PlayerbotAI* botAI) : GiveItemAction(botAI, "give water", Planner::UpkeepStock::Water) {}

    Unit* GetTarget() override;
};

// Item use WI21f2: a warlock hands its healthstone to a bot member without one (the bags hold one stone)
class GiveHealthstoneAction : public InventoryAction
{
public:
    GiveHealthstoneAction(PlayerbotAI* botAI) : InventoryAction(botAI, "give healthstone") {}

    bool Execute(Event event) override;
    bool isUseful() override;
    Unit* GetTarget() override;
};

#endif
