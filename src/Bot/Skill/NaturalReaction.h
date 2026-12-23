/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NATURALREACTION_H
#define _PLAYERBOT_NATURALREACTION_H

#include <algorithm>
#include <array>
#include <cmath>

#include "Define.h"
#include "NaturalReactionConfig.h"
#include "SplitMix64.h"
#include "TacticGate.h"

// Natural reaction times and attention (Playerbots.Natural.Reaction.*): the curves and the prices. A reaction is
// log-normal with a median and a spread lerped over skill, at least MinMs, drawn from a hash through the inverse normal
// CDF (no generator state). An event behind the bot (outside its view cone) costs a penalty, and so does a change of
// focus from another category. What an event is, when it is due and whether its answer may go: Reaction.h.
// Pure functions: no bots, no config singleton, so tests/tactics-selftest (suite reaction) drives them with synthetic
// hashes, skills and times. PlayerbotAI::SetPvpSkill caches a ReactionState per bot. Hidden like the skill: only GM
// commands show them.
// Reaction types: a choice costs a Hick's-law price per doubling of the real options (Wisdom), a predicted event (the
// opponent memory's) a shorter draw (Foresight), other open events a load penalty and a miss share (Focus, which keeps
// them off the most important one), a hard button its ease price (Dexterity) and a decision its thinking time (Wisdom:
// shortcut or deep check). SetPvpSkill caches the prices per bot in a ReactionTypeState. Also here: the queue-like
// follow-up after the bot's own cast or GCD, the busy bot's interrupt rules and the per-match OpponentMemory.

// Per bot, cached by SetPvpSkill: ln(median) and sigma of the reaction time at the bot's skill
struct ReactionState
{
    float Mu = 0.0f;
    float Sigma = 0.0f;
};

// Per bot, cached by SetPvpSkill from its attributes: the prices of G0h3's parts (all 0 at skill 0: full ability).
// Changed prices reach a bot at its next skill load.
struct ReactionTypeState
{
    float HickMsPerDoubling = 0.0f;
    uint32 LoadMsPerEvent = 0;
    uint32 LoadMissPercentPerEvent = 0;
    float LoadTopProtect = 0.0f;
    std::array<uint32, REACTION_EASE_COUNT> EaseMs{};
    uint32 ThinkShortcutMs = 0;
    uint32 ThinkDeepMs = 0;
    uint32 ThinkDeepPercent = 0;
    uint32 PatienceWaitMs = 0;
    float AnticipateShare = 0.0f;
    uint32 QueueMinMs = 0;
    uint32 QueueMaxMs = 0;
};

// The attributes the prices come from (abilities 1-99, the Patience trait 0-100)
struct ReactionTypeInputs
{
    uint8 Speed = 99;
    uint8 Wisdom = 99;
    uint8 Focus = 99;
    uint8 Dexterity = 99;
    uint8 Foresight = 99;
    uint8 Patience = 50;
};

// How a busy bot met an event (G0h3-b, the trace's busy field)
enum class ReactionBusyAnswer : uint8
{
    None = 0,
    StoppedOwnCast,  // it stopped its own cast for the kick (user note 1)
    Skipped          // its kick could land only at the cast's end or after it (user note 2)
};

// One per bot: the category the bot attends to (0 = none) and when it last acted on it
struct ReactionFocus
{
    uint8 Category = 0;
    uint32 AtMs = 0;
};

constexpr uint32 REACTION_MAX_MS = 60000;
// An event whose start lies further back than this at the first look counts from that look (the bot turns to it now)
constexpr uint32 REACTION_MAX_STAMP_AGE_MS = 3000;

namespace ReactionSalt
{
constexpr uint64 Event = 0x6A09E667F3BCC909ULL;
constexpr uint64 Miss = 0xBB67AE8584CAA73BULL;
constexpr uint64 Behind = 0x3C6EF372FE94F82CULL;
constexpr uint64 Switch = 0xA54FF53A5F1D36F2ULL;
constexpr uint64 Think = 0x510E527FADE682D1ULL;
constexpr uint64 Queue = 0x9B05688C2B3E6C1FULL;
}  // namespace ReactionSalt

