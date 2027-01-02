/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the take test (questing WQ17a, QuestTakeRules.h; WQ41: the game decides what it allows). A table
// with one case per reason word and the order of the rules, then generated bots, quests and game answers (the seed is
// printed; argv[1] replays it) checked against the invariants: the game's answer decides (Facts::takeable, the core's
// CanTakeQuest on the bot's map thread): a quest May allows is in it, and a quest in it is taken unless one of the
// plan's own rules (rewarded, in the log, given up, listed, repeatable, refused for the side, red, grey, kind,
// elite or group, a breadcrumb to an answered target) leaves it; the plan's own rules hold whatever the answer; the
// same input gives the same answer. A quest that needs a skill the bot lacks is
// not in the answer, and the plan holds no copy of the game's rule: a quest of a higher minimum level, another race or
// class or a missing previous quest is taken when the game answers it. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel tests/quest-take-selftest.cpp
// Questing-3 QT26 (QT.9): a quest's worth (Take::Worth) at the weights the goal model gives (NeedFor, RouteWeightsFor)
// is one for a bot at 0 copper and at 100 gold. Questing-4 QU38 (QU.18): the worth counts quests, its colour's count
// plus an upgrade's quests; its money counts nothing. Strength SG9 (SG.5): an upgrade is the lag the reward item closes
// on its slot (Strength::ClosedLag), one weighted level one quest, doubled while the gear part is behind.

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "GearWorthRules.h"
#include "GoalModel.h"
#include "QuestExecRules.h"
#include "QuestPlanTypes.h"
#include "QuestTakeFixture.h"
#include "QuestTakeRules.h"
#include "StrengthRules.h"

using namespace Planner;
using Take::Reason;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261125;
constexpr std::size_t BOTS = 400;
constexpr std::uint32_t QUESTS = 120;  // ids 1 to QUESTS; breadcrumbs may name QUESTS + 1, which is missing
constexpr std::uint8_t HUMAN = 1;      // Alliance
constexpr std::uint8_t ORC = 2;        // Horde
constexpr std::uint8_t MAGE = 8;
constexpr std::uint32_t PRINTED_FAILURES = 20;
constexpr std::uint32_t QUEST = 100;   // the table's quest
constexpr std::uint32_t TARGET = 200;  // a breadcrumb target the game answers
constexpr std::uint32_t WORTH_CASES = 4000;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    if (static_cast<std::uint32_t>(failed) < PRINTED_FAILURES)
        std::printf("FAIL %s\n", what.c_str());
    ++failed;
}

std::string Answer(std::optional<Reason> why) { return why ? Take::Word(*why) : "yes"; }

// The bot's lists, owned here; Facts views them. The table's game answers its quest and the breadcrumb target
struct Lists
{
    std::vector<std::uint32_t> rewarded;
    std::vector<std::uint32_t> inLog;
    std::vector<std::uint32_t> givenUp;
    std::vector<std::uint32_t> takeable{QUEST, TARGET};  // the game's answer
};

Lists Done(std::vector<std::uint32_t> ids)
{
    Lists lists;
    lists.rewarded = std::move(ids);
    return lists;
}

Lists InLog(std::vector<std::uint32_t> ids)
{
    Lists lists;
    lists.inLog = std::move(ids);
    return lists;
}

Lists GaveUp(std::vector<std::uint32_t> ids)
{
    Lists lists;
    lists.givenUp = std::move(ids);
    return lists;
}

Lists Answered(std::vector<std::uint32_t> ids)
{
    Lists lists;
    lists.takeable = std::move(ids);
    return lists;
}

Take::Facts BotOf(std::uint8_t race, std::uint8_t level)
{
    Take::Facts facts;
    facts.race = race;
    facts.level = level;
    return facts;
}

Take::Facts View(Take::Facts facts, Lists const& lists)
{
    facts.rewarded = lists.rewarded;
    facts.inLog = lists.inLog;
    facts.givenUp = lists.givenUp;
    facts.takeable = lists.takeable;
    return facts;
}

QuestIndex IndexOf(std::vector<QuestRecord> quests)
{
    std::sort(quests.begin(), quests.end(), [](QuestRecord const& a, QuestRecord const& b) { return a.id < b.id; });
    QuestIndex index;
    index.quests = std::move(quests);
    return index;
}

QuestRecord Plain(std::uint32_t id)
{
    QuestRecord quest;
    quest.id = id;
    quest.level = 20;
    quest.minLevel = 15;
    return quest;
}

