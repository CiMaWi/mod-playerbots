/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof that the log upkeep's kept "nothing to drop" (QuestLogKept.h, logic-cost LH19) never hides a drop: a
// generated bot whose level, plan, holidays, log, credits and bags change step by step is asked after every step both
// ways, a whole pass of QuestLog::Abandon and the kept verdict. Whenever the verdict holds, the pass must drop nothing.
// One mutant per input leaves that input out of the key and must be caught. argv[1] replays a seed.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//     tests/quest-log-kept-selftest.cpp

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestLogKept.h"
#include "QuestLogRules.h"

using namespace Planner;
using QuestLog::Mark;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261227;
constexpr std::uint32_t STEPS = 200000;
constexpr std::uint32_t QUESTS = 80;
constexpr std::uint16_t EVENTS = 3;
constexpr std::uint16_t WANTED = 8;  // every objective's count
constexpr std::size_t MOST_SLOTS = 8;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL %s\n", what.c_str());
}

// The inputs of the drop (the brief's list), each left out of the key once
enum class Input : std::uint8_t
{
    None,
    Size,
    Quest,
    Level,
    YellowTakes,
    CraftQuest,
    Ready,
    Failed,
    Event,
    Index,
    State,
    Counters,
    Items,
    Explored,
    Fetch,
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Input::Count)> INPUTS = {
    "none",  "log size",    "quest ids", "level",    "yellow takes", "craft quest", "ready",     "failed",
    "event", "quest index", "state",     "counters", "items",        "explored",    "fetch bags"};

struct Slot
{
    std::uint32_t quest{0};
    Mark mark{Mark::Open};
    QuestLog::KeptWork work;
    std::uint16_t fetched{0};  // the bags' count of the fetch's item
};

struct Bot
{
    std::uint8_t level{20};
    std::uint32_t yellowTakes{4};
    std::uint32_t craftQuest{0};
    bool indexed{true};
    std::array<bool, EVENTS + 1> runs{false, true, true, true};
    std::vector<Slot> slots;
};

// The game's grey line: a copy of Acore::XP::GetGrayLevel (Formulas.h) for these levels
std::int32_t GrayLevel(std::uint8_t level) { return level - 5 - level / 10; }

std::uint16_t EventOf(std::uint32_t quest) { return quest % 5 ? 0 : static_cast<std::uint16_t>(1 + quest % EVENTS); }

QuestIndex Quests(std::mt19937& random, bool fetches)
{
    QuestIndex index;
    for (std::uint32_t id = 1; id <= QUESTS; ++id)
    {
        QuestRecord quest;
        quest.id = id;
        // most are green at the bot's levels (17 to 23), so the work left is weighed often
        quest.level = static_cast<std::int32_t>(10 + random() % 12);
        quest.classMask = id % 11 ? 0 : 1;
        QuestObjective objective;
        objective.count = WANTED;
        switch (id % 5)
        {
            case 0:
                objective.kind = ObjectiveKind::Kill;
                objective.poiIndex = static_cast<std::int32_t>(random() % QUEST_COUNTERS);
                break;
            case 1:
                objective.kind = ObjectiveKind::Item;
                objective.poiIndex = POI_FIRST_ITEM + static_cast<std::int32_t>(random() % QUEST_ITEMS);
                break;
            case 2:
                objective.kind = ObjectiveKind::Explore;
                break;
            case 3:
                objective.kind = ObjectiveKind::Item;
                objective.poiIndex = POI_FIRST_FETCH;
                break;
            default:
                break;  // a delivery: no worked objective
        }
        if (id % 5 != 4 && (fetches || id % 5 != 3))
            quest.objectives.push_back(objective);
        index.quests.push_back(std::move(quest));
    }
    return index;
}

// The bot's log as the key reads it; for a mutant, the input left out answers as it did when the verdict was kept
struct View
{
    Bot const& now;
    Bot const& then;
    Input left{Input::None};

    Bot const& Of(Input input) const { return left == input ? then : now; }
    static Slot At(Bot const& bot, std::size_t slot) { return slot < bot.slots.size() ? bot.slots[slot] : Slot{}; }
    static Mark MarkIn(Bot const& bot, std::uint32_t quest)
    {
        auto const it =
            std::find_if(bot.slots.begin(), bot.slots.end(), [quest](Slot const& slot) { return slot.quest == quest; });
        return it != bot.slots.end() ? it->mark : Mark::Open;
    }

