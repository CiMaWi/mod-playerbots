/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OVERLOOK_H
#define _PLAYERBOT_OVERLOOK_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "Pace.h"
#include "Tune.h"

// What a bot overlooks in its spec table (skill-reaction S8): a consideration, not a spell, so another row of the same
// spell still plays. A weak player presses as often as a strong one, but misses chances, renews effects late, forgets
// big cooldowns or wastes them. OverlookRowRules.h says which rows ask which kind.
//
// When something of a kind newly comes up (Occasion), one draw says whether the bot overlooks it and for how long
// (DrawMs): more often and longer the less Wisdom it has and the more weighs on it. The answer is the kind's, cached
// until the stretch ends: what else of the kind comes up meanwhile is overlooked with it, and then the bot notices all
// that is still there and looks for a while (LOOK_MS). So it does at once when it has nothing else to press (Notice):
// no global cooldown stays empty for what it overlooks. Without a stretch nothing is hidden.
//
// Pure: no game types, no clock, no allocation. One State per bot, on its map thread; times are getMSTime() stamps and
// wrap, as in Reaction.h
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

// The world log's words (`overlook` rows)
inline constexpr std::array<std::string_view, KIND_COUNT> KIND_WORDS = {"none",     "proc", "refresh", "upkeep",
                                                                        "cooldown", "keep", "area",    "situation"};

inline constexpr float OFF = 0.0f;  // never overlooked
inline constexpr float ON = 1.0f;   // by the curves below; another factor makes it rarer or more frequent

// One kind for one role. Healers (by spec) have their own lines: a kind can matter for one role only
struct Line
{
    Kind kind;
    bool healer;
    Tune::Key forced;  // the test key that overrides the line: 1 always overlooked, 0 never
    float strength;
};

// ===== HERE THE MEASURED WORTH TURNS KINDS ON =====
// VS18a leaves out each kind on one side all the time. In its report, for the line's role:
// - the interval of the win share's change lies wholly below 0 (that side loses more): the kind is worth something, ON;
// - the interval holds 0: OFF. Overlooking it would make nobody weaker, only odd to watch;
// - it lies above 0: OFF, and the condition goes to the matchups plan as a fault of the tables.
// Another factor than ON only from a tuning run with `tune=overlook:<factor>` (VS16), which scales every line of a
// side. No healer table has a Proc row, so there is no line for it
// Measured 2026-12-23 (7,000 matches 2v2, points of win share while overlooked all the time): Refresh -18.6, Cooldown
// -11.5 and healers -8.4, Upkeep -7.1. Healers' Upkeep (-7.5) stays OFF until a dungeon shows what late shields do to a
// group; Situation (-2.7) until the wards against a fear are no longer part of it
inline constexpr Line LINES[] = {
    {Kind::Proc, false, Tune::Key::OverlookProc, OFF},
    {Kind::Refresh, false, Tune::Key::OverlookRefresh, ON},
    {Kind::Refresh, true, Tune::Key::OverlookRefreshHeal, OFF},
    {Kind::Upkeep, false, Tune::Key::OverlookUpkeep, ON},
    {Kind::Upkeep, true, Tune::Key::OverlookUpkeepHeal, OFF},
    {Kind::Cooldown, false, Tune::Key::OverlookCooldown, ON},
    {Kind::Cooldown, true, Tune::Key::OverlookCooldownHeal, ON},
    {Kind::Keep, false, Tune::Key::OverlookKeep, OFF},
    {Kind::Keep, true, Tune::Key::OverlookKeepHeal, OFF},
    {Kind::Area, false, Tune::Key::OverlookArea, OFF},
    {Kind::Area, true, Tune::Key::OverlookAreaHeal, OFF},
    {Kind::Situation, false, Tune::Key::OverlookSituation, OFF},
    {Kind::Situation, true, Tune::Key::OverlookSituationHeal, OFF},
};

// A tank's effects hold its attackers and keep it alive, which nobody has measured: it never overlooks them by itself
constexpr bool TankSees(Kind kind) { return kind == Kind::Refresh || kind == Kind::Upkeep; }

// Start values, settled by VS16 [E]: no study has these numbers for this game. Of what newly comes up skill 1 overlooks
// this share, 99 the other; most of the way is gained early, so a good player rarely overlooks anything
constexpr float SHARE_AT_1 = 0.65f;
constexpr float SHARE_AT_99 = 0.01f;
constexpr float SHARE_CURVE = 1.5f;
// The middle of the draws at skill 1, by kind: a chance or a dot is late by some seconds, a big cooldown is forgotten
// for a good part of a fight. At 99 a quarter of it
constexpr std::array<float, KIND_COUNT> LASTS_MS = {0.0f,     5000.0f, 6000.0f, 8000.0f,
                                                    20000.0f, 4000.0f, 6000.0f, 5000.0f};
