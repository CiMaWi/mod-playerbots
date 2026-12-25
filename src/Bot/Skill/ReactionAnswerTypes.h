/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_REACTIONANSWERTYPES_H
#define _PLAYERBOT_REACTIONANSWERTYPES_H

#include <cstdint>

// The categories of actions the hidden skill slows down (Reaction.h); the order matches the
// counters in PlayerbotAI::SkillNoticeCounters and the names in SkillNoticeCategoryName.
enum class SkillNoticeCategory : std::uint8_t
{
    None = 0,
    Interrupt,
    Defensive,
    Dispel,
    CrowdControl,
    CrowdControlBreak,
    TargetSwitch,
    // A reaction only (G0h3-b: avoid aoe): no notice counter
    Movement,
    // A reaction only as well
    Heal
};

// What an action is the answer to (Reaction.h): which key its event has. Its number is also the Id of a Danger event
enum class ReactionAnswer : std::uint8_t
{
    None = 0,
    Interrupt,      // the target's cast; one without a bar in view: Control
    Control,        // the target
    Dispel,         // the target's aura of the worst tier among those the spell removes
    Break,          // the aura that holds the bot
    BreakMovement,  // the root or slow on the bot or the friend it frees
    LeaveGround,    // the ground effect that hurts the bot
    Defend,         // the bot's own danger, or the friend's health
    SwitchTarget,   // the better target
    Heal,           // the patient's health
    HealGroup,      // the same; one cast on the bot for all: the health of the friend who needs it most
    CastAtMe        // the current target's cast at the bot
};

// Whether an action waits for the bot's reaction, and what it answers. AnswerRowRules.h says it
struct ActionAnswer
{
    SkillNoticeCategory Category = SkillNoticeCategory::None;
    ReactionAnswer Answer = ReactionAnswer::None;

    constexpr bool operator==(ActionAnswer const&) const = default;
};

// An action's answer as the action itself keeps it (SkillAnswers::Of)
struct KeptAnswer
{
    ActionAnswer Answer;
    std::uint32_t Build = 0;    // the combat engine's build it was read at, plus one; 0: not read yet
    std::uint32_t RetryMs = 0;  // the spell was unknown: read again from here on; 0: settled
};

#endif
