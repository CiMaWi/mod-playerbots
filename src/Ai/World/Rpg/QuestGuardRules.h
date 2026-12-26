/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_QUESTGUARDRULES_H
#define PLAYERBOTS_QUESTGUARDRULES_H

#include <algorithm>
#include <cstdint>

// Questing-coverage WQC1 `escort`: a quest whose giver starts a scene at the accept (it walks off, or is attacked where
// it stands) or follows its player. From the accept on the bot stays beside the giver, or leads it to the one the quest
// ends at, and fights what attacks it until the quest is ready or failed; the rest of the RPG waits. A scene that never
// began or broke off leaves the quest open: the executor takes it again at the giver (QuestExecRules.h BeatVerdict).
// Pure, for the selftest (tests/quest-guard-selftest.cpp)
namespace Planner::QuestGuard
{
constexpr float BESIDE_YARDS = 6.0f;           // the follow's distance
constexpr float FAR_YARDS = 12.0f;             // farther than this the bot closes up
constexpr float REST_YARDS = 35.0f;            // a scene waits for its player within 60 to 100 yd
constexpr float LOST_YARDS = 150.0f;           // beyond every scene's own bound
constexpr std::uint32_t GONE_MS = 20000;       // a giver out of sight this long is gone (it may change its shape)
constexpr std::uint32_t QUIET_MS = 180000;     // neither a step nor a fight this long: the scene does not run
constexpr std::uint32_t LONGEST_MS = 1500000;  // the longest walk takes about 20 minutes

// What the bot sees of the scene. `moving`: the giver walks, fights or stands elsewhere than a look ago
struct Seen
{
    bool open{true};     // the quest is in the log, and its event or a kill is still to come
    bool present{true};  // the giver is in the world and alive
    float yards{0.0f};
    bool moving{false};
    bool attacked{false};  // a creature the bot may attack fights the giver
    bool needsRest{false};
    bool follows{false};  // the giver follows the bot, which knows where the quest ends
};

struct Run
{
    std::uint32_t startedAt{0};
    std::uint32_t presentAt{0};
    std::uint32_t movedAt{0};
    bool led{false};  // the giver has followed the bot
};

enum class Act : std::uint8_t
{
    Done,     // the quest is ready, failed or gone, or the scene gave it all it can
    Lost,     // the scene is over without the quest
    Await,    // the giver is out of sight: stand
    Defend,   // fight its attacker
    CloseUp,  // walk to it
    Rest,     // leave the bot its meal, its loot
    Lead,     // walk on to where the quest ends, the giver behind
    Rouse,    // a giver led so far stopped following: the quest's own item gets it up again
    Stay      // beside it
};

inline Act Verdict(Run& run, Seen const& seen, std::uint32_t now)
{
    if (!seen.open)
        return Act::Done;
    if (seen.present)
        run.presentAt = now;
    if (seen.present && (seen.moving || seen.attacked))
        run.movedAt = now;
    if (seen.present && seen.follows)
        run.led = true;
    if (now - run.startedAt >= LONGEST_MS || now - run.movedAt >= QUIET_MS || now - run.presentAt >= GONE_MS)
        return Act::Lost;
    if (!seen.present)
        return Act::Await;
    if (seen.yards >= LOST_YARDS)
        return Act::Lost;
    if (seen.attacked)
        return Act::Defend;
    if (seen.needsRest && seen.yards <= REST_YARDS)
        return Act::Rest;
    // A follower that fell behind is waited for: it catches up
    if (seen.follows)
        return seen.yards > FAR_YARDS ? Act::Stay : Act::Lead;
    if (seen.yards > FAR_YARDS)
        return Act::CloseUp;
    return run.led && !seen.moving ? Act::Rouse : Act::Stay;
}

// A loot beside the scene (planner PQ18). `yards`: the bot to the giver; `lootYards`: the giver to the loot
struct LootSeen
{
    bool object{false};  // a chest, a vein or a herb, no corpse
    bool present{true};  // the giver is in the world and alive
    bool attacked{false};
    float yards{0.0f};
    float lootYards{0.0f};
};

// While a scene runs the bot loots corpses only, and those only beside a giver nothing attacks. The loot's own distance
// counts too: the bot does not go and come between a far corpse and the giver
inline bool MayLoot(LootSeen const& seen)
{
    return !seen.object && seen.present && !seen.attacked && seen.yards <= FAR_YARDS && seen.lootYards <= FAR_YARDS;
}

// The word of a scene that is not open any more: `played`, its part done and the rest of the quest not. `died`: the
// quest failed and its giver lies dead
inline char const* EndWord(bool ready, bool open, bool died)
{
    if (ready)
        return "ready";
    if (open)
        return "played";
    return died ? "died" : "failed";
}
}  // namespace Planner::QuestGuard

#endif
