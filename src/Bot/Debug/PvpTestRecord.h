/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTRECORD_H
#define _PLAYERBOT_PVPTESTRECORD_H

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "Common.h"
#include "PvpTestCounters.h"
#include "PvpTestFightRules.h"
#include "PvpTestRecordRules.h"

class Player;

// One bot of a recorded match: roster facts taken when the arena starts, scores taken from the battleground
struct PvpTestBotRecord
{
    uint64 Guid = 0;
    std::string Name;
    uint8 ClassId = 0;
    uint8 RaceId = 0;
    uint8 Level = 0;
    std::string Spec;
    uint32 GearScore = 0;
    // Hidden skill 1-99 (BotProfileMgr); -1 = none, written as null
    int32 Skill = -1;
    // False when the bot never entered the arena (no score entry); its scores stay zero
    bool Entered = false;
    uint32 Damage = 0;
    uint32 Healing = 0;
    uint32 KillingBlows = 0;
    uint32 Deaths = 0;
    uint32 HonorableKills = 0;
    // Executed casts by skill category while the match ran: interrupt, defensive, dispel, crowd control, cc break,
    // target switch (the categories of Playerbots.Skill.Notice*)
    std::array<uint32, 6> Casts{};
    // G0b (additive): crowd control by DR group and the tactics' named counters while the match ran
    PvpTestCcCounters Cc;
    std::array<uint32, PVPTEST_TACTIC_COUNT> Tactics{};
    // M9 (additive): a real (non-bot) player; honor from the battleground score; the personal arena rating before and
    // after the match (-1 = none, written as null); the matchmaker rating change of the member (only when known)
    bool Real = false;
    uint32 Honor = 0;
    int32 PersonalBefore = -1;
    int32 PersonalAfter = -1;
    bool MmrChangeKnown = false;
    int32 MmrChange = 0;
    // G0j-b (additive): the template's guid when the bot played as a lab copy (LabCopyMgr), 0 = none, written as null
    uint32 CopyOf = 0;
    // VT6 (additive): health and mana at the end of the fight, and each death with its time since the fight started
    PvpTestRecordRules::EndState End;
    std::vector<PvpTestRecordRules::Death> DeathTimes;
    // VT7 (additive): the chances a tactic had, by kind (Occasion.h)
    std::array<PvpTestRecordRules::OccasionFact, Occasion::COUNT> Occasions{};
};

// The end facts a counting bot kept (deaths, occasions, and the arena's read at its end) into its record; elapsedMs is
// the length of the fight now
void PvpTestTakeEndFacts(PvpTestBotRecord& bot, PvpTestCounterBlock const& counters, uint32 elapsedMs);
// The end state as the player has it now, for a bot the arena's end did not read (open world, stopped match)
void PvpTestReadEndState(PvpTestBotRecord& bot, Player const* player);

struct PvpTestSideRecord
{
    std::string Label;
    char Side = 'A';
    uint32 TeamId = 0;
    std::string Faction;
    // M9 (additive): the arena team's name and its team rating and matchmaker rating before and after the match
    // (-1 = none, written as null; unrated matches have none)
    std::string TeamName;
    int32 TeamRatingBefore = -1;
    int32 TeamRatingAfter = -1;
    int32 MmrBefore = -1;
    int32 MmrAfter = -1;
    // G0a (additive): what the harness forced for this side: the comp slots it was drawn for ("class/spec", empty when
    // none) and the hidden skill set for the match (-1 = none, written as null)
    std::vector<std::string> ForcedComp;
    int32 ForcedSkill = -1;
    // G0c (additive): the tactic mask edit forced for the side ("+x,-y", written as null when none) and the mask it
    // gave (the tactics' names)
    std::optional<std::string> ForcedTactics;
    std::optional<uint32> ForcedTacticMask;
    // VT5b (additive): the settings forced for the side (tuneA= / tuneB=, Tune.h's text in the order of its keys;
    // written as null when none)
    std::optional<std::string> ForcedTune;
    // VT17 (additive): what the side played without (withoutA= / withoutB=, Without.h's text), unset = not given
    std::optional<std::string> ForcedWithout;
    std::vector<PvpTestBotRecord> Bots;
};

