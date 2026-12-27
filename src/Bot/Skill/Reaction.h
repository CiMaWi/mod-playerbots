/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REACTION_H
#define PLAYERBOTS_REACTION_H

#include <algorithm>
#include <array>
#include <cmath>

#include "Define.h"
#include "NaturalReaction.h"
#include "SplitMix64.h"

// The one delay between what a bot sees and what it does about it (skill-reaction S4, S5). Something seen is an Event
// with a key, the moment it is dated from and one due time, drawn from the bot and the key: asking again never draws
// again. Whoever sees it first opens it, whoever answers it adds the answer's price once, and everything that waits for
// it reads the same due time. Pure: no game types, no clock, no allocation, so a selftest compiles it alone. One ring
// per bot, on its map thread.
//
// A check that acts on something: Open (with what it sees now), Add, Passes. A bar seen to be gone: Ended, before the
// Open of whatever its caster casts next. A reference into the ring is good until the next Open.
//
// Times are getMSTime() stamps and wrap: they are compared by their signed difference and no value means "none".
//
// The curves and prices are those of NaturalReaction.h; BotReactions.h keeps a bot's ring.
namespace SkillReaction
{
// What was seen. The first three have a start a player can see; the others begin at the first look and go on while the
// bot keeps looking (QuietGapMs)
enum class Kind : uint8
{
    Cast = 0,      // Unit casts the spell Id, its bar began at StartMs
    Aura,          // on Unit, the spell Id, applied at StartMs
    Ground,        // Unit's effect on the ground, the spell Id, placed at StartMs
    Hit,           // Unit began to hit the bot
    FriendHealth,  // Unit's health fell into the band Id (a lower band is worse)
    BetterTarget,  // Unit is worth switching to
    Control,       // Unit can be controlled
    Danger         // the bot's own: Unit the enemy it comes from or 0, Id what it is (a threat line crossed)
};

inline bool HasVisibleStart(Kind kind) { return kind == Kind::Cast || kind == Kind::Aura || kind == Kind::Ground; }

struct Key
{
    Kind Type = Kind::Cast;
    uint64 Unit = 0;     // the raw guid: a creature and a player can share a counter
    uint32 Id = 0;       // by kind, else 0
    uint32 StartMs = 0;  // the visible start; for the other kinds the moment it happened if the bot knows it, else now
    // What tells this cast or aura from the next of the same spell (GroupClaims::CastIdentity, ReactionKeys.h), 0
    // unknown. No part of the draw
    uint32 Identity = 0;
    // When the bot notices it, if it does not follow this unit (Attention.h): the reaction counts from then. 0: at
    // once. No part of the draw
    uint32 NoticedMs = 0;
};

// What weighs on the bot, one reading per check. A reaction prices the open events only, which it counts itself; the
// hesitation (Pace.h) takes it whole.
struct Load
{
    uint8 Enemies = 0;
    uint8 HealthPct = 100;
    bool LostControl = false;
    uint8 OpenEvents = 0;
};

// What the rule reads of one bot, all of it cached with its skill
struct Bot
{
    uint64 Guid = 0;
    ReactionState State;
    ReactionTypeState Types;
    uint32 MissPercent = 0;
    uint8 Speed = 0;  // 0 = full ability, as 99
    float CurveExponent = 1.0f;
};

// The price of the answer, known to whoever gives it
struct Additions
{
    uint8 Category = 0;    // what the answer turns the bot's focus to (0: nothing)
    uint32 Options = 1;    // the real options it is chosen from
    bool LoadTop = false;  // the event outranks every other open one
    ReactionEase Ease = ReactionEase::Common;
    bool Behind = false;     // outside the bot's view
    ReactionExpects Expects = ReactionExpects::Nothing;
    bool Thinks = false;     // the answer takes a decision
    ReactionThinkDepth Depth = ReactionThinkDepth::Shortcut;
};

struct Event
{
    Key What;                // as first seen: the draw's seed
    uint32 SeenStartMs = 0;  // the start the next look is held against: moves on with a push, not with the wavering
    uint32 SeenId = 0;       // the band last seen, before the answer the worst one
    uint32 LastLookMs = 0;
    uint32 AtMs = 0;      // dated from
    uint32 DueMs = 0;     // the answer reaches the server
    uint32 FloorMs = 0;   // no answer before it: the human minimum after what the bot last saw change
    uint32 DrawMs = 0;    // the reaction without additions
    uint32 BarEndMs = 0;  // with Picked: when the bar runs out, as last seen
    uint32 GoneMs = 0;    // with BarGone
    uint32 LagMs = 0;     // with BarGone: a press due this long after it can no longer be held back

