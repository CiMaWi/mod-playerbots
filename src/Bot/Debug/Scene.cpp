/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Scene.h"

#include <algorithm>
#include <array>
#include <deque>
#include <filesystem>
#include <memory>
#include <ostream>
#include <sstream>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "AwarenessStore.h"
#include "BotWatch.h"
#include "Chat.h"
#include "GitRevision.h"
#include "Log.h"
#include "MoveSpline.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SceneFormat.h"
#include "Steering.h"
#include "SteeringRules.h"
#include "SteeringStore.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"
#include "WorldLogWriter.h"

std::atomic<bool> Scene::anyScene{false};
std::atomic<bool> Scene::anyPlayer{false};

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

// The players that record at once (AT3b)
constexpr size_t PLAYER_SLOTS = 8;

// A player's recording (AT3b): no AI, so no store of its own to read; the frames' picture is filled into this one
struct PlayerRecording
{
    SceneFormat::Pile pile;
    SceneFormat::Clock clock;
    Awareness::Store store;
};

// As Slot: the key is read by the map threads; key and recording change only on the world thread
struct PlayerSlot
{
    std::atomic<uint32> key{0};
    std::unique_ptr<PlayerRecording> recording;
};

std::array<PlayerSlot, PLAYER_SLOTS> players;

PlayerSlot* PlayerSlotOf(uint32 key)
{
    if (!key)
        return nullptr;

    for (PlayerSlot& slot : players)
        if (slot.key.load(std::memory_order_relaxed) == key)
            return &slot;
    return nullptr;
}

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
// that way's end, which it walks on when the hold ends (SteeringStore.h, `keptHeights`); the layer's own short orders
// are not the bot's way. A way cut at its last point has no end of its own. False: no hold, the running move is the way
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

// The subject's pace: the running move's speed (a server's move: a bot's walk, a flight, the test player's route),
// else the speed its movement flags name (a client's own move: a player's frames), 0 standing. An initialized spline
// only: a unit that never moved has empty arrays (WalkState.cpp's crash)
float PaceOf(Player* subject)
{
    Movement::MoveSpline const* const spline = subject->movespline;
    if (spline && spline->Initialized() && !spline->Finalized())
        return spline->Velocity();
    if (!subject->isMoving())
        return 0.0f;

    bool const back = subject->HasUnitMovementFlag(MOVEMENTFLAG_BACKWARD);
    if (subject->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING))
        return subject->GetSpeed(back ? MOVE_SWIM_BACK : MOVE_SWIM);
    if (subject->HasUnitMovementFlag(MOVEMENTFLAG_FLYING))
        return subject->GetSpeed(back ? MOVE_FLIGHT_BACK : MOVE_FLIGHT);
    if (back)
        return subject->GetSpeed(MOVE_RUN_BACK);
    return subject->GetSpeed(subject->HasUnitMovementFlag(MOVEMENTFLAG_WALKING) ? MOVE_WALK : MOVE_RUN);
}

// The subject and its way: the points left of its running move and its goal (the move's end), or the walk's kept way
// while it holds the bot (FillKept); none standing. A player (botAI null, AT3b) has no way: where it goes is its own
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
    self.speed = PaceOf(bot);
    if (!botAI)
        return;

    Movement::MoveSpline const* const spline = bot->movespline;
    if (!spline || !spline->Initialized() || spline->Finalized())
    {
        FillKept(botAI, frame);
        return;
    }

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
        unit.homePoint = {seen.homeX, seen.homeY, seen.homeZ};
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

// The header's session and core set; returns the store (WorldLog::Dir() is <store>/<instance>/raw/<session>)
std::filesystem::path StampSession(SceneFormat::Header& header)
{
    std::filesystem::path session(WorldLog::Dir());
    if (!session.has_filename())
        session = session.parent_path();
    header.session = session.filename().string();
    header.core = GitRevision::GetHash();
    return session.parent_path().parent_path().parent_path();
}

// <store>/scenes/<session>/<utc>-<who>[-<name>].jsonl, the header's session set
std::filesystem::path SceneFile(SceneFormat::Header& header, std::string_view who, std::string_view name)
{
    std::filesystem::path const store = StampSession(header);
    return store / "scenes" / header.session / SceneFormat::FileName(WorldLog::NowMs(), who, name);
}

