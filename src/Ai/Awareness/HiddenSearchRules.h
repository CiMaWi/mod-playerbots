/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HIDDENSEARCHRULES_H
#define _PLAYERBOT_HIDDENSEARCHRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>

#include "HiddenRules.h"

// The search for a hidden enemy (positioning VP22a; the plan's INTERFACE.md section 2.11): a few area casts at a guess
// made from the memory; then the guard (VP23) beside the teammate it would go for. No game type is named here: the rule
// gets the memory's values, the bot's own state and what the bot sees. tests/hidden-search-selftest.cpp proves that the
// enemy's true place changes no answer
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
constexpr float CLEAR_YARDS = 3.0f;           // a unit beside the area may step into it
constexpr float CLEAR_LASTING_YARDS = 10.0f;  // ... and has 8 to 20 s for it where the area stays
constexpr float MANA_LEFT_PCT = 40.0f;
constexpr std::size_t AREAS_MAX = 4;

constexpr float GUARD_YARDS = 6.0f;   // from the anchor: an instant area of 8 yd round the bot still reaches it
constexpr float STRAY_YARDS = 15.0f;  // so much farther off than it has been: one of the two has somewhere to go
constexpr float MOVED_YARDS = 1.0f;   // the anchor's place is named anew
constexpr float WATCH_YARDS = 3.0f;   // ... or the way in, at most every WATCH_MS
constexpr std::uint32_t WATCH_MS = 2000;
constexpr float TURN_RAD = 0.6f;  // nearer to the likeliest side the bot stays as it stands
constexpr std::uint32_t TURN_MS = 1000;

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
    GivesUpEarly,
    WaitsForFar,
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
    KeepsGone,
    TicksOnVanish,
    LastingAsShort,
    GuardsBusy,
    GuardsWhileSearching,
    GuardsStrangers,
    EvidenceIgnored,
    AnchorFlips,
    FacesLastSeen,
    TurnsEachStep,
    NeverStrays,
    NamesOnce,
    PlaceOutlives
};

#ifdef HIDDEN_SEARCH_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

// How a spell ends a hiding
enum class By : std::uint8_t
{
    Hit,   // the cast's own hit, with damage or without
    Tick,  // damage by ticks, from the ground, a channel or a totem: a vanish outlasts it
    Light  // it touches nobody and begins no fight
};

// A class's spells that reveal by their area, the cheapest first. Only spells without a cast time serve, and none that
// is a control or a way out. A form or stance that cannot cast one is without it
struct Reveal
{
    std::uint8_t playerClass;
    std::string_view spell;  // a name the "spell id" value knows
    By by = By::Hit;
    std::uint16_t hitMs = 0;  // to the first look or pulse where the spell's own data does not hold it
};

constexpr std::uint8_t WARRIOR = 1;
constexpr std::uint8_t PALADIN = 2;
constexpr std::uint8_t HUNTER = 3;
constexpr std::uint8_t PRIEST = 5;
constexpr std::uint8_t DEATH_KNIGHT = 6;
constexpr std::uint8_t SHAMAN = 7;
constexpr std::uint8_t WARLOCK = 9;

