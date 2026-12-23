/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GLYPHRULES_H
#define _PLAYERBOT_GLYPHRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "AuctionBuyList.h"

// Which glyphs a bot wants for its talent groups, and what one is worth (economy EC62a, EC.27).
//
// A group's list is its spec's (Playerbots.PremadeSpecGlyph), read as a ranking per type: with k open slots of a type
// the group wants the first k glyphs of that type it can use. The type is the glyph's own, not its place in the list.
// A slot whose glyph is wanted stays; the missing ones go into the empty slots first, then over the others. With
// nothing usable a slot stays empty. Pure and std only
namespace GlyphRules
{
constexpr std::size_t SLOT_COUNT = 6;  // MAX_GLYPH_SLOT_INDEX
// The level that opens a slot, by its index (Player::InitGlyphsForLevel)
constexpr std::array<std::uint32_t, SLOT_COUNT> SLOT_LEVELS = {15, 15, 50, 30, 70, 80};

// The share of a bot's playing time a glyph is worth [E]
constexpr double MAJOR_SHARE = 0.02;
constexpr double MINOR_SHARE = 0.005;

constexpr std::uint32_t AURA_DUMMY = 4;  // SPELL_AURA_DUMMY

// A spell's family and flags, or the spells a glyph changes
struct SpellMask
{
    std::uint32_t family{0};
    std::array<std::uint32_t, 3> flags{};

