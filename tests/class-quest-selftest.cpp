/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the class-quest rules (upkeep WU20a, WU39, 3.11): the table's states, one state per class quest and
// bot, the chain's next step, the unlock bonus and who is given what (DueQuests), with WU39's invariant (no bot stalls
// on a class-quest spell) over generated bots on a hand-made fixture and on lab7's joined rows (seed printed; argv[1]
// overrides it), and the named cases with their judgement and due list.
// Build (module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg tests/class-quest-selftest.cpp

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "ClassQuestJoin.h"
#include "ClassQuestRules.h"
#include "GoalInterface.h"
#include "GoalModelHarness.h"
#include "QuestExecRules.h"
#include "QuestFailBook.h"

using namespace Planner::ClassQuests;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    (ok ? passed : failed)++;
}

constexpr std::uint32_t WARRIOR = 1, PALADIN = 2, HUNTER = 3, WARLOCK = 9;
constexpr std::uint32_t HUMAN = 1, ORC = 2, UNDEAD = 5;

auto const noTrainer = [](std::uint32_t) { return false; };
auto const anyRoute = [](std::uint32_t) { return Route::Yes; };

BotFacts Bot(std::uint32_t cls, std::uint32_t race, std::uint32_t level, std::vector<std::uint32_t> rewarded = {})
{
    BotFacts bot;
    bot.cls = cls;
    bot.race = race;
    bot.level = level;
    bot.governed = true;
    std::sort(rewarded.begin(), rewarded.end());
    bot.rewarded = std::move(rewarded);
    return bot;
}

// WU38: the table's old columns (tests/class-quest-old-table.tsv, dumped from the parent commit) and the quest index's
// own for the same quests (tests/class-quest-index-dump.tsv, written by `playerbots planner classquests` on lab7)
struct OldRow
{
    std::uint32_t quest{0}, classMask{0}, raceMask{0}, minLevel{0}, prev0{0}, prev1{0}, rewardSpell{0}, learns{0};
    std::string cause;
};

std::vector<OldRow> LoadOld(std::string const& path)
{
    std::vector<OldRow> out;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);)
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream in(line);
        OldRow row;
        in >> row.quest >> row.classMask >> row.raceMask >> row.minLevel >> row.prev0 >> row.prev1 >> row.cause >>
            row.rewardSpell >> row.learns;
        out.push_back(row);
    }
    return out;
}

// A fixture index with a record per old row (its limits, and its predecessors as prevAny, as the core's would be)
Rows Restored(Rows rows);

Planner::QuestIndex IndexOf(std::vector<OldRow> const& old)
{
    Planner::QuestGather gather;
    for (OldRow const& row : old)
    {
        Planner::QuestRecord record;
        record.id = row.quest;
        record.classMask = row.classMask;
        record.raceMask = row.raceMask;
        record.minLevel = row.minLevel;
        for (std::uint32_t const prev : {row.prev0, row.prev1})
            if (prev)
                record.prevAny.push_back(static_cast<std::int32_t>(prev));
        gather.quests.push_back(std::move(record));
    }
    Planner::QuestIndex joined = Planner::ClassQuests::Joined(Planner::QuestIndex::Build(std::move(gather)));
    joined.classRows = Restored(std::move(joined.classRows));
    return joined;
}

// The final table keeps the quests the matrix failed (WU22c) as Cause::Matrix, automatic. The rules' cases below test
// the doable path, so their rows point at a copy of the entry with the cause the matrix replaced (objective); the
// final table itself is checked in FinalTable
Rows Restored(Rows rows)
{
    static std::deque<Entry> copies;
    for (Row& row : rows)
        if (row.own && row.own->cause == Cause::Matrix)
        {
            copies.push_back(*row.own);
            copies.back().cause = Cause::Objective;
            row.own = &copies.back();
        }
    return rows;
}

// The joined rows the rules run on in the cases below
Rows const& R()
{
    static Planner::QuestIndex const index = IndexOf(LoadOld("tests/class-quest-old-table.tsv"));
    static Rows const rows = Restored(index.classRows);
    return rows;
}

Judgement JudgeId(std::uint32_t quest, BotFacts const& bot)
{
    Row const* row = Find(R(), quest);
    return row ? Judge(R(), *row, bot, noTrainer, anyRoute) : Judgement{};
}

std::string Show(Judgement const& judgement)
{
    return std::string(VerdictWord(judgement.verdict)) +
           (judgement.step ? " step " + std::to_string(judgement.step->quest()) : std::string());
}

// WU22c: the final table. Only 1504 and 1471 (the undead path) were turned in by every bot of their matrix instance
// (measurements/2026-11-22-wu-class-quests.md); the other tested value and objective quests became Cause::Matrix and
// automatic. PY12a (planner-5, PY.2, PY.14; measurements/2026-12-23-wu-class-quests.md) ran those again: eight were
// finished by the bots and lost their grant, 24 stayed. PZ1b (planner-6, PZ.2;
// measurements/2026-12-23-planner-6-wu-class-quests.md) ran the 24: eight more were finished and lost their grant, 16
// stay; the untested rows keep their causes. WQC7, WQC8 (questing-coverage): six of them, the paladin tomes 1785 and
// 1788 and the hunter's 6081, 6082, 6102 and 6103, whose faults were repaired, lost their grant too. WM15b
// (water-movement): 9509, whose enders under water are reached, lost its grant
void FinalTable()
{
    int matrix = 0;
    bool automatic = true;
    for (Entry const& entry : TABLE)
        if (entry.cause == Cause::Matrix)
        {
            ++matrix;
            Row row;
            row.own = &entry;
            automatic = automatic && StateOf(row, noTrainer) == State::Automatic;
        }
    Check(matrix == 9 && automatic, "WM15b: 9 matrix-failed class quests, automatic: " + std::to_string(matrix));
    bool doable = true;
    for (std::uint32_t quest : {1504u, 1471u})
    {
        Entry const* entry = FindEntry(quest);
        Row row;
        row.own = entry;
        doable = doable && entry && entry->cause != Cause::Matrix && StateOf(row, noTrainer) == State::Doable;
    }
    Check(doable, "WU22c: 1504 and 1471, which every matrix bot turned in, stay doable");
    bool rerun = true;
    for (std::uint32_t quest : {1498u, 1683u, 9485u, 9582u, 9593u, 9619u, 9673u, 9675u})
    {
        Row row;
        row.own = FindEntry(quest);
        rerun = rerun && row.own && StateOf(row, noTrainer) == State::Doable;
    }
    Check(rerun, "PY12b: the eight quests the rerun's bots finished are doable");
    bool finished = true;
    for (std::uint32_t quest : {1513u, 1678u, 1689u, 6085u, 6086u, 6088u, 6089u, 9600u})
    {
        Row row;
        row.own = FindEntry(quest);
        finished = finished && row.own && StateOf(row, noTrainer) == State::Doable;
    }
    Check(finished, "PZ1c: the eight quests the long run's bots finished are doable");
    bool repaired = true;
    for (std::uint32_t quest : {1785u, 1788u, 6081u, 6082u, 6102u, 6103u})
    {
        Row row;
        row.own = FindEntry(quest);
        repaired = repaired && row.own && StateOf(row, noTrainer) == State::Doable;
    }
    Check(repaired, "WQC8: the six quests whose faults were repaired are doable");
}

void Table()
{
    bool sorted = true;
    int classQuests = 0;
    for (std::size_t i = 0; i < std::size(TABLE); ++i)
    {
        if (i && TABLE[i - 1].quest >= TABLE[i].quest)
            sorted = false;
        classQuests += IsClassQuest(TABLE[i]) ? 1 : 0;
    }
    Check(sorted, "the table is sorted by quest id, each quest once");
    // config/wu-class-quests.json has 60 quests; the 10 trainer quests left the table, the 124 step rows too (WU39)
    Check(classQuests == 56 && std::size(TABLE) == 56,
          "56 class quests and no step row (the 60 of the census less 10 trainer quests, plus 6 totem quests): " +
              std::to_string(classQuests) + " of " + std::to_string(std::size(TABLE)));
    bool doable = true;
    for (std::uint32_t quest : {1498u, 1665u, 1678u, 1683u, 1785u, 1788u, 9691u, 6081u, 9673u, 6086u, 6089u, 6103u,
                                9675u, 9555u, 6125u, 6130u, 1652u, 10350u})
        doable = doable && Find(R(), quest) && StateOf(*Find(R(), quest), noTrainer) == State::Doable;
    Check(doable, "the census's value class quests are doable (1652 and 10350 included)");
    std::string objective;
    bool objectiveDoable = true;
    for (Entry const& entry : TABLE)
        if (entry.cause == Cause::Objective)
        {
            objective += " " + std::to_string(entry.quest);
            objectiveDoable = objectiveDoable && StateOf(*Find(R(), entry.quest), noTrainer) == State::Doable;
        }
    std::printf("info: objective class quests, doable from WU39 (automatic before):%s\n", objective.c_str());
    Check(objectiveDoable, "WU39: an objective class quest is doable by its own columns (the executor does them)");
    bool automatic = true;
    for (std::uint32_t quest : {1719u, 12687u, 12801u, 7583u, 96u, 1661u, 9712u, 12228u, 9364u})
        automatic = automatic && Find(R(), quest) && StateOf(*Find(R(), quest), noTrainer) == State::Automatic;
    Check(automatic, "the automatic ones (scripted, instance, placeholder; 9364 too) are not doable");
    bool trainer = true;
    for (std::uint32_t quest : {31u, 5061u, 4490u, 7463u, 7631u, 7647u, 9737u, 11001u, 12172u, 12173u})
        trainer = trainer && !Find(R(), quest);
    Check(trainer, "the trainer quests are not in the table");
    auto const teaches5502 = [](std::uint32_t spell) { return spell == 5502; };
    auto const teaches13819 = [](std::uint32_t spell) { return spell == 13819; };
    Check(StateOf(*Find(R(), 1652), teaches5502) == State::Ordinary &&
              StateOf(*Find(R(), 9691), teaches5502) == State::Ordinary,
          "1652 and 9691 leave the table when the trainer teaches 5502");
    Check(StateOf(*Find(R(), 1661), teaches13819) == State::Ordinary &&
              StateOf(*Find(R(), 1661), noTrainer) == State::Automatic,
          "1661 leaves the table when the trainer teaches Summon Warhorse 13819, else stays automatic");
    Row const* binding = Find(R(), 1795);
    Check(binding && binding->prev == std::vector<std::uint32_t>{1804, 1805},
          "1795 needs 1804 or 1805 (their NextQuestID), not only its own PrevQuestID 0");
    Row const* step = Find(R(), 1505);
    Check(step && !step->own && step->inIndex && step->minLevel == 10,
          "the step 1505 is a row from the index (no table entry), its limits the record's");
}

// WU38: the old table's columns and the quest index's own, one line per table row (lab7's index, as dumped by
// `playerbots planner classquests`): the join gives the old limits, and every old predecessor is among the index's
struct DumpRow
{
    std::uint32_t quest{0}, inIndex{0}, classMask{0}, raceMask{0}, minLevel{0};
    std::int32_t prev{0};
    std::vector<std::int32_t> prevAny;
    std::uint32_t refused[2]{0, 0}, giver{0};
};

std::vector<DumpRow> LoadDump(std::string const& path)
{
    std::vector<DumpRow> out;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);)
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream in(line);
        DumpRow row;
        std::string any;
        in >> row.quest >> row.inIndex >> row.classMask >> row.raceMask >> row.minLevel >> row.prev >> any >>
            row.refused[0] >> row.refused[1] >> row.giver;
        for (std::size_t at = 0; any != "-" && at < any.size();)
        {
            std::size_t const comma = any.find(',', at);
            row.prevAny.push_back(std::atoi(any.substr(at, comma - at).c_str()));
            at = comma == std::string::npos ? any.size() : comma + 1;
        }
        out.push_back(row);
    }
    return out;
}

// A QuestIndex from the dump (its limits, prev lists and refusals), joined: lab7's rows. questing-4 QU5: with the
// first steps' givers and their zones (tests/class-quest-giver-zones.tsv), narrowed to the versions' homes as the load
// narrows them
Planner::QuestIndex DumpIndex(std::vector<DumpRow> const& dump, char const* zonesPath = nullptr)
{
    Planner::QuestGather gather;
    if (zonesPath)
    {
        std::ifstream file(zonesPath);
        for (std::string line; std::getline(file, line);)
        {
            if (line.empty() || line[0] == '#')
                continue;
            std::istringstream in(line);
            Planner::QuestPlace place;
            std::uint32_t quest = 0;
            in >> quest >> place.mapId >> place.x >> place.y >> place.zoneId;
            place.entry = 100000 + static_cast<std::uint32_t>(gather.places.size());  // one giver per spawn
            gather.relations.push_back({quest, place.entry, false, false});
            gather.places.push_back(place);
        }
    }
    for (DumpRow const& row : dump)
        if (row.inIndex)
        {
            Planner::QuestRecord record;
            record.id = row.quest;
            record.classMask = row.classMask;
            record.raceMask = row.raceMask;
            record.minLevel = row.minLevel;
            record.prev = row.prev;
            record.prevAny = row.prevAny;
            gather.quests.push_back(std::move(record));
        }
    Planner::QuestIndex index = Planner::QuestIndex::Build(std::move(gather));
    for (Planner::QuestRecord& record : index.quests)
        for (DumpRow const& row : dump)
            if (row.quest == record.id)
                record.refused = {static_cast<std::uint8_t>(row.refused[0]), static_cast<std::uint8_t>(row.refused[1])};
#ifndef QU5_BEFORE  // built with /DQU5_BEFORE: the cases of Homes() on the index as it loaded before QU5
    if (zonesPath)
        Planner::ClassQuests::NarrowToHomes(index);
#endif
    Planner::ClassQuests::JoinInto(index);
    if (!zonesPath)
        index.classRows = Restored(std::move(index.classRows));
    return index;
}

Rows const& D()
{
    static Planner::QuestIndex const index = DumpIndex(LoadDump("tests/class-quest-index-dump.tsv"));
    static Rows const rows = Restored(index.classRows);
    return rows;
}

