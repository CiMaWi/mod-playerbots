/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the quest group's one rule (src/Ai/World/Rpg/QuestGroupRules.h, groups and guilds WS2b). Table
// cases, then a search over generated groups for a counterexample to each invariant:
// 1. a group never has more than four members, nor two further apart in level than the gap;
// 2. a join takes no member below its stay test, the newcomer included;
// 3. the join is stricter than the stay: no group forms and ends on the same inputs;
// 4. with margin 0 and one member the rule is "alone or not";
// 5. every wait ends by its bound;
// 6. an interlude never leaves, an activity always does.
// Groups and guilds WS17b, the held stop (QuestGroupRules::Hold) and the inputs key (QuestGroupKey.h), the plan's
// invariants 5, 2 and 3:
// 7. walking or a counter that stays open asks no new plan; every change the plan reads asks one;
// 8. every stop ends within its bound, a wait within WaitSeconds;
// 9. a stop that is over is not the next stop held (a late plan that leads there takes nothing).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "QuestGroupKey.h"
#include "QuestGroupRules.h"

using namespace Planner::QuestGroupRules;
using Planner::ObjectiveKind;
using Planner::QuestIndex;
using Planner::QuestObjective;
using Planner::QuestOrder;
using Planner::QuestOrderWord;
using Planner::QuestRecord;
using Planner::QuestSlot;
using Planner::Goals::GoalKind;

namespace
{
int passed = 0;
int failed = 0;

constexpr std::uint32_t SEED = 20261213;
constexpr int SEARCHES = 20000;
constexpr int CANDIDATES = 12;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }

    ++failed;
    std::printf("FAIL: %s\n", what.c_str());
}

Member At(float shared, float alone, std::uint8_t level = 20, std::uint32_t friendScore = 0, float sociability = 0.0f)
{
    return Member{{shared, 1.0f}, {alone, 1.0f}, level, friendScore, sociability};
}