    std::uint8_t Level() const { return Of(Input::Level).level; }
    std::uint32_t YellowTakes() const { return Of(Input::YellowTakes).yellowTakes; }
    std::uint32_t CraftQuest() const { return Of(Input::CraftQuest).craftQuest; }
    std::size_t Size() const { return Of(Input::Size).slots.size(); }
    std::uint32_t QuestAt(std::size_t slot) const { return At(Of(Input::Quest), slot).quest; }
    std::uint16_t EventOf(std::uint32_t quest) const { return ::EventOf(quest); }
    bool EventRuns(std::uint16_t event) const { return left == Input::Event || now.runs[event]; }
    Mark MarkOf(std::uint32_t quest) const
    {
        Mark const mark = MarkIn(now, quest);
        Mark const old = MarkIn(then, quest);
        bool const blind = (left == Input::Ready && (mark == Mark::Ready || old == Mark::Ready)) ||
                           (left == Input::Failed && (mark == Mark::Failed || old == Mark::Failed));
        return blind ? old : mark;
    }
    QuestLog::KeptWork WorkAt(std::size_t slot, std::uint32_t) const
    {
        return {.state = At(Of(Input::State), slot).work.state,
                .counters = At(Of(Input::Counters), slot).work.counters,
                .items = At(Of(Input::Items), slot).work.items,
                .explored = At(Of(Input::Explored), slot).work.explored};
    }
};

// The whole pass, as OrganizeLogByRule makes it (NewRpgHelpers::LogHeld, FillSlots): the slots it drops
std::vector<std::size_t> Pass(Bot const& bot, QuestIndex const& quests)
{
    std::vector<std::size_t> drops;
    for (std::size_t i = 0; i < bot.slots.size(); ++i)
    {
        Slot const& slot = bot.slots[i];
        QuestRecord const* const record = slot.quest ? quests.Find(slot.quest) : nullptr;
        if (!record)
            continue;
        std::uint16_t const event = EventOf(slot.quest);
        QuestLog::Held held{.id = slot.quest,
                            .level = record->level,
                            .ready = slot.mark == Mark::Ready,
                            .failed = slot.mark == Mark::Failed,
                            .holidayEnded = event && !bot.runs[event],
                            .yellowTakes = bot.yellowTakes,
                            .craftQuest = bot.craftQuest};
        if (!held.ready && held.yellowTakes >= QuestLog::YELLOW_TAKES_IN_REACH && bot.indexed)
        {
            QuestSlot entry;
            entry.quest = slot.quest;
            entry.state = slot.work.state;
            entry.counters = slot.work.counters;
            std::copy(slot.work.items.begin(), slot.work.items.end(), entry.items.begin());
            entry.items[QUEST_ITEMS] = slot.fetched;
            entry.explored = slot.work.explored;
            held.greenWork =
                QuestLog::GreenWork(*record, bot.level, bot.craftQuest, QuestFields::WorkLeft(*record, entry));
        }
        if (QuestLog::Abandon(held, GrayLevel(bot.level)) != QuestLog::Drop::Keep)
            drops.push_back(i);
    }
    return drops;
}

Slot Taken(std::mt19937& random)
{
    Slot slot;
    slot.quest = random() % 8 ? 1 + random() % QUESTS : 0;
    // mostly near its end: a green quest with much work left does not stay in the log
    auto const credit = [&random] { return static_cast<std::uint16_t>(random() % 4 ? WANTED : random() % WANTED); };
    for (std::uint16_t& counter : slot.work.counters)
        counter = credit();
    for (std::uint16_t& item : slot.work.items)
        item = credit();
    slot.work.explored = random() % 4 != 0;
    slot.fetched = credit();
    return slot;
}

