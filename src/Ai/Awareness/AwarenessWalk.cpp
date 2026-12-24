/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AwarenessWalk.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Awareness.h"
#include "Chat.h"
#include "CombatManager.h"
#include "Creature.h"
#include "EncounterHelpers.h"
#include "EventLog.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "MoveSpline.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellAuraEffects.h"
#include "TemporarySummon.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"

namespace
{
constexpr uint32 WALK_TTL_MS = 60 * IN_MILLISECONDS;  // the walk's deadline from its take
constexpr uint32 POST_TTL_MS = 60 * IN_MILLISECONDS;  // a walk left by a bot that logged out is dropped after it
constexpr float ARRIVED_YARDS = 2.0f;
constexpr float MAX_YARDS = 200.0f;
constexpr uint32 SPELL_DAZED = 1604;
constexpr size_t MAX_CHASERS = 16;

enum Outcome : uint32
{
    OUTCOME_RESET = 1,
    OUTCOME_DIED = 2,
    OUTCOME_DEADLINE = 3,
    OUTCOME_GONE = 4,
    OUTCOME_NO_FIGHT = 5,
};

enum AuraKind : uint32
{
    AURA_DAZE = 1,
    AURA_SLOW = 2,
    AURA_ROOT = 3,
    AURA_STUN = 4,
};

enum class ChaserState : uint8
{
    Chasing,
    Evaded,
    Died,
    Gone,
};

struct Chaser
{
    ObjectGuid guid;
    uint32 entry = 0;
    time_t lastExtension = 0;  // the creature's last leash extension (game time, seconds) at the last update
    ChaserState state = ChaserState::Chasing;
    bool joined = false;  // entered the fight during the walk
    // Its speed (AS2): the yards and ms of the updates it moved through from end to end, while it chased
    float lastX = 0.0f, lastY = 0.0f, run = 0.0f;
    uint32 runMs = 0;
    bool moving = false;
};

// A walk (AwarenessWalk.h). The world thread posts it, the bot's map thread takes it, follows it and ends it. The map
// thread works on a copy and writes it back only while the entry is still the post it read (a new post replaces it);
// no engine call is made while the lock is held
struct Walk
{
    uint32 post = 0;
    uint32 postedMs = 0;
    bool away = false;
    std::optional<float> angle;  // `away`'s direction when the command gives one (radians on the map)
    float yards = 0.0f;
    float x = 0.0f, y = 0.0f, z = 0.0f;  // the point (`to`, or `away`'s from the take on)
    bool started = false, arrived = false;
    uint32 startMs = 0, mapId = 0;
    uint32 startHealth = 0, lowestHealth = 0, maxHealth = 0;
    float lastX = 0.0f, lastY = 0.0f, walked = 0.0f;
    uint32 refused = 0;  // updates whose MoveTo was refused (rooted, stunned, a move pending)
    uint32 evaded = 0;
    // AS2: the blows (updates whose health fell), the first one's gap, the dazes, the bot's speed as the chasers'
    uint32 lastMs = 0, lastHealth = 0, blows = 0, dazes = 0, runMs = 0;
    float firstBlowGap = -1.0f, run = 0.0f;
    bool moving = false, dazed = false;
    std::vector<Chaser> chasers;
    std::vector<uint64> auras;  // spell << 8 | kind, each written once
};

std::mutex walksLock;
std::unordered_map<ObjectGuid, Walk> walks;  // guarded by walksLock
uint32 lastPost = 0;                         // guarded by walksLock
std::atomic<uint32> walkCount{0};            // walks' size

uint32 SinceMs(Walk const& walk) { return GetMSTimeDiffToNow(walk.startMs); }

int64 Tenths(float yards) { return static_cast<int64>(std::lround(yards * 10.0f)); }

void Mark(Player* bot, char const* word, uint32 id, int64 amount)
{
    EventLog::Emit(bot, EventLog::EventType::Mark, word, id, amount);
}

bool Moving(Unit const* unit) { return !unit->movespline->Finalized(); }

// The 2D centre distance to the nearest chasing creature and its entry; -1 yd when none is on the map
std::pair<float, uint32> NearestGap(Player* bot, Walk const& walk)
{
    std::pair<float, uint32> nearest{-1.0f, 0};
    for (Chaser const& chaser : walk.chasers)
    {
        if (chaser.state != ChaserState::Chasing)
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, chaser.guid);
        float const gap = creature ? creature->GetExactDist2d(bot) : -1.0f;
        if (gap >= 0.0f && (nearest.first < 0.0f || gap < nearest.first))
            nearest = {gap, chaser.entry};
    }
    return nearest;
}

