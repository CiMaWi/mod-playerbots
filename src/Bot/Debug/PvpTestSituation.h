/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTSITUATION_H
#define _PLAYERBOT_PVPTESTSITUATION_H

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "PvpTestText.h"

// The game-free rules of a situation (PvP test bench VT14): the state each bot of a forced fight starts in, who opens,
// and what ends the fight. Checked offline by tests/pvp-situation-selftest.cpp.
namespace PvpTestSituation
{
constexpr std::uint32_t MaxEndSeconds = 3600;
constexpr std::size_t MaxNameLength = 64;
// The cooldown word for the PvP trinket the bot wears
constexpr char const* TrinketWord = "trinket";

// Digits only, from low to high
inline bool ParseCount(std::string const& text, std::uint32_t low, std::uint32_t high, std::uint32_t& number)
{
    if (text.empty() || text.size() > 9 ||
        !std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c); }))
        return false;

    std::uint32_t const value = static_cast<std::uint32_t>(std::stoul(text));
    if (value < low || value > high)
        return false;

    number = value;
    return true;
}

// The record's name of a situation: letters, digits, '.', '_' and '-'
inline bool IsName(std::string const& text)
{
    return !text.empty() && text.size() <= MaxNameLength &&
           std::all_of(text.begin(), text.end(),
                       [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '_' || c == '-'; });
}

// Shares in percent of the maximum; an empty field leaves the full state
struct StartState
{
    std::optional<std::uint32_t> Health;
    std::optional<std::uint32_t> Mana;
    std::vector<std::string> Cooldowns;  // spell names, spell ids or TrinketWord
    std::uint32_t Creature = 0;          // the entry of a creature that already fights the bot
    std::uint32_t CreatureHealth = 100;

    bool Empty() const { return !Health && !Mana && Cooldowns.empty() && !Creature; }
};

// "hp:40+mana:20+cd:<spell name or id>+cd:trinket+mob:<entry>/<health share>"
inline bool ParseStartState(std::string const& text, StartState& state, std::string& error)
{
    StartState parsed;
    for (std::string const& part : PvpTestUtil::Split(text, '+'))
    {
        std::size_t const colon = part.find(':');
        std::string const key = PvpTestUtil::ToLower(part.substr(0, colon));
        std::string const value = colon == std::string::npos ? "" : PvpTestUtil::Trim(part.substr(colon + 1));
        std::uint32_t number = 0;
        if (key == "hp" && ParseCount(value, 1, 100, number))
            parsed.Health = number;
        else if (key == "mana" && ParseCount(value, 0, 100, number))
            parsed.Mana = number;
        else if (key == "cd" && !value.empty())
            parsed.Cooldowns.push_back(PvpTestUtil::ToLower(value));
        else if (key == "mob" && !parsed.Creature)
        {
            std::size_t const slash = value.find('/');
            if (!ParseCount(value.substr(0, slash), 1, 999999999, parsed.Creature) ||
                (slash != std::string::npos && !ParseCount(value.substr(slash + 1), 1, 100, parsed.CreatureHealth)))
            {
                error = "'" + part + "' is not mob:<entry>/<1-100>";
                return false;
            }
        }
        else
        {
            error = "'" + part + "' is not hp:<1-100>, mana:<0-100>, cd:<spell> or one mob:<entry>/<1-100>";
            return false;
        }
    }

    if (parsed.Empty())
    {
        error = "an empty state";
        return false;
    }

    state = parsed;
    return true;
}

// The state of one bot: what is said for it alone goes before what is said for its side
inline StartState Merge(StartState const& side, StartState const& own)
{
    StartState merged = own;
    if (!merged.Health)
        merged.Health = side.Health;

    if (!merged.Mana)
        merged.Mana = side.Mana;

    if (merged.Cooldowns.empty())
        merged.Cooldowns = side.Cooldowns;

    if (!merged.Creature)
    {
        merged.Creature = side.Creature;
        merged.CreatureHealth = side.CreatureHealth;
    }

    return merged;
}

// "stateA" (the whole side: Member 0) or "stateB2" (its second bot)
struct StateKey
{
    std::size_t Side = 0;
    std::size_t Member = 0;
};

inline bool ParseStateKey(std::string const& text, std::size_t maxMember, StateKey& key)
{
    std::string const lower = PvpTestUtil::ToLower(text);
    if (lower.rfind("statea", 0) != 0 && lower.rfind("stateb", 0) != 0)
        return false;

    std::uint32_t member = 0;
    if (lower.size() > 6 && !ParseCount(lower.substr(6), 1, static_cast<std::uint32_t>(maxMember), member))
        return false;

    key = {lower[5] == 'a' ? std::size_t(0) : std::size_t(1), member};
    return true;
}