// One thing the game, the plan or the player changes
void Change(Bot& bot, std::mt19937& random)
{
    Slot* const slot = bot.slots.empty() ? nullptr : &bot.slots[random() % bot.slots.size()];
    std::uint32_t const kind = random() % 14;
    if (kind == 0)
        bot.level = static_cast<std::uint8_t>(17 + random() % 7);
    else if (kind == 1)
        bot.yellowTakes = random() % 6;
    else if (kind == 2)
        bot.craftQuest = slot && random() % 3 ? slot->quest : 0;
    else if (kind == 3)
        bot.runs[1 + random() % EVENTS] = random() % 3 != 0;
    else if (kind == 4)
        bot.indexed = random() % 4 != 0;
    else if (kind == 5 && bot.slots.size() < MOST_SLOTS)
    {
        // a quest is in the log once
        Slot const taken = Taken(random);
        if (std::none_of(bot.slots.begin(), bot.slots.end(),
                         [&taken](Slot const& held) { return held.quest && held.quest == taken.quest; }))
            bot.slots.push_back(taken);
    }
    else if (!slot)
        return;
    else if (kind == 6)
    {
        Slot const taken = Taken(random);
        if (std::none_of(bot.slots.begin(), bot.slots.end(),
                         [&taken](Slot const& held) { return held.quest && held.quest == taken.quest; }))
            *slot = taken;
    }
    else if (kind == 7)
        slot->mark = random() % 3 ? Mark::Open : Mark::Ready;
    else if (kind == 8)
        slot->mark = random() % 3 ? Mark::Open : Mark::Failed;
    else if (kind == 9)
        slot->work.state ^= QuestPlan::SLOT_COMPLETE;
    else if (kind == 10)
        slot->work.counters[random() % QUEST_COUNTERS] = static_cast<std::uint16_t>(random() % (WANTED + 1));
    else if (kind == 11)
        slot->work.items[random() % QUEST_ITEMS] = static_cast<std::uint16_t>(random() % (WANTED + 1));
    else if (kind == 12)
        slot->work.explored = !slot->work.explored;
    else if (kind == 13)
        slot->fetched = static_cast<std::uint16_t>(random() % (WANTED + 1));
}

struct Tally
{
    std::uint32_t held{0};    // steps at which the kept verdict held
    std::uint32_t worked{0};  // of these with a green quest's work in the key
    std::uint32_t unkept{0};  // a pass that dropped nothing and was not kept
    std::uint32_t drops{0};
    std::uint32_t differences{0};  // the verdict held and the pass drops
};

Tally Run(std::uint32_t seed, Input left)
{
    std::mt19937 random(seed);
    std::mt19937 forQuests(seed);
    std::mt19937 forBlind(seed);
    QuestIndex const quests = Quests(forQuests, true);
    QuestIndex const blind = Quests(forBlind, false);  // the fetch mutant's: it knows of no fetch
    Bot bot;
    Bot then;
    QuestLog::KeptLog kept;
    Tally tally;
    for (std::uint32_t step = 0; step < STEPS; ++step)
    {
        // a tick with no change, one, or several
        for (std::uint32_t changes = random() % 4; changes; --changes)
            Change(bot, random);
        std::vector<std::size_t> const drops = Pass(bot, quests);
        View const view{bot, then, left};
        if (QuestLog::Stays(kept, view))
        {
            ++tally.held;
            tally.worked += kept.work.empty() ? 0 : 1;
            tally.differences += drops.empty() ? 0 : 1;
        }
        else if (drops.empty())
        {
            QuestIndex const* const index = bot.indexed || left == Input::Index ? &quests : nullptr;
            QuestLog::Keep(kept, View{bot, bot}, index && left == Input::Fetch ? &blind : index);
            then = bot;
            tally.unkept += kept.kept ? 0 : 1;
        }
        tally.drops += drops.empty() ? 0 : 1;
        for (std::size_t const at : drops)
            bot.slots[at] = {};
        // the game's log is compact again now and then, so it shrinks too
        if (random() % 16 == 0)
            std::erase_if(bot.slots, [](Slot const& slot) { return !slot.quest; });
    }
    return tally;
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    Tally const whole = Run(seed, Input::None);
    std::printf("seed=%u steps=%u held=%u worked=%u unkept=%u drops=%u differences=%u\n", seed, STEPS, whole.held,
                whole.worked, whole.unkept, whole.drops, whole.differences);
    Check(!whole.differences, "the kept verdict held at a log the pass drops from");
    Check(whole.held > STEPS / 10 && whole.worked > STEPS / 100 && whole.drops > STEPS / 100 && whole.unkept,
          "the generated logs exercise too little");
    for (std::size_t i = 1; i < INPUTS.size(); ++i)
    {
        Tally const mutant = Run(seed, static_cast<Input>(i));
        std::printf("mutant without %s: %u differences\n", INPUTS[i], mutant.differences);
        Check(mutant.differences > 0, std::string("no difference without ") + INPUTS[i]);
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
