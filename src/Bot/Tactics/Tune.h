/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TUNE_H
#define _PLAYERBOT_TUNE_H

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

#include "TestConstraints.h"

// Settings per side (PvP test bench VT5): numbers under search that a test gives to one bot. The test constraint row
// `tactics` carries them beside its tactic set (TravelOrder::tune, PlayerbotAI::testTune). The code reads one with
// Tune::Value(botAI, Tune::Key::X, DEFAULT) and nowhere else. A key is deleted when its number is settled: the list
// does not become a list of options. Game-free for the selftest (tests/tune-selftest.cpp)
//
// Text form: <key>:<value>+<key>:<value>, or "none"
//
// X(enumerator, name, unit, lowest, highest): the range a human player could have. A name has no ':', '+', ',', '='
// or space. A rule that is switched is X(Id, "name", Tune::ON_OFF, 0.0f, 1.0f): it takes 0 or 1 only, and the code
// reads it with a bool default
//  flee: 0 and the bot never takes the base `flee` action (FleeAction); counter fleeRuns
//  def.hp: against players every Defensive row is due from this health, whatever its tier; for the bench's careful
//    opponents; counters svBig, svSmall
//  target.healer: what a healing enemy is worth in the choice of a target (0: no more than another, below: less);
//    for the bench's opponents
//  target.keep: how much better another enemy must be before a bot leaves the one it fights; for the same
//  hold.off: 1 and a bot that fights from a distance holds off an enemy player at hand (HoldOffAction.h) in every
//    match, 0 never; without it only in arenas where nobody is known to heal, and beside a healer a healer or ranged
//    damage dealer slows or roots the attacker at hand ("hold off slow"); counter: the fight_answer rows `slow`
//  slow.mate: 1 and in arenas a damage dealer, melee or ranged, also slows or roots the attacker at hand of its healer
//    or a ranged mate, 0 never; never with hold.off 0; counter: the fight_answer rows `peel`
//  def.sees: 1 and in arenas the small defences' arena rows stand, which ask such a tool earlier
//    (spec::IsSmallDefence), 0 not; counter: the play card's danger rows
//  cover: 0 and a healer has no place near cover, nor any bot one behind it: the arm without the arena's base tactics
//    stand, keepoff, far28 and hide, also where the side's tactic set names them; no counter of its own: `.playerbots
//    tactics stats` counts both sides together
//  feet: 1 and a healer that an enemy player attacks walks while no cast holds it (FreeFeetRules.h) in every match, 0
//    never; without it in arenas; counter: the decision rows `fight_feet`
//  feet.ranged: the same for a ranged damage dealer
//  feet.bar: 1 and in every match the walk of these two also ends for a control with a cast bar, 0 never; without it in
//    arenas; counter: the play card's controls begun
//  setup.hold: 1 and in arenas of two against two the enemy healer is held first, by a silence too, when the set-up
//    asks for it (SetupRules.h), 0 never; without it on; counter: the play card's row of the partner under 50 %
//  setup.walk: 1 and in such an arena the bot whose part that hold is also walks for it, 0 only from where it stands;
//    without it on. Off arenas 1 lets the bot and its one mate make a set-up (a staged case); counter: the match
//    trace's `setup` rows with a way
//  setup.tree: 1 and in such an arena a healing druid leaves the tree for the Cyclone that hold asks of him, 0 never;
//    without it on; counter: the match trace's `setup` rows of a druid
//  setup.strike: 1 and in such an arena a healer attacks the held healer's partner while the hold runs and nobody of
//    its team is under the medium line, 0 as at any other time; without it on; counter: the play card's row of the
//    healer's attacks while the enemy healer is held
//  free.away: 1 and a short freeing tool takes a root or slow off a bot that would walk away from its melee attacker
//    in every match, 0 never; without it never (parked, pvp-2 VZ8: no gain measured); counter: the decision rows
//    `survive` with the reason `away`
//  pace: 0 and the bot's presses have no mash gap and no hesitation (Pace.h): the arm without them of a comparison;
//    counter: the trace's `press` rows
//  hold.ready: 0 and a bot presses in the moment a hold on it ends; without it in arenas a human's time later
//    (HoldEnd.h); counter: the play card's first act after a hold
//  chase.lag: a melee bot runs after an enemy player where that was so long ago, at skill 50; a half more at the lowest
//    skill, a half less at the highest (FightPlaceRules::ChaseLagMs). Default 300; 0: where it is
//  judge: how much larger than Judgement.h says the bot's error in the worth of an enemy player is, 0 none; counter:
//    the trace's `target` rows
//  judge.big: the same for how near an enemy player is when a big cooldown starts; counters: bigUsed, bigFar
//  attention: 1 and the bot follows few players at once and learns of the others at its next look around
//    (Attention.h), 0 and nothing escapes it; counter: `began` before `at` in the reaction trace
//  overlook: how much more often than Overlook.h's lines say the bot overlooks what its spec table offers, 0 not at
//    all; it has no effect on a kind whose line is OFF; counter: the world log's `overlook` rows
//  overlook.lasts: how much longer it overlooks what it overlooks; counter: the seconds of those rows
//  overlook.*: 1 and the bot overlooks that consideration all the time, 0 and it never does (VS18a), whatever its
//    skill; the keys with .heal are a healer's, the others every other role's; counter: the casttrace's combat_rows
#define TUNE_KEYS(X)                                                            \
    X(Flee, "flee", Tune::ON_OFF, 0.0f, 1.0f)                                   \
    X(DefHp, "def.hp", "%", 10.0f, 90.0f)                                       \
    X(TargetHealer, "target.healer", "points", -100.0f, 100.0f)                 \
    X(TargetKeep, "target.keep", "points", 0.0f, 300.0f)                        \
    X(HoldOff, "hold.off", Tune::ON_OFF, 0.0f, 1.0f)                            \
    X(KeepNear, "keep.near", Tune::ON_OFF, 0.0f, 1.0f)                          \
    X(Cover, "cover", Tune::ON_OFF, 0.0f, 1.0f)                                 \
    X(Feet, "feet", Tune::ON_OFF, 0.0f, 1.0f)                                   \
    X(FeetRanged, "feet.ranged", Tune::ON_OFF, 0.0f, 1.0f)                      \
    X(FeetBar, "feet.bar", Tune::ON_OFF, 0.0f, 1.0f)                            \
    X(SetupHold, "setup.hold", Tune::ON_OFF, 0.0f, 1.0f)                        \
    X(SetupWalk, "setup.walk", Tune::ON_OFF, 0.0f, 1.0f)                        \
    X(SetupTree, "setup.tree", Tune::ON_OFF, 0.0f, 1.0f)                        \
    X(SetupStrike, "setup.strike", Tune::ON_OFF, 0.0f, 1.0f)                    \
    X(FreeAway, "free.away", Tune::ON_OFF, 0.0f, 1.0f)                          \
    X(Pace, "pace", Tune::ON_OFF, 0.0f, 1.0f)                                   \
    X(HoldReady, "hold.ready", Tune::ON_OFF, 0.0f, 1.0f)                        \
    X(SlowMate, "slow.mate", Tune::ON_OFF, 0.0f, 1.0f)                          \
    X(DefSees, "def.sees", Tune::ON_OFF, 0.0f, 1.0f)                            \
    X(ChaseLag, "chase.lag", "ms", 0.0f, 1000.0f)                               \
    X(Judge, "judge", "times", 0.0f, 4.0f)                                      \
    X(JudgeBig, "judge.big", "times", 0.0f, 4.0f)                               \
    X(Attention, "attention", Tune::ON_OFF, 0.0f, 1.0f)                         \
    X(Overlook, "overlook", "times", 0.0f, 2.0f)                                \
    X(OverlookLasts, "overlook.lasts", "times", 0.5f, 6.0f)                     \
    X(OverlookProc, "overlook.proc", Tune::ON_OFF, 0.0f, 1.0f)                  \
    X(OverlookRefresh, "overlook.refresh", Tune::ON_OFF, 0.0f, 1.0f)            \
    X(OverlookRefreshHeal, "overlook.refresh.heal", Tune::ON_OFF, 0.0f, 1.0f)   \
    X(OverlookUpkeep, "overlook.upkeep", Tune::ON_OFF, 0.0f, 1.0f)              \
    X(OverlookUpkeepHeal, "overlook.upkeep.heal", Tune::ON_OFF, 0.0f, 1.0f)     \
    X(OverlookCooldown, "overlook.cooldown", Tune::ON_OFF, 0.0f, 1.0f)          \
    X(OverlookCooldownHeal, "overlook.cooldown.heal", Tune::ON_OFF, 0.0f, 1.0f) \
    X(OverlookKeep, "overlook.keep", Tune::ON_OFF, 0.0f, 1.0f)                  \
    X(OverlookKeepHeal, "overlook.keep.heal", Tune::ON_OFF, 0.0f, 1.0f)         \
    X(OverlookArea, "overlook.area", Tune::ON_OFF, 0.0f, 1.0f)                  \
    X(OverlookAreaHeal, "overlook.area.heal", Tune::ON_OFF, 0.0f, 1.0f)         \
    X(OverlookSituation, "overlook.situation", Tune::ON_OFF, 0.0f, 1.0f)        \
    X(OverlookSituationHeal, "overlook.situation.heal", Tune::ON_OFF, 0.0f, 1.0f)