void Table()
{
    Tuning const tuning;
    Check(Stays(At(9.0f, 10.0f), tuning), "ten percent below alone stays");
    Check(!Stays(At(8.9f, 10.0f), tuning), "more than ten percent below alone leaves");
    Check(Margin(At(1.0f, 1.0f), tuning) == 0.1f, "a stranger's margin is the base");
    Check(!Stays(At(8.0f, 10.0f), tuning), "a stranger does not give up a fifth");
    Check(Stays(At(7.6f, 10.0f, 20, tuning.CloseFriendScore, 1.0f), tuning),
          "the most sociable close friend gives up a quarter");
    Check(!Stays(At(7.4f, 10.0f, 20, tuning.CloseFriendScore * 10, 1.0f), tuning), "and no more");
    Check(Margin(At(1.0f, 1.0f, 20, 0, -1.0f), tuning) == 0.1f, "an unsociable bot keeps the base");
    Check(Stays(At(8.5f, 10.0f, 20, tuning.CloseFriendScore), tuning), "a close friend alone widens halfway");

    // WS13c-2: at one plan only the member that falls shortest leaves; the rest are reviewed on the plan without it
    Check(Shortfall(At(9.0f, 10.0f), tuning) == 0.0f && Shortfall(At(0.0f, 0.0f), tuning) == 0.0f,
          "a member that stays, or has nothing alone either, falls short by nothing");
    Check(Shortfall(At(4.5f, 10.0f), tuning) > 0.49f && Shortfall(At(4.5f, 10.0f), tuning) < 0.51f,
          "the shortfall is a share of the rate it needs");
    std::vector<Member> const reviewed{At(8.0f, 10.0f), At(2.0f, 10.0f), At(10.0f, 10.0f), At(1.0f, 10.0f)};
    Check(Leaver(reviewed, 0b0111u, tuning) == 1, "the one that falls shortest of those reviewed leaves");
    Check(Leaver(reviewed, 0b1111u, tuning) == 3, "a member reviewed too and shorter still leaves first");
    Check(Leaver(reviewed, 0b0100u, tuning) == -1 && Leaver(reviewed, 0u, tuning) == -1,
          "nobody leaves when those reviewed stay");

    std::vector<Member> group{At(10.0f, 10.0f)};
    Check(Join(At(10.4f, 10.0f), false, group, tuning) == Answer::Gain, "a gain under one step is refused");
    Check(Join(At(10.6f, 10.0f), false, group, tuning) == Answer::Join, "a gain of one step joins one member");
    Check(Join(At(10.6f, 10.0f), true, group, tuning) == Answer::Grouped, "groups do not merge");
    Check(Join(At(10.6f, 10.0f, 25), false, group, tuning) == Answer::Gap, "five levels apart is too far");
    Check(Join(At(10.6f, 10.0f, 16), false, group, tuning) == Answer::Join, "four levels below joins");
    Check(Join(At(0.0f, 0.0f), false, group, tuning) == Answer::Gain, "two empty routes form no group");
    group.push_back(At(10.0f, 10.0f));
    Check(Join(At(10.9f, 10.0f), false, group, tuning) == Answer::Gain, "the second member needs two steps");
    Check(Join(At(11.1f, 10.0f), false, group, tuning) == Answer::Join, "two steps join two members");
    group.push_back(At(5.0f, 10.0f));
    Check(Join(At(12.0f, 10.0f), false, group, tuning) == Answer::Member, "no member falls below its margin");
    group.back() = At(10.0f, 10.0f);
    Check(Join(At(12.0f, 10.0f), false, group, tuning) == Answer::Join, "the fourth joins");
    group.push_back(At(10.0f, 10.0f));
    Check(Join(At(99.0f, 10.0f), false, group, tuning) == Answer::Full, "there is no fifth");

    Member const poor = At(1.0f, 10.0f);
    Check(Review(poor, Use::Quest, 0, Moment::Between, tuning) == Verdict::Stay, "no comparison between breaks");
    for (Moment const moment : {Moment::Join, Moment::Checkpoint, Moment::RouteEnd})
        Check(Review(poor, Use::Quest, 0, moment, tuning) == Verdict::Rate, "a break compares the rates");

    Check(Classify(GoalKind::Quest, false, false) == Use::Quest, "the quest goal stays");
    Check(Classify(GoalKind::Quest, true, false) == Use::Activity, "the class quest leaves");
    Check(Classify(GoalKind::None, false, false) == Use::Quest, "no goal chosen stays");
    Check(Classify(GoalKind::EliteQuest, false, false) == Use::Quest, "the group's elite request stays (WS3b)");
    Check(Classify(GoalKind::Join, false, false, true) == Use::Quest,
          "the way to its own group's meeting place stays (WS3b: a member while its group gathers)");
    Check(Classify(GoalKind::Money, false, true) == Use::Interlude, "the run back after a death is an interlude");
    for (GoalKind const kind : {GoalKind::Errand, GoalKind::BuyBag, GoalKind::SickWait, GoalKind::Hearth})
        Check(Classify(kind, false, false) == Use::Interlude, "an interlude kind");
    for (GoalKind const kind : {GoalKind::Grind, GoalKind::MoveZone, GoalKind::Money, GoalKind::Gather,
                                GoalKind::TravelElsewhere, GoalKind::Fish, GoalKind::Join})
        Check(Classify(kind, false, false) == Use::Activity, "an activity kind");

    // WS17c: the group moves on from its stop by StopOver (WS13b's MovesOn folded in)
    Stop const unbound{QuestOrderWord::Field, 1, 0, 0xffffffffu};
    Check(StopOver(unbound, {true, false, false, 0}, 0, tuning) == StopEnd::None, "a stop with work is kept");
    Check(StopOver(unbound, {true, true, false, tuning.WaitSeconds}, 0, tuning) == StopEnd::None,
          "work outlasts the wait");
    Check(StopOver(unbound, {false, false, false, 0}, 0, tuning) == StopEnd::Done,
          "a stop without work is left at once");

    PairMemory memory;
    Check(memory.MayAsk(1, 2, 100, tuning), "a new pair is asked");
    memory.Asked(1, 2, 100);
    Check(!memory.MayAsk(2, 1, 100 + tuning.AskSeconds - 1, tuning), "either way round, not again within AskSeconds");
    Check(memory.MayAsk(1, 3, 101, tuning), "another pair is asked");
    memory.Prune(100 + tuning.AskSeconds - 1, tuning);
    Check(memory.Size() == 1, "a pair in its time is kept");
    Check(memory.MayAsk(2, 1, 100 + tuning.AskSeconds, tuning), "asked again after AskSeconds");
    memory.Prune(100 + tuning.AskSeconds, tuning);
    Check(memory.Size() == 0, "and forgotten");

    // WS16d-2 (WS.41): a side in an interlude is not asked, and that refusal spends no AskSeconds
    Check(!memory.TakeAsk(4, 5, 200, tuning, true), "a side in an interlude is not asked");
    Check(memory.Size() == 0 && memory.MayAsk(5, 4, 200, tuning), "the refusal stamps nothing");
    Check(memory.TakeAsk(5, 4, 201, tuning, false), "asked at its next moment after the interlude");
    Check(!memory.TakeAsk(4, 5, 202, tuning, false), "then held for AskSeconds as every ask");
}