// One case per reason word, the order of the rules and the inputs of WQ.43 (elite and group quests allowed or not)
void Table()
{
    constexpr std::uint32_t UNANSWERED = 201;  // a breadcrumb target the game leaves out
    constexpr std::uint32_t MISSING = 999;     // not in the index, nor in the answer
    Take::Facts const base = BotOf(HUMAN, 20);
    struct Case
    {
        char const* name;
        char const* expect;
        QuestRecord quest;
        Lists lists;
        bool eliteGroup;
    };
    std::vector<Case> cases;
    auto const add =
        [&cases](char const* name, char const* expect, auto&& change, Lists lists = {}, bool eliteGroup = false)
    {
        QuestRecord quest = Plain(QUEST);
        change(quest);
        cases.push_back({name, expect, quest, std::move(lists), eliteGroup});
    };
    auto const same = [](QuestRecord&) {};
    add("plain", "yes", same);
    add("player's level", "yes", [](QuestRecord& q) { q.level = -1; });
    add("rewarded", "done", same, Done({QUEST}));
    add("in the log", "in_log", same, InLog({QUEST}));
    add("given up", "given_up", same, GaveUp({QUEST}));
    add("teaches a specialisation", "craft_choice", [](QuestRecord& q) { q.flags = QuestFlag::SPECIALISATION; });
    add("daily", "repeatable", [](QuestRecord& q) { q.flags = QuestFlag::DAILY; });
    add("seasonal", "repeatable", [](QuestRecord& q) { q.flags = QuestFlag::SEASONAL; });
    // Planner-7 PX8a: a repeatable quest whose reward starts a class quest is in the answer only while it is wanted
    constexpr std::uint32_t STARTED = 300;
    auto const starter = [](QuestRecord& q)
    {
        q.flags = QuestFlag::REPEATABLE;
        q.level = -1;
        q.starts = STARTED;
        q.startItem = 1;
    };
    add("starter of a wanted class quest", "yes", starter);
    add("starter left out of the answer", "repeatable", starter, Answered({}));
    add("starter in the log", "in_log", starter, InLog({QUEST}));
    add("starter whose class quest is given up", "given_up", starter, GaveUp({STARTED}));
    add("repeatable that starts nothing, in the answer", "repeatable",
        [](QuestRecord& q) { q.flags = QuestFlag::REPEATABLE; });
    add("refused for the side", "unsupported", [](QuestRecord& q) { q.refused[0] = 1; });
    add("listed as impossible", "impossible", [](QuestRecord& q) { q.impossible = "far_trip"; });  // WQ38
    add("listed and in the log", "in_log", [](QuestRecord& q) { q.impossible = "data"; }, InLog({QUEST}));
    add("refused for the other side", "yes", [](QuestRecord& q) { q.refused[1] = 1; });
    add("3 levels above", "yes", [](QuestRecord& q) { q.level = 23; });
    add("4 levels above (orange)", "yes", [](QuestRecord& q) { q.level = 24; });
    add("5 levels above (red)", "red", [](QuestRecord& q) { q.level = 25; });
    add("6 levels below", "yes", [](QuestRecord& q) { q.level = 14; });  // the game's grey level at 20 is 13 (WQ34)
    add("7 levels below", "grey", [](QuestRecord& q) { q.level = 13; });
    add("dungeon", "kind", [](QuestRecord& q) { q.flags = QuestFlag::DUNGEON; });
    add("pvp", "kind", [](QuestRecord& q) { q.flags = QuestFlag::PVP; });
    add("elite refused", "elite_group", [](QuestRecord& q) { q.flags = QuestFlag::ELITE; });
    add("group refused", "elite_group", [](QuestRecord& q) { q.flags = QuestFlag::GROUP; });
    add("elite allowed", "yes", [](QuestRecord& q) { q.flags = QuestFlag::ELITE; }, {}, true);
    add("raid while elite allowed", "kind", [](QuestRecord& q) { q.flags = QuestFlag::RAID; }, {}, true);
    // questing-2 QS30: a quest every ender of which is inside a dungeon is a group's quest
    add("ends inside a dungeon", "elite_group", [](QuestRecord& q) { q.flags = QuestFlag::DUNGEON_ENDER; });
    add(
        "ends inside a dungeon, in a group", "yes", [](QuestRecord& q) { q.flags = QuestFlag::DUNGEON_ENDER; }, {},
        true);
    add(
        "dungeon quest that ends inside, in a group", "kind",
        [](QuestRecord& q) { q.flags = QuestFlag::DUNGEON | QuestFlag::DUNGEON_ENDER; }, {}, true);
    // WQ41: the game decides; the plan keeps no copy of its rule
    add("not in the game's answer", "game", same, Answered({TARGET}));
    add("an empty answer", "game", same, Answered({}));
    add("in the answer above its minimum level", "yes", [](QuestRecord& q) { q.minLevel = 21; });
    add("in the answer for another race", "yes", [](QuestRecord& q) { q.raceMask = 1u << (ORC - 1); });
    add("in the answer for another class", "yes", [](QuestRecord& q) { q.classMask = 1u << (MAGE - 1); });
    add("in the answer above its maximum level", "yes", [](QuestRecord& q) { q.maxLevel = 19; });
    add("in the answer with its previous not rewarded", "yes", [](QuestRecord& q) { q.prev = 50; });
    add("in the answer with an exclusive group", "yes", [](QuestRecord& q) { q.exclusiveGroup = 7; });
    add("breadcrumb to an answered target", "breadcrumb", [](QuestRecord& q) { q.breadcrumbFor = TARGET; });
    add("breadcrumb to a target the game leaves out", "yes", [](QuestRecord& q) { q.breadcrumbFor = UNANSWERED; });
    add("breadcrumb to a missing target", "yes", [](QuestRecord& q) { q.breadcrumbFor = MISSING; });
    // The order: the first rule that fails is the answer; the plan's own rules before the game's answer
    add("rewarded and daily", "done", [](QuestRecord& q) { q.flags = QuestFlag::DAILY; }, Done({QUEST}));
    // F-3: the core keeps a holiday's quest among the rewarded ones when the holiday comes again, and allows it
    auto const holiday = [](QuestRecord& q) { q.holidayRuns = true; };
    add("rewarded at an earlier holiday, in the answer", "yes", holiday, Done({QUEST}));
    add("rewarded at this holiday, left out of the answer", "done", holiday, Lists{{QUEST}, {}, {}, {}});
    add("rewarded, in the answer without a holiday", "done", same, Lists{{QUEST}, {}, {}, {QUEST}});
    add("rewarded holiday quest in the log", "in_log", holiday, Lists{{QUEST}, {QUEST}, {}, {QUEST}});
    add("in the log and rewarded", "done", same, Lists{{QUEST}, {QUEST}, {}, {QUEST}});
    add("given up and daily", "given_up", [](QuestRecord& q) { q.flags = QuestFlag::DAILY; }, GaveUp({QUEST}));
    add("daily left out of the answer", "repeatable", [](QuestRecord& q) { q.flags = QuestFlag::DAILY; }, Answered({}));
    add("refused and red", "unsupported",
        [](QuestRecord& q)
        {
            q.refused[0] = 1;
            q.level = 30;
        });
    add("grey dungeon", "grey",
        [](QuestRecord& q)
        {
            q.level = 10;
            q.flags = QuestFlag::DUNGEON;
        });
    add("elite dungeon", "kind", [](QuestRecord& q) { q.flags = QuestFlag::DUNGEON | QuestFlag::ELITE; });
    add(
        "elite left out of the answer", "elite_group", [](QuestRecord& q) { q.flags = QuestFlag::ELITE; },
        Answered({}));
    add(
        "breadcrumb left out of the answer", "game", [](QuestRecord& q) { q.breadcrumbFor = TARGET; },
        Answered({TARGET}));

    std::array<bool, static_cast<std::size_t>(Reason::Count)> seen{};
    for (Case const& c : cases)
    {
        Take::Facts facts = View(base, c.lists);
        facts.eliteGroup = c.eliteGroup;
        std::optional<Reason> const why = Take::May(c.quest, facts);
        if (why)
            seen[static_cast<std::size_t>(*why)] = true;
        Check(Answer(why) == c.expect, std::string("table: ") + c.name + ": " + Answer(why) + ", expected " + c.expect);
    }
    for (std::size_t i = 0; i < seen.size(); ++i)
        Check(seen[i], std::string("table: no case for ") + Take::WORDS[i]);
    std::array<std::string, static_cast<std::size_t>(Reason::Count)> const words = {
        "done", "in_log", "given_up", "craft_choice", "impossible", "repeatable", "unsupported",
        "red",  "grey",   "kind",     "elite_group",  "game",       "breadcrumb"};
    for (std::size_t i = 0; i < words.size(); ++i)
        Check(words[i] == Take::WORDS[i], std::string("word ") + std::to_string(i) + ": " + Take::WORDS[i]);
}

// WQ41: Take::May allows a quest only when it is in the game's answer. Quest 384 (level 7, minimum 5, needs cooking)
// for a level 6 dwarf without cooking: the game leaves it out of the answer (the live case, plan-take-skill, asks the
// same of quest 4161 and a night elf)
void GameAnswer()
{
    constexpr std::uint32_t SKILL_QUEST = 384;
    constexpr std::uint32_t OTHER = 385;
    constexpr std::uint8_t DWARF = 3;
    QuestRecord quest;
    quest.id = SKILL_QUEST;
    quest.level = 7;
    quest.minLevel = 5;
    quest.raceMask = SIDE_RACE_MASKS[0];
    Take::Facts const bot = BotOf(DWARF, 6);
    std::optional<Reason> const given = Take::May(quest, View(bot, Answered({SKILL_QUEST, OTHER})));
    std::optional<Reason> const left = Take::May(quest, View(bot, Answered({OTHER})));
    std::optional<Reason> const none = Take::May(quest, View(bot, Answered({})));
    Check(!given, "answer: in the game's answer, answer " + Answer(given));
    Check(left == Reason::Game, "answer: the skill quest left out of the game's answer, answer " + Answer(left));
    Check(none == Reason::Game, "answer: an empty answer, answer " + Answer(none));
}

std::vector<std::uint32_t> SomeQuests(std::mt19937& rng, std::uint32_t percent)
{
    std::vector<std::uint32_t> ids;
    for (std::uint32_t id = 1; id <= QUESTS; ++id)
        if (rng() % 100 < percent)
            ids.push_back(id);
    return ids;
}

QuestRecord Generated(std::mt19937& rng, std::uint32_t id)
{
    auto const roll = [&rng](std::uint32_t percent) { return rng() % 100 < percent; };
    auto const pick = [&rng](std::uint32_t low, std::uint32_t high) { return low + rng() % (high - low + 1); };
    QuestRecord quest;
    quest.id = id;
    quest.level = roll(10) ? -1 : static_cast<std::int32_t>(pick(1, 30));
    quest.minLevel = roll(15) ? pick(1, 32) : static_cast<std::uint32_t>(std::max(1, quest.level - 3));
    quest.maxLevel = roll(5) ? pick(5, 30) : 0;
    quest.raceMask = roll(10) ? (1u << pick(0, 10)) | (1u << pick(0, 10)) : 0;
    quest.classMask = roll(10) ? (1u << pick(0, 10)) : 0;
    std::array<std::uint16_t, 10> const flags = {
        QuestFlag::DAILY, QuestFlag::WEEKLY, QuestFlag::REPEATABLE, QuestFlag::SEASONAL, QuestFlag::DUNGEON,
        QuestFlag::RAID,  QuestFlag::PVP,    QuestFlag::ELITE,      QuestFlag::GROUP,    QuestFlag::DUNGEON_ENDER};
    for (std::uint16_t const flag : flags)
        if (roll(4))
            quest.flags |= flag;
    if (roll(20))
        quest.prev = static_cast<std::int32_t>(pick(1, QUESTS)) * (roll(30) ? -1 : 1);
    if (roll(5))
        quest.prevAny = {static_cast<std::int32_t>(pick(1, QUESTS)), -static_cast<std::int32_t>(pick(1, QUESTS))};
    if (roll(15))
        quest.exclusiveGroup = static_cast<std::int32_t>(pick(1, 6));
    if (roll(15))
        quest.breadcrumbFor = pick(1, QUESTS + 1);
    quest.refused[0] = static_cast<std::uint8_t>(roll(5));
    quest.refused[1] = static_cast<std::uint8_t>(roll(5));
    if (roll(5))
        quest.impossible = "data";  // WQ38
    if (id % 23 == 0)
        quest.flags |= QuestFlag::SPECIALISATION;  // WPC45a; no draw, so the others stay as they were
    return quest;
}

