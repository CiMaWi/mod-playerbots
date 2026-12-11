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
// plus an upgrade's quests; its money counts nothing.

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "GearWorthRules.h"
#include "GoalModel.h"
#include "QuestPlanTypes.h"
#include "QuestTakeRules.h"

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
    add("daily", "repeatable", [](QuestRecord& q) { q.flags = QuestFlag::DAILY; });
    add("seasonal", "repeatable", [](QuestRecord& q) { q.flags = QuestFlag::SEASONAL; });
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
        "done", "in_log", "given_up", "impossible",  "repeatable", "unsupported",
        "red",  "grey",   "kind",     "elite_group", "game",       "breadcrumb"};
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
        Take::Colour const colour = Take::ColourOf(quest, 20);
        Check(colour == row.colour, "colour of a level " + std::to_string(row.level) + " quest at 20");
        Check(Take::ColourShare(colour) == row.share, "share of a level " + std::to_string(row.level) + " quest");
        Check(Take::IsRed(quest, 20) == (row.colour == Take::Colour::Red), "red is the colour's");
    }
    QuestRecord high;
    high.level = 60;
    Check(Take::ColourOf(high, 0) == Take::Colour::Yellow, "no bot level: no colour is asked");
    // A level 3 bot in a start area: no grey line yet, a level 7 quest is orange, a level 8 quest red
    QuestRecord seven;
    seven.level = 7;
    QuestRecord eight;
    eight.level = 8;
    Check(Take::ColourOf(seven, 3) == Take::Colour::Orange && Take::ColourOf(eight, 3) == Take::Colour::Red,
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
    auto const worthOf = [](QuestIndex const& index, QuestRecord const& quest, std::uint8_t level, float copper,
                            std::uint32_t upgrade, auto const& bonusOf)
    { return Take::Worth(&index, quest, level, HUMAN, MAGE, copper, upgrade, bonusOf); };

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
    float const orangeTop = worthOf(table, *table.Find(1), 10, weight, HUGE_UPGRADE, none);
    float const yellowPlain = worthOf(table, *table.Find(2), 10, weight, 0, none);
    Check(std::abs(yellowPlain - 1.0f) < 1e-4f && std::abs(orangeTop - 5.3f) < 1e-4f,
          "QU11, QU38: an orange quest with a huge upgrade and money counts 0.3 + 5 = 5.3 quests, its item at the "
          "ceiling of 5 yellow quests whatever the quest's colour, its money nothing; a yellow quest 1: " +
              std::to_string(orangeTop) + " and " + std::to_string(yellowPlain));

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
        std::uint32_t const upgrade = pick(1, HUGE_UPGRADE);
        QuestIndex const index = IndexOf({quest, next});
        std::string const who = "seed " + std::to_string(seed) + " worth case " + std::to_string(n);

        float const poor = CopperWeight(level, POOR);
        float const rich = CopperWeight(level, RICH);
        float const plain = worthOf(index, quest, level, poor, 0, bonusOf);
        float const upgraded = worthOf(index, quest, level, poor, upgrade, bonusOf);
        Check(poor == rich && plain == worthOf(index, quest, level, rich, 0, bonusOf) &&
                  upgraded == worthOf(index, quest, level, rich, upgrade, bonusOf),
              who + ": the same quest at 0 copper and at 100 gold has one worth");

        // The item: 0 <= item <= the ceiling, monotone in the copper, 0 without XP
        float const ceiling = Take::ITEM_CEILING_QUESTS;
        auto const itemOf = [&](std::uint32_t copper)
        { return Take::PartsOf(&index, quest, level, HUMAN, MAGE, poor, copper, bonusOf).item; };
        float const item = itemOf(upgrade);
        float const larger = itemOf(2 * upgrade);
        float const share = Take::ColourShare(Take::ColourOf(quest, level));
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
        float const whole = std::min(static_cast<float>(upgrade) * share * poor / Take::LevelXp(level), ceiling);
        Check(!counts || std::fabs(item - whole) <= tolerance(whole),
              who +
                  ": below the ceiling the item counts its whole copper in quests of the bot's level by the quest's "
                  "colour, whatever the quest's own XP (" +
                  std::to_string(item) + " against " + std::to_string(whole) + ")");
        if (counts && item > share + tolerance(share))
            ++beyondBase;

        QuestRecord moneyless = quest;
        moneyless.copperReward = 0;
        QuestRecord nextMoneyless = next;
        nextMoneyless.copperReward = 0;
        QuestIndex const without = IndexOf({moneyless, nextMoneyless});
        float const dry = worthOf(without, moneyless, level, poor, 0, bonusOf);
        Check(plain == dry, who + ": the quest's and its follow-up's money count nothing (" + std::to_string(plain) +
                                " against " + std::to_string(dry) + ")");
        Take::WorthParts const parts = Take::PartsOf(&index, quest, level, HUMAN, MAGE, poor, 0, bonusOf);
        float const counted = parts.colourShare * parts.count;
        float const own = quest.xpBase ? 1.0f : 0.0f;
        Check(std::fabs(counted - share * (own + bonus)) <= tolerance(counted),
              who + ": the quest counts its colour's share of one quest and its class bonus (" +
                  std::to_string(counted) + " against " + std::to_string(share * (own + bonus)) + ")");
    }
    Check(beyondBase > 0, "QU11: some generated upgrades add more than their quest's own count by its colour");
    std::printf("worths=%u beyond_base=%u\n", WORTH_CASES, beyondBase);
}

