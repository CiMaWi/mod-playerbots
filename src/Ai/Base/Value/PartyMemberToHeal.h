/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTYMEMBERTOHEAL_H
#define PLAYERBOTS_PARTYMEMBERTOHEAL_H

#include "HealRules.h"
#include "PartyMemberValue.h"

class Pet;
class PlayerbotAI;
class Spell;
class Unit;

// The patient (combat-foundation CF18a, CF.266 to CF.270): the least member under HealRules' order, of predicted
// health (the heals under way the bot sees), time to live and distance, within the bounds of Check
class PartyMemberToHeal : public PartyMemberValue
{
public:
    PartyMemberToHeal(PlayerbotAI* botAI, std::string const name = "party member to heal")
        : PartyMemberValue(botAI, name)
    {
    }

    // The last pick's facts (CF.270): read after the value's Get
    HealRules::Patient const& Facts() const { return _facts; }

    // CF.269: the bot's own single-target heal in preparation at the target is not needed (HealRules::StopHeal)
    static bool HealNotNeeded(PlayerbotAI* botAI, Spell const* cast, Unit* target);

protected:
    Unit* Calculate() override;
    bool Check(Unit* player) override;

private:
    HealRules::Patient _facts;
};

class PartyMemberToProtect : public PartyMemberValue
{
public:
    PartyMemberToProtect(PlayerbotAI* botAI, std::string const name = "party member to protect")
        : PartyMemberValue(botAI, name)
    {
    }

protected:
    Unit* Calculate() override;
};

class HealerLowMana : public PartyMemberValue
{
public:
    HealerLowMana(PlayerbotAI* botAI) : PartyMemberValue(botAI, "healer low mana") {}

protected:
    Unit* Calculate() override;
};

#endif
