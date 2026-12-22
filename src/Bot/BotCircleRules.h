/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTCIRCLERULES_H
#define PLAYERBOTS_BOTCIRCLERULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "PopulationStream.h"

// Who knew whom before they set out (living-conversation LC20d; LC.74, LC.75): a circle is two or three bots of one
// kind, tied once, when a bot joins the server. Game-free: the draw for a newcomer and the end of a circle, searched
// by tests/bot-circle-selftest.cpp. The draw depends only on its input, not on the order of the lists.
namespace CircleRules
{
enum class Kind : uint8_t  // stored as a number: append only
{
    Siblings,
    Cousins,
    Couple,
    Friends,
    Rivals
};

struct KindRow
{
    Kind Of;
    char const* Word;
    uint32_t Weight;   // tuning value: its share of the new circles, against the other kinds that have a partner
    bool OneRace;      // else the home land is enough (dwarf and gnome, orc and troll)
    bool ManAndWoman;  // one of each, so never three
};

constexpr std::array<KindRow, 5> KINDS = {{{Kind::Siblings, "siblings", 30, true, false},
                                           {Kind::Cousins, "cousins", 20, true, false},
                                           {Kind::Couple, "couple", 10, true, true},
                                           {Kind::Friends, "friends", 30, false, false},
                                           {Kind::Rivals, "rivals", 10, false, false}}};

// Tuning values. A new circle ties two bots at once and some get a third, so about one bot in three is in a circle.
constexpr uint32_t NEW_CIRCLE_PERCENT = 15;  // of the joins that find no open circle
constexpr uint32_t THIRD_PERCENT = 25;       // of the circles that may have three
constexpr uint32_t LEVEL_RANGE = 10;         // the most levels apart when tied; later they may drift apart
constexpr std::size_t MAX_MEMBERS = 3;

inline KindRow const& RowOf(Kind kind) { return KINDS[static_cast<std::size_t>(kind)]; }
inline char const* KindWord(Kind kind) { return RowOf(kind).Word; }

inline std::optional<Kind> KindOf(std::string_view word)
{
    for (KindRow const& row : KINDS)
        if (word == row.Word)
            return row.Of;

    return std::nullopt;
}

inline std::optional<Kind> KindOf(uint8_t code)
{
    return code < KINDS.size() ? std::optional<Kind>(static_cast<Kind>(code)) : std::nullopt;
}

struct Bot
{
    uint32_t Guid = 0;
    uint8_t Race = 0;
    uint8_t Class = 0;
    uint32_t Level = 1;
    bool Female = false;
    bool HasPast = false;  // it holds a background statement, its own or a shared one
};

struct Circle
{
    uint32_t Id = 0;
    Kind Of = Kind::Friends;
    std::vector<Bot> Members;
};

enum class Outcome : uint8_t
{
    Nothing,
    NewCircle,  // of Of, with the bot With
    Place       // in the circle CircleId, which is of Of
};

struct Answer
{
    Outcome What = Outcome::Nothing;
    Kind Of = Kind::Friends;
    uint32_t With = 0;
    uint32_t CircleId = 0;