struct Generator
{
    std::mt19937 random{SEED};

    std::uint32_t Number(std::uint32_t low, std::uint32_t high)
    {
        return std::uniform_int_distribution<std::uint32_t>(low, high)(random);
    }

    // Rates cluster about one, so joins and margins are met; an empty route now and then
    Figures Route()
    {
        if (!Number(0, 15))
            return {};

        float const minutes = static_cast<float>(Number(1, 60));
        return {minutes * static_cast<float>(Number(60, 160)) / 100.0f, minutes};
    }

    Member Bot(Tuning const& tuning)
    {
        Figures const alone = Route();
        Figures const shared = Number(0, 7) ? Route() : alone;
        return {shared, alone, static_cast<std::uint8_t>(Number(18, 28)), Number(0, tuning.CloseFriendScore * 2),
                static_cast<float>(Number(0, 200)) / 100.0f - 1.0f};
    }

    // Within the config family's bounds
    Tuning Any()
    {
        Tuning tuning;
        tuning.StayMarginPercent = Number(0, 50);
        tuning.MaxStayMarginPercent = Number(0, 50);
        tuning.JoinStepPercent = Number(1, 50);
        tuning.LevelGap = Number(0, 10);
        tuning.CloseFriendScore = Number(1, 2000);
        tuning.WaitSeconds = Number(1, 3600);
        tuning.AwaySeconds = Number(1, 86400);
        return tuning;
    }
};

void Search()
{
    Generator generate;
    std::size_t joins = 0;
    std::size_t full = 0;
    std::size_t broken[7]{};
    for (int run = 0; run < SEARCHES; ++run)
    {
        Tuning const tuning = run % 2 ? generate.Any() : Tuning{};
        std::vector<Member> group{generate.Bot(tuning)};
        for (int offer = 0; offer < CANDIDATES; ++offer)
        {
            // The members' figures on the plan with the candidate in are their own, newly drawn
            std::vector<Member> with = group;
            for (Member& member : with)
            {
                Figures const shared = generate.Route();
                if (generate.Number(0, 1))
                    member.shared = shared;
            }
            Member const newcomer = generate.Bot(tuning);
            if (Join(newcomer, false, with, tuning) != Answer::Join)
                continue;

            ++joins;
            group = with;
            group.push_back(newcomer);
            full += group.size() == MAX_MEMBERS;
            broken[1] += group.size() > MAX_MEMBERS;
            for (Member const& member : group)
            {
                broken[2] += !Stays(member, tuning);
                broken[3] += Review(member, Use::Quest, 0, Moment::Join, tuning) != Verdict::Stay;
            }
            for (std::size_t i = 0; i + 1 < group.size(); ++i)
            {
                int const gap = static_cast<int>(group[i].level) - static_cast<int>(newcomer.level);
                broken[1] += static_cast<std::uint32_t>(gap < 0 ? -gap : gap) > tuning.LevelGap;
            }
        }

        Member const one = generate.Bot(tuning);
        Tuning strict = tuning;
        strict.StayMarginPercent = 0;
        strict.MaxStayMarginPercent = 0;
        broken[4] += Stays(one, strict) != (one.shared.Rate() >= one.alone.Rate());

        std::uint32_t const waited = generate.Number(0, 200000);
        StopEnd const waitEnd =
            StopOver({QuestOrderWord::Field, 1, 0, 0xffffffffu}, {false, true, false, waited}, 0, tuning);
        broken[5] += waited >= tuning.WaitSeconds && waitEnd != StopEnd::Waited;
        broken[5] += waited < tuning.WaitSeconds && waitEnd != StopEnd::None;
        Moment const moment = static_cast<Moment>(generate.Number(0, 3));
        Verdict const interlude = Review(one, Use::Interlude, waited, moment, tuning);
        broken[5] += waited >= tuning.AwaySeconds && interlude != Verdict::Away;
        broken[6] += waited < tuning.AwaySeconds && interlude != Verdict::Stay;
        broken[6] += Review(one, Use::Activity, waited, moment, tuning) != Verdict::Activity;
    }

    Check(joins > SEARCHES / 2 && full > SEARCHES / 100, "the search forms groups, full ones too");
    Check(!broken[1], "never more than four, nor further apart than the gap");
    Check(!broken[2], "a join takes no member below its stay test");
    Check(!broken[3], "no group forms and ends on the same inputs");
    Check(!broken[4], "with margin 0 the rule is alone or not");
    Check(!broken[5], "every wait ends by its bound");
    Check(!broken[6], "an interlude never leaves, an activity always does");
    std::printf("search: seed %u, %d runs, %zu joins, %zu full groups\n", SEED, SEARCHES, joins, full);
}