// The inverse of the standard normal CDF (Acklam's rational approximation, relative error below 1.2e-9)
inline double Probit(double u)
{
    constexpr double A[] = {-3.969683028665376e+01, 2.209460984245205e+02,  -2.759285104469687e+02,
                            1.383577518672690e+02,  -3.066479806614716e+01, 2.506628277459239e+00};
    constexpr double B[] = {-5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
                            6.680131188771972e+01, -1.328068155288572e+01};
    constexpr double C[] = {-7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
                            -2.549732539343734e+00, 4.374664141464968e+00,  2.938163982698783e+00};
    constexpr double D[] = {7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00, 3.754408661907416e+00};
    constexpr double Low = 0.02425;

    u = std::clamp(u, 1e-12, 1.0 - 1e-12);
    if (u < Low || u > 1.0 - Low)
    {
        double const q = std::sqrt(-2.0 * std::log(u < Low ? u : 1.0 - u));
        double const x = (((((C[0] * q + C[1]) * q + C[2]) * q + C[3]) * q + C[4]) * q + C[5]) /
                         ((((D[0] * q + D[1]) * q + D[2]) * q + D[3]) * q + 1.0);
        return u < Low ? x : -x;
    }

    double const q = u - 0.5;
    double const r = q * q;
    return (((((A[0] * r + A[1]) * r + A[2]) * r + A[3]) * r + A[4]) * r + A[5]) * q /
           (((((B[0] * r + B[1]) * r + B[2]) * r + B[3]) * r + B[4]) * r + 1.0);
}

// A hash as a number strictly between 0 and 1 (52 bits: the largest value, 1 - 2^-53, is still below 1 in a double)
inline double UnitFromHash(uint64 hash) { return (static_cast<double>(hash >> 12) + 0.5) * (1.0 / 4503599627370496.0); }

// A whole number from low to high (both included), evenly, from a hash
inline uint32 UniformFromHash(uint64 hash, uint32 low, uint32 high)
{
    if (high <= low)
        return low;

    return low + static_cast<uint32>(hash % (static_cast<uint64>(high - low) + 1));
}

// Skill 0 (the skill system off) counts as skill 99
inline ReactionState ComputeReactionState(ReactionParams const& params, uint8 skill, float curveExponent)
{
    float const position = SkillPosition(skill == 0 ? 99 : skill);
    ReactionState state;
    float const median = SkillLerp(params.MedianMsAtSkill1, params.MedianMsAtSkill99, position, curveExponent);
    state.Mu = std::log(std::max(median, 1.0f));
    state.Sigma = std::max(0.0f, SkillLerp(params.SigmaAtSkill1, params.SigmaAtSkill99, position, curveExponent));
    return state;
}

