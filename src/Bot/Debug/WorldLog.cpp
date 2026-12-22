/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WorldLog.h"

#include <atomic>
#include <chrono>
#include <vector>

#include "Chat.h"
#include "Config.h"
#include "ContentLocks.h"
#include "EventCalendar.h"
#include "EventLog.h"
#include "GameEventMgr.h"
#include "GameTime.h"
#include "Log.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StallLog.h"
#include "WorldLogSelftest.h"
#include "WorldLogWriter.h"

namespace
{
constexpr uint32 DEFAULT_REALM_ID = 1;

std::atomic<bool> s_active{false};  // published with release after s_dir is written
std::string s_dir;                  // written once at startup, before s_active
std::atomic<uint32> s_stateSeconds{WorldLogFormat::Settings{}.stateSeconds};
std::atomic<uint32> s_segmentMinutes{WorldLogFormat::Settings{}.segmentMinutes};
std::atomic<uint32> s_queueRows{WorldLogFormat::Settings{}.queueRows};
std::atomic<uint32> s_realmId{DEFAULT_REALM_ID};
std::atomic<uint32> s_recorderSeconds{WorldLogFormat::RECORDER_SECONDS};
std::atomic<uint32> s_recorderActions{WorldLogFormat::RECORDER_ACTIONS};
std::atomic<uint32> s_recorderEvents{WorldLogFormat::RECORDER_EVENTS};
std::atomic<uint32> s_recorderCooldown{WorldLogFormat::RECORDER_COOLDOWN_SECONDS};
bool s_dirChangeLogged = false;  // world thread only
}  // namespace

WorldLogOptions& WorldLog::Options()
{
    static WorldLogOptions options;
    return options;
}

void WorldLog::LoadConfig(bool reload)
{
    // The rows already warn and clamp to the same bounds, so the Clamp calls only apply the SegmentMinutes round-down
    WorldLogOptions const& options = Options();
    WorldLogFormat::Settings const settings =
        WorldLogFormat::ClampSettings(options.StateSeconds, options.SegmentMinutes, options.QueueRows);
    s_stateSeconds.store(settings.stateSeconds, std::memory_order_relaxed);
    s_segmentMinutes.store(settings.segmentMinutes, std::memory_order_relaxed);
    s_queueRows.store(settings.queueRows, std::memory_order_relaxed);

    WorldLogFormat::RecorderSettings const recorder = WorldLogFormat::ClampRecorderSettings(
        options.RecorderSeconds, options.RecorderActions, options.RecorderEvents, options.RecorderCooldownSeconds);
    s_recorderSeconds.store(recorder.seconds, std::memory_order_relaxed);
    s_recorderActions.store(recorder.actions, std::memory_order_relaxed);
    s_recorderEvents.store(recorder.events, std::memory_order_relaxed);
    s_recorderCooldown.store(recorder.cooldownSeconds, std::memory_order_relaxed);
    // The stall limit is on also while the world log is off: the Playerbots.log line still names the cause
    StallLog::Configure(options.StallMs);

    std::string const& dir = options.Dir;
    if (!reload)
    {
        s_dir = dir;
        s_realmId.store(sConfigMgr->GetOption<uint32>("RealmID", DEFAULT_REALM_ID), std::memory_order_relaxed);
        s_active.store(!s_dir.empty(), std::memory_order_release);
    }
    else if (dir != s_dir && !s_dirChangeLogged)
    {
        s_dirChangeLogged = true;
        LOG_WARN(
            "playerbots",
            "[WorldLog] reload: Playerbots.WorldLog.Dir = \"{}\" is ignored until restart; the log stays in \"{}\"",
            dir, s_dir);
    }

    LOG_INFO("playerbots", "[WorldLog] {}Dir = \"{}\"{}, StateSeconds = {}, SegmentMinutes = {}, QueueRows = {}",
             reload ? "reload: " : "", s_dir, Active() ? "" : " (off)", settings.stateSeconds, settings.segmentMinutes,
             settings.queueRows);
    LOG_INFO(
        "playerbots",
        "[WorldLog] {}RecorderSeconds = {}{}, RecorderActions = {}, RecorderEvents = {}, RecorderCooldownSeconds = "
        "{}",
        reload ? "reload: " : "", recorder.seconds, recorder.seconds ? "" : " (recorder off)", recorder.actions,
        recorder.events, recorder.cooldownSeconds);

    if (reload && Active())
    {
        uint64 const t = NowMs();
        std::string const text = WorldLogFormat::ReloadText(settings);
        WorldLogWriter::Instance().EnqueueWorldLog(
            WorldLogFormat::Stream::Meta,
            WorldLogFormat::FormatMetaRow(
                {t, WorldLogFormat::META_RELOAD, settings.stateSeconds, settings.segmentMinutes, text}),
            1, t);
    }
}

