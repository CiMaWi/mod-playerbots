/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTRECORDRULES_H
#define _PLAYERBOT_PVPTESTRECORDRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

// The game-free part of the match record's end facts (PvP test bench VT6): the state at the end of the fight, the
// deaths, the margin and their JSON text. Checked offline by tests/pvp-record-selftest.cpp.
namespace PvpTestRecordRules
{
// Health and mana of one bot at the end of the fight. Read is false when nobody saw them (written as null)
struct EndState
{
    bool Read = false;
    std::uint32_t Health = 0;
    std::uint32_t MaxHealth = 0;
    std::uint32_t Mana = 0;
    std::uint32_t MaxMana = 0;
};

// One death as the counting bot keeps it: the server clock and the place in the order of all deaths of the process
struct DeathStamp
{
    std::uint32_t Stamp = 0;
    std::uint32_t Sequence = 0;
};

// One death as the record keeps it: milliseconds since the fight started
struct Death
{
    std::uint32_t Ms = 0;
    std::uint32_t Sequence = 0;
};

// VT7: one occasion kind as the counting bot keeps it: how often, and the server clock of the first
struct OccasionStamp
{
    std::uint32_t Count = 0;
    std::uint32_t FirstStamp = 0;
};

// The same as the record keeps it: firstMs since the fight started, read only when Count is above 0
struct OccasionFact
{
    std::uint32_t Count = 0;
    std::uint32_t FirstMs = 0;
};

inline void NoteOccasion(OccasionStamp& occasion, std::uint32_t now)
{
    if (!occasion.Count++)
        occasion.FirstStamp = now;
}

// The casts a bot has counted already, so one cast is one occasion however often it is looked at
struct CastMemory
{
    struct Seen
    {
        std::uint64_t Caster = 0;
        std::uint32_t Spell = 0;
        std::uint32_t StartMs = 0;
    };