// G0h3's prices at the bot's attributes
inline ReactionTypeState ComputeReactionTypeState(ReactionParams const& params, ReactionTypeInputs const& inputs,
                                                  float curveExponent)
{
    auto const at = [curveExponent](float atSkill1, float atSkill99, uint8 attribute)
    { return SkillLerp(atSkill1, atSkill99, SkillPosition(attribute), curveExponent); };
    auto const atRounded = [curveExponent](uint32 atSkill1, uint32 atSkill99, uint8 attribute)
    { return SkillLerpRounded(atSkill1, atSkill99, SkillPosition(attribute), curveExponent); };

    ReactionTypeState state;
    state.HickMsPerDoubling =
        std::max(0.0f, at(params.Choice.MsPerDoublingAt1, params.Choice.MsPerDoublingAt99, inputs.Wisdom));
    state.LoadMsPerEvent = atRounded(params.Load.MsPerEventAt1, params.Load.MsPerEventAt99, inputs.Focus);
    state.LoadMissPercentPerEvent =
        atRounded(params.Load.MissPercentPerEventAt1, params.Load.MissPercentPerEventAt99, inputs.Focus);
    state.LoadTopProtect =
        std::clamp(at(params.Load.TopProtectAt1, params.Load.TopProtectAt99, inputs.Focus), 0.0f, 1.0f);
    for (uint32 ease = 0; ease < REACTION_EASE_COUNT; ++ease)
        state.EaseMs[ease] = atRounded(params.Ease.MsAt1[ease], params.Ease.MsAt99[ease], inputs.Dexterity);

    if (inputs.Dexterity < params.Ease.FocusDexterity)
        state.EaseMs[static_cast<uint32>(ReactionEase::Focus)] =
            state.EaseMs[static_cast<uint32>(ReactionEase::NewTarget)];

    state.ThinkShortcutMs = atRounded(params.Think.ShortcutMsAt1, params.Think.ShortcutMsAt99, inputs.Wisdom);
    state.ThinkDeepMs = atRounded(params.Think.DeepMsAt1, params.Think.DeepMsAt99, inputs.Wisdom);
    state.ThinkDeepPercent =
        std::min(100u, atRounded(params.Think.DeepPercentAt1, params.Think.DeepPercentAt99, inputs.Wisdom));
    float const patience = static_cast<float>(std::min<uint8>(inputs.Patience, 100)) / 100.0f;
    state.PatienceWaitMs = static_cast<uint32>(
        params.Think.PatienceWaitMsAt0 +
        (static_cast<float>(params.Think.PatienceWaitMsAt100) - params.Think.PatienceWaitMsAt0) * patience + 0.5f);
    state.AnticipateShare =
        std::clamp(at(params.Anticipate.ShareAt1, params.Anticipate.ShareAt99, inputs.Foresight), 0.0f, 0.95f);
    state.QueueMinMs = atRounded(params.Queue.MinMsAt1, params.Queue.MinMsAt99, inputs.Speed);
    state.QueueMaxMs =
        std::max(state.QueueMinMs, atRounded(params.Queue.MaxMsAt1, params.Queue.MaxMsAt99, inputs.Speed));
    return state;
}

// The log-normal draw before the minimum (its median is exp(Mu))
inline double ReactionRawMs(ReactionState const& state, uint64 hash)
{
    return std::exp(state.Mu + state.Sigma * Probit(UnitFromHash(hash)));
}

inline uint32 ReactionMs(ReactionState const& state, uint32 minMs, uint64 hash)
{
    double const raw = std::min(ReactionRawMs(state, hash), static_cast<double>(REACTION_MAX_MS));
    return std::max(minMs, static_cast<uint32>(raw + 0.5));
}

inline uint32 BehindPenaltyMs(ReactionParams const& params, uint64 hash)
{
    return UniformFromHash(SplitMix64(hash ^ ReactionSalt::Behind), params.BehindMinMs, params.BehindMaxMs);
}

inline uint32 SwitchCostMs(ReactionParams const& params, uint64 hash)
{
    return UniformFromHash(SplitMix64(hash ^ ReactionSalt::Switch), params.SwitchMinMs, params.SwitchMaxMs);
}

// The focus is elsewhere: another category acted on within FocusTimeoutMs
inline bool ReactionFocusElsewhere(ReactionFocus const& focus, ReactionParams const& params, uint8 category,
                                   uint32 nowMs)
{
    return focus.Category != 0 && focus.Category != category && nowMs - focus.AtMs < params.FocusTimeoutMs;
}

// Hick's law: the price per doubling of the real options (one option: none), at most maxOptions counted
inline uint32 HickCostMs(ReactionTypeState const& state, uint32 options, uint32 maxOptions)
{
    uint32 const counted = std::min(options, std::max(maxOptions, 1u));
    if (counted < 2)
        return 0;

    return static_cast<uint32>(state.HickMsPerDoubling * std::log2(static_cast<float>(counted)) + 0.5f);
}

// The load of other pending events: a penalty and a miss share per event; an event that outranks every pending one
// keeps the protected share of both off
inline uint32 LoadPenaltyMs(ReactionTypeState const& state, uint32 load, bool top)
{
    float const kept = top ? 1.0f - state.LoadTopProtect : 1.0f;
    return static_cast<uint32>(static_cast<float>(state.LoadMsPerEvent * load) * kept + 0.5f);
}