namespace Tune
{
// The unit of a rule that is switched: its value is 0 or 1
inline constexpr char ON_OFF[] = "on/off";

enum class Key : std::uint8_t
{
#define TUNE_KEY_ENUM(id, name, unit, lowest, highest) id,
    TUNE_KEYS(TUNE_KEY_ENUM)
#undef TUNE_KEY_ENUM
};

struct KeyInfo
{
    char const* name;
    char const* unit;
    float lowest;
    float highest;
};

#define TUNE_KEY_INFO(id, name, unit, lowest, highest) KeyInfo{name, unit, lowest, highest},
inline constexpr KeyInfo KEYS[] = {TUNE_KEYS(TUNE_KEY_INFO)};
#undef TUNE_KEY_INFO
inline constexpr std::size_t KEY_COUNT = std::size(KEYS);
// The number of keys a set can hold (one mask bit each)
inline constexpr std::size_t CAPACITY = 64;
static_assert(KEY_COUNT <= CAPACITY, "widen TuneSet");

// One side's settings: the keys that are set and their values
struct TuneSet
{
    std::uint64_t mask{0};
    std::array<float, CAPACITY> values{};

    bool Empty() const { return !mask; }
    bool Has(std::size_t index) const { return (mask >> index) & 1u; }
};

// The text of `value` in its shortest exact form
inline std::string FormatValue(float value)
{
    char buffer[32];
    std::to_chars_result const result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

// The set as text, in the order of the table; "none" when it is empty. `keys` has at most CAPACITY rows
template <std::size_t N>
std::string Format(TuneSet const& set, KeyInfo const (&keys)[N])
{
    std::string out;
    for (std::size_t index = 0; index < N; ++index)
        if (set.Has(index))
            out += (out.empty() ? "" : "+") + std::string(keys[index].name) + ":" + FormatValue(set.values[index]);
    return out.empty() ? "none" : out;
}

inline std::string Format(TuneSet const& set) { return Format(set, KEYS); }

// Reads the text form into `set`. On a fault: false, `error` says why, and `set` is empty. "none" is the empty set
template <std::size_t N>
bool Parse(std::string_view text, KeyInfo const (&keys)[N], TuneSet& set, std::string& error)
{
    static_assert(N <= CAPACITY);
    set = TuneSet();
    if (text == "none")
        return true;
    auto fail = [&](std::string const& why)
    {
        set = TuneSet();
        error = why;
        return false;
    };
    for (bool more = true; more;)
    {
        std::size_t const plus = text.find('+');
        std::string_view const entry = text.substr(0, plus);
        more = plus != std::string_view::npos;
        text.remove_prefix(more ? plus + 1 : text.size());

        std::size_t const colon = entry.find(':');
        if (colon == std::string_view::npos)
            return fail("tune: '" + std::string(entry) + "' is not <key>:<value>");
        std::string_view const name = entry.substr(0, colon);
        std::string_view const number = entry.substr(colon + 1);
        std::size_t index = 0;
        while (index < N && name != keys[index].name)
            ++index;
        if (index == N)
        {
            std::string names;
            for (KeyInfo const& key : keys)
                names += (names.empty() ? "" : ", ") + std::string(key.name);
            return fail("tune: unknown key '" + std::string(name) + "' (" + names + ")");
        }
        if (set.Has(index))
            return fail("tune: key '" + std::string(name) + "' is there twice");
        float value = 0.0f;
        std::from_chars_result const result = std::from_chars(number.data(), number.data() + number.size(), value);
        if (number.empty() || result.ec != std::errc() || result.ptr != number.data() + number.size())
            return fail("tune: '" + std::string(number) + "' is not a number (key " + std::string(name) + ")");
        // false for a NaN too
        if (!(value >= keys[index].lowest && value <= keys[index].highest))
            return fail("tune: " + std::string(name) + " is " + FormatValue(keys[index].lowest) + " to " +
                        FormatValue(keys[index].highest) + " " + keys[index].unit);
        if (std::string_view(keys[index].unit) == ON_OFF && value != 0.0f && value != 1.0f)
            return fail("tune: " + std::string(name) + " is 0 or 1");
        set.mask |= std::uint64_t{1} << index;
        set.values[index] = value;
    }
    return true;
}

inline bool Parse(std::string_view text, TuneSet& set, std::string& error) { return Parse(text, KEYS, set, error); }

// The bot's value of the key, or `fallback` (the constant or the config field the code uses without a test). A bot
// without the row `tactics` costs one bit test. `Bot` is PlayerbotAI (the selftest has a model). An integer type gets
// the value rounded
template <typename Bot, typename T>
T Value(Bot const* botAI, Key key, T fallback)
{
    static_assert(std::is_arithmetic_v<T>);
    if (!(botAI->testConstraints & TestConstraints::TACTICS))
        return fallback;
    TuneSet const* const set = botAI->testTune.get();
    std::size_t const index = static_cast<std::size_t>(key);
    if (!set || !set->Has(index))
        return fallback;
    float const value = set->values[index];
    if constexpr (std::is_same_v<T, bool>)
        return value != 0.0f;
    else if constexpr (std::is_integral_v<T>)
        return static_cast<T>(std::llround(value));
    else
        return static_cast<T>(value);
}

// What the bot reads now, key by key: "probe:5", or "probe:default" for a key it does not have
template <typename Bot>
std::string Describe(Bot const* botAI)
{
    std::string out;
    for (std::size_t index = 0; index < KEY_COUNT; ++index)
    {
        float const value = Value(botAI, static_cast<Key>(index), std::nanf(""));
        out += (out.empty() ? "" : "+") + std::string(KEYS[index].name) + ":" +
               (std::isnan(value) ? "default" : FormatValue(value));
    }
    return out;
}
}  // namespace Tune

#endif
