/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BUFFEND_H
#define _PLAYERBOT_BUFFEND_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// Economy 3 EF4: what the bot's last buff of an item ended by, for the picker's next use row of that item and for its
// rule (EF.5): a buff that a companion's aura took is not used again while that companion is in the group. The bot
// remembers its last few long buffs from items; the game's aura hooks tell how each ended. Std only, no clock: the
// caller gives the time. The bot's map thread only
namespace ItemUse
{
enum class BuffEnd : std::uint8_t
{
    On,         // nothing took it: it runs, or ran into its last minutes
    NeverOn,    // the use went through and left no aura
    Replaced,   // another aura that excludes it came in its place
    Removed,    // the game took it with no such aura at that moment
    Cancelled,  // the bot's own doing
    Enemy,      // an enemy's dispel or steal
    Expired,
    Death,
    Count
};

constexpr std::array<std::string_view, static_cast<std::size_t>(BuffEnd::Count)> BUFF_END_WORDS = {
    "last_on",        "last_never_on", "last_replaced", "last_removed",
    "last_cancelled", "last_enemy",    "last_expired",  "last_death"};

constexpr std::string_view BuffEndWord(BuffEnd end)
{
    std::size_t const index = static_cast<std::size_t>(end);
    return index < BUFF_END_WORDS.size() ? BUFF_END_WORDS[index] : BUFF_END_WORDS[0];
}

// The game's AuraRemoveMode (1 default, 2 cancel, 3 enemy spell, 4 expire, 5 death)
constexpr BuffEnd BuffEndOf(std::uint32_t removeMode)
{
    constexpr std::array<BuffEnd, 6> ENDS = {BuffEnd::Removed, BuffEnd::Removed, BuffEnd::Cancelled,
                                             BuffEnd::Enemy,   BuffEnd::Expired, BuffEnd::Death};
    return removeMode < ENDS.size() ? ENDS[removeMode] : BuffEnd::Removed;
}

struct LastBuff
{
    std::uint32_t entry{0};
    std::uint32_t spellId{0};
    std::uint32_t usedMs{0};
    std::uint32_t endMs{0};
    std::uint32_t bySpell{0};  // Replaced: the aura that came
    bool byOther{false};       // Replaced: another unit cast it (a companion, a totem)
    std::uint64_t owner{0};    // Replaced by another unit: the player behind it (a totem's owner), 0: none, or he left
    BuffEnd end{BuffEnd::On};
};

class BuffEnds
{
public:
    // The game takes the old aura first and puts the new one on in the same call
    static constexpr std::uint32_t REPLACE_MS = 100;

    void Used(std::uint32_t entry, std::uint32_t spellId, std::uint32_t nowMs, bool landed)
    {
        LastBuff* place = Of(entry);
        if (!place)
        {
            place = &_last[_next];
            _next = static_cast<std::uint8_t>((_next + 1) % _last.size());
        }
        *place = {entry, spellId, nowMs, landed ? 0 : nowMs, 0, false, 0, landed ? BuffEnd::On : BuffEnd::NeverOn};
    }

    void Gone(std::uint32_t spellId, std::uint32_t removeMode, std::uint32_t nowMs)
    {
        for (LastBuff& buff : _last)
            if (buff.entry && buff.spellId == spellId && buff.end == BuffEnd::On)
            {
                buff.end = BuffEndOf(removeMode);
                buff.endMs = nowMs;
                _open = _open || buff.end == BuffEnd::Removed;
            }
    }

    // An aura came on the bot: excludes(lost spell) says whether the two cannot be on it together, ownerOf() the player
    // behind another unit's aura. Costs one test of a flag unless a remembered buff has just gone
    template <typename Excludes, typename OwnerOf>
    void Came(std::uint32_t spellId, bool byOther, std::uint32_t nowMs, Excludes const& excludes,
              OwnerOf const& ownerOf)
    {
        if (!_open)
            return;

        _open = false;
        for (LastBuff& buff : _last)
        {
            if (!buff.entry || buff.end != BuffEnd::Removed || nowMs - buff.endMs > REPLACE_MS)
                continue;
            if (!excludes(buff.spellId))
            {
                _open = true;
                continue;
            }
            buff.end = BuffEnd::Replaced;
            buff.bySpell = spellId;
            buff.byOther = byOther;
            buff.owner = byOther ? ownerOf() : 0;
        }
    }

    // The companions' auras that took a buff of the bot, while their casters are in its group: inGroup(owner). Who is
    // not in it is forgotten, so a caster who comes back starts anew
    template <typename InGroup>
    std::vector<std::uint32_t> CompanionSpells(InGroup const& inGroup)
    {
        std::vector<std::uint32_t> spells;
        for (LastBuff& buff : _last)
        {
            if (!buff.owner)
                continue;
            if (inGroup(buff.owner))
                spells.push_back(buff.bySpell);
            else
                buff.owner = 0;
        }
        return spells;
    }

    LastBuff const* Find(std::uint32_t entry) const
    {
        auto const it =
            std::find_if(_last.begin(), _last.end(), [entry](LastBuff const& buff) { return buff.entry == entry; });
        return entry && it != _last.end() ? &*it : nullptr;
    }

private:
    LastBuff* Of(std::uint32_t entry) { return const_cast<LastBuff*>(Find(entry)); }

    std::array<LastBuff, 6> _last{};
    std::uint8_t _next{0};
    bool _open{false};  // a remembered buff was removed and no aura has explained it yet
};
}  // namespace ItemUse

#endif