// World thread: the frames handed to the writer thread, which formats them; the reply (frames and file, or why none)
template <class Frames>
std::string Queue(SceneFormat::Header const& header, std::shared_ptr<Frames const> frames,
                  std::filesystem::path const& file)
{
    double const seconds = static_cast<double>(frames->back().t - frames->front().t) / 1000.0;
    size_t const count = frames->size();
    bool const queued = WorldLogWriter::Instance().EnqueueFile(
        file.string(), [header, frames](std::ostream& out) { return SceneFormat::WriteFile(out, header, *frames); });
    if (!queued)
        return "the world log's writer does not run, not written";

    return Acore::StringFormat("{} frames over {:.1f} s to {}", count, seconds, file.generic_string());
}

// World thread: the recording ends, its slot is free; `anyPlayer` stays true only while another records
void EndRecording(PlayerSlot& slot)
{
    slot.key.store(0, std::memory_order_relaxed);
    slot.recording.reset();
    bool any = false;
    for (PlayerSlot const& other : players)
        any = any || other.key.load(std::memory_order_relaxed) != 0;
    Scene::anyPlayer.store(any, std::memory_order_relaxed);
}

// World thread: a player's frames written under `name` (or to `to`, a whole path); with `end` the recording ends and
// its slot is free
std::string WritePlayer(PlayerSlot& slot, Player* player, std::string_view name, bool end,
                        std::filesystem::path const& to = {})
{
    PlayerRecording& recording = *slot.recording;
    std::string reply = "no frame yet";
    if (recording.pile.Count())
    {
        SceneFormat::Header header;
        header.subject = "player";
        header.who = player->GetName();
        header.map = player->GetMapId();
        header.instance = player->GetInstanceId();
        // The end moves the frames out; a piece (a mark) copies them and the recording goes on
        auto frames = end ? std::make_shared<std::deque<SceneFormat::Frame>>(recording.pile.Take())
                          : std::make_shared<std::deque<SceneFormat::Frame>>(recording.pile.Frames());
        std::filesystem::path file = to;
        if (file.empty())
            file = SceneFile(header, "player", name);
        else
            StampSession(header);
        reply = Queue<std::deque<SceneFormat::Frame>>(header, frames, file);
    }
    if (end)
        EndRecording(slot);
    return reply;
}

constexpr char const* SCENE_USAGE =
    "WATCH: scene: usage: .playerbots scene me start|stop [<name>] (a game master or the console names a character "
    "instead of me)";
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

    SceneFormat::Header header;
    header.subject = "bot";
    header.who = bot->GetName();
    header.map = bot->GetMapId();
    header.instance = bot->GetInstanceId();
    std::filesystem::path const file = SceneFile(header, header.who, name);
    return Queue<std::vector<SceneFormat::Frame>>(
        header, std::make_shared<std::vector<SceneFormat::Frame>>(ring.Ordered()), file);
}

void Scene::SamplePlayer(Player* player, bool now)
{
    PlayerSlot* const slot = PlayerSlotOf(player->GetGUID().GetCounter());
    if (!slot || !slot->recording || !player->IsInWorld())
        return;

    PlayerRecording& recording = *slot->recording;
    // Full, it waits for the world thread's write (UpdatePlayers); `now` (a death) takes its frame out of turn
    if (recording.pile.Full() || (!SceneFormat::Due(recording.clock, getMSTime()) && !now))
        return;

    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "scene player", nullptr) : nullptr;
    // The same picture as a bot's, the AI's inputs neutral (Picture.cpp FillSelf); it reads the player and the
    // world and changes neither
    Awareness::Snapshot(nullptr, player, recording.store);
    SceneFormat::Frame& frame = *recording.pile.Next();
    frame.t = WorldLog::NowMs();
    FillBody(nullptr, player, frame);
    FillUnits(nullptr, recording.store.picture, frame);
    if (pmo)
        pmo->finish();
}

void Scene::UpdatePlayers()
{
    for (PlayerSlot& slot : players)
    {
        uint32 const key = slot.key.load(std::memory_order_relaxed);
        if (!key || !slot.recording || !slot.recording->pile.Full())
            continue;

        Player* const player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(key));
        if (!player)
        {
            // Not reached: a logout writes first (OnLogout)
            EndRecording(slot);
            continue;
        }
        std::string const reply = WritePlayer(slot, player, "30min", true);
        LOG_INFO("playerbots", "WATCH: scene {}: thirty minutes, the recording ends: {}", player->GetName(), reply);
        if (WorldSession* const session = player->GetSession())
            ChatHandler(session).PSendSysMessage("WATCH: scene {}: thirty minutes, the recording ends: {}",
                                                 player->GetName(), reply);
    }
}