    [[nodiscard]] bool Any() const { return flags[0] || flags[1] || flags[2]; }
    [[nodiscard]] bool Shares(SpellMask const& other) const
    {
        return family == other.family &&
               ((flags[0] & other.flags[0]) || (flags[1] & other.flags[1]) || (flags[2] & other.flags[2]));
    }
};

struct AuraMask  // one effect of a glyph's aura
{
    std::uint32_t aura{0};
    std::array<std::uint32_t, 3> flags{};
};

// The spells a glyph names, as its aura's effects do. A dummy aura's mask is not read: the core's script decides what
// it changes, and many of these masks name some other spell (Glyph of Holy Light: a talent's at level 60). A mask that
// no spell of the class carries names a triggered spell or a pet's (Glyph of Windfury Weapon) and is no condition
// either. classSpells: every spell the class can learn, all talents included
inline SpellMask ChangesOf(std::uint32_t family, std::span<AuraMask const> effects,
                           std::span<SpellMask const> classSpells)
{
    SpellMask changes{family, {}};
    for (AuraMask const& effect : effects)
        if (effect.aura != AURA_DUMMY)
            for (std::size_t word = 0; word < changes.flags.size(); ++word)
                changes.flags[word] |= effect.flags[word];
    if (std::none_of(classSpells.begin(), classSpells.end(),
                     [&changes](SpellMask const& spell) { return changes.Shares(spell); }))
        changes.flags = {};
    return changes;
}

struct Glyph
{
    std::uint32_t item{0};
    std::uint32_t glyph{0};  // GlyphProperties id, what a slot holds
    bool minor{false};       // GlyphPropertiesEntry::TypeFlags
    std::uint32_t requiredLevel{0};
    std::uint32_t classMask{0};
    SpellMask changes;  // ChangesOf
};

struct Slot
{
    bool minor{false};       // GlyphSlotEntry::TypeFlags
    std::uint32_t glyph{0};  // GlyphProperties id; 0: empty
};
using Slots = std::array<Slot, SLOT_COUNT>;

struct Group
{
    std::span<Glyph const> list;  // the spec's glyphs, in the conf's order
    Slots slots{};
    std::span<SpellMask const> spells;  // of the spells the bot has in this group
};

struct Bot
{
    std::uint32_t level{0};
    std::uint32_t classBit{0};
};

inline bool Usable(Glyph const& glyph, Group const& group, Bot const& bot)
{
    return bot.level >= glyph.requiredLevel && (glyph.classMask & bot.classBit) &&
           (!glyph.changes.Any() ||
            std::any_of(group.spells.begin(), group.spells.end(),
                        [&glyph](SpellMask const& spell) { return glyph.changes.Shares(spell); }));
}

inline bool IsOpen(std::size_t slot, std::uint32_t level) { return level >= SLOT_LEVELS[slot]; }

// The group's glyphs of one type, at most one per open slot, each glyph once
inline std::vector<Glyph> Wanted(Group const& group, Bot const& bot, bool minor)
{
    std::size_t open = 0;
    for (std::size_t slot = 0; slot < SLOT_COUNT; ++slot)
        open += IsOpen(slot, bot.level) && group.slots[slot].minor == minor ? 1 : 0;
    std::vector<Glyph> wanted;
    for (Glyph const& glyph : group.list)
        if (wanted.size() < open && glyph.minor == minor && Usable(glyph, group, bot) &&
            std::none_of(wanted.begin(), wanted.end(),
                         [&glyph](Glyph const& known) { return known.glyph == glyph.glyph; }))
            wanted.push_back(glyph);
    return wanted;
}

struct Place
{
    std::uint8_t slot{0};
    Glyph glyph;
};

// The wanted glyphs that are in no slot and where each goes, major before minor
inline std::vector<Place> Missing(Group const& group, Bot const& bot)
{
    std::vector<Place> places;
    for (bool const minor : {false, true})
    {
        std::vector<Glyph> missing = Wanted(group, bot, minor);
        std::vector<std::uint8_t> empty;
        std::vector<std::uint8_t> others;
        for (std::uint8_t slot = 0; slot < SLOT_COUNT; ++slot)
        {
            if (!IsOpen(slot, bot.level) || group.slots[slot].minor != minor)
                continue;
            std::uint32_t const in = group.slots[slot].glyph;
            if (std::erase_if(missing, [in](Glyph const& glyph) { return glyph.glyph == in; }))
                continue;
            (in ? others : empty).push_back(slot);
        }
        empty.insert(empty.end(), others.begin(), others.end());
        for (std::size_t at = 0; at < missing.size(); ++at)
            places.push_back({empty[at], missing[at]});
    }
    return places;
}

// Whether a glyph's cast on the slot changes it. The game's check asks neither: a cast on a closed slot or on one of
// the other type spends the glyph for nothing (Spell::EffectApplyGlyph)
constexpr bool Takes(std::size_t slot, bool slotMinor, bool glyphMinor, std::uint32_t level)
{
    return slot < SLOT_COUNT && IsOpen(slot, level) && slotMinor == glyphMinor;
}

// What a glyph in the bags is for: the group in use has a slot for it, the other group has (it waits for the swap), or
// neither (stock for the house)
enum class HeldFor : std::uint8_t
{
    Slot,
    OtherGroup,
    Stock
};

struct HeldAnswer
{
    HeldFor use{HeldFor::Stock};
    std::uint8_t slot{0};  // HeldFor::Slot: where it goes

    [[nodiscard]] bool operator==(HeldAnswer const&) const = default;
};

// missing: per group what Missing found, which may be older than inSlots, what the active group's slots hold now
inline HeldAnswer AnswerFor(std::uint32_t item, std::span<std::vector<Place> const> missing, std::size_t active,
                            std::array<std::uint32_t, SLOT_COUNT> const& inSlots)
{
    HeldAnswer answer;
    for (std::size_t group = 0; group < missing.size(); ++group)
        for (Place const& place : missing[group])
        {
            if (place.glyph.item != item)
                continue;
            if (group != active)
                answer.use = HeldFor::OtherGroup;
            else if (std::find(inSlots.begin(), inSlots.end(), place.glyph.glyph) == inSlots.end())
                return {HeldFor::Slot, place.slot};
        }
    return answer;
}

// Copper at the neutral exchange: a share of the playing time over the horizon the level band gives a bag
// (WorldTravel::SlotBand::BagHorizonHours) at the bot's rate (WorldTravel::CurrentRates)
inline std::uint32_t WorthCopper(bool minor, float earnCopperPerMinute, std::uint32_t horizonHours)
{
    if (!std::isfinite(earnCopperPerMinute) || earnCopperPerMinute <= 0.0f)
        return 0;
    constexpr double MINUTES = 60.0;
    constexpr double LIMIT = 1000000000.0;
    double const worth =
        static_cast<double>(earnCopperPerMinute) * MINUTES * horizonHours * (minor ? MINOR_SHARE : MAJOR_SHARE);
    return static_cast<std::uint32_t>(std::lround(std::min(worth, LIMIT)));
}

struct Want
{
    std::uint8_t group{0};
    std::uint8_t slot{0};
    std::uint32_t item{0};
    std::uint32_t glyph{0};
    bool minor{false};
    std::uint32_t worthCopper{0};