// The plan's own rules as the plan text names them, written here apart from QuestTakeRules.h: whether one of them
// leaves the quest, whatever the game answers
// The game's grey level (Acore::XP::GetGrayLevel), written out again
std::int32_t GameGrey(std::uint8_t level)
{
    std::int32_t const l = level;
    return l <= 5 ? 0 : l <= 39 ? l - 5 - l / 10 : l <= 59 ? l - 1 - l / 5 : l - 9;
}

bool OwnRuleLeaves(QuestRecord const& quest, Take::Facts const& bot, Lists const& lists)
{
    std::int32_t const level = quest.level > 0 ? quest.level : static_cast<std::int32_t>(bot.level);
    std::uint8_t const side = SideOfRace(bot.race);
    return Take::Holds(lists.rewarded, quest.id) || Take::Holds(lists.inLog, quest.id) ||
           Take::Holds(lists.givenUp, quest.id) || !quest.impossible.empty() ||
           ((quest.flags & QuestFlag::SPECIALISATION) && quest.id != bot.craftQuest) ||
           (quest.flags & (QuestFlag::DAILY | QuestFlag::WEEKLY | QuestFlag::REPEATABLE | QuestFlag::SEASONAL)) ||
           (side < SIDES && quest.refused[side]) || level >= static_cast<std::int32_t>(bot.level) + 5 ||
           (quest.level > 0 && quest.level <= GameGrey(bot.level)) ||
           (quest.flags & (QuestFlag::DUNGEON | QuestFlag::RAID | QuestFlag::PVP)) ||
           ((quest.flags & (QuestFlag::ELITE | QuestFlag::GROUP | QuestFlag::DUNGEON_ENDER)) && !bot.eliteGroup);
}

// Generated bots and game answers against every generated quest. The answers are drawn apart from the quests' limits,
// so they hold quests a copy of the game's rule would refuse and leave out quests it would allow
// questing-2 QS.6: the colour of a quest for a bot of level 20 (the game's grey level there is 13) and its share
void Colours()
{
    struct Row
    {
        std::int32_t level;
        Take::Colour colour;
        float share;
    };
    Row const rows[] = {
        {30, Take::Colour::Red, 0.0f},    {25, Take::Colour::Red, 0.0f},    {24, Take::Colour::Orange, 0.3f},
        {23, Take::Colour::Orange, 0.3f}, {22, Take::Colour::Yellow, 1.0f}, {20, Take::Colour::Yellow, 1.0f},
        {18, Take::Colour::Yellow, 1.0f}, {17, Take::Colour::Green, 0.3f},  {14, Take::Colour::Green, 0.3f},
        {13, Take::Colour::Grey, 0.0f},   {1, Take::Colour::Grey, 0.0f},    {-1, Take::Colour::Yellow, 1.0f}};
    for (Row const& row : rows)
    {
        QuestRecord quest;
        quest.level = row.level;
        Take::Colour const colour = Take::ColourOf(quest, 20, 0);
        Check(colour == row.colour, "colour of a level " + std::to_string(row.level) + " quest at 20");
        Check(Take::ColourShare(colour) == row.share, "share of a level " + std::to_string(row.level) + " quest");
        Check(Take::IsRed(quest, 20, 0) == (row.colour == Take::Colour::Red), "red is the colour's");
    }
    QuestRecord high;
    high.level = 60;
    Check(Take::ColourOf(high, 0, 0) == Take::Colour::Yellow, "no bot level: no colour is asked");
    // A level 3 bot in a start area: no grey line yet, a level 7 quest is orange, a level 8 quest red
    QuestRecord seven;
    seven.level = 7;
    QuestRecord eight;
    eight.level = 8;
    Check(Take::ColourOf(seven, 3, 0) == Take::Colour::Orange && Take::ColourOf(eight, 3, 0) == Take::Colour::Red,
          "level 3: a level 7 quest is orange, a level 8 quest red");
    Check(Take::LevelXp(10) == 840.0f && Take::LevelXp(14) == 980.0f && Take::LevelXp(5) == 450.0f &&
              Take::LevelXp(0) == 80.0f && Take::LevelXp(200) == 22050.0f,
          "the standard quest XP of a level, levels outside the table at its ends");
}

void GeneratedCases(std::uint32_t seed)
{
    std::mt19937 rng(seed);
    std::mt19937 answers(seed ^ 41u);  // the game's answers: their own stream, so the other draws stay as they were
    std::vector<QuestRecord> records;
    for (std::uint32_t id = 1; id <= QUESTS; ++id)
        records.push_back(Generated(rng, id));
    QuestIndex const index = IndexOf(records);

    std::array<std::uint32_t, static_cast<std::size_t>(Reason::Count)> counts{};
    std::uint32_t taken = 0;
    std::uint32_t cases = 0;
    std::uint32_t gameDecided = 0;  // taken although the quest's limits or previous quests would refuse it
    for (std::size_t b = 0; b < BOTS; ++b)
    {
        Lists lists;
        lists.rewarded = SomeQuests(rng, 10);
        lists.inLog = SomeQuests(rng, 8);
        lists.givenUp = SomeQuests(rng, 5);
        lists.takeable = SomeQuests(answers, 70);
        std::uint8_t const groupSize = static_cast<std::uint8_t>(rng() % 4);
        std::uint8_t const race = static_cast<std::uint8_t>(rng() % 13);  // 0, 9 and 12: no side
        std::uint8_t const cls = static_cast<std::uint8_t>(1 + rng() % 11);
        std::uint8_t const level = static_cast<std::uint8_t>(1 + rng() % 30);
        Take::Facts bot = BotOf(race, level);
        bot.eliteGroup = groupSize > 1;
        Take::Facts const facts = View(bot, lists);
        Lists const copy = lists;  // the same input in other storage
        Take::Facts const again = View(bot, copy);
        std::string const who = "seed " + std::to_string(seed) + " bot " + std::to_string(b);
        for (QuestRecord const& quest : index.quests)
        {
            ++cases;
            std::string const what = who + " quest " + std::to_string(quest.id);
            std::optional<Reason> const why = Take::May(quest, facts);
            Check(Take::May(quest, facts) == why && Take::May(quest, again) == why,
                  what + ": the same input, another answer");
            bool const logOrDone = Take::Holds(lists.rewarded, quest.id) || Take::Holds(lists.inLog, quest.id);
            Check(!logOrDone || (why && (*why == Reason::Done || *why == Reason::InLog)),
                  what + ": in the log or rewarded, answer " + Answer(why));
            bool const refused =
                RefusedFor(quest, SideOfRace(bot.race)) || Take::Holds(lists.givenUp, quest.id) || Listed(quest);
            Check(!refused || why.has_value(), what + ": refused, given up or listed, taken");

            // The game's answer decides: nothing out of it is taken, and what it holds is taken unless the plan's own
            // rules leave it (or it is a breadcrumb to an answered target)
            bool const answered = Take::Holds(lists.takeable, quest.id);
            Check(why.has_value() || answered, what + ": taken, not in the game's answer");
            bool const breadcrumb = quest.breadcrumbFor && Take::Holds(lists.takeable, quest.breadcrumbFor);
            bool const left = OwnRuleLeaves(quest, facts, lists);
            Check(!answered || left || breadcrumb || !why.has_value(),
                  what + ": in the game's answer and no own rule leaves it, answer " + Answer(why));
            Check(answered || left || why == Reason::Game,
                  what + ": out of the game's answer, answer " + Answer(why) + ", expected game");

            if (!why && !Eligible(quest, race, cls, level))
                ++gameDecided;
            if (why)
                ++counts[static_cast<std::size_t>(*why)];
            else
                ++taken;
        }
    }
    std::printf("seed=%u cases=%u taken=%u game_decided=%u", seed, cases, taken, gameDecided);
    for (std::size_t i = 0; i < counts.size(); ++i)
        std::printf(" %s=%u", Take::WORDS[i], counts[i]);
    std::printf("\n");
    Check(taken > 0, "generated: nothing taken");
    Check(gameDecided > 0, "generated: no quest the template's limits refuse taken on the game's answer");
    for (std::size_t i = 0; i < counts.size(); ++i)
        Check(counts[i] > 0, std::string("generated: no case answered ") + Take::WORDS[i]);
}
}  // namespace