// Who opens: both sides are sent at each other, or one side is and the other is left to its own rules
enum class Opener
{
    Both,
    SideA,
    SideB
};

inline bool ParseOpener(std::string const& text, Opener& opener)
{
    std::string const lower = PvpTestUtil::ToLower(text);
    if (lower != "both" && lower != "a" && lower != "b")
        return false;

    opener = lower == "both" ? Opener::Both : lower == "a" ? Opener::SideA : Opener::SideB;
    return true;
}

inline bool Opens(Opener opener, std::size_t side)
{
    return opener == Opener::Both || (opener == Opener::SideA) == (side == 0);
}

inline char const* OpenerText(Opener opener)
{
    return opener == Opener::Both ? "both" : opener == Opener::SideA ? "A" : "B";
}

// What ends a fight besides a side without a living bot, which always does. 0 = not asked for
struct EndRule
{
    std::uint32_t GoneMs = 0;  // a living bot no living enemy has seen for this long
    int GoneSide = -1;         // only a bot of this side counts; -1 = either
    std::uint32_t TimeMs = 0;
};

// "dead", "gone:<s>", "gone:<s>:a", "time:<s>", joined by '+': the first to come ends the fight
inline bool ParseEndRule(std::string const& text, EndRule& rule)
{
    EndRule parsed;
    std::vector<std::string> const parts = PvpTestUtil::Split(PvpTestUtil::ToLower(text), '+');
    for (std::string const& part : parts)
    {
        std::vector<std::string> const words = PvpTestUtil::Split(part, ':');
        std::uint32_t seconds = 0;
        if (words.size() == 1 && words[0] == "dead")
            continue;

        if (words.size() < 2 || !ParseCount(words[1], 1, MaxEndSeconds, seconds))
            return false;

        if (words[0] == "time" && words.size() == 2)
            parsed.TimeMs = seconds * 1000;
        else if (words[0] == "gone" &&
                 (words.size() == 2 || (words.size() == 3 && (words[2] == "a" || words[2] == "b"))))
        {
            parsed.GoneMs = seconds * 1000;
            parsed.GoneSide = words.size() == 2 ? -1 : words[2] == "a" ? 0 : 1;
        }
        else
            return false;
    }

    if (parts.empty())
        return false;

    rule = parsed;
    return true;
}

inline std::string EndRuleText(EndRule const& rule)
{
    std::string text = "dead";
    if (rule.GoneMs)
        text += "+gone:" + std::to_string(rule.GoneMs / 1000) +
                (rule.GoneSide < 0    ? ""
                 : rule.GoneSide == 0 ? ":a"
                                      : ":b");

    if (rule.TimeMs)
        text += "+time:" + std::to_string(rule.TimeMs / 1000);

    return text;
}

inline bool TimeOver(EndRule const& rule, std::uint32_t fightMs) { return rule.TimeMs && fightMs >= rule.TimeMs; }

// What one look at a bot shows
struct Sight
{
    std::size_t Side = 0;
    bool Alive = false;
    bool Seen = false;  // by a living enemy
};

// Keeps when each bot was last seen. The first look counts everybody as seen: nobody is gone before the sides met
class SightWatch
{
public:
    static constexpr std::size_t Nobody = static_cast<std::size_t>(-1);

    // The first bot that is gone by the rule, or Nobody; fightMs is the length of the fight now
    std::size_t Look(EndRule const& rule, std::vector<Sight> const& sights, std::uint32_t fightMs)
    {
        if (!rule.GoneMs)
            return Nobody;

        if (_lastSeenMs.size() != sights.size())
            _lastSeenMs.assign(sights.size(), fightMs);

        std::size_t gone = Nobody;
        for (std::size_t index = 0; index < sights.size(); ++index)
        {
            Sight const& sight = sights[index];
            if (sight.Seen || !sight.Alive)
                _lastSeenMs[index] = fightMs;
            else if (gone == Nobody && fightMs - _lastSeenMs[index] >= rule.GoneMs &&
                     (rule.GoneSide < 0 || sight.Side == static_cast<std::size_t>(rule.GoneSide)))
                gone = index;
        }

        return gone;
    }

private:
    std::vector<std::uint32_t> _lastSeenMs;
};
}  // namespace PvpTestSituation

#endif
