/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NaturalTrace.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>
#include <vector>

#include "BotSkill.h"
#include "Chat.h"
#include "Config.h"
#include "Log.h"
#include "MatchLog.h"
#include "MoveSpline.h"
#include "MovementHandlerScript.h"
#include "NaturalTraceBuffer.h"
#include "NaturalTraceConfig.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTestRecord.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Tokenize.h"

using namespace NaturalTraceBuffer;

namespace
{
constexpr size_t DateLength = 10;
constexpr float PercentRound = 0.5f;

std::atomic<uint64> QueuedBatches{0};
std::atomic<uint64> WrittenRows{0};
std::atomic<uint64> WrittenBytes{0};
// Binary files created (a header written)
std::atomic<uint64> WrittenFiles{0};
// The formats whose place was logged (bit 0 JSONL, bit 1 binary)
std::atomic<uint8> LoggedFormats{0};
// Set by Shutdown (before the sessions are kicked, while map threads still update): no trace begins after it
std::atomic<bool> Stopping{false};

// Map thread: hands a batch to the writer thread, which formats it (a pointer move here). Binary: the block, and the
// header when the writer finds the file new or empty
void WriteBatch(Batch&& batch)
{
    ++QueuedBatches;
    auto shared = std::make_shared<Batch>(std::move(batch));
    Place const& where = *shared->Where;
    if (where.Binary)
    {
        PvpTestRecordWriter::Instance().WriteLine(
            "trace", std::string(), std::string(),
            [shared]()
            {
                std::string bytes = BlockBytes(shared->Rows);
                WrittenRows += shared->Rows.size();
                WrittenBytes += bytes.size();
                return bytes;
            },
            where.Directory, where.File,
            [shared]()
            {
                std::string header = HeaderBytes(shared->MatchId, shared->Where->Instance, shared->Source,
                                                 shared->Interval, shared->Where->StartUnixMs);
                WrittenBytes += header.size();
                ++WrittenFiles;
                return header;
            });
        return;
    }

    PvpTestRecordWriter::Instance().WriteLine(
        "trace", where.Date, std::string(),
        [shared]()
        {
            std::string text = BatchText(*shared, PvpTestRecordWriter::JsonQuote(shared->MatchId));
            WrittenRows += shared->Rows.size();
            WrittenBytes += text.size();
            return text;
        },
        where.Directory);
}

Tracer& Global()
{
    static Tracer tracer(NaturalTrace::Live, &WriteBatch, []() { return getMSTime(); });
    return tracer;
}

std::string TraceDirectory()
{
    std::string dir = sPlayerbotAIConfig.NaturalTraceConfig.Dir;
    if (dir.empty())
    {
        dir = sConfigMgr->GetOption<std::string>("LogsDir", "", false);
        if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
            dir.push_back('/');

        dir += "natural";
    }

    if (dir.back() != '/' && dir.back() != '\\')
        dir.push_back('/');

    return dir;
}

std::string Today()
{
    std::string date = PvpTestRecordWriter::IsoTimeNow().substr(0, DateLength);
    date.erase(std::remove(date.begin(), date.end(), '-'), date.end());
    return date;
}

// Map thread, at a trace start (strings only, no I/O): where the unit's rows go. Binary: <root>/<instance>/<UTC day>/
// <match id>.ntr; a GM trace (no match id) gets one file per session, gm-<guid counter>-<unix seconds>.ntr
PlacePtr MakePlace(std::string const& matchId, uint64 guid)
{
    auto place = std::make_shared<Place>();
    place->Binary = sPlayerbotAIConfig.NaturalTraceConfig.Binary;
    place->Directory = TraceDirectory();
    if (!place->Binary)
    {
        place->Date = Today();
        return place;
    }

    uint64 const nowMs = static_cast<uint64>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Acore::Time::SystemNow().time_since_epoch()).count());
    place->Instance = MatchLog::ServerId();
    place->StartUnixMs = nowMs;
    place->Directory += SafeName(place->Instance) + "/" + PvpTestRecordWriter::IsoTimeNow().substr(0, DateLength) + "/";
    place->File = SafeName(matchId.empty() ? Acore::StringFormat("gm-{}-{}", guid, nowMs / 1000) : matchId) + ".ntr";
    return place;
}

