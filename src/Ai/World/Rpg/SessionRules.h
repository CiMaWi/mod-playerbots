/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SESSIONRULES_H
#define _PLAYERBOT_SESSIONRULES_H

// A profession session (profession coverage WPC28; WPC.21, WPC.22, WPC.26). Pure rules, std only: the reference of a
// held profession (what the bot's own situation asks), its lag, whether it is due, and which session (a lap, a
// fishing trip, a craft stop) the bot takes ahead of its next quest order, with the bounds. The world inputs (zone
// nodes' required skills, recipe levels, the candidates' minutes and points) are summarised per bot by the worker's
// fill (WPC29); this header reads only the plain structs below. No quest order is broken off: the caller asks only at
// a checkpoint, where the order that ran has ended.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "SessionTypes.h"

namespace SessionRules
{
// ---- [E] starting values, read from the nights (WPC.26); written down in the plan's NOTES Facts ----
constexpr double SESSION_MINUTES = 15.0;         // a session's longest working time
constexpr double WALK_LIMIT_MINUTES = 6.0;       // a lap's, trip's or stop's longest walk to its place
constexpr std::uint32_t ORDERS_BETWEEN = 2;      // quest orders between two sessions
constexpr std::uint32_t ORDERS_BETWEEN_MIN = 1;  // however much it cares: never two sessions in a row
constexpr std::uint32_t ORDERS_BETWEEN_MAX = 4;
constexpr float DRIVE_CARES = 0.5f;              // a drive (-1..1) from here counts as caring, from -here as not caring
constexpr std::uint32_t MIN_LAG = 10;            // the lag from which a profession is taken up at all
constexpr float DUE_ABOVE_SHARE = 0.5f;          // due: more than this share of the zone's nodes ask above the skill
constexpr std::uint32_t DUE_PRODUCT_LEVELS = 5;  // due: no product within this many levels of the bot

enum class SessionKind : std::uint8_t
{
    Lap,   // a lap of nodes or skins in the best zone the skill can work in
    Fish,  // a fishing trip
    Craft  // a craft stop with held materials and what the auctioneer on the way sells
};

// The reason words of a verdict (translatable log words, `.claude/docs/world-log.md`)
enum class Reason : std::uint8_t
{
    Lag,              // chosen: a held profession lags the reference
    Due,              // chosen: the lagging profession has no use here
    AtReference,      // no profession lags enough
    OrdersBetween,    // too few quest orders since the last session
    Sick,             // the bot is sick: none
    BagsFull,         // the sale comes first
    NoPoint,          // a session is possible, none could gain a point
    NothingPossible,  // no lap, trip or stop is possible now
    NoReference,      // none lags, and a held profession has no reference: nothing of its level asks for it (WPC29d)
    Count
};

constexpr char const* ReasonWord(Reason reason)
{
    constexpr char const* WORDS[] = {"lag",       "due",      "at_reference",     "orders_between", "sick",
                                     "bags_full", "no_point", "nothing_possible", "no_reference"};
    return static_cast<std::size_t>(reason) < sizeof(WORDS) / sizeof(WORDS[0]) ? WORDS[static_cast<std::size_t>(reason)]
                                                                               : "";
}

constexpr char const* KindWord(SessionKind kind)
{
    return kind == SessionKind::Lap ? "lap" : kind == SessionKind::Fish ? "fish" : "craft";
}

constexpr std::size_t KIND_COUNT = 3;
constexpr std::uint16_t FISHING_LINE = 356;

// Economy EC2: why a kind (lap, fish, craft) gave no session, the no-session row's codes (`.claude/docs/world-log.md`).
// Decide's own causes run in the order its checks pass a candidate (None to Weighed); of a kind's candidates the one
// that got furthest names the kind. The craft queue's causes stand in for NotOffered on the craft kind: why the
// queue offered no stop (GoalBuilder::ChooseSession, CraftQueue::cause)
enum class Cause : std::uint8_t
{
    None,             // no lagging profession of the kind: not weighed
    NotOffered,       // a lagging profession of the kind, and no lap, trip or stop offered for it
    NotPossible,      // offered, not possible now (no option of the plan for it)
    TooFar,           // possible, its walk beyond WALK_LIMIT_MINUTES
    NoPoints,         // within the walk, no skill point expected (nodes, waters or recipes above or below the skill)
    AtCap,            // the skill at its cap
    Weighed,          // weighed by its rate (the chosen one, or one that lost on its rate)
    NoRecipe,         // craft queue: nothing the path would craft now (no stretch, or a queued recipe unknown)
    NoMaterial,       // craft queue: a material lacks, and no source of the path stands for it
    MaterialPlanned,  // craft queue: a material lacks, and the path has a source for it (bought, gathered, ...)
    NoTarget,         // craft queue: an enchant, and no worn piece of the bot's own takes it
    Refused,          // craft queue: the record of a visit at the bot's present state refuses the craft
    NoStation,        // craft queue: no station of the craft within the errand walk
    NoWorth,          // craft queue: a craft, worth nothing to a session (for sale, another line's, no skill raised)
    Count
};

constexpr char const* CauseWord(Cause cause)
{
    constexpr char const* WORDS[] = {"none",      "not_offered", "not_possible", "too_far",     "no_points",
                                     "at_cap",    "weighed",     "no_recipe",    "no_material", "material_planned",
                                     "no_target", "refused",     "no_station",   "no_worth"};
    return static_cast<std::size_t>(cause) < sizeof(WORDS) / sizeof(WORDS[0]) ? WORDS[static_cast<std::size_t>(cause)]
                                                                              : "";
}

// ---- the reference ----
// A gatherer's or fisher's: what most of the nodes, skins or waters of its quest route's zones ask for, the lower
// median of the asked skills (so a lag exists exactly when half the nodes or more ask above the skill). 0: nothing
// asked, no reference.
inline std::uint32_t GatherReference(std::vector<std::uint32_t> asked)
{
    if (asked.empty())
        return 0;
    std::sort(asked.begin(), asked.end());
    return asked[(asked.size() - 1) / 2];
}

// The asked skill of a kind of node, skin or water and how many of them stand (the worker's fill, WPC29): the same
// lower median as GatherReference over every node, without a vector of one entry per node
struct Ask
{
    std::uint32_t asked{0};
    std::uint32_t count{0};
};

inline std::uint32_t AskedReference(std::vector<Ask> asks)
{
    std::uint64_t total = 0;
    for (Ask const& ask : asks)
        total += ask.count;
    if (!total)
        return 0;
    std::sort(asks.begin(), asks.end(), [](Ask const& a, Ask const& b) { return a.asked < b.asked; });
    std::uint64_t const median = (total - 1) / 2;
    std::uint64_t seen = 0;
    for (Ask const& ask : asks)
    {
        seen += ask.count;
        if (seen > median)
            return ask.asked;
    }
    return asks.back().asked;
}

// The share of the nodes, skins or waters asking above the skill (SkillState::nodesAboveShare); 0 without any
inline float AboveShare(std::vector<Ask> const& asks, std::uint32_t value)
{
    std::uint64_t total = 0;
    std::uint64_t above = 0;
    for (Ask const& ask : asks)
    {
        total += ask.count;
        if (ask.asked > value)
            above += ask.count;
    }
    return total ? static_cast<float>(static_cast<double>(above) / static_cast<double>(total)) : 0.0f;
}

// A product a recipe makes: its level and the skill at which the recipe is orange (the first point it yields)
struct Product
{
    std::uint32_t level{0};
    std::uint32_t orange{0};
};

// A crafter's (and cooking's, first aid's: food, bandages): the skill at which its recipes make things of its level,
// the lowest orange of the products from DUE_PRODUCT_LEVELS below the bot's level up to it. 0: no such product.
inline std::uint32_t CraftReference(std::vector<Product> const& products, std::uint32_t level)
{
    std::uint32_t const from = level > DUE_PRODUCT_LEVELS ? level - DUE_PRODUCT_LEVELS : 0;
    std::uint32_t best = 0;
    for (Product const& product : products)
        if (product.level >= from && product.level <= level && (!best || product.orange < best))
            best = product.orange;
    return best;
}

// The skill points a craft stop's casts are expected to give (a session's craft candidate): a cast's chance falls in a
// straight line from 1 at its yellow to 0 at its grey [E], at most to the cap
inline float CraftPoints(std::uint32_t value, std::uint32_t max, std::uint32_t yellow, std::uint32_t grey,
                         std::uint32_t casts)
{
    float const chance = value < yellow ? 1.0f
                         : value >= grey || grey <= yellow
                             ? 0.0f
                             : static_cast<float>(grey - value) / static_cast<float>(grey - yellow);
    return std::min(static_cast<float>(casts) * chance, static_cast<float>(max > value ? max - value : 0));
}

// The lag: the reference less the skill, never below 0
constexpr std::uint32_t Lag(std::uint32_t reference, std::uint32_t value)
{
    return reference > value ? reference - value : 0;
}

// ---- the session's inputs and verdict ----
struct Candidate
{
    SessionKind kind{SessionKind::Lap};
    std::uint16_t skill{0};
    double minutes{0.0};         // the working time offered
    double walkMinutes{0.0};     // the walk to its place
    double expectedPoints{0.0};  // skill points the working time is expected to give
    bool possible{false};        // a place, nodes, water, materials: all there now
};

struct SessionInput
{
    std::uint32_t level{1};
    float drive{0.0f};                    // the trait, -1..1
    bool interested{false};               // the bot's interests name gathering, fishing or crafting
    std::uint32_t ordersSinceSession{0};  // quest orders done since the last session ended (a never-held one: many)
    bool sick{false};
    bool bagsFull{false};
    std::vector<SkillState> skills;
    std::vector<Candidate> candidates;
};

struct SessionVerdict
{
    bool chosen{false};
    int candidate{-1};  // the index in SessionInput::candidates
    Reason reason{Reason::AtReference};
    std::uint32_t lag{0};  // the chosen skill's, else the largest lag seen
    double minutes{0.0};   // the working time of the session, at most SESSION_MINUTES
    // Economy EC2: per kind (SessionKind's order) why it gave no session; a log field, read by no decision
    std::array<Cause, KIND_COUNT> cause{};
};

// Quest orders between two sessions: two, one fewer for a bot that cares (drive from DRIVE_CARES or interested),
// one more for one that does not (drive from -DRIVE_CARES), within one and four
inline std::uint32_t OrdersBetween(float drive, bool interested)
{
    int orders = static_cast<int>(ORDERS_BETWEEN);
    if (drive >= DRIVE_CARES)
        --orders;
    if (interested)
        --orders;
    if (drive <= -DRIVE_CARES)
        ++orders;
    return static_cast<std::uint32_t>(
        std::clamp(orders, static_cast<int>(ORDERS_BETWEEN_MIN), static_cast<int>(ORDERS_BETWEEN_MAX)));
}

// Due: the lag leaves the profession without use here: most nodes of the zone ask above the skill, or no product
// within DUE_PRODUCT_LEVELS of the bot
inline bool Due(SkillState const& state)
{
    if (!Lag(state.reference, state.value))
        return false;
    return state.crafter ? state.productLevelGap > DUE_PRODUCT_LEVELS : state.nodesAboveShare > DUE_ABOVE_SHARE;
}

// A profession is taken up when its lag reaches MIN_LAG or it is due
inline bool Lags(SkillState const& state)
{
    std::uint32_t const lag = Lag(state.reference, state.value);
    return lag && (lag >= MIN_LAG || Due(state));
}

// The kind a held profession's session would be: a crafter's (or cook's, first aider's) a craft stop, fishing a trip,
// a gatherer's a lap
inline SessionKind KindOf(SkillState const& state)
{
    return state.crafter ? SessionKind::Craft : state.skill == FISHING_LINE ? SessionKind::Fish : SessionKind::Lap;
}

// Economy EC2: per kind, how far the candidates of the lagging professions got through Decide's checks (Cause's
// order); a kind with a lagging profession and no candidate is NotOffered, one without None. A pass of its own beside
// the choice, which it does not touch: the same input gives the same verdict with or without it
inline std::array<Cause, KIND_COUNT> Causes(SessionInput const& in)
{
    std::array<Cause, KIND_COUNT> causes{};
    auto const lagging = [&in](std::uint16_t line) -> SkillState const*
    {
        for (SkillState const& skill : in.skills)
            if (skill.skill == line && Lags(skill))
                return &skill;
        return nullptr;
    };
    for (SkillState const& skill : in.skills)
        if (Lags(skill))
            causes[static_cast<std::size_t>(KindOf(skill))] = Cause::NotOffered;
    for (Candidate const& candidate : in.candidates)
    {
        SkillState const* state = lagging(candidate.skill);
        if (!state)
            continue;
        double const total = std::min(candidate.minutes, SESSION_MINUTES) + candidate.walkMinutes;
        Cause const reached = !candidate.possible                               ? Cause::NotPossible
                              : candidate.walkMinutes > WALK_LIMIT_MINUTES      ? Cause::TooFar
                              : state->max && state->value >= state->max        ? Cause::AtCap
                              : candidate.expectedPoints <= 0.0 || total <= 0.0 ? Cause::NoPoints
                                                                                : Cause::Weighed;
        Cause& kind = causes[static_cast<std::size_t>(candidate.kind)];
        kind = std::max(kind, reached);
    }
    return causes;
}

// The session ahead of the next quest order: the best points per minute (walk included) among what is possible now
// for a lagging profession, bounded by the orders between, sickness and full bags. A tie keeps the lower candidate
// index: no draw, the same input always gives the same verdict.
inline SessionVerdict Decide(SessionInput const& in)
{
    SessionVerdict verdict;
    if (in.sick)
    {
        verdict.reason = Reason::Sick;
        return verdict;
    }
    if (in.bagsFull)
    {
        verdict.reason = Reason::BagsFull;
        return verdict;
    }
    if (in.ordersSinceSession < OrdersBetween(in.drive, in.interested))
    {
        verdict.reason = Reason::OrdersBetween;
        return verdict;
    }
    bool anyLagging = false;
    bool anyPossible = false;
    for (SkillState const& skill : in.skills)
        if (Lags(skill))
        {
            anyLagging = true;
            verdict.lag = std::max(verdict.lag, Lag(skill.reference, skill.value));
        }
    double bestRate = 0.0;
    for (std::size_t i = 0; i < in.candidates.size(); ++i)
    {
        Candidate const& candidate = in.candidates[i];
        SkillState const* state = nullptr;
        for (SkillState const& skill : in.skills)
            if (skill.skill == candidate.skill)
                state = &skill;
        if (!state || !Lags(*state))
            continue;
        if (!candidate.possible || candidate.walkMinutes > WALK_LIMIT_MINUTES)
            continue;
        anyPossible = true;
        double const total = std::min(candidate.minutes, SESSION_MINUTES) + candidate.walkMinutes;
        // a skill at its cap gains nothing, whatever the candidate expects
        if (candidate.expectedPoints <= 0.0 || total <= 0.0 || (state->max && state->value >= state->max))
            continue;
        double const rate = candidate.expectedPoints / total;
        if (verdict.candidate < 0 || rate > bestRate + 1e-9)
        {
            verdict.candidate = static_cast<int>(i);
            bestRate = rate;
            verdict.minutes = std::min(candidate.minutes, SESSION_MINUTES);
        }
    }
    if (verdict.candidate >= 0)
    {
        Candidate const& taken = in.candidates[static_cast<std::size_t>(verdict.candidate)];
        for (SkillState const& skill : in.skills)
            if (skill.skill == taken.skill)
            {
                verdict.lag = Lag(skill.reference, skill.value);
                verdict.reason = Due(skill) ? Reason::Due : Reason::Lag;
            }
        verdict.chosen = true;
        verdict.cause = Causes(in);
        return verdict;
    }
    // A held profession without a reference is said so: its skill would stand for one and hide the gap (WPC29d)
    bool const unreferenced =
        std::any_of(in.skills.begin(), in.skills.end(), [](SkillState const& skill) { return !skill.reference; });
    verdict.reason = anyLagging     ? (anyPossible ? Reason::NoPoint : Reason::NothingPossible)
                     : unreferenced ? Reason::NoReference
                                    : Reason::AtReference;
    verdict.cause = Causes(in);
    return verdict;
}
}  // namespace SessionRules

#endif
