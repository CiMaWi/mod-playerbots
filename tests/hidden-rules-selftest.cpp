/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the memory of a hidden enemy (HiddenRules.h; positioning VP9, INTERFACE.md 2.14). The test holds
// the true paths and the true stealth; the rules get only looks. A look that is not perceived carries the truth
// nevertheless, as a wrong writer would hand it in, so a rule that reads it is caught.
//   hidden-blind   1,000 pairs of different true paths behind the same looks: every reader answers alike, bit for bit
//   moment         two worlds that differ only in when an enemy behind a wall hid
//   fights         random fights of up to eight enemies, each invariant asked at each step
//   search         the share of hidden enemies found, against the research's model
//   source         src/ holds no code that turns a record's key back into a guid, and no judgement reads a unit of the
//                  fight before it has asked what it may read
// Then every invariant's mutant (one rule broken on purpose) must fail its own invariant.
// Usage: hidden-rules-selftest [module root]
#define HIDDEN_RULES_MUTANTS
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numbers>
#include <optional>
#include <random>
#include <regex>
#include <span>
#include <string>
#include <vector>

#include "HiddenRules.h"

namespace HR = HiddenRules;

namespace
{
constexpr int INVARIANTS = 16;
constexpr float PI = std::numbers::pi_v<float>;
constexpr std::uint32_t BOT = 4711;

struct Tally
{
    long passed = 0;
    long failed = 0;
    std::array<long, INVARIANTS + 1> failedBy{};
    bool quiet = false;
};

Tally tally;

// Invariant 0: an example without a number of its own
bool Check(int invariant, bool ok, char const* what)
{
    if (ok)
    {
        ++tally.passed;
        return true;
    }
    ++tally.failed;
    if (++tally.failedBy[invariant] <= 3 && !tally.quiet)
        std::printf("FAIL (invariant %d): %s\n", invariant, what);
    return false;
}

struct Dice
{
    explicit Dice(std::uint32_t seed) : engine(seed) {}
    float Share() { return static_cast<float>(engine() >> 8) / 16777216.0f; }
    float Between(float low, float high) { return low + (high - low) * Share(); }
    int Below(int count) { return static_cast<int>(engine() % static_cast<std::uint32_t>(count)); }
    bool Chance(float share) { return Share() < share; }
    std::mt19937 engine;
};

// --- The true world

struct Enemy
{
    std::uint64_t guid = 0;
    std::uint8_t playerClass = HR::ROGUE;
    std::uint8_t race = 1;
    std::uint8_t level = 80;
    int stealth = 0;  // its true value while stealthed, a vanish's own part aside
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;  // asked by no rule of the engine here: only a leak could tell of it
    float heading = 0.0f;
    float healthPct = 100.0f;
    HR::Hide hide = HR::Hide::None;  // what hides it now
    std::uint32_t hidMs = 0;
    bool dead = false;
    bool fights = true;
};

struct Wall
{
    float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
};

struct World
{
    HR::Eyes eyes;
    std::vector<Wall> walls;
    bool framed = false;
};

float Cross(float ax, float ay, float bx, float by) { return ax * by - ay * bx; }

bool Clear(World const& world, float x, float y)
{
    for (Wall const& w : world.walls)
    {
        float const rx = x - world.eyes.x, ry = y - world.eyes.y;
        float const sx = w.bx - w.ax, sy = w.by - w.ay;
        float const d = Cross(rx, ry, sx, sy);
        if (std::fabs(d) < 1e-6f)
            continue;
        float const t = Cross(w.ax - world.eyes.x, w.ay - world.eyes.y, sx, sy) / d;
        float const u = Cross(w.ax - world.eyes.x, w.ay - world.eyes.y, rx, ry) / d;
        if (t > 0.0f && t < 1.0f && u > 0.0f && u < 1.0f)
            return false;
    }
    return true;
}

float BotYards(World const& world, float x, float y) { return std::hypot(x - world.eyes.x, y - world.eyes.y); }

bool InFront(World const& world, float x, float y)
{
    float const angle = std::remainder(std::atan2(y - world.eyes.y, x - world.eyes.x) - world.eyes.facing, 2 * PI);
    return std::fabs(angle) < PI / 2;
}

// The engine's rule (Object.cpp, CanDetectStealthOf and CanDetectInvisibilityOf) with the true value
bool ServerShows(World const& world, Enemy const& enemy, std::uint32_t nowMs)
{
    float const yards = BotYards(world, enemy.x, enemy.y);
    if (yards > 100.0f)
        return false;
    if (enemy.hide == HR::Hide::None)
        return true;
    if (enemy.hide == HR::Hide::Invisible)
        return false;
    if (yards < world.eyes.reach)
        return true;
    if (!InFront(world, enemy.x, enemy.y))
        return false;
    if (world.eyes.seesStealth)
        return true;
    int stealth = enemy.stealth;
    if (enemy.hide == HR::Hide::Vanish && nowMs - enemy.hidMs < 10000)
        stealth += 5 * enemy.level + 60;
    int const detect = 30 + 5 * (world.eyes.level - 1) + world.eyes.detect - stealth;
    return yards <= std::min(30.0f, static_cast<float>(detect) * 0.3f + world.eyes.reach);
}

int TypicalStealth(Enemy const& enemy, HR::Hide hide)
{
    return 5 * enemy.level + (hide != HR::Hide::Meld && enemy.level >= 20 ? 15 : 0);
}

// Every field holds the truth, whether the bot could know it or not
HR::Look LookAt(World const& world, Enemy const& enemy, std::uint32_t nowMs)
{
    HR::Look look;
    look.key = HR::EnemyKey::Of(enemy.guid);
    look.perceived = ServerShows(world, enemy, nowMs);
    look.rayed = true;
    look.inSight = Clear(world, enemy.x, enemy.y);
    look.dead = enemy.dead;
    look.framed = world.framed;
    look.stealthed = enemy.hide != HR::Hide::None;
    look.front = InFront(world, enemy.x, enemy.y);
    look.fights = enemy.fights;
    look.playerClass = enemy.playerClass;
    look.race = enemy.race;
    look.level = enemy.level;
    look.yards = BotYards(world, enemy.x, enemy.y);
    look.at = {enemy.x, enemy.y, enemy.z, enemy.heading, true, enemy.healthPct, nowMs};
    return look;
}

std::uint8_t AskRays(World const& world, HR::Cells const& cells)
{
    std::uint8_t clear = 0;
    for (std::size_t i = 0; i < cells.count; ++i)
        if (Clear(world, cells.at[i].x, cells.at[i].y))
            clear = static_cast<std::uint8_t>(clear | 1u << i);
    return clear;
}

// --- Every reader's answer as one number

struct Digest
{
    std::uint64_t value = 0xcbf29ce484222325ULL;
    void Add(std::uint64_t word) { value = (value ^ word) * 0x100000001b3ULL; }
    void Add(float number) { Add(std::uint64_t{std::bit_cast<std::uint32_t>(number)}); }
    void Add(HR::Disc const& disc)
    {
        Add(disc.x);
        Add(disc.y);
        Add(disc.z);
        Add(disc.radius);
    }
    void Add(HR::Sample const& sample)
    {
        Add(sample.x);
        Add(sample.y);
        Add(sample.z);
        Add(sample.heading);
        Add(sample.healthPct);
        Add(std::uint64_t{sample.ms} << 1 | std::uint64_t{sample.moving});
    }
    // Latest hands out the record itself, so every field of it is an answer
    void Add(HR::Record const& record)
    {
        Add(static_cast<std::uint64_t>(record.source) << 8 | static_cast<std::uint64_t>(record.known));
        Add(static_cast<std::uint64_t>(record.hide) << 8 | static_cast<std::uint64_t>(record.occasion));
        Add(std::uint64_t{record.playerClass} << 8 | record.level);
        Add(std::uint64_t{record.placed} << 1 | std::uint64_t{record.noticed});
        Add(record.last);
        Add(std::uint64_t{record.lostMs} << 32 | record.movedMs);
        Add(record.blindYards);
        Add(std::uint64_t{record.rng} << 8 | record.left);
        Add(record.disc);
        for (std::size_t i = 0; i < HR::PLACES; ++i)
        {
            if (record.places.gone[i])
                continue;
            Add(record.places.x[i]);
            Add(record.places.y[i]);
            Add(std::uint64_t{i} << 8 | static_cast<std::uint64_t>(record.places.intent[i]));
        }
    }
    void Add(HR::Watch const& watch)
    {
        Add(std::uint64_t{watch.hasLast} << 3 | std::uint64_t{watch.inSight} << 2 | std::uint64_t{watch.fought} << 1 |
            std::uint64_t{watch.hadRecord});
        Add(static_cast<std::uint64_t>(watch.act) << 32 | watch.actMs);
        Add(watch.lastYards);
        Add(watch.knownYards);
        Add(std::uint64_t{watch.knownMs} << 32 | watch.rayMs);
        Add(watch.last);
        Add(std::uint64_t{watch.callDueMs} << 32 | watch.calledMs);
        Add(watch.callAt);
    }
    void Add(HR::Change const& change)
    {
        Add(static_cast<std::uint64_t>(change.what));
        Add(change.x);
        Add(change.y);
        Add(std::uint64_t{change.ms});
    }
};

std::uint64_t Answers(HR::Memory const& memory, World const& world, std::vector<HR::EnemyKey> const& keys,
                      std::uint32_t nowMs)
{
    Digest digest;
    for (HR::EnemyKey key : keys)
    {
        std::optional<HR::Recalled> const recalled = HR::Recall(memory, key, nowMs);
        digest.Add(std::uint64_t{recalled.has_value()});
        digest.Add(static_cast<std::uint64_t>(HR::Judge(&memory, key, false, nowMs).by));
        if (!recalled)
            continue;
        digest.Add(recalled->guid);
        digest.Add(static_cast<std::uint64_t>(recalled->known) << 8 | std::uint64_t{recalled->placed});
        digest.Add(recalled->disc);
        digest.Add(recalled->ageSeconds);
        digest.Add(recalled->healthPct);
        digest.Add(std::uint64_t{recalled->playerClass} << 8 | recalled->level);
    }
    for (HR::Record const& record : memory.records)
        digest.Add(record);
    HR::Record const* const latest = HR::Latest(memory);
    digest.Add(std::uint64_t{latest != nullptr});
    if (latest)
    {
        digest.Add(latest->disc);
        digest.Add(HR::LikelyAngle(*latest, world.eyes.x, world.eyes.y));
        for (std::uint8_t intents : {std::uint8_t{1}, std::uint8_t{4}})
        {
            HR::Best const best = HR::BestPlace(*latest, 8.0f, intents, [&world](float x, float y)
                                                { return BotYards(world, x, y) < 30.0f && Clear(world, x, y); });
            digest.Add(best.x);
            digest.Add(best.y);
            digest.Add(best.share);
        }
    }
    for (HR::Point at : {HR::Point{world.eyes.x, world.eyes.y}, HR::Point{20.0f, 5.0f}, HR::Point{-60.0f, 0.0f}})
    {
        digest.Add(HR::YardsTo(memory, at.x, at.y));
        digest.Add(std::uint64_t{HR::HoldsRest(memory, at.x, at.y)});
    }
    digest.Add(memory.evidence.mate);
    HR::Cells const cells = HR::CellsToAsk(memory, world.eyes, nowMs);
    digest.Add(std::uint64_t{cells.count});
    for (std::size_t i = 0; i < cells.count; ++i)
    {
        digest.Add(cells.at[i].x);
        digest.Add(cells.at[i].y);
        digest.Add(cells.at[i].z);
    }
    return digest.value;
}

// --- Paths of a hidden enemy, not the memory's own code: 0.2 s steps, any pace up to a sprint

struct Walk
{
    int kind = 0;  // 0 off, 1 round about, 2 to the bot after a while, 3 stands
    float pace = 4.9f;
    float turn = 0.1f;
    int waits = 10;
};

Walk DrawWalk(Dice& dice)
{
    return {dice.Below(4), dice.Between(3.0f, 9.0f), dice.Between(0.0f, 0.4f), dice.Below(40)};
}

void Go(Enemy& enemy, Walk const& walk, World const& world, int step, Dice& dice)
{
    if (walk.kind == 3 || enemy.hide == HR::Hide::Meld)
        return;
    enemy.heading += dice.Between(-walk.turn, walk.turn) + (walk.kind == 1 ? 0.15f : 0.0f);
    if (walk.kind == 2 && step > walk.waits)
        enemy.heading = std::atan2(world.eyes.y - enemy.y, world.eyes.x - enemy.x);
    enemy.x += std::cos(enemy.heading) * walk.pace * 0.2f;
    enemy.y += std::sin(enemy.heading) * walk.pace * 0.2f;
}

Enemy DrawEnemy(Dice& dice, std::uint64_t guid)
{
    static constexpr std::array<std::uint8_t, 4> CLASSES{HR::ROGUE, HR::DRUID, HR::MAGE, 5};
    Enemy enemy;
    enemy.guid = guid;
    enemy.playerClass = CLASSES[dice.Below(4)];
    enemy.race = enemy.playerClass == 5 ? HR::NIGHT_ELF : 1;
    enemy.level = static_cast<std::uint8_t>(78 + dice.Below(5));
    enemy.x = dice.Between(-25.0f, 25.0f);
    enemy.y = dice.Between(-25.0f, 25.0f);
    enemy.heading = dice.Between(-PI, PI);
    enemy.healthPct = dice.Between(10.0f, 100.0f);
    enemy.fights = dice.Chance(0.7f);
    return enemy;
}

void Hides(Enemy& enemy, HR::Hide hide, std::uint32_t nowMs, Dice& dice)
{
    enemy.hide = hide;
    enemy.hidMs = nowMs;
    enemy.stealth = TypicalStealth(enemy, hide) + dice.Below(41) - 20;
}

void DrawWalls(World& world, Dice& dice)
{
    for (int i = dice.Below(4); i > 0; --i)
    {
        float const x = dice.Between(-15.0f, 15.0f), y = dice.Between(-15.0f, 15.0f);
        float const angle = dice.Between(-PI, PI), half = dice.Between(1.0f, 6.0f);
        world.walls.push_back({x - half * std::cos(angle), y - half * std::sin(angle), x + half * std::cos(angle),
                               y + half * std::sin(angle)});
    }
}

// --- hidden-blind

struct BlindCounts
{
    int pairs = 0;
    int records = 0;
    int learned = 0;
    int redrawn = 0;
    long steps = 0;
    double apart = 0.0;
};

constexpr int BLIND_SEEN = 8;     // steps of 0.2 s in which both worlds are one
constexpr int BLIND_STEPS = 160;  // 32 s: past the record's end

void HiddenBlind(int pairs, BlindCounts& counts)
{
    for (std::uint32_t seed = 1; counts.pairs < pairs; ++seed)
    {
        Dice dice(seed);
        World world;
        world.eyes.level = 80;
        world.eyes.facing = dice.Between(-PI, PI);
        world.framed = dice.Chance(0.5f);
        DrawWalls(world, dice);
        Enemy seen = DrawEnemy(dice, 1000 + seed);
        HR::Hide const hide = HR::HideBy(seen.playerClass, seen.race);
        Walk const before = DrawWalk(dice);
        bool const acts = dice.Chance(0.7f);
        float const botPace = dice.Chance(0.5f) ? 0.0f : 5.0f;
        float const botTurn = dice.Between(-0.1f, 0.1f);

        // The bot's own way, the same in both worlds
        std::vector<World> track;
        World at = world;
        for (int step = 0; step < BLIND_SEEN + BLIND_STEPS; ++step)
        {
            at.eyes.facing += botTurn;
            at.eyes.x += std::cos(at.eyes.facing) * botPace * 0.2f;
            at.eyes.y += std::sin(at.eyes.facing) * botPace * 0.2f;
            track.push_back(at);
        }
        auto const msOf = [](int step) { return 10000u + 200u * static_cast<std::uint32_t>(step); };

        std::vector<Enemy> common;
        for (int step = 0; step < BLIND_SEEN; ++step)
        {
            Go(seen, before, track[step], step, dice);
            common.push_back(seen);
        }
        Hides(seen, hide, msOf(BLIND_SEEN) - 100, dice);

        // World A runs until its enemy is noticed; B's is drawn until it is not noticed before that
        auto const draw = [&](std::uint32_t pathSeed, int until, std::vector<Enemy>& path)
        {
            Dice own(pathSeed);
            Enemy enemy = seen;
            enemy.stealth = TypicalStealth(enemy, hide) + own.Below(41) - 20;
            enemy.heading = own.Between(-PI, PI);
            Walk const walk = DrawWalk(own);
            int const dies = own.Chance(0.3f) ? own.Below(100) : BLIND_STEPS;
            path.clear();
            for (int step = 0; step < until; ++step)
            {
                Go(enemy, walk, track[BLIND_SEEN + step], step, own);
                enemy.healthPct = own.Between(1.0f, 100.0f);
                enemy.z = own.Between(-9.0f, 9.0f);
                enemy.dead = step >= dies;
                if (ServerShows(track[BLIND_SEEN + step], enemy, msOf(BLIND_SEEN + step)))
                    return step;
                path.push_back(enemy);
            }
            return until;
        };
        std::vector<Enemy> pathA, pathB;
        int const until = draw(seed * 1000, BLIND_STEPS, pathA);
        if (until < 3)
            continue;
        int tries = 1;
        while (tries < 200 && draw(seed * 1000 + static_cast<std::uint32_t>(tries), until, pathB) < until)
            ++tries;
        if (tries == 200)
            continue;
        counts.redrawn += tries > 1;

        std::array<HR::Memory, 2> memories;
        std::vector<HR::EnemyKey> const keys{HR::EnemyKey::Of(seen.guid)};
        std::uint32_t learntMs = 0;
        int const calledAt = dice.Chance(0.3f) ? BLIND_SEEN + dice.Below(100) : -1;
        bool same = true;
        bool recorded = false;
        bool learned = false;
        for (int step = 0; step < BLIND_SEEN + until && same; ++step)
        {
            World const& now = track[step];
            std::uint32_t const nowMs = msOf(step);
            HR::Around const around{{now.eyes.x, now.eyes.y}, true, {5.0f, 15.0f}};
            bool const learns = nowMs - learntMs >= HR::LEARN_MS;
            if (learns)
                learntMs = nowMs;
            std::array<Digest, 2> digests;
            for (int w = 0; w < 2; ++w)
            {
                HR::Memory& memory = memories[w];
                Enemy const& enemy = step < BLIND_SEEN ? common[step] : (w ? pathB : pathA)[step - BLIND_SEEN];
                digests[w].Add(HR::See(memory, LookAt(now, enemy, nowMs), BOT, nowMs));
                if (step == BLIND_SEEN - 1 && acts)
                    HR::Act(memory, LookAt(now, enemy, nowMs), hide, nowMs);
                std::array<HR::Change, HR::CHANGES_MAX> rows{};
                std::size_t const count = HR::Advance(memory, around, nowMs, rows);
                for (std::size_t i = 0; i < count; ++i)
                    digests[w].Add(rows[i]);
                HR::Sample told;
                digests[w].Add(std::uint64_t{HR::CallDue(memory, LookAt(now, enemy, nowMs), nowMs, told)});
                digests[w].Add(told.x);
                if (step == calledAt)
                {
                    digests[w].Add(
                        HR::Told(memory, {keys[0], seen.playerClass, 80, 3.0f, -9.0f, 0.0f, nowMs - 2000}, BOT, nowMs));
                    HR::NoteEvidence(memory, 99, nowMs);
                }
                if (learns)
                {
                    HR::Cells const cells = HR::CellsToAsk(memory, now.eyes, nowMs);
                    HR::NotSeen(memory, now.eyes, cells, AskRays(now, cells), nowMs);
                }
                digests[w].Add(Answers(memory, now, keys, nowMs));
                for (std::size_t i = 0; i < memory.watchCount; ++i)
                    digests[w].Add(memory.watches[i]);
            }
            same = digests[0].value == digests[1].value;
            ++counts.steps;
            recorded |= !memories[0].records.empty();
            learned |= !memories[0].records.empty() && memories[0].records[0].left < HR::PLACES;
        }
        Check(1, same, "different true paths behind the same looks give different answers");
        ++counts.pairs;
        counts.records += recorded;
        counts.learned += learned;
        counts.apart += std::hypot(pathA.back().x - pathB.back().x, pathA.back().y - pathB.back().y);
    }
}

// --- Behind a wall: the moment of hiding is not the bot's to know

void Moment(int pairs)
{
    for (std::uint32_t seed = 1; seed <= static_cast<std::uint32_t>(pairs); ++seed)
    {
        Dice dice(seed + 90000);
        World world;
        world.eyes.level = 80;
        world.eyes.facing = dice.Between(-PI, PI);
        Enemy enemy = DrawEnemy(dice, 5000 + seed);
        enemy.x = dice.Between(12.0f, 40.0f);
        enemy.y = 0.0f;
        world.walls.push_back({6.0f, 0.5f, 6.0f, 30.0f});
        std::array<int, 2> const hidAt{3 + dice.Below(20), 24 + dice.Below(40)};
        std::array<HR::Memory, 2> memories;
        HR::EnemyKey const key = HR::EnemyKey::Of(enemy.guid);
        bool equal = true;
        bool none = true;
        bool made = false;
        for (int step = 0; step < 110; ++step)
        {
            std::uint32_t const nowMs = 10000 + 200 * static_cast<std::uint32_t>(step);
            enemy.y = step ? 12.0f + 0.05f * static_cast<float>(step) : 0.0f;
            for (int w = 0; w < 2; ++w)
            {
                Enemy each = enemy;
                if (step >= hidAt[w])
                    Hides(each, HR::HideBy(each.playerClass, each.race), nowMs, dice);
                HR::See(memories[w], LookAt(world, each, nowMs), BOT, nowMs);
                std::array<HR::Change, HR::CHANGES_MAX> rows{};
                HR::Advance(memories[w], {{0.0f, 0.0f}, true, {-5.0f, 5.0f}}, nowMs, rows);
                none &= HR::Latest(memories[w]) == nullptr;
            }
            if (step < hidAt[1])
                continue;
            made |= !memories[1].records.empty();
            equal &= Answers(memories[0], world, {key}, nowMs) == Answers(memories[1], world, {key}, nowMs);
        }
        Check(16, equal, "the record tells when an enemy behind a wall hid");
        Check(16, none, "an unnoticed loss is offered to the search");
        Check(0, made, "the wall case made no record");
    }
}

// --- What eyes may teach: asked of every place that goes, with the test's own reckoning

float MayNotice(World const& world, HR::Record const& record, float lossYards, std::uint32_t nowMs)
{
    if (record.hide == HR::Hide::Invisible)
        return 0.0f;
    Enemy typical;
    typical.level = record.level;
    float yards = world.eyes.reach;
    if (record.hide != HR::Hide::Vanish || nowMs - record.lostMs >= 10000)
        yards = std::clamp(0.3f * static_cast<float>(30 + 5 * (world.eyes.level - 1) + world.eyes.detect -
                                                     TypicalStealth(typical, record.hide)) +
                               world.eyes.reach,
                           world.eyes.reach, 30.0f);
    if (world.eyes.seesStealth)
        yards = 30.0f;
    return std::min(yards, lossYards);
}

// How near it may have stood when the eyes missed it: it ran since the last look, but not into the bot's reach
float LossYards(float yards, std::uint32_t gapMs)
{
    return std::max(yards - 7.0f * static_cast<float>(gapMs) / 1000.0f, std::min(yards, 1.5f));
}

void CheckTaken(World const& world, HR::Record const& before, HR::Record const& after, float lossYards,
                std::uint32_t nowMs)
{
    float const may = MayNotice(world, before, lossYards, nowMs);
    bool ok = true;
    bool hideOk = true;
    for (std::size_t i = 0; i < HR::PLACES; ++i)
    {
        if (before.places.gone[i] || !after.places.gone[i])
            continue;
        float const x = before.places.x[i], y = before.places.y[i];
        float const yards = BotYards(world, x, y);
        float const middleX = (std::floor(x / 3.0f) + 0.5f) * 3.0f, middleY = (std::floor(y / 3.0f) + 0.5f) * 3.0f;
        ok &= yards < may + 0.001f && (InFront(world, x, y) || yards < world.eyes.reach + 0.001f) &&
              Clear(world, middleX, middleY);
        if (before.hide == HR::Hide::Invisible)
            hideOk = false;
        if (before.hide == HR::Hide::Vanish && nowMs - before.lostMs < 10000 && !world.eyes.seesStealth)
            hideOk &= yards < world.eyes.reach + 0.001f;
    }
    Check(6, ok, "eyes took a place they could not see");
    Check(7, hideOk, "eyes took a place of an enemy that no eyes find");
}

void Learn(HR::Memory& memory, World const& world, float lossYards, std::uint32_t nowMs)
{
    std::vector<HR::Record> const before = memory.records;
    HR::Cells const cells = HR::CellsToAsk(memory, world.eyes, nowMs);
    HR::NotSeen(memory, world.eyes, cells, AskRays(world, cells), nowMs);
    for (std::size_t r = 0; r < before.size(); ++r)
        CheckTaken(world, before[r], memory.records[r], lossYards, nowMs);
}

// It hides in plain view, in front of the bot: that the bot lost it there proves its eyes reach less far
void LostInFront()
{
    for (HR::Hide hide : {HR::Hide::Stealth, HR::Hide::Meld, HR::Hide::Vanish})
        for (float yards : {1.8f, 3.0f, 4.0f, 6.0f})
            for (std::uint32_t gapMs : {0u, 200u})
            {
                Dice dice(7);
                World world;
                world.eyes.level = 80;
                Enemy enemy;
                enemy.guid = 77;
                enemy.playerClass = hide == HR::Hide::Vanish ? HR::ROGUE : hide == HR::Hide::Stealth ? HR::DRUID : 5;
                enemy.race = HR::NIGHT_ELF;
                enemy.x = yards;
                HR::Memory memory;
                HR::See(memory, LookAt(world, enemy, 1000), BOT, 1000);
                HR::Act(memory, LookAt(world, enemy, 1100), hide, 1100);
                Hides(enemy, hide, 1100, dice);
                enemy.stealth = 1000;
                std::uint32_t const nowMs = 1100 + gapMs;
                HR::See(memory, LookAt(world, enemy, nowMs), BOT, nowMs);
                if (!Check(3, memory.records.size() == 1, "a loss in sight made no record"))
                    continue;
                Learn(memory, world, LossYards(yards, gapMs), nowMs);
                bool const intoReach = yards < 2.9f && gapMs;  // some of its places are where any eyes notice it
                Check(6, memory.records[0].placed && (intoReach || memory.records[0].left == HR::PLACES),
                      "a loss in front of the bot took places of its own record");
            }
}

// --- Random fights: up to eight enemies that hide and come back, every invariant asked at each step

struct FightCounts
{
    long made = 0;
    long placeless = 0;
    long replaced = 0;
    long told = 0;
    long taken = 0;
    long best = 0;
};

// What the bot could know of one enemy, kept beside the memory
struct Book
{
    bool sight = false;    // in sight since its last loss
    bool inSight = false;  // the last look that perceived it was in sight
    HR::Sample last;
    float yards = 0.0f;
    bool front = false;
    bool known = false;  // perceived at knownMs
    std::uint32_t knownMs = 0;
    float lossYards = HR::NO_YARDS;

