/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REGROUPRULES_H
#define PLAYERBOTS_REGROUPRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

// PvP survival (VR9): when a bot in trouble and its healer close up in a fight that goes on, when that ends, and who of
// the two walks. Pure: the game side reads the facts and walks
namespace RegroupRules
{
constexpr float TROUBLE_SECONDS = 8.0f;        // it begins under this
constexpr float SAFE_SECONDS = 12.0f;          // and ends above this
constexpr float HEAL_YARDS = 35.0f;            // a heal reaches this far, a step less
constexpr float ARRIVAL_SPARE_SECONDS = 0.5f;  // the bot lives this much longer than the walk
constexpr float PROGRESS_YARDS = 1.0f;
constexpr std::uint32_t HOLD_MS = 2000;    // it lasts at least this long
constexpr std::uint32_t SEEN_MS = 1000;    // the healer in sight and reach this long: it worked
constexpr std::uint32_t STALL_MS = 2000;   // no way made for this long
constexpr std::uint32_t REFUSE_MS = 8000;  // no new one after a failure

struct Facts
{
    std::uint32_t nowMs = 0;
    float liveS = 3600.0f;
    bool burstOn = false;      // an enemy with a big damage buff up is on the bot
    bool healer = false;       // a mate who heals lives and can act
    bool healerSees = false;   // a sight line between the two
    float healerYards = 0.0f;  // the way between them
    float walkSeconds = 0.0f;  // until the heal reaches, by the mover's speed
    bool held = false;         // the mover is rooted or stunned: time without progress does not count
    bool killInReach = false;  // the bot's target dies in a moment and the bot can hit it
    bool flees = false;        // the open-world flight runs
};

enum class End : std::uint8_t
{
    None = 0,
    Reached,  // the healer reaches the bot and it is out of trouble, or has a second of sight
    Healer,   // he died or is held
    Stalled,  // no way made
    Kill,     // the target falls first
    Flight,   // the bot leaves the fight
    Count
};

constexpr std::string_view Word(End end)
{
    constexpr std::string_view WORDS[] = {"none", "reached", "healer", "stalled", "kill", "flight"};
    static_assert(sizeof(WORDS) / sizeof(WORDS[0]) == static_cast<std::size_t>(End::Count));
    return end < End::Count ? WORDS[static_cast<std::size_t>(end)] : std::string_view("none");
}

// The healer can heal the bot from where he stands
constexpr bool Reaches(Facts const& facts) { return facts.healerSees && facts.healerYards <= HEAL_YARDS; }

class State
{
public:
    // Each look of the bot; true while they close up
    bool Step(Facts const& facts)
    {
        if (!_on)
        {
            if (Begins(facts))
                Begin(facts);
            return _on;
        }
        if (End const end = EndOf(facts); end != End::None)
            Close(end, facts.nowMs);
        return _on;
    }

    bool On() const { return _on; }
    End LastEnd() const { return _end; }

private:
    bool Begins(Facts const& facts) const
    {
        if (facts.flees || !facts.healer || Reaches(facts) || facts.killInReach)
            return false;
        if (_refused && static_cast<std::int32_t>(_refuseUntilMs - facts.nowMs) > 0)
            return false;
        return (facts.liveS < TROUBLE_SECONDS || facts.burstOn) &&
               facts.walkSeconds + ARRIVAL_SPARE_SECONDS < facts.liveS;
    }

    void Begin(Facts const& facts)
    {
        _on = true;
        _end = End::None;
        _refused = false;
        _seen = false;
        _sinceMs = _progressMs = facts.nowMs;
        _bestYards = facts.healerYards;
    }

    End EndOf(Facts const& facts)
    {
        if (facts.flees)
            return End::Flight;
        if (!facts.healer)
            return End::Healer;
        bool const reaches = Reaches(facts);
        if (reaches && !_seen)
            _seenMs = facts.nowMs;
        _seen = reaches;
        if (facts.held || reaches || facts.healerYards <= _bestYards - PROGRESS_YARDS)
        {
            _progressMs = facts.nowMs;
            _bestYards = std::min(_bestYards, facts.healerYards);
        }
        if (facts.nowMs - _sinceMs < HOLD_MS)
            return End::None;
        if (reaches && facts.liveS > SAFE_SECONDS && facts.nowMs - _seenMs >= SEEN_MS)
            return End::Reached;
        if (facts.killInReach)
            return End::Kill;
        return facts.nowMs - _progressMs >= STALL_MS ? End::Stalled : End::None;
    }

    void Close(End end, std::uint32_t nowMs)
    {
        _on = false;
        _end = end;
        _refused = end == End::Healer || end == End::Stalled;
        _refuseUntilMs = nowMs + REFUSE_MS;
    }

    bool _on = false;
    bool _refused = false;
    bool _seen = false;
    End _end = End::None;
    std::uint32_t _sinceMs = 0;
    std::uint32_t _seenMs = 0;
    std::uint32_t _progressMs = 0;
    std::uint32_t _refuseUntilMs = 0;
    float _bestYards = 0.0f;
};

// One of the two walks: the one no melee enemy is on. Both or neither: the patient, who gains the way in any case
constexpr bool PatientWalks(bool patientUnderMelee, bool healerUnderMelee)
{
    return !(patientUnderMelee && !healerUnderMelee);
}
}  // namespace RegroupRules

#endif
