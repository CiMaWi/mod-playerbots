/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the acts that a script credits (QuestActRules.h; questing-coverage): an objective or an event that
// nothing else works gets its act, at the act's places; one with a spawned target keeps its kill unless a row by hand
// says otherwise; each act's work, its foes, its trigger and its hold.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel
// /I src/Ai/Awareness /I src/Ai/Item tests/quest-act-selftest.cpp
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "QuestExecRules.h"
#include "QuestFields.h"
#include "QuestHandActs.h"

using namespace Planner;
using namespace Planner::QuestExec;

namespace
{
constexpr std::uint32_t MAP = 0;
using Entries = std::vector<std::uint32_t>;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

// Quests 1 to 9 ask for a kill of GOAL + the quest, 11 to 15 for an event
constexpr std::uint32_t Q_FIGHT = 1;     // another creature's death credits it
constexpr std::uint32_t Q_SPAWNED = 2;   // its own creature is spawned
constexpr std::uint32_t Q_HAND = 3;      // the same, with a row by hand
constexpr std::uint32_t Q_TRIGGER = 4;   // two area triggers
constexpr std::uint32_t Q_CLICK = 5;     // an object, and the foes it brings
constexpr std::uint32_t Q_HIDDEN = 6;    // a foe without a spawn: the quest's own point
constexpr std::uint32_t Q_CLOSED = 7;    // its own creature is spawned, but no player can attack it
constexpr std::uint32_t Q_SET_DOWN = 8;  // the same, credited for foes beside an item set down
constexpr std::uint32_t Q_BROUGHT = 9;   // no spawn is its creature, a click brings it out
constexpr std::uint32_t Q_STANDS = 10;   // a friendly creature is spawned that stands for the kills of others
constexpr std::uint32_t Q_TALK = 11;     // a talk that turns the talker on the bot
constexpr std::uint32_t Q_NEAR = 12;     // a walk up to a creature
constexpr std::uint32_t Q_EMOTE = 13;    // an emote at it
constexpr std::uint32_t Q_BEAT = 14;     // the giver beaten, the credit after a scene
constexpr std::uint32_t Q_EXPLORE = 15;  // an event of another kind: no gathered act
constexpr std::uint32_t GOAL = 1000;
constexpr std::uint32_t AT = 2000;  // + the quest: what the act is done at
constexpr std::uint32_t FOE = 3000;
constexpr std::uint32_t ITEM = 4000;

ActRow Row(std::uint32_t quest, std::uint32_t goal, ActHow how)
{
    ActRow row;
    row.questId = quest;
    row.goal = goal;
    row.act.how = how;
    return row;
}

QuestActFact AtCreature(std::uint32_t quest, ActHow how, TalkHow talk = TalkHow::Hello)
{
    QuestActFact fact{Row(quest, 0, how), {talk, 0, 0, ANY_SIDE, AT + quest}};
    fact.row.creature = AT + quest;
    return fact;
}

QuestGather Gather()
{
    QuestGather in;
    for (std::uint32_t const id : {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u})
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        quest.xpBase = 1000;
        if (id < Q_TALK)
            quest.objectives.push_back({ObjectiveKind::Kill, GOAL + id, 1, 0, {}});
        else
            quest.event = id == Q_EXPLORE ? QuestEvent::Escort : QuestEvent::Script;
        if (id == Q_STANDS)
            quest.objectives.front().talk = {TalkHow::Unknown, 0, 0, ANY_SIDE, 0};
        in.quests.push_back(quest);
        in.targets.push_back(
            {AT + id, id == Q_CLICK || id == Q_BROUGHT, MAP, 100.0f * static_cast<float>(id), 0.0f, 10.0f});
    }
    for (std::uint32_t const id : {Q_SPAWNED, Q_HAND, Q_CLOSED, Q_SET_DOWN})
        in.targets.push_back({GOAL + id, false, MAP, 5000.0f, 0.0f, 10.0f});
    in.targets.push_back({GOAL + Q_STANDS, false, MAP, 6000.0f, 0.0f, 10.0f});
    in.uses.killCredits.push_back({AT + Q_STANDS, GOAL + Q_STANDS});
    in.closed = {GOAL + Q_CLOSED, GOAL + Q_SET_DOWN};
    in.brings.push_back({.how = BringHow::Object, .via = AT + Q_BROUGHT, .source = GOAL + Q_BROUGHT});
    in.handBrings.push_back({Q_SET_DOWN, GOAL + Q_SET_DOWN, ITEM, {AT + Q_SET_DOWN}});
    in.pois.push_back({Q_HIDDEN, 0, MAP, {{650.0f, 0.0f}}, {12.0f}, 1});