// Groups and guilds WS17b: the held stop and the inputs key
constexpr int HOLD_EVENTS = 60;
constexpr std::uint32_t NODES = 5;

QuestOrder Order(std::uint32_t node, float walk, float stay)
{
    QuestOrder order;
    order.node = node;
    order.walkMinutes = walk;
    order.minutes = stay;
    return order;
}

void HeldStop()
{
    Tuning const tuning;  // WaitSeconds 120
    Stop const stop{QuestOrderWord::Field, 7, 1000, 1000 + 600000};
    Check(StopOver(stop, {true, false, false, 0}, 1000, tuning) == StopEnd::None, "a stop with present work is held");
    Check(StopOver(stop, {false, false, false, 0}, 1000, tuning) == StopEnd::Done,
          "no own work there, present or away: done");
    Check(StopOver(stop, {true, false, true, 0}, 1000, tuning) == StopEnd::Failed,
          "a failed order there ends it with work left");
    Check(StopOver(stop, {false, true, false, 119}, 1000, tuning) == StopEnd::None, "an away member's work is waited");
    Check(StopOver(stop, {false, true, false, 120}, 1000, tuning) == StopEnd::Waited, "for WaitSeconds");
    Check(StopOver(stop, {true, true, false, 500}, 1000, tuning) == StopEnd::None, "present work makes no wait");
    Check(StopOver(stop, {true, false, false, 0}, 600999, tuning) == StopEnd::None, "a stop within its bound is held");
    Check(StopOver(stop, {true, false, false, 0}, 601000, tuning) == StopEnd::Bound, "its bound ends it");
    Check(StopOver(Stop{}, {false, false, true, 999}, 0, tuning) == StopEnd::None, "nothing held is never over");
    Stop const wrapped{QuestOrderWord::Field, 7, 0xffffff00u, 0xffffff00u + 600000u};
    Check(StopOver(wrapped, {true, false, false, 0}, 0xffffff00u + 1000u, tuning) == StopEnd::None &&
              StopOver(wrapped, {true, false, false, 0}, 0xffffff00u + 600000u, tuning) == StopEnd::Bound,
          "the clock's wrap ends nothing early, nor late");
    Check(static_cast<int>(StopEnd::Done) == 1 && static_cast<int>(StopEnd::Failed) == 2 &&
              static_cast<int>(StopEnd::Waited) == 3 && static_cast<int>(StopEnd::Bound) == 4,
          "the row's codes are 1 to 4");
    Check(std::string(Word(StopEnd::Done)) == "done" && std::string(Word(StopEnd::Failed)) == "failed" &&
              std::string(Word(StopEnd::Waited)) == "waited" && std::string(Word(StopEnd::Bound)) == "bound",
          "the reasons' words");
    Check(BoundMs(3.0f, 5.0f, tuning) == 960000, "the bound is twice the planned walk and stay");
    Check(BoundMs(0.0f, 0.0f, tuning) == 120000 && BoundMs(-1.0f, std::nanf(""), tuning) == 120000,
          "an order planned at no minutes is held WaitSeconds");
    Check(BoundMs(1e9f, 0.0f, tuning) == 86400000, "and none longer than a day");

    Hold hold;
    QuestOrder const a = Order(11, 2.0f, 3.0f);
    QuestOrder const b = Order(12, 1.0f, 1.0f);
    QuestOrder const c = Order(13, 0.0f, 0.0f);
    Hold::Change change = hold.Plan(&a, true, false, 1000, tuning);
    Check(change.taken && hold.Held().node == 11 && hold.Held().boundMs == 601000,
          "the first plan's first stop is held, bound by its order");
    change = hold.Plan(&a, false, true, 3000, tuning);
    Check(!change.taken && change.ended == StopEnd::None && hold.WaitFromMs() == 3000,
          "only away members with work there: the wait begins");
    change = hold.Tick(122999, tuning);
    Check(change.ended == StopEnd::None, "the wait runs WaitSeconds");
    change = hold.Tick(123000, tuning);
    Check(change.ended == StopEnd::Waited && change.endedNode == 11 && !hold.Held().Held() && hold.Left() == 11,
          "then the stop is over and left");
    change = hold.Plan(&a, true, false, 130000, tuning);
    Check(!change.taken && !hold.Held().Held(), "a plan asked before the stop was over takes nothing");
    change = hold.Plan(&b, true, false, 131000, tuning);
    Check(change.taken && hold.Held().node == 12 && hold.Held().boundMs == 131000 + 240000, "the next stop is held");
    change = hold.Plan(&b, false, true, 132000, tuning);
    change = hold.Plan(&b, true, true, 133000, tuning);
    Check(change.ended == StopEnd::None && !hold.WaitFromMs(), "present work again ends the wait, not the stop");
    change = hold.Failed(11, 134000, tuning);
    Check(change.ended == StopEnd::None && hold.Held().node == 12, "an order failed elsewhere ends nothing");
    change = hold.Failed(12, 135000, tuning);
    Check(change.ended == StopEnd::Failed && hold.Left() == 12, "an order failed at the stop ends it");
    change = hold.Plan(&a, true, false, 136000, tuning);
    Check(change.taken && hold.Held().node == 11, "the stop left before opens again once the next is over");
    change = hold.Plan(&c, true, false, 137000, tuning);
    Check(change.ended == StopEnd::Done && change.endedNode == 11 && change.taken && hold.Held().node == 13 &&
              hold.Left() == 11,
          "a plan that leads elsewhere ends the stop as done and holds its own first stop");
    Check(hold.Tick(137000 + 119999, tuning).ended == StopEnd::None &&
              hold.Tick(137000 + 120000, tuning).ended == StopEnd::Bound,
          "a stop of no planned minutes ends at WaitSeconds");
    Check(!hold.Plan(&c, true, false, 400000, tuning).taken && hold.Left() == 13, "the stop just left takes nothing");
    change = hold.Plan(nullptr, true, false, 400000, tuning);
    Check(!change.taken && change.reopened && !hold.Left(),
          "an empty plan takes nothing and opens the stop left again (the group's work may lie only there)");
    Check(!hold.Plan(nullptr, true, false, 400000, tuning).reopened, "and reopens nothing twice");
    QuestOrder const none = Order(0, 1.0f, 1.0f);
    Check(!hold.Plan(&none, true, false, 400000, tuning).taken, "an order at no node takes nothing");
    change = hold.Plan(&b, false, false, 401000, tuning);
    Check(change.taken && hold.Tick(401000, tuning).ended == StopEnd::Done, "a stop nobody works ends at once");
    change = hold.Plan(nullptr, false, false, 402000, tuning, false);
    Check(!change.reopened && hold.Left() == 12, "a plan that left away members out (after a wait) reopens nothing");
    change = hold.Plan(nullptr, false, false, 402000, tuning);
    Check(change.reopened && !hold.Left(), "the left stop opens again on an empty plan");
    change = hold.Plan(&b, true, false, 403000, tuning);
    Check(change.taken && hold.Held().node == 12, "and the next plan may hold it again");
    change = hold.Plan(nullptr, true, false, 404000, tuning);
    Check(change.ended == StopEnd::Done && !change.reopened && hold.Left() == 12,
          "an empty plan that ends the held stop keeps it shut (its plan was built with that stop held)");
    hold.Reset();
    Check(!hold.Held().Held() && !hold.Left(), "a new roster holds nothing and leaves nothing shut");
}

