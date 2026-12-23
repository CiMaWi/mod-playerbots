/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HEALRULES_H
#define _PLAYERBOT_HEALRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <tuple>

#include "ItemSituation.h"
#include "ItemSpendRules.h"

// The patient (combat-foundation CF18a, design 3.5, CF.266 to CF.270, I-D15), free of core objects so
// tests/heal-rules-selftest.cpp proves it offline. A member's tier is that of its predicted health (health plus the
// seen heals under way, capped at 100 %), one tier more urgent while it is in danger (under DANGER_SECONDS to live,
// or the flag carrier below Medium); pets one tier milder and never bumped. The pick is the least member under
// (effective tier, time to live, predicted %, distance, guid), a total order (I-D15). A heal under way is stopped when
// its target needs less than a quarter of it and is not in danger; a target that needs nothing always.
namespace HealRules
{
constexpr float DANGER_SECONDS = 6.0f;          // [E DE 3.5] under this to live a member counts one tier more urgent
constexpr std::int64_t STOP_SHARE_DIVISOR = 4;  // [E DE 3.5] stop when the target needs less than 1/4 of the heal
constexpr std::uint32_t DAMAGE_WINDOW_SECONDS = 5;  // [E DE 3.5] damage taken is summed over this many 1 s buckets

// Most urgent first; Topped is below 100 %, a member at 100 % or more is no patient
enum class Tier : std::uint8_t
{
    Critical,
    Low,
    Medium,
    AlmostFull,
    Topped
};

// The config bars, in percent (CriticalHealth, LowHealth, MediumHealth, AlmostFullHealth), ascending
struct Bars
{
    float critical{25.0f};
    float low{45.0f};
    float medium{65.0f};
    float almostFull{85.0f};
};

// A tier's upper bar (Topped: 100) and lower bar (Critical: 0)
inline float UpperBar(Tier tier, Bars const& bars)
{
    switch (tier)
    {
        case Tier::Critical:
            return bars.critical;
        case Tier::Low:
            return bars.low;
        case Tier::Medium:
            return bars.medium;
        case Tier::AlmostFull:
            return bars.almostFull;
        default:
            return 100.0f;
    }
}

inline float LowerBar(Tier tier, Bars const& bars)
{
    return tier == Tier::Critical ? 0.0f : UpperBar(static_cast<Tier>(static_cast<std::uint8_t>(tier) - 1), bars);
}

// Health plus the heals under way, in percent of the maximum, capped at 100; no maximum: 0
inline float PredictedPct(std::uint32_t health, std::uint32_t incoming, std::uint32_t maxHealth)
{
    if (!maxHealth)
        return 0.0f;
    std::uint64_t const sum = static_cast<std::uint64_t>(health) + incoming;
    return std::min(100.0f, 100.0f * static_cast<float>(sum) / static_cast<float>(maxHealth));
}

// The tier of a predicted percent below 100
inline Tier TierOf(float predictedPct, Bars const& bars)
{
    if (predictedPct < bars.critical)
        return Tier::Critical;
    if (predictedPct < bars.low)
        return Tier::Low;
    if (predictedPct < bars.medium)
        return Tier::Medium;
    if (predictedPct < bars.almostFull)
        return Tier::AlmostFull;
    return Tier::Topped;
}

// The bump's test, also the stop's "in danger": under DANGER_SECONDS to live, or the flag carrier below Medium
inline bool InDanger(float ttl, bool carrier, float predictedPct, Bars const& bars)
{
    return ttl < DANGER_SECONDS || (carrier && predictedPct < bars.medium);
}

// The percent the four party member health triggers compare (CF.270): the predicted percent held inside the
// effective tier's band, so `urgency < bar` holds for exactly the bars above the effective tier
inline float Urgency(float predictedPct, Tier eff, Bars const& bars)
{
    float const lower = LowerBar(eff, bars);
    float const upper = std::max(lower, UpperBar(eff, bars) - 1.0f);  // an empty band (bars 1 apart or less): lower
    return std::clamp(predictedPct, lower, upper);
}

// Seconds to live at the larger of the measured and the expected loss (health points a second); no loss:
// NO_LOSS_SECONDS (CF.267)
inline float TimeToLive(std::uint32_t health, float measuredPerSecond, float expectedPerSecond)
{
    float const measured = std::isfinite(measuredPerSecond) ? std::max(measuredPerSecond, 0.0f) : 0.0f;
    float const expected = std::isfinite(expectedPerSecond) ? std::max(expectedPerSecond, 0.0f) : 0.0f;
    return ItemUse::SpendDetail::LiveSeconds(static_cast<float>(health), std::max(measured, expected));
}

// One attacker's strength against the member it hits (CF17a's: rank, level against the member's)
inline float AttackerStrength(ItemUse::Rank rank, std::uint8_t attackerLevel, std::uint8_t memberLevel)
{
    ItemUse::NearUnit unit;
    unit.rank = rank;
    unit.level = attackerLevel;
    return ItemUse::SpendDetail::Strength(unit, memberLevel);
}

// The expected loss in health points a second of the attackers' summed strength: a normal enemy of the member's level
// takes it from full to dead in KILLED_SECONDS
inline float ExpectedLossPerSecond(float strengthSum, std::uint32_t maxHealth)
{
    return std::max(strengthSum, 0.0f) / ItemUse::KILLED_SECONDS * static_cast<float>(maxHealth);
}

// Damage taken over the last DAMAGE_WINDOW_SECONDS, in 1 s buckets by the clock's second (the current one partly)
class DamageWindow
{
public:
    void Add(std::uint64_t nowMs, std::uint32_t amount)
    {
        std::uint64_t const second = nowMs / 1000;
        Bucket& bucket = _buckets[second % DAMAGE_WINDOW_SECONDS];
        if (bucket.second != second)
            bucket = Bucket{second, 0};
        bucket.amount += amount;
    }