// QT26: the copper weight and the need factor of a bot of this level and money, as the goal model makes them (NeedFor,
// RouteWeightsFor: the weights it sets on the route)
Goals::Model ModelOf(std::uint8_t level, std::uint32_t money)
{
    Snapshot bot;
    bot.level = level;
    bot.money = money;
    Goals::Situation situation;
    situation.reserveCopper = static_cast<std::uint64_t>(level) * level * 15;
    return Goals::Prepare(bot, situation);
}

float CopperWeight(std::uint8_t level, std::uint32_t money)
{
    return Goals::RouteWeightsFor(ModelOf(level, money)).copper;
}

// QT26: a quest's worth without the bot's purse; QU38: its money counts nothing. Questing-4 QU11: its reward item's
// upgrade adds its copper by the quest's colour, at most Take::ITEM_CEILING_QUESTS yellow quests whatever the quest's
// own size or colour, more for a larger upgrade below that ceiling and nothing for a quest without XP. A table case,
// then generated quests (with and without a follow-up and a class bonus) at every level
void Worths(std::uint32_t seed)
{
    constexpr std::uint32_t POOR = 0;
    constexpr std::uint32_t RICH = 1000000;  // 100 gold
    constexpr std::uint32_t HUGE_UPGRADE = 10000000;
    auto const none = [](std::uint32_t) { return 0.0f; };
    auto const worthOf = [](QuestIndex const& index, QuestRecord const& quest, std::uint8_t level,
                            std::uint32_t upgrade, auto const& bonusOf)
    { return Take::Worth(&index, quest, level, 0, HUMAN, MAGE, upgrade, bonusOf); };

    // The table: a level 10 bot, an orange quest of level 14 with money and a yellow one of level 10
    QuestRecord orange;
    orange.id = 1;
    orange.level = 14;
    orange.xpBase = 980;  // LevelXp(14): 840 at level 10
    orange.copperReward = 1000000;
    QuestRecord yellow;
    yellow.id = 2;
    yellow.level = 10;
    yellow.xpBase = 840;
    QuestIndex const table = IndexOf({orange, yellow});
    float const weight = CopperWeight(10, POOR);
    Check(weight == CopperWeight(10, RICH) && ModelOf(10, POOR).need.factor > ModelOf(10, RICH).need.factor &&
              weight > 0.0f,
          "QT26: a bot at 0 copper and at 100 gold get one copper weight, though their need factors differ");
    float const orangeTop = worthOf(table, *table.Find(1), 10, HUGE_UPGRADE, none);
    float const yellowPlain = worthOf(table, *table.Find(2), 10, 0, none);
    Check(std::abs(yellowPlain - 1.0f) < 1e-4f && std::abs(orangeTop - 5.3f) < 1e-4f,
          "QU11, QU38: an orange quest with a huge upgrade and money counts 0.3 + 5 = 5.3 quests, its item at the "
          "ceiling of 5 yellow quests whatever the quest's colour, its money nothing; a yellow quest 1: " +
              std::to_string(orangeTop) + " and " + std::to_string(yellowPlain));

    // Events WHE3b: a scaling quest (level -1) without XP counts nothing, and one when a running holiday's pays an item
    QuestRecord elder;
    elder.id = 3;
    elder.level = -1;
    elder.minLevel = 1;
    QuestRecord paying = elder;
    paying.id = 4;
    paying.holidayPays = true;
    QuestIndex const holiday = IndexOf({yellow, elder, paying});
    Check(worthOf(holiday, *holiday.Find(3), 10, 5, none) == 0.0f &&
              worthOf(holiday, *holiday.Find(4), 10, 0, none) == yellowPlain &&
              worthOf(holiday, *holiday.Find(4), 60, 0, none) == yellowPlain,
          "WHE3b: a quest without XP counts one yellow quest at any level when its running holiday pays an item");

    std::mt19937 rng(seed ^ 26u);
    auto const pick = [&rng](std::uint32_t low, std::uint32_t high) { return low + rng() % (high - low + 1); };
    auto const tolerance = [](float value) { return 1e-4f * std::max(1.0f, std::fabs(value)); };
    std::uint32_t beyondBase = 0;  // cases whose item adds more than its quest's own count by its colour
    for (std::uint32_t n = 0; n < WORTH_CASES; ++n)
    {
        std::uint8_t const level = static_cast<std::uint8_t>(pick(1, 80));
        QuestRecord quest;
        quest.id = 1;
        quest.level = std::max(1, static_cast<std::int32_t>(level) + static_cast<std::int32_t>(pick(0, 10)) - 6);
        quest.xpBase = pick(0, 4) ? pick(1, 40000) : 0;
        quest.copperReward = static_cast<std::int32_t>(pick(0, 300000));
        QuestRecord next;
        next.id = 2;
        next.level = std::max(1, quest.level + static_cast<std::int32_t>(pick(0, 4)) - 1);
        next.xpBase = pick(0, 40000);
        next.copperReward = static_cast<std::int32_t>(pick(0, 300000));
        if (pick(0, 1))
            quest.nextInChain = next.id;
        float const bonus = pick(0, 2) ? 0.0f : ClassQuests::CLASS_BONUS_QUESTS;
        auto const bonusOf = [bonus](std::uint32_t id) { return id == 1 ? bonus : 0.0f; };
        std::uint32_t const upgrade = pick(1, 400);  // tenths of a weighted level: up to 40
        QuestIndex const index = IndexOf({quest, next});
        std::string const who = "seed " + std::to_string(seed) + " worth case " + std::to_string(n);

        float const plain = worthOf(index, quest, level, 0, bonusOf);
        float const upgraded = worthOf(index, quest, level, upgrade, bonusOf);

        // The item: 0 <= item <= the ceiling, monotone in the lag closed, 0 without XP
        float const ceiling = Take::ITEM_CEILING_QUESTS;
        auto const itemOf = [&](std::uint32_t tenths, bool behind = false)
        {
            return Take::PartsOf(&index, quest, level, 0, HUMAN, MAGE, tenths, bonusOf, Take::ITEM_CEILING_QUESTS, 0,
                                 behind)
                .item;
        };
        float const item = itemOf(upgrade);
        float const larger = itemOf(2 * upgrade);
        float const share = Take::ColourShare(Take::ColourOf(quest, level, 0));
        bool const counts = quest.xpBase && share > 0.0f;
        Check(std::fabs(upgraded - plain - item) <= tolerance(upgraded),
              who + ": the item's part is what the upgrade adds to the quest");
        Check(item >= 0.0f && item <= ceiling + tolerance(ceiling) && larger <= ceiling + tolerance(ceiling),
              who + ": an upgrade adds at most the ceiling, 5 yellow quests (" + std::to_string(item) + " and " +
                  std::to_string(larger) + " against " + std::to_string(ceiling) + ")");
        Check(quest.xpBase || item == 0.0f, who + ": a quest without XP gains nothing from its item");
        Check(larger >= item && (!counts || item >= ceiling - tolerance(ceiling) || larger > item),
              who + ": a larger upgrade adds more below the ceiling (" + std::to_string(larger) + " against " +
                  std::to_string(item) + ")");
        float const whole = std::min(static_cast<float>(upgrade) / 10.0f * share, ceiling);
        float const doubled = std::min(2.0f * static_cast<float>(upgrade) / 10.0f * share, ceiling);
        Check(!counts || std::fabs(item - whole) <= tolerance(whole),
              who +
                  ": below the ceiling the item counts its closed lag in quests by the quest's colour, whatever the "
                  "quest's own XP, level or money (" +
                  std::to_string(item) + " against " + std::to_string(whole) + ")");
        Check(!counts || std::fabs(itemOf(upgrade, true) - doubled) <= tolerance(doubled),
              who + ": SG.5: the item counts double while the gear part is behind, bounded by the ceiling (" +
                  std::to_string(itemOf(upgrade, true)) + " against " + std::to_string(doubled) + ")");
        if (counts && item > share + tolerance(share))
            ++beyondBase;

        QuestRecord moneyless = quest;
        moneyless.copperReward = 0;
        QuestRecord nextMoneyless = next;
        nextMoneyless.copperReward = 0;
        QuestIndex const without = IndexOf({moneyless, nextMoneyless});
        float const dry = worthOf(without, moneyless, level, 0, bonusOf);
        Check(plain == dry, who + ": the quest's and its follow-up's money count nothing (" + std::to_string(plain) +
                                " against " + std::to_string(dry) + ")");
        Take::WorthParts const parts = Take::PartsOf(&index, quest, level, 0, HUMAN, MAGE, 0, bonusOf);
        float const counted = parts.colourShare * parts.count;
        float const own = quest.xpBase ? 1.0f : 0.0f;
        Check(std::fabs(counted - share * (own + bonus)) <= tolerance(counted),
              who + ": the quest counts its colour's share of one quest and its class bonus (" +
                  std::to_string(counted) + " against " + std::to_string(share * (own + bonus)) + ")");
    }
    Check(beyondBase > 0, "QU11: some generated upgrades add more than their quest's own count by its colour");
    std::printf("worths=%u beyond_base=%u\n", WORTH_CASES, beyondBase);
}