// One finished (or failed, or stopped) match; every field is written on every record. Forced matches are unrated unless
// asked otherwise; the ratings are null for them. Since M9 every arena match on every server writes a record.
struct PvpTestMatchRecord
{
    // arena, duel, brawl or situation (VT14: a duel or brawl with a name; Fight says which)
    std::string Kind = "arena";
    std::string Id;
    std::string PlanId;
    uint32 Index = 0;
    std::string StartTime;
    uint32 Seed = 0;
    std::string Map;
    uint8 ArenaType = 2;
    bool Rated = false;
    std::string Outcome;
    std::string Winner;
    std::string WinnerSide;
    std::string Reason;
    std::string FailedStage;
    uint32 FightMs = 0;
    uint32 TotalMs = 0;
    // battlegrounds VB11a (additive): the score of side A and side B, in a battleground only
    std::optional<std::array<uint32, 2>> Score;
    // VT15b (additive): what a match put into a set state showed right after (BgStart::Describe), empty without one
    std::string Start;
    // M9 (additive): the server (Playerbots.Ladder.ServerId, "main" when empty), the match id <server>-<ts>-<n>, the
    // origin (organic, harness or player), whether a real player took part, whether the ratings are known
    std::string Server;
    std::string MatchId;
    std::string Source = "harness";
    bool Real = false;
    bool RatingsKnown = false;
    // VT6 (additive): the mean world tick of the fight in milliseconds (0 = unknown, written as null)
    uint32 TickMs = 0;
    // VT13 (additive): the place, start and end of an open-world fight; null for an arena match
    std::optional<PvpTestFightRules::FightFacts> Fight;
    std::array<PvpTestSideRecord, 2> Sides;
};

// Appends one JSON line per match to <LogsDir>/pvptest/matches-<YYYYMMDD>.jsonl. The world thread builds the line;
// a writer thread (started with the first record) owns the file and touches nothing but strings. WriteLine is the
// generic part (M10): any line for <LogsDir>/pvptest/<prefix>-<YYYYMMDD>.jsonl, e.g. the match traces, or (G0e) for
// <directory>/<prefix>-<YYYYMMDD>.jsonl, e.g. the natural traces.
class PvpTestRecordWriter
{
public:
    static PvpTestRecordWriter& Instance()
    {
        static PvpTestRecordWriter instance;
        return instance;
    }

    ~PvpTestRecordWriter();

    // Any thread (since M9 the arena map threads too): builds the line and queues it, no I/O
    void Write(PvpTestMatchRecord const& record);
    // Any thread: queues one line (text ends with a newline) for <prefix>-<date>.jsonl, no I/O. With make, the text is
    // made by make on the writer thread instead (a big line from plain values; make owns them and touches no game
    // object). A non-empty directory (ending in a slash) replaces <LogsDir>/pvptest/; the writer creates it. G0i: a
    // non-empty file replaces <prefix>-<date>.jsonl by <directory><file>, appended in binary mode, with the bytes of
    // header (made on the writer thread) first when the file is new or empty.
    void WriteLine(std::string prefix, std::string date, std::string text, std::function<std::string()> make = {},
                   std::string directory = {}, std::string file = {}, std::function<std::string()> header = {});
    // Flushes the queue and joins the writer thread (server shutdown)
    void Shutdown();
    // Any thread: records waiting for the writer, the most that ever waited, written to the file, lost
    size_t QueueSize();
    size_t QueueHighWater() const { return _queueHigh.load(); }
    uint64 Written() const { return _written.load(); }
    uint64 Failed() const { return _failed.load(); }

    static std::string ToJson(PvpTestMatchRecord const& record);
    // VT6: whether the game clock runs faster than real time (the core's FastForward, read once as the core does)
    static bool IsFastForward();
    // VT6 (additive "margin" of a side): PvpTestRecordRules::Margin of side index 0 or 1
    static std::optional<double> Margin(PvpTestMatchRecord const& record, size_t index);
    // M17c (additive "ratingDelta", "mmrDelta", "skillDelta"): the sides' absolute differences before the match in
    // team rating, matchmaker rating and mean bot skill; -1 (null) when a side has none
    static int32 RatingDelta(PvpTestMatchRecord const& record);
    static int32 MmrDelta(PvpTestMatchRecord const& record);
    static double SkillDelta(PvpTestMatchRecord const& record);
    static std::string Directory();
    // The file of today's records
    static std::string TodayFile();
    // The current time as 2026-10-23T12:00:00Z
    static std::string IsoTimeNow();
    static std::string ClassName(uint8 classId);
    // A JSON string literal of text (quotes, backslashes and control characters escaped)
    static std::string JsonQuote(std::string const& text);

private:
    PvpTestRecordWriter() = default;

    struct Line
    {
        std::string Prefix;
        std::string Date;
        std::string Text;
        std::function<std::string()> Make;
        std::string Directory;
        std::string File;
        std::function<std::string()> Header;
    };

    // Appends a line to its file (in line.Directory when set, else in directory); _fileMutex is held
    bool Append(std::string const& directory, Line& line);
    // G0i: appends line.Text to the binary file path, line.Header first when it is new or empty; _fileMutex is held
    bool AppendBinary(std::string const& path, Line& line);

    void WriterLoop(std::string directory);

    // Shared with the writer thread
    std::mutex _mutex;
    // Held while the file is appended to: by the writer thread for a batch, by Write for a record after the stop
    std::mutex _fileMutex;
    std::condition_variable _wake;
    std::vector<Line> _queue;
    // The line directories created so far; _fileMutex is held
    std::set<std::string> _createdDirectories;
    bool _stop = false;
    std::thread _writer;
    std::atomic<size_t> _queueHigh{0};
    std::atomic<uint64> _written{0};
    std::atomic<uint64> _failed{0};
};

#endif
