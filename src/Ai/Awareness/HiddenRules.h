/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HIDDENRULES_H
#define _PLAYERBOT_HIDDENRULES_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "AwarenessRules.h"

// Memory of a hidden enemy (positioning VP8, VP9; the plan's INTERFACE.md section 2): what a bot knows of an enemy
// player that hid. Learnt only from what the bot saw, from what it did not see, and from what a teammate could have
// said. No game type is named here, and no reader gets the enemy's guid: tests/hidden-rules-selftest.cpp proves both,
// and that two different true paths behind the same looks give the same answers
namespace HiddenRules
{
constexpr std::size_t WATCH_MAX = 8;
constexpr std::size_t RECORDS_MAX = 4;
constexpr std::size_t PLACES = 128;
constexpr std::size_t CELLS_MAX = 4;  // rays of one learning step, all records together
constexpr std::size_t RAYS_MAX = 2;   // rays of one step to enemies
constexpr std::size_t CHANGES_MAX = RECORDS_MAX + 1;
constexpr float NO_YARDS = 1000.0f;

// The writer's clocks
constexpr std::uint32_t SAMPLE_MS = 200;
constexpr std::uint32_t MOVE_MS = 500;
constexpr std::uint32_t LEARN_MS = 500;

// Tuning values, with their reasons in INTERFACE.md 2.13
constexpr float LOST_WITHIN_YARDS = 60.0f;
constexpr float KNOWN_BELOW_YARDS = 90.0f;  // farther, it may only have left the world the bot sees
constexpr std::uint32_t ACT_MS = 1000;
constexpr std::uint32_t FRESH_MS = 1000;
constexpr std::uint32_t GAP_MAX_MS = 6000;
constexpr std::uint32_t PLACED_MS = 18000;
constexpr std::uint32_t ABOUT_MS = 30000;
constexpr float HURT_PCT = 35.0f;

constexpr float RUN_PACE = 7.0f;
constexpr float HIDDEN_PACE = 4.9f;
constexpr float PACE_LEAST = 0.90f;
constexpr float PACE_MOST = 1.15f;
constexpr float WAIT_PACE_SHARE = 0.25f;
constexpr float DRIFT_STEP = 0.268f;  // rad a MOVE_MS step
constexpr std::uint32_t BACK_WAIT_LEAST_MS = 1500;
constexpr std::uint32_t BACK_WAIT_MOST_MS = 6000;
constexpr std::uint32_t MATE_SIDE_MS = 1500;
constexpr float MATE_SIDE = 0.5f;
constexpr float STOP_YARDS = 2.5f;

constexpr std::uint32_t EVIDENCE_MS = 15000;
constexpr std::uint32_t CALL_MS = 2000;  // a person sees, speaks, is heard
constexpr std::uint32_t CALL_GAP_MS = 8000;
constexpr float CALL_SPREAD_YARDS = 10.0f;

constexpr float REST_YARDS = 40.0f;
constexpr float MATE_YARDS = 40.0f;
constexpr float FACE_YARDS = 20.0f;
constexpr std::size_t CANDIDATES_MAX = 24;

constexpr float DISC_LEAST_YARDS = 2.0f;
constexpr float DISC_MOST_YARDS = 20.0f;

// The engine's rule for noticing stealth, from the bot's side (WorldObject::CanDetectStealthOf)
constexpr std::int32_t DETECT_START = 30;
constexpr std::int32_t DETECT_LEVEL = 5;
constexpr float DETECT_YARDS = 0.3f;
constexpr float DETECT_MOST_YARDS = 30.0f;
constexpr float BOT_REACH = 1.5f;  // a player's combat reach

// A typical enemy's stealth: never this enemy's (Spell.dbc 3.3.5a, INTERFACE.md 2.7)
constexpr std::int32_t STEALTH_LEVEL = 5;
constexpr std::int32_t STEALTH_TALENT = 15;
constexpr std::uint8_t STEALTH_TALENT_LEVEL = 20;
constexpr std::uint32_t VANISH_MS = 10000;

constexpr float CELL_YARDS = 3.0f;
constexpr float CELL_RAY_UP_YARDS = 2.0f;

// What a reader outside gets for a guid: no unit has one with these high bits, so a lookup finds nothing
constexpr std::uint64_t RECALLED_TOKEN = 0xFFFF000000000000ULL;

// The engine's ids (Classes, Races), copied so the rules have no core include
constexpr std::uint8_t ROGUE = 4;
constexpr std::uint8_t MAGE = 8;
constexpr std::uint8_t DRUID = 11;
constexpr std::uint8_t NIGHT_ELF = 4;

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    SamplesHidden,
    PlaceFromKnown,
    RecordsNeverSeen,
    WallIsLoss,
    DeathLeaks,
    LearnsBehind,
    LearnsThroughWall,
    EyesPastLoss,
    EyesFindAll,
    RunsHidden,
    PlacelessAtBot,
    NeverLapses,
    KeepsFound,
    NewestReplaced,
    ToldAtOnce,
    CastableNotAsked,
    FirstLookWins,
    GuidInPicture,
    MomentLeaks,
    StealthTakesRays,
    StealthWaits,
    LossNeedsSight,
    LossEachStep,
    CallNamesFirst,
    MovesLate,
    HiddenIsLive,
    RecordOverEyes,
    PlacelessAnswers
};

#ifdef HIDDEN_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

// What the bot saw it do
enum class Hide : std::uint8_t
{
    None,
    Vanish,
    Stealth,
    Invisible,
    Meld,
    Count
};

enum class Intent : std::uint8_t
{
    Leave,
    Back,
    Mate,
    Wait,
    Count
};

// Picks the start shares
enum class Occasion : std::uint8_t
{
    Fight,
    Hurt,
    Before,
    Invisible,
    Meld,
    Count
};

// How the record was made
enum class Source : std::uint8_t
{
    Saw,
    Unseen,
    Told,
    Count
};

enum class What : std::uint8_t
{
    None,
    Made,
    Found,
    Dead,
    Empty,
    Lapsed,
    Gone,
    Replaced,
    Cleared,
    Count
};

