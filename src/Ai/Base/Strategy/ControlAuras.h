/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CONTROLAURAS_H
#define PLAYERBOTS_CONTROLAURAS_H

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

#include "ArenaCc.h"
#include "Player.h"
#include "SpellAuraDefines.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Unit.h"

// What the control, trinket and dispel files read of the control auras on a unit

// The spell is a cyclone (its diminishing group)
inline bool CcFromCyclone(uint32 spellId)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    return info && GetDiminishingReturnsGroupForSpell(info, false) == DIMINISHING_CYCLONE;
}

// G5a: the spells of a CC break (the PvP trinkets, every man for himself, will of the forsaken: a self-cast mechanic
// immunity; escape artist: a script)
constexpr uint32 SPELL_PVP_TRINKET = 42292;
constexpr uint32 SPELL_PVP_TRINKET_OTHER = 65547;
constexpr uint32 SPELL_EVERY_MAN = 59752;
constexpr uint32 SPELL_FORSAKEN = 7744;
constexpr uint32 SPELL_ESCAPE_ARTIST = 20589;

constexpr bool CcTrinketUseSpell(uint32 spellId)
{
    return spellId == SPELL_PVP_TRINKET || spellId == SPELL_PVP_TRINKET_OTHER || spellId == SPELL_EVERY_MAN ||
           spellId == SPELL_FORSAKEN;
}

// The CC aura types read on a unit and their CcKindOfAura bits
inline constexpr std::array<std::pair<AuraType, uint32>, 9> CcAuraTypes = {
    {{SPELL_AURA_MOD_STUN, CC_AURA_STUN},
     {SPELL_AURA_MOD_FEAR, CC_AURA_FEAR},
     {SPELL_AURA_MOD_CONFUSE, CC_AURA_CONFUSE},
     {SPELL_AURA_MOD_CHARM, CC_AURA_CHARM},
     {SPELL_AURA_AOE_CHARM, CC_AURA_CHARM},
     {SPELL_AURA_MOD_ROOT, CC_AURA_ROOT},
     {SPELL_AURA_MOD_DECREASE_SPEED, CC_AURA_SNARE},
     {SPELL_AURA_MOD_SILENCE, CC_AURA_SILENCE},
     {SPELL_AURA_MOD_PACIFY_SILENCE, CC_AURA_SILENCE}}};

// A harmful CC aura on a unit as CcKindOfAura reads it
struct CcAuraSeen
{
    Aura const* Base = nullptr;
    CcKind Kind = CcKind::Root;
    uint64 Mechanics = 0;
    uint32 LeftMs = 0;
    uint32 AgeMs = 0;
};

inline uint32 CcAuraBits(SpellInfo const* info)
{
    uint32 bits = CcFromCyclone(info->Id) ? CC_AURA_CYCLONE : 0;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        if (!info->Effects[i].IsAura())
            continue;

        for (auto const& entry : CcAuraTypes)
        {
            if (info->Effects[i].ApplyAuraName == entry.first)
                bits |= entry.second;
        }
    }

    return bits;
}

// The unit's harmful CC auras, read by aura type (no walk over all its auras); an aura with two CC effects comes twice
template <typename Fn>
void CcForEachCcAura(Unit const* unit, Fn const& fn)
{
    for (auto const& entry : CcAuraTypes)
    {
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(entry.first))
        {
            Aura const* const aura = effect->GetBase();
            SpellInfo const* const info = aura->GetSpellInfo();
            if (info->IsPositive())
                continue;

            CcAuraSeen seen;
            seen.Base = aura;
            seen.Mechanics = info->GetAllEffectsMechanicMask();
            if (!CcKindOfAura(seen.Mechanics, CcAuraBits(info), seen.Kind))
                continue;

            int32 const leftMs = aura->GetDuration();
            seen.LeftMs = leftMs < 0 ? std::numeric_limits<uint32>::max() : static_cast<uint32>(leftMs);
            seen.AgeMs = static_cast<uint32>(std::max<int32>(aura->GetMaxDuration() - std::max<int32>(leftMs, 0), 0));
            fn(seen);
        }
    }
}

// The bot's worst CC: a loss of control before the rest, then the most time left
inline bool CcWorstOnSelf(Player* bot, CcAuraSeen& worst)
{
    bool found = false;
    CcForEachCcAura(bot,
                    [&](CcAuraSeen const& seen)
                    {
                        bool const loses = CcKindLosesControl(seen.Kind);
                        bool const worstLoses = found && CcKindLosesControl(worst.Kind);
                        if (!found || (loses && !worstLoses) || (loses == worstLoses && seen.LeftMs > worst.LeftMs))
                        {
                            worst = seen;
                            found = true;
                        }
                    });
    return found;
}

#endif
