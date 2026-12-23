/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTestRecord.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <utility>

#include "Config.h"
#include "Log.h"
#include "Player.h"
#include "PvpTestRoster.h"
#include "StringFormat.h"
#include "Tactics.h"
#include "Timer.h"

namespace
{
constexpr uint32 SchemaVersion = 1;
constexpr size_t DateLength = 10;  // YYYY-MM-DD at the start of the ISO time
constexpr size_t ExpectedLineBytes = 2800;
constexpr unsigned char FirstPrintable = 0x20;

// A JSON string literal: quotes, backslash and control characters escaped, UTF-8 passed through
std::string Quote(std::string const& text)
{
    std::string quoted = "\"";
    for (char const c : text)
    {
        switch (c)
        {
            case '"':
                quoted += "\\\"";
                break;
            case '\\':
                quoted += "\\\\";
                break;
            case '\n':
                quoted += "\\n";
                break;
            case '\r':
                quoted += "\\r";
                break;
            case '\t':
                quoted += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < FirstPrintable)
                    quoted += Acore::StringFormat("\\u{:04x}", static_cast<uint32>(static_cast<unsigned char>(c)));
                else
                    quoted += c;
        }
    }

    quoted += '"';
    return quoted;
}

// A count that is null when unknown (-1)
std::string NumberOrNull(int32 value) { return value < 0 ? std::string("null") : std::to_string(value); }

// {"fear":2,...} with the non-zero DR groups only
std::string DrGroupsToJson(std::array<uint32, PVPTEST_DR_GROUP_COUNT> const& counts)
{
    std::string json = "{";
    for (uint32 group = 0; group < PVPTEST_DR_GROUP_COUNT; ++group)
    {
        if (!counts[group])
            continue;

        if (json.size() > 1)
            json += ',';

        json += Acore::StringFormat("\"{}\":{}", PVPTEST_DR_GROUP_NAMES[group], counts[group]);
    }

    json += '}';
    return json;
}

// The cc and tactics objects of a bot (G0b); the tactics object lists every named counter, zero included
std::string CountersToJson(PvpTestBotRecord const& bot)
{
    PvpTestCcCounters const& cc = bot.Cc;
    std::string json = Acore::StringFormat(
        "\"cc\":{{\"cast\":{},\"atImmune\":{},\"received\":{},\"ownBreaks\":{},\"trinket\":{},\"racialBreak\":{},"
        "\"partnerDispel\":{}}},\"tactics\":{{",
        DrGroupsToJson(cc.Cast), cc.AtImmune, DrGroupsToJson(cc.Received), cc.OwnBreaks, cc.Trinket, cc.RacialBreak,
        cc.PartnerDispel);
    for (uint32 index = 0; index < PVPTEST_TACTIC_COUNT; ++index)
    {
        if (index)
            json += ',';

        json += Acore::StringFormat("\"{}\":{}", PVPTEST_TACTIC_NAMES[index], bot.Tactics[index]);
    }

    json += '}';
    return json;
}