// Map thread: what a pos row reads from the unit (its own fields only)
void ReadUnit(Player* player, Row& row)
{
    row.X = player->GetPositionX();
    row.Y = player->GetPositionY();
    row.Z = player->GetPositionZ();
    row.O = player->GetOrientation();
    row.MoveFlags = player->GetUnitMovementFlags();
    row.Moving = player->isMoving();
    row.Spline = player->movespline && !player->movespline->Finalized();
    row.Speed = player->GetSpeed(MOVE_RUN);
    Unit const* victim = player->GetVictim();
    row.Victim = victim ? victim->GetGUID().GetCounter() : 0;
    row.Health = static_cast<uint8>(std::min(100.0f, player->GetHealthPct() + PercentRound));
    row.Extra = -1;
    row.Extra2 = -1;
    Spell* spell = player->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    bool const channel = spell != nullptr;
    if (!spell)
        spell = player->GetCurrentSpell(CURRENT_GENERIC_SPELL);

    if (!spell || !spell->GetSpellInfo())
        return;

    row.Spell = spell->GetSpellInfo()->Id;
    row.CastState = static_cast<uint8>(spell->getState());
    int32 const remaining = spell->GetCastTimeRemaining();
    row.Extra2 = std::max(remaining, 0);
    if (!channel)
        row.Extra = std::max(spell->GetCastTime() - remaining, 0);
}

// The guid counter of a player whose mark is set (0 = not traced: pets, totems and creatures never are)
uint64 TracedGuid(Unit const* unit)
{
    if (!unit || !unit->IsPlayer())
        return 0;

    uint64 const guid = unit->GetGUID().GetCounter();
    return Global().Marked(guid) ? guid : 0;
}

void PushEvent(uint64 guid, Row const& row)
{
    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "NaturalTraceEvent");
    Global().Event(guid, row);
    if (pmo)
        pmo->finish();
}

uint64 UnitCounter(Unit const* unit) { return unit ? unit->GetGUID().GetCounter() : 0; }
}  // namespace

bool NaturalTrace::IsSelected(Player const* player) { return Any() && TracedGuid(player) != 0; }

void NaturalTrace::Sample(Player* player)
{
    uint64 const guid = player->GetGUID().GetCounter();
    Tracer& tracer = Global();
    if (!tracer.Marked(guid))
        return;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "NaturalTraceSample");
    tracer.Offer(guid, player->GetTarget().GetCounter(), [player](Row& row) { ReadUnit(player, row); });
    if (pmo)
        pmo->finish();
}

void NaturalTrace::OnBotCastStart(Player* bot, Spell* spell, Unit* target)
{
    uint64 const guid = TracedGuid(bot);
    // An instant cast, or a channel, has already been cast inside prepare (its finish row is written): only a cast
    // that is still the bot's current one and still preparing begins here
    if (!guid || !spell || bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) != spell ||
        spell->getState() != SPELL_STATE_PREPARING || !spell->GetSpellInfo())
        return;

    Row row;
    row.Kind = RowKind::CastStart;
    row.Spell = spell->GetSpellInfo()->Id;
    row.Target = UnitCounter(target);
    row.Extra = std::max(spell->GetCastTime(), 0);
    PushEvent(guid, row);
}

void NaturalTrace::OnInterrupted(Player* bot, uint32 spellId)
{
    uint64 const guid = TracedGuid(bot);
    if (!guid)
        return;

    Row row;
    row.Kind = RowKind::Interrupt;
    row.Spell = spellId;
    PushEvent(guid, row);
}