void JoinEquality()
{
    std::vector<OldRow> const old = LoadOld("tests/class-quest-old-table.tsv");
    std::vector<DumpRow> const dump = LoadDump("tests/class-quest-index-dump.tsv");
    Check(old.size() == 174 && dump.size() >= old.size(),
          "the index dump holds the old table's rows and the walked steps: " + std::to_string(old.size()) + ", " +
              std::to_string(dump.size()));
    bool sameOwn = true;
    int oldClass = 0;
    for (OldRow const& o : old)
    {
        if (!o.rewardSpell)
            continue;
        ++oldClass;
        Entry const* entry = FindEntry(o.quest);
        std::string lower = o.cause;
        for (char& c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        sameOwn = sameOwn && entry &&
                  (lower == CauseWord(entry->cause) ||
                   (entry->cause == Cause::Matrix && (lower == "value" || lower == "objective")) ||
                   (entry->cause == Cause::Objective && lower == "value")) &&
                  o.rewardSpell == entry->rewardSpell && o.learns == entry->learns;
    }
    Check(sameOwn && oldClass == 50, "every class quest keeps its cause and spells in the table");

    Rows const& joined = D();
    int missing = 0, limitsDiffer = 0, lost = 0, extra = 0, negative = 0, refusedRows = 0, unreached = 0;
    std::string firstDiff;
    for (OldRow const& o : old)
    {
        Row const* row = Find(joined, o.quest);
        if (!row)
        {
            ++unreached;
            std::printf("info: finding: old step %u is on no class quest's chain in the index\n", o.quest);
            continue;
        }
        if (!row->inIndex)
        {
            ++missing;
            std::printf("info: finding: quest %u is not in the index\n", o.quest);
            continue;
        }
        if (row->classMask != o.classMask || row->raceMask != o.raceMask || row->minLevel != o.minLevel)
        {
            ++limitsDiffer;
            if (firstDiff.empty())
                firstDiff = "quest " + std::to_string(o.quest) + " limits " + std::to_string(row->classMask) + "/" +
                            std::to_string(row->raceMask) + "/" + std::to_string(row->minLevel) + " old " +
                            std::to_string(o.classMask) + "/" + std::to_string(o.raceMask) + "/" +
                            std::to_string(o.minLevel);
        }
        for (std::uint32_t const prev : {o.prev0, o.prev1})
            if (prev && !Has(row->prev, prev))
            {
                ++lost;
                std::printf("info: finding: old predecessor %u of %u is not among the index's\n", prev, o.quest);
            }
        for (std::uint32_t const prev : row->prev)
            if (prev != o.prev0 && prev != o.prev1)
            {
                ++extra;
                Row const* walked = Find(joined, prev);
                std::printf("info: the index names predecessor %u of %u, the old table lacked it: %s\n", prev, o.quest,
                            walked && walked->inIndex ? "a step of the join"
                                                      : "a row without a record in the dump (the live index has it)");
            }
        negative += row->active.empty() ? 0 : 1;
        refusedRows += (row->refused[0] || row->refused[1]) ? 1 : 0;
    }
    JoinCounts const counts = CountsOf(joined);
    std::printf(
        "info: join of the index dump: %u class quests, %u steps (%u without a record), %d old rows unreached, %d not "
        "in the index, %d with a predecessor to be active, %d refused on a side, %d extra predecessors\n",
        counts.classQuests, counts.steps, counts.missing, unreached, missing, negative, refusedRows, extra);
    Check(missing == 0 && limitsDiffer == 0,
          "the joined limits (class, race, level) equal the old table's for every row" +
              (firstDiff.empty() ? std::string() : ": " + firstDiff));
    Check(lost == 0, "every old predecessor is among the index's: " + std::to_string(lost) + " lost");
    Check(unreached == 0 && counts.classQuests == 56 && refusedRows == 2,
          "the chains walked from the index reach every old step row; 56 class quests, 2 refused on a side");
}

std::string DueList(std::vector<Due> const& due)
{
    std::string out;
    for (Due const& d : due)
        out += " " + std::to_string(d.spell) + "<-" + std::to_string(d.quest) + (d.failed ? "(failed)" : "");
    return out.empty() ? " none" : out;
}

std::string BonusList(std::vector<std::pair<std::uint32_t, float>> const& bonus)
{
    std::string out;
    for (auto const& [quest, xp] : bonus)
        out += " " + std::to_string(quest);
    return out.empty() ? " none" : out;
}

bool DueHas(std::vector<Due> const& due, std::uint32_t spell, std::uint32_t quest = 0, bool failed = false)
{
    return std::any_of(due.begin(), due.end(), [&](Due const& d)
                       { return d.spell == spell && (!quest || d.quest == quest) && (!quest || d.failed == failed); });
}

bool BonusHas(std::vector<std::pair<std::uint32_t, float>> const& bonus, std::uint32_t quest)
{
    return std::any_of(bonus.begin(), bonus.end(), [quest](auto const& b) { return b.first == quest; });
}

// A small index from records (quest, class, race, level, predecessors, refused on both sides)
struct Rec
{
    std::uint32_t quest, classMask, raceMask, minLevel;
    std::vector<std::int32_t> prev;
    bool refused;
};

Planner::QuestIndex Mini(std::vector<Rec> const& recs)
{
    Planner::QuestGather gather;
    for (Rec const& rec : recs)
    {
        Planner::QuestRecord record;
        record.id = rec.quest;
        record.classMask = rec.classMask;
        record.raceMask = rec.raceMask;
        record.minLevel = rec.minLevel;
        record.prevAny = rec.prev;
        gather.quests.push_back(std::move(record));
    }
    Planner::QuestIndex index = Planner::QuestIndex::Build(std::move(gather));
    for (Planner::QuestRecord& record : index.quests)
        for (Rec const& rec : recs)
            if (rec.quest == record.id && rec.refused)
                record.refused = {1, 1};
    Planner::ClassQuests::JoinInto(index);
    index.classRows = Restored(std::move(index.classRows));
    return index;
}

// Prints a named case: each class quest's judgement, the level-up due list and the bonus quests
template <typename RouteOf>
std::vector<Due> Case(std::string const& name, Rows const& rows, BotFacts const& bot,
                      std::vector<std::uint32_t> const& quests, RouteOf const& route,
                      std::vector<std::pair<std::uint32_t, float>>* bonusOut = nullptr)
{
    std::string judged;
    for (std::uint32_t const quest : quests)
    {
        Row const* row = Find(rows, quest);
        Judgement const judgement = row ? Judge(rows, *row, bot, noTrainer, route) : Judgement{};
        judged += " " + std::to_string(quest) + ":" + VerdictWord(judgement.verdict) +
                  (judgement.step ? "@" + std::to_string(judgement.step->quest()) : std::string()) +
                  (judgement.waitsOn ? " waits on " + std::to_string(judgement.waitsOn) : std::string());
    }
    std::vector<Due> const due = DueQuests(rows, bot, When::LevelUp, noTrainer, route);
    auto const bonus = Bonuses(rows, bot, noTrainer, route);
    std::printf("info: case %s:%s; due at level-up:%s; bonus:%s\n", name.c_str(), judged.c_str(), DueList(due).c_str(),
                BonusList(bonus).c_str());
    if (bonusOut)
        *bonusOut = bonus;
    return due;
}

constexpr std::uint32_t DRUID = 11, SHAMAN = 7;

Judgement JudgeD(std::uint32_t quest, BotFacts const& bot)
{
    Row const* row = Find(D(), quest);
    return row ? Judge(D(), *row, bot, noTrainer, anyRoute) : Judgement{};
}
constexpr std::uint32_t DWARF = 3, TAUREN = 6;

void NamedCases()
{
    std::vector<OldRow> const old = LoadOld("tests/class-quest-old-table.tsv");
    auto const recOf = [&old](std::uint32_t quest, bool refused, std::uint32_t raceMask = 0)
    {
        for (OldRow const& o : old)
            if (o.quest == quest)
            {
                Rec rec{quest, o.classMask, raceMask ? raceMask : o.raceMask, o.minLevel, {}, refused};
                for (std::uint32_t const prev : {o.prev0, o.prev1})
                    if (prev)
                        rec.prev.push_back(static_cast<std::int32_t>(prev));
                return rec;
            }
        return Rec{quest, 0, 0, 0, {}, refused};
    };
    std::vector<std::pair<std::uint32_t, float>> bonus;

    // 1: the bear chain's step 5930, refused by hand here (the index refuses no talk step now), for a tauren druid:
    // Bear Form's quest is automatic, due at level-up
    std::vector<DumpRow> dump = LoadDump("tests/class-quest-index-dump.tsv");
    for (DumpRow& row : dump)
        if (row.quest == 5930)
            row.refused[0] = row.refused[1] = 1;
    Planner::QuestIndex const bearIndex = DumpIndex(dump);
    Rows const bear = Restored(bearIndex.classRows);
    std::vector<Due> due = Case("1 tauren druid 10, step 5930 refused", bear, Bot(DRUID, TAUREN, 10), {6002}, anyRoute);
    Row const* bearQuest = Find(bear, 6002);
    Check(DueHas(due, 5487, 6002) && bearQuest &&
              Judge(bear, *bearQuest, Bot(DRUID, TAUREN, 10), noTrainer, anyRoute).verdict == Verdict::NotDoable,
          "case 1: a refused step makes the class quest automatic: due at level-up");

    // WPC44a: a class quest refused only for its items stays automatic, whatever the bot holds
    {
        Planner::QuestIndex items = Mini({recOf(1665, false)});
        items.quests[0].objectives = {{Planner::ObjectiveKind::Item, 7937, 1, Planner::POI_FIRST_ITEM, {}}};
        Planner::QuestExec::MarkRefusals(items.quests);
        Planner::ClassQuests::JoinInto(items);
        due = DueQuests(items.classRows, Bot(WARRIOR, HUMAN, 10), When::LevelUp, noTrainer, anyRoute);
        Check(Planner::QuestExec::AsksItemsOnly(items.quests[0]) && DueHas(due, 71, 1665),
              "WPC44a: an items-only class quest is automatic");
    }

    // 2 and 3: an Alliance warrior whose only Defensive Stance quest is 1665 with a refused step (1640 here, as the
    // executor refused it before questing-4 QU25), then with 1678; 2b: 1640 done, as since QU25, 1665 is doable
    Planner::QuestIndex const only1665 =
        Mini({recOf(1638, false), recOf(1639, false), recOf(1640, true), recOf(1665, false)});
    due = Case("2 human warrior 10, 1665 only", only1665.classRows, Bot(WARRIOR, HUMAN, 10), {1665}, anyRoute, &bonus);
    Check(DueHas(due, 71, 1665) && bonus.empty(), "case 2: the only quest of the spell is automatic: due, no bonus");
    Planner::QuestIndex const done1640 =
        Mini({recOf(1638, false), recOf(1639, false), recOf(1640, false), recOf(1665, false)});
    due =
        Case("2b human warrior 10, 1665 doable", done1640.classRows, Bot(WARRIOR, HUMAN, 10), {1665}, anyRoute, &bonus);
    Check(due.empty() && BonusHas(bonus, 1638),
          "case 2b: 1640 not refused: 1665 is doable, the bonus on 1638, nothing due");
    Planner::QuestIndex const with1678 = Mini({recOf(1638, false), recOf(1639, false), recOf(1640, true),
                                               recOf(1665, false), recOf(1678, false, 1101), recOf(1679, false, 1101)});
    due = Case("3 human warrior 10, 1665 and 1678", with1678.classRows, Bot(WARRIOR, HUMAN, 10), {1665, 1678}, anyRoute,
               &bonus);
    Check(due.empty() && BonusHas(bonus, 1679),
          "case 3: one doable quest of the spell: the bonus through 1678's chain (1679), nothing due");

    // 4: Horde warrior, 1505 -> 1498
    due = Case("4a orc warrior 10", D(), Bot(WARRIOR, ORC, 10), {1498, 1819}, anyRoute, &bonus);
    bool const firstStep = due.empty() && BonusHas(bonus, 1505) && !BonusHas(bonus, 1498);
    due = Case("4b orc warrior 10, 1505 rewarded", D(), Bot(WARRIOR, ORC, 10, {1505}), {1498, 1819}, anyRoute, &bonus);
    Check(firstStep && due.empty() && BonusHas(bonus, 1498) && !BonusHas(bonus, 1505),
          "case 4: the bonus on 1505, then on 1498");

    // 5: a hunter's chain from its first step
    due = Case("5 orc hunter 10", D(), Bot(HUNTER, ORC, 10), {6081, 6082}, anyRoute, &bonus);
    Check(BonusHas(bonus, 6062) && !DueHas(due, 6991) && !DueHas(due, 1515),
          "case 5: the hunter's chains get the bonus on their first step 6062 (objective steps are doable)");

    // 6: given up once (the record's feed below the limit): still offered; twice: failed, due, not offered
    QuestFail::Book record;
    record.Note(21, 1498, "timeout", 10, 1);
    BotFacts once = Bot(WARRIOR, ORC, 10, {1505});
    once.givenUp = QuestFail::GivenUp(record.RowsOf(21), GIVE_UP_LIMIT);
    due = Case("6a orc warrior 10, 1498 given up once", D(), once, {1498}, anyRoute, &bonus);
    bool const offered = due.empty() && BonusHas(bonus, 1498);
    record.Note(21, 1498, "no_target", 3, 2);
    BotFacts twice = once;
    twice.givenUp = QuestFail::GivenUp(record.RowsOf(21), GIVE_UP_LIMIT);
    due = Case("6b orc warrior 10, 1498 given up twice", D(), twice, {1498, 1819}, anyRoute, &bonus);
    Check(offered && DueHas(due, 71, 1498, true) && bonus.empty() &&
              DueHas(DueQuests(D(), twice, When::Check, noTrainer, anyRoute), 71, 1498, true),
          "case 6: given up once it is offered and not due; twice it is failed: due (also at a check), not offered");

    // 7: a step given up twice fails its class quest
    BotFacts step = Bot(WARRIOR, ORC, 10);
    step.givenUp = {1505};
    due = Case("7 orc warrior 10, step 1505 given up twice", D(), step, {1498}, anyRoute, &bonus);
    Check(DueHas(due, 71, 1498, true) && !BonusHas(bonus, 1505),
          "case 7: a step given up twice: its class quest is due");

    // 8: a definite no route fails it; a search cut short (or no graph) is unknown: nothing due
    auto const noRoute1505 = [](std::uint32_t quest) { return quest == 1505 ? Route::No : Route::Yes; };
    due = Case("8a orc warrior 10, no route to 1505", D(), Bot(WARRIOR, ORC, 10), {1498}, noRoute1505);
    bool const definite = DueHas(due, 71, 1498, true);
    auto const capped = [](std::uint32_t) { return Route::Unknown; };
    due = Case("8b orc warrior 10, every search cut short", D(), Bot(WARRIOR, ORC, 10), {1498, 1819}, capped, &bonus);
    Check(definite && due.empty() && bonus.empty() && JudgeId(1498, Bot(WARRIOR, ORC, 10)).verdict == Verdict::Bonus &&
              Judge(D(), *Find(D(), 1498), Bot(WARRIOR, ORC, 10), noTrainer, capped).verdict == Verdict::Unknown,
          "case 8: no route (-1) is failed and due; a cut-short search is unknown and nothing is due");

    // 9: the spell known: nothing
    BotFacts known = Bot(WARRIOR, ORC, 10);
    known.knownSpells = {71};
    due = Case("9 orc warrior 10 knowing 71", D(), known, {1498, 1819}, anyRoute, &bonus);
    Check(!DueHas(due, 71) && !BonusHas(bonus, 1505) && !BonusHas(bonus, 1818), "case 9: a known spell: nothing");

    // 10: a bot that keeps no possessions (not governed): everything at level-up, no bonus
    BotFacts loose = Bot(WARRIOR, ORC, 10);
    loose.governed = false;
    due = Case("10 ungoverned orc warrior 10", D(), loose, {1498}, anyRoute, &bonus);
    Check(DueHas(due, 71) && bonus.empty() && DueQuests(D(), loose, When::Check, noTrainer, anyRoute).empty(),
          "case 10: an ungoverned bot gets everything at level-up, no bonus, nothing at a check");

    // 11: an objective chain the executor does (shaman 1524-1527): doable now, its first step gets the bonus
    due = Case("11 orc shaman 10", D(), Bot(SHAMAN, ORC, 10), {1527}, anyRoute, &bonus);
    Check(!DueHas(due, 3599) && BonusHas(bonus, 1524),
          "case 11: the objective chain 1524-1527 is doable: bonus on 1524");

    // 12: shared spells by race; a predecessor with two alternatives (1795: 1804 Alliance, 1805 Horde)
    std::vector<std::pair<std::uint32_t, float>> dwarfBonus;
    std::vector<Due> const dwarf = Case("12a dwarf warrior 10", D(), Bot(WARRIOR, DWARF, 10),
                                        {1665, 1678, 1683, 9582, 10350}, anyRoute, &dwarfBonus);
    std::vector<Due> const human =
        Case("12b human warrior 10", D(), Bot(WARRIOR, HUMAN, 10), {1665, 1678, 1683, 9582, 10350}, anyRoute, &bonus);
    BotFacts const humanLock = Bot(WARLOCK, HUMAN, 30);
    BotFacts const undeadLock = Bot(WARLOCK, UNDEAD, 30);
    Case("12c human warlock 30", D(), humanLock, {1795}, anyRoute);
    Case("12d undead warlock 30", D(), undeadLock, {1795}, anyRoute);
    Walk const alliance = WalkChain(D(), *Find(D(), 1795), humanLock);
    Walk const horde = WalkChain(D(), *Find(D(), 1795), undeadLock);
    bool const sides = alliance.remaining.size() > 1 && alliance.remaining[1]->quest() == 1804 &&
                       horde.remaining.size() > 1 && horde.remaining[1]->quest() == 1805;
    // Questing-4 QU25: 1665's step 1640 is done since, so 1665 is doable for both, its bonus on its first step 1638
    Check(!DueHas(dwarf, 71) && BonusHas(dwarfBonus, 1679) && !DueHas(human, 71) && !BonusHas(bonus, 1679) &&
              BonusHas(dwarfBonus, 1638) && BonusHas(bonus, 1638) &&
              JudgeD(1665, Bot(WARRIOR, DWARF, 10)).verdict == Verdict::Bonus && sides,
          "case 12: a dwarf's and a human's Defensive Stance sets differ (1678 dwarf only), 1665 doable for both "
          "(bonus on 1638); 1795's walk takes 1804 for Alliance, 1805 for Horde");
}

void Scenarios()
{
    BotFacts const warrior = Bot(WARRIOR, ORC, 10, {1505});
    Judgement const path = JudgeId(1498, warrior);
    std::printf("info: warrior 10 (orc, 1505 rewarded) 1498: %s, bonus %.0f quests\n", Show(path).c_str(),
                CLASS_BONUS_QUESTS);
    Check(path.verdict == Verdict::Bonus && path.step->quest() == 1498, "a warrior at 10 with 1498 takeable: bonus");

    BotFacts const fresh = Bot(WARRIOR, ORC, 10);
    Check(JudgeId(1498, fresh).verdict == Verdict::Bonus && JudgeId(1498, fresh).step->quest() == 1505,
          "without 1505 the chain's next step 1505 gets the bonus: " + Show(JudgeId(1498, fresh)));

    BotFacts const hunter = Bot(HUNTER, ORC, 10);
    Walk const walk = WalkChain(R(), *Find(R(), 6081), hunter);
    Check(walk.next && walk.next->quest() == 6062,
          "a hunter's chain starts at its first step 6062: " + std::to_string(walk.next ? walk.next->quest() : 0));
    Check(JudgeId(6081, hunter).verdict == Verdict::Bonus && JudgeId(6081, hunter).step->quest() == 6062,
          "WU39: the taming steps (objective) are doable: the bonus on 6062, " + Show(JudgeId(6081, hunter)));
    BotFacts const tamed = Bot(HUNTER, ORC, 10, {6062, 6083, 6082});
    Check(JudgeId(6081, tamed).verdict == Verdict::Bonus, "after the taming steps 6081 gets the bonus");

    Check(JudgeId(1719, Bot(WARRIOR, ORC, 30, {1718})).verdict == Verdict::NotDoable, "automatic 1719: no bonus");
    Row const* path1498 = Find(R(), 1498);
    Check(Judge(R(), *path1498, warrior, noTrainer, [](std::uint32_t) { return Route::No; }).verdict == Verdict::Failed,
          "a quest with definitely no route: failed, no bonus");
    BotFacts known = warrior;
    known.knownSpells = {71};
    Check(JudgeId(1498, known).verdict == Verdict::SpellKnown, "a bot that knows Defensive Stance 71: no bonus");
    BotFacts gaveUp = warrior;
    gaveUp.givenUp = {1498};
    Check(JudgeId(1498, gaveUp).verdict == Verdict::Failed, "a quest given up twice: failed, no bonus");
    BotFacts low = Bot(WARRIOR, ORC, 9, {1505});
    Check(JudgeId(1498, low).verdict == Verdict::LowLevel, "below the quest's level: no bonus");
    Check(JudgeId(1498, Bot(WARRIOR, HUMAN, 10, {1505})).verdict == Verdict::NotForBot, "another race: no bonus");
    Check(JudgeId(1498, Bot(PALADIN, ORC, 10, {1505})).verdict == Verdict::NotForBot, "another class: no bonus");

    BotFacts ungoverned = warrior;
    ungoverned.governed = false;
    Check(JudgeId(1498, ungoverned).verdict == Verdict::NotGoverned &&
              Bonuses(R(), ungoverned, noTrainer, anyRoute).empty(),
          "an ungoverned bot gets no bonus");
    auto const counted = Bonuses(R(), warrior, noTrainer, anyRoute);
    Check(
        !counted.empty() && std::all_of(counted.begin(), counted.end(), [](std::pair<std::uint32_t, float> const& entry)
                                        { return entry.second == CLASS_BONUS_QUESTS; }),
        "every bonus entry counts CLASS_BONUS_QUESTS quests, whatever the bot's level (questing-4 QU38)");

    auto const bonuses = Bonuses(R(), warrior, noTrainer, anyRoute);
    std::printf("info: the orc warrior's bonuses:%s\n", BonusList(bonuses).c_str());
    Check(BonusHas(bonuses, 1498) && BonusHas(bonuses, 1818) && bonuses.size() == 2,
          "the orc warrior's bonuses: 1498 and 1819's step 1818 (objective, doable from WU39)");
    BotFacts stepDone = warrior;
    stepDone.rewarded.push_back(1818);
    std::sort(stepDone.rewarded.begin(), stepDone.rewarded.end());
    auto const later = Bonuses(R(), stepDone, noTrainer, anyRoute);
    std::printf("info: with 1818 rewarded:%s\n", BonusList(later).c_str());
    Check(BonusHas(later, 1498) && !BonusHas(later, 1818) && later.size() == 2,
          "questing-2 QS5 (d): the bonus covers a class quest's leading steps, each while it is the next: with 1818 "
          "rewarded the step after it takes the bonus");
    BotFacts const warlock = Bot(WARLOCK, UNDEAD, 30);
    Walk const felhunter = WalkChain(R(), *Find(R(), 1795), warlock);
    std::vector<std::uint32_t> const felhunterSteps = CompletionSteps(R(), *Find(R(), 1795), warlock);
    BotFacts rewardedWarlock = warlock;
    rewardedWarlock.rewarded = {1795};
    Check(!felhunterSteps.empty() && felhunterSteps.size() == felhunter.remaining.size() &&
              felhunterSteps.front() == 1795 && CompletionSteps(R(), *Find(R(), 1795), rewardedWarlock).empty(),
          "the completion rewards the class quest and its chain's steps not rewarded; none once it is (WU21a)");
    Check(felhunter.next && felhunter.next->quest() == 1801,
          "an undead warlock's chain to 1795 starts at the Horde 1801: " +
              std::to_string(felhunter.next ? felhunter.next->quest() : 0));
}

// ---- WU39's invariant: no bot stalls on a class-quest spell ----
using Teaches = std::function<bool(std::uint32_t)>;
using RouteFn = std::function<Route(std::uint32_t)>;
using DueFn = std::vector<Due> (*)(Rows const&, BotFacts const&, When, Teaches const&, RouteFn const&);

std::vector<Due> RulesDue(Rows const& rows, BotFacts const& bot, When when, Teaches const& teaches,
                          RouteFn const& route)
{
    return DueQuests(rows, bot, when, teaches, route);
}

// The parent's rules had no due function: the invariant must find their stalls
std::vector<Due> NoDue(Rows const&, BotFacts const&, When, Teaches const&, RouteFn const&) { return {}; }

// The spells the invariant covers: the bot lacks it, some class quest teaching it fits the bot and is at or below its
// level (the highest step level on its chain), the trainer does not teach it, and no such quest is rewarded
std::set<std::uint32_t> Covered(Rows const& rows, BotFacts const& bot, Teaches const& teaches)
{
    std::set<std::uint32_t> settled, open;
    for (Row const& row : rows)
    {
        if (!IsClassQuest(row) || !Fits(row, bot) || (row.own->learns && teaches(row.own->learns)))
            continue;
        if (KnowsSpell(row, bot) || Has(bot.rewarded, row.quest()))
            settled.insert(CallKey(*row.own));
        else if (WalkChain(rows, row, bot).level <= bot.level)
            open.insert(CallKey(*row.own));
    }
    for (std::uint32_t const spell : settled)
        open.erase(spell);
    return open;
}

void Add(std::vector<std::uint32_t>& sorted, std::uint32_t id)
{
    auto const it = std::lower_bound(sorted.begin(), sorted.end(), id);
    if (it == sorted.end() || *it != id)
        sorted.insert(it, id);
}

struct Tally
{
    int bots{0}, spells{0}, due{0}, bonus{0}, unknown{0}, waits{0}, moves{0}, maxMoves{0}, walked{0};
    std::string first, firstWaits;
};

// One bot's state: exactly one of due, bonus, or (neither) unknown or waiting on a predecessor ordinary questing does
std::string CheckState(Rows const& rows, BotFacts const& bot, Teaches const& teaches, RouteFn const& route, DueFn dueFn,
                       Tally& tally, bool count)
{
    std::vector<Due> const levelUp = dueFn(rows, bot, When::LevelUp, teaches, route);
    std::vector<Due> const check = dueFn(rows, bot, When::Check, teaches, route);
    std::vector<Due> const creation = dueFn(rows, bot, When::Creation, teaches, route);
    auto const bonus = Bonuses(rows, bot, teaches, route);
    std::size_t const side = SideOf(bot.race);
    std::set<std::uint32_t> const covered = Covered(rows, bot, teaches);
    for (std::uint32_t const spell : covered)
    {
        bool const due = std::any_of(levelUp.begin(), levelUp.end(),
                                     [spell](Due const& d) { return CallKey(*FindEntry(d.quest)) == spell; });
        bool offered = false, unknown = false, waits = false, twice = false;
        for (Row const& row : rows)
        {
            if (!IsClassQuest(row) || CallKey(*row.own) != spell || !Fits(row, bot))
                continue;
            Judgement const judgement = Judge(rows, row, bot, teaches, route);
            unknown = unknown || judgement.verdict == Verdict::Unknown;
            waits = waits || judgement.verdict == Verdict::StepWaits;
            if (judgement.verdict != Verdict::Bonus)
                continue;
            bool const listed = BonusHas(bonus, judgement.step->quest());
            offered = offered || listed;
            bool shared = false;  // the step is another spell's chain step too (the hunter's 6062)
            for (Row const& other : rows)
                if (IsClassQuest(other) && CallKey(*other.own) != spell && Fits(other, bot))
                {
                    Walk const walk = WalkChain(rows, other, bot);
                    shared = shared || (walk.next == judgement.step);
                }
            twice = twice || (due && listed && !shared);
        }
        if (count)
        {
            ++tally.spells;
            tally.due += due ? 1 : 0;
            tally.bonus += !due && offered ? 1 : 0;
            tally.unknown += !due && !offered && unknown ? 1 : 0;
            tally.waits += !due && !offered && !unknown && waits ? 1 : 0;
        }
        if (twice)
            return "spell " + std::to_string(spell) + " is due and gets the bonus";
        if (!due && !offered && !unknown && !waits)
            return "spell " + std::to_string(spell) + " stalls: not due, no bonus, no unknown way, no wait";
        if (!due && !offered && !unknown && waits && tally.firstWaits.empty())
            tally.firstWaits = "spell " + std::to_string(spell) + " (class " + std::to_string(bot.cls) + ", race " +
                               std::to_string(bot.race) + ", level " + std::to_string(bot.level) + ")";
    }
    // The feed can offer every bonus step: fits, not refused for the side, unlocked, at the bot's level, a route
    for (auto const& [quest, xp] : bonus)
    {
        Row const* row = Find(rows, quest);
        if (!bot.governed || !row || !Fits(*row, bot) || RefusedFor(*row, side) || !Unlocked(*row, bot) ||
            bot.level < row->minLevel || route(quest) != Route::Yes || Has(bot.rewarded, quest) ||
            Has(bot.givenUp, quest) || xp <= 0.0f)
            return "the bonus on " + std::to_string(quest) + " is one the feed can not offer";
    }
    // Side rules: a governed bot is given only automatic or failed quests, at a check only failed ones; an ungoverned
    // bot nothing at a check and no bonus; nothing for a known spell or a rewarded quest; creation covers level-up
    for (Due const& d : levelUp)
    {
        Row const* row = Find(rows, d.quest);
        Verdict const verdict = row ? Judge(rows, *row, bot, teaches, route).verdict : Verdict::NotForBot;
        if (bot.governed && verdict != Verdict::NotDoable && verdict != Verdict::Failed)
            return "a governed bot is given " + std::to_string(d.quest) + ", which is " + VerdictWord(verdict);
        if (!row || !covered.count(CallKey(*row->own)) || !DueHas(creation, d.spell))
            return "quest " + std::to_string(d.quest) + " is due outside the covered spells or not at creation";
    }
    for (Due const& d : check)
        if (!bot.governed || !d.failed)
            return "quest " + std::to_string(d.quest) + " is due at a check without being failed";
    if (!bot.governed && !bonus.empty())
        return "an ungoverned bot gets a bonus";
    return {};
}

// Grants what is due: the quest rewarded, its spells known
void Grant(Rows const& rows, BotFacts& bot, std::vector<Due> const& due)
{
    for (Due const& d : due)
    {
        Add(bot.rewarded, d.quest);
        Row const* row = Find(rows, d.quest);
        Add(bot.knownSpells, row->own->learns);
        Add(bot.knownSpells, row->own->rewardSpell);
    }
}

// The bot at level 1 with nothing done: its chains whole
BotFacts Fresh(BotFacts const& bot)
{
    BotFacts fresh;
    fresh.cls = bot.cls;
    fresh.race = bot.race;
    return fresh;
}

// Follows the rule's own moves until every covered spell is known at the top level: do the offered step (or give it up;
// twice is failed), resolve an unknown way, let ordinary questing do a waited-on predecessor, level up (the due
// function at each level-up, the check's after each move). A stall or a run past the bound is a counterexample
std::string Moves(Rows const& rows, BotFacts bot, Teaches const& teaches, std::map<std::uint32_t, Route>& routes,
                  std::mt19937& rng, DueFn dueFn, Tally& tally)
{
    RouteFn const route = [&routes](std::uint32_t quest) { return routes.count(quest) ? routes[quest] : Route::Yes; };
    std::map<std::uint32_t, int> giveUps;
    int bound = static_cast<int>(80 - bot.level) + 2;
    for (Row const& row : rows)
        if (IsClassQuest(row) && Fits(row, bot))
            bound += 3 * static_cast<int>(WalkChain(rows, row, Fresh(bot)).remaining.size()) + 2;
    Grant(rows, bot, dueFn(rows, bot, When::LevelUp, teaches, route));
    int moves = 0;
    for (; moves <= bound; ++moves)
    {
        Grant(rows, bot, dueFn(rows, bot, When::Check, teaches, route));
        std::set<std::uint32_t> const covered = Covered(rows, bot, teaches);
        if (covered.empty())
        {
            if (bot.level >= 80)
                break;
            ++bot.level;
            Grant(rows, bot, dueFn(rows, bot, When::LevelUp, teaches, route));
            continue;
        }
        std::uint32_t const spell = *covered.begin();
        Judgement act;
        for (Row const& row : rows)
            if (IsClassQuest(row) && CallKey(*row.own) == spell && Fits(row, bot))
            {
                Judgement const judgement = Judge(rows, row, bot, teaches, route);
                if (judgement.verdict == Verdict::Bonus)
                    act = judgement;
                else if ((judgement.verdict == Verdict::Unknown || judgement.verdict == Verdict::StepWaits) &&
                         act.verdict != Verdict::Bonus)
                    act = judgement;
            }
        if (act.verdict == Verdict::Bonus)
        {
            std::uint32_t const quest = act.step->quest();
            if (rng() % 4 == 0)
            {
                if (++giveUps[quest] >= static_cast<int>(GIVE_UP_LIMIT))
                    Add(bot.givenUp, quest);
            }
            else
            {
                Add(bot.rewarded, quest);
                if (IsClassQuest(*act.step))
                    Grant(rows, bot, {{act.step->own->learns, quest, false}});
            }
        }
        else if (act.verdict == Verdict::Unknown)
            routes[act.step->quest()] = rng() % 4 ? Route::Yes : Route::No;
        else if (act.verdict == Verdict::StepWaits)
            Add(bot.rewarded, act.waitsOn);
        else if (DueHas(dueFn(rows, bot, When::LevelUp, teaches, route), spell) && bot.level < 80)
        {
            ++bot.level;  // an automatic quest whose chain came within the bot's level: the next level-up grants it
            Grant(rows, bot, dueFn(rows, bot, When::LevelUp, teaches, route));
        }
        else if (bot.level >= 80)
            break;  // the top level: no bonus, no level-up (counted by CheckState)
        else
            return "stall on spell " + std::to_string(spell) + " at level " + std::to_string(bot.level) + " after " +
                   std::to_string(moves) + " moves";
    }
    tally.moves += moves;
    tally.maxMoves = std::max(tally.maxMoves, moves);
    ++tally.walked;
    if (moves > bound)
        return "not done after " + std::to_string(bound) + " moves";
    return {};
}

// (a) the hand-made fixture: the old table's chains with refused steps, a predecessor with two alternatives, a step
// above its class quest's level, a predecessor without a record, and a chain longer than the join's walk
Planner::QuestIndex Fixture()
{
    std::vector<OldRow> const old = LoadOld("tests/class-quest-old-table.tsv");
    std::vector<Rec> recs;
    for (OldRow const& o : old)
    {
        Rec rec{o.quest, o.classMask, o.raceMask, o.minLevel, {}, false};
        for (std::uint32_t const prev : {o.prev0, o.prev1})
            if (prev)
                rec.prev.push_back(static_cast<std::int32_t>(prev));
        rec.refused = o.quest == 5929 || o.quest == 9467 || o.quest == 6083;  // 1640 done since questing-4 QU25
        if (o.quest == 1649)
            rec.prev = {91001};  // a human paladin's Tome of Valor (1652) waits past the walk
        if (o.quest == 1498)
            rec.prev.push_back(90001);  // an ordinary orc quest opens it too
        if (o.quest == 1505)
            rec.minLevel = 12;  // above 1498's 10
        if (o.quest == 7601)
            rec.prev = {99999};  // no record: 7603's chain is broken
        if (o.quest == 9582)
            rec.prev = {91001};  // 20 steps before it: past the join's walk
        recs.push_back(rec);
    }
    recs.push_back({90001, 0, 690, 8, {}, false});
    for (std::uint32_t quest = 91001; quest <= 91020; ++quest)
        recs.push_back(
            {quest, 0, 1101, 1,
             quest < 91020 ? std::vector<std::int32_t>{static_cast<int>(quest + 1)} : std::vector<std::int32_t>{},
             false});
    return Mini(recs);
}

void Invariant(char const* name, Rows const& rows, std::uint32_t seed, DueFn dueFn, bool expectHolds)
{
    std::mt19937 rng(seed);
    std::vector<std::uint32_t> classQuests, steps, spells;
    for (Row const& row : rows)
    {
        (IsClassQuest(row) ? classQuests : steps).push_back(row.quest());
        if (IsClassQuest(row))
        {
            spells.push_back(row.own->learns);
            spells.push_back(row.own->rewardSpell);
        }
    }
    std::uint32_t const classes[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 11};
    std::uint32_t const races[] = {1, 2, 3, 4, 5, 6, 7, 8, 10, 11};
    int const BOTS = 3000;
    Tally tally;
    for (int n = 0; n < BOTS && tally.first.empty(); ++n)
    {
        BotFacts bot;
        bot.cls = classes[rng() % 10];
        bot.race = races[rng() % 10];
        bot.level = 1 + rng() % 80;
        bot.governed = rng() % 4 != 0;
        // A random prefix of random chains (walked with nothing rewarded), random class quests, spells, give-ups
        for (Row const& row : rows)
            if (IsClassQuest(row) && Fits(row, bot) && rng() % 3 == 0)
            {
                Walk const walk = WalkChain(rows, row, Fresh(bot));
                std::size_t const done = rng() % (walk.remaining.size() + 1);
                for (std::size_t i = 0; i < done; ++i)
                    Add(bot.rewarded, walk.remaining[walk.remaining.size() - 1 - i]->quest());
            }
        for (std::uint32_t const quest : classQuests)
            if (rng() % 12 == 0)
                Add(bot.rewarded, quest);
        for (std::uint32_t const spell : spells)
            if (spell && rng() % 8 == 0)
                Add(bot.knownSpells, spell);
        std::map<std::uint32_t, int> giveUps;
        for (std::vector<std::uint32_t> const* list : {&classQuests, &steps})
            for (std::uint32_t const quest : *list)
                if (rng() % 15 == 0)
                    giveUps[quest] = 1 + static_cast<int>(rng() % 2);
        for (auto const& [quest, times] : giveUps)
            if (times >= static_cast<int>(GIVE_UP_LIMIT))
                Add(bot.givenUp, quest);
        std::set<std::uint32_t> taught;
        for (std::uint32_t const spell : spells)
            if (spell && rng() % 12 == 0)
                taught.insert(spell);
        std::map<std::uint32_t, Route> routes;
        for (std::vector<std::uint32_t> const* list : {&classQuests, &steps})
            for (std::uint32_t const quest : *list)
            {
                std::uint32_t const roll = rng() % 100;
                routes[quest] = roll < 75 ? Route::Yes : (roll < 83 ? Route::No : Route::Unknown);
            }
        Teaches const teaches = [&taught](std::uint32_t spell) { return taught.count(spell) > 0; };
        RouteFn const route = [&routes](std::uint32_t quest)
        { return routes.count(quest) ? routes[quest] : Route::Yes; };
        std::string const who = "bot " + std::to_string(n) + " (class " + std::to_string(bot.cls) + ", race " +
                                std::to_string(bot.race) + ", level " + std::to_string(bot.level) +
                                (bot.governed ? ", governed" : ", not governed") + ")";
        ++tally.bots;
        std::string why = CheckState(rows, bot, teaches, route, dueFn, tally, true);
        if (why.empty())
            why = Moves(rows, bot, teaches, routes, rng, dueFn, tally);
        if (!why.empty())
            tally.first = who + ": " + why;
    }
    std::printf(
        "info: invariant %s seed %u (%s): %d bots, %d covered spells: %d due, %d bonus, %d unknown, %d wait on a "
        "predecessor ordinary questing does%s; moves to done %d on %d bots, at most %d\n",
        name, seed, expectHolds ? "the rules" : "without a due function", tally.bots, tally.spells, tally.due,
        tally.bonus, tally.unknown, tally.waits,
        tally.firstWaits.empty() ? "" : (" (first " + tally.firstWaits + ")").c_str(), tally.moves, tally.walked,
        tally.maxMoves);
    if (expectHolds)
        Check(tally.first.empty() && tally.bonus > 0 && tally.due > 0 && tally.unknown > 0 &&
                  (tally.waits > 0 || std::string(name) != "fixture"),
              std::string("WU39 invariant on ") + name + ": no stall, never due and bonus, bounded moves" +
                  (tally.first.empty() ? std::string() : ": first counterexample " + tally.first));
    else
        Check(!tally.first.empty(), std::string("WU39 invariant on ") + name +
                                        " finds the stall of rules without a due function: " + tally.first);
}

// ---- The planner wiring (WU20a-2): a synthetic hub planned end to end by Goals::PlanGoals ----
namespace G = Planner::Goals;
namespace GH = Planner::GoalHarness;

constexpr std::uint32_t HUB_GIVER = 93001, FAR_GIVER = 93002, CLASS_QUEST = 1498, CLASS_PREV = 1505;
constexpr std::uint32_t GATE = 93011, GATED = 93010, ORDINARY = 95001, ORDINARY_COUNT = 5;
constexpr float FAR_YARDS = 1600.0f;

// A hub with five kill quests near its giver; Path of Defense (1498) at the hub or 1600 yards away; GATED opened only
// by GATE naming it as its NextQuestId (the core's prevQuests, the 1795 gap)
Planner::QuestIndex World(bool classAtHub, Planner::Snapshot const& bot)
{
    Planner::QuestGather gather;
    Planner::Place const& at = bot.position;
    float const hx = at.x, hy = at.y + 5.0f;
    float const cx = classAtHub ? hx : hx + FAR_YARDS, cy = hy;
    gather.places.push_back({at.map, hx, hy, 0.0f, HUB_GIVER, false, bot.zone, bot.area, Planner::NO_CAMP});
    if (!classAtHub)
        gather.places.push_back({at.map, cx, cy, 0.0f, FAR_GIVER, false, bot.zone, bot.area, Planner::NO_CAMP});
    std::uint32_t target = 94001;
    auto const add = [&](std::uint32_t id, std::uint32_t xp, std::uint32_t giver, float x, float y)
    {
        Planner::QuestRecord quest;
        quest.id = id;
        quest.level = 10;
        quest.minLevel = 8;
        quest.xpBase = xp;
        quest.objectives.push_back({Planner::ObjectiveKind::Kill, target, 6u, 0, {}});
        for (float const offset : {-8.0f, 0.0f, 8.0f})
            gather.targets.push_back({target, false, at.map, x + offset, y + offset, 0.0f});
        gather.relations.push_back({id, giver, false, false});
        gather.relations.push_back({id, giver, false, true});
        gather.quests.push_back(std::move(quest));
        ++target;
    };
    for (std::uint32_t i = 0; i < ORDINARY_COUNT; ++i)
        add(ORDINARY + i, 450 + 50 * i, HUB_GIVER, hx + 60.0f + 25.0f * i, hy - 40.0f + 20.0f * i);
    add(CLASS_QUEST, 550, classAtHub ? HUB_GIVER : FAR_GIVER, cx + 70.0f, cy + 30.0f);
    gather.quests.back().minLevel = 10;
    gather.quests.back().classMask = 1;
    gather.quests.back().raceMask = 690;
    gather.quests.back().prevAny = {static_cast<std::int32_t>(CLASS_PREV)};
    add(GATE, 400, HUB_GIVER, hx - 60.0f, hy + 50.0f);
    add(GATED, 500, HUB_GIVER, hx - 70.0f, hy - 50.0f);
    gather.quests.back().prevAny = {static_cast<std::int32_t>(GATE)};
    Planner::QuestIndex joined = Planner::ClassQuests::Joined(Planner::QuestIndex::Build(std::move(gather)));
    joined.classRows = Restored(std::move(joined.classRows));
    return joined;
}

Planner::Snapshot Orc()
{
    Planner::Snapshot bot = GH::Bot(10, 5000);
    bot.race = 2;
    bot.cls = 1;
    bot.team = 1;
    bot.rewardedQuests = {CLASS_PREV};
    return bot;
}

G::Situation GovernedAt()
{
    G::Situation situation = GH::Base();
    situation.governed = true;
    return situation;
}

// The route's takes: the quests its orders take at their givers
std::vector<std::uint32_t> RouteTakes(G::RoutePlan const& route)
{
    std::vector<std::uint32_t> takes;
    for (Planner::QuestOrder const& order : route.orders)
        for (Planner::QuestOrderNeed const& need : order.expected)
            if (need.objective == Planner::ORDER_TAKE)
                takes.push_back(need.quest);
    return takes;
}

std::string Ranked(G::GoalPlan const& plan)
{
    std::string takes;
    for (std::uint32_t const quest : RouteTakes(plan.route))
        takes += " " + std::to_string(quest);
    return "[" + GH::Summary(plan.ranked) + "] route takes:" + (takes.empty() ? " none" : takes);
}

bool TakesClass(G::GoalPlan const& plan, std::uint32_t quest)
{
    std::vector<std::uint32_t> const takes = RouteTakes(plan.route);
    return std::find(takes.begin(), takes.end(), quest) != takes.end();
}

bool HasClassOption(G::Ranked const& ranked)
{
    return std::any_of(ranked.options.begin(), ranked.options.end(),
                       [](G::Option const& option) { return option.reason == REASON_WORD; });
}

bool TopClassTrip(G::Ranked const& ranked)
{
    G::Option const* top = GH::Top(ranked);
    return top && top->reason == REASON_WORD && top->kind == G::GoalKind::Quest &&
           top->targetType == G::TargetType::Camp;
}

G::Option const* RouteOption(G::Ranked const& ranked)
{
    auto const it = std::find_if(ranked.options.begin(), ranked.options.end(),
                                 [](G::Option const& option) { return GH::IsRoute(option); });
    return it == ranked.options.end() ? nullptr : &*it;
}

bool TopRouteTaking(G::GoalPlan const& plan, std::uint32_t quest)
{
    G::Option const* top = GH::Top(plan.ranked);
    return top && GH::IsRoute(*top) && top->reason == G::ROUTE_REASON && TakesClass(plan, quest);
}

// The hub's near route (questing-3 QT6b: the route is the bot's quest goal): one order beside the bot, worth the
// hub's quests; with `takesClass` an order takes 1498 too, as a route by the giver at the hub does
G::RoutePlan HubRoute(Planner::Snapshot const& bot, bool takesClass)
{
    G::RoutePlan route = GH::NearRoute(bot, GH::Base(), 2500.0f, 0.0f, 20.0f);
    if (takesClass)
        route.orders.front().expected.push_back({CLASS_QUEST, Planner::ORDER_TAKE, 0});
    return route;
}

G::Situation OnRoute(G::Situation situation, G::RoutePlan const& route)
{
    situation.route = &route;
    return situation;
}

// A plan put up against the goal at a moment (questing-4 QU35: an order's checkpoint; no clock ranks a goal again)
G::ReplanInput AtMoment(G::CurrentGoal const& current, G::GoalPlan const& plan)
{
    G::ReplanInput in;
    in.current = current;
    in.fresh = &plan.ranked;
    in.delta.checkpoint = true;
    return in;
}

std::string Verdict(G::Replan const& replan)
{
    return std::string(G::ReplanWord(replan.verdict)) + " " + replan.reason +
           (replan.chosen ? " " + G::ChoiceWord(*replan.chosen) + " " + replan.chosen->reason : std::string());
}

void Wiring()
{
    Planner::Snapshot const bot = Orc();
    Planner::QuestIndex const far = World(false, bot);
    Planner::QuestIndex const near = World(true, bot);
    Planner::RouteContext farContext;
    farContext.quests = &far;
    Planner::RouteContext nearContext;
    nearContext.quests = &near;

    // The hub's near route, without and with 1498 among its takes
    G::RoutePlan const plain = HubRoute(bot, false);
    G::RoutePlan const taking = HubRoute(bot, true);

    // A warrior at 10 with 1498 takeable: the lone trip over the near route that does not take it
    G::GoalPlan const lone =
        G::PlanGoals(Planner::TakeFixture::Answered(bot, farContext), farContext, OnRoute(GovernedAt(), plain));
    std::printf("info: warrior 10, giver 1600 yd off: %s\n", Ranked(lone).c_str());
    Check(TopClassTrip(lone.ranked) && RouteOption(lone.ranked),
          "wiring: a governed warrior 10 picks the lone trip to 1498 over its near route");

    // The giver at the hub: the near route that takes 1498 with the quests near it carries it, no lone trip
    G::GoalPlan const carried =
        G::PlanGoals(Planner::TakeFixture::Answered(bot, nearContext), nearContext, OnRoute(GovernedAt(), taking));
    std::printf("info: warrior 10, giver at the hub: %s\n", Ranked(carried).c_str());
    Check(TopRouteTaking(carried, CLASS_QUEST) && !HasClassOption(carried.ranked),
          "wiring: a near route that takes 1498 with the quests near it stands for the class quest");

    // Mid-order: the order under way goes on (QU34), the trip comes at the order's end (QU37: the class quest is a
    // kind above the quest goal, taken at the next moment that may change the goal)
    Planner::Snapshot running = bot;
    running.currentGoal = {static_cast<std::uint32_t>(G::GoalKind::Quest), 0, 1};
    G::GoalPlan const mid =
        G::PlanGoals(Planner::TakeFixture::Answered(running, farContext), farContext, OnRoute(GovernedAt(), plain));
    G::CurrentGoal const current{G::GoalKind::Quest, 0, 0.0f, false, false, G::TargetType::Route};
    G::ReplanInput midOrder = AtMoment(current, mid);
    midOrder.delta = {};
    midOrder.delta.situation = true;
    midOrder.orderRuns = true;
    G::Replan const stays = G::ReplanDecision(midOrder);
    std::printf("info: mid-order: %s; %s\n", Ranked(mid).c_str(), Verdict(stays).c_str());
    Check(!mid.classBonus.empty() && stays.verdict == G::ReplanVerdict::Stay && stays.deferred &&
              stays.reason == "order_first",
          "wiring: a bot mid-order finishes its order first (" + Verdict(stays) + ")");
    midOrder.delta = {};
    midOrder.delta.orderEnd = true;
    G::Replan const after = G::ReplanDecision(midOrder);
    Check(after.verdict == G::ReplanVerdict::Switch && after.chosen && after.chosen->reason == REASON_WORD,
          "wiring: at the order's end the next decision takes the class trip (" + Verdict(after) + ")");

    // A bridge goal outranks the class quest; a sick bot rests first
    G::GoalPlan const bridge = G::PlanGoals(Planner::TakeFixture::Answered(bot, farContext), farContext, GovernedAt());
    Planner::GoalApply::Slot bridgeSlot;
    Planner::GoalApply::Active bridgeGoal;
    bridgeGoal.kind = G::GoalKind::TravelElsewhere;
    bridgeGoal.target = 7;
    bridgeGoal.source = Planner::GoalApply::Source::Bridge;
    bridgeSlot.Set(bridgeGoal);
    std::printf("info: bridge goal held in the slot; the planner picks: %s\n", Ranked(bridge).c_str());
    Check(GH::Top(bridge.ranked) &&
              !Planner::GoalApply::MayReplace(bridgeSlot.Query(), Planner::GoalApply::Source::Planner),
          "wiring: a bridge goal outranks the class quest");
    Planner::Snapshot sick = bot;
    sick.sickMs = 60000;
    G::GoalPlan const resting =
        G::PlanGoals(Planner::TakeFixture::Answered(sick, farContext), farContext, GovernedAt());
    std::printf("info: sick: %s\n", Ranked(resting).c_str());
    Check(GH::Top(resting.ranked) && GH::Top(resting.ranked)->kind == G::GoalKind::SickWait &&
              !HasClassOption(resting.ranked),
          "wiring: a sick bot rests first");

    // No bonus: not governed, the spell known, given up
    G::GoalPlan const ungoverned =
        G::PlanGoals(Planner::TakeFixture::Answered(bot, nearContext), nearContext, OnRoute(GH::Base(), taking));
    G::Situation known = GovernedAt();
    known.knownClassQuestSpells = {71};
    G::GoalPlan const knows = G::PlanGoals(Planner::TakeFixture::Answered(bot, farContext), farContext, known);
    G::Situation givenUp = GovernedAt();
    givenUp.givenUpQuests = {CLASS_QUEST};
    G::GoalPlan const gaveUp = G::PlanGoals(Planner::TakeFixture::Answered(bot, farContext), farContext, givenUp);
    std::printf("info: ungoverned at the hub: %s\n", Ranked(ungoverned).c_str());
    G::Option const* const ungovernedRoute = RouteOption(ungoverned.ranked);
    Check(ungoverned.classBonus.empty() && ungovernedRoute && ungovernedRoute->bonus == 0.0f &&
              knows.classBonus.empty() && !HasClassOption(knows.ranked) && gaveUp.classBonus.empty() &&
              !HasClassOption(gaveUp.ranked),
          "wiring: an ungoverned bot (its route taking 1498 unlifted), a known spell and a given-up quest get no "
          "bonus and no trip");
    // WU39: the route test tells a way, definitely no way, and a search cut short or no graph apart
    {
        G::Model const model{};
        Planner::RouteGaps gaps;
        std::optional<G::ClassTrip> best;
        constexpr Planner::RouteCaller ASKER = Planner::RouteCaller::ClassQuest;
        Planner::RouteContext capped = farContext;
        capped.travel = [](Planner::Place const&, Planner::Place const&) { return Planner::TRAVEL_CAPPED; };
        Planner::RouteContext none = farContext;
        none.travel = [](Planner::Place const&, Planner::Place const&) { return Planner::TRAVEL_NO_ROUTE; };
        Planner::RouteContext unsure = farContext;
        unsure.travel = [](Planner::Place const&, Planner::Place const&) { return Planner::TRAVEL_UNSURE; };
        Planner::QuestIndex otherMap = far;
        for (Planner::QuestPlace& place : otherMap.places)
            place.mapId += 1;
        Planner::RouteContext noGraph;
        noGraph.quests = &otherMap;
        Route const walk = G::ClassQuestRoute(bot, farContext, model, CLASS_QUEST, ASKER, gaps, best);
        bool const trip = best.has_value();
        Route const cut = G::ClassQuestRoute(bot, capped, model, CLASS_QUEST, ASKER, gaps, best);
        Route const no = G::ClassQuestRoute(bot, none, model, CLASS_QUEST, ASKER, gaps, best);
        Route const graph = G::ClassQuestRoute(bot, noGraph, model, CLASS_QUEST, ASKER, gaps, best);
        Route const giverless = G::ClassQuestRoute(bot, farContext, model, 42, ASKER, gaps, best);
        Route const stuck = G::ClassQuestRoute(bot, unsure, model, CLASS_QUEST, ASKER, gaps, best);
        std::size_t const at = static_cast<std::size_t>(Planner::RouteCaller::ClassQuest);
        Check(walk == Route::Yes && trip && cut == Route::Unknown && no == Route::No && graph == Route::Unknown &&
                  giverless == Route::Unknown && stuck == Route::Unknown && gaps.capped[at] == 1 &&
                  gaps.noRoute[at] == 2,
              "wiring: the route test answers yes, unknown for a search cut short (-2), another map without a graph or "
              "a quest without a giver (PZ1a: missing data grants nothing) or a way unsure (-3, PX8d), no for -1");
        G::GoalPlan const cappedPlan = G::PlanGoals(Planner::TakeFixture::Answered(bot, capped), capped, GovernedAt());
        Check(cappedPlan.classBonus.empty() && !HasClassOption(cappedPlan.ranked),
              "wiring: a search cut short gives no bonus and no trip (unknown: nothing is failed either)");
        G::GoalPlan const unsurePlan = G::PlanGoals(Planner::TakeFixture::Answered(bot, unsure), unsure, GovernedAt());
        G::GoalPlan const nonePlan = G::PlanGoals(Planner::TakeFixture::Answered(bot, none), none, GovernedAt());
        Check(unsurePlan.classFailed.empty() && !nonePlan.classFailed.empty(),
              "wiring: a way unsure fails no class quest, so nothing is granted; a way really missing does (PX8d)");
    }
    // The feed (WT35d, SituationOf): the bot's failure record at GIVE_UP_LIMIT
    std::uint32_t constexpr RECORD_BOT = 21;
    QuestFail::Book record;
    record.Note(RECORD_BOT, CLASS_QUEST, "timeout", 10, 1);
    G::Situation fedOnce = GovernedAt();
    fedOnce.givenUpQuests = QuestFail::GivenUp(record.RowsOf(RECORD_BOT), GIVE_UP_LIMIT);
    G::GoalPlan const once = G::PlanGoals(Planner::TakeFixture::Answered(bot, farContext), farContext, fedOnce);
    record.Note(RECORD_BOT, CLASS_QUEST, "no_target", 3, 2);
    G::Situation fedTwice = GovernedAt();
    fedTwice.givenUpQuests = QuestFail::GivenUp(record.RowsOf(RECORD_BOT), GIVE_UP_LIMIT);
    G::GoalPlan const twice = G::PlanGoals(Planner::TakeFixture::Answered(bot, farContext), farContext, fedTwice);
    Check(fedOnce.givenUpQuests.empty() && !once.classBonus.empty() && HasClassOption(once.ranked),
          "wiring: a class quest given up once by the record keeps its bonus and trip");
    Check(fedTwice.givenUpQuests == std::vector<std::uint32_t>{CLASS_QUEST} && twice.classBonus.empty() &&
              !HasClassOption(twice.ranked),
          "wiring: given up twice, the record's feed withholds the bonus and the trip");

    // The 1795 gap: a quest opened only by another's NextQuestId waits for that one. The route takes what the
    // snapshot's take answer allows (the core's CanTakeQuest; its fixture here) and prices the unlocks by the index
    Planner::Snapshot opened = bot;
    opened.rewardedQuests = {CLASS_PREV, GATE};
    std::sort(opened.rewardedQuests.begin(), opened.rewardedQuests.end());
    Planner::Snapshot const gatedBot = Planner::TakeFixture::Answered(bot, nearContext);
    Planner::Snapshot const openedBot = Planner::TakeFixture::Answered(opened, nearContext);
    auto const takeable = [](Planner::Snapshot const& who, std::uint32_t quest)
    { return std::binary_search(who.takeable.begin(), who.takeable.end(), quest); };
    std::vector<std::uint32_t> const& unlocks = near.Unlocks(GATE);
    Check(!takeable(gatedBot, GATED) && takeable(gatedBot, GATE) && takeable(openedBot, GATED) &&
              std::find(unlocks.begin(), unlocks.end(), GATED) != unlocks.end(),
          "gap: a quest gated by another's NextQuestId is takeable only after that one is rewarded");
}

// J1 and J2 over generated quest logs and planner states, each planned by PlanGoals on the two hubs
void Decisions(std::uint32_t seed)
{
    std::mt19937 rng(seed + 1);
    Planner::Snapshot const base = Orc();
    Planner::QuestIndex const worlds[2] = {World(false, base), World(true, base)};
    int const STATES = 3000;
    int j1 = 0, j1Orders = 0, j1Breaks = 0, j1Takes = 0, j2 = 0, j2Trips = 0, j2Routes = 0;
    std::string first1, first2;
    for (int n = 0; n < STATES; ++n)
    {
        bool const atHub = rng() % 2;
        Planner::RouteContext context;
        context.quests = &worlds[atHub ? 1 : 0];
        Planner::Snapshot bot = base;
        bot.level = static_cast<std::uint8_t>(9 + rng() % 4);
        bot.race = rng() % 4 == 0 ? 1 : 2;
        bot.cls = rng() % 5 == 0 ? 2 : 1;
        bot.money = rng() % 20000;
        bot.rewardedQuests.clear();
        if (rng() % 5 != 0)
            bot.rewardedQuests.push_back(CLASS_PREV);
        bool const classDone = rng() % 10 == 0;
        if (classDone)
            bot.rewardedQuests.push_back(CLASS_QUEST);
        for (std::uint32_t quest = ORDINARY; quest < ORDINARY + ORDINARY_COUNT + 1; ++quest)
        {
            std::uint32_t const id = quest == ORDINARY + ORDINARY_COUNT ? GATE : quest;
            std::uint32_t const roll = rng() % 4;
            if (roll == 0)
                bot.rewardedQuests.push_back(id);
            else if (roll == 1)
                bot.quests.push_back({id, 0, {}});
        }
        bool const classInLog = !classDone && rng() % 10 == 0;
        if (classInLog)
            bot.quests.push_back({CLASS_QUEST, 0, {}});
        std::sort(bot.rewardedQuests.begin(), bot.rewardedQuests.end());
        bot.sickMs = rng() % 8 == 0 ? 60000 : 0;
        G::Situation situation = GH::Base();
        situation.governed = rng() % 5 != 0;
        if (rng() % 6 == 0)
            situation.knownClassQuestSpells = {71};
        if (rng() % 10 == 0)
            situation.givenUpQuests = {CLASS_QUEST};
        if (rng() % 2)
            situation.spots = {GH::Spot(21, static_cast<float>(40 + rng() % 200), 5.0f)};
        int const goal = static_cast<int>(rng() % 3);  // none, the near route, grinding spot 21
        G::CurrentGoal current;
        if (goal == 1)
            current = {G::GoalKind::Quest, 0, 0.0f, false, false, G::TargetType::Route};
        else if (goal == 2)
        {
            if (situation.spots.empty())
                situation.spots = {GH::Spot(21, 120.0f, 5.0f)};
            current = {G::GoalKind::Grind, 21, 0.0f, false, false, G::TargetType::Default};
        }
        current.valuePerMinute = static_cast<float>(rng() % 600);
        if (goal)
            bot.currentGoal = {static_cast<std::uint32_t>(current.kind), current.target, 1};
        // The near route: by the giver at the hub it takes 1498 where the bot may take it
        Planner::Snapshot const answered = Planner::TakeFixture::Answered(bot, context);
        G::RoutePlan const route =
            HubRoute(bot, atHub && std::binary_search(answered.takeable.begin(), answered.takeable.end(), CLASS_QUEST));
        situation.route = &route;
        G::GoalPlan const plan = G::PlanGoals(answered, context, situation);
        std::string const state = "state " + std::to_string(n) + " (class " + std::to_string(bot.cls) + ", race " +
                                  std::to_string(bot.race) + ", level " + std::to_string(bot.level) +
                                  (atHub ? ", giver at the hub" : ", giver far") + ", goal " + std::to_string(goal) +
                                  ")";

        if (goal)
        {
            // J1 (QU37): a class trip never breaks an order under way; with none under way a moment may take it
            G::ReplanInput in = AtMoment(current, plan);
            in.orderRuns = rng() % 2 == 0;
            if (in.orderRuns || rng() % 3 == 0)
                in.delta.checkpoint = false;  // an order under way meets situation moments only; else no moment
            in.delta.situation = in.orderRuns || rng() % 4 == 0;
            G::Replan const with = G::ReplanDecision(in);
            bool const classTaken =
                with.verdict != G::ReplanVerdict::Stay && with.chosen && G::TierOf(*with.chosen) == G::Tier::ClassQuest;
            ++j1;
            j1Orders += in.orderRuns ? 1 : 0;
            if (in.orderRuns && classTaken)
            {
                ++j1Breaks;
                if (first1.empty())
                    first1 = state + ": under an order " + Verdict(with) + "; " + Ranked(plan);
            }
            j1Takes += !in.orderRuns && classTaken ? 1 : 0;
            continue;
        }

        // J2: a governed bot without the spells, with 1498 takeable and doable, not sick, at full health, no goal
        bool const prev = std::binary_search(bot.rewardedQuests.begin(), bot.rewardedQuests.end(), CLASS_PREV);
        bool const takeable = situation.governed && bot.cls == 1 && bot.race == 2 && bot.level >= 10 && prev &&
                              !classDone && !classInLog && situation.knownClassQuestSpells.empty() &&
                              situation.givenUpQuests.empty();
        if (!takeable || bot.sickMs)
            continue;
        ++j2;
        bool const bonus = !plan.classBonus.empty() && plan.classBonus.front().first == CLASS_QUEST;
        bool const trip = TopClassTrip(plan.ranked);
        bool const taking = TopRouteTaking(plan, CLASS_QUEST);
        j2Trips += trip ? 1 : 0;
        j2Routes += taking ? 1 : 0;
        if (!(bonus && (trip || taking)) && first2.empty())
            first2 = state + ": " + Ranked(plan);
    }
    std::printf(
        "info: invariant J1/J2 seed %u, %d states: J1 %d with a running goal (%d under an order, %d take the class "
        "quest at a moment), J2 %d (%d lone trips, %d routes)\n",
        seed + 1, STATES, j1, j1Orders, j1Takes, j2, j2Trips, j2Routes);
    Check(j1Orders > 0 && j1Takes > 0 && !j1Breaks,
          "J1: a class trip never breaks an order under way and is taken at a moment without one (" +
              std::to_string(j1Breaks) + " of " + std::to_string(j1Orders) + " orders broken)" +
              (first1.empty() ? std::string() : ": first counterexample " + first1));
    Check(first2.empty() && j2 > 0 && j2Trips > 0 && j2Routes > 0,
          "J2: a governed bot with a takeable class quest picks it or a near route that takes it" +
              (first2.empty() ? std::string() : ": first counterexample " + first2));
}

// ---- Planner 6 PZ1a: the class rank belongs to the next place of the chain, until the hand-in ----
constexpr std::uint32_t STEP_A = 1504, STEP_B = 1513;   // two class quests of an orc warlock, of two spells
constexpr std::uint32_t TOME_STEP = 1642, TOME = 1788;  // the paladin's tome: an item starts its first step
constexpr float STEP_SPACING = 400.0f;                  // yards between two places: no two fields or camps join
constexpr float SAME_PLACE = 20.0f;

struct StepWorld
{
    std::uint32_t quest{0};
    std::optional<Planner::Place> giver;
    std::optional<Planner::Place> ender;
    std::array<std::vector<Planner::Place>, 2> fields;  // per kill objective; empty: no known place
    std::vector<std::int32_t> prev{};
};

Planner::QuestIndex StepIndex(std::vector<StepWorld> const& steps, Planner::Snapshot const& bot)
{
    Planner::QuestGather gather;
    std::uint32_t entry = 96001;
    auto const stand = [&](Planner::Place const& at, std::uint32_t quest, bool ender)
    {
        gather.places.push_back({at.map, at.x, at.y, at.z, entry, false, bot.zone, bot.area, Planner::NO_CAMP});
        gather.relations.push_back({quest, entry, false, ender});
        ++entry;
    };
    for (StepWorld const& step : steps)
    {
        Planner::QuestRecord quest;
        quest.id = step.quest;
        quest.level = bot.level;
        quest.minLevel = 10;
        quest.xpBase = 1000;
        quest.prevAny = step.prev;
        for (std::size_t i = 0; i < step.fields.size(); ++i)
        {
            quest.objectives.push_back({Planner::ObjectiveKind::Kill, entry, 6u, static_cast<std::int32_t>(i), {}});
            for (Planner::Place const& field : step.fields[i])
                for (float const offset : {-8.0f, 0.0f, 8.0f})
                    gather.targets.push_back({entry, false, field.map, field.x + offset, field.y + offset, field.z});
            ++entry;
        }
        gather.quests.push_back(std::move(quest));
        if (step.giver)
            stand(*step.giver, step.quest, false);
        if (step.ender)
            stand(*step.ender, step.quest, true);
    }
    Planner::QuestIndex joined = Planner::ClassQuests::Joined(Planner::QuestIndex::Build(std::move(gather)));
    joined.classRows = Restored(std::move(joined.classRows));
    return joined;
}

Planner::Snapshot Warlock()
{
    Planner::Snapshot bot = GH::Bot(30, 5000);
    bot.race = ORC;
    bot.cls = WARLOCK;
    bot.team = 1;
    return bot;
}

Planner::QuestSlot Slot(std::uint32_t quest, bool complete, bool firstDone = false)
{
    Planner::QuestSlot slot{quest, complete ? Planner::QuestPlan::SLOT_COMPLETE : 0u, {}};
    if (complete || firstDone)
        slot.counters[0] = 6;
    if (complete)
        slot.counters[1] = 6;
    return slot;
}

bool Near(Planner::Place const& a, Planner::Place const& b)
{
    return a.map == b.map && std::hypot(a.x - b.x, a.y - b.y) <= SAME_PLACE;
}

// The class trip to a place (the reason carries a suffix on another map)
G::Option const* TripTo(G::Ranked const& ranked, Planner::Place const& place)
{
    for (G::Option const& option : ranked.options)
        if (option.reason.rfind(REASON_WORD, 0) == 0 && Near(option.place, place))
            return &option;
    return nullptr;
}

std::size_t Trips(G::Ranked const& ranked)
{
    return static_cast<std::size_t>(std::count_if(ranked.options.begin(), ranked.options.end(),
                                                  [](G::Option const& option)
                                                  { return option.reason.rfind(REASON_WORD, 0) == 0; }));
}

bool Ranks(G::Option const* option) { return option && G::TierOf(*option) == G::Tier::ClassQuest; }

bool Fails(G::GoalPlan const& plan, std::uint32_t quest)
{
    return std::any_of(plan.classFailed.begin(), plan.classFailed.end(),
                       [quest](Due const& due) { return due.quest == quest; });
}

bool Bonus(G::GoalPlan const& plan, std::uint32_t quest)
{
    return std::any_of(plan.classBonus.begin(), plan.classBonus.end(),
                       [quest](auto const& bonus) { return bonus.first == quest; });
}

G::RoutePlan StepRoute(Planner::Snapshot const& bot, std::optional<Planner::QuestOrderNeed> need = std::nullopt)
{
    G::RoutePlan route = GH::NearRoute(bot, GH::Base(), 2500.0f, 0.0f, 20.0f);
    if (need)
        route.orders.front().expected.push_back(*need);
    return route;
}

G::GoalPlan PlanOf(Planner::Snapshot const& bot, Planner::RouteContext const& context, G::RoutePlan const& route,
                   G::Situation situation = GovernedAt())
{
    return G::PlanGoals(Planner::TakeFixture::Answered(bot, context), context, OnRoute(std::move(situation), route));
}

void HeldSteps()
{
    Planner::Snapshot const free = Warlock();
    Planner::Place const at = free.position;
    auto const away = [&at](float yards, std::uint32_t map = 0)
    { return Planner::Place{at.map + map, at.x + yards, at.y, at.z}; };
    auto const holding = [&free](std::vector<Planner::QuestSlot> slots)
    {
        Planner::Snapshot bot = free;
        bot.quests = std::move(slots);
        return bot;
    };
    auto const contextOf = [](Planner::QuestIndex const& index)
    {
        Planner::RouteContext context;
        context.quests = &index;
        return context;
    };
    G::RoutePlan const plain = StepRoute(free);
    StepWorld const step{STEP_A, away(30.0f), away(-2400.0f), {{{away(1600.0f), away(3200.0f)}, {away(2400.0f)}}}, {}};
    Planner::QuestIndex const one = StepIndex({step}, free);
    Planner::RouteContext const context = contextOf(one);

    G::GoalPlan const far = PlanOf(holding({Slot(STEP_A, false)}), context, plain);
    Check(
        Ranks(TripTo(far.ranked, away(1600.0f))) && Trips(far.ranked) == 1 &&
            TripTo(far.ranked, away(1600.0f)) == GH::Top(far.ranked),
        "held step: its trip goes to the nearest open field, not to the giver, first in the class rank " + Ranked(far));
    G::GoalPlan const second = PlanOf(holding({Slot(STEP_A, false, true)}), context, plain);
    Check(Ranks(TripTo(second.ranked, away(2400.0f))) && Trips(second.ranked) == 1,
          "held step: with the first objective done the trip goes to the second's field " + Ranked(second));
    // A use that waits for its item (QuestObjective::needs) is no place yet: the trip goes to the item's
    Planner::QuestIndex fetched = one;
    for (Planner::QuestRecord& record : fetched.quests)
        if (record.id == STEP_A)
            record.objectives[0].needs = record.objectives[1].poiIndex;
    G::GoalPlan const unfetched = PlanOf(holding({Slot(STEP_A, false)}), contextOf(fetched), plain);
    Check(Ranks(TripTo(unfetched.ranked, away(2400.0f))) && Trips(unfetched.ranked) == 1,
          "held step: a use that waits for its item is passed over for the item's field " + Ranked(unfetched));
    G::GoalPlan const ready = PlanOf(holding({Slot(STEP_A, true)}), context, plain);
    Check(Ranks(TripTo(ready.ranked, away(-2400.0f))) && Trips(ready.ranked) == 1,
          "held step: a complete step's trip goes to its far hand-in " + Ranked(ready));

    // The near route carries the rank when one of its orders works the step or hands it in
    for (std::uint32_t const objective : {0u, Planner::ORDER_HAND_IN})
    {
        Planner::Snapshot const bot = holding({Slot(STEP_A, objective == Planner::ORDER_HAND_IN)});
        G::GoalPlan const carried = PlanOf(bot, context, StepRoute(bot, Planner::QuestOrderNeed{STEP_A, objective, 1}));
        G::Option const* const route = RouteOption(carried.ranked);
        Check(Ranks(route) && route == GH::Top(carried.ranked) && Trips(carried.ranked) == 0,
              std::string("held step: a near route with its ") + (objective ? "hand-in" : "field") +
                  " carries the class rank, no trip beside it " + Ranked(carried));
    }
    G::GoalPlan const foreign =
        PlanOf(holding({Slot(STEP_A, false)}), context, StepRoute(free, Planner::QuestOrderNeed{ORDINARY, 0, 1}));
    Check(RouteOption(foreign.ranked) && RouteOption(foreign.ranked)->bonus == 0.0f && Trips(foreign.ranked) == 1,
          "held step: a near route that works another quest carries nothing " + Ranked(foreign));

    // Two held steps, one place each; in one field each keeps its own goal
    StepWorld const other{STEP_B, away(60.0f), away(-800.0f), {{{away(1200.0f)}, {away(1200.0f)}}}, {}};
    Planner::QuestIndex const two = StepIndex({step, other}, free);
    G::GoalPlan const both = PlanOf(holding({Slot(STEP_A, false), Slot(STEP_B, false)}), contextOf(two), plain);
    Check(Ranks(TripTo(both.ranked, away(1600.0f))) && Ranks(TripTo(both.ranked, away(1200.0f))) &&
              Trips(both.ranked) == 2,
          "held steps: two held steps have a trip each " + Ranked(both));
    StepWorld shared = other;
    shared.fields = {{{away(1600.0f)}, {away(1600.0f)}}};
    Planner::QuestIndex const together = StepIndex({step, shared}, free);
    G::GoalPlan const same = PlanOf(holding({Slot(STEP_A, false), Slot(STEP_B, false)}), contextOf(together), plain);
    Check(Trips(same.ranked) == 2, "held steps: two steps at one field are two goals " + Ranked(same));

    // Another continent, priced by its way; and no way at all
    StepWorld const abroad{STEP_A, away(30.0f), away(-2400.0f), {{{away(800.0f, 1)}, {away(800.0f, 1)}}}, {}};
    Planner::QuestIndex const overSea = StepIndex({abroad}, free);
    Planner::RouteContext ship = contextOf(overSea);
    ship.travel = [](Planner::Place const& from, Planner::Place const& to)
    { return from.map == to.map ? std::hypot(from.x - to.x, from.y - to.y) / 7.0f : 1200.0f; };
    G::GoalPlan const sails = PlanOf(holding({Slot(STEP_A, false)}), ship, plain);
    Check(Ranks(TripTo(sails.ranked, away(800.0f, 1))) && Trips(sails.ranked) == 1,
          "held step: a field on the other continent has its trip " + Ranked(sails));
    Planner::RouteContext noShip = ship;
    noShip.travel = [](Planner::Place const& from, Planner::Place const& to)
    { return from.map == to.map ? 10.0f : Planner::TRAVEL_NO_ROUTE; };
    G::GoalPlan const stranded = PlanOf(holding({Slot(STEP_A, false)}), noShip, plain);
    G::GoalPlan const landed = PlanOf(holding({Slot(STEP_A, true)}), noShip, plain);
    Check(Fails(stranded, STEP_A) && Trips(stranded.ranked) == 0 && !Fails(landed, STEP_A) &&
              Ranks(TripTo(landed.ranked, away(-2400.0f))),
          "held step: no way asks for the next place: failed with its field out of reach, though its giver is near; "
          "complete, its hand-in within reach is no failure " +
              Ranked(landed));

    // Missing data is no grant: no known place answers Unknown
    StepWorld const blank{STEP_A, away(30.0f), away(-2400.0f), {}, {}};
    Planner::QuestIndex const placeless = StepIndex({blank}, free);
    StepWorld const half{STEP_A, away(30.0f), away(-2400.0f), {{{away(800.0f, 1)}, {}}}, {}};
    Planner::QuestIndex const halfKnown = StepIndex({half}, free);
    Planner::RouteContext noWay = noShip;
    noWay.quests = &halfKnown;
    G::GoalPlan const open = PlanOf(holding({Slot(STEP_A, false)}), noWay, plain);
    Check(!Fails(open, STEP_A) && Trips(open.ranked) == 0,
          "held step: one open objective out of reach beside one without a known place is no failure " + Ranked(open));
    G::GoalPlan const unknown = PlanOf(holding({Slot(STEP_A, false)}), contextOf(placeless), plain);
    Check(!Fails(unknown, STEP_A) && !Bonus(unknown, STEP_A) && Trips(unknown.ranked) == 0,
          "held step: open objectives without a known place are no failure (nothing is granted) and no trip " +
              Ranked(unknown));
    Planner::Snapshot paladin = free;
    paladin.race = HUMAN;
    paladin.cls = PALADIN;
    paladin.team = 0;
    StepWorld const tomeStep{TOME_STEP, std::nullopt, away(900.0f), {{{away(500.0f)}, {}}}, {}};
    StepWorld const tome{TOME, away(1300.0f), away(1300.0f), {}, {static_cast<std::int32_t>(TOME_STEP)}};
    Planner::QuestIndex const tomes = StepIndex({tomeStep, tome}, paladin);
    G::GoalPlan const login = PlanOf(paladin, contextOf(tomes), plain);
    Row const* const row = Find(tomes.classRows, TOME);
    Check(row && row->inIndex && login.classFailed.empty() && login.classBonus.empty() && Trips(login.ranked) == 0,
          "item-started step: a paladin whose tome's first step only an item starts fails nothing at login (no grant "
          "of 1788)");
    paladin.quests = {Slot(TOME_STEP, true)};
    G::GoalPlan const read = PlanOf(paladin, contextOf(tomes), plain);
    Check(Ranks(TripTo(read.ranked, away(900.0f))),
          "item-started step: once held it goes on like any step " + Ranked(read));

    // A step the route gives no stop for has no trip either: the bot would stand at its field without an order
    G::Situation aside = GovernedAt();
    aside.setAsideQuests = {STEP_A};
    G::Situation waits = GovernedAt();
    waits.awayQuests = {STEP_A};
    G::GoalPlan const put = PlanOf(holding({Slot(STEP_A, false)}), context, plain, aside);
    G::GoalPlan const held = PlanOf(holding({Slot(STEP_A, true)}), context, plain, waits);
    Check(Trips(put.ranked) == 0 && Trips(held.ranked) == 0 && !Fails(put, STEP_A) && !Fails(held, STEP_A),
          "held step: set aside, or waiting for its hand-in's respawn, it has no trip and fails nothing");
    // Consolidation-4 CN24e2: so does a step whose giver is gone, until its respawn
    G::GoalPlan const offered = PlanOf(free, context, plain);
    G::GoalPlan const gone = PlanOf(free, context, plain, waits);
    Check(Trips(offered.ranked) == 1 && Trips(gone.ranked) == 0 && !Fails(gone, STEP_A),
          "next step: while its giver is gone it has no trip and fails nothing (mutant: awayQuests not asked) " +
              Ranked(offered) + " / " + Ranked(gone));
}

// The invariant (PZ.1) over generated worlds, logs, ways and near routes: a governed bot whose doable class step has a
// way to its next place (the giver not taken, the nearest open field held, the hand-in complete) has an option of the
// class rank for it: the near route when an order serves the step, else a trip to that place. The step fails only when
// every next place is known and out of reach
void NextPlaces(std::uint32_t seed)
{
    std::mt19937 rng(seed + 2);
    int const WORLDS = 150, STATES = 40;
    int heldTrips = 0, freeTrips = 0, carried = 0, fails = 0, unknowns = 0;
    std::string first;
    for (int w = 0; w < WORLDS; ++w)
    {
        Planner::Snapshot const base = Warlock();
        int slot = 1;
        auto const place = [&]
        {
            float const side = rng() % 2 ? 1.0f : -1.0f;
            return Planner::Place{base.position.map + (rng() % 4 == 0 ? 1u : 0u),
                                  base.position.x + side * STEP_SPACING * static_cast<float>(slot++), base.position.y,
                                  base.position.z};
        };
        std::vector<StepWorld> steps;
        for (std::uint32_t const quest : {STEP_A, STEP_B})
        {
            StepWorld step;
            step.quest = quest;
            if (rng() % 8)
                step.giver = place();
            if (rng() % 8)
                step.ender = place();
            for (std::uint32_t n = rng() % 3; n; --n)
                step.fields[0].push_back(place());
            if (rng() % 2)
                step.fields[1].push_back(place());
            steps.push_back(std::move(step));
        }
        Planner::QuestIndex const index = StepIndex(steps, base);
        for (int n = 0; n < STATES; ++n)
        {
            std::uint32_t const ways = rng();
            Planner::RouteContext context;
            context.quests = &index;
            context.travel = [ways](Planner::Place const& from, Planner::Place const& to)
            {
                std::uint32_t const cell = static_cast<std::uint32_t>(std::lround(to.x / STEP_SPACING) + 1000);
                std::uint32_t const roll = (cell * 2654435761u ^ ways) % 100;
                if (roll < 20)
                    return Planner::TRAVEL_NO_ROUTE;
                if (roll < 28)
                    return Planner::TRAVEL_CAPPED;
                return std::fabs(from.x - to.x) / 7.0f + (from.map == to.map ? 0.0f : 900.0f);
            };
            Planner::Snapshot bot = base;
            std::array<std::vector<Planner::Place>, 2> next;
            std::array<bool, 2> missing{};  // a next place is not known
            std::array<int, 2> stage{};     // 0 not taken, 1 open, 2 open with the first objective done, 3 complete
            for (std::size_t i = 0; i < steps.size(); ++i)
            {
                stage[i] = static_cast<int>(rng() % 4);
                if (stage[i])
                    bot.quests.push_back(Slot(steps[i].quest, stage[i] == 3, stage[i] == 2));
                std::optional<Planner::Place> const& one = stage[i] ? steps[i].ender : steps[i].giver;
                if (stage[i] == 0 || stage[i] == 3)
                {
                    if (one)
                        next[i] = {*one};
                    missing[i] = !one;
                    continue;
                }
                if (stage[i] == 1)
                    next[i] = steps[i].fields[0];
                next[i].insert(next[i].end(), steps[i].fields[1].begin(), steps[i].fields[1].end());
                missing[i] = (stage[i] == 1 && steps[i].fields[0].empty()) || steps[i].fields[1].empty();
            }
            std::size_t const served = rng() % 2;
            bool const serves = rng() % 3 == 0;
            Planner::QuestOrderNeed need{steps[served].quest, Planner::ORDER_TAKE, 1};
            if (stage[served])
                need.objective = stage[served] == 3 ? Planner::ORDER_HAND_IN : stage[served] - 1;
            G::GoalPlan const plan = PlanOf(bot, context, serves ? StepRoute(bot, need) : StepRoute(bot));
            for (std::size_t i = 0; i < steps.size(); ++i)
            {
                Planner::Place const* best = nullptr;
                float bestSeconds = 0.0f;
                bool cut = missing[i];
                for (Planner::Place const& at : next[i])
                {
                    float const seconds = context.travel(bot.position, at);
                    cut = cut || seconds == Planner::TRAVEL_CAPPED;
                    if (seconds >= 0.0f && (!best || seconds < bestSeconds))
                    {
                        best = &at;
                        bestSeconds = seconds;
                    }
                }
                bool ok;
                if (best && serves && served == i)
                {
                    ok = Ranks(RouteOption(plan.ranked)) && !TripTo(plan.ranked, *best);
                    ++carried;
                }
                else if (best)
                {
                    ok = Ranks(TripTo(plan.ranked, *best));
                    ++(stage[i] ? heldTrips : freeTrips);
                }
                else
                {
                    ok = std::none_of(next[i].begin(), next[i].end(),
                                      [&plan](Planner::Place const& at) { return TripTo(plan.ranked, at); });
                    ++(cut ? unknowns : fails);
                }
                ok = ok && Bonus(plan, steps[i].quest) == (best != nullptr) &&
                     Fails(plan, steps[i].quest) == (!best && !cut);
                if (!ok && first.empty())
                    first = "world " + std::to_string(w) + " state " + std::to_string(n) + " quest " +
                            std::to_string(steps[i].quest) + " stage " + std::to_string(stage[i]) +
                            (best  ? ", a way"
                             : cut ? ", unknown"
                                   : ", no way") +
                            (serves && served == i ? ", served by the route" : "") + ": " + Ranked(plan);
            }
        }
    }
    std::printf(
        "info: invariant PZ1a seed %u: %d trips of held steps, %d to givers, %d carried by the route, %d "
        "failed, %d unknown\n",
        seed + 2, heldTrips, freeTrips, carried, fails, unknowns);
    Check(first.empty() && heldTrips > 0 && freeTrips > 0 && carried > 0 && fails > 0 && unknowns > 0,
          "PZ1a: a doable class step with a way to its next place has an option of the class rank, and fails only when "
          "every next place is known and out of reach (mutants: no trip for a held step; the giver's place for a held "
          "step; takes() without the field; missing data as no way)" +
              (first.empty() ? std::string() : ": first counterexample " + first));
}
}  // namespace

