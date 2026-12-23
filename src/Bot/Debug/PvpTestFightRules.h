/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTFIGHTRULES_H
#define _PLAYERBOT_PVPTESTFIGHTRULES_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "PvpTestText.h"

// The game-free rules of the forced open-world fights (PvP test bench VT13): the place, the distance between two
// fights, where each bot stands, and a side asked for by faction. Checked offline by tests/pvp-fight-selftest.cpp.
namespace PvpTestFightRules
{
// Two fights of one map keep this far apart, more than the bots see
constexpr float MinPlaceDistance = 200.0f;
constexpr float DefaultGap = 8.0f;  // yards between the two sides
constexpr float MinGap = 4.0f;
constexpr float MaxGap = 80.0f;
constexpr float MemberSpread = 1.5f;  // yards between the members of one side
constexpr float Pi = 3.14159265f;

struct Place
{
    std::uint32_t Map = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
};

// The whole text as a finite number
inline bool ParseNumber(std::string const& text, float& number)
{
    char* end = nullptr;
    float const value = std::strtof(text.c_str(), &end);
    if (text.empty() || *end || !std::isfinite(value))
        return false;

    number = value;
    return true;
}

// at=<x>,<y>,<z>,<o>,<map>
inline bool ParsePlace(std::string const& text, Place& place)
{
    std::vector<std::string> const parts = PvpTestUtil::Split(text, ',');
    Place parsed;
    float map = 0.0f;
    if (parts.size() != 5 || !ParseNumber(parts[0], parsed.X) || !ParseNumber(parts[1], parsed.Y) ||
        !ParseNumber(parts[2], parsed.Z) || !ParseNumber(parts[3], parsed.O) || !ParseNumber(parts[4], map) ||
        map < 0.0f || map > 65535.0f || map != std::floor(map))
        return false;

    parsed.Map = static_cast<std::uint32_t>(map);
    place = parsed;
    return true;
}

inline bool ParseGap(std::string const& text, float& gap)
{
    float value = 0.0f;
    if (!ParseNumber(text, value) || value < MinGap || value > MaxGap)
        return false;

    gap = value;
    return true;
}

// Whether two fights would see each other
inline bool PlacesTooClose(Place const& first, Place const& second)
{
    return first.Map == second.Map && std::hypot(first.X - second.X, first.Y - second.Y) < MinPlaceDistance;
}

// Where member index of count stands: side 0 in front of the place, side 1 behind it, the sides gap apart and face to
// face. Z is the place's; the harness puts the ground there
inline Place MemberSpot(Place const& place, float gap, std::size_t side, std::size_t index, std::size_t count)
{
    float const forward = side == 0 ? gap / 2.0f : -gap / 2.0f;
    float const lateral = (static_cast<float>(index) - static_cast<float>(count - 1) / 2.0f) * MemberSpread;
    Place spot = place;
    spot.X += std::cos(place.O) * forward - std::sin(place.O) * lateral;
    spot.Y += std::sin(place.O) * forward + std::cos(place.O) * lateral;
    spot.O = std::fmod(side == 0 ? place.O + Pi : place.O, 2.0f * Pi);
    if (spot.O < 0.0f)
        spot.O += 2.0f * Pi;

    return spot;
}

// A side asked for by faction: "alliance:<n>" or "horde:<n>"
struct FactionAsk
{
    bool Alliance = false;
    std::size_t Count = 0;
};

inline bool ParseFactionAsk(std::string const& text, std::size_t maxCount, FactionAsk& ask)
{
    std::size_t const colon = text.find(':');
    std::string const faction = PvpTestUtil::ToLower(text.substr(0, colon));
    float count = 0.0f;
    if (colon == std::string::npos || (faction != "alliance" && faction != "horde") ||
        !ParseNumber(text.substr(colon + 1), count) || count < 1.0f || count > static_cast<float>(maxCount) ||
        count != std::floor(count))
        return false;

    ask = {faction == "alliance", static_cast<std::size_t>(count)};
    return true;
}

// The "fight" object of the match record
struct FightFacts
{
    std::string Kind;  // duel or brawl
    Place At;
    float Gap = DefaultGap;
    bool Swapped = false;  // side A stood where side B stands without swap=1
};

inline std::string PlaceJson(Place const& place)
{
    char text[128];
    std::snprintf(text, sizeof(text), "{\"map\":%u,\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"o\":%.3f}",
                  static_cast<unsigned>(place.Map), place.X, place.Y, place.Z, place.O);
    return text;
}

inline std::string FactsJson(FightFacts const& facts)
{
    char gap[32];
    std::snprintf(gap, sizeof(gap), "%.1f", facts.Gap);
    return "{\"kind\":\"" + facts.Kind + "\",\"place\":" + PlaceJson(facts.At) + ",\"gap\":" + gap +
           ",\"swap\":" + (facts.Swapped ? "true" : "false") + "}";
}
}  // namespace PvpTestFightRules

#endif