    void Note(HR::Look const& look, std::uint32_t nowMs)
    {
        known = true;
        knownMs = nowMs;
        inSight = look.inSight;
        if (!look.inSight)
            return;
        sight = true;
        last = look.at;
        yards = look.yards;
        front = look.front;
    }
};

void CheckBest(HR::Record const& record, World const& world, std::uint8_t intents)
{
    auto const castable = [&world](float x, float y) { return BotYards(world, x, y) < 20.0f && Clear(world, x, y); };
    HR::Best const best = HR::BestPlace(record, 8.0f, intents, castable);
    // The candidates again, by the design's words: every k-th place left of the largest shares, at most 24
    HR::Shares const shares = HR::StartShares(record.occasion);
    std::vector<HR::Point> places;
    for (std::size_t i = 0; i < HR::PLACES; ++i)
    {
        std::size_t const intent = static_cast<std::size_t>(record.places.intent[i]);
        int before = 0;
        for (std::size_t other = 0; other < shares.size(); ++other)
            before += shares[other] > shares[intent] || (shares[other] == shares[intent] && other < intent);
        if (!record.places.gone[i] && before < intents)
            places.push_back({record.places.x[i], record.places.y[i]});
    }
    std::size_t step = 1;
    while ((places.size() + step - 1) / step > 24)
        ++step;
    std::size_t most = 0;
    for (std::size_t c = 0; c < places.size(); c += step)
    {
        std::size_t held = 0;
        for (HR::Point const& place : places)
            held += std::hypot(place.x - places[c].x, place.y - places[c].y) < 8.0f;
        if (castable(places[c].x, places[c].y))
            most = std::max(most, held);
    }
    Check(13, !best.found || castable(best.x, best.y), "the best place cannot be cast at");
    Check(13, best.found == (most > 0) && std::fabs(best.share * record.left - static_cast<float>(most)) <= 1.01f,
          "a spot it tried holds more");
}

void CheckRecords(HR::Memory const& memory, World const& world, std::uint32_t nowMs)
{
    Check(11, memory.records.size() <= 4 && memory.watchCount <= 8, "the memory is over its bounds");
    float nearest = HR::NO_YARDS;
    for (std::size_t slot = 0; slot < memory.records.size(); ++slot)
    {
        HR::Record const& record = memory.records[slot];
        std::uint32_t const age = nowMs - record.lostMs;
        Check(10, age < 30000 && (!record.placed || age < 18000), "a record outlives its end");
        std::uint64_t const guid = HR::RecalledGuid(memory, slot);
        Check(15, guid >> 48 == 0xffff && !(HR::EnemyKey::Of(guid) == record.key), "a unit's guid leaves the memory");
        Check(15, HR::Recall(memory, record.key, nowMs)->guid == guid, "a recalled enemy has its slot's guid");
        if (!record.placed)
        {
            Check(9, record.disc.radius == 0.0f && record.disc.x == 0.0f && record.left == 0,
                  "a record without a place has a disc");
            continue;
        }
        nearest = std::min(nearest, std::max(0.0f, BotYards(world, record.disc.x, record.disc.y) - record.disc.radius));
        float const pace = record.hide == HR::Hide::Meld ? 0.0f : record.hide == HR::Hide::Invisible ? 7.0f : 5.635f;
        float const gap = static_cast<float>(record.lostMs - record.last.ms) / 1000.0f;
        float bound = 7.0f * gap + pace * static_cast<float>(age) / 1000.0f + 0.01f;
        if (record.source == HR::Source::Told)
            bound += 10.0f;
        bool near = true;
        for (std::size_t i = 0; i < HR::PLACES; ++i)
            near &= record.places.gone[i] ||
                    std::hypot(record.places.x[i] - record.last.x, record.places.y[i] - record.last.y) <= bound;
        Check(8, near, "a place is farther off than the enemy could be");
    }
    Check(9, HR::YardsTo(memory, world.eyes.x, world.eyes.y) == nearest, "a record without a place answers in yards");
}

void CheckMade(HR::Memory const& memory, std::vector<HR::Record> const& before, HR::Record const& made,
               Book const& book, World const& world, std::uint32_t nowMs)
{
    Check(3, book.sight, "a record of an enemy that was never in sight");
    Check(2,
          made.last.x == book.last.x && made.last.y == book.last.y && made.last.ms == book.last.ms &&
              made.last.healthPct == book.last.healthPct,
          "a record's place is not the last look in sight");
    Check(16, made.noticed == (book.inSight || world.framed) && (made.noticed || made.lostMs == made.last.ms),
          "an unnoticed loss uses its moment");
    if (before.size() < 4)
        return;
    std::vector<HR::Record> all = before;
    all.push_back(made);
    HR::Record const oldest = *std::min_element(all.begin(), all.end(),
                                                [nowMs](HR::Record const& a, HR::Record const& b) {
                                                    return a.lostMs != b.lostMs
                                                               ? nowMs - a.lostMs > nowMs - b.lostMs
                                                               : a.key.RawForWriter() < b.key.RawForWriter();
                                                });
    Check(11, !HR::FindRecord(memory, oldest.key), "a fifth record did not replace the oldest");
}

void Fights(int count, std::uint32_t startMs, FightCounts& counts)
{
    for (int seed = 1; seed <= count; ++seed)
    {
        Dice dice(static_cast<std::uint32_t>(seed) + 40000);
        World world;
        world.eyes.level = static_cast<std::uint8_t>(76 + dice.Below(9));
        world.eyes.facing = dice.Between(-PI, PI);
        world.eyes.detect = dice.Chance(0.2f) ? 40 : 0;
        world.eyes.seesStealth = dice.Chance(0.05f);
        world.framed = dice.Chance(0.4f);
        DrawWalls(world, dice);
        std::vector<Enemy> enemies;
        std::vector<Walk> walks;
        std::vector<HR::EnemyKey> keys;
        for (int i = 1 + dice.Below(8); i > 0; --i)
        {
            enemies.push_back(DrawEnemy(dice, 100 + static_cast<std::uint64_t>(i)));
            walks.push_back(DrawWalk(dice));
            keys.push_back(HR::EnemyKey::Of(enemies.back().guid));
        }
        std::vector<Book> books(enemies.size());
        HR::Memory memory;
        HR::Memory other;  // the same looks in another order
        int const allHide = 10 + dice.Below(60);
        std::uint32_t learntMs = 0;
        for (int step = 0; step < 220; ++step)
        {
            std::uint32_t const nowMs = startMs + 200 * static_cast<std::uint32_t>(step);
            world.eyes.facing += dice.Between(-0.3f, 0.3f);
            world.eyes.x += std::cos(world.eyes.facing) * 0.6f;
            world.eyes.y += std::sin(world.eyes.facing) * 0.6f;
            for (std::size_t e = 0; e < enemies.size(); ++e)
            {
                Enemy& enemy = enemies[e];
                if (enemy.dead)
                    continue;
                if (enemy.hide == HR::Hide::None)
                {
                    if (dice.Chance(step == allHide ? 0.9f : 0.015f))
                    {
                        HR::Hide const hide = HR::HideBy(enemy.playerClass, enemy.race);
                        HR::Look const look = LookAt(world, enemy, nowMs - 100);
                        if (look.perceived && look.inSight)
                        {
                            HR::Act(memory, look, hide, nowMs - 100);
                            HR::Act(other, look, hide, nowMs - 100);
                            books[e].Note(look, nowMs - 100);
                        }
                        Hides(enemy, hide, nowMs - 100, dice);
                    }
                }
                else if (dice.Chance(0.01f))
                    enemy.hide = HR::Hide::None;
                else if (dice.Chance(0.002f))
                    enemy.dead = true;
                Go(enemy, walks[e], world, step, dice);
            }

            // As SeeAll does it, but asked after each look: those it perceives first
            std::vector<std::size_t> order;
            for (bool shown : {true, false})
                for (std::size_t e = 0; e < enemies.size(); ++e)
                    if (ServerShows(world, enemies[e], nowMs) == shown)
                        order.push_back(e);
            for (std::size_t e : order)
            {
                HR::Look const look = LookAt(world, enemies[e], nowMs);
                std::vector<HR::Record> const before = memory.records;
                bool const had = HR::FindRecord(memory, look.key) != nullptr;
                HR::Change const change = HR::See(memory, look, BOT, nowMs);
                HR::Record const* const record = HR::FindRecord(memory, look.key);
                if (look.perceived)
                {
                    Check(4, had || !record, "a perceived enemy made a record");
                    Check(10, !had || !record, "a found enemy's record stays");
                    books[e].Note(look, nowMs);
                    if (look.dead)
                        books[e] = {};
                    continue;
                }
                Check(5, !had || record, "an enemy that is not perceived ended its record");
                if (!had && change.what == HR::What::Made)
                {
                    ++counts.made;
                    counts.placeless += !record->placed;
                    CheckMade(memory, before, *record, books[e], world, nowMs);
                    books[e].lossYards = books[e].inSight && books[e].front
                                             ? LossYards(books[e].yards, nowMs - books[e].last.ms)
                                             : HR::NO_YARDS;
                }
                Check(3, had || !record || change.what == HR::What::Made, "a record without a row");
                books[e].sight = false;
                books[e].inSight = false;
            }
            // The other way round, those it does not perceive first
            std::vector<HR::Look> looks;
            for (auto e = order.rbegin(); e != order.rend(); ++e)
                looks.push_back(LookAt(world, enemies[*e], nowMs));
            HR::SeeAll(other, looks, BOT, nowMs, [](HR::Look const&, HR::Change const&) {});

            HR::Around const around{{world.eyes.x, world.eyes.y}, dice.Chance(0.8f), {8.0f, 8.0f}};
            std::array<HR::Change, HR::CHANGES_MAX> rows{};
            std::size_t const ended = HR::Advance(memory, around, nowMs, rows);
            HR::Advance(other, around, nowMs, rows);
            for (std::size_t i = 0; i < ended; ++i)
                counts.replaced += rows[i].what == HR::What::Replaced;
            CheckRecords(memory, world, nowMs);

            if (dice.Chance(0.01f))
            {
                std::size_t const e = static_cast<std::size_t>(dice.Below(static_cast<int>(enemies.size())));
                std::uint32_t const age = static_cast<std::uint32_t>(dice.Below(6000));
                HR::Call const call{keys[e], enemies[e].playerClass, 80, 4.0f, -6.0f, 0.0f, nowMs - age};
                bool const lawful = age >= 2000 && (!books[e].known || nowMs - books[e].knownMs > age);
                std::uint64_t const was = Answers(memory, world, keys, nowMs);
                bool const made = HR::Told(memory, call, BOT, nowMs).what == HR::What::Made;
                HR::Told(other, call, BOT, nowMs);
                Check(12, lawful || (!made && was == Answers(memory, world, keys, nowMs)),
                      "a call too early or older than the own look changed something");
                counts.told += made;
                if (made)
                    books[e].lossYards = HR::NO_YARDS;
            }

            if (nowMs - learntMs >= HR::LEARN_MS)
            {
                learntMs = nowMs;
                std::vector<HR::Record> const before = memory.records;
                HR::Cells const cells = HR::CellsToAsk(memory, world.eyes, nowMs);
                Check(6, cells.count <= 4, "a learning step asks more than four rays");
                HR::NotSeen(memory, world.eyes, cells, AskRays(world, cells), nowMs);
                for (std::size_t r = 0; r < before.size(); ++r)
                {
                    std::size_t const e =
                        static_cast<std::size_t>(std::find(keys.begin(), keys.end(), before[r].key) - keys.begin());
                    CheckTaken(world, before[r], memory.records[r], books[e].lossYards, nowMs);
                    counts.taken += before[r].left - memory.records[r].left;
                }
                HR::Cells const again = HR::CellsToAsk(other, world.eyes, nowMs);
                HR::NotSeen(other, world.eyes, again, AskRays(world, again), nowMs);
            }
            Check(14, Answers(memory, world, keys, nowMs) == Answers(other, world, keys, nowMs),
                  "the order of a step's looks changed an answer");
            if (HR::Record const* const latest = HR::Latest(memory); latest && step % 5 == 0)
            {
                ++counts.best;
                for (std::uint8_t intents : {std::uint8_t{1}, std::uint8_t{2}, std::uint8_t{4}})
                    CheckBest(*latest, world, intents);
            }
        }
    }
}

// --- Examples

bool Near(float a, float b, float within = 0.001f) { return std::fabs(a - b) < within; }

std::array<int, 4> IntentCounts(HR::Record const& record)
{
    std::array<int, 4> counts{};
    for (HR::Intent intent : record.places.intent)
        ++counts[static_cast<std::size_t>(intent)];
    return counts;
}

void Step(HR::Memory& memory, HR::Around const& around, std::uint32_t nowMs, std::vector<HR::What>* rows = nullptr)
{
    std::array<HR::Change, HR::CHANGES_MAX> out{};
    std::size_t const count = HR::Advance(memory, around, nowMs, out);
    for (std::size_t i = 0; rows && i < count; ++i)
        rows->push_back(out[i].what);
}

// One enemy lost in sight at 1000 ms
HR::Memory LostOne(std::uint8_t playerClass, std::uint8_t race, HR::Hide hide, float healthPct, bool fights,
                   float x = 5.0f)
{
    World world;
    world.eyes.level = 80;
    Enemy enemy;
    enemy.guid = 77;
    enemy.playerClass = playerClass;
    enemy.race = race;
    enemy.x = x;
    enemy.healthPct = healthPct;
    enemy.fights = fights;
    HR::Memory memory;
    HR::Look look = LookAt(world, enemy, 1000);
    HR::See(memory, look, BOT, 1000);
    if (hide != HR::Hide::None)
        HR::Act(memory, look, hide, 1000);
    look.perceived = false;
    HR::See(memory, look, BOT, 1000);
    return memory;
}

// A free line is what teaches: the same places behind a wall stay
void BehindWall()
{
    World world;
    world.eyes.level = 80;
    Enemy enemy;
    enemy.guid = 77;
    enemy.playerClass = HR::DRUID;
    enemy.x = -0.1f;
    enemy.y = 4.0f;  // lost from the corner of the eye: that proves nothing about the front
    HR::Memory memory;
    HR::Look look = LookAt(world, enemy, 1000);
    HR::See(memory, look, BOT, 1000);
    look.perceived = false;
    HR::See(memory, look, BOT, 1000);
    world.eyes.facing = PI / 2;
    world.walls.push_back({-9.0f, 2.0f, 9.0f, 2.0f});
    Learn(memory, world, HR::NO_YARDS, 1000);
    Check(6, memory.records.size() == 1 && memory.records[0].left == HR::PLACES, "a wall taught the bot");
    world.walls.clear();
    Learn(memory, world, HR::NO_YARDS, 1000);
    Check(6, memory.records.size() == 1 && !memory.records[0].placed, "a free line taught nothing");
}

void Starts()
{
    HR::Around const mate{{0.0f, 0.0f}, true, {0.0f, 15.0f}};
    HR::Around const alone{{0.0f, 0.0f}, false, {}};
    struct Row
    {
        std::uint8_t playerClass, race;
        HR::Hide act;
        float healthPct;
        bool fights;
        HR::Hide hide;
        std::array<int, 4> withMate, without;
        char const* what;
    };
    using enum HR::Hide;
    for (Row const& row : {
             Row{HR::ROGUE, 1, Vanish, 80, true, Vanish, {45, 38, 26, 19}, {45, 64, 0, 19}, "start: a fight's shares"},
             Row{HR::ROGUE,
                 1,
                 None,
                 80,
                 true,
                 Vanish,
                 {45, 38, 26, 19},
                 {45, 64, 0, 19},
                 "start: a rogue's unseen act"},
             Row{HR::DRUID, 4, None, 20, true, Stealth, {77, 19, 13, 19}, {77, 32, 0, 19}, "start: hurt"},
             Row{HR::DRUID, 1, Stealth, 80, false, Stealth, {26, 57, 26, 19}, {26, 83, 0, 19}, "start: before a fight"},
             Row{HR::MAGE, 4, None, 20, true, Invisible, {77, 13, 12, 26}, {77, 25, 0, 26}, "start: an invisible mage"},
             Row{5, HR::NIGHT_ELF, None, 20, true, Meld, {0, 0, 0, 128}, {0, 0, 0, 128}, "start: a night elf melds"},
         })
    {
        for (bool hasMate : {true, false})
        {
            HR::Memory memory = LostOne(row.playerClass, row.race, row.act, row.healthPct, row.fights);
            if (!Check(0, memory.records.size() == 1, "start: a record"))
                continue;
            Step(memory, hasMate ? mate : alone, 1500);
            std::array<int, 4> const counts = IntentCounts(memory.records[0]);
            Check(0, memory.records[0].hide == row.hide && counts == (hasMate ? row.withMate : row.without), row.what);
            Check(0, std::is_sorted(memory.records[0].places.intent.begin(), memory.records[0].places.intent.end()),
                  "start: the intents lie in blocks");
        }
    }
    HR::Memory const cannot = LostOne(1, 1, HR::Hide::None, 80, true);
    Check(3, cannot.records.empty() && !cannot.watchCount, "an enemy that cannot hide is not watched");
    HR::Memory const potion = LostOne(1, 1, HR::Hide::Invisible, 80, true);
    Check(0, potion.records.size() == 1 && potion.records[0].hide == HR::Hide::Invisible, "a potion hides any class");
    Check(3, LostOne(HR::ROGUE, 1, HR::Hide::None, 80, true, 61.0f).records.empty(), "lost past 60 yd");
}

void Ranges()
{
    HR::Eyes eyes;
    eyes.level = 80;
    HR::Record record;
    record.level = 80;
    record.lostMs = 1000;
    record.hide = HR::Hide::Stealth;
    Check(6, Near(HR::NoticeYards(eyes, record, 1000), 4.5f), "stealth is noticed at 4.5 yd");
    record.hide = HR::Hide::Meld;
    Check(6, Near(HR::NoticeYards(eyes, record, 1000), 9.0f), "a meld is noticed at 9 yd");
    record.hide = HR::Hide::Vanish;
    Check(7, Near(HR::NoticeYards(eyes, record, 10999), 1.5f) && Near(HR::NoticeYards(eyes, record, 11000), 4.5f),
          "a vanish is noticed within the reach for 10 s, then as stealth");
    record.hide = HR::Hide::Invisible;
    Check(7, HR::NoticeYards(eyes, record, 60000) < 0.0f, "no eyes find an invisible enemy");
    record.hide = HR::Hide::Stealth;
    eyes.detect = 500;
    Check(6, Near(HR::NoticeYards(eyes, record, 1000), 30.0f), "never farther than 30 yd");
    eyes.detect = 0;
    eyes.level = 70;
    Check(6, Near(HR::NoticeYards(eyes, record, 1000), 1.5f), "never less than the reach");
    record.blindYards = 1.0f;
    Check(6, Near(HR::NoticeYards(eyes, record, 1000), 1.0f), "never more than it was lost at");
}

void Ends()
{
    HR::Around const around{{0.0f, 0.0f}, false, {}};
    HR::EnemyKey const key = HR::EnemyKey::Of(77);
    HR::Memory memory = LostOne(HR::ROGUE, 1, HR::Hide::Vanish, 80, true);
    std::vector<HR::What> rows;
    Step(memory, around, 18999, &rows);
    Check(10, rows.empty() && HR::Recall(memory, key, 18999)->placed, "placed until 18 s");
    Check(0, HR::HoldsRest(memory, 0.0f, 0.0f) && !HR::HoldsRest(memory, 200.0f, 0.0f), "a hidden enemy holds a rest");
    Step(memory, around, 19000, &rows);
    Check(10, rows == std::vector{HR::What::Lapsed} && !HR::Recall(memory, key, 19000)->placed, "lapsed at 18 s");
    Check(9, HR::YardsTo(memory, 0.0f, 0.0f) == HR::NO_YARDS && !HR::Latest(memory), "no place, no answer");
    Step(memory, around, 31000, &rows);
    Check(10, rows == std::vector{HR::What::Lapsed, HR::What::Gone} && !HR::Recall(memory, key, 31000), "gone at 30 s");

    memory = LostOne(HR::ROGUE, 1, HR::Hide::Vanish, 80, true);
    rows.clear();
    HR::AreaEmpty(memory, 5.0f, 0.0f, 8.0f);
    Check(9, !HR::Recall(memory, key, 1000)->placed && HR::YardsTo(memory, 5.0f, 0.0f) == HR::NO_YARDS,
          "an area over every place empties the record");
    Step(memory, around, 1200, &rows);
    Step(memory, around, 1400, &rows);
    Check(0, rows == std::vector{HR::What::Empty}, "empty is told once");
    HR::Clear(memory, HR::EnemyKey::Of(78));
    Check(0, memory.records.size() == 1, "another duel's end clears nothing");
    HR::Clear(memory, key);
    Check(0, memory.records.empty() && !memory.watchCount, "a duel's end clears its enemy");

    HR::NoteEvidence(memory, 5, 2000);
    HR::NoteEvidence(memory, 5, 9000);
    Step(memory, around, 16999);
    Check(0, memory.evidence.mate == 5, "evidence holds");
    Step(memory, around, 17000);
    Check(0, memory.evidence.mate == 0, "evidence ends 15 s after its first note");
}

// What a judgement may read of an enemy in the fight: the unit, the record or nothing (INTERFACE.md 2.11)
void Judgements()
{
    HR::Around const around{{0.0f, 0.0f}, false, {}};
    HR::EnemyKey const key = HR::EnemyKey::Of(77);
    HR::Memory memory = LostOne(HR::ROGUE, 1, HR::Hide::Vanish, 42, true);
    auto const by = [&](HR::EnemyKey asked, bool perceived, std::uint32_t nowMs)
    { return HR::Judge(&memory, asked, perceived, nowMs).by; };

    HR::Judged const hidden = HR::Judge(&memory, key, false, 1200);
    Check(0, hidden.by == HR::Answer::Recalled && hidden.recalled.healthPct == 42.0f, "judge: the last look's health");
    Check(0, hidden.recalled.disc.x == memory.records[0].disc.x && hidden.recalled.disc.y == memory.records[0].disc.y,
          "judge: the disc's centre");
    Check(0, by(key, true, 1200) == HR::Answer::Live, "judge: a perceived enemy is itself, its record not ended yet");
    Check(0, by(HR::EnemyKey::Of(78), false, 1200) == HR::Answer::Nothing, "judge: hidden without a record");
    Check(0, by(HR::EnemyKey::Of(78), true, 1200) == HR::Answer::Live, "judge: perceived without a record");
    Check(0,
          HR::Judge(nullptr, key, false, 1200).by == HR::Answer::Nothing &&
              HR::Judge(nullptr, key, true, 1200).by == HR::Answer::Live,
          "judge: no store");

    // The end after the lapse: a rest begins again, a judgement knows only that it is in the fight
    Step(memory, around, 18999);
    Check(0, by(key, false, 18999) == HR::Answer::Recalled && HR::HoldsRest(memory, 0.0f, 0.0f),
          "judge: the record answers until 18 s");
    Step(memory, around, 19000);
    Check(0, by(key, false, 19000) == HR::Answer::Nothing && !HR::HoldsRest(memory, 0.0f, 0.0f),
          "judge: a record without a place answers nothing and holds no rest");

    memory = LostOne(HR::ROGUE, 1, HR::Hide::Vanish, 80, true);
    HR::Disc const& disc = memory.records[0].disc;
    float const edge = disc.x + disc.radius + HR::REST_YARDS;
    Check(0, HR::HoldsRest(memory, edge - 0.1f, disc.y) && !HR::HoldsRest(memory, edge + 0.1f, disc.y),
          "a rest is held within 40 yd of the disc's edge");
}

// Behind a wall for a while, then the client shows it gone: it could run
void Gaps()
{
    World world;
    world.eyes.level = 80;
    world.framed = true;
    for (std::uint32_t gap : {2000u, 6000u, 6200u})
    {
        world.walls.clear();
        Enemy enemy;
        enemy.guid = 77;
        enemy.x = 10.0f;
        HR::Memory memory;
        HR::See(memory, LookAt(world, enemy, 1000), BOT, 1000);
        world.walls.push_back({5.0f, -5.0f, 5.0f, 5.0f});
        for (std::uint32_t ms = 1200; ms < 1000 + gap; ms += 200)
            HR::See(memory, LookAt(world, enemy, ms), BOT, ms);
        enemy.hide = HR::Hide::Stealth;
        enemy.stealth = 1000;
        HR::See(memory, LookAt(world, enemy, 1000 + gap), BOT, 1000 + gap);
        if (!Check(3, memory.records.size() == 1, "a loss behind a wall makes a record"))
            continue;
        HR::Record const& record = memory.records[0];
        Check(0, record.noticed && record.source == HR::Source::Unseen && record.placed == (gap <= 6000),
              "a gap past 6 s leaves no place");
        Check(9, record.placed || (HR::YardsTo(memory, 10.0f, 0.0f) == HR::NO_YARDS && !HR::Latest(memory)),
              "no place after a long gap, no answer");
        if (gap == 2000)
            Check(0, record.disc.radius > 10.0f && record.disc.radius <= 14.0f, "it ran for the gap");
    }
}

void Fifth()
{
    World world;
    HR::Memory memory;
    std::vector<Enemy> enemies;
    Dice dice(3);
    for (std::uint64_t guid = 5; guid > 0; --guid)
    {
        Enemy enemy;
        enemy.guid = guid;
        enemy.x = 10.0f;
        enemies.push_back(enemy);
        HR::See(memory, LookAt(world, enemy, 1000), BOT, 1000);
    }
    std::vector<HR::What> rows;
    for (std::size_t e = 0; e < enemies.size(); ++e)
    {
        std::uint32_t const nowMs = 1200 + 200 * static_cast<std::uint32_t>(e);
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            if (i == e)
            {
                Hides(enemies[i], HR::Hide::Vanish, nowMs, dice);
                enemies[i].stealth = 1000;
            }
            HR::See(memory, LookAt(world, enemies[i], nowMs), BOT, nowMs);
        }
        Step(memory, {}, nowMs, &rows);
    }
    Check(11,
          memory.records.size() == 4 && !HR::FindRecord(memory, HR::EnemyKey::Of(5)) &&
              HR::FindRecord(memory, HR::EnemyKey::Of(1)) && rows == std::vector{HR::What::Replaced},
          "the fifth replaces the first");
    // Nine at once: the ninth finds no room; one lost for a second gives its room up
    HR::Memory many;
    for (std::uint64_t guid = 1; guid <= 9; ++guid)
        HR::See(many, LookAt(world, Enemy{.guid = guid, .x = 10.0f}, 1000), BOT, 1000);
    Check(11, many.watchCount == 8 && !HR::FindWatch(many, HR::EnemyKey::Of(9)), "nine enemies, eight watches");
    for (std::uint64_t guid = 2; guid <= 9; ++guid)
        HR::See(many, LookAt(world, Enemy{.guid = guid, .x = 10.0f}, 2200), BOT, 2200);
    Check(11,
          many.watchCount == 8 && HR::FindWatch(many, HR::EnemyKey::Of(9)) && !HR::FindWatch(many, HR::EnemyKey::Of(1)),
          "the watch perceived longest ago goes");
}