// PQ12: the quests' reward items as the world DB gives them, categories standing for TotemCategory (33506 is a relic
// that serves every element here)
struct HandFacts
{
    std::vector<std::uint32_t> rewarded{};
    std::vector<std::uint32_t> held{};  // bags, bank and relic
    std::vector<std::uint32_t> mailed{};
    bool Rewarded(std::uint32_t quest) const
    {
        return std::find(rewarded.begin(), rewarded.end(), quest) != rewarded.end();
    }
    static std::vector<std::uint32_t> Rewards(std::uint32_t quest)
    {
        static std::map<std::uint32_t, std::vector<std::uint32_t>> const rewards = {
            {96, {5177}},   {1518, {5175}}, {1521, {5175}}, {1527, {5176}}, {1531, {5178}}, {1532, {5178}},
            {9451, {5175}}, {9509, {5177}}, {9554, {5178}}, {9555, {5176}}, {1498, {6783}}};
        auto const it = rewards.find(quest);
        return it != rewards.end() ? it->second : std::vector<std::uint32_t>{0};
    }
    static std::uint32_t Category(std::uint32_t item) { return item >= 5175 && item <= 5178 ? item - 5173 : 0; }
    static bool Serves(std::uint32_t item, std::uint32_t category)
    {
        return item == 33506 || Category(item) == category;
    }
    bool HoldsFitting(std::uint32_t category) const
    {
        auto const serves = [category](std::uint32_t item) { return Serves(item, category); };
        return std::any_of(held.begin(), held.end(), serves) || std::any_of(mailed.begin(), mailed.end(), serves);
    }
};