bool WorldLog::Active() { return s_active.load(std::memory_order_acquire); }

std::string const& WorldLog::Dir() { return s_dir; }

WorldLogFormat::Settings WorldLog::CurrentSettings()
{
    WorldLogFormat::Settings settings;
    settings.stateSeconds = s_stateSeconds.load(std::memory_order_relaxed);
    settings.segmentMinutes = s_segmentMinutes.load(std::memory_order_relaxed);
    settings.queueRows = s_queueRows.load(std::memory_order_relaxed);
    return settings;
}

WorldLogFormat::RecorderSettings WorldLog::CurrentRecorderSettings()
{
    WorldLogFormat::RecorderSettings settings;
    settings.seconds = s_recorderSeconds.load(std::memory_order_relaxed);
    settings.actions = s_recorderActions.load(std::memory_order_relaxed);
    settings.events = s_recorderEvents.load(std::memory_order_relaxed);
    settings.cooldownSeconds = s_recorderCooldown.load(std::memory_order_relaxed);
    return settings;
}

uint32 WorldLog::RealmId() { return s_realmId.load(std::memory_order_relaxed); }

uint64 WorldLog::NowMs()
{
    // the wall clock read once, at the first row; any thread
    static auto const wallAnchor = std::chrono::system_clock::now();
    static auto const steadyAnchor = std::chrono::steady_clock::now();
    return WorldLogFormat::RowClockMs(wallAnchor, steadyAnchor, std::chrono::steady_clock::now());
}

WorldLogFormat::FocusPoint WorldLog::FocusPointOf(Player* player)
{
    WorldLogFormat::FocusPoint point;
    point.map = player->GetMapId();
    point.instance = player->GetInstanceId();
    point.x = player->GetPositionX();
    point.y = player->GetPositionY();
    return point;
}

bool WorldLog::HandleSelftestCommand(ChatHandler* handler, char const* /*args*/)
{
    std::vector<std::string> failures;
    uint32 const checks = WorldLogFormat::Selftest(failures);
    for (std::string const& failure : failures)
        handler->PSendSysMessage("WORLDLOG selftest FAIL: {}", failure);

    handler->PSendSysMessage("WORLDLOG selftest: {} checks, {} failures{}", checks, failures.size(),
                             failures.empty() ? " (PASS)" : "");
    return true;
}

bool WorldLog::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    if (!Active())
    {
        handler->PSendSysMessage("WORLDLOG off: Playerbots.WorldLog.Dir was empty at startup");
        return true;
    }

    for (std::string const& line : WorldLogWriter::Instance().WorldLogStatus())
        handler->PSendSysMessage("{}", line);
    handler->PSendSysMessage("{}", RecorderStatus());

    return true;
}

namespace
{
// The governed events that run this session, so a check can tell a running holiday's quest from an ended one's
void LogCalendar()
{
    Acore::EventCalendar::State const& calendar = sGameEventMgr->GetCalendarState();
    if (!WorldLog::Active() || !calendar.PhaseId)
        return;

    std::string events;
    for (uint16 const eventId : sGameEventMgr->GetActiveEventList())
        if (Acore::EventCalendar::IsGoverned(eventId))
            events += (events.empty() ? "" : " ") + std::to_string(eventId);

    uint64 const t = WorldLog::NowMs();
    WorldLogWriter::Instance().EnqueueWorldLog(
        WorldLogFormat::Stream::Meta,
        WorldLogFormat::FormatMetaRow({t, WorldLogFormat::META_CALENDAR, calendar.PhaseId,
                                       (GameTime::GetGameTime().count() - calendar.Start) / MINUTE, events}),
        1, t);
}
}  // namespace

class WorldLogWorldScript : public WorldScript
{
public:
    WorldLogWorldScript() : WorldScript("WorldLogWorldScript", {WORLDHOOK_ON_STARTUP}) {}

    // The first config walk (PlayerbotAIConfig::Initialize) comes before OnStartup; a `.reload config` re-applies the
    // options from ConfigTablesWorldScript, after its walk
    void OnStartup() override
    {
        WorldLog::LoadConfig(false);
        // The session's tier row (bot 0, no place), where a module filled the closed places (global progression): its
        // own startup hook runs before the log is active
        if (uint32 const tier = ContentLocks::Current().tier)
            EventLog::EmitAt(0, WorldLogFormat::Place{}, EventLog::EventType::Tier, "startup", tier);
        LogCalendar();
    }
};

void AddWorldLogHooks();

void AddSC_world_log()
{
    new WorldLogWorldScript();
    AddWorldLogHooks();
}