QuestRecord Record(std::uint32_t id, std::uint32_t kills, std::uint32_t items)
{
    QuestRecord quest;
    quest.id = id;
    QuestObjective kill;
    kill.kind = ObjectiveKind::Kill;
    kill.count = kills;
    kill.poiIndex = 0;
    QuestObjective item;
    item.kind = ObjectiveKind::Item;
    item.count = items;
    item.poiIndex = Planner::POI_FIRST_ITEM;
    quest.objectives = {kill, item};
    return quest;
}

struct Inputs
{
    Planner::Snapshot snapshot;
    Planner::Goals::Situation situation;
};

// A member with quests 100 (5 kills, 3 items), 200 (2 kills, 1 item) and 300 (not in the index)
Inputs KeyMember()
{
    Inputs inputs;
    inputs.snapshot.level = 20;
    inputs.snapshot.position = {0, -9000.0f, 400.0f, 50.0f};
    inputs.snapshot.zone = 12;
    inputs.snapshot.quests.resize(3);
    inputs.snapshot.quests[0].quest = 100;
    inputs.snapshot.quests[0].counters[0] = 1;
    inputs.snapshot.quests[1].quest = 200;
    inputs.snapshot.quests[2].quest = 300;
    inputs.situation.givenUpQuests = {400};
    inputs.situation.remembered.dry = {5};
    return inputs;
}