void Calls()
{
    World world;
    world.eyes.level = 80;
    Enemy enemy;
    enemy.guid = 77;
    enemy.x = 3.0f;
    enemy.hide = HR::Hide::Stealth;
    HR::EnemyKey const key = HR::EnemyKey::Of(77);
    HR::Sample told;
    for (std::uint32_t startMs : {1000u, 0u - 1000u, 0u - 3000u})  // the clock wraps in the wait, and after the call
    {
        HR::Memory caller;
        std::vector<std::uint32_t> calls;
        for (std::uint32_t after = 0; after <= 13000; after += 200)
        {
            HR::Look const look = LookAt(world, enemy, startMs + after);
            HR::See(caller, look, BOT, startMs + after);
            if (HR::CallDue(caller, look, startMs + after, told))
                calls.push_back(after);
        }
        Check(12, calls == std::vector<std::uint32_t>{2000, 12000},
              "a call comes 2 s after the sight, the next sight counts 8 s after a call");
    }

    // It hides deeper or goes behind a wall meanwhile: the caller says where it saw it
    HR::Memory lost;
    HR::Look look = LookAt(world, enemy, 1000);
    HR::See(lost, look, BOT, 1000);
    HR::CallDue(lost, look, 1000, told);
    look = LookAt(world, enemy, 3000);
    look.perceived = false;
    look.at.x = 50.0f;
    HR::See(lost, look, BOT, 3000);
    Check(12, HR::CallDue(lost, look, 3000, told) && told.x == 3.0f && told.ms == 1000, "a call tells of its sight");

    // Without a sight there is no call: behind a wall, not perceived, or a plain enemy it never lost
    for (int without : {0, 1, 2})
    {
        HR::Memory memory;
        World blocked = world;
        Enemy each = enemy;
        if (without == 0)
            blocked.walls.push_back({1.0f, -5.0f, 1.0f, 5.0f});
        if (without == 1)
            each.stealth = 1000;
        if (without == 2)
            each.hide = HR::Hide::None;
        bool called = false;
        for (std::uint32_t ms = 1000; ms <= 9000; ms += 200)
        {
            HR::Look const now = LookAt(blocked, each, ms);
            HR::See(memory, now, BOT, ms);
            called |= HR::CallDue(memory, now, ms, told);
        }
        Check(12, !called, "a call from a caller without a sight");
    }

    // The listener
    HR::Call const call{key, HR::ROGUE, 80, 7.0f, 7.0f, 0.0f, 10000};
    HR::Memory memory;
    Check(12, HR::Told(memory, call, BOT, 11999).what == HR::What::None && memory.records.empty(), "told at once");
    Check(12,
          HR::Told(memory, call, BOT, 12000).what == HR::What::Made && memory.records.size() == 1 &&
              memory.records[0].source == HR::Source::Told && HR::Latest(memory),
          "a call makes a record");
    Check(0, Near(memory.records[0].disc.x, 7.0f, 2.0f) && Near(memory.records[0].disc.radius, 7.0f, 1.0f),
          "a call's places lie round the ally");
    enemy.hide = HR::Hide::None;
    HR::Memory own;
    HR::See(own, LookAt(world, enemy, 10000), BOT, 10000);
    Check(12, HR::Told(own, call, BOT, 12000).what == HR::What::None && own.records.empty(),
          "a call no newer than the own look changes nothing");
}

