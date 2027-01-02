/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the quest items only other players have (questing-coverage, QuestTradeRules.h): the index marks an
// item objective as traded when players can sell the item and nothing else gives it, the executor supports it without
// a place, and the planner takes no need from it; the quest's worth in gold spreads over the missing units by their
// prices and never beyond it; the bot takes a quest whose items it holds or can pay, and only a few that wait
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "QuestExecRules.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestLogRules.h"
#include "QuestTakeRules.h"
#include "QuestTradeRules.h"

using namespace Planner;
using namespace Planner::QuestTrade;

namespace
{
constexpr std::uint8_t ALLIANCE = 0;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL: %s\n", what.c_str());
}

// Quest 1 wants a traded item; 2 one that nobody can sell; 3 a traded one that a creature drops; 4 a traded one that a
// vendor has; 5 a traded one and a kill
QuestIndex Build()
{
    QuestGather in;
    for (std::uint32_t id = 1; id <= 5; ++id)
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        quest.xpBase = 1000;
        quest.objectives.push_back({ObjectiveKind::Item, 100 + id, 4, POI_FIRST_ITEM, {}});
        if (id == 5)
            quest.objectives.push_back({ObjectiveKind::Kill, 900, 3, 0, {}});
        in.quests.push_back(quest);
        if (id != 2)
            in.traded.insert(100 + id);
    }
    LootRow row;
    row.lootId = row.item = 103;
    row.chance = 50.0f;
    in.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(row);
    in.sources.owners.push_back({SourceKind::Corpse, 103, 800});
    in.sources.spawns.push_back({800, false, 0, 10.0f, 10.0f, 10.0f});
    in.sells.push_back({104, 700, 0});
    in.targets.push_back({700, false, 0, 20.0f, 10.0f, 10.0f});
    in.targets.push_back({900, false, 0, 30.0f, 10.0f, 10.0f});
    return QuestIndex::Build(std::move(in));
}

void Index()
{
    QuestIndex const index = Build();
    auto const of = [&index](std::uint32_t quest) -> QuestObjective const& { return index.Find(quest)->objectives[0]; };
    Check(of(1).trade && QuestExec::WorkOf(of(1)) == QuestExec::Work::Trade && HasTrade(*index.Find(1)),
          "an item only players have is a trade");
    Check(QuestExec::FirstRefusal(*index.Find(1), ALLIANCE).act != QuestExec::Act::Refused, "it refuses no quest");
    Check(!of(2).trade && QuestExec::FirstRefusal(*index.Find(2), ALLIANCE).act == QuestExec::Act::Refused,
          "one that nobody can sell stays refused");
    Check(!of(3).trade && QuestExec::WorkOf(of(3)) == QuestExec::Work::Loot, "one that a creature drops is looted");
    Check(!of(4).trade && of(4).bring.how == BringHow::Buy, "one that a vendor always has is bought there");

    auto const needs = [&index](std::uint32_t quest)
    {
        QuestSlot slot;
        slot.quest = quest;
        std::vector<QuestSlot> const log{slot};
        return QuestFields::Needs(index, log, ALLIANCE, QuestFields::Pricing{.level = 20}, 1, {});
    };
    Check(needs(1).empty(), "the route has no need for it");
    Check(needs(5).size() == 1 && needs(5)[0].kind == QuestFields::NeedKind::Kill,
          "the quest's other work goes on beside it");
}

