/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PARTYMEMBERTODISPEL_H
#define PLAYERBOTS_PARTYMEMBERTODISPEL_H

#include <utility>
#include <vector>

#include "DispelRules.h"
#include "NamedObjectContext.h"
#include "PartyMemberValue.h"

class PlayerbotAI;
class Unit;

// The member a dispel of the qualifier's type goes to (combat-foundation CF18b, CF.277): the unit whose worst aura of
// the type ranks first by tier, then role, the master first within its role, then the walk; no unit another bot's
// press already covers (CF.281). Qualifier "<dispel type>" or "<dispel type> <spell>"
class PartyMemberToDispel : public PartyMemberValue, public Qualified
{
public:
    // A Free row of the bot's table (CF.280 (2)): what it frees and its spell
    struct FreeTool
    {
        uint64 frees = 0;
        Value<uint32>* spellId = nullptr;
    };

    PartyMemberToDispel(PlayerbotAI* botAI, std::string const name = "party member to dispel")
        : PartyMemberValue(botAI, name, 1000), Qualified()
    {
    }

    // At the natural cadence's interval while its faster check runs (the dispel trigger's target), else once a second;
    // anew in each check while the answer to an aura is due or a friend has a new one (ReactionKeys::LookAtAuras)
    Unit* Get() override;
    // The last pick's rank, its tier None without a pick (CF.278's yield reads it)
    DispelRules::Rank PickRank() const { return pickRank; }
    // The table's Free rows, handed in by a Party Dispel row when it resolves
    void SetFreeTools(std::vector<FreeTool> tools) { freeTools = std::move(tools); }

protected:
    Unit* Calculate() override;

private:
    uint64 ReadyFrees() const;

    DispelRules::Rank pickRank;
    std::vector<FreeTool> freeTools;
};

#endif