void Readers()
{
    std::array<HR::Mate, 5> mates{{{0.0f, 0.0f, 90.0f, false},
                                   {5.0f, 0.0f, 40.0f, false},
                                   {9.0f, 0.0f, 100.0f, true},
                                   {3.0f, 0.0f, 0.0f, true},
                                   {60.0f, 0.0f, 10.0f, true}}};
    Check(0, HR::MostExposed(mates, {}) == 2, "exposed: the living healer near");
    mates[2].healer = false;
    Check(0, HR::MostExposed(mates, {}) == 1, "exposed: else the lowest health");
    mates[0].healthPct = 40.0f;
    Check(0, HR::MostExposed(mates, {}) == 0, "exposed: else the nearest");
    Check(0, HR::MostExposed({}, {}) == 0, "exposed: nobody");
    HR::Memory memory = LostOne(HR::ROGUE, 1, HR::Hide::Vanish, 80, true, 10.0f);
    Check(0, Near(HR::LikelyAngle(memory.records[0], 10.0f, 10.0f), -PI / 2, 0.1f), "guard: faces the places near");
    Check(0, Near(HR::LikelyAngle(memory.records[0], 10.0f, 50.0f), -PI / 2, 0.1f), "guard: else the disc");
    HR::Best const best = HR::BestPlace(memory.records[0], 8.0f, 4, [](float, float) { return true; });
    Check(13, best.found && Near(best.share, 1.0f), "the first circle holds all");
    Check(13, !HR::BestPlace(memory.records[0], 8.0f, 4, [](float, float) { return false; }).found,
          "nothing castable, no place");
}