bool Known(Walk const& walk, ObjectGuid guid)
{
    return std::any_of(walk.chasers.begin(), walk.chasers.end(), [guid](Chaser const& c) { return c.guid == guid; });
}

// The creatures in PvE combat with the bot that the walk does not know yet; joined: during the walk
void AddChasers(Player* bot, Walk& walk, bool joined)
{
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvECombatRefs())
    {
        if (walk.chasers.size() >= MAX_CHASERS)
            return;
        Unit* other = ref->GetOther(bot);
        Creature* creature = other ? other->ToCreature() : nullptr;
        if (!creature || !creature->IsAlive() || Known(walk, creature->GetGUID()))
            continue;

        Chaser chaser;
        chaser.guid = creature->GetGUID();
        chaser.entry = creature->GetEntry();
        chaser.lastExtension = creature->GetLastLeashExtensionTime();
        chaser.joined = joined;
        chaser.lastX = creature->GetPositionX();
        chaser.lastY = creature->GetPositionY();
        chaser.moving = Moving(creature);
        walk.chasers.push_back(chaser);
        if (!joined)
            continue;

        LOG_INFO("playerbots", "[AW] {} walk join: creature {} ({}) after {} ms at {:.1f} yd", bot->GetName(),
                 chaser.entry, chaser.guid.GetCounter(), SinceMs(walk), creature->GetExactDist2d(bot));
        Mark(bot, "walk_join", chaser.entry, SinceMs(walk));
    }
}

// The take: the chasers, the point, the bot's and its pet's fight stopped, the walk ordered. False: no chaser
bool StartWalk(PlayerbotAI* botAI, Player* bot, Walk& walk)
{
    walk.started = true;
    walk.startMs = getMSTime();
    walk.mapId = bot->GetMapId();
    walk.startHealth = bot->GetHealth();
    walk.lowestHealth = walk.startHealth;
    walk.maxHealth = std::max<uint32>(1, bot->GetMaxHealth());
    walk.lastX = bot->GetPositionX();
    walk.lastY = bot->GetPositionY();
    AddChasers(bot, walk, false);
    if (walk.chasers.empty())
        return false;

    walk.lastMs = walk.startMs;
    walk.lastHealth = walk.startHealth;
    walk.moving = Moving(bot);
    auto const [gap, entry] = NearestGap(bot, walk);
    LOG_INFO("playerbots", "[AW] {} walk gap: creature {} at {:.1f} yd", bot->GetName(), entry, gap);
    Mark(bot, "walk_gap", entry, Tenths(gap));

    if (walk.away)
    {
        // The given direction (a test's line, checked open), else away from the middle of the chasers; a bot standing
        // in it turns its back to where it faces
        float midX = 0.0f, midY = 0.0f;
        for (Chaser const& chaser : walk.chasers)
            if (Creature* creature = ObjectAccessor::GetCreature(*bot, chaser.guid))
            {
                midX += creature->GetPositionX() / walk.chasers.size();
                midY += creature->GetPositionY() / walk.chasers.size();
            }
        float const dx = bot->GetPositionX() - midX;
        float const dy = bot->GetPositionY() - midY;
        float const angle = walk.angle                  ? *walk.angle
                            : dx * dx + dy * dy < 0.25f ? bot->GetOrientation() + static_cast<float>(M_PI)
                                                        : std::atan2(dy, dx);
        walk.x = bot->GetPositionX() + std::cos(angle) * walk.yards;
        walk.y = bot->GetPositionY() + std::sin(angle) * walk.yards;
        // The ground at the point, searched down from ever higher above the bot (the lowest start that finds it):
        // ground that rises towards the point lies above the bot's height, where a search from there finds none, and
        // MoveTo refused the bot's height there at every update (AW16b run 3). The point is not shortened by a
        // straight collision test either: MoveTo's path goes around what stands between (run 1: the test cut walks
        // on open fields to 1 to 10 yd where the ground rose, the bots then stood among their chasers)
        walk.z = bot->GetPositionZ();
        for (float const up : {0.0f, 10.0f, 20.0f, 40.0f, walk.yards})
        {
            float const ground = bot->GetMapWaterOrGroundLevel(walk.x, walk.y, bot->GetPositionZ() + up);
            if (ground > -100000.0f)
            {
                walk.z = ground;
                break;
            }
        }
    }

    bot->AttackStop();
    bot->InterruptNonMeleeSpells(true);
    // The retreat's hold (AW17): the pets and guardians with pet controls called back and passive, so they do not
    // defend their owner; a test walk gives no stance back (the constraint passive follows it)
    std::vector<EncounterHelpers::SavedMinionStance> held;
    EncounterHelpers::SetMinionStancesForHold(bot, true, held);

    float const way = bot->GetExactDist2d(walk.x, walk.y);
    bool const moved = Awareness::FleeWalk(botAI, walk.mapId, walk.x, walk.y, walk.z);
    if (!moved)
        ++walk.refused;
    LOG_INFO("playerbots",
             "[AW] {} walk start: chasers {} hp {}/{} from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, {:.1f}) "
             "{:.1f} yd, ordered {}",
             bot->GetName(), walk.chasers.size(), walk.startHealth, walk.maxHealth, bot->GetPositionX(),
             bot->GetPositionY(), bot->GetPositionZ(), walk.x, walk.y, walk.z, way, moved ? 1 : 0);
    Mark(bot, "walk_start", static_cast<uint32>(walk.chasers.size()), Tenths(way));
    return true;
}

