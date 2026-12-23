/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HIDDENSEARCHRULES_H
#define _PLAYERBOT_HIDDENSEARCHRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "HiddenRules.h"

// The search for a hidden enemy (positioning VP22a; the plan's INTERFACE.md section 2.11): a few area casts at a guess
// made from the memory. No game type is named here: the rule gets the memory's values, the bot's own state and places
// the bot sees. tests/hidden-search-selftest.cpp proves that the enemy's true place changes no answer
namespace HiddenSearch
{
constexpr std::uint32_t SEARCH_MS = 8000;  // from the loss
constexpr std::uint32_t NOTE_MS = 300;     // from the landing: by then an enemy that was hit is seen
constexpr std::uint32_t RETRY_MS = 500;
constexpr std::uint32_t TOLD_REST_MS = 20000;  // calls do not start a new search each time
constexpr float SHARE_LEAST = 0.10f;
// Beside an enemy it sees the bot gives a cast at a guess only while the loss is fresh and the guess is good
constexpr std::uint32_t BUSY_MS = 3000;
constexpr float SHARE_BUSY = 0.25f;
constexpr float CLEAR_YARDS = 3.0f;  // a unit beside the area may step into it
constexpr float MANA_LEFT_PCT = 40.0f;
constexpr std::size_t AREAS_MAX = 4;

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    NoNotice,
    LateIsAtOnce,
    GapForgotten,
    ToldIsSeen,
    ClearIgnored,
    ClearByCentre,
    RangeIgnored,
    ReachIgnored,
    BusyGuesses,
    BusyThin,
    ThinGoesOn,
    NoTimeLimit,
    NoCastLimit,
    AllIntents,
    LastAreaFirst,
    NotesEarly,
    SearchesAgain,
    CallsStartAnew,
    CallsEndIt,
    OpensFights,
    LandsLater,
    KeepsGone
};

#ifdef HIDDEN_SEARCH_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

// A class's spells that reveal by their area, the cheapest first. Only spells without a cast time serve
struct Reveal
{
    std::uint8_t playerClass;
    std::string_view spell;  // a name the "spell id" value knows
};

constexpr std::array<Reveal, 2> REVEALS{{
    {HiddenRules::MAGE, "arcane explosion"},
    {HiddenRules::MAGE, "blizzard"},
}};

struct Skill
{
    std::uint32_t noticeMs = 0;  // from the loss to the first cast
    std::uint8_t intents = 4;    // how many of the enemy's aims the bot thinks of
    std::uint8_t casts = 4;
};

// pvpSkill 0: full ability
constexpr Skill SkillOf(std::uint8_t pvpSkill, std::uint32_t noticeMs)
{
    if (pvpSkill && pvpSkill < 34)
        return {noticeMs, 1, 2};
    if (pvpSkill && pvpSkill < 67)
        return {noticeMs, 2, 3};
    return {noticeMs, 4, 4};
}

// A spell the bot can press now
struct Area
{
    std::uint32_t spell = 0;
    float radius = 0.0f;
    float range = 0.0f;
    bool self = false;        // round the bot, else at a spot on the ground
    bool harms = true;        // it damages: Facts::clear counts
    std::uint32_t hitMs = 0;  // from the press to the first hit, without the flight
    float speed = 0.0f;       // of its flight in yards a second, 0 = none
};

// A unit the bot sees that no harmful area may touch
struct Clear
{
    float x = 0.0f;
    float y = 0.0f;
    float reach = 0.0f;
};

struct Facts
{
    HiddenRules::Point bot;
    bool busy = false;  // the bot fights an enemy it sees: only a fresh loss and a good guess are worth a cast
    std::span<Area const> areas;
    std::span<Clear const> clear;
};

enum class Answer : std::uint8_t
{
    Cast,
    Wait,  // nothing fits now
    Over   // no spot is worth a cast
};

struct Order
{
    Answer answer = Answer::Wait;
    std::size_t area = 0;
    bool atOnce = false;
    float x = 0.0f;
    float y = 0.0f;
    float share = 0.0f;  // of the places left
};

struct Search
{
    bool any = false;  // a search has begun: lostMs and beganMs are set
    bool live = false;
    bool given = false;        // up: it ends at its next step
    bool flying = false;       // a cast is under way
    bool channel = false;      // ... and it is a channel
    std::uint8_t made = 0;     // casts
    std::uint32_t lostMs = 0;  // names the loss searched for
    std::uint32_t beganMs = 0;
    std::uint32_t nextMs = 0;  // the next cast, not before
    std::uint32_t landsMs = 0;
    std::uint32_t spell = 0;  // of the cast under way
    HiddenRules::Point at;    // its spot
    float radius = 0.0f;
};