// The writer's step (HiddenMemory.cpp, VP10): looks of 0.2 s, two rays, the hook at the cast. A runner's record lies at
// the cast's place with the hook, within a step's way without it; a loss is told once, record or not
void WriterSteps()
{
    for (bool hook : {true, false})
        for (float offset = 0.0f; offset < 200.0f; offset += 25.0f)
        {
            World world;
            world.eyes.level = 80;
            Enemy enemy;
            enemy.guid = 77;
            enemy.playerClass = HR::ROGUE;
            enemy.x = 12.0f;
            HR::Memory memory;
            std::uint32_t lastStepMs = 1000;
            int losses = 0;
            float const startY = -7.0f;
            std::uint32_t const castMs = 2000 + static_cast<std::uint32_t>(offset);
            auto const go = [&](std::uint32_t ms)
            { enemy.y = startY + 7.0f * static_cast<float>(ms - 1000) / 1000.0f; };
            go(castMs);
            float const castY = enemy.y;
            for (std::uint32_t ms = 1000; ms <= 3000; ms += 200)
            {
                if (ms > castMs && enemy.hide == HR::Hide::None)
                {
                    go(castMs);
                    if (hook)
                        HR::Act(memory, LookAt(world, enemy, castMs), HR::Hide::Vanish, castMs);
                    enemy.hide = HR::Hide::Vanish;
                    enemy.hidMs = castMs;
                    enemy.stealth = 415;
                }
                go(ms);
                HR::Look const look = LookAt(world, enemy, ms);
                losses += HR::LostNow(memory, look, lastStepMs);
                HR::SeeAll(memory, std::span(&look, 1), BOT, ms, [](HR::Look const&, HR::Change const&) {});
                lastStepMs = ms;
            }
            Check(0, losses == 1, "writer: a loss is told once");
            if (!Check(2, memory.records.size() == 1, "writer: a runner that hides leaves a record"))
                continue;
            HR::Record const& record = memory.records[0];
            Check(2, Near(record.last.y, castY, hook ? 0.001f : 1.41f), "writer: the record's place");
            Check(2, record.source == HR::Source::Saw && (!hook || record.last.ms == castMs), "writer: it saw it go");
        }

    // Never in sight: a loss, and no record; behind a wall: neither
    for (bool hides : {true, false})
    {
        World world;
        world.walls.push_back({6.0f, -30.0f, 6.0f, 30.0f});
        Enemy enemy;
        enemy.guid = 78;
        enemy.playerClass = HR::DRUID;
        enemy.x = 12.0f;
        HR::Memory memory;
        HR::Look look = LookAt(world, enemy, 1000);
        HR::See(memory, look, BOT, 1000);
        look = LookAt(world, enemy, 1200);
        look.perceived = !hides;
        Check(0, HR::LostNow(memory, look, 1000) == hides, "writer: what is a loss");
        HR::See(memory, look, BOT, 1200);
        Check(hides ? 3 : 4, memory.records.empty(), "writer: a record of what was never in sight");
    }

    // Rays: one in stealth first, the others in turn; nobody waits for ever behind two in stealth
    HR::Memory memory;
    std::array<std::uint32_t, 5> asked{};
    std::uint32_t longest = 0;
    for (std::uint32_t ms = 1000; ms <= 9000; ms += 200)
    {
        std::array<HR::Look, 5> looks{};
        for (std::size_t i = 0; i < looks.size(); ++i)
        {
            looks[i].key = HR::EnemyKey::Of(i + 1);
            looks[i].playerClass = HR::ROGUE;
            looks[i].perceived = i != 4;  // the last is hidden: no ray
            looks[i].stealthed = i < 2;
        }
        bool first = false;
        for (std::size_t ray = 0; ray < HR::RAYS_MAX; ++ray)
        {
            std::size_t const at = HR::RayFor(memory, looks, ray, ms);
            if (!Check(0, at < 4, "writer: a ray for nobody, or to a hidden enemy"))
                return;
            first |= ray == 0 && looks[at].stealthed;
            looks[at].rayed = looks[at].inSight = true;
            asked[at] = ms;
        }
        Check(0, first, "writer: the first ray goes to stealth");
        HR::SeeAll(memory, looks, BOT, ms, [](HR::Look const&, HR::Change const&) {});
        for (std::size_t i = 0; ms > 2000 && i < 4; ++i)
            longest = std::max(longest, ms - asked[i]);
    }
    Check(0, longest <= HR::FRESH_MS, "writer: an enemy waits too long for a ray");
    HR::Look none;
    Check(0, HR::RayFor(memory, std::span(&none, 1), 0, 9000) == 1, "writer: no ray without an enemy");

    std::array<HR::Mate, 3> const allies{{{0.0f, 0.0f}, {20.0f, 0.0f}, {0.0f, 30.0f}}};
    Check(0, HR::AllyNear(allies, {17.0f, 4.0f}) == 1 && HR::AllyNear(allies, {1.0f, 1.0f}) == 0,
          "writer: a call names the ally nearest");

    // The mate is asked for exactly when the next Advance moves a place
    World world;
    Enemy enemy;
    enemy.guid = 79;
    enemy.playerClass = HR::ROGUE;
    enemy.x = 12.0f;
    HR::Memory moved;
    HR::Look look = LookAt(world, enemy, 1000);
    HR::See(moved, look, BOT, 1000);
    look = {};
    look.key = HR::EnemyKey::Of(enemy.guid);
    HR::See(moved, look, BOT, 1100);
    if (!Check(0, moved.records.size() == 1, "writer: a record that moves"))
        return;
    for (std::uint32_t ms = 1100; ms <= 1100 + HR::PLACED_MS + 1000; ms += 50)
    {
        bool const due = HR::MovesDue(moved, ms);
        std::uint32_t const stood = moved.records[0].movedMs;
        std::array<HR::Change, HR::CHANGES_MAX> out{};
        HR::Advance(moved, {}, ms, out);
        // At the lapse itself it is due, and the places go instead
        Check(0, due == (moved.records[0].movedMs != stood) || out[0].what == HR::What::Lapsed,
              "writer: the mate is asked for when a place moves");
    }
}