std::uint64_t KeyOf(Inputs const& inputs, QuestIndex const* index)
{
    return Planner::QuestGroupKey::InputsKey(inputs.snapshot, inputs.situation, index);
}

QuestSlot* SlotOf(Inputs& inputs, std::uint32_t quest)
{
    for (QuestSlot& slot : inputs.snapshot.quests)
        if (slot.quest == quest)
            return &slot;
    return nullptr;
}

// A change of a member's inputs; apply answers whether it changed anything
struct Edit
{
    std::function<bool(Inputs&)> apply;
    std::string what;
};

std::vector<Edit> Walks()
{
    // Credits that leave the objective open: a kill below 4 of 5, an item below 2 of 3
    return {
        {[](Inputs& in) { return (in.snapshot.position.x += 450.0f) != 0.0f; }, "a walk"},
        {[](Inputs& in) { return (in.snapshot.position.y -= 1200.0f) != 0.0f; }, "a long walk"},
        {[](Inputs& in) { return ++in.snapshot.area != 0; }, "a new subzone"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->counters[0] < 4 && ++slot->counters[0];
         },
         "a kill short of the count"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->items[0] < 2 && ++slot->items[0];
         },
         "an item short of the count"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 300);
             return slot && ++slot->counters[1];
         },
         "a counter of a quest the index lacks"},
        {[](Inputs& in) { return ++in.situation.fieldOrderNode != 0; }, "the running order's node"},
        {[](Inputs& in)
         {
             in.situation.underWay = {QuestOrderWord::Field, in.situation.underWay.node + 1};
             return true;
         },
         "the stop under way"},
        {[](Inputs& in) { return (in.snapshot.takenMs += 5000) != 0; }, "the snapshot's time"},
    };
}

// Each only adds to what it changes, so no two undo each other
std::vector<Edit> Marks()
{
    return {
        {[](Inputs& in) { return ++in.snapshot.level != 0; }, "a level"},
        {[](Inputs& in) { return ++in.snapshot.position.map != 0; }, "a map"},
        {[](Inputs& in) { return ++in.snapshot.zone != 0; }, "a zone"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->counters[0] < 5 && (slot->counters[0] = 5);
         },
         "a kill objective done"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 100);
             return slot && slot->items[0] < 3 && (slot->items[0] = 3);
         },
         "an item objective done"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 200);
             return slot && !slot->state && (slot->state = Planner::QuestPlan::SLOT_COMPLETE);
         },
         "a quest complete"},
        {[](Inputs& in)
         {
             QuestSlot* const slot = SlotOf(in, 300);
             return slot && !slot->state && (slot->state = 2);
         },
         "the state of a quest the index lacks"},
        {[](Inputs& in)
         { return std::erase_if(in.snapshot.quests, [](QuestSlot const& s) { return s.quest == 300; }); },
         "a quest gone"},
        {[](Inputs& in)
         {
             in.snapshot.quests.push_back({500});
             return true;
         },
         "a quest taken"},
        {[](Inputs& in)
         {
             in.situation.givenUpQuests.push_back(401);
             return true;
         },
         "a quest given up"},
        {[](Inputs& in)
         {
             in.situation.setAsideQuests.push_back(402);
             return true;
         },
         "a quest set aside"},
        {[](Inputs& in)
         {
             in.situation.remembered.dry.push_back(6);
             return true;
         },
         "a dry node"},
        {[](Inputs& in)
         {
             in.situation.remembered.shut.push_back(7);
             return true;
         },
         "a shut node"},
        {[](Inputs& in)
         {
             in.situation.remembered.emptied.push_back({8, 30.0f});
             return true;
         },
         "an emptied node"},
        {[](Inputs& in)
         {
             in.situation.remembered.danger.push_back({9, 100, 22});
             return true;
         },
         "a danger entry"},
        {[](Inputs& in)
         {
             bool const was = static_cast<bool>(in.situation.sickSafePlace);
             in.situation.sickSafePlace = [](std::uint32_t, float, float, std::uint32_t, std::uint32_t)
             { return true; };
             return !was;
         },
         "sickness"},
    };
}