    std::vector<ActRow> rows;
    for (std::uint32_t const id : {Q_FIGHT, Q_SPAWNED, Q_HAND, Q_HIDDEN, Q_CLOSED})
    {
        ActRow row = Row(id, GOAL + id, ActHow::Fight);
        row.act.entries = {id == Q_HIDDEN ? FOE : AT + id};
        row.byHand = id == Q_HAND;
        QuestActs::Add(rows, row);
    }
    for (std::uint32_t const trigger : {71u, 72u, 72u})
    {
        ActRow row = Row(Q_TRIGGER, GOAL + Q_TRIGGER, ActHow::Trigger);
        row.places.push_back({MAP, 10.0f * static_cast<float>(trigger), 0.0f, 10.0f, 5.0f, trigger});
        QuestActs::Add(rows, row);
    }
    ActRow click = Row(Q_CLICK, GOAL + Q_CLICK, ActHow::Click);
    click.act.entries = {AT + Q_CLICK};
    click.act.foes = {FOE};
    QuestActs::Add(rows, click);
    for (ActRow const& row : rows)
        in.acts.push_back({row, {}});

    in.acts.push_back(AtCreature(Q_TALK, ActHow::Talk, TalkHow::Select));
    in.acts.back().row.act.foes = {AT + Q_TALK};
    in.acts.push_back(AtCreature(Q_NEAR, ActHow::Near));
    in.acts.back().row.act.yards = 15.0f;
    in.acts.push_back(AtCreature(Q_EMOTE, ActHow::Emote));
    in.acts.push_back(AtCreature(Q_BEAT, ActHow::Beat, TalkHow::Beat));
    in.acts.push_back(AtCreature(Q_EXPLORE, ActHow::Near));
    std::stable_sort(in.acts.begin(), in.acts.end(), [](QuestActFact const& one, QuestActFact const& other)
                     { return one.row.questId < other.row.questId; });
    return in;
}

QuestObjective const& Of(QuestIndex const& index, std::uint32_t quest) { return ObjectiveAt(*index.Find(quest), 0); }

bool Works(QuestIndex const& index, std::uint32_t quest, Work work, float x)
{
    Step const step = Next(
        *index.Find(quest), {true, false}, [](std::int32_t) { return true; }, MAP, 0.0f, 0.0f, 0,
        [](std::uint16_t, std::uint16_t) { return true; }, {}, {}, [](std::vector<Candidate> const&) { return -1; });
    return step.act == Act::Work && step.work == work && step.place && step.place->x == x;
}

