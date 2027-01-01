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

#endif