std::string BotToJson(PvpTestBotRecord const& bot, std::vector<uint32> const& deaths)
{
    // skill is null when the player is not a bot or has no skill
    return Acore::StringFormat(
        "{{\"guid\":{},\"name\":{},\"class\":{},\"classId\":{},\"race\":{},\"level\":{},\"spec\":{},\"gearScore\":{},"
        "\"skill\":{},\"entered\":{},\"damage\":{},\"healing\":{},\"killingBlows\":{},\"deaths\":{},"
        "\"honorableKills\":{},\"casts\":{{\"interrupt\":{},\"defensive\":{},\"dispel\":{},\"crowdControl\":{},"
        "\"ccBreak\":{},\"targetSwitch\":{}}},{},\"real\":{},\"honor\":{},\"personalBefore\":{},"
        "\"personalAfter\":{},\"mmrChange\":{},\"copyOf\":{},{},{},{}}}",
        bot.Guid, Quote(bot.Name), Quote(PvpTestRecordWriter::ClassName(bot.ClassId)), static_cast<uint32>(bot.ClassId),
        static_cast<uint32>(bot.RaceId), static_cast<uint32>(bot.Level), Quote(bot.Spec), bot.GearScore,
        bot.Skill < 0 ? std::string("null") : std::to_string(bot.Skill), bot.Entered ? "true" : "false", bot.Damage,
        bot.Healing, bot.KillingBlows, bot.Deaths, bot.HonorableKills, bot.Casts[0], bot.Casts[1], bot.Casts[2],
        bot.Casts[3], bot.Casts[4], bot.Casts[5], CountersToJson(bot), bot.Real ? "true" : "false", bot.Honor,
        NumberOrNull(bot.PersonalBefore), NumberOrNull(bot.PersonalAfter),
        bot.MmrChangeKnown ? std::to_string(bot.MmrChange) : std::string("null"),
        bot.CopyOf ? std::to_string(bot.CopyOf) : std::string("null"), PvpTestRecordRules::EndStateJson(bot.End),
        PvpTestRecordRules::DeathsJson(bot.DeathTimes, deaths),
        PvpTestRecordRules::OccasionsJson(Occasion::NAMES, bot.Occasions));
}

std::string SideToJson(PvpTestSideRecord const& side, std::optional<double> margin, std::vector<uint32> const& deaths)
{
    // comp: the sorted classes and specs of the side, the key the summaries group by
    std::vector<std::string> comp;
    std::string bots;
    for (PvpTestBotRecord const& bot : side.Bots)
    {
        std::string entry = PvpTestRecordWriter::ClassName(bot.ClassId);
        if (!bot.Spec.empty())
            entry += "/" + bot.Spec;

        comp.push_back(std::move(entry));
        bots += (bots.empty() ? "" : ",") + BotToJson(bot, deaths);
    }

    std::sort(comp.begin(), comp.end());
    std::string compJson;
    for (std::string const& entry : comp)
        compJson += (compJson.empty() ? "" : ",") + Quote(entry);

    std::string forcedComp;
    for (std::string const& entry : side.ForcedComp)
        forcedComp += (forcedComp.empty() ? "" : ",") + Quote(entry);

    std::string forcedTacticMask = "null";
    if (side.ForcedTacticMask)
    {
        std::string names;
        for (uint32 index = 0; index < TACTIC_COUNT; ++index)
        {
            if (*side.ForcedTacticMask & TacticBit(static_cast<TacticId>(index)))
                names += (names.empty() ? "" : ",") + Quote(TACTIC_DEFINITIONS[index].Name);
        }

        forcedTacticMask = "[" + names + "]";
    }

    return Acore::StringFormat(
        "{{\"label\":{},\"side\":{},\"teamId\":{},\"faction\":{},\"comp\":[{}],\"bots\":[{}],"
        "\"teamName\":{},\"teamRatingBefore\":{},\"teamRatingAfter\":{},\"mmrBefore\":{},\"mmrAfter\":{},"
        "\"forced\":{{\"comp\":[{}],\"skill\":{},\"tactics\":{},\"tacticMask\":{},\"tune\":{},\"without\":{}}},{}}}",
        Quote(side.Label), Quote(std::string(1, side.Side)), side.TeamId, Quote(side.Faction), compJson, bots,
        Quote(side.TeamName), NumberOrNull(side.TeamRatingBefore), NumberOrNull(side.TeamRatingAfter),
        NumberOrNull(side.MmrBefore), NumberOrNull(side.MmrAfter), forcedComp, NumberOrNull(side.ForcedSkill),
        side.ForcedTactics ? Quote(*side.ForcedTactics) : std::string("null"), forcedTacticMask,
        side.ForcedTune ? Quote(*side.ForcedTune) : std::string("null"),
        side.ForcedWithout ? Quote(*side.ForcedWithout) : std::string("null"), PvpTestRecordRules::MarginJson(margin));
}
}  // namespace

