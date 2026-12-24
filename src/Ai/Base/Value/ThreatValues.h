/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_THREATVALUES_H
#define PLAYERBOTS_THREATVALUES_H

#include "NamedObjectContext.h"
#include "Value.h"

class PlayerbotAI;
class Player;
class Unit;

// CF.231: a group member who can take an enemy from the bot: not the bot, a tank (IsTank), alive, in the world on the
// bot's map, in combat. ThreatValue and the threat hold (ThreatMultiplier) ask it
bool ThreatAbleTank(Player* bot, Player* member);
// The enemy runs from the fight, in fear or to fetch help: its threat share reads 0 (ThreatRules::Percent)
bool ThreatFleeing(Unit* enemy);
// The same without fear (ThreatRules::RunsByItself): the enemy to stop
bool RunsByItself(Unit* enemy);

// CF.307 (2): a group member for which ThreatAbleTank holds, at most once a second (the pet's taunt and Intimidation)
class AbleTankValue : public BoolCalculatedValue
{
public:
    AbleTankValue(PlayerbotAI* botAI) : BoolCalculatedValue(botAI, "able tank", 1 * IN_MILLISECONDS) {}

    bool Calculate() override;
};

class ThreatValue : public Uint8CalculatedValue, public Qualified
{
public:
    ThreatValue(PlayerbotAI* botAI, std::string const name = "threat") : Uint8CalculatedValue(botAI, name) {}

    uint8 Calculate() override;

protected:
    uint8 Calculate(Unit* target);
};

class NeglectThreatResetValue : public ManualSetValue<bool>
{
public:
    NeglectThreatResetValue(PlayerbotAI* botAI, bool defaultValue = false, std::string name = "neglect threat")
        : ManualSetValue<bool>(botAI, defaultValue, name)
    {
    }
    virtual bool Get()
    {
        bool ret = value;
        Reset();
        return ret;
    }
};

#endif
