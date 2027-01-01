/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ANSWERROWRULES_H
#define PLAYERBOTS_ANSWERROWRULES_H

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "CombatKinds.h"
#include "ReactionAnswerTypes.h"
#include "SpecTable.h"

// Which actions wait for the bot's reaction, and what they answer (skill-reaction VS14): by the kind of the action's
// row in the bot's own table; a spell no row names by what its spell data can do; by name only what is no spell. Pure:
// the selftest `skill-answer` walks every row of every class
namespace AnswerRowRules
{
inline constexpr ActionAnswer NO_ANSWER{};
inline constexpr ActionAnswer INTERRUPT{SkillNoticeCategory::Interrupt, ReactionAnswer::Interrupt};
inline constexpr ActionAnswer DEFEND{SkillNoticeCategory::Defensive, ReactionAnswer::Defend};
inline constexpr ActionAnswer DISPEL{SkillNoticeCategory::Dispel, ReactionAnswer::Dispel};
inline constexpr ActionAnswer CONTROL{SkillNoticeCategory::CrowdControl, ReactionAnswer::Control};
inline constexpr ActionAnswer BREAK{SkillNoticeCategory::CrowdControlBreak, ReactionAnswer::Break};
inline constexpr ActionAnswer BREAK_MOVEMENT{SkillNoticeCategory::CrowdControlBreak, ReactionAnswer::BreakMovement};
inline constexpr ActionAnswer FREE_FRIEND{SkillNoticeCategory::Defensive, ReactionAnswer::BreakMovement};
inline constexpr ActionAnswer HEAL{SkillNoticeCategory::Heal, ReactionAnswer::Heal};
inline constexpr ActionAnswer HEAL_GROUP{SkillNoticeCategory::Heal, ReactionAnswer::HealGroup};
inline constexpr ActionAnswer WARD{SkillNoticeCategory::Defensive, ReactionAnswer::CastAtMe};
inline constexpr ActionAnswer SWITCH_TARGET{SkillNoticeCategory::TargetSwitch, ReactionAnswer::SwitchTarget};
inline constexpr ActionAnswer LEAVE_GROUND{SkillNoticeCategory::Movement, ReactionAnswer::LeaveGround};

// What only helps the feet
inline constexpr std::uint64_t MOVEMENT_HOLDS =
    spec::MechanicMask(spec::Mechanic::Root, spec::Mechanic::Snare, spec::Mechanic::Daze);

constexpr bool AnswersCastAtMe(spec::Row const& row)
{
    for (std::uint8_t i = 0; i < row.whenCount; ++i)
        if (row.when[i].atom == spec::Atom::CastAtMe)
            return true;
    return false;
}

// No default: a new kind does not compile until it is classified
constexpr ActionAnswer OfRow(spec::Row const& row)
{
    if (row.atOnce)
        return NO_ANSWER;

    switch (row.kind)
    {
        case spec::Kind::Defensive:
            return AnswersCastAtMe(row) ? WARD : DEFEND;
        case spec::Kind::Shed:
            return DEFEND;
        case spec::Kind::Dispel:
            // it takes no aura off by its type but frees a friend from a hold
            return row.frees ? FREE_FRIEND : DISPEL;
        case spec::Kind::Interrupt:
            return INTERRUPT;
        case spec::Kind::MoveTool:
            if (row.purpose != spec::Purpose::Free)
                return NO_ANSWER;
            return row.frees & ~MOVEMENT_HOLDS ? BREAK : BREAK_MOVEMENT;
        case spec::Kind::Heal:
            // a ward on a friend who is about to die, no heal
            if (row.scope == spec::HealScope::Protect)
                return DEFEND;
            return row.scope == spec::HealScope::Group || row.scope == spec::HealScope::GroupHard ? HEAL_GROUP : HEAL;
        case spec::Kind::Control:
            return CONTROL;
        case spec::Kind::Renewal:
            // a ward against the cast at the bot answers it; whatever else is kept up answers nothing
            return AnswersCastAtMe(row) ? WARD : NO_ANSWER;
        case spec::Kind::Opener:  // starting to fight is not delayed (VS.17)
        case spec::Kind::Form:
        case spec::Kind::Proc:
        case spec::Kind::Cooldown:
        case spec::Kind::Recover:
        case spec::Kind::Aoe:
        case spec::Kind::Pet:
        case spec::Kind::Builder:
        case spec::Kind::Spender:
        case spec::Kind::Filler:
        case spec::Kind::Taunt:
        case spec::Kind::Redirect:
            return NO_ANSWER;
    }
    return NO_ANSWER;
}

struct RowAnswer
{
    bool Named = false;  // a row of the table names the action
    ActionAnswer Answer;
};

// An action has one answer, whichever of its rows pushed it: the engine's queue merges their pushes. The topmost row
// that waits gives it, but a row against a cast at the bot goes before the others: without a cast it dates from the
// bot's danger as they do
constexpr RowAnswer OfTable(spec::TableView const& table, std::string_view action)
{
    RowAnswer found;
    for (std::size_t i = 0; i < table.count; ++i)
    {
        if (table.rows[i].action != action)
            continue;

        found.Named = true;
        ActionAnswer const answer = OfRow(table.rows[i]);
        if (found.Answer.Category == SkillNoticeCategory::None || answer == WARD)
            found.Answer = answer;
    }
    return found;
}

// A spell no row names: `kinds` are CombatKinds::Classify's, `heals` whether its action is a healing one (a shield or
// Prayer of Mending shows no heal in the spell data), `cleans` whether it ends a type of aura on the bot by making it
// immune (Stoneform)
constexpr ActionAnswer OfSpell(std::uint32_t kinds, bool heals, bool cleans = false)
{
    using namespace CombatKinds;
    if (kinds & Kind::INTERRUPT)
        return AnswerRowRules::INTERRUPT;
    if (cleans || kinds & (Kind::DISPEL_MAGIC | Kind::DISPEL_CURSE | Kind::DISPEL_DISEASE | Kind::DISPEL_POISON |
                           Kind::PURGE | Kind::STEAL))
        return DISPEL;
    // Arcane Torrent, pressed for the power it gives
    if (kinds & Kind::RECOVER)
        return NO_ANSWER;
    if (kinds & Kind::CONTROL)
        return AnswerRowRules::CONTROL;
    // a form or presence that lowers threat has no cooldown
    if ((kinds & Kind::DEFENSIVE) || (kinds & (Kind::THREAT_DROP | Kind::COOLDOWN)) == (THREAT_DROP | COOLDOWN))
        return DEFEND;
    return heals || (kinds & Kind::HEAL) ? AnswerRowRules::HEAL : NO_ANSWER;
}

// What is no spell and has no row: the tactics' own actions, the target switches and the step out of a ground effect.
// "attack my target" is a command from the master and is not delayed
constexpr ActionAnswer OfName(std::string_view action)
{
    if (action == "dps assist" || action == "tank assist" || action == "attack enemy player" ||
        action == "attack enemy flag carrier" || action == "cc retarget")
        return SWITCH_TARGET;
    if (action == "avoid aoe")
        return LEAVE_GROUND;
    if (action == "team cc")
        return CONTROL;
    return NO_ANSWER;
}
}  // namespace AnswerRowRules

#endif
