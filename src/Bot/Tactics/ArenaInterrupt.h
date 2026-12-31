/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENAINTERRUPT_H
#define _PLAYERBOT_ARENAINTERRUPT_H

#include <algorithm>
#include <array>

#include "Define.h"

class PlayerbotAI;
class Unit;

// What a player sees of a cast (DT.12), as plain facts: ArenaInterruptSpells.h reads them from the spell's effects.
// Whom a bot interrupts, and that one bot does it, is GroupClaims' (Rank, Pick).

namespace ArenaInterrupt
{
enum class Kind : uint8
{
    Heal,
    Cc,
    Damage,
    Other,
    Count
};

constexpr uint32 KIND_COUNT = static_cast<uint32>(Kind::Count);

inline char const* KindName(Kind kind)
{
    switch (kind)
    {
        case Kind::Heal:
            return "heal";
        case Kind::Cc:
            return "cc";
        case Kind::Damage:
            return "damage";
        default:
            return "other";
    }
}

// What a player sees of the cast's spell (ArenaInterruptSpells.h reads it from the spell's effects)
struct SpellFacts
{
    bool Heals = false;     // a heal, a heal over time or an absorb
    bool Controls = false;  // a loss-of-control aura (a CC DR group: polymorph, fear, cyclone, root, ...)
    bool Damages = false;   // direct or periodic damage
};

// A CC beats a heal (a damaging CC is a CC); everything else is not worth judging
inline Kind Classify(SpellFacts const& facts)
{
    if (facts.Controls)
        return Kind::Cc;

    if (facts.Heals)
        return Kind::Heal;

    return facts.Damages ? Kind::Damage : Kind::Other;
}

// A heal interrupted at or after this share of the bar counts as late (tactics.intLate)
constexpr uint32 LATE_SHARE_PCT = 50;
}  // namespace ArenaInterrupt

// The enemies seen healing (raw guids): one heal seen keeps the enemy a healer, whatever it casts next; at the cap the
// oldest entry makes room
struct HealersSeen
{
    std::array<uint64, 8> Guids{};
    uint8 Count = 0;
    uint8 Next = 0;  // at the cap: the oldest entry, replaced next

    bool Has(uint64 guid) const
    {
        return guid != 0 && std::find(Guids.begin(), Guids.begin() + Count, guid) != Guids.begin() + Count;
    }

    void Add(uint64 guid)
    {
        if (guid == 0 || Has(guid))
            return;

        if (Count < Guids.size())
        {
            Guids[Count++] = guid;
            return;
        }

        Guids[Next] = guid;
        Next = static_cast<uint8>((Next + 1) % Guids.size());
    }
};

// An enemy the bot has seen heal: a heal bar now, or one of its last two casts begun was a heal (DT.12). The
// picture knows a heal only when it is through, so it cannot tell a healer that is always interrupted
bool SeenHealing(PlayerbotAI* botAI, Unit* unit);

#endif