constexpr float LASTS_AT_99 = 0.25f;
constexpr float LASTS_SIGMA = 0.5f;
constexpr double LASTS_WIDEST = 2.0;  // in sigmas: 0.37 to 2.7 times the middle
// Under load a bot overlooks more, and longer, by this much for each burden (Pace::BurdensOf), three at most: a third
// of another chance to miss it
constexpr float SHARE_PER_BURDEN = 0.35f;
constexpr float LASTS_PER_BURDEN = 0.15f;
constexpr uint32 BURDENS_MOST = 3;
// The bot has just looked at the kind, whatever the draw said: two global cooldowns, so what it noticed goes out before
// it can overlook the kind again
constexpr uint32 LOOK_MS = 3000;
// Who waits for its power is not idle and goes on overlooking, but only so long, a global cooldown: a row for spare
// rage is short of it most of the time, and the bot would stand there for the whole stretch
constexpr uint32 WAITS_MS = 1500;
// What a row asks is over once it was gone for so long: a count or a health value that flickers begins nothing anew
constexpr uint32 QUIET_MS = 2000;
// So many creatures are a crowd
constexpr uint32 CROWD = 3;

namespace Salt
{
constexpr uint64 Share = 0x3C6EF372FE94F82BULL;
constexpr uint64 Lasts = 0xA54FF53A5F1D36F1ULL;
}  // namespace Salt

// The attackers as the load counts them (SkillReaction::Load::Enemies). Every player weighs. Creatures ask for less:
// however many they are, they count as one, a crowd as two, and none for a tank, whose work they are
constexpr uint32 EnemiesThatWeigh(uint32 players, uint32 creatures, bool tank)
{
    return players + (tank || creatures == 0 ? 0 : creatures < CROWD ? 1 : 2);
}

// What the skill gives, cached with it
struct Mind
{
    uint64 Guid = 0;
    float Share = 0.0f;  // 0: nothing is overlooked
    float Lasts = 0.0f;
};

// Wisdom 0 is full ability: nothing is overlooked
inline Mind ComputeMind(uint64 guid, uint8 wisdom, float curveExponent)
{
    Mind mind;
    mind.Guid = guid;
    if (wisdom == 0)
        return mind;

    float const position = SkillPosition(wisdom);
    mind.Share = SkillLerp(SHARE_AT_1, SHARE_AT_99, position, curveExponent * SHARE_CURVE);
    mind.Lasts = SkillLerp(1.0f, LASTS_AT_99, position, curveExponent);
    return mind;
}

// The share of the occasions that is overlooked. Strength and load count as further chances to miss it, so the share
// never comes to 1 and a weaker bot stays the weaker one
inline float ShareOf(Mind const& mind, float strength, uint32 burdens)
{
    return 1.0f - std::pow(1.0f - mind.Share, strength * (1.0f + SHARE_PER_BURDEN * std::min(burdens, BURDENS_MOST)));
}

// The middle of the draws
inline float LastsMs(Mind const& mind, Kind kind, uint32 burdens)
{
    return LASTS_MS[static_cast<std::size_t>(kind)] * mind.Lasts *
           (1.0f + LASTS_PER_BURDEN * std::min(burdens, BURDENS_MOST));
}

// The one draw of an occasion: how long the bot overlooks what newly came up at nowMs, 0: it sees it
inline uint32 DrawMs(Mind const& mind, Kind kind, float strength, uint32 burdens, uint32 nowMs)
{
    uint64 const hash = SplitMix64(SplitMix64(mind.Guid ^ Salt::Share) ^ ((static_cast<uint64>(kind) << 32) | nowMs));
    if (UnitFromHash(hash) >= ShareOf(mind, strength, burdens))
        return 0;

    double const wide = Probit(UnitFromHash(SplitMix64(hash ^ Salt::Lasts)));
    return std::max(1u, static_cast<uint32>(LastsMs(mind, kind, burdens) *
                                            std::exp(LASTS_SIGMA * std::clamp(wide, -LASTS_WIDEST, LASTS_WIDEST))));
}

// Whether what a row asks has newly come up. One per row, told in every check
class Occasion
{
public:
    // up: the row would go. True in the first check of an occasion; a new fight begins every one anew
    bool Begins(bool up, uint32 fight, uint32 nowMs)
    {
        if (_up && _fight != fight)
            _up = false;

        if (up)
        {
            bool const begins = !_up;
            _up = true;
            _gone = false;
            _fight = fight;
            return begins;
        }

        if (_up && !_gone)
        {
            _gone = true;
            _goneMs = nowMs;
        }
        else if (_up && nowMs - _goneMs >= QUIET_MS)
            _up = false;

        return false;
    }

private:
    uint32 _fight = 0;
    uint32 _goneMs = 0;  // with _gone: not up since
    bool _up = false;
    bool _gone = false;
};