void Acts(QuestIndex const& index)
{
    Check(Works(index, Q_FIGHT, Work::Kill, 100.0f), "another creature's death is a kill at its spawn");
    Check(KillEntries(Of(index, Q_FIGHT)) == Entries{AT + Q_FIGHT, GOAL + Q_FIGHT},
          "with the objective's own creature");
    Check(Works(index, Q_SPAWNED, Work::Kill, 5000.0f) && Of(index, Q_SPAWNED).act.how == ActHow::None,
          "a spawned creature stays the target");
    Check(Works(index, Q_CLOSED, Work::Kill, 700.0f) && Of(index, Q_CLOSED).act.how == ActHow::Fight,
          "but not one that no player can attack");
    Check(Works(index, Q_STANDS, Work::Kill, 1000.0f) && KillEntries(Of(index, Q_STANDS)).back() == AT + Q_STANDS,
          "nor one that only stands for the kills of others");
    QuestObjective const& setDown = Of(index, Q_SET_DOWN);
    Check(Works(index, Q_SET_DOWN, Work::Bring, 800.0f) && setDown.bring.first &&
              setDown.bring.entries == Entries{ITEM} &&
              SeekCreatures(setDown, Work::Bring, false) == Entries{AT + Q_SET_DOWN},
          "an item is set down at its foes, before one of them is fought");
    QuestObjective const& brought = Of(index, Q_BROUGHT);
    Check(Works(index, Q_BROUGHT, Work::Bring, 900.0f) &&
              SeekContainers(brought, Work::Bring, true) == Entries{AT + Q_BROUGHT} &&
              SeekCreatures(brought, Work::Bring, false) == Entries{GOAL + Q_BROUGHT},
          "a creature that no spawn is comes by the click that brings it, then it is killed");
    Check(Works(index, Q_HAND, Work::Kill, 300.0f), "a row by hand wins over it");
    Check(Works(index, Q_HIDDEN, Work::Kill, 650.0f), "a foe without a spawn is met at the quest's own point");
    Check(Works(index, Q_CLICK, Work::Object, 500.0f) &&
              SeekContainers(Of(index, Q_CLICK), Work::Object, false) == Entries{AT + Q_CLICK},
          "a click is an object's use");
    Check(Works(index, Q_TALK, Work::Talk, 1100.0f), "a talk");
    Check(Works(index, Q_NEAR, Work::Talk, 1200.0f), "a walk up to a creature is worked as a talk");
    Check(Works(index, Q_EMOTE, Work::Talk, 1300.0f), "an emote too");
    Check(Works(index, Q_BEAT, Work::Beat, 1400.0f), "a beaten giver");
    Check(index.Find(Q_EXPLORE)->eventUse.act.how == ActHow::None, "an explored place is no script's event");
}

void Triggers(QuestIndex const& index)
{
    QuestObjective const& objective = Of(index, Q_TRIGGER);
    Check(Works(index, Q_TRIGGER, Work::Explore, 710.0f) && objective.areas.size() == 2, "a script's area triggers");
    Check(TriggerAt(objective, 711.0f, 0.0f) == 71 && TriggerAt(objective, 719.0f, 0.0f) == 72,
          "the trigger is that of the nearest place");
}

void Foes(QuestIndex const& index)
{
    Check(FightsAfterAct(Of(index, Q_CLICK)) && KillEntries(Of(index, Q_CLICK)) == Entries{FOE},
          "the foes a click brings are fought");
    Check(FightsAfterAct(Of(index, Q_TALK)) && KillEntries(Of(index, Q_TALK)) == Entries{AT + Q_TALK},
          "the talker that turns on the bot too");
    Check(!FightsAfterAct(Of(index, Q_FIGHT)) && !FightsAfterAct(Of(index, Q_NEAR)), "no foes without an act for them");
    Check(QuestActs::HoldMs(Of(index, Q_NEAR).act) == QuestActs::CREDIT_MS &&
              QuestActs::HoldMs(Of(index, Q_CLICK).act) == QuestActs::FOES_MS,
          "foes are waited for longer than a credit");
    Check(ActReach(Of(index, Q_NEAR).act, 3.0f) == 9.0f && ActReach(Of(index, Q_EMOTE).act, 3.0f) == 3.0f,
          "a script that sees the bot from afar is answered from inside its range");
}

void Hand()
{
    for (HandAct const& hand : HandActs::Rows())
    {
        ActRow const& row = hand.row;
        std::string const quest = std::to_string(row.questId);
        bool const atCreature = row.act.how == ActHow::Near || row.act.how == ActHow::Emote ||
                                row.act.how == ActHow::Talk || row.act.how == ActHow::Beat;
        Check(row.questId && row.act.how != ActHow::None, "a row by hand names its quest and act " + quest);
        Check(atCreature ? row.creature != 0 : !row.act.entries.empty() || !row.places.empty(),
              "and what it is done at " + quest);
        Check(row.act.how != ActHow::Emote || row.act.emote, "an emote is named " + quest);
        Check(row.act.how != ActHow::Beat || !row.goal, "a beaten giver gives an event " + quest);
        // Its flight is on the second page: the first page's option leads there
        Check(row.questId != 10710 || (hand.menu == 8454 && !hand.option), "the flight's page and option " + quest);
    }
}
}  // namespace

int main()
{
    QuestIndex const index = QuestIndex::Build(Gather());
    Acts(index);
    Triggers(index);
    Foes(index);
    Hand();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