inline uint32 LoadMissPercent(ReactionTypeState const& state, uint32 load, bool top)
{
    float const kept = top ? 1.0f - state.LoadTopProtect : 1.0f;
    return static_cast<uint32>(static_cast<float>(state.LoadMissPercentPerEvent * load) * kept + 0.5f);
}

inline uint32 EaseCostMs(ReactionTypeState const& state, ReactionEase ease)
{
    return state.EaseMs[std::min(static_cast<uint32>(ease), REACTION_EASE_COUNT - 1)];
}

// The time one decision takes: the shortcut (the first event seen, no judgement) or the deep check
inline uint32 ThinkCostMs(ReactionTypeState const& state, ReactionThinkDepth depth)
{
    return depth == ReactionThinkDepth::Deep ? state.ThinkDeepMs : state.ThinkShortcutMs;
}

// The depth a bot of this Wisdom takes for one decision (the tactics' deep paths ask it; G0h3 has none and charges
// the interrupt's shortcut)
inline ReactionThinkDepth ChooseThinkDepth(ReactionTypeState const& state, uint64 hash)
{
    return SplitMix64(hash ^ ReactionSalt::Think) % 100 < state.ThinkDeepPercent ? ReactionThinkDepth::Deep
                                                                                 : ReactionThinkDepth::Shortcut;
}

// A predicted event's draw: the Foresight share of it saved, never below minMs nor above the draw
inline uint32 AnticipatedMs(uint32 drawMs, float share, uint32 minMs)
{
    if (share <= 0.0f)
        return drawMs;

    uint32 const shortened = static_cast<uint32>(static_cast<float>(drawMs) * (1.0f - share) + 0.5f);
    return std::min(drawMs, std::max(minMs, shortened));
}

// The hash of an enemy cast for the Interrupt tactic's deep check: guid, category and start time
inline uint64 ReactionEventHash(uint64 guid, uint8 category, uint32 startMs)
{
    return SplitMix64((guid << 32) ^ (static_cast<uint64>(category) << 56) ^ startMs ^ ReactionSalt::Event);
}

// The busy stop's target: the reaction plus the modelled round trip, the display and the server ticks
inline uint32 EndToEndTargetMs(ReactionParams const& params, uint32 readyMs, uint32 tickMs)
{
    return readyMs + params.PingMs + params.DisplayMs + tickMs;
}

// The check interval of a reaction trigger or value (cure, dispel): at most the natural cadence's while its faster
// check runs, so the first look and the later queries of the answer follow the cadence; else its own (1: every check)
inline uint32 ReactionCheckIntervalMs(uint32 intervalMs, bool cadenceActive, uint32 cadenceCheckMs)
{
    return cadenceActive && cadenceCheckMs < intervalMs ? cadenceCheckMs : intervalMs;
}

// G6d-a: the skill's stretch (Skill.React*) applies unless the bot is in the cadence's contexts (stretchOff);
// Playerbots.Natural.Cadence.SkillStretch keeps it there too
inline bool SkillStretchApplies(bool stretchOff, bool cadenceSkillStretch)
{
    return !stretchOff || cadenceSkillStretch;
}

// A bot's next AI check: the cadence's faster interval in its combat (never slower than before), then the skill's
// stretch (factor 1: unchanged; at least 1 ms)
inline uint32 StretchedReactDelayMs(uint32 delayMs, bool cadenceCombat, uint32 cadenceCheckMs, float factor)
{
    if (cadenceCombat)
        delayMs = std::min(delayMs, cadenceCheckMs);

    if (factor == 1.0f)
        return delayMs;

    return std::max<uint32>(1u, static_cast<uint32>(delayMs * factor));
}

// The stagger of a bot's next AI check from its guid (upstream's guid % 201 at UPSTREAM_CHECK_STAGGER_MS)
inline uint32 CheckStaggerMs(uint64 guid, uint32 staggerMs)
{
    return static_cast<uint32>(guid % (static_cast<uint64>(staggerMs) + 1));
}

