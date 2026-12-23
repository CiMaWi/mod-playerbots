/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OVERLOOK_H
#define _PLAYERBOT_OVERLOOK_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "Tune.h"

// What a bot can overlook in its spec table (skill-reaction S8, VS18a): a consideration, not a spell, so another row
// of the same spell still plays. OverlookRowRules.h says which rows ask which kind. Today a bot overlooks only what a
// test forces on it, by the Tune keys `overlook.*`. Free of game types for the selftest
namespace Overlook
{
enum class Kind : std::uint8_t
{
    None,       // the row asks nothing: never overlooked
    Proc,       // a chance that has just come up
    Refresh,    // an effect on an enemy that is missing or runs out
    Upkeep,     // an effect on the own side that is missing or runs out
    Cooldown,   // a damage cooldown that is ready
    Keep,       // the reason to keep a big cooldown (ItemUse::BurstsNow): overlooked, it is spent at once
    Area,       // the crowd that makes an area spell worth it
    Situation,  // the reason to leave the simple rotation for a spell with a condition
    COUNT
};
inline constexpr std::size_t KIND_COUNT = static_cast<std::size_t>(Kind::COUNT);

// Per kind, whether the bot overlooks it now
using Answers = std::array<bool, KIND_COUNT>;

// The setting that forces a kind on a bot. Healers have their own: a kind can matter for one role only
struct ForcedKey
{
    Kind kind;
    bool healer;
    Tune::Key key;
};

// No healer table has a Proc row
inline constexpr ForcedKey FORCED_KEYS[] = {
    {Kind::Proc, false, Tune::Key::OverlookProc},
    {Kind::Refresh, false, Tune::Key::OverlookRefresh},
    {Kind::Refresh, true, Tune::Key::OverlookRefreshHeal},
    {Kind::Upkeep, false, Tune::Key::OverlookUpkeep},
    {Kind::Upkeep, true, Tune::Key::OverlookUpkeepHeal},
    {Kind::Cooldown, false, Tune::Key::OverlookCooldown},
    {Kind::Cooldown, true, Tune::Key::OverlookCooldownHeal},
    {Kind::Keep, false, Tune::Key::OverlookKeep},
    {Kind::Keep, true, Tune::Key::OverlookKeepHeal},
    {Kind::Area, false, Tune::Key::OverlookArea},
    {Kind::Area, true, Tune::Key::OverlookAreaHeal},
    {Kind::Situation, false, Tune::Key::OverlookSituation},
    {Kind::Situation, true, Tune::Key::OverlookSituationHeal},
};

// What the bot's settings force; all false without them. `Bot` is PlayerbotAI (the selftest has a model)
template <typename Bot>
Answers Forced(Bot const* botAI, bool healer)
{
    Answers answers{};
    for (ForcedKey const& forced : FORCED_KEYS)
        if (forced.healer == healer)
            answers[static_cast<std::size_t>(forced.kind)] = Tune::Value(botAI, forced.key, false);
    return answers;
}
}  // namespace Overlook

#endif