// An enemy's name in the memory. It can be compared, not read: no reader can turn it into an ObjectGuid.
// RawForWriter is for HiddenMemory.cpp alone; the selftest searches src/ for any other use
class EnemyKey
{
public:
    constexpr EnemyKey() = default;
    static constexpr EnemyKey Of(std::uint64_t raw) { return EnemyKey(raw); }
    constexpr bool operator==(EnemyKey const&) const = default;
    constexpr bool Empty() const { return raw == 0; }
    constexpr std::uint64_t RawForWriter() const { return raw; }

private:
    constexpr explicit EnemyKey(std::uint64_t value) : raw(value) {}
    std::uint64_t raw = 0;
};

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
};

// One look at an enemy that was perceived and in sight
struct Sample
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float heading = 0.0f;  // of its movement, else of its body
    bool moving = false;
    float healthPct = 100.0f;
    std::uint32_t ms = 0;
};

// What the writer hands in for one enemy. perceived false: every other field but key and framed is left at its
// default; inSight false: `at` is left at its default. The rules rely on neither: they read `at` only when both are
// true
struct Look
{
    EnemyKey key;
    bool perceived = false;
    bool rayed = false;    // a ray was asked for this look
    bool inSight = false;  // its answer
    bool dead = false;
    bool framed = false;     // the bot's selected target, or an arena opponent: its client shows the loss
    bool stealthed = false;  // perceived, and its model shows stealth
    bool front = false;      // perceived, and in the bot's front half
    bool fights = false;     // on the bot's own PvP references
    std::uint8_t playerClass = 0;
    std::uint8_t race = 0;
    std::uint8_t level = 0;
    float yards = 0.0f;  // from the bot
    Sample at;
};

struct Watch
{
    EnemyKey key;
    std::uint8_t playerClass = 0;
    std::uint8_t race = 0;
    std::uint8_t level = 0;
    bool hasLast = false;     // it was in sight since its last loss: without it a loss makes no record
    bool inSight = false;     // the last ray's answer
    bool fought = false;      // it was on the bot's PvP references
    float lastYards = 0.0f;   // from the bot at `last`
    float knownYards = 0.0f;  // from the bot at the last look that perceived it
    std::uint32_t knownMs = 0;
    std::uint32_t rayMs = 0;
    Hide act = Hide::None;  // seen, with both questions answered yes
    std::uint32_t actMs = 0;
    Sample last;
    bool lastFront = false;       // `last` stood in the bot's front half
    bool hadRecord = false;       // found, and not yet seen since: worth a call
    std::uint32_t callDueMs = 0;  // a call waits for this moment; 0 = none
    std::uint32_t calledMs = 0;
    Sample callAt;  // the sight that call tells of
};

struct Disc
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float radius = 0.0f;
};

// Place i keeps its intent for life; the intents lie in blocks, in the enum's order
struct Places
{
    std::array<float, PLACES> x{};
    std::array<float, PLACES> y{};
    std::array<float, PLACES> heading{};
    std::array<float, PLACES> pace{};
    std::array<std::uint16_t, PLACES> waitMs{};
    std::array<std::int8_t, PLACES> side{};
    std::array<Intent, PLACES> intent{};
    std::bitset<PLACES> gone;
};

struct Record
{
    EnemyKey key;
    Source source = Source::Unseen;
    AwarenessRules::Known known = AwarenessRules::Known::Inferred;
    bool placed = false;   // false: it is about, nobody knows where; no disc, no places
    bool emptied = false;  // the last place went; the next Advance tells of it
    std::uint8_t playerClass = 0;
    std::uint8_t level = 0;
    Hide hide = Hide::None;
    Occasion occasion = Occasion::Fight;
    Sample last;
    bool noticed = true;          // false: lost neither in sight nor framed; no search, no guard
    bool fought = false;          // it was on the bot's PvP references while it was watched
    std::uint32_t lostMs = 0;     // when it stopped being perceived, not noticed: last.ms; every end counts from here
    float blindYards = NO_YARDS;  // eyes teach only nearer than this
    std::uint32_t movedMs = 0;    // the places stand at this moment
    std::uint32_t rng = 1;        // from Seed(bot, key, lostMs), so equal looks give equal places
    std::uint8_t left = 0;        // places not gone
    Disc disc;                    // made anew after each move or learning step
    Places places;
};
static_assert(PLACES <= 255, "Record::left counts them");

struct Evidence
{
    std::uint64_t mate = 0;  // an ally's guid, 0 = none
    std::uint32_t sinceMs = 0;
};

// One world-log row
struct Change
{
    What what = What::None;
    Source source = Source::Unseen;
    std::uint8_t playerClass = 0;
    float x = 0.0f;
    float y = 0.0f;
    std::uint32_t ms = 0;  // made: since the last look in sight, or the caller's; ends: since the loss
};

struct Memory
{
    std::array<Watch, WATCH_MAX> watches{};
    std::uint8_t watchCount = 0;
    std::vector<Record> records;  // at most RECORDS_MAX, the one lost last at the end
    Evidence evidence;
    Change replaced;  // told of by the next Advance
};

// The bot's own state, nothing of the enemy
struct Eyes
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float facing = 0.0f;
    float reach = BOT_REACH;
    std::uint8_t level = 1;
    std::int32_t detect = 0;   // the bot's own stealth detection modifier
    bool seesStealth = false;  // the bot carries an aura that shows all stealth in front
};

// Where Back and Mate are going
struct Around
{
    Point bot;
    bool hasMate = false;
    Point mate;
};

struct Mate
{
    float x = 0.0f;
    float y = 0.0f;
    float healthPct = 100.0f;
    bool healer = false;
};

// What a teammate said: the class, and near whom. x, y, z are that ally's place, never the enemy's
struct Call
{
    EnemyKey key;
    std::uint8_t playerClass = 0;
    std::uint8_t level = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint32_t seenMs = 0;  // the caller's sight
};

