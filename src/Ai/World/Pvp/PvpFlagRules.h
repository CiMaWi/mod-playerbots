/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPFLAGRULES_H
#define _PLAYERBOT_PVPFLAGRULES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

// The rules of a persistent bot's PvP flag (WP58), without the game: tests/pvp-flag-selftest.cpp checks the code the
// server runs. The wish is what a player sets by /pvp (PLAYER_FLAGS_IN_PVP); the flag is what others see (IsPvP). The
// wish is up while a reason holds, and after the last one until no enemy player is near. PvpFlag.cpp is the glue. The
// bot's choice (WP59), when the reason Willing comes and goes, stands at the end; FightEnthusiasm.cpp asks it
namespace WorldPvp
{
// Why a bot wants its flag up; a bit set
enum class FlagReason : uint8_t
{
    Willing = 1 << 0,    // it would fight (WP59)
    Company = 1 << 1,    // the person it plays with is flagged (WP59)
    Order = 1 << 2,      // that person said so in chat
    Objective = 1 << 3,  // an outdoor PvP objective asks for the flag
    Test = 1 << 4        // a test; the only reason that goes without the wait
};

struct FlagReasonWord
{
    FlagReason reason;
    char const* word;
};

constexpr std::array<FlagReasonWord, 5> FLAG_REASON_WORDS = {{{FlagReason::Willing, "willing"},
                                                              {FlagReason::Company, "company"},
                                                              {FlagReason::Order, "order"},
                                                              {FlagReason::Objective, "objective"},
                                                              {FlagReason::Test, "test"}}};

constexpr uint8_t FlagBit(FlagReason reason) { return static_cast<uint8_t>(reason); }
constexpr bool HasReason(uint8_t reasons, FlagReason reason) { return (reasons & FlagBit(reason)) != 0; }

inline std::string FlagReasonsText(uint8_t reasons)
{
    std::string text;
    for (FlagReasonWord const& row : FLAG_REASON_WORDS)
        if (HasReason(reasons, row.reason))
            text += (text.empty() ? "" : ",") + std::string(row.word);
    return text.empty() ? "none" : text;
}

// The bot must be clear of enemies this long before its wish goes, asked every CHECK_MS [E]
constexpr uint32_t FLAG_CLEAR_MS = 10000;
constexpr uint32_t FLAG_CHECK_MS = 1000;
// How often a bot without a reason looks for a wish nobody asked for [E]; a new zone looks at once
constexpr uint32_t FLAG_LOOK_MS = 60000;
// Each hit in a fight starts the core's timer again, so the wish is not sent again more often than this. It is below
// the 4 s after which the client is shown the timer
constexpr uint32_t FLAG_RENEW_MS = 3000;

enum class FlagPhase : uint8_t
{
    Idle,     // no reason, no wish the owner knows of
    Held,     // a reason holds the wish up
    Lowering  // no reason any more: the wish goes once the bot is clear
};

inline char const* FlagPhaseWord(FlagPhase phase)
{
    return phase == FlagPhase::Held ? "held" : phase == FlagPhase::Lowering ? "lowering" : "idle";
}

// How long the bot has been clear of enemies (ClearLongEnough)
struct ClearWatch
{
    bool checked = false;  // checkedMs is set
    bool clear = false;    // clear since clearMs
    uint32_t checkedMs = 0;
    uint32_t clearMs = 0;
};

struct FlagState : ClearWatch
{
    uint8_t reasons = 0;
    // The reasons at the last update that had one: what the lowering's rows name; 0 for a wish nobody asked for
    uint8_t heldBy = 0;
    FlagPhase phase = FlagPhase::Idle;
    bool skipsWait = false;  // the last reason to go was a test's
    bool looked = false;     // lookedMs and lookedZone are set
    bool sent = false;       // sentMs is set
    uint32_t lookedMs = 0;
    uint32_t lookedZone = 0;
    uint32_t loweringMs = 0;
    uint32_t sentMs = 0;
};

// What the owner reads of the bot at an update that has work
struct FlagFacts
{
    // A battleground, an arena or enemy ground: the core forces the flag there and the owner leaves it alone
    bool forcedGround = false;
    bool alive = true;
    bool wish = false;
    bool flagged = false;
    bool timer = false;  // the core's timer runs: the flag goes at its end, wish or not
};

enum class FlagRequest : uint8_t
{
    None,
    Up,
    Down
};

// The PvpFlag rows (event-words.md)
constexpr char const* FLAG_ROW_UP = "up";
constexpr char const* FLAG_ROW_WANTED_DOWN = "wanted_down";
constexpr char const* FLAG_ROW_DOWN = "down";

// The amount of an up and a wanted_down row: the bot's enthusiasm and its fight line in whole points, 10 bits each
constexpr uint32_t FLAG_NUMBER_BITS = 10;
constexpr int64_t FlagPoints(double number)
{
    return static_cast<int64_t>(std::clamp(number, 0.0, static_cast<double>((1 << FLAG_NUMBER_BITS) - 1)) + 0.5);
}
constexpr int64_t FlagNumbers(double value, double line)
{
    return FlagPoints(value) | FlagPoints(line) << FLAG_NUMBER_BITS;
}

struct FlagTurn
{
    FlagRequest request = FlagRequest::None;
    char const* row = nullptr;
    uint8_t reasons = 0;
    uint32_t seconds = 0;  // of a down row: since the last reason went
};

// Whether the realm type sets a random bot's flag at its login and refresh (as before WP58)
constexpr bool RealmSetsFlag(bool on, bool persistent) { return !on || !persistent; }

// Whether that takes the saved wish too: a persistent bot's is ours, from when the switch was on. Left alone it would
// keep the flag up once enemy ground has raised it
constexpr bool RealmTakesWish(bool on, bool persistent) { return !on && persistent; }

// While the switch is off no reason raises the flag
inline bool RaiseReason(FlagState& state, FlagReason reason, bool on)
{
    if (!on)
        return false;
    state.reasons |= FlagBit(reason);
    state.skipsWait = false;
    return true;
}

inline void DropReason(FlagState& state, FlagReason reason)
{
    if (!HasReason(state.reasons, reason))
        return;
    state.reasons &= static_cast<uint8_t>(~FlagBit(reason));
    state.skipsWait = !state.reasons && reason == FlagReason::Test;
}

inline bool FlagLookDue(FlagState const& state, uint32_t zone, uint32_t nowMs)
{
    return !state.looked || state.lookedZone != zone || nowMs - state.lookedMs >= FLAG_LOOK_MS;
}

// Nothing to do in this update: the test every bot pays
inline bool FlagRests(FlagState const& state, uint32_t zone, uint32_t nowMs)
{
    return !state.reasons && state.phase == FlagPhase::Idle && !FlagLookDue(state, zone, nowMs);
}

// The wish must be sent (again): it is down, or a fight or a taxi took the flag from it or is about to
inline bool FlagNeedsUp(FlagState const& state, FlagFacts const& facts, uint32_t nowMs)
{
    if (!facts.wish)
        return true;
    return (!facts.flagged || facts.timer) && (!state.sent || nowMs - state.sentMs >= FLAG_RENEW_MS);
}

inline void SendUp(FlagState& state, FlagTurn& turn, uint32_t nowMs)
{
    turn.request = FlagRequest::Up;
    state.sent = true;
    state.sentMs = nowMs;
}

inline void BeginLowering(FlagState& state, FlagTurn& turn, uint32_t nowMs)
{
    state.phase = FlagPhase::Lowering;
    state.loweringMs = nowMs;
    state.checked = false;
    state.clear = false;
    turn.row = FLAG_ROW_WANTED_DOWN;
    turn.reasons = state.heldBy;
}

// Whether the bot has been clear long enough. enemyNear() (out of PvP combat and no enemy player near is clear) is the
// costly part: asked once every FLAG_CHECK_MS
template <typename EnemyNear>
bool ClearLongEnough(ClearWatch& state, uint32_t nowMs, EnemyNear&& enemyNear)
{
    if (state.checked && nowMs - state.checkedMs < FLAG_CHECK_MS)
        return false;
    state.checked = true;
    state.checkedMs = nowMs;
    if (enemyNear())
    {
        state.clear = false;
        return false;
    }
    if (!state.clear)
    {
        state.clear = true;
        state.clearMs = nowMs;
    }
    return nowMs - state.clearMs >= FLAG_CLEAR_MS;
}

// One update of a bot with the switch on: the request to send and the row to write
template <typename EnemyNear>
FlagTurn FlagStep(FlagState& state, FlagFacts const& facts, uint32_t zone, uint32_t nowMs, EnemyNear&& enemyNear)
{
    FlagTurn turn;
    if (facts.forcedGround)
    {
        state.clear = false;
        return turn;
    }
    if (state.reasons)
    {
        if (state.phase != FlagPhase::Held)
        {
            state.phase = FlagPhase::Held;
            turn.row = FLAG_ROW_UP;
            turn.reasons = state.reasons;
        }
        state.heldBy = state.reasons;
        if (FlagNeedsUp(state, facts, nowMs))
            SendUp(state, turn, nowMs);
        return turn;
    }
    if (state.phase == FlagPhase::Idle)
    {
        if (!FlagLookDue(state, zone, nowMs))
            return turn;
        state.looked = true;
        state.lookedMs = nowMs;
        state.lookedZone = zone;
        state.heldBy = 0;
        // An earlier test's reason does not speak for this wish
        state.skipsWait = false;
        if (facts.wish)
            BeginLowering(state, turn, nowMs);
        return turn;
    }
    // Something else took the wish
    if (!facts.wish)
    {
        state.phase = FlagPhase::Idle;
        return turn;
    }
    if (state.phase == FlagPhase::Held)
    {
        BeginLowering(state, turn, nowMs);
        return turn;
    }
    if (!facts.alive || state.skipsWait || ClearLongEnough(state, nowMs, enemyNear))
    {
        state.phase = FlagPhase::Idle;
        turn.request = FlagRequest::Down;
        turn.row = FLAG_ROW_DOWN;
        turn.reasons = state.heldBy;
        turn.seconds = (nowMs - state.loweringMs) / 1000;
        return turn;
    }
    if (FlagNeedsUp(state, facts, nowMs))
        SendUp(state, turn, nowMs);
    return turn;
}

// --- The bot's choice (WP59) ---

// What is known when a bot sets out on something (RpgStatus::Start)
struct RaiseFacts
{
    bool setsOut = false;      // on work or a trip (StatusEnd::SetsOut), not to a rest
    bool afterDanger = false;  // its last work or trip was given up for danger, a rest in between or not
    bool alive = true;
    bool inCombat = false;
    bool enemyInView = false;     // an enemy player, flagged or not
    bool prohibitedZone = false;  // PvpProhibitedZoneIds
    bool company = false;         // a person is in its group, or owns it
    bool groupGoal = false;       // it goes for its group's dungeon or elite goal
    double value = 0.0;           // its enthusiasm
    double line = 0.0;            // its fight line (FightLine)
    double margin = 0.0;          // Playerbots.WorldPvp.Flag.Margin
};

// Whether the bot chose to fight, so that it may start one: by its own mood, or for an objective it wants to hold. The
// threshold of the entering check holds either way
constexpr bool ChoseToFight(uint8_t reasons, bool atObjective)
{
    return HasReason(reasons, FlagReason::Willing) || (atObjective && HasReason(reasons, FlagReason::Objective));
}

// Whether the bot raises its flag by its own choice: before any meeting, so the choice is visible in it. The value
// never exceeds the scale's top, so a bot whose fight line lies there never does
constexpr bool RaisesWilling(RaiseFacts const& facts)
{
    return facts.setsOut && !facts.afterDanger && facts.alive && !facts.inCombat && !facts.enemyInView &&
           !facts.prohibitedZone && !facts.company && !facts.groupGoal && facts.value > facts.line + facts.margin;
}

struct DropFacts
{
    bool leavesFight = false;  // it leaves a fight by its enthusiasm
    bool killedByPlayer = false;
    bool company = false;  // a person is in its group: that person's flag counts, not its own choice
    double value = 0.0;
    double line = 0.0;
};

// Whether the bot takes its choice back. The flag itself follows by FlagStep: never beside an enemy
constexpr bool DropsWilling(DropFacts const& facts)
{
    return facts.leavesFight || facts.killedByPlayer || facts.company || facts.value < facts.line;
}

// Whether the wish the core restored at login is the bot's own choice still: its saved enthusiasm came back (WP60) and
// lies above its fight line. Else it is a wish nobody asked for
constexpr bool KeepsWish(bool wish, bool restored, double value, double line)
{
    return wish && restored && value > line;
}
}  // namespace WorldPvp

#endif
