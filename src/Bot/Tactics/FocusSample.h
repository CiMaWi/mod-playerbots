/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_FOCUSSAMPLE_H
#define _PLAYERBOT_FOCUSSAMPLE_H

#include "Define.h"
#include "FocusBasics.h"
#include "TacticGate.h"

// The cadence of the counters tactics.focusSame and focusDiff (BotTactics::SampleFocus)

constexpr uint32 FOCUS_SAMPLE_MS_AT_SKILL1 = 2300;
constexpr uint32 FOCUS_SAMPLE_MS_AT_SKILL99 = 300;

// The time between two samples, lerped by Wisdom (skill 0 and Wisdom 0 are full ability)
inline uint32 FocusSampleIntervalMs(uint8 skill, uint8 wisdom, float exponent)
{
    float const position = skill == 0 || wisdom == 0 ? 1.0f : SkillPosition(wisdom);
    return SkillLerpRounded(FOCUS_SAMPLE_MS_AT_SKILL1, FOCUS_SAMPLE_MS_AT_SKILL99, position, exponent);
}

struct FocusSampleState
{
    uint32 MatchId = 0;  // Battleground::GetInstanceID
    uint32 NextMs = 0;

    // A new match samples at once
    bool Due(uint32 matchId, uint32 nowMs)
    {
        if (matchId != MatchId)
        {
            MatchId = matchId;
            NextMs = nowMs;
        }

        return !FocusBefore(nowMs, NextMs);
    }
};

// check(ok, what) as TacticChecks.h's TacticCheck
template <typename Check>
void RunFocusSampleChecks(Check&& check)
{
    check(FocusSampleIntervalMs(0, 1, 1.0f) == 300 && FocusSampleIntervalMs(50, 0, 1.0f) == 300 &&
              FocusSampleIntervalMs(1, 1, 1.0f) == 2300 && FocusSampleIntervalMs(50, 50, 1.0f) == 1300 &&
              FocusSampleIntervalMs(99, 99, 1.0f) == 300 && FocusSampleIntervalMs(50, 50, 2.0f) == 800,
          "the focus sample's interval is not 2300 ms at Wisdom 1, 300 ms at 99 and at full ability");

    FocusSampleState sample;
    bool const first = sample.Due(7, 1000);
    sample.NextMs = 1300;
    bool const early = sample.Due(7, 1299);
    bool const due = sample.Due(7, 1300);
    sample.NextMs = 1600;
    check(first && !early && due && sample.Due(8, 1301) && sample.MatchId == 8,
          "a focus sample is not due at its interval, or not at once in a new match");
    sample.NextMs = 100;
    check(!sample.Due(8, 0xFFFFFF00u) && sample.Due(8, 100), "a focus sample is due early when the clock wraps");
}

#endif