void Scene::OnLogout(Player* player)
{
    PlayerSlot* const slot = PlayerSlotOf(player->GetGUID().GetCounter());
    if (!slot || !slot->recording)
        return;

    std::string const reply = WritePlayer(*slot, player, "logout", true);
    LOG_INFO("playerbots", "WATCH: scene {}: logout, the recording ends: {}", player->GetName(), reply);
}

std::string Scene::StartPlayer(Player* player)
{
    if (!WorldLog::Active())
        return "WORLDLOG off: Playerbots.WorldLog.Dir was empty at startup";
    if (PlayerSlot const* const slot = PlayerSlotOf(player->GetGUID().GetCounter()))
        return Acore::StringFormat("a scene recording runs already ({} frames)",
                                   slot->recording ? slot->recording->pile.Count() : 0);

    auto const open = std::find_if(players.begin(), players.end(),
                                   [](PlayerSlot const& each) { return !each.key.load(std::memory_order_relaxed); });
    if (open == players.end())
        return Acore::StringFormat("{} players record already, none more", PLAYER_SLOTS);
    open->recording = std::make_unique<PlayerRecording>();
    open->key.store(player->GetGUID().GetCounter(), std::memory_order_relaxed);
    anyPlayer.store(true, std::memory_order_relaxed);
    return {};
}

bool Scene::StopPlayer(Player* player, std::string const& file, std::string& reply)
{
    PlayerSlot* const slot = PlayerSlotOf(player->GetGUID().GetCounter());
    if (!slot || !slot->recording)
    {
        reply = "not recording";
        return false;
    }
    bool const frames = slot->recording->pile.Count() > 0;
    reply = WritePlayer(*slot, player, {}, true, std::filesystem::path(file));
    return frames;
}

std::string Scene::MarkPiece(Player* marker, std::string_view name)
{
    PlayerSlot* const slot = PlayerSlotOf(marker->GetGUID().GetCounter());
    if (!slot || !slot->recording)
        return {};

    return Acore::StringFormat("; scene me: {}", WritePlayer(*slot, marker, name, false));
}

bool Scene::HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string who;
    std::string verb;
    std::string name;
    in >> who >> verb;
    std::getline(in >> std::ws, name);
    if (who.empty() || (verb != "start" && verb != "stop"))
    {
        handler->SendSysMessage(SCENE_USAGE);
        return true;
    }

    WorldSession* const session = handler->GetSession();
    Player* player = nullptr;
    if (who == "me")
    {
        player = session ? session->GetPlayer() : nullptr;
        if (!player)
        {
            handler->PSendSysMessage("WATCH: scene me: the console has no character; name one instead of me");
            return true;
        }
    }
    else if (session && session->GetSecurity() < SEC_GAMEMASTER)
    {
        handler->PSendSysMessage("WATCH: scene: naming a character is for game masters and the console; use me");
        return true;
    }
    else
        player = normalizePlayerName(who) ? ObjectAccessor::FindPlayerByName(who) : nullptr;

    if (!player || !player->IsInWorld())
        handler->PSendSysMessage("WATCH: scene: no character {} in the world", who);
    // Before the bot test: a player who turned on its self-bot during the recording still ends it
    else if (verb == "stop")
    {
        PlayerSlot* const slot = PlayerSlotOf(player->GetGUID().GetCounter());
        if (!slot || !slot->recording)
            handler->PSendSysMessage("WATCH: scene {}: not recording", player->GetName());
        else
            handler->PSendSysMessage("WATCH: scene {}: {}", player->GetName(), WritePlayer(*slot, player, name, true));
    }
    else if (GET_PLAYERBOT_AI(player))
        handler->PSendSysMessage("WATCH: scene: {} is a bot; .playerbots watch {} records it", player->GetName(),
                                 player->GetName());
    else if (std::string const why = StartPlayer(player); !why.empty())
        handler->PSendSysMessage("WATCH: scene {}: {}", player->GetName(), why);
    else
        handler->PSendSysMessage(
            "WATCH: scene {}: recording, two frames a second for at most thirty minutes; "
            ".playerbots scene me stop [<name>] writes it",
            player->GetName());
    return true;
}
