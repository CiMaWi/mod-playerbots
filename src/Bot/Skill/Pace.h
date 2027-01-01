/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PACE_H
#define PLAYERBOTS_PACE_H

#include <algorithm>
#include <array>
#include <cmath>
#include <type_traits>

#include "Define.h"
#include "NaturalReaction.h"
#include "Reaction.h"
#include "SplitMix64.h"

// The pace of a bot's presses in a fight (skill-reaction S6). A weak player mashes what they know as fast as anyone and
// comes late to the button the moment newly asks for. So there are two waits, and a press goes at the later of them:
// the mash gap after the bot is free to act, the same at every skill, and by skill the hesitation before a new button.
// Pure: no game types, no clock, no allocation. One State per bot, on its map thread.
//
// BeginFight once a fight. Then for each pass of an engine over its rows, top to bottom:
// - BeginCheck.
// - Ask for each cast and item use that is wanted and that nothing else forbids, before its cooldown and the rest of
//   what makes it possible. A held one gives way to the next row. Not asked: what answers a dated event (Reaction.h has
//   its due time), what is no press of its own (a form or stance for another button), movement, the auto attack, the
//   stop of a cast.
// - Press for the one that went out, asked or not.
// - No pause, in the combat engine's pass alone (the reaction engine has no filler, there every held one would go): if
//   no cast or item went out and the bot IsFree, the first held one that is possible goes. While the global cooldown
//   runs only what is off it is possible, and to wait with that is no pause: without IsFree such a button would go at
//   the next look in every global cooldown. If something has to go out before the held one (a form), Release makes it
//   due, or the next pass would hold it again.
// NextLook is the timer that goes with it: without it a look inside the gap leaves a held button to the regular check.
//
// Times are getMSTime() stamps and wrap, as in Reaction.h; none given is earlier than one given before.
//
// PacePass.h has the pass, EnginePace.h the engines' side of it.
namespace Pace
{
using SkillReaction::Before;
using SkillReaction::Later;
using SkillReaction::Load;

// A few tens of milliseconds: a button hit ten to fifteen times a second falls that late after the cooldown's end. With
// instant attacks each 1.5 s it costs 2 % of the presses outside matches, where bots pressed at the end itself
constexpr uint32 MashGapMs = 30;
// A button pressed this recently is familiar, in this fight or the one before
constexpr uint32 FamiliarMs = 15000;
// A wish the bot has not come back to for so long is over, and the next one begins anew: longer than a cast, a channel
// or a control keeps it from asking. The lowest rows and the reaction engine need it: no lower press ends their wishes
constexpr uint32 ForgottenMs = 15000;
constexpr size_t MaxButtons = 32;

// VS.15: start values, settled by VS16. The share of the new buttons that is held, and for how long. The share matters
// more: a bot does not look during its own cast, so before a filler of 3 s the shortest hold costs a whole cast.
constexpr float HeldShareAtSkill1 = 0.8f;
constexpr float HeldShareAtSkill99 = 0.0f;
constexpr float HoldMsAtSkill1 = 700.0f;
constexpr float HoldMsAtSkill99 = 0.0f;
constexpr float HoldSigma = 0.4f;
// Under load a new button is held more often and longer, by this much for each burden (BurdensOf)
constexpr float StretchPerBurden = 0.0f;
constexpr uint8 LowHealthPct = 35;

namespace Salt
{
constexpr uint64 Held = 0xCBBB9D5DC1059ED8ULL;
constexpr uint64 Hold = 0x629A292A367CD507ULL;
}  // namespace Salt

// A button is known by what it uses. Items have an id space of their own
inline uint32 SpellButton(uint32 spellId) { return spellId; }
inline uint32 ItemButton(uint32 itemId) { return itemId | 0x80000000u; }

// Per bot, cached with its skill
struct Hesitation
{
    uint64 Guid = 0;
    float HeldShare = 0.0f;  // 0: no button is ever held
    float HoldMu = 0.0f;     // ln of the median hold
};

// Speed 0 is full ability, as 99
inline Hesitation ComputeHesitation(uint64 guid, uint8 speed, float curveExponent)
{
    float const position = SkillPosition(speed == 0 ? 99 : speed);
    float const holdMs = SkillLerp(HoldMsAtSkill1, HoldMsAtSkill99, position, curveExponent);
    Hesitation hesitation;
    hesitation.Guid = guid;
    hesitation.HeldShare = SkillLerp(HeldShareAtSkill1, HeldShareAtSkill99, position, curveExponent);
    hesitation.HoldMu = std::log(std::max(holdMs, 1.0f));
    return hesitation;
}

struct Button
{
    uint32 Id = 0;
    uint32 PressedMs = 0;  // with Pressed
    uint32 WantedMs = 0;   // the wish, with Wanted: from when
    uint32 HoldMs = 0;     // its draw, 0: not held
    uint32 DueMs = 0;      // it goes from then on
    uint32 AskedMs = 0;    // the last time it was asked for
    uint32 Check = 0;      // the pass that asked last
    float Rank = 0.0f;     // the row it was asked at
    uint8 Engine = 0;
    bool Pressed = false;
    bool Wanted = false;
};

struct State
{
    std::array<Button, MaxButtons> Buttons{};
    uint32 Count = 0;
    uint32 Check = 0;        // the running pass, of whichever engine
    uint32 FreeSinceMs = 0;  // the end of the last global cooldown or own cast, ahead while it runs
    uint32 ReadyMs = 0;      // the hands are ready after a hold (HoldEnd.h), 0: no such wait
    uint32 ReadyUpdate = 0;  // the server update a hold was broken in, with ReadyMs, 0: it ran out
    uint32 Going = 0;        // the button that is going out just now (GoingOut), 0: none
    uint8 Engine = 0;
    bool Opening = true;  // no press on the global cooldown yet in this fight
};

// How a press came about
struct Pressed
{
    bool New = false;     // it had a wish: a button the moment newly asked for
    uint32 HoldMs = 0;    // the wish's draw, 0: not held
    uint32 WaitedMs = 0;  // since the wish began
};

inline bool IsFamiliar(Button const& button, uint32 nowMs)
{
    return button.Pressed && nowMs - button.PressedMs <= FamiliarMs;
}

inline bool IsWanted(Button const& button, uint32 nowMs)
{
    return button.Wanted && nowMs - button.AskedMs <= ForgottenMs;
}

inline Pressed CameAbout(Button const& button, uint32 nowMs)
{
    Pressed pressed;
    if (IsWanted(button, nowMs))
    {
        pressed.New = true;
        pressed.HoldMs = button.HoldMs;
        pressed.WaitedMs = nowMs - button.WantedMs;
    }

    return pressed;
}

inline uint32 BurdensOf(Load const& load)
{
    return (load.Enemies > 1 ? load.Enemies - 1 : 0) + load.OpenEvents + (load.HealthPct < LowHealthPct ? 1 : 0) +
           (load.LostControl ? 1 : 0);
}

// The hold of a wish, 0 for none: the same whenever it is asked. stretch: 1 without load
inline uint32 DrawHoldMs(Hesitation const& hesitation, uint32 id, uint32 wantedMs, float stretch)
{
    uint64 const hash =
        SplitMix64(SplitMix64(hesitation.Guid ^ Salt::Held) ^ ((static_cast<uint64>(id) << 32) | wantedMs));
    if (UnitFromHash(hash) >= hesitation.HeldShare * stretch)
        return 0;

    double const drawn = std::exp(hesitation.HoldMu + HoldSigma * Probit(UnitFromHash(SplitMix64(hash ^ Salt::Hold))));
    return std::max(1u, static_cast<uint32>(drawn * stretch + 0.5));
}

// The button's place, Count for one the bot neither wants nor has pressed lately
inline uint32 IndexOf(State const& state, uint32 id)
{
    uint32 index = 0;
    while (index < state.Count && state.Buttons[index].Id != id)
        ++index;

    return index;
}

inline Button* Find(State& state, uint32 id)
{
    uint32 const index = IndexOf(state, id);
    return index < state.Count ? &state.Buttons[index] : nullptr;
}

// A slot for another button: one that is neither wanted nor familiar, a new one, or that of the oldest press; nullptr
// when all are wanted. So the slots in use stay few: the buttons of the last 15 s and the wishes.
inline Button* SlotFor(State& state, uint32 id, uint32 nowMs)
{
    Button* slot = nullptr;
    bool spare = false;
    for (uint32 index = 0; index < state.Count && !spare; ++index)
    {
        Button& button = state.Buttons[index];
        if (IsWanted(button, nowMs))
            continue;

        spare = !IsFamiliar(button, nowMs);
        if (spare || !slot || nowMs - button.PressedMs > nowMs - slot->PressedMs)
            slot = &button;
    }

    if (!spare && state.Count < MaxButtons)
        slot = &state.Buttons[state.Count++];

    if (slot)
    {
        *slot = Button();
        slot->Id = id;
    }

    return slot;
}

// Whether the first press after a hold still waits
inline bool HandsWait(State const& state, uint32 nowMs) { return state.ReadyMs && Before(nowMs, state.ReadyMs); }

inline void ForgetHandsWait(State& state, uint32 nowMs)
{
    if (!HandsWait(state, nowMs))
        state.ReadyMs = 0;
}

// A fight ends every wish, and its first press on the global cooldown is free, with all that goes beside it before.
// What the bot pressed just before stays familiar (and no
// familiar button has a wish).
inline void BeginFight(State& state, uint32 nowMs)
{
    uint32 kept = 0;
    for (uint32 index = 0; index < state.Count; ++index)
        if (IsFamiliar(state.Buttons[index], nowMs))
            state.Buttons[kept++] = state.Buttons[index];

    state.Count = kept;
    state.Opening = true;
    state.FreeSinceMs = nowMs - MashGapMs;  // unless the first check finds it busy
    ForgetHandsWait(state, nowMs);
}

// What is left of the bot's global cooldown or its own cast, the longer one; 0 for neither, also after a cast that
// broke off. To be told at the start of a check (BeginCheck does) and after a press
inline void NoteBusy(State& state, uint32 leftMs, uint32 nowMs)
{
    if (leftMs != 0 || Before(nowMs, state.FreeSinceMs))
        state.FreeSinceMs = nowMs + leftMs;
    ForgetHandsWait(state, nowMs);
}

// The end of the mash gap. A press off the global cooldown begins none: the cast right after it shares its gap, as
// players bind them together
inline uint32 GapEnd(State const& state) { return state.FreeSinceMs + MashGapMs; }

// When the bot may press again: after the gap, and after a hold once its hands are ready
inline uint32 FreeAt(State const& state) { return state.ReadyMs ? Later(GapEnd(state), state.ReadyMs) : GapEnd(state); }

// The bot broke off its own cast for the press that follows at once: one act, without a gap between
inline void EndGap(State& state, uint32 nowMs) { state.FreeSinceMs = nowMs - MashGapMs; }

inline bool IsFree(State const& state, uint32 nowMs) { return !Before(nowMs, FreeAt(state)); }

// When a press goes that is due at dueMs, by its hold or by its event: the waits run side by side
inline uint32 PressAt(State const& state, uint32 dueMs) { return Later(FreeAt(state), dueMs); }

// One pass of an engine begins. engine: any number of its own, for the ranks of two engines do not compare
inline void BeginCheck(State& state, uint8 engine, uint32 busyMs, uint32 nowMs)
{
    NoteBusy(state, busyMs, nowMs);
    state.Engine = engine;
    ++state.Check;
}

// Whether the button may go now. load: what weighs on the bot, or a call that gives it, made only for a draw. rank: its
// row, higher is asked first (the relevance before any multiplier). cooldownOver: its own cooldown only, asked for a
// new button alone; one that still cools down is not held, it is not possible anyway, and its wish begins when it is
// ready.
template <typename LoadNow, typename CooldownOver>
bool Ask(State& state, Hesitation const& hesitation, uint32 id, float rank, LoadNow&& load, uint32 nowMs,
         CooldownOver&& cooldownOver)
{
    if (state.Opening || hesitation.HeldShare <= 0.0f)
        return true;

    Button* button = Find(state, id);
    if (!button || !IsWanted(*button, nowMs))
    {
        if ((button && IsFamiliar(*button, nowMs)) || !cooldownOver())
            return true;

        if (!button)
            button = SlotFor(state, id, nowMs);

        if (!button)
            return true;

        button->Wanted = true;
        button->WantedMs = nowMs;
        uint32 burdens = 0;
        if constexpr (std::is_invocable_v<LoadNow>)
            burdens = StretchPerBurden > 0.0f ? BurdensOf(load()) : 0;
        else
            burdens = BurdensOf(load);

        button->HoldMs = DrawHoldMs(hesitation, id, nowMs, 1.0f + StretchPerBurden * burdens);
        button->DueMs = nowMs + button->HoldMs;
    }

    button->AskedMs = nowMs;
    // A button on two rows counts at the higher one
    if (button->Check != state.Check)
    {
        button->Check = state.Check;
        button->Engine = state.Engine;
        button->Rank = rank;
    }

    return !Before(nowMs, button->DueMs);
}

// The moment the button's hold ends, now when it is not held
inline uint32 DueFor(State const& state, uint32 id, uint32 nowMs)
{
    uint32 const index = IndexOf(state, id);
    return index < state.Count && state.Buttons[index].Wanted ? Later(nowMs, state.Buttons[index].DueMs) : nowMs;
}

// The bot has settled on the held button: it goes from now on
inline void Release(State& state, uint32 id, uint32 nowMs)
{
    if (Button* const button = Find(state, id); button && button->Wanted && Before(nowMs, button->DueMs))
        button->DueMs = nowMs;
}

// The button went out from the row of that rank. It ends its own wish and those of the rows above it that this check
// did not ask for: the pass came past them, so the moment no longer wants them. Time ends one only when the bot has
// not come back to it for long (ForgottenMs): during its own cast it asks for nothing. global: it is on the global
// cooldown; one beside it (a trinket, a cooldown put before the opener) leaves the fight's opening free
inline Pressed Press(State& state, uint32 id, float rank, uint32 nowMs, bool global = true)
{
    for (uint32 index = 0; index < state.Count; ++index)
    {
        Button& other = state.Buttons[index];
        if (other.Engine == state.Engine && other.Rank > rank && other.Check != state.Check)
            other.Wanted = false;
    }

    if (global)
        state.Opening = false;

    Button* button = Find(state, id);
    if (!button)
        button = SlotFor(state, id, nowMs);

    if (!button)
        return Pressed();

    Pressed const pressed = CameAbout(*button, nowMs);
    button->Wanted = false;
    button->Pressed = true;
    button->PressedMs = nowMs;
    return pressed;
}

// While a button goes out: its spell is cast before Press is told, and the trace writes the press then (Underway)
class GoingOut
{
public:
    // state: nullptr without the pace
    GoingOut(State* state, uint32 id) : _state(state)
    {
        if (_state)
            _state->Going = id;
    }
    ~GoingOut()
    {
        if (_state)
            _state->Going = 0;
    }
    GoingOut(GoingOut const&) = delete;
    GoingOut& operator=(GoingOut const&) = delete;

private:
    State* const _state;
};

// How the press that is going out came about
inline Pressed Underway(State const& state, uint32 nowMs)
{
    uint32 const index = state.Going ? IndexOf(state, state.Going) : state.Count;
    return index < state.Count ? CameAbout(state.Buttons[index], nowMs) : Pressed();
}

// From now to the next hold's end, UINT32_MAX without one. One that is over is not named, or the timer would never rest
inline uint32 NextDue(State const& state, uint32 nowMs)
{
    uint32 next = UINT32_MAX;
    for (uint32 index = 0; index < state.Count; ++index)
        if (Button const& button = state.Buttons[index]; button.Wanted && Before(nowMs, button.DueMs))
            next = std::min(next, button.DueMs - nowMs);

    return next;
}

// From now to the bot's next look by the pace, its timer: the end of the gap, once NoteBusy knows what keeps it busy,
// or the next hold's end; UINT32_MAX for neither. Inside the gap the global cooldown and the cast are over and name no
// time any more
inline uint32 NextLook(State const& state, uint32 nowMs)
{
    uint32 const due = NextDue(state, nowMs);
    return IsFree(state, nowMs) ? due : std::min(due, FreeAt(state) - nowMs);
}
}  // namespace Pace

#endif