// The queue-like follow-up (G0h3-b): the bot's own cast or GCD ends remainingMs from now; its next check comes drawMs
// after that end when this is before its regular check (checkMs), else at the regular check. Never later, so no check
// within the GCD is lost (the kicks, breaks and defensives off the GCD keep theirs).
inline uint32 QueueCheckDelayMs(uint32 remainingMs, uint32 checkMs, uint32 drawMs)
{
    if (remainingMs >= checkMs)
        return checkMs;

    return std::min(checkMs, remainingMs + drawMs);
}

// The follow-up's draw (Speed): a human mashing the button
inline uint32 QueueDrawMs(ReactionTypeState const& state, uint64 hash)
{
    return UniformFromHash(SplitMix64(hash ^ ReactionSalt::Queue), state.QueueMinMs, state.QueueMaxMs);
}

// User note 1 (G0h3-b): the bot stops its own cast for a kick of an important enemy cast when finishing its own would
// leave the kick too late (the own cast ends within BusyMarginMs of the enemy's end, or after it)
inline bool StopOwnCastForKick(ReactionReevalParams const& params, uint32 enemyCastMs, uint32 enemyRemainingMs,
                               uint32 ownRemainingMs)
{
    return params.Enable && enemyCastMs >= params.ImportantCastMs && ownRemainingMs >= params.MinOwnRemainingMs &&
           ownRemainingMs + params.BusyMarginMs >= enemyRemainingMs;
}

// User note 2 (G0h3-b): a bot busy with its own cast, the kick's cooldown or the GCD does not kick a cast its answer
// reaches only within BusyMarginMs of the cast's end or after it, when being busy is what makes it late: readyInMs is
// the answer's due time from now as the bot meets it, freeInMs the one it would have had without being busy (below 0:
// already passed). A kick late from its reaction alone is not skipped.
inline bool InterruptOutOfReach(ReactionReevalParams const& params, uint32 readyInMs, int32 freeInMs,
                                uint32 enemyRemainingMs)
{
    int64 const reach = static_cast<int64>(enemyRemainingMs) - static_cast<int64>(params.BusyMarginMs);
    return static_cast<int64>(readyInMs) >= reach && static_cast<int64>(freeInMs) < reach;
}

// The kick's due time from now (below 0: already over) without the own cast that kept the bot from looking for the last
// ownMs: the due time stays at the bar's start, so it is the same one, but no earlier than the own cast's start
inline int32 BusyFreeDueMs(int32 dueInMs, uint32 ownMs) { return std::max(dueInMs, -static_cast<int32>(ownMs)); }

// After a stop for a kick the engine did not cast (it chose another action or target), no stop for this long
constexpr uint32 REACTION_STOP_BACKOFF_MS = 30000;

// Per bot (G0h3-b, its own update only): the bot's own cast and GCD as it last saw them, the enemy cast it watches
// while casting (its due time from the cast's start), a stop for a kick and a skipped kick, and the busy path's counts
struct ReactionBusyState
{
    uint32 CastStartMs = 0;
    uint32 CastEndMs = 0;
    uint32 GcdEndMs = 0;
    uint32 WatchGuid = 0;
    uint32 WatchSpellId = 0;
    uint32 WatchEndMs = 0;
    uint32 WatchDueMs = 0;
    bool WatchSpent = false;   // the watched cast had its stop
    uint32 NoStopUntilMs = 0;  // 0: none
    uint32 KickStopMs = 0;
    uint32 KickTargetGuid = 0;
    uint32 KickSpellId = 0;
    uint32 QueuedChecks = 0;
    uint32 StoppedCasts = 0;
    uint32 UnfollowedStops = 0;
    uint32 SkippedBusy = 0;

    // The enemy cast watched: the same while its bar keeps the spell and its end moves within toleranceMs (pushback)
    bool Watches(uint32 guid, uint32 spellId, uint32 endMs, uint32 toleranceMs) const
    {
        uint32 const moved = endMs > WatchEndMs ? endMs - WatchEndMs : WatchEndMs - endMs;
        return WatchGuid == guid && WatchSpellId == spellId && moved <= toleranceMs;
    }

    void Watch(uint32 guid, uint32 spellId, uint32 endMs, uint32 dueMs)
    {
        WatchGuid = guid;
        WatchSpellId = spellId;
        WatchEndMs = endMs;
        WatchDueMs = dueMs;
        WatchSpent = false;
    }