void PvpTestTakeEndFacts(PvpTestBotRecord& bot, PvpTestCounterBlock const& counters, uint32 elapsedMs)
{
    uint32 const now = getMSTime();
    bot.DeathTimes.clear();
    for (PvpTestRecordRules::DeathStamp const& death : counters.Died)
        bot.DeathTimes.push_back({PvpTestRecordRules::DeathMs(death.Stamp, now, elapsedMs), death.Sequence});

    for (uint32 kind = 0; kind < Occasion::COUNT; ++kind)
    {
        PvpTestRecordRules::OccasionStamp const& occasion = counters.Occasions.Stats[kind];
        bot.Occasions[kind] = {occasion.Count, PvpTestRecordRules::DeathMs(occasion.FirstStamp, now, elapsedMs)};
    }

    if (counters.End.Read)
        bot.End = counters.End;
}

void PvpTestReadEndState(PvpTestBotRecord& bot, Player const* player)
{
    bot.End = PvpTestRecordRules::MakeEndState(player->GetHealth(), player->GetMaxHealth(),
                                               player->GetPower(POWER_MANA), player->GetMaxPower(POWER_MANA),
                                               !bot.DeathTimes.empty() || !player->IsAlive());
}

bool PvpTestRecordWriter::IsFastForward()
{
    static bool const fast = sConfigMgr->GetOption<bool>("FastForward", false, false);
    return fast;
}

std::optional<double> PvpTestRecordWriter::Margin(PvpTestMatchRecord const& record, size_t index)
{
    std::vector<PvpTestRecordRules::EndState> winners;
    if (record.WinnerSide == "A" || record.WinnerSide == "B")
        for (PvpTestBotRecord const& bot : record.Sides[record.WinnerSide == "A" ? 0 : 1].Bots)
            winners.push_back(bot.End);

    // A match log record of a draw says "ended" with the arena timer as the reason
    bool const draw = record.Outcome == "draw" || record.Outcome == "timeout" ||
                      (record.Outcome == "ended" && record.Reason == "time limit");
    return PvpTestRecordRules::Margin(record.Sides[index].Side, record.WinnerSide, draw, winners);
}

PvpTestRecordWriter::~PvpTestRecordWriter() { Shutdown(); }

std::string PvpTestRecordWriter::ClassName(uint8 classId) { return PvpTestRoster::ClassName(classId); }

