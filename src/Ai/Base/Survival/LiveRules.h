/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LIVERULES_H
#define PLAYERBOTS_LIVERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// PvP survival (VR1, VR2): how fast a unit loses its life in a fight with enemy players, free of core objects so
// tests/live-rules-selftest.cpp proves it. The loss is the damage taken with what absorbs took, so a heal or a shield
// hides nothing. Before the first damage the loss is expected from who is on the unit. Against creatures alone only the
// protection of a mate reads this, once he was hit (KE.3). All clocks are getMSTime's: differences are unsigned, so its
// wrap is harmless.
namespace LiveRules
{
constexpr std::uint32_t WINDOW_MS = 5000;  // the damage is kept this long
constexpr std::uint32_t BUCKET_MS = 250;
constexpr std::uint32_t BURST_MS = 2000;          // the short window
constexpr float SPAN_LEAST_S = 2.5f;              // damage is never read as faster than spread over this
constexpr std::uint32_t EXPECTED_FULL_MS = 3000;  // the expected loss counts in full this long, or to the first hit
constexpr float EXPECTED_LATER = 0.5f;            // its weight afterwards, while nothing is measured
constexpr float UNHURT_PCT = 85.0f;               // at this health or above a lull is no danger
constexpr std::uint32_t NEWCOMER_MS = 3000;       // an enemy who joins late counts as expected this long
constexpr float NO_LOSS_SECONDS = 3600.0f;        // nothing takes health
constexpr float KILLED_SECONDS = 40.0f;           // an enemy of strength 1 kills from full health in this
constexpr float WAITING_SHARE = 0.5f;             // an enemy of the fight not on the unit, against one that is

// What a unit lost over the last seconds
struct Loss
{
    float perSecond = 0.0f;      // health points a second, absorbs included
    float physicalShare = 0.0f;  // of the window's damage, 0..1; read only when measured
    bool measured = false;       // some damage lies in the window
};

// The damage of the last WINDOW_MS in buckets of BUCKET_MS
class LossWindow
{
public:
    void Add(std::uint32_t nowMs, std::uint32_t amount, bool physical)
    {
        if (!amount)
            return;
        std::uint32_t const serial = nowMs / BUCKET_MS;
        Bucket& bucket = _buckets[serial % BUCKETS];
        if (!bucket.used || bucket.startMs != serial * BUCKET_MS)
            bucket = Bucket{serial * BUCKET_MS, 0, 0, true};
        (physical ? bucket.physical : bucket.other) += amount;
    }

    Loss Read(std::uint32_t nowMs) const
    {
        float physical = 0.0f;
        float other = 0.0f;
        float burst = 0.0f;
        std::uint32_t oldestMs = 0;
        for (Bucket const& bucket : _buckets)
        {
            std::uint32_t const ageMs = nowMs - bucket.startMs;
            if (!bucket.used || ageMs >= WINDOW_MS)
                continue;
            physical += static_cast<float>(bucket.physical);
            other += static_cast<float>(bucket.other);
            if (ageMs < BURST_MS)
                burst += static_cast<float>(bucket.physical) + static_cast<float>(bucket.other);
            oldestMs = std::max(oldestMs, ageMs);
        }
        Loss loss;
        float const sum = physical + other;
        if (sum <= 0.0f)
            return loss;
        float const spanS = std::max(static_cast<float>(oldestMs) / 1000.0f, SPAN_LEAST_S);
        loss.perSecond = std::max(sum / spanS, burst / SPAN_LEAST_S);
        loss.physicalShare = physical / sum;
        loss.measured = true;
        return loss;
    }

    // A hit in a bucket that began after the time
    bool HitSince(std::uint32_t sinceMs) const
    {
        return std::any_of(_buckets.begin(), _buckets.end(), [sinceMs](Bucket const& bucket)
                           { return bucket.used && static_cast<std::int32_t>(bucket.startMs - sinceMs) > 0; });
    }

private:
    static constexpr std::size_t BUCKETS = WINDOW_MS / BUCKET_MS;

