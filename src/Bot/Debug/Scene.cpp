/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Scene.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <ostream>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotWatch.h"
#include "GitRevision.h"
#include "MoveSpline.h"
#include "NewRpgInfo.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SceneFormat.h"
#include "Steering.h"
#include "SteeringRules.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"
#include "WorldLogWriter.h"

std::atomic<bool> Scene::anyScene{false};

namespace
{
static_assert(SceneFormat::UNITS_MAX == AwarenessRules::PICTURE_SIZE, "a frame holds the whole picture");
static_assert(SceneFormat::ROUTE_POINTS == AwarenessRules::PATH_AHEAD_POINTS, "a frame holds the route ahead");
static_assert(SceneFormat::NO_BAND == AwarenessRules::NO_BAND_YARDS, "no band is null in the file");

// BotWatch's WATCH_SLOTS: the watched bots at once
constexpr size_t SLOTS = 16;

struct Recording
{
    SceneFormat::Ring ring;
    SceneFormat::Clock clock;
    uint32 decisionSeq = 0;
    // The frames' own picture (Awareness::Snapshot): the bot's cached Look is up to FRESH_OUTSIDE_MS old outside a
    // fight, so most frames would show units where they stood seconds ago, and filling the bot's own store more often
    // would change what the watched bot knows
    Awareness::Store store;
};

// A slot's key (a guid counter, 0: free) is read by the map threads; key and recording change only on the world thread
// while no map update runs
struct Slot
{
    std::atomic<uint32> key{0};
    std::unique_ptr<Recording> recording;
};

std::array<Slot, SLOTS> slots;

Slot* SlotOf(uint32 key)
{
    if (!key)
        return nullptr;

    for (Slot& slot : slots)
        if (slot.key.load(std::memory_order_relaxed) == key)
            return &slot;
    return nullptr;
}

std::string_view WordOf(char const* word) { return word ? std::string_view(word) : std::string_view(); }

// While the walk holds the bot (a wait, a danger) its move is stopped: the way the walk kept from where it stood and
// that way's end, which it walks on when the hold ends (Steering.h, `keptHeights`); the layer's own short orders are
// not the bot's way. A way cut at its last point has no end of its own. False: no hold, the running move is the way
bool FillKept(PlayerbotAI* botAI, SceneFormat::Frame& frame)
{
    Steering::Store const* const steer = botAI->steering.get();
    if (!steer || steer->hold == SteeringRules::WalkHold::None || !Steering::Walks(botAI))
        return false;

    SteeringRules::WayHeights const& kept = steer->keptHeights;
    size_t const count = std::min(kept.count, kept.points.size());
    for (size_t i = 1; i < count && frame.wayCount < SceneFormat::WAY_POINTS; ++i)
        frame.way[frame.wayCount++] = {kept.points[i].x, kept.points[i].y, kept.z[i]};
    if (count > 1 && count < kept.points.size())
    {
        frame.hasGoal = true;
        frame.goal = {kept.points[count - 1].x, kept.points[count - 1].y, kept.z[count - 1]};
    }
    return true;
}

// The subject and its way: the points left of its running move and its goal (the move's end), or the walk's kept way
// while it holds the bot (FillKept); none standing. An initialized spline only: a unit that never moved has empty
// arrays (WalkState.cpp's crash)
void FillBody(PlayerbotAI* botAI, Player* bot, SceneFormat::Frame& frame)
{
    SceneFormat::Self& self = frame.self;
    self.guid = bot->GetGUID().GetRawValue();
    self.level = bot->GetLevel();
    self.x = bot->GetPositionX();
    self.y = bot->GetPositionY();
    self.z = bot->GetPositionZ();
    self.o = bot->GetOrientation();
    self.hp = bot->GetHealthPct();
    self.mounted = bot->IsMounted();
    self.fight = bot->IsInCombat();

    Movement::MoveSpline const* const spline = bot->movespline;
    if (!spline || !spline->Initialized() || spline->Finalized())
    {
        FillKept(botAI, frame);
        return;
    }

    self.speed = spline->Velocity();
    if (FillKept(botAI, frame))
        return;
    auto const& path = spline->_Spline().getPoints();
    int32 const last = spline->_Spline().last();
    for (int32 i = spline->_currentSplineIdx() + 1;
         i >= 0 && i <= last && static_cast<size_t>(i) < path.size() && frame.wayCount < SceneFormat::WAY_POINTS; ++i)
        frame.way[frame.wayCount++] = {path[i].x, path[i].y, path[i].z};
    G3D::Vector3 const goal = spline->FinalDestination();
    frame.hasGoal = true;
    frame.goal = {goal.x, goal.y, goal.z};
}

// The walk's stored answer on this creature (its last look), empty when it met none
std::string_view AnswerOn(Steering::Store const* steer, uint64 guid)
{
    if (!steer)
        return {};

    for (size_t i = 0; i < steer->walkSeenCount && i < steer->walkSeen.size(); ++i)
        if (steer->walkSeen[i].id == guid)
            return SteeringRules::WordOf(steer->walkSeen[i].last);
    return {};
}

// What holds it: the layer's state, the walk's answer with its creature, the status and the order
void FillHeld(PlayerbotAI* botAI, SceneFormat::Frame& frame)
{
    frame.layer = WordOf(Steering::LayerState(botAI));
    if (Steering::Store const* const steer = botAI->steering.get())
        for (size_t i = 0; i < steer->walkSeenCount && i < steer->walkSeen.size(); ++i)
            if (steer->walkSeen[i].last != SteeringRules::WalkAnswer::Nothing)
            {
                frame.walkAnswer = SteeringRules::WordOf(steer->walkSeen[i].last);
                frame.walkGuid = steer->walkSeen[i].id;
                break;
            }
    frame.status = WordOf(WorldLog::NewRpgStatusWord(static_cast<int32>(botAI->rpgInfo.GetStatus())));
    frame.order = BotWatch::OrderText(botAI);
}

void FillUnits(Steering::Store const* steer, AwarenessRules::Picture const& picture, SceneFormat::Frame& frame)
{
    for (size_t i = 0; i < picture.count && i < SceneFormat::UNITS_MAX; ++i)
    {
        AwarenessRules::Seen const& seen = picture.units[i];
        SceneFormat::Unit& unit = frame.units[frame.unitCount++];
        unit.guid = seen.guid;
        unit.entry = seen.entry;
        unit.levelDiff = seen.levelDiff;
        unit.rank = AwarenessRules::Word(seen.rank);
        unit.side = AwarenessRules::Word(seen.side);
        unit.x = seen.x;
        unit.y = seen.y;
        unit.z = seen.z;
        unit.home = {seen.homeX, seen.homeY, seen.homeZ};
        unit.reach = seen.reachYards;
        unit.band = seen.bandYards;
        unit.sight = seen.inSight;
        unit.endSees = seen.endSees;
        unit.motion = AwarenessRules::Word(seen.motion);
        unit.wander = seen.wanderYards;
        unit.routeCount = std::min<uint8>(seen.aheadCount, static_cast<uint8>(SceneFormat::ROUTE_POINTS));
        for (size_t p = 0; p < unit.routeCount; ++p)
        {
            unit.routeX[p] = seen.aheadX[p];
            unit.routeY[p] = seen.aheadY[p];
        }
        unit.fights = seen.fightsGuid;
        unit.answer = AnswerOn(steer, seen.guid);
    }
}
}  // namespace