// What a test forces
enum class Force : std::uint8_t
{
    Nothing,
    Never,
    Always
};

// One kind of the bot
struct Eye
{
    float Strength = 0.0f;  // the line's, scaled by the test's factor
    Force Forced = Force::Nothing;
    bool Drawn = false;  // the two times stand
    uint32 UntilMs = 0;  // overlooked until then; the draw's own time for one that was seen
    uint32 LooksUntilMs = 0;
};

struct State
{
    Mind What;
    std::array<Eye, KIND_COUNT> Eyes{};
    uint32 Fight = 0;
    float Longer = 1.0f;  // a test's factor on how long a stretch lasts
};

// The kind's cached answer. clock: gives the time, asked only while a stretch may run
template <typename Clock>
bool Overlooks(State const& state, Kind kind, Clock&& clock)
{
    Eye const& eye = state.Eyes[static_cast<std::size_t>(kind)];
    if (eye.Forced != Force::Nothing)
        return eye.Forced == Force::Always;

    return eye.Drawn && SkillReaction::Before(clock(), eye.UntilMs);
}

// Whether the bot can overlook the kind by itself: nobody needs to look for occasions otherwise
inline bool CanOverlook(State const& state, Kind kind)
{
    Eye const& eye = state.Eyes[static_cast<std::size_t>(kind)];
    return eye.Strength > 0.0f && eye.Forced == Force::Nothing && state.What.Share > 0.0f;
}

// Something of the kind newly came up. burdens: a call that gives them, made only for a draw. Returns the length of
// the stretch that begins with it; 0: the bot sees it, or it falls into a stretch or a look that runs. A bot that
// overlooks why it should keep its cooldowns has them in mind: they are seen, so the kept one is spent at once
template <typename BurdensNow>
uint32 ComesUp(State& state, Kind kind, BurdensNow&& burdens, uint32 nowMs)
{
    Eye& eye = state.Eyes[static_cast<std::size_t>(kind)];
    if (!CanOverlook(state, kind) || (eye.Drawn && SkillReaction::Before(nowMs, eye.LooksUntilMs)))
        return 0;

    if (kind == Kind::Cooldown && Overlooks(state, Kind::Keep, [nowMs] { return nowMs; }))
        return 0;

    uint32 const lastsMs =
        static_cast<uint32>(DrawMs(state.What, kind, eye.Strength, burdens(), nowMs) * state.Longer);
    eye.Drawn = true;
    eye.UntilMs = nowMs + lastsMs;
    eye.LooksUntilMs = eye.UntilMs + LOOK_MS;
    return lastsMs;
}

// The bot looks up and notices the kind: its stretch ends here
inline void Notice(State& state, Kind kind, uint32 nowMs)
{
    Eye& eye = state.Eyes[static_cast<std::size_t>(kind)];
    eye.UntilMs = nowMs;
    eye.LooksUntilMs = nowMs + LOOK_MS;
}

// A fight begins: all that is up in it is new. A stretch runs on, one that is over is forgotten (its times would come
// back when the clock wraps)
inline void BeginFight(State& state, uint32 nowMs)
{
    ++state.Fight;
    for (Eye& eye : state.Eyes)
        eye.Drawn = eye.Drawn && SkillReaction::Before(nowMs, eye.LooksUntilMs);
}

// Another skill: a stretch drawn with the old one is over
inline void SetMind(State& state, Mind const& mind)
{
    state.What = mind;
    for (Eye& eye : state.Eyes)
        eye.Drawn = false;
}

// The lines of the bot's role with what its test sets. A stretch of a kind that is off now is over. `Bot` is
// PlayerbotAI (the selftest has a model)
template <typename Bot>
void Read(State& state, Bot const* botAI, bool healer, bool tank, std::span<Line const> lines = LINES)
{
    float const factor = Tune::Value(botAI, Tune::Key::Overlook, 1.0f);
    state.Longer = Tune::Value(botAI, Tune::Key::OverlookLasts, 1.0f);
    for (Eye& eye : state.Eyes)
    {
        eye.Strength = OFF;
        eye.Forced = Force::Nothing;
    }

    for (Line const& line : lines)
    {
        if (line.healer != healer)
            continue;

        Eye& eye = state.Eyes[static_cast<std::size_t>(line.kind)];
        eye.Strength = tank && TankSees(line.kind) ? OFF : line.strength * factor;
        float const forced = Tune::Value(botAI, line.forced, -1.0f);
        eye.Forced = forced < 0.0f ? Force::Nothing : forced > 0.0f ? Force::Always : Force::Never;
    }

    for (Eye& eye : state.Eyes)
        eye.Drawn = eye.Drawn && eye.Strength > 0.0f;
}
}  // namespace Overlook

#endif
