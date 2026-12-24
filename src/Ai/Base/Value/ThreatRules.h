/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_THREATRULES_H
#define _PLAYERBOT_THREATRULES_H

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string_view>

#include "SpecTable.h"

// The bot's threat on a target as a percentage of the top living tank's (ThreatValue), and the hold that keeps a
// damage dealer under it (combat foundation CF16a, CF.229 to CF.232, CF.241, CF.243).
// Player-free for the selftest (tests/threat-rules-selftest.cpp)
namespace ThreatRules
{
// What the callers read as "above the tank"
constexpr std::uint8_t ABOVE_TANK = 100;

// The core's movement generators of a creature that runs from the fight: in fear, or to fetch help
// (ASSISTANCE_DISTRACT is not one: it stands there). ThreatValues.cpp asserts them against the core's enum
constexpr std::uint32_t MOTION_FLEEING = 9;
constexpr std::uint32_t MOTION_ASSISTANCE = 11;
constexpr std::uint32_t MOTION_TIMED_FLEEING = 13;

constexpr bool Runs(std::uint32_t motion)
{
    return motion == MOTION_FLEEING || motion == MOTION_ASSISTANCE || motion == MOTION_TIMED_FLEEING;
}

// It runs by itself, at low health or for help, and somebody has to stop it. A feared one uses the same movement but
// is held already: a stun or a slow would be wasted on it, and damage ends the fear
constexpr bool RunsByItself(std::uint32_t motion, bool feared) { return Runs(motion) && !feared; }

// tankThreat is the highest among living tanks; without one it is below 0
inline std::uint8_t Percent(float botThreat, float tankThreat, bool hasTank, bool targetInCombat, bool fleeing)
{
    if (!hasTank && tankThreat <= 0.0f)
        return 0;

    if (hasTank && fleeing)
        return 0;

    // A tank without threat leaves nothing to divide by: any threat of the bot is above it
    if (tankThreat <= 0.0f)
        return botThreat > 0.0f || targetInCombat ? ABOVE_TANK : 0;

    float const highest = std::numeric_limits<std::uint8_t>::max();
    return static_cast<std::uint8_t>(std::min(botThreat * 100.0f / tankThreat, highest));
}

// The hold's lines in percent of the tank's threat (CF.230): a creature turns at 110 % of its victim's threat to a
// unit within its melee reach, at 130 % to any other; each line is a fifth under that
constexpr std::uint8_t MELEE_HOLD = 90;
constexpr std::uint8_t MELEE_RELEASE = 75;
constexpr std::uint8_t RANGED_HOLD = 110;
constexpr std::uint8_t RANGED_RELEASE = 95;
constexpr std::uint32_t WAIT_MAX_MS = 3000;  // one clock: a wait, or a hold whose tank stops making threat
constexpr float LAST_TENTH_PCT = 10.0f;      // [E] an enemy at or below this health is about to die: free

constexpr std::uint8_t HoldLine(bool ranged) { return ranged ? RANGED_HOLD : MELEE_HOLD; }
constexpr std::uint8_t ReleaseLine(bool ranged) { return ranged ? RANGED_RELEASE : MELEE_RELEASE; }

// CF.229: whether a spec table row of this kind and subject strikes an enemy; CF.243: a Cooldown row of use Damage (a
// burst) as well; CF.250: a Proc row by its subject, as a Renewal row. An action is held when every row naming it
// does (Held). No default: a new kind or use does not compile until it is classified
constexpr bool Holds(spec::Kind kind, spec::Subject subject, spec::CooldownUse use)
{
    switch (kind)
    {
        case spec::Kind::Opener:
        case spec::Kind::Builder:
        case spec::Kind::Spender:
        case spec::Kind::Filler:
        case spec::Kind::Aoe:
            return true;
        case spec::Kind::Proc:
        case spec::Kind::Renewal:
            switch (subject)
            {
                case spec::Subject::Target:
                case spec::Subject::TargetMine:
                case spec::Subject::Attacker:
                    return true;
                case spec::Subject::Self:
                case spec::Subject::Party:
                case spec::Subject::Totem:
                case spec::Subject::Pet:
                case spec::Subject::Tank:
                    return false;
            }
            return false;
        case spec::Kind::Cooldown:
            switch (use)
            {
                case spec::CooldownUse::Damage:
                    return true;
                case spec::CooldownUse::Recover:
                case spec::CooldownUse::Reset:
                case spec::CooldownUse::Move:
                case spec::CooldownUse::Threat:
                case spec::CooldownUse::Revive:
                case spec::CooldownUse::Guard:
                    return false;
            }
            return false;
        case spec::Kind::Defensive:
        case spec::Kind::Dispel:
        case spec::Kind::Interrupt:
        case spec::Kind::MoveTool:
        case spec::Kind::Heal:
        case spec::Kind::Form:
        case spec::Kind::Recover:
        case spec::Kind::Control:
        case spec::Kind::Pet:
        case spec::Kind::Taunt:
        case spec::Kind::Shed:  // CF.253: acts on the bot or the tank, never on an enemy
        case spec::Kind::Redirect:
            return false;
    }
    return false;
}

// CF.250: named: some row names the action; everyRowHolds: Holds for each of them. An action no row names is free
constexpr bool Held(bool named, bool everyRowHolds) { return named && everyRowHolds; }

// CF.229, CF.250: a row held by any attacker's hold (the enemies of the fight), not only by its current target's
constexpr bool AnyEnemy(spec::Kind kind, spec::Subject subject)
{
    return kind == spec::Kind::Aoe ||
           ((kind == spec::Kind::Renewal || kind == spec::Kind::Proc) && subject == spec::Subject::Attacker);
}

// An action's hold class over a table (CF.250): byTarget held by its current target's hold, byAnyEnemy by any
// attacker's; neither when the action is free (a row that does not hold, or no row names it)
struct ActionHold
{
    bool byTarget = false;
    bool byAnyEnemy = false;
};

constexpr ActionHold Classify(spec::TableView const& table, std::string_view action)
{
    bool named = false;
    bool everyRowHolds = true;
    bool oneEnemy = false;
    bool anyEnemy = false;
    for (size_t i = 0; i < table.count; ++i)
    {
        spec::Row const& row = table.rows[i];
        if (row.action != action)
            continue;
        named = true;
        everyRowHolds = everyRowHolds && Holds(row.kind, row.subject, row.use);
        if (AnyEnemy(row.kind, row.subject))
            anyEnemy = true;
        else
            oneEnemy = true;
    }
    ActionHold hold;
    if (Held(named, everyRowHolds))
    {
        hold.byTarget = oneEnemy;
        hold.byAnyEnemy = anyEnemy;
    }
    return hold;
}

// An area attack hits more than its target: a held action of the area threat type is held by any attacker's hold
constexpr ActionHold ByThreat(ActionHold hold, bool areaThreat)
{
    if (areaThreat && (hold.byTarget || hold.byAnyEnemy))
        hold.byAnyEnemy = true;
    return hold;
}

enum class Mode : std::uint8_t
{
    None,
    Hold,  // above the hold line, the tank makes threat
    Wait   // the tank has none yet: within WAIT_MAX_MS of the first sight
};

// CF.234's words: a start's line (Melee, Ranged, NoThreat) and an end's exit
enum class Reason : std::uint8_t
{
    None,
    Melee,
    Ranged,
    NoThreat,
    Release,   // below the release line, or the tank's threat arrived for a wait, or the target flees
    Stall,     // WAIT_MAX_MS passed since the tank's threat last rose
    Tank,      // no tank can take the enemy
    Tenth,     // the enemy is in its last tenth
    Creature,  // the enemy is a player or controlled by one
    Gone       // the multiplier's: the enemy left the pass, or the bot left combat
};

// Per enemy; the multiplier keeps one for the current target and each attacker
struct State
{
    Mode mode = Mode::None;
    bool seen = false;
    std::uint32_t firstSightMs = 0;
    std::uint32_t lastLookMs = 0;  // CF.241: the bot's previous look at the enemy (its last Hold call, any path)
    std::uint32_t lastRiseMs = 0;  // the tank's threat last rose (the first sight counts as a rise)
    float lastTankThreat = 0.0f;
    std::uint32_t modeStartMs = 0;
    Mode pendingFor = Mode::None;  // the condition that stands and waits out the notice
    std::uint32_t pendingSinceMs = 0;
};

struct Facts
{
    bool creature = true;     // not a player and not controlled by one
    bool tankAble = false;    // a tank that can take the enemy exists (CF.231)
    float tankThreat = 0.0f;  // the highest of such tanks on the enemy
    float botThreat = 0.0f;
    bool targetInCombat = true;
    bool fleeing = false;
    bool ranged = false;  // the bot is outside the enemy's melee reach (CF.230)
    float enemyHealthPct = 100.0f;
    std::uint32_t nowMs = 0;
    bool opening = false;  // CF.262: a Pull was seen and the Redirect row's spell has not been cast since
};

// The verdict: held now, and whether a start and an end are due (rows). An end and a start can come in one call (a
// wait ends as the tank's threat arrives, and the hold starts)
struct Verdict
{
    bool held = false;
    bool ended = false;
    bool started = false;
    Mode endedMode = Mode::None;
    Mode startedMode = Mode::None;
    Reason endReason = Reason::None;
    Reason startReason = Reason::None;
    std::uint8_t percent = 0;  // the share, for the rows
    std::uint32_t heldMs = 0;  // at an end: the episode's length
    std::uint32_t gapMs = 0;   // since the previous look at the enemy; 0 at the first sight (CF.244)
    // How long a condition waiting out the notice is credited at this look, the look that starts its episode included;
    // 0 when none waits (CF.241, CF.244)
    std::uint32_t creditMs = 0;
};

inline void CloseEpisode(State& state, Verdict& verdict, std::uint32_t nowMs, Reason reason)
{
    if (state.mode == Mode::None)
        return;
    verdict.ended = true;
    verdict.endedMode = state.mode;
    verdict.endReason = reason;
    verdict.heldMs = nowMs - state.modeStartMs;
    state.mode = Mode::None;
    state.pendingFor = Mode::None;
}

// The exits only the multiplier sees: the enemy is no longer in the pass (Gone), the bot left combat (Gone)
inline Verdict End(State& state, std::uint32_t nowMs, Reason reason)
{
    Verdict verdict;
    CloseEpisode(state, verdict, nowMs, reason);
    return verdict;
}

// A condition that must have been noticed before it starts an episode (CF.232). noticed(wanted, sinceMs): whether the
// bot has reacted to it by now; asked only while it stands and is not answered. CF.241: one that stands at a
// look where it did not stand before is credited from the previous look (sinceMs), the latest moment the bot can have
// seen it absent; at the first sight sinceMs is the look itself
template <class Ask>
bool Noticed(State& state, Verdict& verdict, Mode wanted, bool want, Facts const& facts, std::uint32_t sinceMs,
             Ask const& noticed)
{
    if (!want)
    {
        if (state.pendingFor == wanted)
            state.pendingFor = Mode::None;
        return false;
    }
    if (state.pendingFor != wanted)
    {
        state.pendingFor = wanted;
        state.pendingSinceMs = sinceMs;
    }
    verdict.creditMs = facts.nowMs - state.pendingSinceMs;
    return noticed(wanted, state.pendingSinceMs);
}

inline void OpenEpisode(State& state, Verdict& verdict, Facts const& facts, Mode mode, Reason line)
{
    state.mode = mode;
    state.modeStartMs = facts.nowMs;
    state.pendingFor = Mode::None;
    verdict.started = true;
    verdict.startedMode = mode;
    verdict.startReason = line;
}

// CF.231: one call per enemy and tick, the bot's look at it. In order: no creature, no able tank, the last tenth: free
// (an open episode ends); a tank without threat: wait within WAIT_MAX_MS of the first sight, once noticed; else the
// share: a hold ends below the release line or at the stall, at once; it starts at the hold line once noticed and not
// stalled. CF.241: every call, whatever its path, is a look; the notice counts from the previous one
template <class Ask>
Verdict Hold(Facts const& facts, State& state, Ask const& noticed)
{
    Verdict verdict;
    std::uint32_t const now = facts.nowMs;
    std::uint32_t const previousLookMs = state.seen ? state.lastLookMs : now;
    verdict.gapMs = now - previousLookMs;
    state.lastLookMs = now;

    if (!state.seen)
    {
        state.seen = true;
        state.firstSightMs = now;
        state.lastRiseMs = now;
        state.lastTankThreat = facts.tankThreat;
    }
    else if (facts.tankAble && facts.tankThreat > state.lastTankThreat)
        state.lastRiseMs = now;
    state.lastTankThreat = facts.tankThreat;

    Reason free = Reason::None;
    if (!facts.creature)
        free = Reason::Creature;
    else if (!facts.tankAble)
        free = Reason::Tank;
    else if (facts.enemyHealthPct <= LAST_TENTH_PCT)
        free = Reason::Tenth;
    if (free != Reason::None)
    {
        CloseEpisode(state, verdict, now, free);
        state.pendingFor = Mode::None;
        return verdict;
    }

    bool const stalled = now - state.lastRiseMs >= WAIT_MAX_MS;

    if (facts.tankThreat <= 0.0f)
    {
        if (state.mode == Mode::Hold)
            CloseEpisode(state, verdict, now, Reason::Release);
        bool const want = !stalled && !facts.fleeing;
        if (state.mode == Mode::Wait)
        {
            if (!want)
                CloseEpisode(state, verdict, now, stalled ? Reason::Stall : Reason::Release);
        }
        else if (Noticed(state, verdict, Mode::Wait, want, facts, previousLookMs, noticed))
            OpenEpisode(state, verdict, facts, Mode::Wait, Reason::NoThreat);
        verdict.held = state.mode != Mode::None;
        return verdict;
    }

    if (state.mode == Mode::Wait)
        CloseEpisode(state, verdict, now, Reason::Release);

    std::uint8_t const percent = Percent(facts.botThreat, facts.tankThreat, true, facts.targetInCombat, facts.fleeing);
    verdict.percent = percent;
    std::uint8_t const holdLine = HoldLine(facts.ranged);
    std::uint8_t const releaseLine = ReleaseLine(facts.ranged);

    if (state.mode == Mode::Hold)
    {
        if (stalled)
            CloseEpisode(state, verdict, now, Reason::Stall);
        else if (percent < releaseLine)
            CloseEpisode(state, verdict, now, Reason::Release);
    }
    else if (Noticed(state, verdict, Mode::Hold, !stalled && percent >= holdLine, facts, previousLookMs, noticed))
        OpenEpisode(state, verdict, facts, Mode::Hold, facts.ranged ? Reason::Ranged : Reason::Melee);

    verdict.held = state.mode != Mode::None;
    return verdict;
}

// CF.254, CF.255: what a Shed or Redirect row does about an enemy. Victim: the enemy's victim is the bot; Limit: the
// bot is at the line the enemy turns at; Pull: the bot has no threat on the enemy yet; Lead: the bot has threat of its
// own (CF.255, the tank's has to be raised above it)
enum class Shift : std::uint8_t
{
    None,
    Victim,
    Limit,
    Pull,
    Lead
};

// CF.230: a creature turns at 110 % of its victim's threat to a unit within its melee reach, at 130 % to any other
constexpr std::uint8_t MELEE_TURN = 110;
constexpr std::uint8_t RANGED_TURN = 130;
constexpr std::uint8_t TurnLine(bool ranged) { return ranged ? RANGED_TURN : MELEE_TURN; }

// CF.254: whether the bot sheds threat on this enemy: a creature with an able tank that has threat, not fleeing, not in
// its last tenth; then at once when the enemy's victim is the bot (onBot) and keeps it, else at the turn line. CF.263:
// the creature keeps the bot by threat until the tank passes the bot's threat by its turn line (a tank fights in the
// enemy's melee reach); over it the creature turns to the tank by itself
inline Shift ShedOf(Facts const& facts, bool onBot)
{
    if (!facts.creature || !facts.tankAble || facts.tankThreat <= 0.0f || facts.fleeing ||
        facts.enemyHealthPct <= LAST_TENTH_PCT)
        return Shift::None;
    if (onBot && facts.tankThreat * 100.0f < facts.botThreat * MELEE_TURN)
        return Shift::Victim;
    std::uint8_t const percent = Percent(facts.botThreat, facts.tankThreat, true, facts.targetInCombat, facts.fleeing);
    return percent >= TurnLine(facts.ranged) ? Shift::Limit : Shift::None;
}

// CF.255: whether the bot hands its threat to the tank on the current target: a creature with an able tank, not
// fleeing, not in its last tenth; at the pull (no threat of its own), else at the release line. CF.262: the pull is
// the bot's opening, open from the first Pull until the row's spell is cast (facts.opening), its own early casts aside
inline Shift RedirectOf(Facts const& facts)
{
    if (!facts.creature || !facts.tankAble || facts.fleeing || facts.enemyHealthPct <= LAST_TENTH_PCT)
        return Shift::None;
    if (facts.botThreat <= 0.0f || facts.opening)
        return Shift::Pull;
    std::uint8_t const percent = Percent(facts.botThreat, facts.tankThreat, true, facts.targetInCombat, facts.fleeing);
    return percent >= ReleaseLine(facts.ranged) ? Shift::Lead : Shift::None;
}
}  // namespace ThreatRules

#endif