void Scene::Sample(PlayerbotAI* botAI, Player* bot)
{
    Slot* const slot = SlotOf(bot->GetGUID().GetCounter());
    if (!slot || !slot->recording)
        return;

    Recording& recording = *slot->recording;
    if (!SceneFormat::Due(recording.clock, getMSTime()))
        return;

    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "watch scene", nullptr) : nullptr;
    Awareness::Snapshot(botAI, bot, recording.store);
    SceneFormat::Frame& frame = recording.ring.Next();
    frame.t = WorldLog::NowMs();
    FillBody(botAI, bot, frame);
    FillHeld(botAI, frame);
    BotWatch::DecisionsAfter(
        bot->GetGUID().GetCounter(), recording.decisionSeq,
        [&frame](std::string_view kind, std::string const& choice, std::string const& reason, float value)
        {
            if (frame.decisionCount >= SceneFormat::DECISIONS_MAX)
                return;
            SceneFormat::Decision& decision = frame.decisions[frame.decisionCount++];
            decision.kind = kind;
            decision.choice = choice;
            decision.reason = reason;
            decision.value = value;
        });
    FillUnits(botAI->steering.get(), recording.store.picture, frame);
    if (pmo)
        pmo->finish();
}

void Scene::Follow(std::vector<uint32> const& bots)
{
    // No writer, no file: nothing is recorded while the world log is off
    bool const record = WorldLog::Active();
    for (Slot& slot : slots)
    {
        uint32 const key = slot.key.load(std::memory_order_relaxed);
        if (key && (!record || std::find(bots.begin(), bots.end(), key) == bots.end()))
        {
            slot.key.store(0, std::memory_order_relaxed);
            slot.recording.reset();
        }
    }

    bool any = false;
    for (uint32 const key : bots)
    {
        if (!record)
            break;
        if (!key)
            continue;
        if (SlotOf(key))
        {
            any = true;
            continue;
        }
        for (Slot& slot : slots)
            if (!slot.key.load(std::memory_order_relaxed))
            {
                slot.recording = std::make_unique<Recording>();
                slot.key.store(key, std::memory_order_relaxed);
                any = true;
                break;
            }
    }
    anyScene.store(any, std::memory_order_relaxed);
}

std::string Scene::Write(Player* bot, std::string_view name)
{
    if (!WorldLog::Active())
        return "WORLDLOG off: Playerbots.WorldLog.Dir was empty at startup";

    Slot* const slot = SlotOf(bot->GetGUID().GetCounter());
    if (!slot || !slot->recording)
        return "not watched, no scene (playerbots watch <bot> first)";

    SceneFormat::Ring const& ring = slot->recording->ring;
    if (!ring.Count())
        return "no frame yet";

    auto const frames = std::make_shared<std::vector<SceneFormat::Frame>>(ring.Ordered());
    SceneFormat::Header header;
    std::filesystem::path session(WorldLog::Dir());
    if (!session.has_filename())
        session = session.parent_path();
    header.session = session.filename().string();
    header.subject = "bot";
    header.who = bot->GetName();
    header.map = bot->GetMapId();
    header.instance = bot->GetInstanceId();
    header.core = GitRevision::GetHash();

    // WorldLog::Dir() is <store>/<instance>/raw/<session>
    std::filesystem::path const file = session.parent_path().parent_path().parent_path() / "scenes" / header.session /
                                       SceneFormat::FileName(WorldLog::NowMs(), header.who, name);
    double const seconds = static_cast<double>(frames->back().t - frames->front().t) / 1000.0;
    size_t const count = frames->size();
    bool const queued = WorldLogWriter::Instance().EnqueueFile(
        file.string(), [header, frames](std::ostream& out) { return SceneFormat::WriteFile(out, header, *frames); });
    if (!queued)
        return "the world log's writer does not run, not written";

    return Acore::StringFormat("{} frames over {:.1f} s to {}", count, seconds, file.generic_string());
}