    struct Bucket
    {
        std::uint32_t startMs = 0;
        std::uint32_t physical = 0;
        std::uint32_t other = 0;
        bool used = false;
    };
    std::array<Bucket, BUCKETS> _buckets{};
};

// The enemies on one unit as the expected loss reads them; strengths are ItemUse::SpendDetail::Strength's
struct Threat
{
    float on = 0.0f;         // the free enemies on the unit
    float waiting = 0.0f;    // the fight's other enemies
    float newcomers = 0.0f;  // those of `on` who joined after the fight's start (Newcomers)
    float group = 1.0f;      // the members who share the waiting ones
    std::uint32_t fightAgeMs = 0;
    bool hit = false;  // the unit was hit in this fight
    float healthPct = 100.0f;
};

// The expected loss as a share of the unit's full health a second
inline float ExpectedShare(float strengthOn, float strengthWaiting, float group)
{
    return (std::max(strengthOn, 0.0f) + WAITING_SHARE * std::max(strengthWaiting, 0.0f) / std::max(group, 1.0f)) /
           KILLED_SECONDS;
}

// The loss as a share of the full health a second: the measured one, else the expected one; a newcomer's own share is
// added to either, for his damage is not measured yet
inline float LossShare(float measuredShare, Threat const& threat)
{
    bool const unhurt = threat.healthPct >= UNHURT_PCT;
    float const joins = unhurt ? 0.0f : ExpectedShare(threat.newcomers, 0.0f, 1.0f);
    if (std::isfinite(measuredShare) && measuredShare > 0.0f)
        return measuredShare + joins;
    if (!threat.hit && threat.fightAgeMs < EXPECTED_FULL_MS)
        return ExpectedShare(threat.on, threat.waiting, threat.group);
    if (unhurt)
        return 0.0f;
    float const settled = std::max(threat.on - threat.newcomers, 0.0f);
    return EXPECTED_LATER * ExpectedShare(settled, threat.waiting, threat.group) + joins;
}

// Seconds a health share lasts at a loss share a second
inline float Seconds(float health, float lossShare)
{
    if (health <= 0.0f)
        return 0.0f;
    return lossShare > 0.0f ? std::min(health / lossShare, NO_LOSS_SECONDS) : NO_LOSS_SECONDS;
}

// A direct heal under way, as its cast bar shows it
struct Landing
{
    float share = 0.0f;  // of the target's full health
    float inS = 0.0f;    // until it lands
};

// The heals under way at one unit, soonest first
struct Landings
{
    std::array<Landing, 8> list{};
    std::size_t count = 0;

    void Add(Landing const& heal)
    {
        if (count >= list.size() || !(heal.share > 0.0f))
            return;
        std::size_t at = count++;
        for (; at > 0 && list[at - 1].inS > heal.inS; --at)
            list[at] = list[at - 1];
        list[at] = heal;
    }
    Landing const* begin() const { return list.data(); }
    Landing const* end() const { return list.data() + count; }
};

// The seconds to live with the heals that land before the unit would die, in the order they land
inline float SecondsHealed(float health, float lossShare, Landings const& heals)
{
    if (lossShare <= 0.0f || health <= 0.0f)
        return Seconds(health, lossShare);
    float left = health;  // the health at time 0 that lasts as long as the life so far
    for (Landing const& heal : heals)
    {
        if (heal.inS >= left / lossShare)
            break;
        // no heal lifts the unit over its full health
        left += std::clamp(1.0f - (left - heal.inS * lossShare), 0.0f, std::max(heal.share, 0.0f));
    }
    return Seconds(left, lossShare);
}

// One fight with players as its bot saw it: its start, its first hit and who came at the bot when
class PlayerFight
{
public:
    // Each sample: `fighting` is a fight with a player in it, `measured` the bot's window holding damage
    void Step(std::uint32_t nowMs, bool fighting, bool measured)
    {
        if (!fighting)
        {
            _on = false;
            return;
        }
        if (!_on)
        {
            *this = PlayerFight{};
            _startMs = nowMs;
        }
        _on = true;
        _hit = _hit || measured;
    }

    // An enemy on the bot; true while he is a newcomer: first seen on the bot after the fight's first seconds, and
    // less than NEWCOMER_MS ago. Once per enemy and fight, so one who leaves and returns is none
    bool Joins(std::uint32_t nowMs, std::uint64_t enemy)
    {
        for (std::size_t i = 0; i < _count; ++i)
            if (_seen[i].enemy == enemy)
                return _seen[i].late && nowMs - _seen[i].ms < NEWCOMER_MS;
        if (_count >= _seen.size())
            return false;
        bool const late = nowMs - _startMs >= EXPECTED_FULL_MS;
        _seen[_count++] = Seen{enemy, nowMs, late};
        return late;
    }

    void SawHealer() { _healer = true; }

    bool On() const { return _on; }
    bool Hit() const { return _hit; }
    bool Healer() const { return _healer; }
    std::uint32_t AgeMs(std::uint32_t nowMs) const { return _on ? nowMs - _startMs : 0; }

private:
    struct Seen
    {
        std::uint64_t enemy = 0;
        std::uint32_t ms = 0;
        bool late = false;
    };
    std::array<Seen, 16> _seen{};
    std::size_t _count = 0;
    std::uint32_t _startMs = 0;
    bool _on = false;
    bool _hit = false;
    bool _healer = false;
};
}  // namespace LiveRules

#endif