std::string PvpTestRecordWriter::IsoTimeNow()
{
    std::time_t const now = GetEpochTime().count();
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

std::string PvpTestRecordWriter::Directory()
{
    std::string dir = sConfigMgr->GetOption<std::string>("LogsDir", "", false);
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
        dir.push_back('/');

    return dir + "pvptest/";
}

std::string PvpTestRecordWriter::TodayFile()
{
    std::string date = IsoTimeNow().substr(0, DateLength);
    date.erase(std::remove(date.begin(), date.end(), '-'), date.end());
    return Directory() + "matches-" + date + ".jsonl";
}

std::string PvpTestRecordWriter::ToJson(PvpTestMatchRecord const& record)
{
    std::string json;
    json.reserve(ExpectedLineBytes);
    json += Acore::StringFormat(
        "{{\"schema\":{},\"kind\":{},\"id\":{},\"plan\":{},\"index\":{},\"time\":{},\"seed\":{},\"map\":{},"
        "\"arenaType\":{},\"rated\":{},\"outcome\":{},\"winner\":{},\"winnerSide\":{},\"reason\":{},"
        "\"failedStage\":{},\"fightMs\":{},\"totalMs\":{},\"server\":{},\"matchId\":{},\"source\":{},"
        "\"real\":{},\"ratingsKnown\":{},\"sides\":[",
        SchemaVersion, Quote(record.Kind), Quote(record.Id), Quote(record.PlanId), record.Index,
        Quote(record.StartTime), record.Seed, Quote(record.Map), static_cast<uint32>(record.ArenaType),
        record.Rated ? "true" : "false", Quote(record.Outcome), Quote(record.Winner), Quote(record.WinnerSide),
        Quote(record.Reason), Quote(record.FailedStage), record.FightMs, record.TotalMs, Quote(record.Server),
        Quote(record.MatchId), Quote(record.Source), record.Real ? "true" : "false",
        record.RatingsKnown ? "true" : "false");
    std::vector<uint32> deaths;
    uint8 level = 0;
    for (PvpTestSideRecord const& side : record.Sides)
    {
        for (PvpTestBotRecord const& bot : side.Bots)
        {
            level = std::max(level, bot.Level);
            for (PvpTestRecordRules::Death const& death : bot.DeathTimes)
                deaths.push_back(death.Sequence);
        }
    }

    json += SideToJson(record.Sides[0], Margin(record, 0), deaths) + "," +
            SideToJson(record.Sides[1], Margin(record, 1), deaths) + "],";
    json += PvpTestRecordRules::MatchJson(level, record.TickMs, IsFastForward());
    json += ",\"fight\":" + (record.Fight ? PvpTestFightRules::FactsJson(*record.Fight) : std::string("null"));
    if (record.Score)
        json += Acore::StringFormat(",\"score\":[{},{}]", (*record.Score)[0], (*record.Score)[1]);

    if (!record.Start.empty())
        json += ",\"start\":" + record.Start;

    double const skillDelta = SkillDelta(record);
    json += Acore::StringFormat(",\"ratingDelta\":{},\"mmrDelta\":{},\"skillDelta\":{}}}",
                                NumberOrNull(RatingDelta(record)), NumberOrNull(MmrDelta(record)),
                                skillDelta < 0.0 ? std::string("null") : Acore::StringFormat("{:.1f}", skillDelta));
    return json;
}

int32 PvpTestRecordWriter::RatingDelta(PvpTestMatchRecord const& record)
{
    int32 const a = record.Sides[0].TeamRatingBefore;
    int32 const b = record.Sides[1].TeamRatingBefore;
    return a < 0 || b < 0 ? -1 : std::abs(a - b);
}

int32 PvpTestRecordWriter::MmrDelta(PvpTestMatchRecord const& record)
{
    int32 const a = record.Sides[0].MmrBefore;
    int32 const b = record.Sides[1].MmrBefore;
    return a < 0 || b < 0 ? -1 : std::abs(a - b);
}

double PvpTestRecordWriter::SkillDelta(PvpTestMatchRecord const& record)
{
    std::array<double, 2> means{};
    for (size_t index = 0; index < record.Sides.size(); ++index)
    {
        double sum = 0.0;
        uint32 count = 0;
        for (PvpTestBotRecord const& bot : record.Sides[index].Bots)
        {
            if (bot.Skill < 0)
                continue;

            sum += bot.Skill;
            ++count;
        }

        if (!count)
            return -1.0;

        means[index] = sum / count;
    }

    return std::abs(means[0] - means[1]);
}

void PvpTestRecordWriter::Write(PvpTestMatchRecord const& record)
{
    std::string date = record.StartTime.substr(0, DateLength);
    date.erase(std::remove(date.begin(), date.end(), '-'), date.end());
    WriteLine("matches", std::move(date), ToJson(record) + "\n");
}

std::string PvpTestRecordWriter::JsonQuote(std::string const& text) { return Quote(text); }

bool PvpTestRecordWriter::Append(std::string const& directory, Line& line)
{
    if (line.Make)
        line.Text = line.Make();

    if (!line.Directory.empty() && _createdDirectories.insert(line.Directory).second)
    {
        std::error_code error;
        std::filesystem::create_directories(line.Directory, error);
        if (error)
            LOG_ERROR("playerbots", "PVPTEST: cannot create {}", line.Directory);
    }

    std::string const& target = line.Directory.empty() ? directory : line.Directory;
    if (!line.File.empty())
        return AppendBinary(target + line.File, line);

    std::ofstream file(target + line.Prefix + "-" + line.Date + ".jsonl", std::ios::out | std::ios::app);
    if (!file)
    {
        ++_failed;
        return false;
    }

    file << line.Text;
    ++_written;
    return true;
}

bool PvpTestRecordWriter::AppendBinary(std::string const& path, Line& line)
{
    std::error_code error;
    std::uintmax_t const size = std::filesystem::file_size(path, error);
    // A missing file starts empty; an existing file whose size cannot be read has an unknown size
    bool const sizeKnown = !error || error == std::errc::no_such_file_or_directory;
    bool const fresh = error || !size;
    std::ios::openmode const mode = std::ios::out | std::ios::app | std::ios::binary;
    std::ofstream file(path, mode);
    if (!file && !line.Directory.empty())
    {
        // The folder went away while the server runs (a prune of the natural folder): created again
        std::filesystem::create_directories(line.Directory, error);
        file.open(path, mode);
    }

    if (!file)
    {
        ++_failed;
        return false;
    }

    if (fresh && line.Header)
    {
        std::string const header = line.Header();
        file.write(header.data(), static_cast<std::streamsize>(header.size()));
    }

    file.write(line.Text.data(), static_cast<std::streamsize>(line.Text.size()));
    file.flush();
    if (!file)
    {
        // A partial block would leave every later block of the file undecodable: cut it back to its size before
        // (an unknown size: left as it is, the file may hold earlier blocks)
        file.close();
        if (sizeKnown)
            std::filesystem::resize_file(path, fresh ? 0 : size, error);
        ++_failed;
        return false;
    }

    ++_written;
    return true;
}

void PvpTestRecordWriter::WriteLine(std::string prefix, std::string date, std::string text,
                                    std::function<std::string()> make, std::string directory, std::string file,
                                    std::function<std::string()> header)
{
    Line line{std::move(prefix),    std::move(date), std::move(text),  std::move(make),
              std::move(directory), std::move(file), std::move(header)};
    {
        std::lock_guard<std::mutex> guard(_mutex);
        if (_stop)
        {
            // A deliberate exception to "file I/O only on the writer thread" (C2): the arenas that are still running
            // when the server stops are ended by the shutdown, after Shutdown has stopped the writer, and their
            // records would be lost. Once per such arena, at the stop only. _fileMutex keeps this append and the
            // writer thread's last batch (it may still be draining) from writing the file at the same time.
            std::lock_guard<std::mutex> fileGuard(_fileMutex);
            std::string const directory = Directory();
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            Append(directory, line);
            return;
        }

        // Started under the lock: arena map threads can write the first records at the same time
        if (!_writer.joinable())
            _writer = std::thread(&PvpTestRecordWriter::WriterLoop, this, Directory());

        _queue.push_back(std::move(line));
        if (_queue.size() > _queueHigh.load())
            _queueHigh.store(_queue.size());
    }

    _wake.notify_one();
}

size_t PvpTestRecordWriter::QueueSize()
{
    std::lock_guard<std::mutex> guard(_mutex);
    return _queue.size();
}

// Writer thread: appends the queued lines, one open per batch and file, and flushes
void PvpTestRecordWriter::WriterLoop(std::string directory)
{
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
        LOG_ERROR("playerbots", "PVPTEST: cannot create {}; match records may be lost", directory);

    std::vector<Line> batch;
    bool stop = false;
    while (!stop)
    {
        {
            std::unique_lock<std::mutex> guard(_mutex);
            _wake.wait(guard, [this] { return _stop || !_queue.empty(); });
            batch.swap(_queue);
            stop = _stop;
        }

        // Held for the batch: a record written after the stop appends under the same lock (see Write)
        std::lock_guard<std::mutex> fileGuard(_fileMutex);
        for (Line& line : batch)
        {
            if (!Append(directory, line))
                LOG_ERROR("playerbots", "PVPTEST: cannot append to the {} file in {}", line.Prefix, directory);
        }

        batch.clear();
    }
}

void PvpTestRecordWriter::Shutdown()
{
    {
        std::lock_guard<std::mutex> guard(_mutex);
        _stop = true;
    }
    _wake.notify_all();
    if (_writer.joinable())
        _writer.join();
}
