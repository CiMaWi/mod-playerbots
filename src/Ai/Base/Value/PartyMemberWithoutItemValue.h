/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTYMEMBERWITHOUTITEMVALUE_H
#define PLAYERBOTS_PARTYMEMBERWITHOUTITEMVALUE_H

#include <vector>

#include "NamedObjectContext.h"
#include "PartyMemberValue.h"
#include "UpkeepNeedRules.h"

class Item;
class Player;
class PlayerbotAI;
class Unit;

// A mage's conjured food and water for its group (needs and errands NQ28; the rules in UpkeepNeedRules.h)
namespace Handout
{
// The mage's conjured stacks of the kind (food or water, never the other)
std::vector<Item*> Stacks(PlayerbotAI* botAI, Planner::UpkeepStock kind);
// The bot member near the mage that is short of the kind and is served next, or null. Outside combat only
Player* Next(PlayerbotAI* botAI, Planner::UpkeepStock kind);
}  // namespace Handout

// Item use WI21f2: a warlock's healthstone for its group, by the same hand-over (the rule ItemUse::NextStone)
namespace Handout
{
// The warlock's healthstone (any rank: the bags hold one), or null
Item* Stone(PlayerbotAI* botAI);
// The bot member near the warlock that holds no stone and takes its one, or null. Outside combat only
Player* NextStone(PlayerbotAI* botAI);
}  // namespace Handout

class PartyMemberWithoutHealthstoneValue : public PartyMemberValue
{
public:
    PartyMemberWithoutHealthstoneValue(PlayerbotAI* botAI, std::string const name = "party member without healthstone")
        : PartyMemberValue(botAI, name)
    {
    }

protected:
    Unit* Calculate() override;
};

// Whom the mage hands a stack of the kind now: Handout::Next while it holds a stack to spare
class PartyMemberWithoutItemValue : public PartyMemberValue
{
public:
    PartyMemberWithoutItemValue(PlayerbotAI* botAI, std::string const name, Planner::UpkeepStock kind)
        : PartyMemberValue(botAI, name), kind(kind)
    {
    }

protected:
    Unit* Calculate() override;

    Planner::UpkeepStock const kind;
};

class PartyMemberWithoutFoodValue : public PartyMemberWithoutItemValue
{
public:
    PartyMemberWithoutFoodValue(PlayerbotAI* botAI, std::string const name = "party member without food")
        : PartyMemberWithoutItemValue(botAI, name, Planner::UpkeepStock::Food)
    {
    }
};

class PartyMemberWithoutWaterValue : public PartyMemberWithoutItemValue
{
public:
    PartyMemberWithoutWaterValue(PlayerbotAI* botAI, std::string const name = "party member without water")
        : PartyMemberWithoutItemValue(botAI, name, Planner::UpkeepStock::Water)
    {
    }
};

#endif