void KeyStable()
{
    QuestIndex index;
    index.quests = {Record(100, 5, 3), Record(200, 2, 1)};
    Inputs const base = KeyMember();
    std::uint64_t const key = KeyOf(base, &index);
    Check(key == KeyOf(base, &index), "the key is a function of the inputs");
    for (Edit const& walk : Walks())
    {
        Inputs moved = base;
        walk.apply(moved);
        Check(KeyOf(moved, &index) == key, "no new plan for " + walk.what);
    }
    for (Edit const& mark : Marks())
    {
        Inputs marked = base;
        Check(mark.apply(marked) && KeyOf(marked, &index) != key, "a new plan for " + mark.what);
    }
    Inputs credited = base;
    credited.snapshot.quests[0].counters[0] = 5;
    Inputs finished = credited;
    finished.snapshot.quests[0].counters[0] = 7;
    Check(KeyOf(credited, &index) == KeyOf(finished, &index), "credits past a done objective ask nothing");
    Check(KeyOf(credited, nullptr) == KeyOf(base, nullptr), "without the index a quest counts by its state alone");
    Check(KeyOf(base, &index) != KeyOf(base, nullptr), "the index's view is part of the key");
}

// Invariant 7: every change of a member that is walking or a credit short of its objective leaves the key, every
// change the plan reads changes it, over generated members, in any order and any number at once
void KeySearch()
{
    QuestIndex index;
    index.quests = {Record(100, 5, 3), Record(200, 2, 1)};
    std::mt19937 random{SEED + 7};
    auto const number = [&random](std::uint32_t low, std::uint32_t high)
    { return std::uniform_int_distribution<std::uint32_t>(low, high)(random); };
    std::vector<Edit> const walks = Walks();
    std::vector<Edit> const marks = Marks();
    std::size_t broken = 0;
    std::size_t marked = 0;
    for (int run = 0; run < SEARCHES; ++run)
    {
        Inputs inputs = KeyMember();
        inputs.snapshot.level = static_cast<std::uint8_t>(number(1, 79));
        inputs.snapshot.quests[0].counters[0] = static_cast<std::uint16_t>(number(0, 2));
        Inputs const before = inputs;
        std::uint32_t const steps = number(1, 6);
        bool mark = false;
        for (std::uint32_t step = 0; step < steps; ++step)
        {
            if (number(0, 3))
                walks[number(0, static_cast<std::uint32_t>(walks.size()) - 1)].apply(inputs);
            else
                mark |= marks[number(0, static_cast<std::uint32_t>(marks.size()) - 1)].apply(inputs);
        }
        marked += mark;
        broken += (KeyOf(inputs, &index) != KeyOf(before, &index)) != mark;
    }
    Check(!broken, "walks and open counters keep the key, what the plan reads changes it");
    Check(marked > SEARCHES / 4 && marked < SEARCHES, "the key search mixes both");
    std::printf("key search: %d runs, %zu marked, %zu broken\n", SEARCHES, marked, broken);
}

