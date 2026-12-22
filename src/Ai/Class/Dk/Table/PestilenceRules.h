/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PESTILENCERULES_H
#define PLAYERBOTS_PESTILENCERULES_H

#include <cstdint>

// When Pestilence has something to spread (class combat KC20d-1, KC.251): one blood rune puts the target's two diseases
// on every enemy round it, so it pays from the second enemy on, but only while one of them lacks a disease. Pure:
// DKTriggers.cpp reads the units, the selftest spec-death-knight decides them
namespace deathknight::PestilenceRules
{
#ifdef PESTILENCE_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : std::uint8_t
{
    None,
    OthersIgnored  // the others' diseases are not read: the spell is repeated for nothing
};

inline Mutant mutant = Mutant::None;
#endif

// A disease with less left on the target is not worth spreading
constexpr std::int32_t SPREAD_LEFT_MS = 3000;
// An enemy this low dies before a spread disease has done its work
constexpr float SPREAD_HEALTH_PCT = 30.0f;

// The bot's own diseases on a unit, in ms left (0: not there)
struct Diseases
{
    std::int32_t frostFeverMs = 0;
    std::int32_t bloodPlagueMs = 0;
};

// The target carries both, long enough
constexpr bool Carries(Diseases const& target)
{
    return target.frostFeverMs >= SPREAD_LEFT_MS && target.bloodPlagueMs >= SPREAD_LEFT_MS;
}

// Another attacker, as the rule reads it
struct Other
{
    Diseases diseases;
    bool takesFrostFever = true;  // not immune to it: a disease that never lands is not missing
    bool takesBloodPlague = true;
    bool inRadius = false;  // within the spell's radius of the target
    float healthPct = 100.0f;
};

inline bool Wants(Other const& other)
{
    bool lacks = (other.takesFrostFever && other.diseases.frostFeverMs <= 0) ||
                 (other.takesBloodPlague && other.diseases.bloodPlagueMs <= 0);
#ifdef PESTILENCE_MUTANTS
    if (mutant == Mutant::OthersIgnored)
        lacks = true;
#endif
    return lacks && other.inRadius && other.healthPct > SPREAD_HEALTH_PCT;
}
}  // namespace deathknight::PestilenceRules

#endif
