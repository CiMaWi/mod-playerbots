/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DISPELFACTS_H
#define PLAYERBOTS_DISPELFACTS_H

#include "Define.h"
#include "DispelRules.h"

class Player;
class PlayerbotAI;
class SpellInfo;
class Unit;

// DispelRules' facts read from the game (combat-foundation CF18b, CF.282 (2)): one walk of a unit's visible auras for
// one dispel type. HasAuraToDispel stays for its other callers
namespace DispelFacts
{
// The unit as the bot sees it: a friend by the core's dispel test (a charmed unit as the friend it was), the bot
// itself, the disease block (CF.277 (3))
DispelRules::UnitFacts UnitOf(Player* bot, Unit* unit);

// Whether the lowest tier counts for the bot now (CF.283 (2))
bool RestAllowed(Player* bot);

// The worst counted tier of the unit's auras of the type; None for none. What is dispellable at all is
// HasAuraToDispel's: not passive or removed, the duration floor, canDispel's type and names. readyFrees: the mechanics
// the bot's ready Free rows free (CF.280 (2), read only for the bot itself)
DispelRules::Tier WorstTier(PlayerbotAI* botAI, Unit* unit, uint32 dispelType, uint64 readyFrees = 0);

// The bot casts a spell on the unit: a dispel's effects there are noted before the cast (See) and kept once it has gone
// out (Remember)
struct Seen
{
    std::array<uint32, 8> spells{};
    uint8 count = 0;
    bool dispels = false;
    uint32 set = 0;  // the spell, when it sets a mark or damage over time on an enemy player
    DispelRules::Set kind = DispelRules::Set::Other;
};
Seen See(PlayerbotAI* botAI, SpellInfo const* spell, Unit* unit);
void Remember(PlayerbotAI* botAI, Seen const& seen, Unit* unit);

// The bot set this on an enemy player too short a while ago to set it again. Asked when it is not on the player
bool SetWaits(PlayerbotAI* botAI, uint32 spellId, Unit* unit);
}  // namespace DispelFacts

#endif