// Quest 10 asks for what the repeatable quest 11 pays while it is in the log, and for an item a creature drops, which
// 12 pays too
void Partners()
{
    QuestGather in;
    for (std::uint32_t const id : {10u, 11u, 12u})
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        quest.objectives.push_back({ObjectiveKind::Item, id == 10 ? 110u : 103u, 2, POI_FIRST_ITEM, {}});
        if (id == 10)
        {
            quest.xpBase = 1000;
            quest.objectives.push_back({ObjectiveKind::Item, 103, 1, POI_FIRST_ITEM + 1, {}});
        }
        else
        {
            quest.flags = QuestFlag::REPEATABLE;
            quest.prev = -10;
            quest.partnerOf = 10;
            quest.partnerItem = id == 11 ? 110 : 103;
        }
        in.quests.push_back(quest);
    }
    LootRow row;
    row.lootId = row.item = 103;
    row.chance = 50.0f;
    in.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(row);
    in.sources.owners.push_back({SourceKind::Corpse, 103, 800});
    in.sources.spawns.push_back({800, false, 0, 10.0f, 10.0f, 10.0f});
    in.traded.insert(110);
    QuestIndex const index = QuestIndex::Build(std::move(in));
    QuestRecord const& served = *index.Find(10);
    QuestRecord const& partner = *index.Find(11);
    Check(served.objectives[0].partner == 11 && QuestExec::WorkOf(served.objectives[0]) == QuestExec::Work::Partner &&
              QuestExec::FirstRefusal(served, ALLIANCE).act != QuestExec::Act::Refused,
          "an item a partner quest pays refuses no quest");
    Check(!served.objectives[1].partner && !index.Find(12)->partnerOf, "one that a creature drops has no partner");

    std::vector<std::uint32_t> const both{10, 11, 12};
    std::vector<std::uint32_t> const log{10};
    std::vector<std::uint32_t> const rewarded{11};
    Take::Facts bot;
    bot.level = 20;
    bot.takeable = both;
    Check(Take::May(partner, bot) == Take::Reason::Repeatable, "a partner is not taken without its quest");
    bot.inLog = log;
    bot.rewarded = rewarded;
    Check(!Take::May(partner, bot), "beside it it is, once more too");
    Check(Take::May(*index.Find(12), bot) == Take::Reason::Repeatable, "another repeatable quest is not");
    Check(partner.Counts() && !index.Find(12)->Counts(), "a partner is worth a quest without experience");
    Check(!QuestLog::OfferOf(partner, true, false).repeats && QuestLog::OfferOf(*index.Find(12), true, false).repeats,
          "the log takes the partner alone");
}

// Quest 301's ender lies dead until item 9001 is used on it, which the repeatable 302 pays; 303 pays it for 304, whose
// ender stands
void RevivedEnders()
{
    QuestGather in;
    for (std::uint32_t const id : {301u, 302u, 303u, 304u})
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 20;
        quest.minLevel = 15;
        if (id == 302 || id == 303)
        {
            quest.flags = QuestFlag::REPEATABLE;
            quest.partnerOf = id == 302 ? 301 : 304;
            quest.partnerItem = 9001;
        }
        in.quests.push_back(quest);
    }
    in.calls = {{304, 9001, 1105, false, true}, {301, 9001, 1106, false, true, true}};
    QuestIndex const idx = QuestIndex::Build(in);
    Check(idx.Find(302)->partnerOf == 301 && !idx.Find(303)->partnerOf,
          "a quest that pays the reviving item stays the partner of the quest it is for");
    auto const lacks = [&idx](std::uint32_t quest, bool held)
    { return idx.LacksReviver(quest, [held](std::uint32_t item) { return held && item == 9001; }); };
    Check(lacks(301, false) && !lacks(301, true), "the hand-in at a dead ender waits for the item alone");
    Check(!lacks(304, false) && !lacks(302, false), "a quest whose ender stands, or is called, waits for none");
    Check(idx.CallsEnder(301, 9001) && idx.CallsEnder(304, 9001) && !idx.CallsEnder(301, 9002) &&
              !idx.CallsEnder(302, 9001),
          "the item that brings an ender is the quest's own");
    std::vector<std::uint32_t> const takeable{302};
    std::vector<std::uint32_t> const log{301};
    Take::Facts bot;
    bot.level = 20;
    bot.takeable = takeable;
    Check(Take::May(*idx.Find(302), bot) == Take::Reason::Repeatable, "the paying quest is not taken by itself");
    bot.inLog = log;
    Check(!Take::May(*idx.Find(302), bot), "beside the quest that needs its item it is");
}

// Quest 20 asks for two items that creature 700 hands out in its talk; 801 drops the second too
void HandedOut()
{
    QuestGather in;
    QuestRecord quest;
    quest.id = 20;
    quest.objectives.push_back({ObjectiveKind::Item, 120, 2, POI_FIRST_ITEM, {}});
    quest.objectives.push_back({ObjectiveKind::Item, 121, 2, POI_FIRST_ITEM + 1, {}});
    for (QuestObjective& objective : quest.objectives)
        objective.talk = {TalkHow::Hello, 0, 0, 3, 700};
    in.quests.push_back(quest);
    LootRow row;
    row.lootId = row.item = 121;
    row.chance = 50.0f;
    in.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(row);
    in.sources.owners.push_back({SourceKind::Corpse, 121, 801});
    in.sources.spawns.push_back({801, false, 0, 10.0f, 10.0f, 10.0f});
    in.targets.push_back({700, false, 0, 40.0f, 10.0f, 10.0f});
    QuestIndex const index = QuestIndex::Build(std::move(in));
    std::vector<QuestObjective> const& items = index.Find(20)->objectives;
    Check(QuestExec::WorkOf(items[0], ALLIANCE) == QuestExec::Work::Talk && items[0].areas.size() == 1 &&
              items[0].areas[0].x == 40.0f,
          "an item handed out in a talk is asked for at the creature's spawns");
    Check(items[1].talk.how == TalkHow::None && QuestExec::WorkOf(items[1], ALLIANCE) == QuestExec::Work::Loot,
          "one with another source is not");
}

