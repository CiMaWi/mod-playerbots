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
#include <optional>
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

// How near a side's spot the bots' navmesh must be, across and to the ground's height: the core places a unit on a
// polygon within a yard, and the mesh lies a little off the real ground
constexpr float FloorAcross = 1.0f;
constexpr float FloorHeight = 2.0f;

// Why no bot can walk from a spot, or null when it can. served: the server holds the navmesh of the place; floor: the
// mesh's height at the spot, unset without a polygon there; ground: what a bot put there stands on
inline char const* SpotFault(bool served, std::optional<float> floor, float ground)
{
    if (!served)
        return "the server has no navmesh there";
    if (!floor)
        return "the navmesh has no floor there";
    if (std::fabs(ground - *floor) > FloorHeight)
        return "what stands there is higher or lower than the floor";
    return nullptr;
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

// The state one bot started the fight in, read back from the game after it was set; shares in percent, below 0 = none
struct StartFact
{
    std::uint64_t Guid = 0;
    float Health = -1.0f;
    float Mana = -1.0f;
    std::uint32_t Creature = 0;
    float CreatureHealth = -1.0f;
    bool CreatureOnBot = false;
    std::vector<std::uint32_t> Cooldowns;  // the spells that were not ready
};

// The "fight" object of the match record
struct FightFacts
{
    std::string Kind;  // duel or brawl
    Place At;
    float Gap = DefaultGap;
    bool Swapped = false;  // side A stood where side B stands without swap=1
    // VT14
    std::string Situation;       // its name, empty = none
    std::string Opens = "both";  // who was sent at the other side: both, A or B
    std::string End = "dead";    // the end rule asked for
    std::string EndedBy;         // dead, duel, gone, time or limit (the harness's timeout); empty = did not end
    std::string OpenedBy;        // the side of the first hit on the other side, A or B; empty = none
    std::uint32_t OpenedMs = 0;
    std::vector<StartFact> Start;  // side A, then side B; empty when the fight never started
};

inline std::string PlaceJson(Place const& place)
{
    char text[128];
    std::snprintf(text, sizeof(text), "{\"map\":%u,\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"o\":%.3f}",
                  static_cast<unsigned>(place.Map), place.X, place.Y, place.Z, place.O);
    return text;
}

// One decimal; null below 0
inline std::string ShareJson(float share)
{
    if (share < 0.0f)
        return "null";

    char text[32];
    std::snprintf(text, sizeof(text), "%.1f", share);
    return text;
}

inline std::string StartFactJson(StartFact const& fact)
{
    std::string cooldowns;
    for (std::uint32_t const spell : fact.Cooldowns)
        cooldowns += (cooldowns.empty() ? "" : ",") + std::to_string(spell);

    std::string const creature = fact.Creature ? "{\"entry\":" + std::to_string(fact.Creature) +
                                                     ",\"health\":" + ShareJson(fact.CreatureHealth) +
                                                     ",\"onBot\":" + (fact.CreatureOnBot ? "true" : "false") + "}"
                                               : std::string("null");
    return "{\"guid\":" + std::to_string(fact.Guid) + ",\"health\":" + ShareJson(fact.Health) +
           ",\"mana\":" + ShareJson(fact.Mana) + ",\"cooldowns\":[" + cooldowns + "],\"creature\":" + creature + "}";
}

// The texts are the harness's own words and a checked name: nothing to escape
inline std::string FactsJson(FightFacts const& facts)
{
    auto const quoted = [](std::string const& text) { return text.empty() ? std::string("null") : "\"" + text + "\""; };
    std::string start;
    for (StartFact const& fact : facts.Start)
        start += (start.empty() ? "" : ",") + StartFactJson(fact);

    return "{\"kind\":" + quoted(facts.Kind) + ",\"place\":" + PlaceJson(facts.At) +
           ",\"gap\":" + ShareJson(facts.Gap) + ",\"swap\":" + (facts.Swapped ? "true" : "false") +
           ",\"situation\":" + quoted(facts.Situation) + ",\"opens\":" + quoted(facts.Opens) +
           ",\"end\":" + quoted(facts.End) + ",\"endedBy\":" + quoted(facts.EndedBy) +
           ",\"openedBy\":" + quoted(facts.OpenedBy) +
           ",\"openedMs\":" + (facts.OpenedBy.empty() ? std::string("null") : std::to_string(facts.OpenedMs)) +
           ",\"start\":[" + start + "]}";
}
}  // namespace PvpTestFightRules

#endif