void HandMade()
{
    WriterSteps();
    LostInFront();
    BehindWall();
    Starts();
    Ranges();
    Ends();
    Judgements();
    Gaps();
    Fifth();
    Calls();
    Readers();
}

// --- The research's model again (research/pvp-refinement/model/hidden-enemy-search.py): its truth, our places

struct Found
{
    std::array<double, 4> byCast{};
    double byEye = 0.0;
};

enum class Arm
{
    NoEyes,   // the research's: nobody sees it
    EyesSee,  // the bot may notice it, and learns nothing from not noticing it
    EyesLearn
};

Found SearchShares(float firstSeconds, Arm arm)
{
    constexpr int COUNT = 8000;
    constexpr float RADIUS = 8.0f;
    std::mt19937 engine(3);
    std::normal_distribution<float> bell(0.0f, 1.0f);
    Dice dice(9);
    Found found;
    for (int n = 0; n < COUNT; ++n)
    {
        // The enemy at the origin, the bot 3 yd from it, a healer 15 yd from the bot
        World world;
        world.eyes.x = -3.0f;
        world.eyes.level = 80;
        Enemy enemy;
        enemy.guid = 1000 + static_cast<std::uint64_t>(n);
        enemy.playerClass = HR::DRUID;
        HR::Memory memory;
        HR::Look look = LookAt(world, enemy, 100000);
        HR::See(memory, look, BOT, 100000);
        HR::Act(memory, look, HR::Hide::Stealth, 100000);
        look.perceived = false;
        HR::See(memory, look, BOT, 100000);

        float const draw = dice.Share();
        int const kind = draw < 0.35f ? 0 : draw < 0.65f ? 1 : draw < 0.85f ? 2 : 3;
        float x = 0.0f, y = 0.0f, heading = dice.Between(-PI, PI);
        float const pace = 4.9f * dice.Between(0.9f, 1.15f);
        float const waits = dice.Between(1.5f, 6.0f);
        float const side = dice.Chance(0.5f) ? 0.5f : -0.5f;
        int cast = 0;
        for (int t = 0; t <= 100 && cast < 4; ++t)
        {
            float const s = static_cast<float>(t) * 0.1f;
            heading += 0.12f * bell(engine);
            float const dx = -3.0f - x, dy = (kind == 1 ? 0.0f : 15.0f) - y;
            float way = heading;
            float speed = kind == 3 ? pace * 0.25f : pace;
            bool const goes = kind == 2 || (kind == 1 && s > waits);
            if (goes)
                way = std::atan2(dy, dx) + (kind == 2 && s < 1.5f ? side : 0.0f);
            if (goes && std::hypot(dx, dy) < 2.5f)
                speed = 0.0f;
            x += std::cos(way) * speed * 0.1f;
            y += std::sin(way) * speed * 0.1f;

            std::uint32_t const nowMs = 100000 + static_cast<std::uint32_t>(t) * 100;
            if (t % 5 == 0)
                Step(memory, {{-3.0f, 0.0f}, true, {-3.0f, 15.0f}}, nowMs);
            if (arm != Arm::NoEyes && t % 5 == 0)
            {
                // Its own stealth is one that hid it at 3 yd in front, so it is noticed nearer than that
                if (BotYards(world, x, y) < (InFront(world, x, y) ? 3.0f : 1.5f) && t)
                {
                    found.byEye += 1.0;
                    for (int c = cast; c < 4; ++c)
                        found.byCast[c] += 1.0;
                    break;
                }
                if (arm == Arm::EyesLearn)
                    HR::NotSeen(memory, world.eyes, HR::CellsToAsk(memory, world.eyes, nowMs), 0xf, nowMs);
            }
            if (t != static_cast<int>(std::lround((firstSeconds + 1.5f * static_cast<float>(cast)) * 10.0f)))
                continue;
            HR::Best const best = memory.records.empty()
                                      ? HR::Best{}
                                      : HR::BestPlace(memory.records[0], RADIUS, 4, [](float, float) { return true; });
            if (best.found && std::hypot(x - best.x, y - best.y) < RADIUS)
            {
                for (int c = cast; c < 4; ++c)
                    found.byCast[c] += 1.0;
                break;
            }
            if (best.found)
                HR::AreaEmpty(memory, best.x, best.y, RADIUS);
            ++cast;
        }
    }
    for (double& share : found.byCast)
        share *= 100.0 / COUNT;
    found.byEye *= 100.0 / COUNT;
    return found;
}