    bool operator==(Answer const&) const = default;
};

// splitmix64 of a value and a salt: the same on every build (src/Util/SplitMix64.h needs the core's types)
inline uint64_t Mix(uint64_t value, uint64_t salt)
{
    uint64_t z = value + 0x9E3779B97F4A7C15ull * (salt + 1);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

enum Salt : uint64_t
{
    SALT_NEW = 1,
    SALT_KIND,
    SALT_PICK,
    SALT_THIRD
};

inline bool IsDeathKnight(Bot const& bot) { return bot.Class == PopulationPolicy::StreamDeathKnight; }

inline bool MayBeTied(Bot const& bot) { return !bot.HasPast && !IsDeathKnight(bot); }

// What holds for two bots of a circle however they were tied: neither the levels nor a written past
inline bool MayBelong(Kind kind, Bot const& a, Bot const& b)
{
    KindRow const& row = RowOf(kind);
    return a.Guid != b.Guid && !IsDeathKnight(a) && !IsDeathKnight(b) &&
           PopulationPolicy::StreamStartArea(a.Race) == PopulationPolicy::StreamStartArea(b.Race) &&
           (!row.OneRace || a.Race == b.Race) && (!row.ManAndWoman || a.Female != b.Female);
}

inline bool MayTie(Kind kind, Bot const& a, Bot const& b)
{
    return MayBelong(kind, a, b) && MayBeTied(a) && MayBeTied(b) &&
           std::max(a.Level, b.Level) - std::min(a.Level, b.Level) <= LEVEL_RANGE;
}

// Whether the bots may be one circle of the kind (the console's set). Of three bots two are of one sex, so a couple
// never has three
inline bool MayForm(Kind kind, std::vector<Bot> const& bots)
{
    if (bots.size() < 2 || bots.size() > MAX_MEMBERS)
        return false;

    for (std::size_t i = 0; i < bots.size(); ++i)
        for (std::size_t j = i + 1; j < bots.size(); ++j)
            if (!MayBelong(kind, bots[i], bots[j]))
                return false;

    return true;
}

// Whether a circle of this id is one for three. It hangs on the id alone, so the answer never changes.
inline bool WantsThird(uint32_t circleId) { return Mix(circleId, SALT_THIRD) % 100 < THIRD_PERCENT; }

// A circle where one member has a written past takes nobody: the shared statements would replace that past.
inline bool HasPlaceFor(Circle const& circle, Bot const& newcomer)
{
    return circle.Members.size() == MAX_MEMBERS - 1 && !RowOf(circle.Of).ManAndWoman && WantsThird(circle.Id) &&
           std::all_of(circle.Members.begin(), circle.Members.end(),
                       [&](Bot const& member) { return MayTie(circle.Of, member, newcomer); });
}

// The draw for a bot that joins. `others` are the bots that may be drawn: the draw itself leaves out the newcomer and
// the members of `circles`, which are all circles that exist. A place in an open circle comes before a new circle.
inline Answer Draw(Bot const& newcomer, std::vector<Bot> const& others, std::vector<Circle> const& circles)
{
    if (!MayBeTied(newcomer))
        return {};

    // The lowest hash wins: an even pick that does not depend on the order of the list
    uint64_t const pickSeed = Mix(newcomer.Guid, SALT_PICK);
    auto better = [pickSeed](uint32_t candidate, uint32_t best)
    { return !best || Mix(pickSeed, candidate) < Mix(pickSeed, best); };

    std::vector<uint32_t> tied;
    Answer place;
    for (Circle const& circle : circles)
    {
        for (Bot const& member : circle.Members)
        {
            if (member.Guid == newcomer.Guid)
                return {};
            tied.push_back(member.Guid);
        }

        if (HasPlaceFor(circle, newcomer) && better(circle.Id, place.CircleId))
            place = {Outcome::Place, circle.Of, 0, circle.Id};
    }

    if (place.What == Outcome::Place)
        return place;

    if (Mix(newcomer.Guid, SALT_NEW) % 100 >= NEW_CIRCLE_PERCENT)
        return {};

    std::sort(tied.begin(), tied.end());
    std::array<uint32_t, KINDS.size()> partners = {};
    for (Bot const& other : others)
    {
        if (std::binary_search(tied.begin(), tied.end(), other.Guid))
            continue;

        for (std::size_t i = 0; i < KINDS.size(); ++i)
            if (MayTie(KINDS[i].Of, newcomer, other) && better(other.Guid, partners[i]))
                partners[i] = other.Guid;
    }

    uint32_t total = 0;
    for (std::size_t i = 0; i < KINDS.size(); ++i)
        total += partners[i] ? KINDS[i].Weight : 0;

    if (!total)
        return {};

    uint32_t roll = static_cast<uint32_t>(Mix(newcomer.Guid, SALT_KIND) % total);
    for (std::size_t i = 0; i < KINDS.size(); ++i)
    {
        if (!partners[i])
            continue;
        if (roll < KINDS[i].Weight)
            return {Outcome::NewCircle, KINDS[i].Of, partners[i], 0};
        roll -= KINDS[i].Weight;
    }

    return {};
}

// Whether a circle ends when a member is deleted. The last bot stays in it only while it holds a statement whose
// shared id is the circle's: its past still tells of the others. Such a circle takes no newcomer.
inline bool Ends(std::size_t membersLeft, bool lastHoldsShared)
{
    return !membersLeft || (membersLeft == 1 && !lastHoldsShared);
}

// The retirement's protection of a bot of a circle: RetireCircle while another member holds a statement the circle
// shares, since that past tells of this bot. holdsShared(guid) answers for one member
template <typename HoldsShared>
uint32_t RetireProtectOf(uint32_t guid, std::vector<uint32_t> const& members, HoldsShared&& holdsShared)
{
    bool const kept = std::any_of(members.begin(), members.end(),
                                  [&](uint32_t member) { return member != guid && holdsShared(member); });
    return kept ? PopulationPolicy::RetireCircle : 0;
}
}  // namespace CircleRules

#endif