    // One stop per enemy cast, from its due time, none within the backoff after a stop the kick did not follow (a
    // re-armed watch would stop every later own cast during the same enemy cast)
    bool StopDue(uint32 nowMs) const
    {
        return WatchGuid != 0 && !WatchSpent && static_cast<int32>(nowMs - WatchDueMs) >= 0 &&
               (NoStopUntilMs == 0 || static_cast<int32>(nowMs - NoStopUntilMs) >= 0);
    }

    void NoteStop(uint32 nowMs, uint32 targetGuid, uint32 kickSpellId)
    {
        KickStopMs = nowMs;
        KickTargetGuid = targetGuid;
        KickSpellId = kickSpellId;
        WatchSpent = true;
        NoStopUntilMs = 0;
        ++StoppedCasts;
    }

    // The engine's check after the stop did not cast the kick: no stop for the backoff
    void NoteStopUnfollowed(uint32 nowMs)
    {
        KickStopMs = 0;
        NoStopUntilMs = std::max(1u, nowMs + REACTION_STOP_BACKOFF_MS);
        ++UnfollowedStops;
    }
};

// The opponent memory (G0h3-b; DT.12): per bot and match, what the bot saw each enemy cast, bounded to
// OPPONENT_MEMORY_SLOTS enemies (the one seen longest ago gives its slot up). Guid counters only, never a unit.
constexpr uint32 OPPONENT_MEMORY_SLOTS = 8;

struct OpponentMemorySlot
{
    uint32 Guid = 0;         // 0: free
    uint32 SpellId = 0;      // the last cast seen
    uint32 PrevSpellId = 0;  // the cast seen before it
    uint32 ViewEndMs = 0;    // the end of the cast bar in view (0: none)
    uint32 LastSeenMs = 0;
    uint16 CastsSeen = 0;
    uint16 CancelsSeen = 0;
    // G5d: the health (per cent, 1-100; 0: none) at which the enemy was first seen with a defensive cooldown up, and
    // when. Overwritten by a later sighting only after it expired (a new burst window, not each tick).
    uint8 DefHpPct = 0;
    uint32 DefSeenMs = 0;
    // 13e-decide: when a defensive that stops physical / magic damage was last seen up (0: never), and when this bot
    // first held its burst for this enemy's defensive believed ready since its last use (0: no hold)
    uint32 StopPhysicalMs = 0;
    uint32 StopMagicMs = 0;
    uint32 BurstHoldSinceMs = 0;
    // G5e: the last kick the enemy was seen to use (its spell and when; 0: none)
    uint32 KickSpellId = 0;
    uint32 KickSeenMs = 0;
    // 13g-0 (G3a): where and when the enemy broke line of sight this match: the last break (0: none), how many, the
    // cover table's pillar index (-1: none), the side of the line bot-enemy (-1 left, 0 unknown, 1 right) and the ms
    // after the last crowd control seen on the enemy or its team (0xFFFF: unknown)
    uint32 LosBreakMs = 0;
    uint16 LosBreaks = 0;
    int8 LosBreakPillar = -1;
    int8 LosBreakSide = 0;
    uint16 LosBreakAfterCcMs = 0xFFFF;
};

struct OpponentMemory
{
    std::array<OpponentMemorySlot, OPPONENT_MEMORY_SLOTS> Slots{};
    uint32 MatchId = 0;  // the match it belongs to (0: none)

    void Clear(uint32 matchId = 0)
    {
        Slots = {};
        MatchId = matchId;
    }

    uint32 IndexOf(uint32 guid) const
    {
        for (uint32 index = 0; guid != 0 && index < OPPONENT_MEMORY_SLOTS; ++index)
            if (Slots[index].Guid == guid)
                return index;

        return OPPONENT_MEMORY_SLOTS;
    }

    OpponentMemorySlot const* Find(uint32 guid) const
    {
        uint32 const index = IndexOf(guid);
        return index < OPPONENT_MEMORY_SLOTS ? &Slots[index] : nullptr;
    }