void NaturalTrace::OnSpellPrepare(Spell* spell, Unit* caster, SpellInfo const* spellInfo)
{
    uint64 const guid = TracedGuid(caster);
    if (!guid || spell->IsTriggered())
        return;

    // Every press of every traced unit. The core keeps only the remaining global cooldown, so it is read here, right
    // after prepare started it
    if (spellInfo && !spell->IsAutoRepeat())
    {
        Row press;
        press.Kind = RowKind::Press;
        press.Spell = spellInfo->Id;
        press.Extra = caster->ToPlayer()->GetSpellHistory()->GetRemainingGlobalCooldown(spellInfo);
        press.Extra2 = spell->GetCastTime();
        if (spellInfo->IsChanneled())
        {
            // A channel already running carries its hasted duration as the time left
            press.Extra2 = spell->getState() == SPELL_STATE_CASTING
                               ? spell->GetCastTimeRemaining()
                               : spell->GetCastTime() + std::max(spellInfo->GetDuration(), 0);
        }

        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(caster->ToPlayer()))
        {
            Pace::Pressed const how = Pace::Underway(botAI->GetBotSkill().GetPace(), getMSTime());
            press.Hold = how.New ? static_cast<int32>(how.HoldMs) : -1;
            press.Waited = how.HoldMs ? static_cast<int32>(how.WaitedMs) : -1;
        }

        PushEvent(guid, press);
    }

    // Bots write their cast start from PlayerbotAI::CastSpell; this one is for the other players
    if (spell->GetCastTime() <= 0 || GET_PLAYERBOT_AI(caster->ToPlayer()))
        return;

    Row row;
    row.Kind = RowKind::CastStart;
    row.Spell = spellInfo ? spellInfo->Id : 0;
    row.Target = UnitCounter(ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID()));
    row.Extra = spell->GetCastTime();
    PushEvent(guid, row);
}

void NaturalTrace::OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* spellInfo)
{
    uint64 const guid = TracedGuid(caster);
    if (!guid || spell->IsTriggered() || spell->IsAutoRepeat())
        return;

    Row row;
    row.Kind = RowKind::CastFinish;
    row.Spell = spellInfo ? spellInfo->Id : 0;
    row.Target = UnitCounter(ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID()));
    PushEvent(guid, row);
}

void NaturalTrace::OnSpellCastCancel(Spell* spell, Unit* caster, SpellInfo const* spellInfo, bool bySelf)
{
    uint64 const guid = TracedGuid(caster);
    if (!guid || spell->IsTriggered())
        return;

    Row row;
    row.Kind = RowKind::Cancel;
    row.Spell = spellInfo ? spellInfo->Id : 0;
    row.Flag = bySelf;
    PushEvent(guid, row);
}

void NaturalTrace::OnLogout(Player* player)
{
    if (uint64 const guid = TracedGuid(player))
        Global().Remove(guid);
}

namespace
{
Row StartRow(Player* player, char side, char const* source)
{
    Row start;
    start.Source = source;
    start.Side = side;
    start.Spell = player->getClass();
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    start.Flag = botAI != nullptr;
    start.Skill = botAI ? botAI->GetPvpSkill() : 0;
    return start;
}

void LogDirectoryOnce(Place const& where)
{
    uint8 const bit = where.Binary ? 2 : 1;
    if (LoggedFormats.fetch_or(bit) & bit)
        return;

    if (where.Binary)
        LOG_INFO("playerbots", "NATURAL: traces go to {}<match id>.ntr (binary, one file per match)", where.Directory);
    else
        LOG_INFO("playerbots", "NATURAL: traces go to {}trace-<YYYYMMDD>.jsonl", where.Directory);
}
}  // namespace

bool NaturalTrace::Begin(Player* player, std::string const& matchId, char side, char const* source)
{
    if (!sPlayerbotAIConfig.NaturalTraceConfig.Enable || !player || Stopping.load(std::memory_order_relaxed))
        return false;

    PerfMonitorOperation* pmo = sPerfMonitor.start(PERF_MON_TOTAL, "NaturalTraceStart");
    uint64 const guid = player->GetGUID().GetCounter();
    PlacePtr const where = MakePlace(matchId, guid);
    AddResult const result = Global().Add(
        guid, matchId, where, StartRow(player, side, source), sPlayerbotAIConfig.NaturalTraceConfig.MaxUnits,
        sPlayerbotAIConfig.NaturalTraceConfig.IntervalMs, sPlayerbotAIConfig.NaturalTraceConfig.MaxRowsPerUnit);
    if (result == AddResult::Added)
        LogDirectoryOnce(*where);

    if (pmo)
        pmo->finish();

    return result == AddResult::Added;
}

void NaturalTrace::EndMatch(std::string const& matchId) { Global().EndMatch(matchId); }