    std::array<Seen, 8> Casts{};
    std::size_t Next = 0;
};

// True, and kept, when this cast was not counted yet. startMs is the clock less the bar's elapsed time, which a
// pushback moves: toleranceMs apart is still the same cast
inline bool NewCast(CastMemory& memory, std::uint64_t caster, std::uint32_t spell, std::uint32_t startMs,
                    std::uint32_t toleranceMs)
{
    for (CastMemory::Seen& seen : memory.Casts)
    {
        std::uint32_t const gap = startMs > seen.StartMs ? startMs - seen.StartMs : seen.StartMs - startMs;
        if (seen.Caster == caster && seen.Spell == spell && gap <= toleranceMs)
        {
            seen.StartMs = startMs;
            return false;
        }
    }

    memory.Casts[memory.Next] = {caster, spell, startMs};
    memory.Next = (memory.Next + 1) % memory.Casts.size();
    return true;
}

// True when value reaches line from below. It counts again only after value has been under rearm
inline bool CrossedUp(bool& above, float value, float line, float rearm)
{
    if (above)
    {
        above = value >= rearm;
        return false;
    }

    above = value >= line;
    return above;
}

// The two samples every side counts (Occasion::Update), at most once per SAMPLE_MS
constexpr std::uint32_t SAMPLE_MS = 1000;
constexpr std::uint32_t SAMPLE_GAP_MAX_MS =
    2000;                                    // a longer gap between two samples (a death, the gates) counts as this
constexpr float MELEE_SAMPLE_YARDS = 30.0f;  // meleeDistX10: the nearest melee on the bot within this
constexpr float MELEE_NEAR_YARDS = 8.0f;     // meleeNearMs: near is within this
constexpr float PARTNER_YARDS = 40.0f;       // partners further away are not watched (out of heal range)

struct MeleeSample
{
    bool Counted = false;
    std::uint32_t DistX10 = 0;
    std::uint32_t NearMs = 0;  // the time since the last sample while the melee is near
};

// nearestYards: the nearest enemy melee that targets the bot, controlled or not; lastMs 0: the first sample
inline MeleeSample TakeMeleeSample(std::uint32_t lastMs, float nearestYards, std::uint32_t nowMs)
{
    MeleeSample sample;
    if (nearestYards > MELEE_SAMPLE_YARDS)
        return sample;

    sample.Counted = true;
    sample.DistX10 = static_cast<std::uint32_t>(std::max(nearestYards, 0.0f) * 10.0f + 0.5f);
    if (nearestYards <= MELEE_NEAR_YARDS)
        sample.NearMs = lastMs ? std::min(nowMs - lastMs, SAMPLE_GAP_MAX_MS) : SAMPLE_MS;

    return sample;
}

// A partner as a healer's sample sees it
struct Partner
{
    std::uint64_t Guid = 0;
    bool Alive = false;
    float Yards = 0.0f;
    float HealthPct = 100.0f;
};

// The partners worth a ray, in the order to test them: alive, within PARTNER_YARDS, the most hurt first. keepGuid (the
// partner out of sight at the last sample) goes first while it is still watched
inline void OrderPartners(std::vector<Partner>& partners, std::uint64_t keepGuid = 0)
{
    partners.erase(std::remove_if(partners.begin(), partners.end(), [](Partner const& partner)
                                  { return !partner.Alive || partner.Yards > PARTNER_YARDS; }),
                   partners.end());
    std::stable_sort(partners.begin(), partners.end(),
                     [](Partner const& a, Partner const& b) { return a.HealthPct < b.HealthPct; });
    if (!keepGuid)
        return;

    auto const kept = std::find_if(partners.begin(), partners.end(),
                                   [keepGuid](Partner const& partner) { return partner.Guid == keepGuid; });
    if (kept != partners.end())
        std::rotate(partners.begin(), kept, kept + 1);
}

// What one sample adds to partnerLosLostMs: the time since the last one while a partner was out of sight there
inline std::uint32_t LostSightMs(bool partnerLost, std::uint32_t lastMs, std::uint32_t nowMs)
{
    return partnerLost && lastMs ? std::min(nowMs - lastMs, SAMPLE_GAP_MAX_MS) : 0;
}

// A bot that died counts as 0, also when the core revived it before the read
inline EndState MakeEndState(std::uint32_t health, std::uint32_t maxHealth, std::uint32_t mana, std::uint32_t maxMana,
                             bool died)
{
    return {true, died ? 0 : health, maxHealth, died ? 0 : mana, maxMana};
}

// The time of a death (or a first occasion) in the fight: elapsedMs is the length of the fight now, and stamp and now
// are the server clock
inline std::uint32_t DeathMs(std::uint32_t stamp, std::uint32_t now, std::uint32_t elapsedMs)
{
    std::uint32_t const ago = now - stamp;
    return ago < elapsedMs ? elapsedMs - ago : 0;
}

// A bot out of the world in a running fight: a loading screen passes, so only more checks than this in a row count
constexpr std::uint32_t ABSENT_CHECKS_MAX = 2;

enum class Presence : std::uint8_t
{
    There,
    Away,  // nothing is judged on this check: its side is not beaten
    Gone   // the fight has failed
};

// One check of a bot; checks counts those in a row that found it out of the world
inline Presence CheckPresence(bool inWorld, std::uint32_t& checks)
{
    checks = inWorld ? 0 : checks + 1;
    return inWorld ? Presence::There : checks > ABSENT_CHECKS_MAX ? Presence::Gone : Presence::Away;
}

// The mean length of a world tick of the fight; 0 = no tick was counted
inline std::uint32_t MeanTickMs(std::uint32_t sumMs, std::uint32_t ticks)
{
    return ticks ? (sumMs + ticks / 2) / ticks : 0;
}

// The margin of side ('A' or 'B'): the winners' health left over their full health, negative for the losers and 0 for
// a draw. winners holds the end states of the winning side. No value: the fight has no result, or a winner's health was
// not read
inline std::optional<double> Margin(char side, std::string const& winnerSide, bool draw,
                                    std::vector<EndState> const& winners)
{
    if (winnerSide != "A" && winnerSide != "B")
        return draw ? std::optional<double>(0.0) : std::nullopt;

    double health = 0.0;
    double full = 0.0;
    for (EndState const& end : winners)
    {
        if (!end.Read)
            return std::nullopt;

        health += end.Health;
        full += end.MaxHealth;
    }

    if (full <= 0.0)
        return std::nullopt;

    double const left = health / full;
    return winnerSide[0] == side || left == 0.0 ? left : -left;
}

// The 1-based order of a death among all deaths of the match
inline std::uint32_t DeathOrder(std::uint32_t sequence, std::vector<std::uint32_t> const& all)
{
    return 1 + static_cast<std::uint32_t>(
                   std::count_if(all.begin(), all.end(), [sequence](std::uint32_t other) { return other < sequence; }));
}

// "health":..,"maxHealth":..,"mana":..,"maxMana":..
inline std::string EndStateJson(EndState const& end)
{
    auto const number = [&end](std::uint32_t value) { return end.Read ? std::to_string(value) : std::string("null"); };
    return "\"health\":" + number(end.Health) + ",\"maxHealth\":" + number(end.MaxHealth) +
           ",\"mana\":" + number(end.Mana) + ",\"maxMana\":" + number(end.MaxMana);
}

// "deathTimes":[{"ms":..,"order":..}]; all holds the sequences of every death of the match
inline std::string DeathsJson(std::vector<Death> const& deaths, std::vector<std::uint32_t> const& all)
{
    std::string json = "\"deathTimes\":[";
    for (Death const& death : deaths)
    {
        if (json.back() != '[')
            json += ',';

        json += "{\"ms\":" + std::to_string(death.Ms) +
                ",\"order\":" + std::to_string(DeathOrder(death.Sequence, all)) + "}";
    }

    return json + "]";
}

// "occasions":{"<kind>":{"n":..,"firstMs":..}}: every kind, firstMs null where it never happened
template <std::size_t N>
std::string OccasionsJson(std::array<char const*, N> const& names, std::array<OccasionFact, N> const& facts)
{
    std::string json = "\"occasions\":{";
    for (std::size_t index = 0; index < N; ++index)
    {
        OccasionFact const& fact = facts[index];
        if (index)
            json += ',';

        json += std::string("\"") + names[index] + "\":{\"n\":" + std::to_string(fact.Count) +
                ",\"firstMs\":" + (fact.Count ? std::to_string(fact.FirstMs) : std::string("null")) + "}";
    }

    return json + "}";
}

// "margin":0.4120 or "margin":null
inline std::string MarginJson(std::optional<double> margin)
{
    if (!margin)
        return "\"margin\":null";

    char text[32];
    std::snprintf(text, sizeof(text), "%.4f", *margin);
    return std::string("\"margin\":") + text;
}

// "level":..,"tickMs":..,"fast":..; 0 = unknown, written as null
inline std::string MatchJson(std::uint32_t level, std::uint32_t tickMs, bool fast)
{
    auto const number = [](std::uint32_t value) { return value ? std::to_string(value) : std::string("null"); };
    return "\"level\":" + number(level) + ",\"tickMs\":" + number(tickMs) + ",\"fast\":" + (fast ? "true" : "false");
}
}  // namespace PvpTestRecordRules

#endif
