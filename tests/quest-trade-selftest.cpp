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

void Prices()
{
    Check(Budget(100.0f, 500) == 2000 && Budget(100.0f, -2000) == 0, "the quest's worth: its time and its reward");
    std::vector<Lack> const lacks{{1, 10, 50, 5}, {2, 1, 500, 5}};
    std::vector<Want> const wants = WantsOf(lacks, 2000);
    Check(wants.size() == 2 && wants[0].worthEach == 100 && wants[1].worthEach == 1000,
          "the worth spreads by the prices");
    std::vector<Want> const guessed = WantsOf({{1, 2, 0, 100}, {2, 2, 0, 0}}, 1604);
    Check(guessed.size() == 2 && guessed[0].worthEach == 800 && guessed[1].worthEach == 2,
          "without a price the vendor's payout guides it, and a worthless item still has a worth");
    Check(WantsOf(lacks, 0).empty() && WantsOf({}, 100).empty(), "nothing to pay with or to buy: no want");
    std::uint64_t total = 0;
    for (Want const& want : WantsOf({{1, 7, 13, 0}, {2, 3, 0, 9}, {3, 20, 1, 0}}, 999))
        total += want.worthEach * want.units;
    Check(total <= 999, "all units together never cost more than the quest is worth");
}

void Taking()
{
    std::vector<Lack> const lacks{{1, 10, 50, 5}};
    Check(Takes({}, 0, 0, 9), "a quest whose items the bot holds is taken");
    Check(Takes(lacks, 500, 500, 0), "one that it can pay too");
    Check(!Takes(lacks, 499, 500, 0) && !Takes(lacks, 500, 499, 0), "not one above its worth or the purse");
    Check(Takes(lacks, 500, 500, WAITING_MAX - 1) && !Takes(lacks, 500, 500, WAITING_MAX), "only a few wait at once");
    Check(PaysVendors(0, 0) && PaysVendors(50, 100) && !PaysVendors(51, 100),
          "a vendor's items cost half the purse at most");
}
}  // namespace

int main()
{
    Index();
    Prices();
    Taking();
    std::printf("quest-trade: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