void Search()
{
    struct Row
    {
        float first;
        double one, four;  // positioning.md 6.3
    };
    for (Row const& row : {Row{2.0f, 43.0, 68.0}, Row{4.0f, 29.0, 62.0}})
    {
        std::array<Found, 3> arms;
        for (Arm arm : {Arm::NoEyes, Arm::EyesSee, Arm::EyesLearn})
        {
            Found const& found = arms[static_cast<std::size_t>(arm)] = SearchShares(row.first, arm);
            char const* const name = arm == Arm::NoEyes ? "no eyes" : arm == Arm::EyesSee ? "eyes see" : "eyes learn";
            std::printf(
                "search: first cast after %.0f s, %s: found after cast 1 to 4 %.1f %.1f %.1f %.1f %% (the "
                "research, no eyes: %.0f and %.0f), %.1f %% by eye\n",
                row.first, name, found.byCast[0], found.byCast[1], found.byCast[2], found.byCast[3], row.one, row.four,
                found.byEye);
            Check(0, found.byCast[0] >= row.one - 5.0 && found.byCast[3] >= row.four - 5.0,
                  "the best place finds less than the research's");
        }
        Check(0, arms[0].byCast[0] <= row.one + 5.0 && arms[0].byCast[3] <= row.four + 5.0,
              "the best place finds more than the model allows");
        Check(0, arms[2].byCast[0] >= arms[1].byCast[0] - 1.0 && arms[2].byCast[3] >= arms[1].byCast[3] - 1.0,
              "what eyes teach costs the search");
    }
}

// --- The source: no way from a record back to its unit

std::string WithoutComments(std::string const& text)
{
    std::string code;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text.compare(i, 2, "//") == 0)
            i = std::min(text.find('\n', i), text.size());
        else if (text.compare(i, 2, "/*") == 0)
        {
            std::size_t const end = text.find("*/", i + 2);
            i = end == std::string::npos ? text.size() : end + 1;
            continue;
        }
        if (i < text.size())
            code += text[i];
    }
    return code;
}

// Empty when the file is lawful, else what it does
std::string Offence(std::string const& name, std::string const& text)
{
    if (text.find("HiddenRules") == std::string::npos && text.find("RawForWriter") == std::string::npos &&
        name != "HiddenRules.h" && name != "HiddenSearchRules.h")
        return "";
    std::string const code = WithoutComments(text);
    if (name == "HiddenRules.h" || name == "HiddenSearchRules.h")
    {
        static std::regex const GAME(
            "\\b(ObjectGuid|Unit|Player|Creature|WorldObject|ObjectAccessor|Map|PlayerbotAI|GetGUID)\\b");
        static std::regex const INCLUDE("#include\\s+\"(?!(AwarenessRules|HiddenRules)\\.h\")");
        if (std::regex_search(code, GAME) || std::regex_search(code, INCLUDE))
            return "names a game type";
        if (name == "HiddenRules.h")
            return "";
    }
    if (name == "HiddenMemory.cpp")
    {
        static std::regex const ONE_LOOK("\\bSee\\s*\\(");
        return std::regex_search(code, ONE_LOOK) ? "hands in single looks, not a step's (SeeAll)" : "";
    }
    static std::regex const WRITES(
        "HiddenRules::\\s*(See|SeeAll|Act|Lose|Told|CallDue|NoteEvidence|Clear|Advance|NotSeen|AreaEmpty|AddRecord|"
        "AddWatch|DropRecord|DropWatch|FindWatch|TakePlaces|Unplace|StartPlaces|MovePlaces|RunGap|MakeDisc)\\s*[(<]");
    static std::regex const HOLDS("HiddenRules::\\s*(Record|Memory|Watch|Places)\\b(?!\\s*const\\b)");
    static std::regex const RENAMES("(using\\s+(namespace\\s+)?HiddenRules\\b|=\\s*HiddenRules\\s*;)");
    static std::regex const CASTS("(const_cast|reinterpret_cast|bit_cast|memcpy)[^;]*(HiddenRules|EnemyKey)");
    if (code.find("RawForWriter") != std::string::npos)
        return "reads an enemy's key";
    if (code.find("EnemyKey") != std::string::npos)
        return "makes an enemy's key, to find the unit that has it";
    if (std::regex_search(code, WRITES) || std::regex_search(code, HOLDS))
        return "writes the memory";
    if (std::regex_search(code, RENAMES))
        return "hides the name this search looks for";
    if (std::regex_search(code, CASTS))
        return "casts the memory's types";
    return "";
}

// The judgements that go through the fight's references: from each unit a function gets to its question, nothing may be
// read of the unit. Empty when that holds
std::string ReadsUnasked(std::string const& text, std::string const& function)
{
    std::string const code = WithoutComments(text);
    std::size_t const from = code.find(function);
    std::size_t const to = code.find("\n}\n", from);
    if (from == std::string::npos || to == std::string::npos)
        return "was not found";
    std::string const body = code.substr(from, to - from);
    static std::regex const GETS("(GetOther\\(bot\\)|GetUnit\\(|\"current target\"\\))[^;]*;");
    static std::regex const ASKS("HiddenMemory::(Judge|Shown)\\(");
    static std::regex const READS("->|DescribeOne|StatesOf|AddUnit");
    int units = 0;
    for (std::sregex_iterator it(body.begin(), body.end(), GETS), end; it != end; ++it, ++units)
    {
        std::string const after = it->suffix().str();
        std::smatch ask;
        if (!std::regex_search(after, ask, ASKS))
            return "never asks";
        std::string const before = ask.prefix().str();
        if (std::regex_search(before, READS))
            return "reads a unit before it asks";
    }
    return units ? "" : "gets no unit";
}