void NoteAura(Player* bot, Walk& walk, uint32 spell, uint32 kind)
{
    uint64 const key = (uint64(spell) << 8) | kind;
    if (std::find(walk.auras.begin(), walk.auras.end(), key) != walk.auras.end())
        return;
    walk.auras.push_back(key);
    LOG_INFO("playerbots", "[AW] {} walk aura: spell {} kind {} after {} ms", bot->GetName(), spell, kind,
             SinceMs(walk));
    Mark(bot, "walk_aura", spell, kind);
}

// An update whose health fell: a blow (one creature a case; a damage over time counts too)
void NoteBlow(Player* bot, Walk& walk)
{
    ++walk.blows;
    float const gap = NearestGap(bot, walk).first;
    if (walk.firstBlowGap < 0.0f)
        walk.firstBlowGap = gap;
    LOG_INFO("playerbots", "[AW] {} walk blow {}: after {} ms at {:.1f} yd, hp {}/{}", bot->GetName(), walk.blows,
             SinceMs(walk), gap, bot->GetHealth(), walk.maxHealth);
    Mark(bot, "walk_blow", SinceMs(walk), Tenths(gap));
}

void NoteAuras(Player* bot, Walk& walk)
{
    bool const dazed = bot->HasAura(SPELL_DAZED);
    if (dazed && !walk.dazed)
    {
        ++walk.dazes;
        LOG_INFO("playerbots", "[AW] {} walk daze {}: after {} ms", bot->GetName(), walk.dazes, SinceMs(walk));
        Mark(bot, "walk_daze", walk.dazes, SinceMs(walk));
    }
    walk.dazed = dazed;

    bool rootAura = false, stunAura = false;
    for (AuraEffect const* effect : bot->GetAuraEffectsByType(SPELL_AURA_MOD_DECREASE_SPEED))
        NoteAura(bot, walk, effect->GetId(), effect->GetId() == SPELL_DAZED ? AURA_DAZE : AURA_SLOW);
    for (AuraEffect const* effect : bot->GetAuraEffectsByType(SPELL_AURA_MOD_ROOT))
    {
        rootAura = true;
        NoteAura(bot, walk, effect->GetId(), AURA_ROOT);
    }
    for (AuraEffect const* effect : bot->GetAuraEffectsByType(SPELL_AURA_MOD_STUN))
    {
        stunAura = true;
        NoteAura(bot, walk, effect->GetId(), AURA_STUN);
    }
    if (!rootAura && bot->HasUnitState(UNIT_STATE_ROOT))
        NoteAura(bot, walk, 0, AURA_ROOT);
    if (!stunAura && bot->HasUnitState(UNIT_STATE_STUNNED))
        NoteAura(bot, walk, 0, AURA_STUN);
}