    std::uint64_t Sum(std::uint64_t nowMs) const
    {
        std::uint64_t const second = nowMs / 1000;
        std::uint64_t sum = 0;
        for (Bucket const& bucket : _buckets)
            if (bucket.second <= second && second - bucket.second < DAMAGE_WINDOW_SECONDS)
                sum += bucket.amount;
        return sum;
    }

    float PerSecond(std::uint64_t nowMs) const
    {
        return static_cast<float>(Sum(nowMs)) / static_cast<float>(DAMAGE_WINDOW_SECONDS);
    }

private:
    struct Bucket
    {
        std::uint64_t second{std::numeric_limits<std::uint64_t>::max()};  // never the current second before a write
        std::uint64_t amount{0};
    };
    std::array<Bucket, DAMAGE_WINDOW_SECONDS> _buckets{};
};

// A candidate as the pick reads it; the game reads apply the bounds, the focus list and the immune skip before
struct Member
{
    std::uint64_t guid{0};
    std::uint32_t health{0};
    std::uint32_t maxHealth{0};
    std::uint32_t incoming{0};  // the seen heals under way at it
    float ttl{ItemUse::NO_LOSS_SECONDS};
    float distance{0.0f};
    bool carrier{false};  // the battleground flag carrier
    bool pet{false};      // a pet or charmed unit: a patient only below Medium, one tier milder, never bumped
};

// The pick's facts (CF.270); found false: no patient (effective tier Topped, urgency 100: no trigger, can wait)
struct Patient
{
    std::uint64_t guid{0};
    Tier tier{Tier::Topped};
    Tier eff{Tier::Topped};
    float urgency{100.0f};
    float ttl{ItemUse::NO_LOSS_SECONDS};
    float predicted{100.0f};
    float distance{0.0f};
    bool pet{false};  // a pet or charmed unit (CF.324: never a draw)
    bool found{false};
};

// The member's facts; found false when it is no patient (dead, no maximum, 100 % predicted, a pet at Medium or above)
inline Patient Classify(Member const& member, Bars const& bars)
{
    Patient patient;
    if (!member.health || !member.maxHealth)
        return patient;
    float const predicted = PredictedPct(member.health, member.incoming, member.maxHealth);
    if (predicted >= 100.0f || (member.pet && predicted >= bars.medium))
        return patient;

    float const ttl =
        std::isnan(member.ttl) ? ItemUse::NO_LOSS_SECONDS : std::clamp(member.ttl, 0.0f, ItemUse::NO_LOSS_SECONDS);
    Tier const tier = TierOf(predicted, bars);
    std::uint8_t eff = static_cast<std::uint8_t>(tier);
    if (member.pet)
        eff = std::min(static_cast<std::uint8_t>(eff + 1), static_cast<std::uint8_t>(Tier::Topped));
    else if (eff > 0 && InDanger(ttl, member.carrier, predicted, bars))
        --eff;

    patient.guid = member.guid;
    patient.tier = tier;
    patient.eff = static_cast<Tier>(eff);
    patient.urgency = Urgency(predicted, patient.eff, bars);
    patient.ttl = ttl;
    patient.predicted = predicted;
    patient.distance = std::isnan(member.distance) ? 0.0f : member.distance;
    patient.pet = member.pet;
    patient.found = true;
    return patient;
}

// I-D15's order: a is healed before b
inline bool Before(Patient const& a, Patient const& b)
{
    return std::tie(a.eff, a.ttl, a.predicted, a.distance, a.guid) <
           std::tie(b.eff, b.ttl, b.predicted, b.distance, b.guid);
}

// The patient: the least member under Before; none found when no member is a patient
inline Patient Pick(std::span<Member const> members, Bars const& bars)
{
    Patient best;
    for (Member const& member : members)
    {
        Patient const patient = Classify(member, bars);
        if (patient.found && (!best.found || Before(patient, best)))
            best = patient;
    }
    return best;
}

// CF.324's bounds of a draw: no pet or charmed unit (its owner brings it back), and beyond contact (a member the healer
// touches no step shows)
inline bool MayDraw(Patient const& unseen, float contact)
{
    return unseen.found && !unseen.pet && unseen.distance > contact;
}

// Of the members the pick skipped by sight alone it keeps the most urgent that may draw (KC32): a pet, a charmed unit
// or a member at contact hides no less urgent member
inline bool KeepsUnseen(Patient const& unseen, Patient const& kept, float contact)
{
    return MayDraw(unseen, contact) && (!kept.found || Before(unseen, kept));
}

// CF.324's draw: the unseen member the pick kept draws the heal reach when he comes before the patient (or there is
// none), in a fight only (KC32): the heal reach is a row of the combat tables, so out of a fight nobody walks to him
inline bool Draws(bool fighting, Patient const& unseen, Patient const& patient, float contact)
{
    return fighting && MayDraw(unseen, contact) && (!patient.found || Before(unseen, patient));
}

// A heal reach whose order was refused as a repeat of the last move, or because that move still runs, walks as long as
// that move is its own and the bot moves (KC32): no failed reach. ownMoveMs: when it ordered its last move, 0 for none
inline bool ReachWalks(bool heldByLastMove, std::uint32_t ownMoveMs, std::uint32_t lastMoveMs, bool moving)
{
    return heldByLastMove && ownMoveMs && ownMoveMs == lastMoveMs && moving;
}

// CF14d's yield (CF.153 (3)): the patient can wait while its effective tier is Medium or milder
inline bool CanWait(Patient const& patient) { return patient.eff >= Tier::Medium; }

// A single-target heal with a cast time in preparation, at its unit target (CF.269)
struct StopInput
{
    std::uint32_t health{0};
    std::uint32_t maxHealth{0};
    std::uint32_t othersIncoming{0};  // the others' seen heals under way at the target, the own cast excluded
    std::uint32_t ownAmount{0};       // the own heal's amount
    float ttl{ItemUse::NO_LOSS_SECONDS};
    bool carrier{false};
    bool channel{false};
};

// The health the target lacks after the others' heals; 0 or less: it needs nothing
inline std::int64_t Need(StopInput const& in)
{
    return static_cast<std::int64_t>(in.maxHealth) - in.health - in.othersIncoming;
}

// Stop the heal: never a channel; always when the target needs nothing; else when it needs less than a quarter of the
// heal and is not in danger
inline bool StopHeal(StopInput const& in, Bars const& bars)
{
    if (in.channel)
        return false;
    std::int64_t const need = Need(in);
    if (need <= 0)
        return true;
    if (InDanger(in.ttl, in.carrier, PredictedPct(in.health, in.othersIncoming, in.maxHealth), bars))
        return false;
    return STOP_SHARE_DIVISOR * need < static_cast<std::int64_t>(in.ownAmount);
}
}  // namespace HealRules

#endif