void Judges(std::filesystem::path const& src)
{
    std::string const asks = "void F()\n{\n    Unit* u = ref->GetOther(bot);\n    if (!u)\n        return;\n";
    std::string const end = "\n}\n";
    Check(0, ReadsUnasked(asks + "if (HiddenMemory::Shown(ai, u) && u->IsAlive()) return;" + end, "F(").empty(),
          "source: a judgement that asks first is refused");
    Check(0, !ReadsUnasked(asks + "if (u->IsAlive() && HiddenMemory::Shown(ai, u)) return;" + end, "F(").empty(),
          "source: a read before the question passes");
    Check(0, !ReadsUnasked(asks + "AddUnit(situation, bot, u);" + end, "F(").empty(),
          "source: a judgement without a question passes");
    Check(0, !ReadsUnasked(asks + end, "G(").empty(), "source: a judgement that is gone passes");

    struct Reader
    {
        char const* file;
        char const* function;
    };
    for (Reader const& reader : {Reader{"Ai/Awareness/FightJudgement.cpp", "FightInput FightInputOf("},
                                 Reader{"Ai/Awareness/FightJudgement.cpp", "bool ActsAgain("},
                                 Reader{"Ai/Item/ItemUsable.cpp", "Situation Sample("}})
    {
        std::ifstream in(src / reader.file, std::ios::binary);
        std::string const text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::string const fault = ReadsUnasked(text, reader.function);
        if (!Check(0, fault.empty(), "source: a judgement reads an enemy it has not asked for"))
            std::printf("  %s %s %s\n", reader.file, reader.function, fault.c_str());
    }
}

void Source(std::string const& root)
{
    Judges(std::filesystem::path(root) / "src");
    // The search itself: each planted fault is found, lawful readers pass
    for (char const* fault :
         {"Unit* u = ObjectAccessor::GetUnit(*bot, ObjectGuid(HiddenRules::Latest(*m)->key.RawForWriter()));",
          "HiddenRules::See(memory, look, 1, 2);", "HiddenRules::Record copy = *record;",
          "HiddenRules::Memory& memory = store;", "using namespace HiddenRules;", "namespace HR = HiddenRules;",
          "if (HiddenRules::EnemyKey::Of(unit->GetGUID().GetRawValue()) == HiddenRules::Latest(*m)->key) return unit;",
          "auto raw = std::bit_cast<std::uint64_t>(HiddenRules::Latest(*memory)->key);"})
        Check(0, !Offence("Reader.cpp", fault).empty(), "source: a planted fault passes the search");
    Check(0,
          !Offence("HiddenMemory.cpp", "HiddenRules::See(memory, look, 1, 2);").empty() &&
              Offence("HiddenMemory.cpp", "HiddenRules::SeeAll(memory, looks, 1, 2, row);").empty(),
          "source: the writer's single looks pass the search");
    Check(0,
          !Offence("HiddenRules.h", "inline Unit* Find();").empty() &&
              !Offence("HiddenSearchRules.h", "inline Unit* Find();").empty() &&
              !Offence("HiddenSearchRules.h", "auto raw = record.key.RawForWriter();").empty(),
          "source: a game type passes the search");
    for (char const* lawful : {"HiddenRules::Memory const* memory = HiddenMemory::Read(botAI);",
                               "if (HiddenRules::Record const* record = HiddenRules::Latest(*memory)) return;",
                               "// HiddenRules::See writes, RawForWriter reads"})
        Check(0, Offence("Reader.cpp", lawful).empty(), "source: a lawful reader is refused");

    int files = 0;
    bool rules = false;
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator(std::filesystem::path(root) / "src", error);
         !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error))
    {
        std::filesystem::path const& path = it->path();
        if (path.extension() != ".h" && path.extension() != ".cpp")
            continue;
        std::ifstream in(path, std::ios::binary);
        std::string const text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        ++files;
        rules |= path.filename() == "HiddenRules.h";
        std::string const offence = Offence(path.filename().string(), text);
        if (!Check(0, offence.empty(), "source: the memory's enemy can be looked up"))
            std::printf("  %s %s\n", path.string().c_str(), offence.c_str());
    }
    Check(0, rules && files > 100, "source: src/ was not found (pass the module's root)");
    std::printf("source: %d files searched\n", files);
}

// --- Time

void Timing()
{
    constexpr int ROUNDS = 400;
    HR::Around const around{{0.0f, 0.0f}, true, {0.0f, 15.0f}};
    World world;
    world.eyes.level = 80;
    double moves = 0.0, learns = 0.0, best = 0.0;
    long steps = 0;
    float sink = 0.0f;
    auto const now = [] { return std::chrono::steady_clock::now(); };
    auto const us = [](auto from, auto to) { return std::chrono::duration<double, std::micro>(to - from).count(); };
    for (int round = 0; round < ROUNDS; ++round)
    {
        HR::Memory memory;
        for (std::uint64_t guid = 1; guid <= 4; ++guid)
        {
            Enemy enemy;
            enemy.guid = guid + static_cast<std::uint64_t>(round) * 4;
            enemy.playerClass = HR::DRUID;
            enemy.x = 4.0f;
            HR::Look look = LookAt(world, enemy, 1000);
            HR::See(memory, look, BOT, 1000);
            look.perceived = false;
            HR::See(memory, look, BOT, 1000);
        }
        for (std::uint32_t ms = 1500; ms < 18500; ms += 500)
        {
            auto const a = now();
            Step(memory, around, ms);
            auto const b = now();
            HR::Cells const cells = HR::CellsToAsk(memory, world.eyes, ms);
            HR::NotSeen(memory, world.eyes, cells, 0xf, ms);
            auto const c = now();
            sink += HR::BestPlace(memory.records[3], 8.0f, 4, [](float, float) { return true; }).x;
            auto const d = now();
            moves += us(a, b);
            learns += us(b, c);
            best += us(c, d);
            ++steps;
        }
    }
    std::printf(
        "time per hidden enemy and step of 0.5 s: move and disc %.2f us, learn %.2f us; a best place %.2f us; "
        "a record is %zu bytes, a memory without one %zu%s\n",
        moves / (4.0 * steps), learns / (4.0 * steps), best / steps, sizeof(HR::Record), sizeof(HR::Memory),
        std::isnan(sink) ? "." : "");
}

struct MutantRow
{
    HR::Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 28> MUTANTS{{
    {HR::Mutant::SamplesHidden, "SamplesHidden", 1},
    {HR::Mutant::PlaceFromKnown, "PlaceFromKnown", 2},
    {HR::Mutant::RecordsNeverSeen, "RecordsNeverSeen", 3},
    {HR::Mutant::WallIsLoss, "WallIsLoss", 4},
    {HR::Mutant::DeathLeaks, "DeathLeaks", 5},
    {HR::Mutant::LearnsBehind, "LearnsBehind", 6},
    {HR::Mutant::LearnsThroughWall, "LearnsThroughWall", 6},
    {HR::Mutant::EyesPastLoss, "EyesPastLoss", 6},
    {HR::Mutant::EyesFindAll, "EyesFindAll", 7},
    {HR::Mutant::RunsHidden, "RunsHidden", 8},
    {HR::Mutant::PlacelessAtBot, "PlacelessAtBot", 9},
    {HR::Mutant::NeverLapses, "NeverLapses", 10},
    {HR::Mutant::KeepsFound, "KeepsFound", 10},
    {HR::Mutant::NewestReplaced, "NewestReplaced", 11},
    {HR::Mutant::ToldAtOnce, "ToldAtOnce", 12},
    {HR::Mutant::CastableNotAsked, "CastableNotAsked", 13},
    {HR::Mutant::FirstLookWins, "FirstLookWins", 14},
    {HR::Mutant::GuidInPicture, "GuidInPicture", 15},
    {HR::Mutant::MomentLeaks, "MomentLeaks", 16},
    {HR::Mutant::StealthTakesRays, "StealthTakesRays", 0},
    {HR::Mutant::StealthWaits, "StealthWaits", 0},
    {HR::Mutant::LossNeedsSight, "LossNeedsSight", 0},
    {HR::Mutant::LossEachStep, "LossEachStep", 0},
    {HR::Mutant::CallNamesFirst, "CallNamesFirst", 0},
    {HR::Mutant::MovesLate, "MovesLate", 0},
    {HR::Mutant::HiddenIsLive, "HiddenIsLive", 0},
    {HR::Mutant::RecordOverEyes, "RecordOverEyes", 0},
    {HR::Mutant::PlacelessAnswers, "PlacelessAnswers", 0},
}};

void Mutants()
{
    for (MutantRow const& row : MUTANTS)
    {
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        HR::mutant = row.mutant;
        HandMade();
        Moment(20);
        FightCounts fights;
        Fights(40, 10000, fights);
        BlindCounts counts;
        HiddenBlind(60, counts);
        HR::mutant = HR::Mutant::None;
        Tally const found = tally;
        tally = kept;
        bool const caught = found.failedBy[row.invariant] > 0;
        std::printf("mutant %s: %s by invariant %d (%ld failing checks; failing invariants:", row.rule,
                    caught ? "caught" : "NOT caught", row.invariant, found.failedBy[row.invariant]);
        for (int i = 0; i <= INVARIANTS; ++i)
            if (found.failedBy[i])
                std::printf(" %d", i);
        std::printf(")\n");
        Check(0, caught, "a wrong rule went uncaught");
    }
}
}  // namespace

int main(int argc, char** argv)
{
    HandMade();
    Moment(200);
    FightCounts fights;
    Fights(200, 10000, fights);
    Fights(100, 0u - 20000u, fights);  // the clock wraps in each
    std::printf(
        "fights: 300, %ld records made, %ld of them without a place, %ld replaced, %ld told, %ld places taken "
        "by eyes, %ld best places asked\n",
        fights.made, fights.placeless, fights.replaced, fights.told, fights.taken, fights.best);
    BlindCounts counts;
    HiddenBlind(1000, counts);
    std::printf(
        "hidden-blind: %d pairs, %ld steps; %d with a record, %d of them learned from not seeing, %d second "
        "paths redrawn; at the end the true places are %.1f yd apart\n",
        counts.pairs, counts.steps, counts.records, counts.learned, counts.redrawn, counts.apart / counts.pairs);
    Search();
    Source(argc > 1 ? argv[1] : ".");
    Mutants();
    Timing();
    std::printf("hidden-rules: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