    // The additions, for the trace
    uint32 CostMs = 0;   // choice, load, ease and think
    uint32 ThinkMs = 0;  // the think part of it
    ReactionType Type = ReactionType::Simple;
    ReactionEase Ease = ReactionEase::Common;
    uint8 Category = 0;
    uint8 Options = 1;
    uint8 Load = 0;
    bool Behind = false;
    bool Switched = false;

    bool Used = false;
    bool Missed = false;    // overlooked at first: due at the second look
    bool Added = false;     // the additions are in
    bool Answered = false;  // it has passed
    bool Pressed = false;   // the answer is out
    bool AfterBar = false;  // that answer was tried on a bar already gone: it cut nothing
    bool Picked = false;    // the bot chose it as the cast to stop
    bool Skipped = false;   // no answer will do
    bool Closed = false;    // something newer took its place
    bool BarGone = false;
    bool RanOut = false;  // with BarGone: at its foreseeable end
};

// VS.15: what the plan calls start values, settled by VS16
constexpr size_t RingSize = 16;
// A start worked out from the time left moves with the server tick it is read in. A cast broken off and begun again
// this soon after the first began is taken for the first: a human's answer to that one is already under way
constexpr uint32 SameStartMs = 200;
// Damage moves a cast's start later by up to 500 ms and does so twice at most (core Spell::Delayed)
constexpr uint32 PushbackReachMs = 1000;
// What has no visible start is over once the bot has not looked for so long. More than the longest regular check in
// combat (BotEvents::FALLBACK_COMBAT_MS, the stagger and a tick) and the waits its actions ask for, or an event would
// begin anew at each look and its answer never be due
constexpr uint32 QuietGapMs = 3500;
// Away: a wait longer than any cast or channel of the bot ends what it had in view; and what an unasked event loses
constexpr uint32 AwayMaxMs = 12000;
constexpr uint32 AwayUnseenMs = 2000;
// The second look at a missed event comes a second draw later, this many times as long: attention has to come back
// to it (about 3 s at skill 1, under 1 s at 99)
constexpr uint32 MissStretch = 3;
// How long a human needs to hold back an action already under way: 200 to 250 ms for most, less when trained
constexpr float StopMsAtSkill1 = 250.0f;
constexpr float StopMsAtSkill99 = 150.0f;
constexpr float StopSigma = 0.25f;  // the spread of a simple reaction (SigmaAtSkill99)
// A press due just within the lag goes out at the next look: a server tick under load
constexpr uint32 LateLookMs = 200;

namespace Salt
{
constexpr uint64 SecondLook = 0x1F83D9ABFB41BD6BULL;
constexpr uint64 Stop = 0x5BE0CD19137E2179ULL;
}  // namespace Salt

struct Ring
{
    std::array<Event, RingSize> Events{};
    ReactionFocus Focus;
};

inline bool Before(uint32 aMs, uint32 bMs) { return static_cast<int32>(aMs - bMs) < 0; }

inline uint32 Later(uint32 aMs, uint32 bMs) { return Before(aMs, bMs) ? bMs : aMs; }

// What lies between the bot and the server on top of its reaction, in every due time
inline uint32 TransitMs(ReactionParams const& params) { return params.PingMs + params.DisplayMs; }

inline uint64 KeyHash(Bot const& bot, Key const& key)
{
    uint64 hash = SplitMix64(bot.Guid ^ ReactionSalt::Event);
    hash = SplitMix64(hash ^ key.Unit);
    hash = SplitMix64(hash ^ ((static_cast<uint64>(key.Id) << 32) | key.StartMs));
    return SplitMix64(hash ^ static_cast<uint64>(key.Type));
}

// The bot's reaction to the key, for who needs the length and no event
inline uint32 DrawMs(Bot const& bot, ReactionParams const& params, Key const& key)
{
    return ReactionMs(bot.State, params.MinMs, KeyHash(bot, key));
}

// The moment to count from: the key's, unless it lies too far back (the bot turns to it now) or ahead
inline uint32 DateOf(Key const& key, uint32 nowMs)
{
    return nowMs - key.StartMs > REACTION_MAX_STAMP_AGE_MS ? nowMs : key.StartMs;
}

// The start of what the bot sees for the first time and nothing dates. Something it did not foresee at surpriseMs (0:
// nothing) brought it to look, up to lookMs later: that look is part of its reaction and not a wait before it
inline uint32 FirstLook(uint32 surpriseMs, uint32 lookMs, uint32 nowMs)
{
    return surpriseMs ? Later(surpriseMs, nowMs - lookMs) : nowMs;
}

// The bot has not noticed it yet: it knows nothing of it
inline bool Unnoticed(Event const& event, uint32 nowMs) { return Before(nowMs, event.AtMs); }

// What the bot would have noticed at its next look it notices now or at noticedMs (0: now), if that is sooner: it has
// begun to follow the unit
inline void NoticeSooner(Event& event, uint32 noticedMs, uint32 nowMs)
{
    uint32 const atMs = noticedMs ? Later(noticedMs, nowMs) : nowMs;
    if (event.Answered || !Before(atMs, event.AtMs))
        return;

    uint32 const soonerMs = event.AtMs - atMs;
    event.AtMs -= soonerMs;
    event.DueMs -= soonerMs;
    event.FloorMs -= soonerMs;
}

inline uint32 Due(Event const& event) { return event.DueMs; }

// From now to the due time, 0 once it is over
inline uint32 DueInMs(Event const& event, uint32 nowMs) { return Before(nowMs, event.DueMs) ? event.DueMs - nowMs : 0; }

// Its cause may still stand, as far as the bot has looked
inline bool Lasts(Event const& event, uint32 nowMs)
{
    return event.Used && !event.Closed && (HasVisibleStart(event.What.Type) || nowMs - event.LastLookMs <= QuietGapMs);
}

// The band of a friend's health: tenths, 0 the worst
inline uint32 HealthBand(float healthPct) { return static_cast<uint32>(std::clamp(healthPct, 0.0f, 100.0f)) / 10; }

// It passes now or will, if nothing changes. A bar that is gone lets out only what was due before the bot could stop
// itself, once, and nothing after its foreseeable end.
inline bool CanPass(Event const& event, uint32 nowMs)
{
    if (event.Skipped || !Lasts(event, nowMs))
        return false;

    if (!event.BarGone)
        return true;

    uint32 const heldFromMs = event.GoneMs + event.LagMs;
    return !event.RanOut && !event.Pressed && !Before(heldFromMs, event.DueMs) &&
           !Before(heldFromMs + LateLookMs, nowMs);
}

inline bool Ready(Event const& event, uint32 nowMs) { return CanPass(event, nowMs) && !Before(nowMs, event.DueMs); }

// The bot's reaction to it runs and occupies the bot: until the answer is due, whether one can be given then or not
inline bool IsOpen(Event const& event, uint32 nowMs)
{
    return Before(nowMs, event.DueMs) && !Unnoticed(event, nowMs) && !event.Answered && !event.BarGone &&
           CanPass(event, nowMs) && nowMs - event.LastLookMs <= QuietGapMs;
}

inline uint32 OpenEvents(Ring const& ring, uint32 nowMs, Event const* except = nullptr)
{
    uint32 count = 0;
    for (Event const& event : ring.Events)
        count += &event != except && IsOpen(event, nowMs) ? 1 : 0;

    return count;
}

// Whether the key is a running event's
enum class Match : uint8
{
    Other,
    Same,
    Changed  // the same, with a change the bot has to take in
};

inline Match MatchOf(Event const& event, Key const& key, uint32 nowMs)
{
    if (!Lasts(event, nowMs) || event.BarGone || event.What.Type != key.Type || event.What.Unit != key.Unit)
        return Match::Other;

    // A friend that falls further is the same trouble. Before the answer the bot has to take the fall in; after it the
    // bot watches this patient, and its next heal is no reaction (VR20: with a new one for each band a healer stood
    // idle beside a dying patient). A friend that recovers is no news either.
    if (key.Type == Kind::FriendHealth)
        return key.Id < event.SeenId && !event.Answered ? Match::Changed : Match::Same;

    if (key.Id != event.What.Id)
        return Match::Other;

    if (!HasVisibleStart(key.Type))
        return Match::Same;

    // Another cast than the one known is a new bar, however short the pause between them. The same identity proves
    // nothing for a cast (the memory of one that is over is used again); for an aura it carries the moment it was
    // applied, so one that is refreshed goes on: it would put the answer off with every refresh.
    if (key.Identity && event.What.Identity)
    {
        if (key.Type == Kind::Cast && key.Identity != event.What.Identity)
            return Match::Other;

        if (key.Type != Kind::Cast && key.Identity == event.What.Identity)
            return Match::Same;
    }

    // What began well before the bot's last look was there then: the same bar, its start moved by damage (a cast's
    // later, a channel's earlier), or the same spell of another caster. A start just before the look says nothing: a
    // spell cast right after the last one, or put on again right after its dispel, is dated up to a tick too early
    if (!Before(event.SeenStartMs + SameStartMs, key.StartMs) || Before(key.StartMs, event.LastLookMs - SameStartMs))
        return Match::Same;

    // Any other is a new one, unless damage can have moved a young bar that far. A break the bot was not told of
    // (Ended) looks the same, so either way the answer waits for the human minimum after the new start.
    if (key.Type == Kind::Cast && key.StartMs - event.What.StartMs <= PushbackReachMs)
        return Match::Changed;

    return Match::Other;
}

// The slot of a new event: a free one, else the one of those that are done with (answered, over, or forgotten) that
// the bot looked at longest ago, else of all
inline Event& SlotFor(Ring& ring, uint32 nowMs)
{
    Event* oldest = nullptr;
    bool oldestDone = false;
    for (Event& event : ring.Events)
    {
        if (!event.Used)
            return event;

        bool const forgotten = nowMs - event.LastLookMs > QuietGapMs && !Before(nowMs, event.DueMs);
        bool const done = event.Answered || forgotten || !CanPass(event, nowMs);
        if (!oldest || (done && !oldestDone) ||
            (done == oldestDone && nowMs - event.LastLookMs > nowMs - oldest->LastLookMs))
        {
            oldest = &event;
            oldestDone = done;
        }
    }

    return *oldest;
}

// The bot sees the key now: its event, begun if it is none it knows. A unit has one bar and a friend one state of
// health, and a spell put on again replaces itself: the new event closes the one it follows.
inline Event& Open(Ring& ring, Bot const& bot, ReactionParams const& params, Key const& key, uint32 nowMs)
{
    uint32 const soonestMs = params.MinMs + TransitMs(params);
    for (Event& event : ring.Events)
    {
        Match const match = MatchOf(event, key, nowMs);
        if (match == Match::Other)
            continue;

        if (match == Match::Changed)
        {
            event.FloorMs = Later(event.FloorMs, DateOf(key, nowMs) + soonestMs);
            event.DueMs = Later(event.DueMs, event.FloorMs);
        }

        // Moved with every look, the start would follow a caster that breaks off and begins again all the time
        if (Before(event.SeenStartMs + SameStartMs, key.StartMs))
            event.SeenStartMs = key.StartMs;

        // The worst band until the answer: health that wavers over a band's edge would put the answer off for good
        event.SeenId = event.Answered ? key.Id : std::min(event.SeenId, key.Id);
        event.LastLookMs = nowMs;
        if (!event.What.Identity)
            event.What.Identity = key.Identity;

        NoticeSooner(event, key.NoticedMs, nowMs);
        return event;
    }

    for (Event& event : ring.Events)
        if (event.Used && !event.BarGone && event.What.Type == key.Type && event.What.Unit == key.Unit &&
            (key.Type == Kind::Cast || key.Type == Kind::FriendHealth || event.What.Id == key.Id))
            event.Closed = true;

    uint32 const load = std::min(OpenEvents(ring, nowMs), params.Load.MaxEvents);
    Event& event = SlotFor(ring, nowMs);
    event = Event();
    event.Used = true;
    event.What = key;
    event.AtMs = DateOf(key, nowMs);
    // Each beginning of what has no visible start is another event, whatever the caller knew of it
    if (!HasVisibleStart(key.Type))
        event.What.StartMs = event.AtMs;

    event.SeenStartMs = event.What.StartMs;
    if (key.NoticedMs)
        event.AtMs = Later(event.AtMs, key.NoticedMs);

    event.SeenId = key.Id;
    event.LastLookMs = nowMs;

    uint64 const hash = KeyHash(bot, event.What);
    event.DrawMs = ReactionMs(bot.State, params.MinMs, hash);
    event.FloorMs = event.AtMs + soonestMs;
    event.DueMs = event.AtMs + TransitMs(params) + event.DrawMs;
    uint32 const missPercent = bot.MissPercent + LoadMissPercent(bot.Types, load, false);
    event.Missed = SplitMix64(hash ^ ReactionSalt::Miss) % 100 < missPercent;
    if (event.Missed)
        event.DueMs += MissStretch * ReactionMs(bot.State, params.MinMs, SplitMix64(hash ^ Salt::SecondLook));

    return event;
}

// The trouble of the key, one without a visible start, had stopped and stands again since the key's start: the event
// that began before it is over, however short the pause
inline void Anew(Ring& ring, Key const& key)
{
    for (Event& event : ring.Events)
        if (event.Used && !HasVisibleStart(key.Type) && event.What.Type == key.Type && event.What.Unit == key.Unit &&
            event.What.Id == key.Id && Before(event.What.StartMs, key.StartMs))
            event.Closed = true;
}

// The price of the answer, once per event and none once an answer has passed: the reaction is over
inline void Add(Ring& ring, Event& event, Bot const& bot, ReactionParams const& params, Additions const& additions,
                uint32 nowMs)
{
    if (event.Added || event.Answered)
        return;

    bool const predicted = additions.Expects == ReactionExpects::This && bot.Types.AnticipateShare > 0.0f;
    bool const misled = additions.Expects == ReactionExpects::Other && bot.Types.WrongShare > 0.0f;
    bool const choice = !predicted && additions.Options >= 2;
    uint32 const load = std::min(OpenEvents(ring, nowMs, &event), params.Load.MaxEvents);
    event.Added = true;
    event.Category = additions.Category;
    event.Type = predicted ? ReactionType::Anticipated
                 : misled  ? ReactionType::Misled
                 : choice  ? ReactionType::Choice
                           : ReactionType::Simple;
    event.Options = static_cast<uint8>(std::min<uint32>(additions.Options, 255));
    event.Load = static_cast<uint8>(load);
    event.Ease = additions.Ease;
    event.Behind = additions.Behind;
    event.Switched = ReactionFocusElsewhere(ring.Focus, params, additions.Category, nowMs);
    event.ThinkMs = additions.Thinks ? ThinkCostMs(bot.Types, additions.Depth) : 0;
    event.CostMs = (choice ? HickCostMs(bot.Types, additions.Options, params.Choice.MaxOptions) : 0) +
                   LoadPenaltyMs(bot.Types, load, additions.LoadTop) + EaseCostMs(bot.Types, additions.Ease) +
                   event.ThinkMs;

    uint64 const hash = KeyHash(bot, event.What);
    uint32 const saved =
        predicted ? event.DrawMs - AnticipatedMs(event.DrawMs, bot.Types.AnticipateShare, params.MinMs) : 0;
    uint32 const added = event.CostMs + (misled ? MisledMs(event.DrawMs, bot.Types.WrongShare) : 0) +
                         (event.Behind ? BehindPenaltyMs(params, hash) : 0) +
                         (event.Switched ? SwitchCostMs(params, hash) : 0);
    event.DueMs = Later(event.DueMs + added - saved, event.FloorMs);
}

// Whether the answer may go now. The first pass turns the bot's focus to it; later ones do not, because the engine asks
// for every queued action, executed or not, and a category that stays active would hold the focus for good.
inline bool Passes(Ring& ring, Event& event, uint32 nowMs)
{
    if (!Ready(event, nowMs))
        return false;

    if (!event.Answered && event.Category != 0)
    {
        ring.Focus.Category = event.Category;
        ring.Focus.AtMs = nowMs;
    }

    event.Answered = true;
    return true;
}

// The bar the event is about was gone at goneMs; it would have run to barEndMs. A press the bot could no longer hold
// back still goes out: one due within the lag, the time to see that the bar is gone and to stop. Nothing goes out after
// a bar that ran its time, or for anything else that is gone (an aura: barEndMs = goneMs), nor after a bar the bot had
// not looked at for QuietGapMs: that one ended unseen, and what is gone now is another. A bar that went before the one
// in view began was an older one.
inline void Ended(Event& event, Bot const& bot, ReactionParams const& params, uint32 goneMs, uint32 barEndMs)
{
    if (!event.Used || event.Closed || event.BarGone || Before(goneMs, event.SeenStartMs))
        return;

    float const median =
        SkillLerp(StopMsAtSkill1, StopMsAtSkill99, SkillPosition(bot.Speed == 0 ? 99 : bot.Speed), bot.CurveExponent);
    ReactionState const stop{std::log(median), StopSigma};
    event.BarGone = true;
    event.GoneMs = goneMs;
    event.RanOut =
        !Before(goneMs, barEndMs - params.Memory.EndToleranceMs) || Before(event.LastLookMs + QuietGapMs, goneMs);
    event.LagMs = TransitMs(params) + ReactionMs(stop, 0, SplitMix64(KeyHash(bot, event.What) ^ Salt::Stop));
}

// The bot still has it in view, whatever it would be keyed by now
inline void Look(Event& event, uint32 nowMs) { event.LastLookMs = nowMs; }

// Between two of its checks, at fromMs and toMs, the bot could not look (its own cast or channel, a wait an action
// asked for, a slow regular check): no quiet gap for what it looked at in the first one. What it did not look at then
// was perhaps only outranked by the action that made it wait, so it lasts through one such wait and not through a
// second; once answered not even through one, or the old answer would pass for the next trouble at once. Only for what
// has no visible start, which nothing else keeps
inline void Away(Ring& ring, uint32 fromMs, uint32 toMs)
{
    if (toMs - fromMs > AwayMaxMs)
        return;

    for (Event& event : ring.Events)
    {
        if (!event.Used || HasVisibleStart(event.What.Type) || Before(event.LastLookMs + QuietGapMs, fromMs))
            continue;

        bool const unseen = Before(event.LastLookMs, fromMs);
        if (unseen && event.Answered)
            continue;

        uint32 const idleMs = unseen ? fromMs - event.LastLookMs + AwayUnseenMs : 1;
        event.LastLookMs = Later(event.LastLookMs, toMs - idleMs);
    }
}

// The answer is out: after the bar's end there is no second one. While it runs, another button needs no new reaction.
inline void Press(Event& event) { event.Pressed = true; }

// The same for whatever the bot has seen of the kind about the unit
inline void PressAt(Ring& ring, Kind kind, uint64 unit)
{
    for (Event& event : ring.Events)
        if (event.Used && event.What.Type == kind && event.What.Unit == unit)
            Press(event);
}

// The bot's own press cut this bar, the one that went at goneMs
inline bool CutBar(Event const& event, uint32 goneMs)
{
    return event.Pressed && !event.AfterBar && event.BarGone && event.GoneMs == goneMs;
}

// The bot chose this cast to stop, whose bar runs out at barEndMs: if it goes before, LatePick still knows it and its
// unit
inline void Pick(Event& event, uint32 barEndMs)
{
    event.Picked = true;
    event.BarEndMs = barEndMs;
}

// No answer can come in time (or need come): none for this event any more
inline void Skip(Event& event) { event.Skipped = true; }

// From now to the earliest due time ahead, UINT32_MAX without one: a timer of the bot. One that is over is not named,
// or the timer would never rest. What has no visible start is over once the bot has not looked for QuietGapMs, so where
// its due time lies beyond that the timer comes for a look before
inline uint32 NextDue(Ring const& ring, uint32 nowMs)
{
    uint32 next = UINT32_MAX;
    for (Event const& event : ring.Events)
    {
        if (!Before(nowMs, event.DueMs) || !CanPass(event, nowMs))
            continue;

        uint32 wakeMs = event.DueMs;
        if (!HasVisibleStart(event.What.Type) && Before(event.LastLookMs + QuietGapMs, event.DueMs))
        {
            wakeMs = event.LastLookMs + QuietGapMs - LateLookMs;
            if (!Before(nowMs, wakeMs))
                continue;
        }

        next = std::min(next, wakeMs - nowMs);
    }

    return next;
}

// The answer to a running cast the bot picked is due and not out yet: it waits for its reach, its power or a cooldown,
// and the bar does not wait. Nobody tells the bot of a bar that ran its time, so its foreseen end ends the wait
inline bool KickWaits(Ring const& ring, uint32 nowMs)
{
    for (Event const& event : ring.Events)
        if (event.What.Type == Kind::Cast && event.Picked && !event.Pressed && !event.BarGone &&
            Before(nowMs, event.BarEndMs) && Ready(event, nowMs))
            return true;

    return false;
}

// Its answer became due within the last QuietGapMs, however long ago the bot last looked, and may wait for the global
// cooldown
inline bool IsDue(Event const& event, Kind kind, uint32 nowMs)
{
    return event.What.Type == kind && Ready(event, nowMs) && nowMs - event.DueMs <= QuietGapMs;
}

// The event of the kind that is due (IsDue): a question asked at intervals is asked now. nullptr for none; Ended takes
// one out whose cause is gone
inline Event* DueEvent(Ring& ring, Kind kind, uint32 nowMs)
{
    for (Event& event : ring.Events)
        if (IsDue(event, kind, nowMs))
            return &event;

    return nullptr;
}

// The last the bot saw of the kind about the unit, its bar gone or not, the running one first (a bar lost from view
// and seen again has the same start as before); nullptr for none
inline Event* Latest(Ring& ring, Kind kind, uint64 unit)
{
    Event* latest = nullptr;
    for (Event& event : ring.Events)
        if (event.Used && !event.Closed && event.What.Type == kind && event.What.Unit == unit &&
            (!latest || (latest->BarGone && !event.BarGone) ||
             (latest->BarGone == event.BarGone && Before(latest->AtMs, event.AtMs))))
            latest = &event;

    return latest;
}

// The event of the kind the bot looked at last and within the quiet gap, whoever it comes from; id only for a kind
// without a visible start. For an answer to one trouble that shows in two ways. nullptr for none
inline Event* Underway(Ring& ring, Kind kind, uint32 id, uint32 nowMs)
{
    Event* latest = nullptr;
    for (Event& event : ring.Events)
        if (event.What.Type == kind && Lasts(event, nowMs) && nowMs - event.LastLookMs <= QuietGapMs &&
            (HasVisibleStart(kind) || event.What.Id == id) && (!latest || Before(latest->LastLookMs, event.LastLookMs)))
            latest = &event;

    return latest;
}

// The cast the bot had picked whose bar is gone and whose press still goes out, now or when it is due; unit: of this
// one only. nullptr for none
inline Event* LatePick(Ring& ring, uint32 nowMs, uint64 unit = 0)
{
    for (Event& event : ring.Events)
        if (event.Picked && event.BarGone && (!unit || event.What.Unit == unit) && CanPass(event, nowMs))
            return &event;

    return nullptr;
}
}  // namespace SkillReaction

#endif