std::string OwedList(HandFacts const& facts)
{
    std::string out;
    for (OwedTool const& owed : OwedTools(facts))
        out += " " + std::to_string(owed.item) + "<-" + std::to_string(owed.quest);
    return out.empty() ? " none" : out;
}

void Tools()
{
    Check(OwedList({{1518, 1527, 96}}) == " 5177<-96 5175<-1518 5176<-1527",
          "tool: a rewarded quest without its item is given it:" + OwedList({{1518, 1527, 96}}));
    Check(OwedList({{1531}}) == " 5178<-1531", "tool: a quest that teaches nothing gives its item too");
    Check(OwedList({{1527}, {5176}}) == " none", "tool: a bot that holds the totem gets none");
    Check(OwedList({{1518, 1527, 96, 1531}, {33506}}) == " none", "tool: a held relic serves");
    Check(OwedList({{1527}, {}, {5176}}) == " none", "tool: an item still in the mail counts");
    Check(OwedList({{1527}, {5177}}) == " 5176<-1527", "tool: another element's totem does not count");
    Check(OwedList({}) == " none" && OwedList({{1517}}) == " none", "tool: a quest not rewarded gives none");
    Check(OwedList({{1498}}) == " none", "tool: a reward without a totem category is not given");
    Check(OwedList({{1527, 9555}}) == " 5176<-1527", "tool: two quests with one item give it once");
}