void Prices()
{
    Check(Budget(100.0f, 500) == 2000, "the quest's worth: its time and its reward");
    Check(Budget(100.0f, -2000) == 1500, "a fee takes nothing from what the goods may cost");
    std::vector<Lack> const lacks{{1, 10, 50, 5}, {2, 1, 500, 5}};
    std::vector<Want> const wants = WantsOf(lacks, 2000);
    Check(wants.size() == 2 && wants[0].worthEach == 100 && wants[1].worthEach == 1000,
          "the worth spreads by the prices");
    std::vector<Want> const guessed = WantsOf({{1, 2, 0, 100}, {2, 2, 0, 0}}, 1604);
    Check(guessed.size() == 2 && guessed[0].worthEach == 800 && guessed[1].worthEach == 2,
          "without a price the vendor's payout guides it, and a worthless item still has a worth");
    // Quest 9122 with its crystals held, the shard (a vendor pays nothing for it, its template's price is 6 gold)
    // lacking and never seen at the auction
    Lack const shard{20725, 1, 0, PayoutOf(0, 60000)};
    std::vector<Want> const unseen = WantsOf({shard}, 120000, 110000);
    Check(unseen.size() == 1 && unseen[0].worthEach == 65454,
          "an item no vendor pays for weighs its template's price, not a copper");
    Check(!Takes({shard}, 59999, 100000, 0, 0) && Takes({shard}, 60000, 100000, 0, 0),
          "so the quest is not taken as if it were free");
    Check(PayoutOf(70, 60000) == 70 && PayoutOf(0, 0) == 0, "a vendor's own payout stands");
    Check(WantsOf(lacks, 0).empty() && WantsOf({}, 100).empty(), "nothing to pay with or to buy: no want");
    Check(WantsOf({{1, 1, 100, 0}}, 1000, 1000)[0].worthEach == 100,
          "the last unit gets its part, not the whole budget");
    Check(WantsOf({{1, 2, 100, 0}}, 300, 1000)[0].worthEach == 100, "a rest that fits the budget gets its price");
    std::uint64_t total = 0;
    for (Want const& want : WantsOf({{1, 7, 13, 0}, {2, 3, 0, 9}, {3, 20, 1, 0}}, 999))
        total += want.worthEach * want.units;
    Check(total <= 999, "all units together never cost more than the quest is worth");
}

void Lacking()
{
    Check(UnitsLacking(4, 4, 4, 0) == 4, "an item held only for a guild order is lacking (ED11a)");
    Check(UnitsLacking(4, 6, 4, 0) == 2 && UnitsLacking(4, 4, 0, 0) == 0 && UnitsLacking(4, 4, 4, 3) == 1,
          "the units beyond the order's and those in the mail count");
    Check(UnitsLacking(4, 2, 5, 1) == 3 && UnitsLacking(4, 0, 0, 9) == 0, "an order for more than the bags hold");
}

void Taking()
{
    std::vector<Lack> const lacks{{1, 10, 50, 5}};
    Check(Takes({}, 0, 0, 0, 9), "a quest whose items the bot holds is taken");
    Check(Takes(lacks, 500, 500, 0, 0), "one that it can pay too");
    Check(!Takes(lacks, 499, 500, 0, 0) && !Takes(lacks, 500, 499, 0, 0), "not one above its worth or the purse");
    Check(Takes(lacks, 500, 500, 0, WAITING_MAX - 1) && !Takes(lacks, 500, 500, 0, WAITING_MAX),
          "only a few wait at once");
    Check(Takes(lacks, 500, 2500, 2000, 0), "the fee does not lower what the goods may cost");
    Check(!Takes(lacks, 500, 2499, 2000, 0), "but the purse holds the goods beside the fee");
    Check(Takes({}, 0, 2000, 2000, 0) && !Takes({}, 0, 1999, 2000, 0), "a fee the bot cannot pay, goods held or not");
    Check(PaysVendors(0, 0) && PaysVendors(50, 100) && !PaysVendors(51, 100),
          "a vendor's items cost half the purse at most");
    Check(Spares(0, 0, 4) && Spares(14, 10, 4), "a quest takes what the skill path does not use");
    Check(!Spares(13, 10, 4) && !Spares(0, 1, 1), "but no unit the path uses for something else");
}
}  // namespace

int main()
{
    Index();
    Partners();
    RevivedEnders();
    HandedOut();
    Prices();
    Lacking();
    Taking();
    std::printf("quest-trade: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