// Strength SG9 (SG.5, PLAN 3.5): a reward item's upgrade is the lag it closes on its slot times the slot's weight, in
// weighted levels, a slot at the reference counts nothing, an item no better than the worn one nothing, the main
// weapon counts three times a plain slot, and the quest's item counts it as quests (one weighted level one quest, by
// the colour), doubled while the gear part is behind, never above the ceiling, and a quest without XP gains nothing
void UpgradeSizes()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t REFERENCE_ITEM = 15;  // the reference item level of level 10
    auto const none = [](std::uint32_t) { return 0.0f; };
    Strength::Gear gear;
    gear.level = LEVEL;
    gear.playerClass = Strength::CLASS_MAGE;
    auto const wear = [&](std::uint8_t slot, std::uint32_t itemLevel) { gear.slots[slot] = {true, itemLevel}; };
    auto const near = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    // Level 10: the reference piece lags 0, an empty slot that counts from level 1 lags 9, an item of level 10 closes
    // it
    float const empty = Strength::ClosedLag(gear, Strength::SLOT_CHEST, REFERENCE_ITEM);
    float const emptyWeapon = Strength::ClosedLag(gear, Strength::SLOT_MAIN_HAND, REFERENCE_ITEM);
    Check(near(empty, 9.0f) && near(emptyWeapon, 3.0f * empty),
          "SG9: an item for an empty slot closes its whole lag (9 levels at level 10), the main weapon's three times a "
          "plain slot's (" +
              std::to_string(empty) + ", " + std::to_string(emptyWeapon) + ")");
    wear(Strength::SLOT_CHEST, REFERENCE_ITEM);
    wear(Strength::SLOT_LEGS, 10);  // level 5 of 10: lags 5
    wear(Strength::SLOT_FEET, 12);  // level 7: lags 3
    Check(Strength::ClosedLag(gear, Strength::SLOT_CHEST, REFERENCE_ITEM) == 0.0f,
          "SG9: a reward for a slot at the reference counts nothing");
    Check(near(Strength::ClosedLag(gear, Strength::SLOT_LEGS, 12), 2.0f) &&
              near(Strength::ClosedLag(gear, Strength::SLOT_LEGS, REFERENCE_ITEM), 5.0f) &&
              near(Strength::ClosedLag(gear, Strength::SLOT_FEET, REFERENCE_ITEM), 3.0f),
          "SG9: the lag closed is the slot's lag with the worn piece less its lag with the reward (2, 5 and 3)");
    Check(Strength::ClosedLag(gear, Strength::SLOT_FEET, 10) == 0.0f &&
              Strength::ClosedLag(gear, Strength::SLOT_FEET, 12) == 0.0f,
          "SG9: a worn piece as new or newer than the reward leaves nothing to close");
    Check(Strength::ClosedLag(gear, Strength::SLOT_HEAD, REFERENCE_ITEM) == 0.0f &&
              Strength::ClosedLag(gear, Strength::SLOT_SHIRT, REFERENCE_ITEM) == 0.0f,
          "SG9: a slot that does not count at this level (head, shirt) closes nothing");
    Strength::Gear hunter = gear;
    hunter.playerClass = Strength::CLASS_HUNTER;
    Check(near(Strength::ClosedLag(hunter, Strength::SLOT_RANGED, REFERENCE_ITEM), 27.0f) &&
              near(Strength::ClosedLag(hunter, Strength::SLOT_MAIN_HAND, REFERENCE_ITEM), 9.0f),
          "SG9: a hunter's ranged weapon is its main weapon: three times");

    QuestRecord yellow;
    yellow.id = 1;
    yellow.level = LEVEL;
    yellow.xpBase = 840;
    QuestRecord orange = yellow;
    orange.id = 3;
    orange.level = LEVEL + 4;
    QuestRecord dry = yellow;
    dry.id = 2;
    dry.xpBase = 0;
    QuestIndex const index = IndexOf({yellow, dry, orange});
    float const ceiling = Take::ITEM_CEILING_QUESTS;
    auto const itemOf = [&](std::uint32_t id, std::uint32_t tenths, bool behind)
    { return Take::PartsOf(&index, *index.Find(id), LEVEL, 0, HUMAN, MAGE, tenths, none, ceiling, 0, behind).item; };
    Check(near(itemOf(1, 20, false), 2.0f) && near(itemOf(1, 30, false), 3.0f) && itemOf(1, 0, false) == 0.0f,
          "SG9: a yellow quest's item counts the weighted levels it closes as quests (2 and 3), nothing for none");
    Check(near(itemOf(1, 20, true), 4.0f) && near(itemOf(1, 20, true), 2.0f * itemOf(1, 20, false)) &&
              near(itemOf(3, 20, true), 2.0f * itemOf(3, 20, false)) &&
              near(itemOf(3, 20, false), Take::SIDE_COLOUR_SHARE * 2.0f),
          "SG9, SG.5: the item counts double while the gear part is behind or far behind, by the quest's colour");
    Check(itemOf(1, 90, false) == ceiling && itemOf(1, 400, true) == ceiling && itemOf(1, 30, true) == 5.0f,
          "SG9, QU.4: the ceiling holds, doubled or not: 9 levels closed count 5 quests");
    Check(itemOf(2, 300, true) == 0.0f, "SG9: a quest without XP gains nothing from its item");
}

// Questing-4 QU12: a chain's reward counts from its first step: of A, B, C a bot at level 10 finds C's item from A, at
// Take::CHAIN_SHARE and under the item's ceiling; nothing where it may not follow, where the giving quest is red or has
// no XP, or past Take::CHAIN_DEPTH links
void ChainRewards()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t COPPER = 20;  // tenths of a weighted level: 2 levels closed
    auto const none = [](std::uint32_t) { return 0.0f; };
    auto const link = [](std::uint32_t id, std::uint32_t next)
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = LEVEL;
        quest.xpBase = 840;
        quest.nextInChain = next;
        return quest;
    };
    // The upgrade among the rewards: `gives` pays `copper`, every other quest nothing
    auto const found = [](QuestIndex const& index, std::uint32_t gives, std::uint32_t copper = COPPER)
    {
        return Take::ChainUpgrade(index, *index.Find(1), LEVEL, 0, HUMAN, MAGE,
                                  [gives, copper](QuestRecord const& quest)
                                  { return quest.id == gives ? copper : 0u; });
    };
    auto const partsOf = [&](QuestIndex const& index, std::uint32_t chain, bool behind = false)
    {
        return Take::PartsOf(&index, *index.Find(1), LEVEL, 0, HUMAN, MAGE, 0, none, Take::ITEM_CEILING_QUESTS, chain,
                             behind);
    };

    QuestIndex const three = IndexOf({link(1, 2), link(2, 3), link(3, 0)});
    std::uint32_t const lifted = found(three, 3);
    float const rise = partsOf(three, lifted).Sum() - partsOf(three, 0).Sum();
    Check(lifted == COPPER && std::fabs(rise - Take::CHAIN_SHARE * 2.0f) < 1e-4f,
          "QU12: the last step's upgrade lifts the first step at the chain share (" + std::to_string(rise) + ")");
    float const riseBehind = partsOf(three, lifted, true).Sum() - partsOf(three, 0, true).Sum();
    Check(std::fabs(riseBehind - 2.0f * rise) < 1e-4f, "SG9: a chain's upgrade counts double while the gear is behind");
    std::uint32_t const huge = 100000000;
    float const ceiling = Take::ITEM_CEILING_QUESTS;
    float const bounded = partsOf(three, found(three, 3, huge)).followUp - partsOf(three, 0).followUp;
    Check(std::fabs(bounded - Take::CHAIN_SHARE * ceiling) < 1e-4f,
          "QU12: the ceiling holds for a chain's upgrade (" + std::to_string(bounded) + ")");

    for (std::uint32_t const refused : {2u, 3u})
    {
        std::vector<QuestRecord> quests{link(1, 2), link(2, 3), link(3, 0)};
        quests[refused - 1].classMask = 1;  // warriors only
        Check(found(IndexOf(quests), 3) == 0,
              "QU12: a chain the bot may not follow lifts nothing (quest " + std::to_string(refused) + ")");
    }
    std::vector<QuestRecord> red{link(1, 2), link(2, 3), link(3, 0)};
    red[2].level = LEVEL + 10;
    Check(found(IndexOf(red), 3) == 0, "QU12: a red end lifts nothing");
    std::vector<QuestRecord> dry{link(1, 2), link(2, 3), link(3, 0)};
    dry[2].xpBase = 0;
    Check(found(IndexOf(dry), 3) == 0, "QU12: an end without XP lifts nothing");
    QuestIndex const cycle = IndexOf({link(1, 2), link(2, 1)});
    Check(found(cycle, 1) == 0 && found(cycle, 2) == COPPER,
          "QU12: a cycle ends and the opener's own item is not "
          "counted again");
    std::vector<QuestRecord> chain;
    for (std::uint32_t id = 1; id <= Take::CHAIN_DEPTH + 2; ++id)
        chain.push_back(link(id, id <= Take::CHAIN_DEPTH + 1 ? id + 1 : 0));
    QuestIndex const deep = IndexOf(chain);
    Check(found(deep, Take::CHAIN_DEPTH + 1) == COPPER && found(deep, Take::CHAIN_DEPTH + 2) == 0,
          "QU12: the walk goes Take::CHAIN_DEPTH links and no further");
}