namespace
{
// questing-4 QU5: lab7's rows as the database gives them (D() restores the matrix's causes; these keep them) and
// narrowed to the versions' homes
Planner::QuestIndex const& Unnarrowed()
{
    static Planner::QuestIndex const index =
        DumpIndex(LoadDump("tests/class-quest-index-dump.tsv"), "");  // no zones: no home
    return index;
}

Planner::QuestIndex const& Homed()
{
    static Planner::QuestIndex const index =
        DumpIndex(LoadDump("tests/class-quest-index-dump.tsv"), "tests/class-quest-giver-zones.tsv");
    return index;
}

bool FitsH(std::uint32_t quest, std::uint32_t cls, std::uint32_t race)
{
    Row const* row = Find(Homed().classRows, quest);
    return row && Fits(*row, Bot(cls, race, 80));
}

std::string ZoneName(std::uint32_t zone)
{
    static std::map<std::uint32_t, char const*> const names = {
        {12, "Elwynn Forest"}, {1519, "Stormwind"},     {1, "Dun Morogh"},    {1537, "Ironforge"}, {141, "Teldrassil"},
        {1657, "Darnassus"},   {3524, "Azuremyst"},     {3557, "the Exodar"}, {14, "Durotar"},     {1637, "Orgrimmar"},
        {215, "Mulgore"},      {1638, "Thunder Bluff"}, {85, "Tirisfal"},     {1497, "Undercity"}, {3430, "Eversong"},
        {3487, "Silvermoon"},  {17, "the Barrens"},     {4, "Blasted Lands"}, {361, "Felwood"},    {16, "Azshara"},
        {4298, "Ebon Hold"}};
    auto const it = names.find(zone);
    return it != names.end() ? it->second : "zone " + std::to_string(zone);
}

// The zones of a class quest's first steps' givers
std::string StartZones(std::uint32_t quest)
{
    Planner::QuestIndex const& index = Homed();
    Rows const& rows = index.classRows;
    Row const* row = Find(rows, quest);
    std::set<std::string> zones;
    if (row)
    {
        std::vector<std::uint32_t> const chain = ChainQuests(rows, *row);
        for (std::uint32_t const step : chain)
        {
            Planner::QuestRecord const* record = index.Find(step);
            Row const* stepRow = Find(rows, step);
            bool const first =
                stepRow && std::none_of(stepRow->prev.begin(), stepRow->prev.end(), [&chain](std::uint32_t prev)
                                        { return std::find(chain.begin(), chain.end(), prev) != chain.end(); });
            for (std::uint32_t const giver : first&& record ? record->givers : std::vector<std::uint32_t>{})
                zones.insert(ZoneName(index.places[giver].zoneId));
        }
    }
    std::string out;
    for (std::string const& zone : zones)
        out += (out.empty() ? "" : "/") + zone;
    return out.empty() ? "no giver" : out;
}

// PQ12: earth and air are due and doable like fire and water, and each home race keeps one version of them
void Totems()
{
    constexpr std::uint32_t SHAMAN = 7, TAUREN = 6, TROLL = 8, DRAENEI = 11;
    Rows const& rows = Homed().classRows;
    BotFacts created = Bot(SHAMAN, ORC, 30);
    created.governed = false;
    std::vector<Due> const due = DueQuests(rows, created, When::Creation, noTrainer, anyRoute);
    std::set<std::pair<std::uint32_t, std::uint32_t>> got;  // spell, quest (one version per spell)
    for (Due const& one : due)
        got.emplace(one.spell, one.quest);
    bool const orc = due.size() == 4 && got.count({0, 1531}) && got.count({8071, 1518}) &&
                     std::any_of(due.begin(), due.end(), [](Due const& one) { return one.spell == 3599; }) &&
                     std::any_of(due.begin(), due.end(), [](Due const& one) { return one.spell == 5394; });
    Check(orc, "PQ12: an orc of level 30 at creation is due earth, fire, water and air:" + DueList(due));
    bool earth = false, air = false;
    for (SpellCall const& call : Calls(rows, Bot(SHAMAN, ORC, 30), noTrainer, anyRoute))
    {
        earth = earth || (call.spell == 8071 && call.doable && !call.Due());
        air = air || (call.spell == 0 && call.doable && !call.Due());
    }
    Check(earth && air, "PQ12: a kept bot has earth and air as doable, not due");
    Check(FitsH(1531, SHAMAN, ORC) && FitsH(1531, SHAMAN, TROLL) && !FitsH(1531, SHAMAN, TAUREN) &&
              FitsH(1532, SHAMAN, TAUREN) && !FitsH(1532, SHAMAN, ORC) && !FitsH(1532, SHAMAN, TROLL) &&
              FitsH(9554, SHAMAN, DRAENEI) && !FitsH(9554, SHAMAN, ORC) && !FitsH(1531, SHAMAN, DRAENEI),
          "PQ12: orc and troll keep 1531, tauren 1532, draenei 9554");
}

void Homes()
{
    constexpr std::uint32_t GNOME = 7, TROLL = 8, BLOOD_ELF = 10, DRAENEI = 11;
    Check(FitsH(1665, WARRIOR, HUMAN) && FitsH(1638, WARRIOR, HUMAN) && !FitsH(9582, WARRIOR, HUMAN) &&
              !FitsH(10350, WARRIOR, HUMAN) && !FitsH(1683, WARRIOR, HUMAN) && !FitsH(1678, WARRIOR, HUMAN),
          "QU5: a human warrior keeps Stormwind's Defensive Stance chain (1638 > 1665), never 9582 or another home's");
    Check(FitsH(9582, WARRIOR, DRAENEI) && FitsH(10350, WARRIOR, DRAENEI) && !FitsH(1665, WARRIOR, DRAENEI) &&
              !FitsH(1638, WARRIOR, DRAENEI) && !FitsH(1683, WARRIOR, DRAENEI),
          "QU5: a draenei warrior keeps Azuremyst's (9582, 10350), not Stormwind's or Teldrassil's");
    Check(!FitsH(1498, WARRIOR, UNDEAD) && !FitsH(1505, WARRIOR, UNDEAD) && FitsH(1819, WARRIOR, UNDEAD) &&
              FitsH(1498, WARRIOR, TAUREN) && FitsH(1498, WARRIOR, ORC) && FitsH(1498, WARRIOR, TROLL) &&
              !FitsH(1819, WARRIOR, ORC),
          "QU5: 1498 (its start 1505 in Durotar, Mulgore, Orgrimmar) loses the undead, who keep Tirisfal's 1819");
    Check(FitsH(1795, WARLOCK, ORC) && FitsH(1805, WARLOCK, ORC) && FitsH(1801, WARLOCK, ORC) &&
              FitsH(1795, WARLOCK, HUMAN) && FitsH(1804, WARLOCK, GNOME) && FitsH(1719, WARRIOR, TAUREN) &&
              FitsH(1719, WARRIOR, DRAENEI),
          "QU5: a single version keeps every race it had (1795, its Alliance start at Stormwind and Ironforge; 1719)");
    Check(FitsH(1474, WARLOCK, BLOOD_ELF) && FitsH(1472, WARLOCK, BLOOD_ELF) && !FitsH(1513, WARLOCK, BLOOD_ELF) &&
              !FitsH(1507, WARLOCK, BLOOD_ELF) && FitsH(1513, WARLOCK, ORC) && !FitsH(1474, WARLOCK, ORC) &&
              FitsH(1474, WARLOCK, UNDEAD) && !FitsH(1513, WARLOCK, UNDEAD),
          "QU5: a race without a version at its home takes the nearest: a blood elf warlock Undercity's 1474, an orb "
          "away, not Orgrimmar's 1513");
    int narrowed = 0;
    bool none0 = true;
    for (Planner::QuestRecord const& record : Homed().quests)
    {
        Planner::QuestRecord const* before = Unnarrowed().Find(record.id);
        if (before && before->raceMask != record.raceMask)
        {
            ++narrowed;
            none0 = none0 && record.raceMask != 0;
        }
    }
    Check(narrowed > 0 && none0,
          "QU5: no narrowed record ends with mask 0 (any race): " + std::to_string(narrowed) + " records narrowed");
    // The take set (FillTakeable) and the accept (OfferOf) read one test of the record: the narrowed mask, not the
    // database's, which still lets a dwarf take Stormwind's 1638 or a human Azuremyst's 9582
    auto const takes = [](std::uint32_t quest, std::uint32_t race)
    {
        Planner::QuestRecord const* record = Homed().Find(quest);
        return record && record->AllowsRaces(1u << (race - 1));
    };
    Planner::QuestRecord const* dbMask = Unnarrowed().Find(1638);
    Check(dbMask && dbMask->AllowsRaces(1u << (DWARF - 1)) && !takes(1638, DWARF) && takes(1638, HUMAN) &&
              !takes(9582, HUMAN) && !takes(9582, DWARF) && takes(9582, DRAENEI) && !takes(1498, UNDEAD) &&
              takes(1498, TROLL) && !takes(1513, BLOOD_ELF) && takes(1474, BLOOD_ELF) && takes(1795, HUMAN) &&
              takes(1795, ORC),
          "QU5: the take test reads the narrowed mask (1638 not for a dwarf, 9582 only for a draenei, 1498 not for "
          "the undead); a single version stays open (1795)");

    // Every race and class the game has: per spell, the class quests a bot may take before and after, the doable ones
    // (the table's own causes: a matrix-failed one is automatic) and where the version's chain starts
    static char const* const RACE_NAMES[] = {"",       "human", "orc",   "dwarf", "night elf", "undead",
                                             "tauren", "gnome", "troll", "",      "blood elf", "draenei"};
    static char const* const CLASS_NAMES[] = {"",       "warrior",      "paladin", "hunter", "rogue",
                                              "priest", "death knight", "shaman",  "mage",   "warlock",
                                              "",       "druid"};
    static std::map<std::uint32_t, std::vector<std::uint32_t>> const classes = {
        {1, {1, 2, 4, 5, 6, 8, 9}},  {2, {1, 3, 4, 6, 7, 9}},    {3, {1, 2, 3, 4, 5, 6}}, {4, {1, 3, 4, 5, 6, 11}},
        {5, {1, 4, 5, 6, 8, 9}},     {6, {1, 3, 7, 6, 11}},      {7, {1, 4, 6, 8, 9}},    {8, {1, 3, 4, 5, 6, 7, 8}},
        {10, {2, 3, 4, 5, 6, 8, 9}}, {11, {1, 2, 3, 5, 6, 7, 8}}};
    int pairs = 0, changed = 0;
    std::string lostDoable;
    for (auto const& [race, classList] : classes)
        for (std::uint32_t const cls : classList)
        {
            ++pairs;
            BotFacts const bot = Bot(cls, race, 80);
            std::map<std::uint32_t, std::pair<std::string, std::string>> spells;  // spell: before, after
            std::map<std::uint32_t, std::pair<bool, bool>> doable;
            std::map<std::uint32_t, std::pair<std::set<std::uint32_t>, std::set<std::uint32_t>>> ids;
            for (int after = 0; after < 2; ++after)
            {
                Rows const& rows = (after ? Homed() : Unnarrowed()).classRows;
                for (Row const& row : rows)
                {
                    if (!IsClassQuest(row) || !Fits(row, bot))
                        continue;
                    bool const can = StateFor(row, WalkChain(rows, row, bot), bot, noTrainer) == State::Doable;
                    std::string& list = after ? spells[row.own->learns].second : spells[row.own->learns].first;
                    list += (list.empty() ? "" : ", ") + std::to_string(row.quest()) + (can ? " doable" : "") +
                            (after ? " (" + StartZones(row.quest()) + ")" : "");
                    (after ? ids[row.own->learns].second : ids[row.own->learns].first).insert(row.quest());
                    bool& flag = after ? doable[row.own->learns].second : doable[row.own->learns].first;
                    flag = flag || can;
                }
            }
            for (auto const& [spell, lists] : spells)
            {
                bool const same = ids[spell].first == ids[spell].second;
                changed += same ? 0 : 1;
                std::printf("info: home %s %s, spell %u: before %s; after %s%s\n", RACE_NAMES[race], CLASS_NAMES[cls],
                            spell, lists.first.empty() ? "none" : lists.first.c_str(),
                            lists.second.empty() ? "none" : lists.second.c_str(), same ? "" : " [changed]");
                if (doable[spell].first && !doable[spell].second)
                    lostDoable += std::string(lostDoable.empty() ? "" : ", ") + RACE_NAMES[race] + " " +
                                  CLASS_NAMES[cls] + " (spell " + std::to_string(spell) + ")";
            }
        }
    std::printf("info: home table: %d race and class pairs, %d spell rows changed; a doable class quest lost by: %s\n",
                pairs, changed, lostDoable.empty() ? "none" : lostDoable.c_str());
    // QU.2: a foreign version is not taken at all. Undead warriors had Durotar's and Mulgore's 1498, undead and blood
    // elf warlocks Orgrimmar's 1513 (PZ1c); their own (1819 Tirisfal, 1474 Undercity) is matrix-failed, so the first
    // level-up grants the spell
    Check(pairs == 62 && lostDoable ==
                             "undead warrior (spell 71), undead warlock (spell 712), "
                             "blood elf warlock (spell 712)",
          "QU5: every pair that had a doable class quest keeps one, but for those whose own version is automatic: " +
              lostDoable);
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)) : 20261114u;
    Table();
    FinalTable();
    JoinEquality();
    Homes();
    Totems();
    Scenarios();
    NamedCases();
    Tools();
    Planner::QuestIndex const fixture = Fixture();
    Invariant("fixture", fixture.classRows, seed, NoDue, false);
    Invariant("fixture", fixture.classRows, seed, RulesDue, true);
    Invariant("lab7 rows", D(), seed + 7, RulesDue, true);
    Wiring();
    Decisions(seed);
    HeldSteps();
    NextPlaces(seed);
    std::printf("class quest selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