inline bool Reached(std::uint32_t atMs, std::uint32_t nowMs) { return static_cast<std::int32_t>(nowMs - atMs) >= 0; }

// A guess is no use now: the bot has an enemy to fight, and the hidden one has had time to go anywhere
inline bool TooBusy(HiddenRules::Record const& record, Facts const& facts, std::uint32_t nowMs)
{
    return facts.busy && Reached(record.lostMs + BUSY_MS, nowMs) && !Wrong(Mutant::BusyGuesses);
}

constexpr float PaceOf(HiddenRules::Hide hide)
{
    return hide == HiddenRules::Hide::Meld        ? 0.0f
           : hide == HiddenRules::Hide::Invisible ? HiddenRules::RUN_PACE
                                                  : HiddenRules::HIDDEN_PACE * HiddenRules::PACE_MOST;
}

inline float LandSeconds(Area const& area, float yards)
{
    return static_cast<float>(area.hitMs) / 1000.0f + (area.speed > 0.0f ? yards / area.speed : 0.0f);
}

// In range, and no unit to spare in it or beside it
inline bool Lawful(Facts const& facts, Area const& area, float x, float y)
{
    if (!area.self && !Wrong(Mutant::RangeIgnored) &&
        HiddenRules::YardsBetween(facts.bot.x, facts.bot.y, x, y) > area.range)
        return false;
    if (!area.harms || Wrong(Mutant::ClearIgnored))
        return true;
    return std::none_of(facts.clear.begin(), facts.clear.end(),
                        [&](Clear const& unit)
                        {
                            float const margin = Wrong(Mutant::ClearByCentre) ? 0.0f : unit.reach + CLEAR_YARDS;
                            return HiddenRules::YardsBetween(unit.x, unit.y, x, y) < area.radius + margin;
                        });
}

// The enemy cannot have left the area by the landing, unless it sprints
inline bool HoldsLast(HiddenRules::Record const& record, Area const& area, HiddenRules::Point spot, float flightYards,
                      std::uint32_t nowMs)
{
    if (record.source == HiddenRules::Source::Told && !Wrong(Mutant::ToldIsSeen))
        return false;
    if (Wrong(Mutant::LateIsAtOnce))
        return true;
    float const gap = static_cast<float>(record.lostMs - record.last.ms) / 1000.0f;
    float const hidden = static_cast<float>(nowMs - record.lostMs) / 1000.0f + LandSeconds(area, flightYards);
    float const gone =
        (Wrong(Mutant::GapForgotten) ? 0.0f : gap * HiddenRules::RUN_PACE) + hidden * PaceOf(record.hide);
    return HiddenRules::YardsBetween(spot.x, spot.y, record.last.x, record.last.y) + gone <= area.radius;
}

// False: Choose would answer Wait whatever stands around, so the caller need not look
inline bool Wanted(HiddenRules::Record const& record, Facts const& facts, std::uint32_t nowMs)
{
    auto const holds = [&](Area const& area)
    {
        HiddenRules::Point const spot = area.self ? facts.bot : HiddenRules::Point{record.last.x, record.last.y};
        return HoldsLast(record, area, spot, HiddenRules::YardsBetween(facts.bot.x, facts.bot.y, spot.x, spot.y),
                         nowMs);
    };
    return TooBusy(record, facts, nowMs) ? std::any_of(facts.areas.begin(), facts.areas.end(), holds)
                                         : !facts.areas.empty();
}

// The next cast. reach(Area const&, float x, float y): the ground and the line to a spot on it
template <class Reach>
Order Choose(HiddenRules::Record const& record, Skill const& skill, Facts const& facts, std::uint32_t nowMs,
             Reach const& reach)
{
    auto const fits = [&](Area const& area, float x, float y)
    { return Lawful(facts, area, x, y) && (area.self || Wrong(Mutant::ReachIgnored) || reach(area, x, y)); };
    std::uint8_t const intents = Wrong(Mutant::AllIntents) ? 4 : skill.intents;

    for (std::size_t i = 0; i < facts.areas.size(); ++i)
    {
        Area const& area = facts.areas[i];
        HiddenRules::Point const spot = area.self ? facts.bot : HiddenRules::Point{record.last.x, record.last.y};
        float const flight = HiddenRules::YardsBetween(facts.bot.x, facts.bot.y, spot.x, spot.y);
        if (HoldsLast(record, area, spot, flight, nowMs) && fits(area, spot.x, spot.y))
            return {Answer::Cast, i, true, spot.x, spot.y, HiddenRules::ShareAt(record, spot, area.radius, 4)};
    }
    if (TooBusy(record, facts, nowMs))
        return {};

    Order order;
    for (std::size_t i = 0; i < facts.areas.size(); ++i)
    {
        Area const& area = facts.areas[i];
        HiddenRules::Best best;
        if (!area.self)
            best = HiddenRules::BestPlace(record, area.radius, intents,
                                          [&](float x, float y) { return fits(area, x, y); });
        else if (fits(area, facts.bot.x, facts.bot.y))
            best = {true, facts.bot.x, facts.bot.y, HiddenRules::ShareAt(record, facts.bot, area.radius, intents)};
        if (!best.found)
            continue;
        if (order.answer == Answer::Wait || best.share > order.share ||
            (Wrong(Mutant::LastAreaFirst) && best.share == order.share))
            order = {Answer::Cast, i, false, best.x, best.y, best.share};
    }
    // Beside a visible enemy a poor guess ends nothing: the bot may stand better in a moment
    if (facts.busy && order.share < SHARE_BUSY && !Wrong(Mutant::BusyThin))
        return {};
    if (order.answer == Answer::Cast && order.share < SHARE_LEAST && !Wrong(Mutant::ThinGoesOn))
        order.answer = Answer::Over;
    return order;
}