// Questing-4 QU38 (QU.18): a quest's worth is a count of quests for a level 10 bot: its colour's count (yellow 1, green
// and orange 0.3, red and grey 0), whatever its size, level or money; nothing without the game's XP; an upgrade adds
// its copper as yellow quests of standard size at the bot's level, at most the ceiling; the class quest's bonus adds
// its quests inside the colour's count
void QuestCounts()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr float CLASS_BONUS = ClassQuests::CLASS_BONUS_QUESTS;
    auto const quest = [](std::uint32_t id, std::int32_t level, std::uint32_t xp, std::int32_t copper = 0)
    {
        QuestRecord record;
        record.id = id;
        record.level = level;
        record.xpBase = xp;
        record.copperReward = copper;
        return record;
    };
    QuestIndex const index =
        IndexOf({quest(1, LEVEL, 840), quest(2, 6, 450), quest(3, 14, 980), quest(4, 20, 1650), quest(5, 2, 170),
                 quest(6, LEVEL, 0), quest(7, LEVEL + 1, 3000, 1000000), quest(8, LEVEL, 840, 1000000)});
    auto const worth = [&](std::uint32_t id, std::uint32_t upgrade = 0, float bonus = 0.0f)
    {
        auto const bonusOf = [id, bonus](std::uint32_t asked) { return asked == id ? bonus : 0.0f; };
        return Take::Worth(&index, *index.Find(id), LEVEL, 0, HUMAN, MAGE, upgrade, bonusOf);
    };
    auto const near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    Check(near(worth(1), 1.0f) && near(worth(2), Take::SIDE_COLOUR_SHARE) && near(worth(3), Take::SIDE_COLOUR_SHARE) &&
              worth(4) == 0.0f && worth(5) == 0.0f,
          "QU38: yellow counts 1, green and orange 0.3, red and grey 0 (" + std::to_string(worth(1)) + ", " +
              std::to_string(worth(2)) + ", " + std::to_string(worth(3)) + ", " + std::to_string(worth(4)) + ", " +
              std::to_string(worth(5)) + ")");
    Check(worth(6) == 0.0f && worth(6, 100000) == 0.0f, "QU38: a quest without the game's XP counts nothing");
    Check(near(worth(7), worth(1)) && near(worth(8), worth(1)),
          "QU38: two yellow quests of other size, level and money count the same (" + std::to_string(worth(7)) +
              " and " + std::to_string(worth(8)) + ")");
    constexpr std::uint32_t UPGRADE = 20;  // tenths: 2 weighted levels closed
    float const item = 2.0f;
    Check(near(worth(1, UPGRADE), 1.0f + item) && near(worth(3, UPGRADE), Take::SIDE_COLOUR_SHARE * (1.0f + item)) &&
              near(worth(1, 100000000), 1.0f + Take::ITEM_CEILING_QUESTS),
          "QU38, SG9: an upgrade adds the levels it closes as quests, by the colour, at most 5 (" +
              std::to_string(worth(1, UPGRADE)) + ", " + std::to_string(worth(3, UPGRADE)) + ", " +
              std::to_string(worth(1, 100000000)) + ")");
    Check(near(worth(1, 0, CLASS_BONUS), 1.0f + CLASS_BONUS) &&
              near(worth(2, 0, CLASS_BONUS), Take::SIDE_COLOUR_SHARE * (1.0f + CLASS_BONUS)) &&
              near(worth(1, 0, CLASS_BONUS), worth(7, 0, 0.0f) + CLASS_BONUS),
          "QU38: the class bonus adds 3 quests inside the colour's count (" + std::to_string(worth(1, 0, CLASS_BONUS)) +
              ", " + std::to_string(worth(2, 0, CLASS_BONUS)) + ")");
    std::printf("quest counts: yellow %.2f, green %.2f, orange %.2f, red %.2f, grey %.2f, upgrade %.3f\n", worth(1),
                worth(2), worth(3), worth(4), worth(5), item);
}

// Outdoor-pvp-objectives WOP15: what a visit for an objective's quests lets through, and what still holds for them
void ObjectiveQuests()
{
    std::vector<std::uint32_t> const objectives{QUEST};
    auto const ask = [&objectives](QuestRecord const& quest, Lists const& lists, bool visit)
    {
        Take::Facts facts = View(BotOf(HUMAN, 20), lists);
        if (visit)
            facts.objectiveQuests = objectives;
        return Answer(Take::May(quest, facts));
    };
    QuestRecord once = Plain(QUEST);
    once.flags = QuestFlag::PVP;
    once.refused = {true, true};
    Check(ask(once, {}, false) == "unsupported", "objective: without a visit the executor's refusal holds");
    Check(ask(once, {}, true) == "yes", "objective: on a visit neither the kind nor the executor's refusal holds");
    Check(ask(once, Done({QUEST}), true) == "done", "objective: a one-time quest is done once");
    Check(ask(once, InLog({QUEST}), true) == "in_log", "objective: one in the log is not taken again");
    Check(ask(once, GaveUp({QUEST}), true) == "given_up", "objective: a given-up one stays so");
    QuestRecord daily = once;
    daily.flags = QuestFlag::PVP | QuestFlag::DAILY;
    Check(ask(daily, Done({QUEST}), false) == "done", "objective: without a visit a rewarded daily is done");
    Check(ask(daily, Done({QUEST}), true) == "yes", "objective: a daily done on another day is taken again");
    Lists today = Done({QUEST});
    today.takeable = {};
    Check(ask(daily, today, true) == "game", "objective: the day's one already done is the game's refusal");
    QuestRecord high = daily;
    high.level = 25;
    Check(ask(high, {}, true) == "red", "objective: the colour holds");
    QuestRecord other = daily;
    other.id = TARGET;
    Check(ask(other, {}, true) == "repeatable", "objective: a quest outside the list keeps every rule");
}

// WPC44a: a quest that asks only for items is taken by the bot whose bags hold them all, less what its path uses
struct Units
{
    std::uint32_t item{0}, bags{0}, worn{0}, bank{0}, path{0}, own{0};  // own: of path, what it claims for QUEST
};

constexpr std::uint32_t HELM = 7937, GAUNTLETS = 7927, GEM = 7909;
constexpr std::uint32_t SECOND = 101;  // another quest for the same helms

QuestRecord ItemQuest(std::uint32_t id, std::vector<std::pair<std::uint32_t, std::uint32_t>> const& items)
{
    QuestRecord quest = Plain(id);
    std::int32_t slot = POI_FIRST_ITEM;
    for (auto const& [item, count] : items)
        quest.objectives.push_back({ObjectiveKind::Item, item, count, slot++, {}});
    return quest;
}

