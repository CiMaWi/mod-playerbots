/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellAuraEffects.h"

// The forms' auras by their shapeshift form, not by spell name: a name resolves through the spellbook, so it misses a
// form whose spell the bot no longer knows (Bear Form once Dire Bear Form is learned). Stances, shadowform, stealth and
// Tree of Life are the same aura type and stay
void PlayerbotAI::RemoveShapeshift()
{
    std::vector<uint32> spells;
    for (AuraEffect const* effect : bot->GetAuraEffectsByType(SPELL_AURA_MOD_SHAPESHIFT))
    {
        switch (effect->GetMiscValue())
        {
            case FORM_CAT:
            case FORM_TRAVEL:
            case FORM_AQUA:
            case FORM_BEAR:
            case FORM_DIREBEAR:
            case FORM_GHOSTWOLF:
            case FORM_FLIGHT_EPIC:
            case FORM_FLIGHT:
            case FORM_MOONKIN:
                spells.push_back(effect->GetId());
                break;
            default:
                break;
        }
    }
    // collected first: removing an aura changes the list walked
    for (uint32 const spell : spells)
        bot->RemoveAurasDueToSpell(spell);
}