void NaturalTrace::Shutdown()
{
    Stopping.store(true, std::memory_order_relaxed);
    if (Any())
        Global().Clear();
}

bool NaturalTrace::HandleTraceCommand(ChatHandler* handler, char const* args)
{
    std::vector<std::string> tokens;
    for (std::string_view const token : Acore::Tokenize(args ? args : "", ' ', false))
        tokens.emplace_back(token);

    if (tokens.size() != 2 || (tokens[1] != "on" && tokens[1] != "off"))
    {
        handler->PSendSysMessage("Usage: .playerbots natural trace <player> on|off");
        return true;
    }

    if (!sPlayerbotAIConfig.NaturalTraceConfig.Enable)
    {
        handler->PSendSysMessage("NATURAL trace: refused, Playerbots.Natural.Trace.Enable is off");
        return true;
    }

    Player* player = ObjectAccessor::FindPlayerByName(tokens[0]);
    if (!player)
    {
        handler->PSendSysMessage("NATURAL trace: {} is not online", tokens[0]);
        return true;
    }

    uint64 const guid = player->GetGUID().GetCounter();
    if (tokens[1] == "off")
    {
        handler->PSendSysMessage("NATURAL trace {} off: {}", tokens[0],
                                 Global().Remove(guid) ? "trace ended" : "was not traced");
        return true;
    }

    bool const added = Begin(player, "", 0, "gm");
    handler->PSendSysMessage("NATURAL trace {} on: {}", tokens[0],
                             added ? "traced" : "not added (already traced, or MaxUnits reached)");
    return true;
}

bool NaturalTrace::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    Tracer& tracer = Global();
    handler->PSendSysMessage("NATURAL trace: enable {}, interval {} ms, max units {}, dir {}, format {}",
                             sPlayerbotAIConfig.NaturalTraceConfig.Enable ? 1 : 0,
                             sPlayerbotAIConfig.NaturalTraceConfig.IntervalMs,
                             sPlayerbotAIConfig.NaturalTraceConfig.MaxUnits, TraceDirectory(),
                             sPlayerbotAIConfig.NaturalTraceConfig.Binary ? "binary" : "jsonl");
    handler->PSendSysMessage(
        "NATURAL units: live {}, started {}, ended {}, refused {}, truncated {}; rows: pos {}, events {}, mv {}, "
        "dropped {}",
        tracer.Count(), tracer.Started.load(), tracer.Ended.load(), tracer.Refused.load(), tracer.TruncatedUnits.load(),
        tracer.PosRows.load(), tracer.EventRows.load(), tracer.MoveRows.load(), tracer.DroppedRows.load());
    PvpTestRecordWriter& writer = PvpTestRecordWriter::Instance();
    handler->PSendSysMessage(
        "NATURAL writer: batches queued {}, rows written {}, bytes written {}, queue {}, failed {}, binary files {}",
        QueuedBatches.load(), WrittenRows.load(), WrittenBytes.load(), writer.QueueSize(), writer.Failed(),
        WrittenFiles.load());
    return true;
}

// A real player's exact movement packets (facing, jumps, heartbeats): handled on the player's map thread
class NaturalTraceMovementScript : public MovementHandlerScript
{
public:
    NaturalTraceMovementScript() : MovementHandlerScript("NaturalTraceMovementScript", {MOVEMENTHOOK_ON_PLAYER_MOVE}) {}

    void OnPlayerMove(Player* player, MovementInfo movementInfo, uint32 opcode) override
    {
        if (!NaturalTrace::Any())
            return;

        uint64 const guid = TracedGuid(player);
        if (!guid)
            return;

        Row row;
        row.Kind = RowKind::Move;
        row.Extra = static_cast<int32>(opcode);
        row.MoveFlags = movementInfo.GetMovementFlags();
        row.X = movementInfo.pos.GetPositionX();
        row.Y = movementInfo.pos.GetPositionY();
        row.Z = movementInfo.pos.GetPositionZ();
        row.O = movementInfo.pos.GetOrientation();
        PushEvent(guid, row);
    }
};

void AddSC_natural_trace() { new NaturalTraceMovementScript(); }