// `countsAll`: the mutant that counts worn and banked units, as Player::GetItemCount does; `ignoresPath`: the one that
// gives the quest the path's units. WPC44b: `ignoresWord`: the one that refuses a quest listed as `items` whatever the
// bags hold; `anyWord`: the one that opens a row of any word to the holder
int SuppliedCases(bool print, bool countsAll, bool ignoresPath, bool ignoresWord = false, bool anyWord = false)
{
    int wrong = 0;
    auto const verdicts = [&](std::vector<QuestRecord> quests, std::vector<Units> const& held)
    {
        QuestExec::MarkRefusals(quests);
        for (QuestRecord& quest : quests)
            if (anyWord && Listed(quest))
                quest.impossible = ITEMS_CAUSE;
        QuestIndex const index = IndexOf(std::move(quests));
        Lists lists;
        lists.takeable = {QUEST, SECOND};
        auto const of = [&held](std::uint32_t item)
        {
            auto const it =
                std::find_if(held.begin(), held.end(), [item](Units const& units) { return units.item == item; });
            return it == held.end() ? Units{} : *it;
        };
        std::vector<std::uint32_t> const supplied = Take::Supplied(
            index, lists.takeable,
            [&](std::uint32_t item)
            {
                Units const units = of(item);
                return units.bags + (countsAll ? units.worn + units.bank : 0);
            },
            [&](std::uint32_t quest, std::uint32_t item)
            { return ignoresPath ? 0u : of(item).path - (quest == QUEST ? of(item).own : 0); });
        Take::Facts facts = View(BotOf(HUMAN, 20), lists);
        facts.supplied = supplied;
        std::string words;
        for (QuestRecord const& quest : index.quests)
            words += (words.empty() ? "" : " ") +
                     (ignoresWord && Listed(quest) ? std::string("impossible") : Answer(Take::May(quest, facts)));
        return words;
    };
    auto const expect = [&](char const* name, std::string const& got, std::string const& want)
    {
        wrong += got == want ? 0 : 1;
        if (print)
            Check(got == want, std::string("supplied: ") + name + ": " + got + ", expected " + want);
    };
    QuestRecord const helms = ItemQuest(QUEST, {{HELM, 4}, {GAUNTLETS, 2}});
    expect("nothing held", verdicts({helms}, {}), "unsupported");
    expect("held in full", verdicts({helms}, {{HELM, 4}, {GAUNTLETS, 2}}), "yes");
    expect("more than asked", verdicts({helms}, {{HELM, 9}, {GAUNTLETS, 2}}), "yes");
    expect("one short", verdicts({helms}, {{HELM, 3}, {GAUNTLETS, 2}}), "unsupported");
    expect("one item missing", verdicts({helms}, {{HELM, 4}}), "unsupported");
    expect("one worn", verdicts({helms}, {{HELM, 3, 1}, {GAUNTLETS, 2}}), "unsupported");
    expect("one in the bank", verdicts({helms}, {{HELM, 3, 0, 1}, {GAUNTLETS, 2}}), "unsupported");
    expect("used by the path", verdicts({helms}, {{HELM, 4, 0, 0, 1}, {GAUNTLETS, 2}}), "unsupported");
    expect("enough for the path and the quest", verdicts({helms}, {{HELM, 5, 0, 0, 1}, {GAUNTLETS, 2}}), "yes");
    expect("claimed by the path for the quest itself", verdicts({helms}, {{HELM, 4, 0, 0, 4, 4}, {GAUNTLETS, 2}}),
           "yes");
    expect("and one for another use", verdicts({helms}, {{HELM, 4, 0, 0, 5, 4}, {GAUNTLETS, 2}}), "unsupported");
    expect("the path uses more than it holds", verdicts({helms}, {{HELM, 4, 0, 0, 90}, {GAUNTLETS, 2}}), "unsupported");
    QuestRecord script = helms;
    script.event = QuestEvent::Script;
    expect("a script's event besides", verdicts({script}, {{HELM, 4}, {GAUNTLETS, 2}}), "unsupported");
    QuestRecord kill = helms;
    kill.objectives.push_back({ObjectiveKind::Kill, 1, 3, 0, {}});
    expect("a kill besides", verdicts({kill}, {{HELM, 4}, {GAUNTLETS, 2}}), "unsupported");
    // A world item beside a made one: both are held, or the taken quest would stay open without a need
    QuestRecord looted = helms;
    looted.objectives[1].sourceKinds = SourceBit(SourceKind::Corpse);
    expect("a looted item missing", verdicts({looted}, {{HELM, 4}}), "unsupported");
    expect("a looted item held", verdicts({looted}, {{HELM, 4}, {GAUNTLETS, 2}}), "yes");
    QuestRecord given = ItemQuest(QUEST, {{HELM, 1}, {GEM, 1}});
    given.objectives[1].given = true;
    expect("the taking gives the other item", verdicts({given}, {{HELM, 1}}), "yes");
    // One stack for two quests: each is offered until the first hand-in took it
    std::vector<QuestRecord> const two{ItemQuest(QUEST, {{HELM, 4}}), ItemQuest(SECOND, {{HELM, 3}})};
    expect("a stack for one of two quests", verdicts(two, {{HELM, 5}}), "yes yes");
    expect("the stack after the first hand-in", verdicts(two, {{HELM, 1}}), "unsupported unsupported");
    expect("the stack after the first hand-in, enough left", verdicts(two, {{HELM, 3}}), "unsupported yes");
    // The plan's other rules and the game's answer hold for a supplied quest
    expect("claimed for the one, kept from the other", verdicts(two, {{HELM, 4, 0, 0, 4, 4}}), "yes unsupported");
    QuestRecord red = helms;
    red.level = 30;
    expect("supplied and red", verdicts({red}, {{HELM, 4}, {GAUNTLETS, 2}}), "red");
    QuestRecord listed = helms;
    // WPC44b (WPC.40): a quest listed for items alone is open to the bot that holds them, and to no other
    listed.impossible = "items";
    expect("listed for its items, held", verdicts({listed}, {{HELM, 4}, {GAUNTLETS, 2}}), "yes");
    expect("listed for its items, one short", verdicts({listed}, {{HELM, 3}, {GAUNTLETS, 2}}), "impossible");
    // 288 and 2848: a creature drops the item in the data, so the executor refuses nothing; the list alone closes them
    QuestRecord unrefused = ItemQuest(QUEST, {{HELM, 4}});
    unrefused.objectives[0].sourceKinds = SourceBit(SourceKind::Corpse);
    unrefused.impossible = "items";
    expect("listed for a lootable item, held", verdicts({unrefused}, {{HELM, 4}}), "yes");
    expect("listed for a lootable item, one short", verdicts({unrefused}, {{HELM, 3}}), "impossible");
    listed.impossible = "ours";
    expect("listed with another word, held", verdicts({listed}, {{HELM, 4}, {GAUNTLETS, 2}}), "impossible");
    expect("listed with another word, nothing held", verdicts({listed}, {}), "impossible");
    QuestRecord other = helms;
    other.id = 102;
    expect("held but not in the game's answer", verdicts({other}, {{HELM, 4}, {GAUNTLETS, 2}}), "unsupported");
    return wrong;
}

void SuppliedQuests()
{
    SuppliedCases(true, false, false);
    Check(SuppliedCases(false, true, false) == 2, "supplied: the mutant that counts worn and banked units is caught");
    Check(SuppliedCases(false, false, true) == 4, "supplied: the mutant that takes the path's units is caught");
    Check(SuppliedCases(false, false, false, true) == 2, "supplied: the mutant that ignores the items word is caught");
    Check(SuppliedCases(false, false, false, false, true) == 1,
          "supplied: the mutant that opens a row of any word is caught");
    // A chain's later quest is judged when it comes: the refusal still ends the chain's worth
    std::vector<QuestRecord> one{ItemQuest(QUEST, {{HELM, 1}})};
    QuestExec::MarkRefusals(one);
    Check(QuestExec::AsksItemsOnly(one[0]) && !Take::Follows(one[0], HUMAN, MAGE),
          "supplied: an items-only quest follows nothing");
    // The main line's fetch objectives (slot 10 and up) are no required items
    one[0].objectives.push_back({ObjectiveKind::Item, GEM, 1, POI_FIRST_ITEM + POI_ITEM_SLOTS, {}});
    std::vector<std::uint32_t> const answer{QUEST};
    Check(Take::BroughtItems(IndexOf(one), answer) == std::vector<std::uint32_t>{HELM},
          "supplied: only the required-item slots are asked for");
}

