/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PALADINHELPER_H
#define PLAYERBOTS_PALADINHELPER_H

#include "Player.h"
#include "Unit.h"
#include <initializer_list>

namespace ai::paladin
{
// The first ranks: a check asks for the whole chain
static constexpr uint32 SPELL_HAND_OF_PROTECTION = 1022;
static constexpr uint32 SPELL_HAND_OF_SALVATION = 1038;
static constexpr uint32 SPELL_HAND_OF_FREEDOM = 1044;
static constexpr uint32 SPELL_HAND_OF_SACRIFICE = 6940;

static constexpr uint32 SPELL_FORBEARANCE = 25771;
static constexpr uint32 SPELL_AVENGING_WRATH_MARKER = 61987;
static constexpr uint32 SPELL_IMMUNE_SHIELD_MARKER = 61988;

static constexpr uint32 HOLY_SHIELD_REFRESH_MS = 2000;
static constexpr float HOLY_WRATH_RADIUS = 10.0f;

// The core's spell scripts refuse Divine Shield and Divine Protection on a paladin with Forbearance or the Avenging
// Wrath marker, Lay on Hands on itself also with the shield marker. The cast gate's test cast loads no script, so it
// passes them: a reaction then broke the bot's own heal for a cast that failed, again on every tick
inline bool ShieldRefused(Unit const* bot)
{
    return bot->HasAura(SPELL_FORBEARANCE) || bot->HasAura(SPELL_AVENGING_WRATH_MARKER);
}

inline bool OwnLayOnHandsRefused(Unit const* bot)
{
    return ShieldRefused(bot) || bot->HasAura(SPELL_IMMUNE_SHIELD_MARKER);
}

// A target holds one Hand of a paladin: the next one ends it, also an immunity
inline bool HasHandFromCaster(Unit* target, Unit* caster, std::initializer_list<uint32> spellIds)
{
    if (!target || !caster)
        return false;

    for (uint32 spellId : spellIds)
    {
        if (target->GetAuraOfRankedSpell(spellId, caster->GetGUID()))
            return true;
    }

    return false;
}

inline bool HasAnyPaladinHandFromCaster(Unit* target, Unit* caster)
{
    return HasHandFromCaster(target, caster,
        { SPELL_HAND_OF_PROTECTION, SPELL_HAND_OF_SALVATION, SPELL_HAND_OF_FREEDOM, SPELL_HAND_OF_SACRIFICE });
}
}

#endif
