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
//  cc.lead: how long before the team's crowd control ends a chaining bot lands the next one (the default is the
//    skill's Playerbots.Tactics.Cc.ChainLeadMsAtSkill*); counters chainGapMs, chainEarlyMs, chains
//  cc.choice: 1 and the enemy to control is chosen by ControlChoice.h, 0 the one with the highest maximum health
//  cc.stun: 1 and the bot's own target gets a stun too, for cc.choice 1; both count in the counters of cc.cast
//  cc.walk: a bot with a control ready walks up to this many yards more to reach a free enemy healer (default 0)
//  cc.window: trial of the burst window (ControlWindow.h): 0 none, 1 it opens on a chance (the victim low or under a
//    mate's burst), 2 also when the team has cc.tools ms of control ready for the enemy healer, 3 always open, 4 the arena team's reading (TeamRead.h)
//  cc.chain: 1 and in the window the healer to shut out is held by one control after the other
//  cc.reserve: which controls wait for the window: 0 none .. 1 all with a cooldown
//  ic.reserve: outside the window an interrupt goes only to a cast of this rank (GroupClaims::Rank)
//  cc.purpose: 1 and the control goes where it serves the best purpose (ControlChoice::ReasonFor); pp.*: how much
//    each purpose is worth, 0 leaves it out
//  x1..x6: free numbers for a try, so that a new idea does not rebuild the whole module
//  cc.low: the victim's health at or below which it is a chance
//  cc.kill: in the window the healer to shut out is worth so much less as a target
//  def.hp: the health line at or below which a bot under burst or focus presses its self-defensive (the default is
//    by skill, Playerbots.Tactics.Defensive.HpPctAtSkill*); counter defSelf; tactic `defensive`
//  target.healer: what a healing enemy is worth in the choice of a target (0: no more than another, below: less);
//    for the bench's opponents
//  target.keep: how much better another enemy must be before a bot leaves the one it fights; for the same
#define TUNE_KEYS(X)                                            \
    X(Flee, "flee", Tune::ON_OFF, 0.0f, 1.0f)                   \
    X(CcLead, "cc.lead", "ms", 0.0f, 1500.0f)                   \
    X(CcChoice, "cc.choice", Tune::ON_OFF, 0.0f, 1.0f)          \
    X(CcStun, "cc.stun", "%", 0.0f, 100.0f)                     \
    X(CcHealer, "cc.healer", "worth", -10.0f, 10.0f)            \
    X(CcInKill, "cc.inkill", "worth", -10.0f, 10.0f)            \
    X(CcRanged, "cc.ranged", "worth", -10.0f, 10.0f)            \
    X(CcCasting, "cc.casting", "worth", -10.0f, 10.0f)          \
    X(CcOnHealer, "cc.onhealer", "worth", -10.0f, 10.0f)        \
    X(CcOwnFirst, "cc.ownfirst", Tune::ON_OFF, 0.0f, 1.0f)      \
    X(CcSpare, "cc.spare", Tune::ON_OFF, 0.0f, 1.0f)            \
    X(CcWorth, "cc.worth", "ms", 0.0f, 6000.0f)                 \
    X(CcDispelled, "cc.dispelled", "ms", 0.0f, 6000.0f)         \
    X(CcTime, "cc.time", Tune::ON_OFF, 0.0f, 1.0f)              \
    X(CcNet, "cc.net", "ms", 0.0f, 6000.0f)                     \
    X(CcHold, "cc.hold", Tune::ON_OFF, 0.0f, 1.0f)              \
    X(CcWalk, "cc.walk", "yd", 0.0f, 40.0f)                     \
    X(CcWindow, "cc.window", "mode", 0.0f, 9.0f)                \
    X(CcChain, "cc.chain", Tune::ON_OFF, 0.0f, 1.0f)            \
    X(CcReserve, "cc.reserve", "share", 0.0f, 1.0f)             \
    X(IcReserve, "ic.reserve", "rank", 0.0f, 2.0f)              \
    X(CcPurpose, "cc.purpose", Tune::ON_OFF, 0.0f, 1.0f)        \
    X(PpHeal, "pp.heal", "times", 0.0f, 4.0f)                   \
    X(PpDefence, "pp.defence", "times", 0.0f, 4.0f)             \
    X(PpPressure, "pp.pressure", "times", 0.0f, 4.0f)           \
    X(PpCast, "pp.cast", "times", 0.0f, 4.0f)                   \
    X(PpDamage, "pp.damage", "times", 0.0f, 4.0f)               \
    X(Try1, "x1", "any", -100000.0f, 100000.0f)                 \
    X(Try2, "x2", "any", -100000.0f, 100000.0f)                 \
    X(Try3, "x3", "any", -100000.0f, 100000.0f)                 \
    X(Try4, "x4", "any", -100000.0f, 100000.0f)                 \
    X(Try5, "x5", "any", -100000.0f, 100000.0f)                 \
    X(Try6, "x6", "any", -100000.0f, 100000.0f)                 \
    X(Try7, "x7", "any", -100000.0f, 100000.0f)                 \
    X(Try8, "x8", "any", -100000.0f, 100000.0f)                 \
    X(Try9, "x9", "any", -100000.0f, 100000.0f)                 \
    X(Try10, "x10", "any", -100000.0f, 100000.0f)               \
    X(Try11, "x11", "any", -100000.0f, 100000.0f)               \
    X(Try12, "x12", "any", -100000.0f, 100000.0f)               \
    X(CcTools, "cc.tools", "ms", 0.0f, 40000.0f)                \
    X(CcLow, "cc.low", "%", 0.0f, 100.0f)                       \
    X(CcKill, "cc.kill", "points", 0.0f, 150.0f)                \
    X(DefHp, "def.hp", "%", 10.0f, 90.0f)                       \
    X(TargetHealer, "target.healer", "points", -100.0f, 100.0f) \
    X(TargetKeep, "target.keep", "points", 0.0f, 300.0f)        \
    X(HoldOff, "hold.off", Tune::ON_OFF, 0.0f, 1.0f)            \
    X(KeepNear, "keep.near", Tune::ON_OFF, 0.0f, 1.0f)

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