    // The enemy's slot: its own, a free one, or the one seen longest ago
    OpponentMemorySlot& Touch(uint32 guid, uint32 nowMs)
    {
        uint32 index = IndexOf(guid);
        if (index == OPPONENT_MEMORY_SLOTS)
        {
            index = 0;
            for (uint32 other = 1; other < OPPONENT_MEMORY_SLOTS && Slots[index].Guid != 0; ++other)
                if (Slots[other].Guid == 0 || nowMs - Slots[other].LastSeenMs > nowMs - Slots[index].LastSeenMs)
                    index = other;

            Slots[index] = OpponentMemorySlot();
            Slots[index].Guid = guid;
        }

        Slots[index].LastSeenMs = nowMs;
        return Slots[index];
    }

    static bool SameEnd(uint32 endMs, uint32 otherEndMs, uint32 toleranceMs)
    {
        return (endMs > otherEndMs ? endMs - otherEndMs : otherEndMs - endMs) <= toleranceMs;
    }

    // The cast in view ends: gone more than toleranceMs before its bar's end and not interrupted (a player sees the
    // interrupt) it was cancelled
    static void CloseCast(OpponentMemorySlot& slot, uint32 nowMs, uint32 toleranceMs, bool interrupted)
    {
        if (!interrupted && static_cast<int32>(slot.ViewEndMs - nowMs) > static_cast<int32>(toleranceMs) &&
            slot.CancelsSeen < UINT16_MAX)
            ++slot.CancelsSeen;

        slot.ViewEndMs = 0;
    }

    // A cast in view (its spell and its bar's end): the same cast again changes nothing, a new one first closes the
    // one in view
    void NoteCast(uint32 guid, uint32 spellId, uint32 endMs, uint32 nowMs, uint32 toleranceMs)
    {
        OpponentMemorySlot& slot = Touch(guid, nowMs);
        if (slot.ViewEndMs != 0 && slot.SpellId == spellId && SameEnd(slot.ViewEndMs, endMs, toleranceMs))
            return;

        if (slot.ViewEndMs != 0)
            CloseCast(slot, nowMs, toleranceMs, false);

        slot.PrevSpellId = slot.SpellId;
        slot.SpellId = spellId;
        slot.ViewEndMs = std::max(endMs, 1u);
        if (slot.CastsSeen < UINT16_MAX)
            ++slot.CastsSeen;
    }

    // The enemy shows no cast any more
    void NoteCastGone(uint32 guid, uint32 nowMs, uint32 toleranceMs, bool interrupted)
    {
        uint32 const index = IndexOf(guid);
        if (index == OPPONENT_MEMORY_SLOTS || Slots[index].ViewEndMs == 0)
            return;

        Slots[index].LastSeenMs = nowMs;
        CloseCast(Slots[index], nowMs, toleranceMs, interrupted);
    }

    // The enemy's cast of spellId (its bar ending at endMs) was predicted: it cast the same spell the time before.
    // The cast in view counts as this one, so asking before or after noting it gives the same answer.
    bool Predicts(uint32 guid, uint32 spellId, uint32 endMs, uint32 toleranceMs) const
    {
        OpponentMemorySlot const* slot = Find(guid);
        if (!slot || spellId == 0)
            return false;

        bool const inView =
            slot->ViewEndMs != 0 && slot->SpellId == spellId && SameEnd(slot->ViewEndMs, endMs, toleranceMs);
        return (inView ? slot->PrevSpellId : slot->SpellId) == spellId;
    }

    // Cancels seen per casts seen, from minCasts casts on (0 before)
    float FakeRate(uint32 guid, uint32 minCasts) const
    {
        OpponentMemorySlot const* slot = Find(guid);
        if (!slot || slot->CastsSeen == 0 || slot->CastsSeen < minCasts)
            return 0.0f;

        return static_cast<float>(slot->CancelsSeen) / slot->CastsSeen;
    }