    [[nodiscard]] bool operator==(Want const&) const = default;
};

// A glyph is listed one unit a lot (economy EC62c): a slot takes one, and no buyer pays for a second
constexpr std::uint32_t LOT_UNITS = 1;

// A glyph line's use slot, which its buy rows name: the group and the type, past item use's slots (DemandSlot)
constexpr std::uint8_t BUY_SLOTS = 32;
constexpr std::uint8_t BuySlot(std::uint8_t group, bool minor)
{
    return static_cast<std::uint8_t>(BUY_SLOTS + 2 * group + (minor ? 1 : 0));
}

// Missing's places without the glyphs that are in a slot of the group now
inline void DropFilled(std::vector<Place>& places, std::array<std::uint32_t, SLOT_COUNT> const& inSlots)
{
    std::erase_if(places, [&inSlots](Place const& place)
                  { return std::find(inSlots.begin(), inSlots.end(), place.glyph.glyph) != inSlots.end(); });
}

// What the bot would buy now, one unit each. missing: per group what Missing found, the main group first; only the
// first with something to buy wants. Not bought: a glyph the bot carries (held: units outside the slots; the main group
// takes them first), and one worth less than its reference value or without one (referenceOf 0): it would wait in vain
template <typename HeldOf, typename ReferenceOf>
std::vector<Want> WantsOf(std::span<std::vector<Place> const> missing, float earnCopperPerMinute,
                          std::uint32_t horizonHours, HeldOf const& heldOf, ReferenceOf const& referenceOf)
{
    std::unordered_map<std::uint32_t, std::uint32_t> taken;  // carried units, by item
    std::vector<Want> wants;
    for (std::size_t group = 0; group < missing.size() && wants.empty(); ++group)
        for (Place const& place : missing[group])
        {
            Glyph const& glyph = place.glyph;
            std::uint32_t& used = taken[glyph.item];
            if (used < heldOf(glyph.item))
            {
                ++used;
                continue;
            }
            std::uint32_t const worth = WorthCopper(glyph.minor, earnCopperPerMinute, horizonHours);
            std::uint32_t const reference = referenceOf(glyph.item);
            if (reference && worth >= reference)
                wants.push_back(
                    {static_cast<std::uint8_t>(group), place.slot, glyph.item, glyph.glyph, glyph.minor, worth});
        }
    return wants;
}

// WantsOf over the groups themselves: the main group, then the PvP group if there is one
template <typename HeldOf, typename ReferenceOf>
std::vector<Want> Wants(std::span<Group const> groups, Bot const& bot, float earnCopperPerMinute,
                        std::uint32_t horizonHours, HeldOf const& heldOf, ReferenceOf const& referenceOf)
{
    std::vector<std::vector<Place>> missing;
    for (Group const& group : groups)
        missing.push_back(Missing(group, bot));
    return WantsOf(missing, earnCopperPerMinute, horizonHours, heldOf, referenceOf);
}

// No vendor sells a glyph
inline AuctionRules::BuyLine LineOf(Want const& want, std::uint32_t payoutCopper, AuctionRules::CopperWeight weight)
{
    AuctionRules::BuyLine line = AuctionRules::UseLine(want.item, 1, want.worthCopper, 0, payoutCopper, weight);
    line.owner = AuctionRules::LineOwner::Glyph;
    line.useSlot = BuySlot(want.group, want.minor);
    return line;
}
}  // namespace GlyphRules

#endif
