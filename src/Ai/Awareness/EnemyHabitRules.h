/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENEMYHABITRULES_H
#define _PLAYERBOT_ENEMYHABITRULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// Class matchups VM17: how an enemy player tends to play, by the moments a bot was shown. The picture
// (EnemyPictureRules.h) says what an enemy can do; a habit counts what it did when it could. Game-free: the feeds are
// in EnemyPicture.cpp. A reader gets "as anybody" until enough moments differ from what players do in general
namespace EnemyHabitRules
{
enum class Habit : std::uint8_t
{
    DefendsEarly,  // a defence goes off: at half its health or more
    HoldsDefence,  // it dies: with a defence unused
    BreaksStun,    // a stun lands on it that it may break: it does
    Interrupts,    // a cast in its reach that it may stop: it does
    Chases,        // it fights in melee and its target stays out of reach: it comes after it, once a chase
    Count
};
constexpr std::size_t HABITS = static_cast<std::size_t>(Habit::Count);

// What players do in general, in percent: the share a habit is measured against
constexpr std::array<std::uint8_t, HABITS> USUAL_PCT = {30, 50, 30, 70, 85};

// The same by class, counted in fights of bots at drawn skill (VM17): a class's tools decide much of it, and measured
// against everybody an ordinary rogue would be called one who seldom breaks a stun. 0: too few seen, as in general
constexpr std::array<std::array<std::uint8_t, HABITS>, 12> USUAL_PCT_OF = {{
    {},
    {46, 58, 19, 55, 89},  // warrior
    {5, 64, 10, 0, 88},    // paladin
    {47, 44, 17, 0, 0},    // hunter
    {35, 52, 22, 67, 80},  // rogue
    {21, 5, 5, 0, 0},      // priest
    {42, 73, 23, 62, 90},  // death knight
    {75, 25, 9, 84, 91},   // shaman; the first two between its healers (93, none seen) and its melee (7 and 0 of 10)
    {11, 75, 33, 70, 0},   // mage
    {0, 0, 14, 95, 0},     // warlock
    {},
    {91, 16, 8, 0, 84},  // druid
}};

constexpr std::uint8_t UsualPct(std::uint8_t classId, Habit habit)
{
    std::size_t const index = static_cast<std::size_t>(habit);
    std::uint8_t const own = classId < USUAL_PCT_OF.size() ? USUAL_PCT_OF[classId][index] : 0;
    return own ? own : USUAL_PCT[index];
}

enum class Tendency : std::uint8_t
{
    AsAnybody,
    Seldom,
    Often
};

constexpr std::uint32_t MOMENTS_MIN = 5;     // [E] fewer say nothing
constexpr std::uint32_t MOMENTS_HALVE = 24;  // at this count both halve, so that newer moments weigh more
constexpr std::uint32_t PARTS = 8;           // a moment is kept as so many, or each halving would round a share down
static_assert(MOMENTS_HALVE * PARTS <= 255, "the counts are bytes");
// Clear of the usual share by two and a half standard deviations: at two, five like moments of an ordinary player told
// a habit too often (one situation of a match comes again in the next). Squared, in quarters
constexpr std::uint32_t CLEAR_SQUARED_QUARTERS = 25;
constexpr std::uint32_t STUN_ANSWER_MS = 3000;
constexpr std::uint32_t WATCH_EVERY_MS = 1000;
constexpr std::uint32_t CHASE_TOLD_MS = 2000;  // [E] out of reach for so long: now it shows whether it comes
constexpr std::uint32_t CHASE_GAP_MS = 5000;   // [E] not seen out of reach for so long: the next one is another chase
constexpr float EARLY_HEALTH = 50.0f;
constexpr std::size_t PLAYERS_MAX = 32;

// In parts of a moment (PARTS)
struct Moments
{
    std::uint8_t did = 0;
    std::uint8_t seen = 0;
};

struct Player
{
    std::uint64_t guid = 0;  // 0: free
    std::uint32_t seenMs = 0;
    std::array<Moments, HABITS> habits{};
    // The stun that waits for its answer, and until when; not running: 0 for the length
    std::uint32_t stunMs = 0;
    std::uint32_t stunForMs = 0;
    std::uint32_t helplessMs = 0;  // the last stun seen on it, whole
    std::uint32_t helplessForMs = 0;
    // The chase that runs: since when, last seen when, and whether it was counted
    std::uint32_t chaseMs = 0;
    std::uint32_t chaseSeenMs = 0;
    bool chaseRuns = false;
    bool chaseTold = false;
};

struct Book
{
    std::array<Player, PLAYERS_MAX> players{};
};

inline void Note(Player& player, Habit habit, bool did)
{
    Moments& moments = player.habits[static_cast<std::size_t>(habit)];
    moments.seen += PARTS;
    moments.did += did ? PARTS : 0;
    if (moments.seen >= MOMENTS_HALVE * PARTS)
    {
        moments.seen /= 2;
        moments.did /= 2;
    }
}

// Its target is out of its reach, and it comes after it or not: one moment a chase, however long
inline void NoteChase(Player& player, bool comes, std::uint32_t nowMs)
{
    if (!player.chaseRuns || nowMs - player.chaseSeenMs > CHASE_GAP_MS)
    {
        player.chaseRuns = true;
        player.chaseTold = false;
        player.chaseMs = nowMs;
    }
    player.chaseSeenMs = nowMs;
    if (player.chaseTold || nowMs - player.chaseMs < CHASE_TOLD_MS)
        return;
    player.chaseTold = true;
    Note(player, Habit::Chases, comes);
}

// A stun whose time for an answer went by was not broken
inline void Settle(Player& player, std::uint32_t nowMs)
{
    if (!player.stunForMs || nowMs - player.stunMs < player.stunForMs)
        return;
    player.stunForMs = 0;
    Note(player, Habit::BreaksStun, false);
}

// `answer`: it may have something ready that ends a stun
inline void NoteStun(Player& player, std::uint32_t lastsMs, bool answer, std::uint32_t nowMs)
{
    Settle(player, nowMs);
    // the later end of two that overlap
    std::uint32_t const since = nowMs - player.helplessMs;
    if (since >= player.helplessForMs || player.helplessForMs - since < lastsMs)
    {
        player.helplessMs = nowMs;
        player.helplessForMs = lastsMs;
    }
    if (!answer || player.stunForMs)
        return;  // no choice, or still in the one before
    player.stunMs = nowMs;
    player.stunForMs = lastsMs < STUN_ANSWER_MS ? lastsMs : STUN_ANSWER_MS;
}

inline void NoteBreak(Player& player, std::uint32_t nowMs)
{
    Settle(player, nowMs);
    player.helplessForMs = 0;
    if (!player.stunForMs)
        return;
    player.stunForMs = 0;
    Note(player, Habit::BreaksStun, true);
}

inline bool Stunned(Player const& player, std::uint32_t nowMs)
{
    return nowMs - player.helplessMs < player.helplessForMs;
}

inline Player const* Find(Book const& book, std::uint64_t guid)
{
    for (Player const& player : book.players)
        if (guid && player.guid == guid)
            return &player;
    return nullptr;
}

// The enemy's page, made at need: a free one, else that of the enemy seen longest ago
inline Player& Touch(Book& book, std::uint64_t guid, std::uint32_t nowMs)
{
    Player* place = &book.players.front();
    for (Player& player : book.players)
    {
        if (player.guid == guid)
        {
            place = &player;
            break;
        }
        if (place->guid && (!player.guid || nowMs - player.seenMs > nowMs - place->seenMs))
            place = &player;
    }
    if (place->guid != guid)
        *place = Player{};
    place->guid = guid;
    place->seenMs = nowMs;
    return *place;
}

// Whether the share seen is clear of what players do in general. Integers throughout: did against the expected count,
// the squared distance against the variance, both times 100 and in parts of a moment
inline Tendency TendencyOf(Moments const& moments, std::uint8_t usualPct)
{
    if (moments.seen < MOMENTS_MIN * PARTS)
        return Tendency::AsAnybody;
    std::int32_t const off = moments.did * 100 - moments.seen * usualPct;
    std::uint32_t const variance = moments.seen * usualPct * (100u - usualPct);
    if (static_cast<std::uint32_t>(off * off) * 4 < CLEAR_SQUARED_QUARTERS * PARTS * variance)
        return Tendency::AsAnybody;
    return off > 0 ? Tendency::Often : Tendency::Seldom;
}

inline Tendency TendencyOf(Player const* player, Habit habit, std::uint8_t classId)
{
    return player ? TendencyOf(player->habits[static_cast<std::size_t>(habit)], UsualPct(classId, habit))
                  : Tendency::AsAnybody;
}
}  // namespace EnemyHabitRules

#endif