// Questing-4 QU11: a reward item's upgrade counts by its size, as GearWorth::Worth (the one measure) prices it, for a
// level 10 bot and a yellow quest (one quest, QU38): of two rewards for one slot the larger step is worth
// more, an item for an empty slot counts its whole score, an item the bot's spec scores low counts low, no upgrade adds
// more than the ceiling, and a quest without XP gains nothing
void UpgradeSizes()
{
    constexpr std::uint8_t LEVEL = 10;
    float const copperWeight = RouteWeights{}.copper;
    auto const none = [](std::uint32_t) { return 0.0f; };
    QuestRecord yellow;
    yellow.id = 1;
    yellow.level = LEVEL;
    yellow.xpBase = 840;
    QuestRecord dry = yellow;
    dry.id = 2;
    dry.xpBase = 0;
    QuestIndex const index = IndexOf({yellow, dry});
    // Scores out of a gear of 1000; the reward has item level 15, worn 8 levels at the band's hours per level
    auto const copperOf = [](float itemScore, float wornScore)
    {
        GearWorth::WorthInput in;
        in.itemScore = itemScore;
        in.wornScore = wornScore;
        in.summedScore = 1000.0f;
        in.level = LEVEL;
        in.itemLevel = 15;
        in.earnCopperPerMinute = 30.0f;
        in.hoursPerLevel = GearWorth::HoursPerLevel(LEVEL);
        return GearWorth::Worth(in);
    };
    auto const itemOf = [&](std::uint32_t id, std::uint32_t copper)
    { return Take::PartsOf(&index, *index.Find(id), LEVEL, HUMAN, MAGE, copperWeight, copper, none).item; };
    float const base = 1.0f;
    float const ceiling = Take::ITEM_CEILING_QUESTS;

    float const smallStep = itemOf(1, copperOf(250.0f, 100.0f));
    float const largeStep = itemOf(1, copperOf(600.0f, 100.0f));
    Check(smallStep > base && largeStep > smallStep && largeStep < ceiling,
          "QU11: of two rewards for one slot the larger step is worth more, both beyond the quest's own count (" +
              std::to_string(largeStep) + " against " + std::to_string(smallStep) + ")");
    std::uint32_t const emptyCopper = copperOf(200.0f, 0.0f);
    float const empty = itemOf(1, emptyCopper);
    float const replacing = itemOf(1, copperOf(200.0f, 100.0f));
    float const step = itemOf(1, copperOf(400.0f, 200.0f));
    Check(empty > base && empty == step && empty > replacing &&
              std::fabs(empty - static_cast<float>(emptyCopper) * copperWeight / Take::LevelXp(LEVEL)) <= 1e-3f * empty,
          "QU11: an item for an empty slot counts its whole score: as much as a step of that score over a worn item, "
          "more than the same item replacing one (" +
              std::to_string(empty) + ", " + std::to_string(step) + ", " + std::to_string(replacing) + ")");
    float const low = itemOf(1, copperOf(120.0f, 100.0f));
    Check(low > 0.0f && low < 0.2f * base && low < smallStep,
          "QU11: an item the bot's spec scores low counts low (" + std::to_string(low) + ")");
    std::uint32_t const hugeCopper = copperOf(1000.0f, 0.0f);
    Check(static_cast<float>(hugeCopper) * copperWeight / Take::LevelXp(LEVEL) > ceiling &&
              itemOf(1, hugeCopper) == ceiling,
          "QU11: the ceiling holds: a whole gear's gain adds 5 yellow quests (" +
              std::to_string(itemOf(1, hugeCopper)) + " against " + std::to_string(ceiling) + ")");
    Check(itemOf(2, copperOf(600.0f, 100.0f)) == 0.0f, "QU11: a quest without XP gains nothing from its item");
}