void FollowChasers(Player* bot, Walk& walk, uint32 stepMs)
{
    for (Chaser& chaser : walk.chasers)
    {
        if (chaser.state != ChaserState::Chasing)
            continue;

        Creature* creature = ObjectAccessor::GetCreature(*bot, chaser.guid);
        if (!creature || !creature->IsAlive())
        {
            chaser.state = creature ? ChaserState::Died : ChaserState::Gone;
            char const* word = creature ? "walk_died" : "walk_gone";
            LOG_INFO("playerbots", "[AW] {} {}: creature {} ({}) after {} ms", bot->GetName(), word, chaser.entry,
                     chaser.guid.GetCounter(), SinceMs(walk));
            Mark(bot, word, chaser.entry, SinceMs(walk));
            continue;
        }
        if (!creature->IsInEvadeMode())
        {
            chaser.lastExtension = creature->GetLastLeashExtensionTime();
            bool const moving = Moving(creature);
            if (chaser.moving && moving)
            {
                chaser.run +=
                    std::hypot(creature->GetPositionX() - chaser.lastX, creature->GetPositionY() - chaser.lastY);
                chaser.runMs += stepMs;
            }
            chaser.moving = moving;
            chaser.lastX = creature->GetPositionX();
            chaser.lastY = creature->GetPositionY();
            continue;
        }

        chaser.state = ChaserState::Evaded;
        ++walk.evaded;
        float homeX, homeY, homeZ, homeO;
        creature->GetHomePosition(homeX, homeY, homeZ, homeO);
        float const fromHome = creature->GetExactDist2d(homeX, homeY);
        int64 const leash = int64(GameTime::GetGameTime().count() - chaser.lastExtension);
        LOG_INFO("playerbots",
                 "[AW] {} walk evade {}: creature {} ({}) after {} ms, {:.1f} yd from home, {} s since its leash "
                 "extension (timer {} s), bot {:.1f} yd from the creature, hp {}/{}",
                 bot->GetName(), walk.evaded, chaser.entry, chaser.guid.GetCounter(), SinceMs(walk), fromHome, leash,
                 uint32(creature->GetLeashTimer()), creature->GetExactDist2d(bot), bot->GetHealth(), walk.maxHealth);
        Mark(bot, "walk_evade", SinceMs(walk), Tenths(fromHome));
        Mark(bot, "walk_leash", chaser.entry, leash);
    }
}

void EndWalk(Player* bot, Walk const& walk, uint32 outcome)
{
    static char const* const words[] = {"", "reset", "died", "deadline", "gone", "no_fight"};
    uint32 const lowest = outcome == OUTCOME_DIED ? 0 : walk.lowestHealth;
    int64 const lost = walk.startHealth > lowest ? int64(uint64(walk.startHealth - lowest) * 1000 / walk.maxHealth) : 0;
    std::ostringstream chasers;
    for (Chaser const& chaser : walk.chasers)
        chasers << ' ' << chaser.entry << (chaser.joined ? "+" : "") << ':'
                << (chaser.state == ChaserState::Chasing  ? "chasing"
                    : chaser.state == ChaserState::Evaded ? "evaded"
                    : chaser.state == ChaserState::Died   ? "died"
                                                          : "gone");
    float chaserRun = 0.0f;
    uint32 chaserMs = 0;
    for (Chaser const& chaser : walk.chasers)
    {
        chaserRun += chaser.run;
        chaserMs += chaser.runMs;
    }
    float const botSpeed = walk.runMs ? walk.run * IN_MILLISECONDS / walk.runMs : 0.0f;
    float const chaserSpeed = chaserMs ? chaserRun * IN_MILLISECONDS / chaserMs : 0.0f;
    LOG_INFO("playerbots",
             "[AW] {} walk end {}: after {} ms, walked {:.1f} yd, arrived {}, lost {} of 1000 health, refused {}, "
             "chasers{}; blows {}, first at {:.1f} yd, dazes {}, speed bot {:.2f} chasers {:.2f} yd/s",
             bot->GetName(), words[outcome], walk.started ? SinceMs(walk) : 0, walk.walked, walk.arrived ? 1 : 0, lost,
             walk.refused, chasers.str(), walk.blows, walk.firstBlowGap, walk.dazes, botSpeed, chaserSpeed);
    Mark(bot, "walk_speed", static_cast<uint32>(Tenths(botSpeed)), Tenths(chaserSpeed));
    Mark(bot, "walk_end", outcome, lost);
}

