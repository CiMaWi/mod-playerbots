/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the fetch before a use (Questing-coverage, QuestFetchRules.h): the index gives a quest whose use
// item only its ItemDrop names an own Item objective at the item's sources, never one for an item the bot holds from
// the taking on or that nothing drops; the use waits for it in the executor's step and in the planner's needs; the
// fetch closes when the bot holds the item or its use is met, and opens again when a use spent the item before that
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "QuestExecRules.h"
#include "QuestFetchRules.h"
#include "QuestFields.h"
#include "QuestIndex.h"

using namespace Planner;

namespace
{
constexpr std::uint32_t MAP = 530;
constexpr std::uint32_t QUEST = 1;
constexpr std::uint32_t TARGET = 100;  // the creature the use credits
constexpr std::uint32_t DROPPER = 200;
constexpr std::uint32_t ITEM = 300;
constexpr std::uint32_t SPELL = 400;
constexpr std::uint8_t ALLIANCE = 0;
constexpr std::int32_t FETCH = POI_FIRST_FETCH + 1;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL: %s\n", what.c_str());
}

// A kill goal the item's spell credits at the target's hit. `slot`: where the item comes from; `dropped`: whether a
// creature drops it
QuestIndex Build(std::int32_t slot, bool dropped, bool required = false)
{
    QuestGather in;
    QuestRecord quest;
    quest.id = QUEST;
    quest.level = 10;
    quest.minLevel = 8;
    quest.xpBase = 100;
    quest.objectives.push_back({ObjectiveKind::Kill, TARGET, 3, 0, {}});
    if (required)
        quest.objectives.push_back({ObjectiveKind::Item, ITEM, 1, POI_FIRST_ITEM, {}});
    in.quests.push_back(quest);
    in.targets.push_back({TARGET, false, MAP, 100.0f, 100.0f, 5.0f});
    UseSpell spell;
    spell.spellId = SPELL;
    spell.targets = UseTarget::UNIT;
    in.uses.spells.push_back(spell);
    UseItem item{QUEST, ITEM, SPELL, {}, slot, required};
    in.uses.items.push_back(item);
    in.uses.hitCredits.push_back({SPELL, TARGET, false, false, TARGET});
    if (dropped)
    {
        LootRow row;
        row.lootId = DROPPER;
        row.item = ITEM;
        row.chance = 100.0f;
        row.questRequired = true;
        in.sources.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(row);
        in.sources.owners.push_back({SourceKind::Corpse, DROPPER, DROPPER});
        in.sources.spawns.push_back({DROPPER, false, MAP, 900.0f, 100.0f, 5.0f});
    }
    return QuestIndex::Build(std::move(in));
}

QuestExec::Step Next(QuestRecord const& quest, bool holds, bool met)
{
    auto const log = [met](std::int32_t slot) { return slot == 0 && !met; };
    auto const open = [&](std::int32_t slot)
    { return QuestFetch::IsFetch(slot) ? QuestFetch::ToFetch(quest, slot, holds, log) : log(slot); };
    return QuestExec::Next(
        quest, {true, false}, open, MAP, 100.0f, 100.0f, ALLIANCE, [](std::uint16_t, std::uint16_t) { return true; },
        {}, {}, [](std::vector<QuestExec::Candidate> const&) { return -1; });
}

void Dropped()
{
    QuestIndex const index = Build(FETCH, true);
    QuestRecord const& quest = *index.Find(QUEST);
    Check(quest.objectives.size() >= 2 && quest.objectives[1].poiIndex == FETCH &&
              quest.objectives[1].kind == ObjectiveKind::Item && quest.objectives[1].target == ITEM &&
              !quest.objectives[1].areas.empty() && quest.objectives[0].needs == FETCH,
          "a dropped use item is an own objective and the use needs it");
    Check(QuestFetch::HasFetch(quest), "the quest has a fetch");
    QuestExec::Step const first = Next(quest, false, false);
    Check(first.act == QuestExec::Act::Work && first.work == QuestExec::Work::Loot && first.objective == 1,
          "without the item the drop is the step, though the target is nearer");
    QuestExec::Step const then = Next(quest, true, false);
    Check(then.act == QuestExec::Act::Work && then.work == QuestExec::Work::Use && then.objective == 0,
          "with the item the use is the step");
    Check(Next(quest, false, true).act != QuestExec::Act::Work, "a met use fetches nothing more");
    Check(QuestExec::FirstRefusal(quest, ALLIANCE).act != QuestExec::Act::Refused, "the feed may offer the quest");

    QuestSlot slot;
    slot.quest = QUEST;
    auto const needs = [&]
    {
        std::vector<QuestSlot> const log{slot};
        return QuestFields::Needs(index, log, ALLIANCE, QuestFields::Pricing{.level = 10}, 1, {});
    };
    std::vector<QuestFields::Need> const before = needs();
    Check(before.size() == 1 && before[0].objective == 1 && before[0].kind == QuestFields::NeedKind::Loot,
          "the planner's only need is the drop");
    slot.items[QUEST_ITEMS + QuestFetch::DropOf(FETCH)] = 1;
    std::vector<QuestFields::Need> const after = needs();
    Check(after.size() == 1 && after[0].objective == 0 && after[0].kind == QuestFields::NeedKind::Use,
          "and then the use");
}

void Others()
{
    QuestIndex const started = Build(POI_NONE, true);
    Check(!QuestFetch::HasFetch(*started.Find(QUEST)) && started.Find(QUEST)->objectives[0].needs == POI_NONE,
          "the start item is not fetched");
    QuestIndex const nowhere = Build(FETCH, false);
    Check(!QuestFetch::HasFetch(*nowhere.Find(QUEST)) && nowhere.Find(QUEST)->objectives[0].needs == POI_NONE,
          "an item nothing drops is not waited for");
    QuestIndex const required = Build(POI_FIRST_ITEM, true, true);
    QuestRecord const& quest = *required.Find(QUEST);
    Check(!QuestFetch::HasFetch(quest) && quest.objectives[0].use == UseHow::Item &&
              quest.objectives[0].needs == POI_FIRST_ITEM,
          "a required item whose use credits is its own objective already, and the use needs it");
}
}  // namespace

int main()
{
    Dropped();
    Others();
    std::printf("quest-fetch: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