struct Cell
{
    std::uint8_t record = 0;
    std::int16_t column = 0;
    std::int16_t row = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Cells
{
    std::array<Cell, CELLS_MAX> at{};
    std::uint8_t count = 0;
};

inline float YardsBetween(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }

inline Watch* FindWatch(Memory& memory, EnemyKey key)
{
    for (std::size_t i = 0; i < memory.watchCount; ++i)
        if (memory.watches[i].key == key)
            return &memory.watches[i];
    return nullptr;
}

inline Record const* FindRecord(Memory const& memory, EnemyKey key)
{
    for (Record const& record : memory.records)
        if (record.key == key)
            return &record;
    return nullptr;
}

inline void DropRecord(Memory& memory, EnemyKey key)
{
    std::erase_if(memory.records, [key](Record const& record) { return record.key == key; });
}

inline void DropWatch(Memory& memory, EnemyKey key)
{
    auto const end = memory.watches.begin() + memory.watchCount;
    auto const kept = std::remove_if(memory.watches.begin(), end, [key](Watch const& w) { return w.key == key; });
    memory.watchCount = static_cast<std::uint8_t>(kept - memory.watches.begin());
}

inline Change EndOf(Record const& record, What what, std::uint32_t nowMs)
{
    return {what, record.source, record.playerClass, record.last.x, record.last.y, nowMs - record.lostMs};
}

inline void Unplace(Record& record)
{
    record.placed = false;
    record.left = 0;
    record.disc = {};
    record.places.gone.set();
}

// --- The dice: the record's own, so equal looks throw equal dice

inline std::uint32_t Seed(std::uint32_t bot, EnemyKey key, std::uint32_t lostMs)
{
    std::uint64_t mixed = key.RawForWriter() ^ (std::uint64_t{bot} << 32 | lostMs);
    mixed = (mixed ^ mixed >> 30) * 0xbf58476d1ce4e5b9ULL;
    mixed = (mixed ^ mixed >> 27) * 0x94d049bb133111ebULL;
    auto const seed = static_cast<std::uint32_t>(mixed ^ mixed >> 31);
    return seed ? seed : 1;
}

inline std::uint32_t Roll(std::uint32_t& rng)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

inline float RollShare(std::uint32_t& rng) { return static_cast<float>(Roll(rng) >> 8) / 16777216.0f; }

// A bell of mean 0 and deviation 1: three even throws of ten bits
inline float RollBell(std::uint32_t& rng)
{
    std::uint32_t const roll = Roll(rng);
    std::uint32_t const sum = (roll & 1023) + (roll >> 10 & 1023) + (roll >> 20 & 1023);
    return static_cast<float>(sum) / 511.5f - 3.0f;
}

// --- Places: start, motion, disc

constexpr std::size_t INTENTS = static_cast<std::size_t>(Intent::Count);
using Shares = std::array<float, INTENTS>;

constexpr Shares StartShares(Occasion occasion)
{
    switch (occasion)
    {
        case Occasion::Meld:
            return {0.0f, 0.0f, 0.0f, 1.0f};
        case Occasion::Invisible:
            return {0.60f, 0.10f, 0.10f, 0.20f};
        case Occasion::Hurt:
            return {0.60f, 0.15f, 0.10f, 0.15f};
        case Occasion::Before:
            return {0.20f, 0.45f, 0.20f, 0.15f};
        default:
            return {0.35f, 0.30f, 0.20f, 0.15f};
    }
}

inline void MakeDisc(Record& record)
{
    Places const& places = record.places;
    if (!record.left)
        return;
    float sumX = 0.0f;
    float sumY = 0.0f;
    for (std::size_t i = 0; i < PLACES; ++i)
    {
        if (places.gone[i])
            continue;
        sumX += places.x[i] - record.last.x;
        sumY += places.y[i] - record.last.y;
    }
    float const x = record.last.x + sumX / record.left;
    float const y = record.last.y + sumY / record.left;
    std::array<float, PLACES> yards;
    std::size_t count = 0;
    for (std::size_t i = 0; i < PLACES; ++i)
        if (!places.gone[i])
            yards[count++] = YardsBetween(places.x[i], places.y[i], x, y);
    auto const half = yards.begin() + (count - 1) / 2;
    std::nth_element(yards.begin(), half, yards.begin() + count);
    record.disc = {x, y, record.last.z, std::clamp(*half, DISC_LEAST_YARDS, DISC_MOST_YARDS)};
}

inline void StartPlaces(Record& record, float spreadYards)
{
    Places& places = record.places;
    Shares const shares = StartShares(record.occasion);
    std::size_t intent = 0;
    float upTo = shares[0];
    for (std::size_t i = 0; i < PLACES; ++i)
    {
        float const at = (static_cast<float>(i) + 0.5f) / PLACES;
        while (intent + 1 < INTENTS && at > upTo)
            upTo += shares[++intent];
        places.intent[i] = static_cast<Intent>(intent);
        places.heading[i] = (RollShare(record.rng) * 2.0f - 1.0f) * std::numbers::pi_v<float>;
        float const spread = PACE_LEAST + (PACE_MOST - PACE_LEAST) * RollShare(record.rng);
        places.pace[i] = record.hide == Hide::Meld        ? 0.0f
                         : record.hide == Hide::Invisible ? RUN_PACE
                         : Wrong(Mutant::RunsHidden)      ? RUN_PACE * spread
                                                          : HIDDEN_PACE * spread;
        places.waitMs[i] = static_cast<std::uint16_t>(BACK_WAIT_LEAST_MS +
                                                      RollShare(record.rng) * (BACK_WAIT_MOST_MS - BACK_WAIT_LEAST_MS));
        places.side[i] = static_cast<std::int8_t>(Roll(record.rng) & 0x10000 ? 1 : -1);
        float const away = spreadYards * std::sqrt(RollShare(record.rng));
        float const angle = RollShare(record.rng) * 2.0f * std::numbers::pi_v<float>;
        places.x[i] = record.last.x + away * std::cos(angle);
        places.y[i] = record.last.y + away * std::sin(angle);
    }
    places.gone.reset();
    record.left = PLACES;
    record.placed = true;
}

inline float Drift(Record& record, std::size_t i, float seconds)
{
    float const steps = seconds * 1000.0f / MOVE_MS;
    return record.places.heading[i] += RollBell(record.rng) * DRIFT_STEP * std::sqrt(steps);
}

// The time between the last look in sight and the hiding: it could run
inline void RunGap(Record& record, std::uint32_t gapMs)
{
    for (std::uint32_t done = 0; done < gapMs; done += MOVE_MS)
    {
        float const seconds = static_cast<float>(std::min(MOVE_MS, gapMs - done)) / 1000.0f;
        for (std::size_t i = 0; i < PLACES; ++i)
        {
            float const heading = Drift(record, i, seconds);
            record.places.x[i] += std::cos(heading) * RUN_PACE * seconds;
            record.places.y[i] += std::sin(heading) * RUN_PACE * seconds;
        }
    }
}

// One step of MOVE_MS from movedMs on. No walls: a place may cross one
inline void MovePlaces(Record& record, Around const& around)
{
    constexpr float seconds = MOVE_MS / 1000.0f;
    Places& places = record.places;
    std::uint32_t const since = record.movedMs - record.lostMs;
    if (!since && !around.hasMate)
        std::replace(places.intent.begin(), places.intent.end(), Intent::Mate, Intent::Back);
    for (std::size_t i = 0; i < PLACES; ++i)
    {
        float heading = Drift(record, i, seconds);
        float yards = places.pace[i] * seconds;
        bool const toMate = places.intent[i] == Intent::Mate;
        if (places.intent[i] == Intent::Wait)
            yards *= WAIT_PACE_SHARE;
        else if (toMate || (places.intent[i] == Intent::Back && since >= places.waitMs[i]))
        {
            Point const& to = toMate && around.hasMate ? around.mate : around.bot;
            heading = std::atan2(to.y - places.y[i], to.x - places.x[i]);
            if (toMate && since < MATE_SIDE_MS)
                heading += places.side[i] * MATE_SIDE;
            yards = std::clamp(YardsBetween(places.x[i], places.y[i], to.x, to.y) - STOP_YARDS, 0.0f, yards);
        }
        places.x[i] += std::cos(heading) * yards;
        places.y[i] += std::sin(heading) * yards;
    }
    record.movedMs += MOVE_MS;
}

// --- Writer

constexpr bool CanHide(std::uint8_t playerClass, std::uint8_t race)
{
    return playerClass == ROGUE || playerClass == DRUID || playerClass == MAGE || race == NIGHT_ELF;
}

// The act when none was seen: rogue Vanish, druid Stealth, mage Invisible, else Meld
constexpr Hide HideBy(std::uint8_t playerClass, std::uint8_t /*race*/)
{
    switch (playerClass)
    {
        case ROGUE:
            return Hide::Vanish;
        case DRUID:
            return Hide::Stealth;
        case MAGE:
            return Hide::Invisible;
        default:
            return Hide::Meld;
    }
}

constexpr Occasion OccasionOf(Hide hide, float healthPct, bool fought)
{
    if (hide == Hide::Meld)
        return Occasion::Meld;
    if (hide == Hide::Invisible)
        return Occasion::Invisible;
    if (healthPct < HURT_PCT)
        return Occasion::Hurt;
    return fought ? Occasion::Fight : Occasion::Before;
}

// The watch of an enemy; full: the one perceived longest ago goes, unless every one of them is fresh
inline Watch* AddWatch(Memory& memory, EnemyKey key, std::uint32_t nowMs)
{
    Watch* watch = nullptr;
    if (memory.watchCount < WATCH_MAX)
        watch = &memory.watches[memory.watchCount++];
    else
    {
        for (Watch& each : memory.watches)
            if (nowMs - each.knownMs > FRESH_MS && (!watch || nowMs - each.knownMs > nowMs - watch->knownMs))
                watch = &each;
        if (!watch)
            return nullptr;
    }
    *watch = {};
    watch->key = key;
    return watch;
}

inline void NoteLook(Watch& watch, Look const& look, std::uint32_t nowMs)
{
    watch.playerClass = look.playerClass;
    watch.race = look.race;
    watch.level = look.level;
    watch.fought |= look.fights;
    watch.knownYards = look.yards;
    watch.knownMs = nowMs;
    if (look.rayed)
    {
        watch.rayMs = nowMs;
        watch.inSight = look.inSight;
        if (!look.inSight)
            watch.act = Hide::None;  // it went on, behind a wall: what it does there is not known
    }
    if (look.inSight || (Wrong(Mutant::PlaceFromKnown) && look.rayed))
    {
        watch.last = look.at;
        watch.lastYards = look.yards;
        watch.lastFront = look.front;
        watch.hasLast = true;
    }
}

// Kept in the order of the losses, equal moments by key: so the order of a step's looks changes nothing. False when
// the memory is full and this one was lost longest ago
inline bool AddRecord(Memory& memory, Record&& record, std::uint32_t nowMs)
{
    DropRecord(memory, record.key);
    memory.records.reserve(RECORDS_MAX);
    auto const before = [nowMs](Record const& a, Record const& b)
    {
        std::uint32_t const ageA = nowMs - a.lostMs;
        std::uint32_t const ageB = nowMs - b.lostMs;
        return ageA != ageB ? ageA > ageB : a.key.RawForWriter() < b.key.RawForWriter();
    };
    if (memory.records.size() == RECORDS_MAX)
    {
        bool const newest = Wrong(Mutant::NewestReplaced);
        if (!newest && before(record, memory.records.front()))
            return false;
        auto const out = newest ? memory.records.end() - 1 : memory.records.begin();
        memory.replaced = EndOf(*out, What::Replaced, nowMs);
        memory.records.erase(out);
    }
    auto const at = Wrong(Mutant::FirstLookWins)
                        ? memory.records.end()
                        : std::upper_bound(memory.records.begin(), memory.records.end(), record, before);
    memory.records.insert(at, std::move(record));
    return true;
}

// The enemy is no longer perceived. No reason for it is known, and none is asked
inline Change Lose(Memory& memory, EnemyKey key, bool framed, std::uint32_t bot, std::uint32_t nowMs)
{
    Watch* const watch = FindWatch(memory, key);
    if (!watch || !(watch->hasLast || Wrong(Mutant::RecordsNeverSeen)))
        return {};
    bool const acted = watch->act != Hide::None && nowMs - watch->actMs <= ACT_MS;
    bool const saw = acted || (watch->inSight && nowMs - watch->rayMs <= FRESH_MS);
    Hide const hide = acted ? watch->act : HideBy(watch->playerClass, watch->race);
    watch->hasLast = false;
    watch->inSight = false;
    watch->act = Hide::None;
    if (watch->lastYards > LOST_WITHIN_YARDS || watch->knownYards >= KNOWN_BELOW_YARDS)
        return {};

    Record record;
    record.key = key;
    record.source = saw ? Source::Saw : Source::Unseen;
    record.known = saw ? AwarenessRules::Known::Remembered : AwarenessRules::Known::Inferred;
    record.playerClass = watch->playerClass;
    record.level = watch->level;
    record.hide = hide;
    record.last = watch->last;
    record.fought = watch->fought;
    record.occasion = OccasionOf(hide, record.last.healthPct, record.fought);
    record.noticed = saw || framed;
    std::uint32_t const gapMs = nowMs - record.last.ms;
    if (!record.noticed && gapMs >= PLACED_MS)
        return {};
    bool const momentKnown = record.noticed || Wrong(Mutant::MomentLeaks);
    record.lostMs = momentKnown ? nowMs : record.last.ms;
    record.movedMs = record.lostMs;
    record.rng = Seed(bot, key, record.lostMs);
    if (saw && watch->lastFront)
        // Unnoticed as near as it could run since that look; within the reach any eyes had noticed it
        record.blindYards = std::max(watch->lastYards - RUN_PACE * static_cast<float>(gapMs) / 1000.0f,
                                     std::min(watch->lastYards, BOT_REACH));
    if (momentKnown && gapMs > GAP_MAX_MS)
        Unplace(record);
    else
    {
        StartPlaces(record, 0.0f);
        if (momentKnown)
            RunGap(record, gapMs);
        MakeDisc(record);
    }
    Change const made{What::Made, record.source, record.playerClass, record.last.x, record.last.y, gapMs};
    return AddRecord(memory, std::move(record), nowMs) ? made : Change{};
}

// One look. The looks of a step go in through SeeAll
inline Change See(Memory& memory, Look const& look, std::uint32_t bot, std::uint32_t nowMs)
{
    if (look.key.Empty())
        return {};
    if (!look.perceived)
    {
        if (Wrong(Mutant::SamplesHidden))
            if (Watch* const watch = FindWatch(memory, look.key))
                watch->last = look.at;
        if (Wrong(Mutant::DeathLeaks) && look.dead)
            DropRecord(memory, look.key);
        return Lose(memory, look.key, look.framed, bot, nowMs);
    }

    Change found;
    if (Record const* const record = FindRecord(memory, look.key))
    {
        found = EndOf(*record, look.dead ? What::Dead : What::Found, nowMs);
        if (!Wrong(Mutant::KeepsFound))
            DropRecord(memory, look.key);
    }
    if (look.dead)
    {
        DropWatch(memory, look.key);
        return found;
    }
    bool const hadRecord = found.what == What::Found;
    Watch* watch = FindWatch(memory, look.key);
    if (!watch && (hadRecord || CanHide(look.playerClass, look.race)))
        watch = AddWatch(memory, look.key, nowMs);
    if (!watch)
        return found;
    watch->hadRecord |= hadRecord;
    NoteLook(*watch, look, nowMs);
    if (Wrong(Mutant::WallIsLoss) && look.rayed && !look.inSight)
        return Lose(memory, look.key, look.framed, bot, nowMs);
    return found;
}

// The looks of one step, in any order. Those it perceives go first: a record that ends makes room before a fifth one
// replaces another. row(Look const&, Change const&) gets each answer, What::None too
template <class Row>
void SeeAll(Memory& memory, std::span<Look const> looks, std::uint32_t bot, std::uint32_t nowMs, Row const& row)
{
    for (bool const perceived : {true, false})
        for (Look const& look : looks)
            if (look.perceived == perceived)
                row(look, See(memory, look, bot, nowMs));
}

// A cast that hides, asked before it takes effect; look.at is the sample at the cast. Any class: a potion hides too
inline void Act(Memory& memory, Look const& look, Hide hide, std::uint32_t nowMs)
{
    if (look.key.Empty() || !look.perceived || !look.inSight || look.dead)
        return;
    Watch* watch = FindWatch(memory, look.key);
    if (!watch)
        watch = AddWatch(memory, look.key, nowMs);
    if (!watch)
        return;
    NoteLook(*watch, look, nowMs);
    // Vanish casts Stealth inside itself
    if (hide == Hide::Stealth && watch->act == Hide::Vanish && nowMs - watch->actMs <= ACT_MS)
        return;
    watch->act = hide;
    watch->actMs = nowMs;
}

// The caller's side of a call: true once, CALL_MS after it had in sight an enemy in stealth or one it had a record of.
// `told` is that sight: whether it still sees the enemy changes nothing. After See, with the same look
inline bool CallDue(Memory& memory, Look const& look, std::uint32_t nowMs, Sample& told)
{
    Watch* const watch = FindWatch(memory, look.key);
    if (!watch)
        return false;
    bool const rested = !watch->calledMs || nowMs - watch->calledMs >= CALL_GAP_MS;
    if (look.perceived && look.inSight && !look.dead)
    {
        if (!watch->callDueMs && rested && (look.stealthed || watch->hadRecord))
        {
            watch->callDueMs = nowMs + CALL_MS;
            watch->callAt = look.at;
        }
        watch->hadRecord = false;
    }
    bool const early = static_cast<std::int32_t>(nowMs - watch->callDueMs) < 0;  // the clock wraps after 49 days
    if (!watch->callDueMs || (early && !Wrong(Mutant::ToldAtOnce)))
        return false;
    watch->callDueMs = 0;
    watch->calledMs = nowMs;
    told = watch->callAt;
    return true;
}

// The listener's side: a record, or new places for one, unless the bot's own look is as new as the caller's sight
inline Change Told(Memory& memory, Call const& call, std::uint32_t bot, std::uint32_t nowMs)
{
    std::uint32_t const ageMs = nowMs - call.seenMs;
    if (call.key.Empty() || ageMs >= PLACED_MS)
        return {};
    Watch const* const watch = FindWatch(memory, call.key);
    Record const* const known = FindRecord(memory, call.key);
    if (!Wrong(Mutant::ToldAtOnce))
        if (ageMs < CALL_MS || (watch && nowMs - watch->knownMs <= ageMs) || (known && nowMs - known->last.ms <= ageMs))
            return {};

    Record record;
    record.key = call.key;
    record.source = Source::Told;
    record.playerClass = call.playerClass;
    record.level = call.level;
    record.hide = HideBy(call.playerClass, 0);
    record.last = {call.x, call.y, call.z, 0.0f, false, 100.0f, call.seenMs};
    record.fought = watch && watch->fought;
    record.occasion = OccasionOf(record.hide, record.last.healthPct, record.fought);
    record.lostMs = call.seenMs;
    record.movedMs = call.seenMs;
    record.rng = Seed(bot, call.key, call.seenMs);
    StartPlaces(record, CALL_SPREAD_YARDS);
    MakeDisc(record);
    Change const made{What::Made, Source::Told, call.playerClass, call.x, call.y, ageMs};
    return AddRecord(memory, std::move(record), nowMs) ? made : Change{};
}

// An ally carries what only a hidden enemy does. It counts from its first note, however often it is noted
inline void NoteEvidence(Memory& memory, std::uint64_t mate, std::uint32_t nowMs)
{
    if (memory.evidence.mate != mate)
        memory.evidence = {mate, nowMs};
}

inline void Clear(Memory& memory) { memory = {}; }

// One enemy only: the duel with it is over
inline void Clear(Memory& memory, EnemyKey key)
{
    DropRecord(memory, key);
    DropWatch(memory, key);
}

// --- What the writer asks at a step

// The look that gets the step's ray number `ray`, looks.size() for none: the first ray goes to an enemy in stealth,
// else each to the one that has waited longest. A second one in stealth waits its turn, so two of them starve nobody
inline std::size_t RayFor(Memory const& memory, std::span<Look const> looks, std::size_t ray, std::uint32_t nowMs)
{
    std::size_t best = looks.size();
    bool bestStealth = false;
    std::uint32_t bestWait = 0;
    for (std::size_t i = 0; i < looks.size(); ++i)
    {
        if (!looks[i].perceived || looks[i].rayed || looks[i].dead)
            continue;
        std::uint32_t wait = std::numeric_limits<std::uint32_t>::max();
        for (std::size_t w = 0; w < memory.watchCount; ++w)
            if (memory.watches[w].key == looks[i].key && memory.watches[w].rayMs)
                wait = nowMs - memory.watches[w].rayMs;
        bool const stealth =
            (ray == 0 || Wrong(Mutant::StealthTakesRays)) && looks[i].stealthed && !Wrong(Mutant::StealthWaits);
        if (best != looks.size() && (stealth != bestStealth ? bestStealth : wait <= bestWait))
            continue;
        best = i;
        bestStealth = stealth;
        bestWait = wait;
    }
    return best;
}

// Perceived at the last step or since, and no longer: true once a loss, whether or not it makes a record. Before SeeAll
inline bool LostNow(Memory const& memory, Look const& look, std::uint32_t lastStepMs)
{
    if (look.perceived)
        return false;
    for (std::size_t i = 0; i < memory.watchCount; ++i)
        if (memory.watches[i].key == look.key)
            return (static_cast<std::int32_t>(memory.watches[i].knownMs - lastStepMs) >= 0 ||
                    Wrong(Mutant::LossEachStep)) &&
                   (memory.watches[i].hasLast || !Wrong(Mutant::LossNeedsSight));
    return false;
}

// Whom a call names: the ally nearest to where the caller saw the enemy. `allies` is not empty
inline std::size_t AllyNear(std::span<Mate const> allies, Point seen)
{
    std::size_t best = 0;
    for (std::size_t i = 1; i < allies.size() && !Wrong(Mutant::CallNamesFirst); ++i)
        if (YardsBetween(allies[i].x, allies[i].y, seen.x, seen.y) <
            YardsBetween(allies[best].x, allies[best].y, seen.x, seen.y))
            best = i;
    return best;
}

// --- Step

// The next Advance moves a place
inline bool MovesDue(Memory const& memory, std::uint32_t nowMs)
{
    for (Record const& record : memory.records)
        if (record.placed && nowMs - record.movedMs >= MOVE_MS + (Wrong(Mutant::MovesLate) ? 1 : 0))
            return true;
    return false;
}

// Moves every record up to now and ends what is over. Returns the number of rows in `out`
inline std::size_t Advance(Memory& memory, Around const& around, std::uint32_t nowMs,
                           std::array<Change, CHANGES_MAX>& out)
{
    std::size_t count = 0;
    if (memory.replaced.what != What::None)
        out[count++] = std::exchange(memory.replaced, {});
    if (memory.evidence.mate && nowMs - memory.evidence.sinceMs >= EVIDENCE_MS)
        memory.evidence = {};
    bool const lapses = !Wrong(Mutant::NeverLapses);
    for (Record& record : memory.records)
    {
        std::uint32_t const age = nowMs - record.lostMs;
        if (lapses && age >= ABOUT_MS)
        {
            out[count++] = EndOf(record, What::Gone, nowMs);
            continue;
        }
        if (std::exchange(record.emptied, false))
            out[count++] = EndOf(record, What::Empty, nowMs);
        if (!record.placed)
            continue;
        if (lapses && age >= PLACED_MS)
        {
            out[count++] = EndOf(record, What::Lapsed, nowMs);
            Unplace(record);
            continue;
        }
        if (nowMs - record.movedMs < MOVE_MS)
            continue;
        while (nowMs - record.movedMs >= MOVE_MS)
            MovePlaces(record, around);
        MakeDisc(record);
    }
    if (lapses)
        std::erase_if(memory.records, [nowMs](Record const& each) { return nowMs - each.lostMs >= ABOUT_MS; });
    for (std::size_t i = memory.watchCount; i-- > 0;)
        if (nowMs - memory.watches[i].knownMs >= ABOUT_MS)
            memory.watches[i] = memory.watches[--memory.watchCount];
    return count;
}

// How far these eyes would notice an enemy of the record's level and way of hiding; below 0: they teach nothing
inline float NoticeYards(Eyes const& eyes, Record const& record, std::uint32_t nowMs)
{
    bool const all = Wrong(Mutant::EyesFindAll);
    if (record.hide == Hide::Invisible && !all)
        return -1.0f;
    float yards = eyes.reach;
    if (eyes.seesStealth)
        yards = DETECT_MOST_YARDS;
    else if (record.hide != Hide::Vanish || nowMs - record.lostMs >= VANISH_MS || all)
    {
        std::int32_t typical = STEALTH_LEVEL * record.level;
        if (record.hide != Hide::Meld && record.level >= STEALTH_TALENT_LEVEL)
            typical += STEALTH_TALENT;
        std::int32_t const detect = DETECT_START + DETECT_LEVEL * (eyes.level - 1) + eyes.detect;
        float const range = DETECT_YARDS * static_cast<float>(detect - typical) + eyes.reach;
        yards = std::max(eyes.reach, std::min(range, DETECT_MOST_YARDS));
    }
    return Wrong(Mutant::EyesPastLoss) ? yards : std::min(yards, record.blindYards);
}

// Would the bot have noticed it there, with nothing between?
inline bool WouldNotice(Eyes const& eyes, Record const& record, float noticeYards, float x, float y)
{
    float const dx = x - eyes.x;
    float const dy = y - eyes.y;
    float const yards = std::hypot(dx, dy, record.last.z - eyes.z);
    if (yards >= noticeYards)
        return false;
    bool const front = dx * std::cos(eyes.facing) + dy * std::sin(eyes.facing) > 0.0f;
    return front || yards < eyes.reach || Wrong(Mutant::LearnsBehind);
}

inline std::int16_t CellOf(float at) { return static_cast<std::int16_t>(std::floor(at / CELL_YARDS)); }

// The squares that hold most of the places the bot would notice: their middles are worth a ray
inline Cells CellsToAsk(Memory const& memory, Eyes const& eyes, std::uint32_t nowMs)
{
    struct Square
    {
        std::uint8_t record;
        std::int16_t column;
        std::int16_t row;
        auto operator<=>(Square const&) const = default;
    };
    std::array<Square, RECORDS_MAX * PLACES> squares;
    std::size_t count = 0;
    for (std::size_t r = 0; r < memory.records.size(); ++r)
    {
        Record const& record = memory.records[r];
        float const notice = record.placed ? NoticeYards(eyes, record, nowMs) : -1.0f;
        if (notice <= 0.0f)
            continue;
        for (std::size_t i = 0; i < PLACES; ++i)
        {
            float const x = record.places.x[i];
            float const y = record.places.y[i];
            if (!record.places.gone[i] && WouldNotice(eyes, record, notice, x, y))
                squares[count++] = {static_cast<std::uint8_t>(r), CellOf(x), CellOf(y)};
        }
    }
    std::sort(squares.begin(), squares.begin() + count);

    Cells cells;
    std::array<std::size_t, CELLS_MAX> held{};
    for (std::size_t from = 0; from < count;)
    {
        Square const square = squares[from];
        std::size_t to = from;
        while (to < count && squares[to] == square)
            ++to;
        std::size_t const holds = to - from;
        from = to;
        std::size_t at = cells.count;
        while (at > 0 && held[at - 1] < holds)
            --at;
        if (at == CELLS_MAX)
            continue;
        cells.count = static_cast<std::uint8_t>(std::min<std::size_t>(cells.count + 1, CELLS_MAX));
        for (std::size_t i = cells.count - 1; i > at; --i)
        {
            cells.at[i] = cells.at[i - 1];
            held[i] = held[i - 1];
        }
        held[at] = holds;
        cells.at[at] = {square.record,
                        square.column,
                        square.row,
                        (static_cast<float>(square.column) + 0.5f) * CELL_YARDS,
                        (static_cast<float>(square.row) + 0.5f) * CELL_YARDS,
                        memory.records[square.record].last.z + CELL_RAY_UP_YARDS};
    }
    return cells;
}

// Takes the places `takes` names; without a place left the record knows no longer where
template <class Takes>
void TakePlaces(Record& record, Takes const& takes)
{
    if (!record.placed)
        return;
    std::uint8_t const before = record.left;
    for (std::size_t i = 0; i < PLACES; ++i)
    {
        if (record.places.gone[i] || !takes(record.places.x[i], record.places.y[i]))
            continue;
        record.places.gone.set(i);
        --record.left;
    }
    if (record.left == before)
        return;
    if (record.left)
        MakeDisc(record);
    else
    {
        Unplace(record);
        record.emptied = true;
    }
}

// Bit i of `clear`: nothing stood between the bot and cells.at[i]
inline void NotSeen(Memory& memory, Eyes const& eyes, Cells const& cells, std::uint8_t clear, std::uint32_t nowMs)
{
    if (Wrong(Mutant::LearnsThroughWall))
        clear = 0xff;
    for (std::size_t r = 0; r < memory.records.size(); ++r)
    {
        Record& record = memory.records[r];
        float const notice = NoticeYards(eyes, record, nowMs);
        auto const takes = [&](float x, float y)
        {
            for (std::size_t c = 0; c < cells.count; ++c)
                if (clear >> c & 1 && cells.at[c].record == r && cells.at[c].column == CellOf(x) &&
                    cells.at[c].row == CellOf(y))
                    return WouldNotice(eyes, record, notice, x, y);
            return false;
        };
        TakePlaces(record, takes);
    }
}

// The bot's own area cast has landed there and nobody appeared
inline void AreaEmpty(Memory& memory, float x, float y, float radius)
{
    for (Record& record : memory.records)
        TakePlaces(record, [=](float px, float py) { return YardsBetween(px, py, x, y) < radius; });
}

// --- Readers

struct Recalled
{
    std::uint64_t guid = RECALLED_TOKEN;  // no unit's: RecalledGuid
    AwarenessRules::Known known = AwarenessRules::Known::Inferred;
    bool placed = false;
    Disc disc;
    float ageSeconds = 0.0f;
    float healthPct = 100.0f;
    std::uint8_t playerClass = 0;
    std::uint8_t level = 0;
};

// The guid under which the record in `slot` may stand in a list of units
inline std::uint64_t RecalledGuid(Memory const& memory, std::size_t slot)
{
    return Wrong(Mutant::GuidInPicture) ? memory.records[slot].key.RawForWriter() : RECALLED_TOKEN | slot;
}

inline std::optional<Recalled> Recall(Memory const& memory, EnemyKey key, std::uint32_t nowMs)
{
    Record const* const record = FindRecord(memory, key);
    if (!record)
        return std::nullopt;
    return Recalled{RecalledGuid(memory, static_cast<std::size_t>(record - memory.records.data())),
                    record->known,
                    record->placed,
                    record->disc,
                    static_cast<float>(nowMs - record->last.ms) / 1000.0f,
                    record->last.healthPct,
                    record->playerClass,
                    record->level};
}

// What a judgement may read of an enemy in the bot's fight
enum class Answer : std::uint8_t
{
    Live,      // perceived: the unit itself
    Recalled,  // not perceived, with a placed record: the record
    Nothing    // not perceived: only that it is in the fight
};

struct Judged
{
    Answer by = Answer::Nothing;
    Recalled recalled;  // by Recalled only
};

// The one choice between the eyes, the record and nothing. memory: nullptr without a store
inline Judged Judge(Memory const* memory, EnemyKey key, bool perceived, std::uint32_t nowMs)
{
    if ((perceived && !Wrong(Mutant::RecordOverEyes)) || Wrong(Mutant::HiddenIsLive))
        return {Answer::Live, {}};
    std::optional<Recalled> const recalled = memory ? Recall(*memory, key, nowMs) : std::nullopt;
    if (recalled && (recalled->placed || Wrong(Mutant::PlacelessAnswers)))
        return {Answer::Recalled, *recalled};
    return {perceived ? Answer::Live : Answer::Nothing, {}};
}

// The placed and noticed record lost last; nullptr without one
inline Record const* Latest(Memory const& memory)
{
    for (std::size_t i = memory.records.size(); i-- > 0;)
        if (memory.records[i].placed && memory.records[i].noticed)
            return &memory.records[i];
    return nullptr;
}

// To the nearest disc's edge, 0 inside one; NO_YARDS without one
inline float YardsTo(Memory const& memory, float x, float y)
{
    float nearest = NO_YARDS;
    for (Record const& record : memory.records)
    {
        if (record.placed)
            nearest = std::min(nearest,
                               std::max(0.0f, YardsBetween(record.disc.x, record.disc.y, x, y) - record.disc.radius));
        else if (Wrong(Mutant::PlacelessAtBot))
            nearest = 0.0f;
    }
    return nearest;
}

// Too near to sit down
inline bool HoldsRest(Memory const& memory, float x, float y) { return YardsTo(memory, x, y) <= REST_YARDS; }

// Where to look from (x, y): to the mean of the places near, else to the disc's centre
inline float LikelyAngle(Record const& record, float x, float y)
{
    float sumX = 0.0f;
    float sumY = 0.0f;
    std::size_t count = 0;
    for (std::size_t i = 0; i < PLACES; ++i)
    {
        if (record.places.gone[i] || YardsBetween(record.places.x[i], record.places.y[i], x, y) > FACE_YARDS)
            continue;
        sumX += record.places.x[i] - x;
        sumY += record.places.y[i] - y;
        ++count;
    }
    return count ? std::atan2(sumY, sumX) : std::atan2(record.disc.y - y, record.disc.x - x);
}

// Whom a hidden enemy would go for: a healer first, then the lowest health, then the nearest. mates.size() = none
inline std::size_t MostExposed(std::span<Mate const> mates, Point from)
{
    std::size_t best = mates.size();
    float bestYards = 0.0f;
    for (std::size_t i = 0; i < mates.size(); ++i)
    {
        Mate const& mate = mates[i];
        float const yards = YardsBetween(mate.x, mate.y, from.x, from.y);
        if (mate.healthPct <= 0.0f || yards > MATE_YARDS)
            continue;
        bool better = best == mates.size();
        if (!better)
        {
            Mate const& held = mates[best];
            better = mate.healer != held.healer         ? mate.healer
                     : mate.healthPct != held.healthPct ? mate.healthPct < held.healthPct
                                                        : yards < bestYards;
        }
        if (!better)
            continue;
        best = i;
        bestYards = yards;
    }
    return best;
}

struct Best
{
    bool found = false;
    float x = 0.0f;
    float y = 0.0f;
    float share = 0.0f;  // of the record's places left, those within the radius that the bot thinks of
};

// The `intents` largest start shares: the aims the bot thinks of
inline std::array<bool, INTENTS> ThoughtOf(Record const& record, std::uint8_t intents)
{
    Shares const shares = StartShares(record.occasion);
    std::array<std::size_t, INTENTS> order{};
    for (std::size_t i = 0; i < INTENTS; ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&shares](std::size_t a, std::size_t b) { return shares[a] > shares[b]; });
    std::array<bool, INTENTS> thought{};
    for (std::size_t i = 0; i < std::min<std::size_t>(intents, INTENTS); ++i)
        thought[order[i]] = true;
    return thought;
}