// One update of a walk (a copy); the end's outcome when it ended
std::optional<uint32> Step(PlayerbotAI* botAI, Player* bot, Walk& walk)
{
    if (!walk.started)
    {
        if (!bot->IsAlive())
            return OUTCOME_DIED;
        if (!StartWalk(botAI, bot, walk))
            return OUTCOME_NO_FIGHT;
    }
    if (!bot->IsAlive())
        return OUTCOME_DIED;
    if (!bot->IsInWorld() || bot->GetMapId() != walk.mapId)
        return OUTCOME_GONE;

    uint32 const now = getMSTime();
    uint32 const stepMs = getMSTimeDiff(walk.lastMs, now);
    walk.lastMs = now;
    uint32 const health = bot->GetHealth();
    walk.lowestHealth = std::min(walk.lowestHealth, health);
    if (health < walk.lastHealth)
        NoteBlow(bot, walk);
    walk.lastHealth = health;
    float const step = std::hypot(bot->GetPositionX() - walk.lastX, bot->GetPositionY() - walk.lastY);
    walk.walked += step;
    walk.lastX = bot->GetPositionX();
    walk.lastY = bot->GetPositionY();
    bool const moving = Moving(bot);
    if (walk.moving && moving)
    {
        walk.run += step;
        walk.runMs += stepMs;
    }
    walk.moving = moving;
    if (!walk.arrived && bot->GetExactDist2d(walk.x, walk.y) <= ARRIVED_YARDS)
    {
        walk.arrived = true;
        LOG_INFO("playerbots", "[AW] {} walk arrived: after {} ms, walked {:.1f} yd", bot->GetName(), SinceMs(walk),
                 walk.walked);
        Mark(bot, "walk_arrived", SinceMs(walk), Tenths(walk.walked));
    }
    // A walk that stopped short (a root, a stun) goes on once the bot may move
    if (!walk.arrived && bot->movespline->Finalized() &&
        !Awareness::FleeWalk(botAI, walk.mapId, walk.x, walk.y, walk.z))
        ++walk.refused;

    NoteAuras(bot, walk);
    AddChasers(bot, walk, true);
    FollowChasers(bot, walk, stepMs);
    if (std::none_of(walk.chasers.begin(), walk.chasers.end(),
                     [](Chaser const& c) { return c.state == ChaserState::Chasing; }))
        return OUTCOME_RESET;
    if (SinceMs(walk) > WALK_TTL_MS)
        return OUTCOME_DEADLINE;
    return std::nullopt;
}
}  // namespace

bool AwarenessWalk::HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::istringstream words{std::string(rest)};
    std::string mode;
    words >> mode;
    Walk walk;
    walk.away = mode == "away";
    bool valid = false;
    if (walk.away)
    {
        valid = static_cast<bool>(words >> walk.yards) && walk.yards > 0.0f && walk.yards <= MAX_YARDS;
        float angle = 0.0f;
        if (valid && words >> angle)
            walk.angle = angle;
    }
    else if (mode == "to")
        valid = static_cast<bool>(words >> walk.x >> walk.y >> walk.z);
    if (!valid)
    {
        handler->SendErrorMessage(
            "Usage: .playerbots aw walk <bot> away <yards up to {:.0f}> [<angle>] | to <x> <y> <z>", MAX_YARDS);
        return false;
    }

    walk.postedMs = getMSTime();
    {
        std::lock_guard<std::mutex> guard(walksLock);
        // A walk of a bot that logged out stays until here
        for (auto it = walks.begin(); it != walks.end();)
            it = GetMSTimeDiffToNow(it->second.postedMs) > WALK_TTL_MS + POST_TTL_MS ? walks.erase(it) : std::next(it);
        walk.post = ++lastPost;
        walks[botAI->GetBot()->GetGUID()] = walk;
        walkCount.store(static_cast<uint32>(walks.size()), std::memory_order_relaxed);
    }

    // The constraint passive with the walk (not before: the bot fights until the walk is taken); its order is taken
    // in combat too, at the same update as the walk
    TravelOrder order;
    order.on = TestConstraints::PASSIVE;
    order.place = "aw walk";
    order.postedMs = walk.postedMs;
    TravelOrders::Post(botAI, std::move(order));
    handler->PSendSysMessage("AW walk: {} {} ordered; see [AW] {} walk", botAI->GetBot()->GetName(), std::string(rest),
                             botAI->GetBot()->GetName());
    return true;
}

bool AwarenessWalk::Update(PlayerbotAI* botAI, Player* bot)
{
    if (!walkCount.load(std::memory_order_relaxed))
        return false;

    Walk walk;
    {
        std::lock_guard<std::mutex> guard(walksLock);
        auto const found = walks.find(bot->GetGUID());
        if (found == walks.end())
            return false;
        walk = found->second;
    }

    std::optional<uint32> const outcome = Step(botAI, bot, walk);
    if (outcome)
        EndWalk(bot, walk, *outcome);

    std::lock_guard<std::mutex> guard(walksLock);
    auto const found = walks.find(bot->GetGUID());
    if (found == walks.end() || found->second.post != walk.post)
        return found != walks.end();  // a new post: taken at the next update
    if (outcome)
        walks.erase(found);
    else
        found->second = std::move(walk);
    walkCount.store(static_cast<uint32>(walks.size()), std::memory_order_relaxed);
    return !outcome;
}
