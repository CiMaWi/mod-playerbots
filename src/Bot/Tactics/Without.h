/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WITHOUT_H
#define _PLAYERBOT_WITHOUT_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "CombatKinds.h"
#include "TestConstraints.h"

// Rules left out per side (PvP test bench VT17): a test makes one bot play without a named action or a kind of spell.
// The test constraint row `tactics` carries the set beside its tactics and settings (TravelOrder::without,
// PlayerbotAI::testWithout). Action names are checked and turned into ids once, when the row is set
// (AiObjectContext::ParseWithout). Game-free for the selftest (tests/without-selftest.cpp)
//
// Text form: <entry>+<entry>, or "none". An entry is an action's name (a space may be written '_') or kind:<kind>.
// An action is left out where the engines pick one (LeavesAction); a kind at the bot's own cast gate, so that casts
// a tactic makes itself are refused too (PlayerbotAI::LeftOutSpell)
namespace Without
{
// The control breakers (the PvP trinket, the racial breaks): no kind of the spell's data, a bit beside CombatKinds'
inline constexpr std::uint32_t TRINKET = 1u << 31;

struct KindName
{
    char const* name;
    std::uint32_t bits;
};

// What the module already reads of a spell (CombatKinds::Classify), by the word a test writes
inline constexpr KindName KINDS[] = {
    {"interrupt", CombatKinds::INTERRUPT},
    {"defensive", CombatKinds::DEFENSIVE},
    {"cc", CombatKinds::CONTROL},
    {"dispel", CombatKinds::DISPEL_MAGIC | CombatKinds::DISPEL_CURSE | CombatKinds::DISPEL_DISEASE |
                   CombatKinds::DISPEL_POISON | CombatKinds::PURGE | CombatKinds::STEAL},
    {"heal", CombatKinds::HEAL},
    {"selfheal", CombatKinds::SELF_HEAL},
    {"trinket", TRINKET},
    {"close", CombatKinds::CLOSE},
    {"escape", CombatKinds::ESCAPE},
    {"area", CombatKinds::AREA},
    {"cooldown", CombatKinds::COOLDOWN},
};
inline constexpr std::size_t MAX_ENTRIES = 16;

// The spells that break control on oneself: both PvP trinket spells, every man for himself, will of the forsaken,
// escape artist
constexpr bool BreakerSpell(std::uint32_t spellId)
{
    return spellId == 42292 || spellId == 65547 || spellId == 59752 || spellId == 7744 || spellId == 20589;
}

// One side's left-out set
struct Set
{
    std::uint32_t kinds{0};
    std::vector<std::uint32_t> ids;  // the actions' name ids, sorted
    std::string text;                // the canonical text; "" when empty

    bool Empty() const { return !kinds && ids.empty(); }
    bool Names(std::uint32_t id) const { return std::binary_search(ids.begin(), ids.end(), id); }
};

// Reads the text form. `isAction(name)` says whether an action of that name is registered, `idOf(name)` gives its id.
// On a fault: false, `error` says why, and `set` is empty. "none" is the empty set
template <typename IsAction, typename IdOf>
bool Parse(std::string_view text, IsAction&& isAction, IdOf&& idOf, Set& set, std::string& error)
{
    set = Set();
    if (text == "none")
        return true;
    auto fail = [&](std::string const& why)
    {
        set = Set();
        error = why;
        return false;
    };
    std::size_t entries = 0;
    for (bool more = true; more;)
    {
        std::size_t const plus = text.find('+');
        std::string entry(text.substr(0, plus));
        more = plus != std::string_view::npos;
        text.remove_prefix(more ? plus + 1 : text.size());
        for (char& c : entry)
            if (c >= 'A' && c <= 'Z')
                c += 'a' - 'A';
        if (entry.empty())
            return fail("without: an empty entry");
        if (++entries > MAX_ENTRIES)
            return fail("without: more than " + std::to_string(MAX_ENTRIES) + " entries");

        std::string word;
        if (entry.starts_with("kind:"))
        {
            std::string_view const kind = std::string_view(entry).substr(5);
            KindName const* const row = std::find_if(std::begin(KINDS), std::end(KINDS),
                                                     [&](KindName const& known) { return kind == known.name; });
            if (row == std::end(KINDS))
            {
                std::string names;
                for (KindName const& known : KINDS)
                    names += (names.empty() ? "" : ", ") + std::string(known.name);
                return fail("without: unknown kind '" + std::string(kind) + "' (" + names + ")");
            }
            if ((set.kinds & row->bits) == row->bits)
                return fail("without: '" + entry + "' is there twice");
            set.kinds |= row->bits;
            word = entry;
        }
        else
        {
            std::string name = entry;
            if (!isAction(name))
                std::replace(name.begin(), name.end(), '_', ' ');
            if (!isAction(name))
                return fail("without: unknown action '" + entry +
                            "' (an action's name, a space as '_', or kind:<kind>)");
            std::uint32_t const id = idOf(name);
            auto const at = std::lower_bound(set.ids.begin(), set.ids.end(), id);
            if (at != set.ids.end() && *at == id)
                return fail("without: '" + entry + "' is there twice");
            set.ids.insert(at, id);
            word = name;
            std::replace(word.begin(), word.end(), ' ', '_');
        }
        set.text += (set.text.empty() ? "" : "+") + word;
    }
    return true;
}

// The engines' one question per pick: is this action left out for the bot? A bot without the row `tactics` costs one
// bit test; the node's id is asked only when actions are left out. `Bot` is PlayerbotAI (the selftest has a model)
template <typename Bot, typename Node>
bool LeavesAction(Bot const* botAI, Node const& node)
{
    if (!(botAI->testConstraints & TestConstraints::TACTICS))
        return false;
    Set const* const set = botAI->testWithout.get();
    return set && !set->ids.empty() && set->Names(node.getId());
}

// The kinds left out for the bot, 0 for none
template <typename Bot>
std::uint32_t Kinds(Bot const* botAI)
{
    if (!(botAI->testConstraints & TestConstraints::TACTICS))
        return 0;
    Set const* const set = botAI->testWithout.get();
    return set ? set->kinds : 0;
}
}  // namespace Without

#endif