// The share of the record's places left that lie within `radius` of the spot, as Best::share
inline float ShareAt(Record const& record, Point spot, float radius, std::uint8_t intents)
{
    if (!record.placed)
        return 0.0f;
    std::array<bool, INTENTS> const thought = ThoughtOf(record, intents);
    std::size_t held = 0;
    for (std::size_t i = 0; i < PLACES; ++i)
        held += !record.places.gone[i] && thought[static_cast<std::size_t>(record.places.intent[i])] &&
                YardsBetween(record.places.x[i], record.places.y[i], spot.x, spot.y) < radius;
    return static_cast<float>(held) / record.left;
}

// The spot for an area of `radius`: the place whose circle holds most of the places of the `intents` largest start
// shares. Tries at most CANDIDATES_MAX of them; castable(float x, float y) answers range, ground and the line to the
// spot, and is asked only where a spot would be better than the best so far
template <class Castable>
Best BestPlace(Record const& record, float radius, std::uint8_t intents, Castable const& castable)
{
    if (!record.placed)
        return {};
    std::array<bool, INTENTS> const thought = ThoughtOf(record, intents);

    std::array<Point, PLACES> places;
    std::size_t count = 0;
    for (std::size_t i = 0; i < PLACES; ++i)
        if (!record.places.gone[i] && thought[static_cast<std::size_t>(record.places.intent[i])])
            places[count++] = {record.places.x[i], record.places.y[i]};

    std::size_t const step = std::max<std::size_t>(1, (count + CANDIDATES_MAX - 1) / CANDIDATES_MAX);
    Best best;
    std::size_t bestHeld = 0;
    for (std::size_t c = 0; c < count; c += step)
    {
        std::size_t held = 0;
        for (std::size_t i = 0; i < count; ++i)
        {
            float const dx = places[i].x - places[c].x;
            float const dy = places[i].y - places[c].y;
            held += dx * dx + dy * dy < radius * radius;
        }
        if (held <= bestHeld || (!Wrong(Mutant::CastableNotAsked) && !castable(places[c].x, places[c].y)))
            continue;
        bestHeld = held;
        best = {true, places[c].x, places[c].y, static_cast<float>(held) / record.left};
    }
    return best;
}
}  // namespace HiddenRules

#endif
