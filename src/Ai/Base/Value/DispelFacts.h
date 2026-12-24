/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DISPELFACTS_H
#define PLAYERBOTS_DISPELFACTS_H

#include "Define.h"
#include "DispelRules.h"

class Aura;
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

// Whether the lowest tier counts for the bot now: above the medium mana line (KC.265)
bool RestAllowed(Player* bot);

// Whether a pick of the tier is due now (KC.266); asks the healer's patient only for a Rest pick
bool Due(PlayerbotAI* botAI, DispelRules::Tier tier);

// The worst counted tier of the unit's auras of the type; None for none. What is dispellable at all is
// HasAuraToDispel's: not passive or removed, the duration floor, canDispel's type and names. readyFrees: the mechanics
// the bot's ready Free rows free (CF.280 (2), read only for the bot itself). spell: the dispel the bot would cast; None
// too when it would hardly take a player's effect that matters (DispelRules::Odds). nullptr: the odds are not asked
DispelRules::Tier WorstTier(PlayerbotAI* botAI, Unit* unit, uint32 dispelType, SpellInfo const* spell,
                            uint64 readyFrees = 0);

// The aura of the worst counted tier among the types of the mask (bits of DispelType), the one longest on the unit
// among equals; nullptr for none
Aura const* WorstAura(PlayerbotAI* botAI, Unit* unit, uint32 dispelMask);

// The bot casts a spell on the unit: a dispel's effects there are noted before the cast (See) and kept once it has gone
// out (Remember)
struct Seen
{
    std::array<uint32, 8> spells{};
    uint8 count = 0;
    bool dispels = false;
    uint32 mark = 0;  // the spell, when it only marks an enemy player
};
Seen See(PlayerbotAI* botAI, SpellInfo const* spell, Unit* unit);
void Remember(PlayerbotAI* botAI, Seen const& seen, Unit* unit);

// The spell only marks an enemy player, and the bot set it too short a while ago. Asked when it is not on the player
bool MarkWaits(PlayerbotAI* botAI, uint32 spellId, Unit* unit);
}  // namespace DispelFacts

#endif