constexpr std::array<Reveal, 16> REVEALS{{
    {WARRIOR, "demoralizing shout"},
    {PALADIN, "divine storm"},
    {PALADIN, "consecration", By::Tick},
    {HUNTER, "flare", By::Light, 500},
    {HUNTER, "volley", By::Tick},
    {HiddenRules::ROGUE, "fan of knives"},
    {PRIEST, "holy nova"},
    {DEATH_KNIGHT, "blood boil"},
    {DEATH_KNIGHT, "death and decay", By::Tick},
    {SHAMAN, "magma totem", By::Tick, 2000},
    {HiddenRules::MAGE, "arcane explosion"},
    {HiddenRules::MAGE, "blizzard", By::Tick},
    {WARLOCK, "rain of fire", By::Tick},
    {WARLOCK, "hellfire", By::Tick},
    {HiddenRules::DRUID, "demoralizing roar"},
    {HiddenRules::DRUID, "hurricane", By::Tick},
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
    bool harms = true;        // it begins a fight or breaks a control: Facts::clear counts
    std::uint32_t hitMs = 0;  // from the press to the first hit, without the flight
    float speed = 0.0f;       // of its flight in yards a second, 0 = none
    bool ticks = false;       // By::Tick
    bool lasts = false;       // it stays after the first hit, and the bot cannot end it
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
    Wait,  // nothing fits now, or the enemy may yet come near
    Over   // no spot is worth a cast, nor will one be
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

// A vanish has 10 s in which no tick ends it, only a cast's own hit (Spell::PreprocessSpellHit)
inline bool Works(HiddenRules::Record const& record, bool ticks, std::uint32_t landsMs)
{
    return !ticks || record.hide != HiddenRules::Hide::Vanish ||
           Reached(record.lostMs + HiddenRules::VANISH_MS, landsMs) || Wrong(Mutant::TicksOnVanish);
}

constexpr float ClearOf(Area const& area)
{
    return area.lasts && !Wrong(Mutant::LastingAsShort) ? CLEAR_LASTING_YARDS : CLEAR_YARDS;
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
                            float const margin = Wrong(Mutant::ClearByCentre) ? 0.0f : unit.reach + ClearOf(area);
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

// An area round the bot holds too few of the places now, but enough of them can still come into it before the search
// ends
inline bool MayCome(HiddenRules::Record const& record, Area const& area, std::uint8_t intents, HiddenRules::Point bot,
                    std::uint32_t nowMs)
{
    std::uint32_t const passed = nowMs - record.lostMs;
    if (!area.self || passed >= SEARCH_MS || Wrong(Mutant::GivesUpEarly))
        return false;
    float const comes = PaceOf(record.hide) * static_cast<float>(SEARCH_MS - passed) / 1000.0f;
    return Wrong(Mutant::WaitsForFar) || HiddenRules::ShareAt(record, bot, area.radius + comes, intents) >= SHARE_LEAST;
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
    {
        return Works(record, area.ticks, nowMs + area.hitMs) && Lawful(facts, area, x, y) &&
               (area.self || Wrong(Mutant::ReachIgnored) || reach(area, x, y));
    };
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
        order.answer = std::any_of(facts.areas.begin(), facts.areas.end(),
                                   [&](Area const& area) { return MayCome(record, area, intents, facts.bot, nowMs); })
                           ? Answer::Wait
                           : Answer::Over;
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

// --- The guard: the search is over, or a teammate carries what only a hidden enemy does. It casts nothing

enum class Cause : std::uint8_t
{
    None,
    Record,   // an enemy remembered, with a place or without one
    Evidence  // a sapped teammate and no place
};

// The noticed record the bot guards against: one with a place first, else the one lost last
inline HiddenRules::Record const* Guarded(HiddenRules::Memory const& memory, bool mayOpen)
{
    HiddenRules::Record const* found = nullptr;
    for (std::size_t i = memory.records.size(); i-- > 0;)
    {
        HiddenRules::Record const& record = memory.records[i];
        if (!record.noticed || (!record.fought && !mayOpen && !Wrong(Mutant::GuardsStrangers)))
            continue;
        if (record.placed)
            return &record;
        if (!found)
            found = &record;
    }
    return found;
}

// mayOpen: as Step's. busy(): the bot sees an enemy of its fight; asked last, and only where there is a cause
template <class Busy>
Cause CauseOf(Search const& search, HiddenRules::Memory const& memory, bool mayOpen, Busy const& busy)
{
    if (search.live && !Wrong(Mutant::GuardsWhileSearching))
        return Cause::None;
    HiddenRules::Record const* const record = Guarded(memory, mayOpen);
    bool const evidence = memory.evidence.mate && !(record && record->placed) && !Wrong(Mutant::EvidenceIgnored);
    if ((!record && !evidence) || (busy() && !Wrong(Mutant::GuardsBusy)))
        return Cause::None;
    return evidence ? Cause::Evidence : Cause::Record;
}

// One of the bot's side, beside its HiddenRules::Mate
struct Ally
{
    std::uint64_t id = 0;
    float facing = 0.0f;
};

struct GuardFacts
{
    HiddenRules::Point bot;
    float facing = 0.0f;
    bool still = false;                        // it stands and casts nothing
    bool mayWalk = false;                      // nobody else leads it
    bool away = false;                         // the layer finds no way to the place
    std::span<HiddenRules::Mate const> mates;  // the bot itself first, all alive
    std::span<Ally const> allies;              // the same, in the same order
};

struct Guard
{
    bool live = false;
    Cause cause = Cause::None;
    std::uint64_t anchor = 0;
    bool strayed = false;
    float nearest = 0.0f;  // the bot has been to the anchor
    bool named = false;    // its place is in force
    HiddenRules::Point at;
    bool hasWatch = false;
    HiddenRules::Point watch;
    std::uint32_t namedMs = 0;
    bool turning = false;  // the door has not said yes yet
    bool turned = false;
    float goal = 0.0f;
    std::uint32_t turnedMs = 0;
    std::uint32_t sinceMs = 0;
};

// What the caller does after a step
struct Post
{
    bool begins = false;
    bool leaves = false;     // the named place goes
    bool names = false;      // ... or is named: `anchor`'s, with the way in. Named() tells the guard it holds
    std::size_t anchor = 0;  // in GuardFacts::mates; 0: the bot itself, or nobody
    bool hasWatch = false;
    HiddenRules::Point watch;
    bool faces = false;  // `facing` is known
    float facing = 0.0f;
    bool turns = false;  // to Guard::goal, until the door says yes
};

// To the likeliest side: the places near, else the disc; without a place to where the anchor's back is
inline bool FacingOf(HiddenRules::Record const* record, GuardFacts const& facts, std::size_t anchor, float& facing)
{
    if (record && record->placed)
    {
        facing = Wrong(Mutant::FacesLastSeen) ? std::atan2(record->last.y - facts.bot.y, record->last.x - facts.bot.x)
                                              : HiddenRules::LikelyAngle(*record, facts.bot.x, facts.bot.y);
        return true;
    }
    if (!anchor)
        return false;
    facing = facts.allies[anchor].facing + std::numbers::pi_v<float>;
    return true;
}

// The teammate a hidden enemy would go for, the bot itself among them: then it stays where it is. Kept while it lives,
// or the bot would run after each change of health
inline std::size_t AnchorOf(Guard const& guard, HiddenRules::Memory const& memory, HiddenRules::Record const* record,
                            GuardFacts const& facts)
{
    std::uint64_t const kept = guard.cause == Cause::Evidence              ? memory.evidence.mate
                               : guard.live && !Wrong(Mutant::AnchorFlips) ? guard.anchor
                                                                           : 0;
    for (std::size_t i = 0; kept && i < facts.allies.size(); ++i)
        if (facts.allies[i].id == kept)
            return i;
    HiddenRules::Point const from =
        record && record->placed ? HiddenRules::Point{record->disc.x, record->disc.y} : facts.bot;
    std::size_t const exposed = HiddenRules::MostExposed(facts.mates, from);
    return exposed < facts.mates.size() ? exposed : 0;
}

// While CauseOf names a cause
inline Post Watch(Guard& guard, Cause cause, HiddenRules::Memory const& memory, bool mayOpen, GuardFacts const& facts,
                  std::uint32_t nowMs)
{
    Post post;
    post.begins = !guard.live;
    if (post.begins)
        guard.sinceMs = nowMs;
    guard.cause = cause;
    HiddenRules::Record const* const record = cause == Cause::Record ? Guarded(memory, mayOpen) : nullptr;
    post.anchor = AnchorOf(guard, memory, record, facts);
    std::uint64_t const id = facts.allies.empty() ? 0 : facts.allies[post.anchor].id;
    if (post.begins || guard.anchor != id)
    {
        guard.strayed = false;
        guard.nearest = std::numeric_limits<float>::max();
    }
    guard.live = true;
    guard.anchor = id;

    if (post.anchor)
    {
        HiddenRules::Mate const& mate = facts.mates[post.anchor];
        float const yards = HiddenRules::YardsBetween(facts.bot.x, facts.bot.y, mate.x, mate.y);
        guard.nearest = std::min(guard.nearest, yards);
        guard.strayed |=
            (yards > guard.nearest + STRAY_YARDS && !Wrong(Mutant::NeverStrays)) || (guard.named && facts.away);
    }
    if (post.anchor && facts.mayWalk && !guard.strayed)
    {
        HiddenRules::Mate const& mate = facts.mates[post.anchor];
        post.hasWatch = record && record->placed;
        if (post.hasWatch)
            post.watch = {record->disc.x, record->disc.y};
        bool const moved = HiddenRules::YardsBetween(guard.at.x, guard.at.y, mate.x, mate.y) >= MOVED_YARDS;
        bool const turnsIn =
            guard.hasWatch != post.hasWatch ||
            (post.hasWatch && nowMs - guard.namedMs >= WATCH_MS &&
             HiddenRules::YardsBetween(guard.watch.x, guard.watch.y, post.watch.x, post.watch.y) >= WATCH_YARDS);
        post.names = !guard.named || ((moved || turnsIn) && !Wrong(Mutant::NamesOnce));
    }
    else
        post.leaves = std::exchange(guard.named, false);

    post.faces = FacingOf(record, facts, post.anchor, post.facing);
    guard.turning &= facts.still;
    if (guard.turning || !post.faces || !facts.still)
    {
        post.turns = guard.turning;
        return post;
    }
    float const off = std::fabs(std::remainder(post.facing - facts.facing, 2.0f * std::numbers::pi_v<float>));
    if (Wrong(Mutant::TurnsEachStep) || (off > TURN_RAD && (!guard.turned || nowMs - guard.turnedMs >= TURN_MS)))
    {
        guard.turning = guard.turned = post.turns = true;
        guard.turnedMs = nowMs;
        guard.goal = post.facing;
    }
    return post;
}

// The layer has taken the place Watch named
inline void Named(Guard& guard, Post const& post, HiddenRules::Mate const& mate, std::uint32_t nowMs)
{
    guard.named = true;
    guard.at = {mate.x, mate.y};
    guard.hasWatch = post.hasWatch;
    guard.watch = post.watch;
    guard.namedMs = nowMs;
}

// CauseOf names none any more. True when a named place has to go
inline bool StandDown(Guard& guard) { return std::exchange(guard, {}).named && !Wrong(Mutant::PlaceOutlives); }
}  // namespace HiddenSearch

#endif