    // G5d: the enemy was seen with a defensive cooldown up at hpPct health. The first sighting is kept until it
    // expires (expireMs); a clock of 0 is stored as 1 so that 0 stays "none".
    void NoteDefensive(uint32 guid, uint32 hpPct, uint32 nowMs, uint32 expireMs)
    {
        OpponentMemorySlot& slot = Touch(guid, nowMs);
        if (slot.DefHpPct != 0 && nowMs - slot.DefSeenMs <= expireMs)
            return;

        slot.DefHpPct = static_cast<uint8>(std::clamp(hpPct, 1u, 100u));
        slot.DefSeenMs = std::max(nowMs, 1u);
    }

    // 13e-decide: the enemy is seen with a defensive up that stops physical and/or magic damage (the latest sighting)
    void NoteStop(uint32 guid, bool physical, bool magic, uint32 nowMs)
    {
        OpponentMemorySlot& slot = Touch(guid, nowMs);
        uint32 const stamp = std::max(nowMs, 1u);
        if (physical)
            slot.StopPhysicalMs = stamp;

        if (magic)
            slot.StopMagicMs = stamp;
    }

    // The health the enemy used its defensive at (0: unknown or expired)
    uint32 DefensiveHpPct(uint32 guid, uint32 nowMs, uint32 expireMs) const
    {
        OpponentMemorySlot const* slot = Find(guid);
        if (!slot || slot->DefHpPct == 0 || nowMs - slot->DefSeenMs > expireMs)
            return 0;

        return slot->DefHpPct;
    }

    // G5e: the enemy was seen to use a kick
    void NoteKick(uint32 guid, uint32 spellId, uint32 nowMs)
    {
        OpponentMemorySlot& slot = Touch(guid, nowMs);
        slot.KickSpellId = spellId;
        slot.KickSeenMs = std::max(nowMs, 1u);
    }

    // The enemy was seen to use a kick within windowMs
    bool KickSeenWithin(uint32 guid, uint32 nowMs, uint32 windowMs) const
    {
        OpponentMemorySlot const* slot = Find(guid);
        return slot && slot->KickSeenMs != 0 && nowMs - slot->KickSeenMs <= windowMs;
    }

    // Any enemy was seen to use a kick within windowMs
    bool AnyKickSeenWithin(uint32 nowMs, uint32 windowMs) const
    {
        for (OpponentMemorySlot const& slot : Slots)
            if (slot.Guid != 0 && slot.KickSeenMs != 0 && nowMs - slot.KickSeenMs <= windowMs)
                return true;

        return false;
    }

    // 13g-0 (G3a): the enemy was seen to break line of sight behind a pillar (index into the cover table, -1: none)
    void NoteLosBreak(uint32 guid, int32 pillar, int32 side, uint32 afterCcMs, uint32 nowMs)
    {
        OpponentMemorySlot& slot = Touch(guid, nowMs);
        slot.LosBreakMs = std::max(nowMs, 1u);
        if (slot.LosBreaks < 0xFFFF)
            ++slot.LosBreaks;

        slot.LosBreakPillar = static_cast<int8>(std::clamp(pillar, -1, 127));
        slot.LosBreakSide = static_cast<int8>(std::clamp(side, -1, 1));
        slot.LosBreakAfterCcMs = static_cast<uint16>(std::min(afterCcMs, 0xFFFEu));
    }

    // The enemy broke line of sight within windowMs
    bool LosBreakRecent(uint32 guid, uint32 nowMs, uint32 windowMs) const
    {
        OpponentMemorySlot const* slot = Find(guid);
        return slot && slot->LosBreakMs != 0 && nowMs - slot->LosBreakMs <= windowMs;
    }

    // Forget what is older than its memory: defensives after defExpireMs, kicks after kickExpireMs
    void Expire(uint32 nowMs, uint32 defExpireMs, uint32 kickExpireMs)
    {
        for (OpponentMemorySlot& slot : Slots)
        {
            if (slot.DefHpPct != 0 && nowMs - slot.DefSeenMs > defExpireMs)
            {
                slot.DefHpPct = 0;
                slot.DefSeenMs = 0;
            }

            if (slot.KickSeenMs != 0 && nowMs - slot.KickSeenMs > kickExpireMs)
            {
                slot.KickSpellId = 0;
                slot.KickSeenMs = 0;
            }
        }
    }
};

#endif
