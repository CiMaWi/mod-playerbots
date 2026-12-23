/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENAFOCUSTARGET_H
#define _PLAYERBOT_ARENAFOCUSTARGET_H

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include "ArenaInterrupt.h"
#include "Define.h"
#include "NaturalReaction.h"
#include "SplitMix64.h"
#include "TacticGate.h"

// G4e: the focus target, the pure parts. A bot whose Dexterity reaches Natural.Reaction.Ease.FocusDexterity keeps a
// second enemy (in an arena the moon, else the enemy healer or the CC target) and kicks or controls it at the focus
// ease while its own target stays; below the threshold the same action is priced as a new target (G0h3), as before.
// The game side is ArenaFocusTarget.cpp's FollowFocusTarget; the state is FocusTargetState.h's.

class PlayerbotAI;
class Unit;

// G4e: an enemy the bot has seen heal (a heal bar now, or a heal among its last casts in the opponent memory; DT.12).
// In ArenaFocusTarget.cpp; the hidden place asks it too
bool SeenHealing(PlayerbotAI* botAI, Unit* unit);

enum class FocusSource : uint8
{
    None = 0,
    Moon,
    Healer,
    Cc
};

inline char const* FocusSourceName(FocusSource source)
{
    switch (source)
    {
        case FocusSource::Moon:
            return "moon";
        case FocusSource::Healer:
            return "healer";
        case FocusSource::Cc:
            return "cc";
        default:
            return "none";
    }
}

constexpr uint32 FOCUS_TARGET_PICK_MS = 500;  // the picker's healer scan at most this often, else on a change
constexpr uint64 FOCUS_MOON_SALT = 0x6A09E667F3BCC909ULL;

// The Dexterity gate (skill 0, the skill system off, counts as skill 99)
inline bool FocusTargetCapable(uint8 skill, uint8 dexterity, uint8 focusDexterity)
{
    return skill == 0 || dexterity >= focusDexterity;
}

// The chance the picker takes the group's moon over the enemy healer, straight from Teamwork 1 to 99
inline float FocusMoonShare(uint8 teamwork, uint32 pctAt1, uint32 pctAt99)
{
    float const at1 = static_cast<float>(std::min<uint32>(pctAt1, 100));
    float const at99 = static_cast<float>(std::min<uint32>(pctAt99, 100));
    return (at1 + (at99 - at1) * SkillPosition(teamwork)) / 100.0f;
}

// One draw per bot, match and moon (the caller's hash), so the answer holds while the moon stays
inline bool FocusTakesMoon(float share, uint64 hash)
{
    return UnitFromHash(SplitMix64(hash ^ FOCUS_MOON_SALT)) < share;
}

// The candidates the bot sees now (each alive, attackable and not its own target)
struct FocusPickInput
{
    bool Moon = false;
    bool Healer = false;
    bool Cc = false;
    bool TakesMoon = true;  // FocusTakesMoon
};

// The moon when the Teamwork draw takes it or there is no healer, else the healer, else the CC target
inline FocusSource PickFocusSource(FocusPickInput const& input)
{
    if (input.Moon && (input.TakesMoon || !input.Healer))
        return FocusSource::Moon;

    if (input.Healer)
        return FocusSource::Healer;

    return input.Cc ? FocusSource::Cc : FocusSource::None;
}

// The ease of an action (SkillMultiplier::EventInputs): on an enemy other than the bot's target the focus ease when it
// is the focus target, else a new target's; on the own target or a friend the button's own
inline ReactionEase FocusActionEase(ReactionEase button, bool otherEnemy, bool onFocus)
{
    if (!otherEnemy || button == ReactionEase::NewTarget)
        return button;

    return onFocus ? ReactionEase::Focus : ReactionEase::NewTarget;
}

// An interrupt on the focus scores the bonus over the other casts of its kind (ArenaInterrupt::Score; a cast not worth
// a kick stays at 0)
inline uint32 FocusKickScore(uint32 score, bool onFocus, uint32 bonus)
{
    return score && onFocus ? score + bonus : score;
}

// What an action on an enemy is for the counters (raw guids, 0: none): on the own target nothing, on the focus a focus
// action, on another enemy a switch
enum class FocusAct : uint8
{
    None = 0,
    Focus,
    Switch
};

inline FocusAct ClassifyFocusAct(uint64 target, uint64 own, uint64 focus)
{
    if (target == 0 || target == own)
        return FocusAct::None;

    return target == focus ? FocusAct::Focus : FocusAct::Switch;
}

// PlayerbotAI::CastSpell selects the cast's target and restores the selection after the cast: the earlier one, or for
// a focus action none (the partner reads the bot's target, DT.12); else the cast's target stays selected, as before.
// A refused cast gives back the earlier selection, also none
inline uint64 FocusSelectionAfterCast(uint64 before, uint64 castTarget, bool focusAct)
{
    if (before != 0)
        return before;

    return focusAct ? 0 : castTarget;
}

constexpr uint8 FOCUS_HEALERS_SEEN_MAX = 8;  // the enemies seen healing in a match (world PvP: the latest 8)

// The enemies seen healing this match (raw guids): one heal seen keeps the enemy a healer for the whole match, so a
// healer whose last casts were a dispel or a fear stays the focus; at the cap the oldest entry makes room
struct FocusHealersSeen
{
    std::array<uint64, FOCUS_HEALERS_SEEN_MAX> Guids{};
    uint8 Count = 0;
    uint8 Next = 0;  // at the cap: the oldest entry, replaced next

    bool Has(uint64 guid) const
    {
        return guid != 0 && std::find(Guids.begin(), Guids.begin() + Count, guid) != Guids.begin() + Count;
    }

    void Add(uint64 guid)
    {
        if (guid == 0 || Has(guid))
            return;

        if (Count < FOCUS_HEALERS_SEEN_MAX)
        {
            Guids[Count++] = guid;
            return;
        }

        Guids[Next] = guid;
        Next = static_cast<uint8>((Next + 1) % FOCUS_HEALERS_SEEN_MAX);
    }

    void Clear()
    {
        Count = 0;
        Next = 0;
    }
};

// The pick itself (raw guid): set at a change, cleared at a new match
struct FocusTargetPick
{
    uint64 Guid = 0;
    FocusSource Source = FocusSource::None;
    uint32 SinceMs = 0;
    uint32 MatchId = 0;  // Battleground::GetInstanceID while in progress, else 0
    uint32 Picks = 0;    // changes to a new focus
    FocusHealersSeen Healers;

    bool Set(uint64 guid, FocusSource source, uint32 nowMs)
    {
        Source = guid ? source : FocusSource::None;
        if (guid == Guid)
            return false;

        Guid = guid;
        SinceMs = nowMs;
        if (guid)
            ++Picks;

        return true;
    }

    void StartMatch(uint32 matchId)
    {
        Guid = 0;
        Source = FocusSource::None;
        SinceMs = 0;
        MatchId = matchId;
        Healers.Clear();
    }
};

#endif