// Questing-4 QU12: a chain's reward counts from its first step: of A, B, C a bot at level 10 finds C's item from A, at
// Take::CHAIN_SHARE and under the item's ceiling; nothing where it may not follow, where the giving quest is red or has
// no XP, or past Take::CHAIN_DEPTH links
void ChainRewards()
{
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint32_t COPPER = 1000;
    float const copperWeight = RouteWeights{}.copper;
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
        return Take::ChainUpgrade(index, *index.Find(1), LEVEL, HUMAN, MAGE, [gives, copper](QuestRecord const& quest)
                                  { return quest.id == gives ? copper : 0u; });
    };
    auto const partsOf = [&](QuestIndex const& index, std::uint32_t chain)
    {
        return Take::PartsOf(&index, *index.Find(1), LEVEL, HUMAN, MAGE, copperWeight, 0, none,
                             Take::ITEM_CEILING_QUESTS, chain);
    };

    QuestIndex const three = IndexOf({link(1, 2), link(2, 3), link(3, 0)});
    std::uint32_t const lifted = found(three, 3);
    float const rise = partsOf(three, lifted).Sum() - partsOf(three, 0).Sum();
    Check(
        lifted == COPPER && std::fabs(rise - Take::CHAIN_SHARE * COPPER * copperWeight / Take::LevelXp(LEVEL)) < 1e-4f,
        "QU12: the last step's upgrade lifts the first step at the chain share (" + std::to_string(rise) + ")");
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
    float const copperWeight = RouteWeights{}.copper;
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
        return Take::Worth(&index, *index.Find(id), LEVEL, HUMAN, MAGE, copperWeight, upgrade, bonusOf);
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
    constexpr std::uint32_t UPGRADE = 2000;
    float const item = static_cast<float>(UPGRADE) * copperWeight / Take::LevelXp(LEVEL);
    Check(near(worth(1, UPGRADE), 1.0f + item) && near(worth(3, UPGRADE), Take::SIDE_COLOUR_SHARE * (1.0f + item)) &&
              near(worth(1, 100000000), 1.0f + Take::ITEM_CEILING_QUESTS),
          "QU38: an upgrade adds its copper as yellow quests of the bot's level, by the colour, at most 5 (" +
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

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    Table();
    GameAnswer();
    Colours();
    GeneratedCases(seed);
    Worths(seed);
    UpgradeSizes();
    ChainRewards();
    QuestCounts();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