// Profession coverage WPC45a: the quest the skill path chose counts as yellow at every level, for its colour, its worth
// and the take; a quest that teaches a specialisation is taken as that quest only. The control of each check is the
// same bot without the choice
void CraftChoice()
{
    constexpr std::uint8_t LEVEL = 60;  // grey to 51, red from 65
    constexpr std::uint32_t OTHER = 300;
    auto const none = [](std::uint32_t) { return 0.0f; };
    for (std::int32_t level = 1; level <= 70; ++level)
    {
        std::string const what = "craft quest of level " + std::to_string(level) + ": ";
        QuestRecord chosen = Plain(QUEST);
        chosen.level = level;
        chosen.xpBase = 840;
        QuestRecord other = chosen;
        other.id = OTHER;
        Lists lists;
        lists.takeable = {QUEST, OTHER};
        std::sort(lists.takeable.begin(), lists.takeable.end());
        Take::Facts const plain = View(BotOf(HUMAN, LEVEL), lists);
        Take::Facts crafts = plain;
        crafts.craftQuest = QUEST;
        std::string const before = level <= 51 ? "grey" : level >= 65 ? "red" : "yes";
        Check(Take::ColourOf(chosen, LEVEL, QUEST) == Take::Colour::Yellow && !Take::IsGrey(chosen, LEVEL, QUEST) &&
                  !Take::IsRed(chosen, LEVEL, QUEST) && Answer(Take::May(chosen, crafts)) == "yes",
              what + "yellow and taken");
        Check(Answer(Take::May(chosen, plain)) == before && Answer(Take::May(other, crafts)) == before &&
                  Take::ColourOf(other, LEVEL, QUEST) == Take::ColourOf(other, LEVEL, 0),
              what + "not without the choice, nor another quest beside it");
        Check(Take::Worth(nullptr, chosen, LEVEL, QUEST, HUMAN, MAGE, 0, none) == 1.0f &&
                  Take::Worth(nullptr, other, LEVEL, QUEST, HUMAN, MAGE, 0, none) ==
                      Take::Worth(nullptr, other, LEVEL, 0, HUMAN, MAGE, 0, none),
              what + "worth a yellow quest, another as before");

        // One that teaches a specialisation: refused at every colour, with its items held and listed for them too
        chosen.flags = other.flags = QuestFlag::SPECIALISATION;
        std::vector<std::uint32_t> const supplied = lists.takeable;
        for (bool const listed : {false, true})
        {
            if (listed)
                chosen.impossible = other.impossible = ITEMS_CAUSE;
            Take::Facts held = plain;
            held.supplied = supplied;
            Take::Facts choice = crafts;
            choice.supplied = supplied;
            Check(Answer(Take::May(chosen, held)) == "craft_choice" &&
                      Answer(Take::May(other, choice)) == "craft_choice" && Answer(Take::May(chosen, choice)) == "yes",
                  what + "a specialisation is taken by choice alone" + (listed ? ", listed" : ""));
        }
        chosen.impossible.clear();
        Check(Answer(Take::May(chosen, plain)) == "craft_choice", what + "without its items it is no choice either");
    }

    // An opener's worth and its chain's upgrade read the follow-up's colour
    QuestRecord opener = Plain(QUEST);
    opener.level = LEVEL;
    opener.xpBase = 840;
    opener.nextInChain = OTHER;
    QuestRecord grey = Plain(OTHER);
    grey.level = 40;
    grey.xpBase = 840;
    QuestIndex const chain = IndexOf({opener, grey});
    auto const followUp = [&](std::uint32_t craftQuest)
    { return Take::PartsOf(&chain, opener, LEVEL, craftQuest, HUMAN, MAGE, 0, none).followUp; };
    auto const upgrade = [&](std::uint32_t craftQuest)
    {
        return Take::ChainUpgrade(chain, opener, LEVEL, craftQuest, HUMAN, MAGE,
                                  [](QuestRecord const& quest) { return quest.id == OTHER ? 10u : 0u; });
    };
    Check(followUp(0) == 0.0f && followUp(OTHER) == Take::CHAIN_SHARE && upgrade(0) == 0 && upgrade(OTHER) == 10,
          "craft quest: as a follow-up it counts as yellow, and so does the upgrade it pays");

    // The game's answer in the fixtures leaves out a grey quest, but not the path's
    Snapshot bot;
    bot.race = HUMAN;
    bot.cls = MAGE;
    bot.level = LEVEL;
    TakeFixture::Answer(bot, chain);
    bool const without = Take::Holds(bot.takeable, OTHER);
    bot.craftQuest = OTHER;
    TakeFixture::Answer(bot, chain);
    Check(!without && Take::Holds(bot.takeable, OTHER), "craft quest: the grey one is in the answer");
}

// Questing-coverage: a goal of standing (the core's RepObjective) the bot cannot meet keeps it from the quest
void Standings()
{
    constexpr std::uint32_t FOE = 4647;       // its kill raises the standing
    constexpr std::uint32_t STRANGER = 4632;  // its kill does not
    constexpr std::int32_t FRIENDLY = 3000;
    auto const inReach = [](QuestRecord const& quest, std::int32_t standing)
    { return Take::StandingInReach(quest, standing, FRIENDLY, [](std::uint32_t entry) { return entry == FOE; }); };
    auto const goal = [](ObjectiveKind kind, std::uint32_t target, std::vector<std::uint32_t> seek = {})
    {
        QuestRecord quest = Plain(QUEST);
        quest.objectives.push_back({kind, target, 5, 0, {}});
        quest.objectives.back().seek = std::move(seek);
        return quest;
    };
    QuestRecord const alone = Plain(QUEST);
    Check(!inReach(alone, FRIENDLY - 1) && inReach(alone, FRIENDLY),
          "standing: a quest of standing alone is open only with the standing (q1367)");
    Check(inReach(goal(ObjectiveKind::Kill, FOE), 0) && !inReach(goal(ObjectiveKind::Kill, STRANGER), 0),
          "standing: the quest's own kills raise it, other kills do not");
    Check(inReach(goal(ObjectiveKind::Item, 6083, {STRANGER, FOE}), 0) &&
              !inReach(goal(ObjectiveKind::Item, 4392, {STRANGER}), 0) && !inReach(goal(ObjectiveKind::Item, FOE), 0),
          "standing: the kills for an item raise it, an item's number is no creature");
    QuestRecord given = goal(ObjectiveKind::Item, 6083, {FOE});
    given.objectives[0].given = true;
    Check(!inReach(given, 0) && !inReach(goal(ObjectiveKind::Object, FOE), 0),
          "standing: an item that comes with the quest and an object need no kill");
}

// A chest's lock keeps a quest from a bot: the item lies in a locked box, which picklock alone opens
void LockedChests()
{
    constexpr std::uint16_t LOCKPICKING = 633;
    constexpr std::uint16_t MINING = 186;
    constexpr std::uint8_t ALLIANCE_TEAM = 0;
    // Lock 24: picklock 70, open, treasure
    std::vector<ChestLockCase> const lock{{true, LOCKPICKING, 70}, {true, 0, 0}, {true, 0, 0}};
    Check(ChestSkill(lock, true) == std::pair<std::uint16_t, std::uint16_t>{LOCKPICKING, 70},
          "chest: a locked box asks its lockpicking");
    Check(ChestSkill(lock, false).first == 0, "chest: a box with no locked flag opens to everybody");
    std::vector<ChestLockCase> const keyed{{false, 0, 0}, {true, LOCKPICKING, 70}};
    Check(ChestSkill(keyed, true).first == 0, "chest: a key is another way in");
    std::vector<ChestLockCase> const vein{{true, MINING, 65}};
    Check(ChestSkill(vein, false) == std::pair<std::uint16_t, std::uint16_t>{MINING, 65} &&
              ChestSkill(vein, true).first == MINING,
          "chest: a vein asks its mining");

    QuestRecord record;
    QuestObjective objective;
    objective.kind = ObjectiveKind::Item;
    objective.target = 7908;
    objective.count = 1;
    AreaPoint area;
    std::tie(area.need, area.rank) = ChestSkill(lock, true);
    objective.areas.push_back(area);
    record.objectives.push_back(objective);
    auto const barred = [&record](std::uint16_t value)
    {
        return SkillBars(
            record, ALLIANCE_TEAM, [value](std::uint16_t id, std::uint16_t rank)
            { return id == LOCKPICKING && value >= rank; }, [](std::uint32_t, std::uint32_t) { return false; });
    };
    Check(barred(1) && barred(69) && !barred(70), "take: a rogue is offered the locked box with the skill alone");
    Check(std::find(SNAPSHOT_SKILLS.begin(), SNAPSHOT_SKILLS.end(), LOCKPICKING) != SNAPSHOT_SKILLS.end(),
          "take: a snapshot carries lockpicking");
}

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    Table();
    ObjectiveQuests();
    SuppliedQuests();
    CraftChoice();
    Standings();
    GameAnswer();
    Colours();
    GeneratedCases(seed);
    Worths(seed);
    UpgradeSizes();
    ChainRewards();
    QuestCounts();
    LockedChests();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