// Invariants 8 and 9 over generated groups' events: plans that lead to the held stop or elsewhere (and late plans of a
// stop already over), present and away work, failed orders, ticks, new rosters, at times across the clock's wrap. The
// harness keeps its own 64-bit time
void HoldSearch()
{
    Generator generate;
    std::size_t ends[5]{};
    std::size_t broken[6]{};
    std::size_t refused = 0;
    std::size_t wrapped = 0;
    for (int run = 0; run < SEARCHES; ++run)
    {
        Tuning tuning = run % 2 ? generate.Any() : Tuning{};
        tuning.WaitSeconds = std::min<std::uint32_t>(tuning.WaitSeconds, 600);
        std::uint64_t clock = run % 3 ? generate.Number(0, 1000000) : 0xffffffffull - generate.Number(0, 4000000);
        Hold hold;
        std::uint64_t begun = 0;
        std::uint64_t span = 0;
        std::optional<std::uint64_t> waitBegun;
        std::uint32_t lastEnded = 0;
        bool lastHere = false;
        bool lastPresent = false;
        bool lastAway = false;
        for (int event = 0; event < HOLD_EVENTS; ++event)
        {
            std::uint32_t const step = generate.Number(0, 9);
            clock += step < 6 ? generate.Number(0, 30000) : step < 9 ? generate.Number(0, 400000) : 3600000;
            std::uint32_t const now = static_cast<std::uint32_t>(clock);
            std::uint32_t const held = hold.Held().node;
            std::uint32_t const kind = generate.Number(0, 19);
            Hold::Change change;
            bool planned = false;
            bool failedHere = false;
            if (kind < 10)
            {
                std::uint32_t const pick = generate.Number(0, NODES + 2);
                // A late plan: the stop just over leads it, as a job asked before the end
                std::uint32_t const node = pick == NODES + 1 ? lastEnded : pick == NODES + 2 ? held : pick;
                QuestOrder const order = Order(node, static_cast<float>(generate.Number(0, 40)) / 2.0f,
                                               static_cast<float>(generate.Number(0, 40)) / 2.0f);
                bool const none = !generate.Number(0, 15);
                lastPresent = generate.Number(0, 2) != 0;
                lastAway = generate.Number(0, 1) != 0;
                lastHere = !none && held && node == held;
                refused += !none && node && node == hold.Left() && !held;
                change = hold.Plan(none ? nullptr : &order, lastPresent, lastAway, now, tuning);
                planned = true;
            }
            else if (kind < 13)
            {
                std::uint32_t const node = generate.Number(0, 1) ? held : generate.Number(1, NODES);
                failedHere = held && node == held;
                change = hold.Failed(node, now, tuning);
            }
            else if (kind < 19)
                change = hold.Tick(now, tuning);
            else
            {
                hold.Reset();
                lastEnded = 0;
                continue;
            }

            if (change.ended != StopEnd::None)
            {
                ++ends[static_cast<int>(change.ended)];
                std::uint64_t const elapsed = clock - begun;
                // 8: every stop ends within its bound, and no reason before its time
                broken[0] += change.ended == StopEnd::Bound && elapsed < span;
                broken[0] += change.ended == StopEnd::Waited &&
                             (!waitBegun || clock - *waitBegun < tuning.WaitSeconds * 1000ull);
                broken[1] += change.ended == StopEnd::Failed && !failedHere;
                broken[1] += change.ended == StopEnd::Done && planned && lastHere && (lastPresent || lastAway);
                broken[1] += change.endedNode != held;
                lastEnded = change.endedNode;
                waitBegun.reset();
                wrapped += (begun >> 32) != (clock >> 32);
            }
            // An empty plan reopens the stop left: only with nothing held, no end in the same change and nothing left
            broken[2] += change.reopened && (hold.Left() || hold.Held().Held() || change.ended != StopEnd::None);
            if (change.reopened)
                lastEnded = 0;
            if (change.taken)
            {
                // 9: a stop that is over is not the next stop held
                broken[2] += !hold.Held().node || hold.Held().node == lastEnded || hold.Held().node == change.endedNode;
                begun = clock;
                span = hold.Held().boundMs - hold.Held().begunMs;
                waitBegun.reset();
            }
            broken[3] += !change.taken && hold.Held().node != (change.ended != StopEnd::None ? 0 : held);
            if (hold.Held().Held())
            {
                // 8: held now means within its bound, and a wait within WaitSeconds
                broken[4] += clock - begun >= span;
                if (hold.WaitFromMs() && !waitBegun)
                    waitBegun = clock;
                if (!hold.WaitFromMs())
                    waitBegun.reset();
                // A wait begun at the clock's 0 is stamped 1: one millisecond late at most
                broken[4] += waitBegun && clock - *waitBegun > tuning.WaitSeconds * 1000ull;
            }
            // StopOver's done and waited are WS13b's moving on: nobody present has work there, and nobody away has
            // any or the wait lasted WaitSeconds
            bool const work = generate.Number(0, 1) != 0;
            bool const away = generate.Number(0, 1) != 0;
            std::uint32_t const waited = generate.Number(0, 1200);
            StopEnd const over =
                StopOver({QuestOrderWord::Field, 1, 0, 0xffffffffu}, {work, away, false, waited}, 0, tuning);
            broken[5] += (over == StopEnd::Done || over == StopEnd::Waited) !=
                         (!work && (!away || waited >= tuning.WaitSeconds));
        }
    }

    Check(!broken[0], "every stop ends within its bound, a wait within WaitSeconds, no reason early");
    Check(!broken[1], "each end has its cause: a failed order there, nobody's work there, the held stop");
    Check(!broken[2], "a stop that is over is not the next stop held");
    Check(!broken[3], "a stop is held until it is over");
    Check(!broken[4], "no held stop outlives its bound, no wait its WaitSeconds");
    Check(!broken[5], "done and waited are the moving on of WS13b's wait");
    Check(ends[1] && ends[2] && ends[3] && ends[4] && refused && wrapped,
          "the search ends stops by every reason, refuses late plans and crosses the clock's wrap");
    std::printf(
        "hold search: %d runs, ends done %zu failed %zu waited %zu bound %zu, late plans refused %zu, wraps %zu\n",
        SEARCHES, ends[1], ends[2], ends[3], ends[4], refused, wrapped);
}
}  // namespace

int main()
{
    Table();
    Search();
    HeldStop();
    KeyStable();
    KeySearch();
    HoldSearch();
    std::printf("quest-group-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