// After each step of the memory. True when a search ended in it. mayOpen: an enemy the bot has not fought is searched
// for too, though a hit begins a fight
inline bool Step(Search& search, HiddenRules::Memory const& memory, Skill const& skill, std::uint32_t nowMs,
                 bool mayOpen)
{
    HiddenRules::Record const* const record = HiddenRules::Latest(memory);
    if (search.live)
    {
        // A teammate's newer sight guides the search under way; its casts stay counted
        if (record && record->source == HiddenRules::Source::Told && !Reached(record->lostMs, search.lostMs) &&
            (record->fought || mayOpen) && !Wrong(Mutant::CallsEndIt))
            search.lostMs = record->lostMs;
        bool const same = (record && record->lostMs == search.lostMs) || Wrong(Mutant::KeepsGone);
        bool const late = nowMs - search.lostMs >= SEARCH_MS && !Wrong(Mutant::NoTimeLimit);
        bool const spent = search.given || (search.made >= skill.casts && !Wrong(Mutant::NoCastLimit));
        if (same && (search.flying || (!late && !spent)))
            return false;
        search.live = false;
        // A cast under way tells nothing any more
        search.flying &= Wrong(Mutant::LandsLater);
        return true;
    }
    if (record && !record->fought && !mayOpen && !Wrong(Mutant::OpensFights))
        return false;
    if (!record || nowMs - record->lostMs >= SEARCH_MS)
        return false;
    if (search.any && !Wrong(Mutant::SearchesAgain))
    {
        // An older loss than the one searched for has had its time
        if (Reached(record->lostMs, search.lostMs))
            return false;
        if (record->source == HiddenRules::Source::Told && nowMs - search.beganMs < TOLD_REST_MS &&
            !Wrong(Mutant::CallsStartAnew))
            return false;
    }
    search = {};
    search.any = search.live = true;
    search.lostMs = record->lostMs;
    search.beganMs = nowMs;
    search.nextMs = record->lostMs + (Wrong(Mutant::NoNotice) ? 0 : skill.noticeMs);
    return false;
}

inline bool Due(Search const& search, std::uint32_t nowMs)
{
    return search.live && !search.flying && Reached(search.nextMs, nowMs);
}

// The bot has pressed the order's spell
inline void Pressed(Search& search, Order const& order, Area const& area, bool channel, HiddenRules::Point bot,
                    std::uint32_t nowMs)
{
    float const flight = LandSeconds(area, HiddenRules::YardsBetween(bot.x, bot.y, order.x, order.y));
    ++search.made;
    search.flying = true;
    search.channel = channel;
    search.spell = area.spell;
    search.at = {order.x, order.y};
    search.radius = area.radius;
    search.landsMs = nowMs + static_cast<std::uint32_t>(flight * 1000.0f);
    search.nextMs = search.landsMs + NOTE_MS;
}

// Nothing was pressed: Over ends the search at its next step
inline void Refused(Search& search, Answer answer, std::uint32_t nowMs)
{
    search.nextMs = nowMs + RETRY_MS;
    search.given |= answer == Answer::Over;
}

// The cast under way has landed, and nobody has appeared: its area may be noted as empty. True once a cast
inline bool Landed(Search& search, std::uint32_t nowMs)
{
    if (!search.flying || !Reached(search.landsMs + (Wrong(Mutant::NotesEarly) ? 0 : NOTE_MS), nowMs))
        return false;
    search.flying = false;
    return true;
}
}  // namespace HiddenSearch

#endif
