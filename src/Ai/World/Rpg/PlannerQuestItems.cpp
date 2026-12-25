/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// How a quest's item is got that no creature or container of the world has (QuestBringRules.h): the vendors that sell
// it, the items that the bot makes in its bags, by putting parts together or by opening a container item, and those
// that players can sell each other

#include <algorithm>
#include <functional>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ConditionMgr.h"
#include "CreatureData.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "ItemTemplate.h"
#include "ObjectMgr.h"
#include "PlannerQuestInternal.h"
#include "QuestBringRules.h"
#include "QuestDef.h"
#include "QuestIndex.h"
#include "ThreadCheck.h"

namespace Planner
{
namespace
{
constexpr float PACKED_CHANCE = 99.9f;  // an item that a container always holds

// The key item of a container's lock; 0 without a lock or a key
uint32 KeyOf(ItemTemplate const& container)
{
    if (LockEntry const* lock = container.LockID ? sLockStore.LookupEntry(container.LockID) : nullptr)
        for (uint32 i = 0; i < MAX_LOCK_CASE; ++i)
            if (lock->Type[i] == LOCK_KEY_ITEM && lock->Index[i])
                return lock->Index[i];
    return 0;
}

// The parts that the world must give, each in its slot: an ItemDrop item's own, else a free one. The item the quest
// gives when it is taken is no part. False when a part finds no slot
bool AddParts(Quest const& quest, std::vector<std::pair<uint32, uint32>> const& wanted, MakeFact& fact)
{
    for (auto const& [item, count] : wanted)
    {
        if (!item || item == quest.GetSrcItemId())
            continue;
        auto const known = std::find_if(fact.parts.begin(), fact.parts.end(),
                                        [id = item](MakePart const& part) { return part.item == id; });
        if (known != fact.parts.end())
        {
            known->count = std::max(known->count, count);
            continue;
        }
        int32 slot = -1;
        for (int32 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT && slot < 0; ++i)
            if (quest.ItemDrop[i] == item)
                slot = POI_FIRST_FETCH + i;
        for (int32 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT && slot < 0; ++i)
            if (!quest.ItemDrop[i] && std::none_of(fact.parts.begin(), fact.parts.end(), [i](MakePart const& part)
                                                   { return part.slot == POI_FIRST_FETCH + i; }))
                slot = POI_FIRST_FETCH + i;
        if (slot < 0)
            return false;
        fact.parts.push_back({slot, item, count});
    }
    return true;
}

// The core counts an item that its use takes up beside the parts of its spell (Spell::CheckItems)
bool TakenUpByUse(uint32 item, uint32 spellId)
{
    ItemTemplate const* const info = sObjectMgr->GetItemTemplate(item);
    return info && std::any_of(std::begin(info->Spells), std::end(info->Spells), [spellId](_Spell const& spell)
                               { return spell.SpellId == static_cast<int32>(spellId) && spell.SpellCharges < 0; });
}

// The item put together by the use of one of the quest's own items, whose spell takes the parts
bool PutTogether(QuestUseGather const& uses, std::vector<UseItem const*> const& items, Quest const& quest,
                 MakeFact& fact)
{
    for (UseItem const* item : items)
    {
        auto const spell = std::find_if(uses.spells.begin(), uses.spells.end(), [item](UseSpell const& candidate)
                                        { return candidate.spellId == item->spellId; });
        if (spell == uses.spells.end() || spell->creates != fact.item || item->itemId == fact.item ||
            spell->reagents.empty() || spell->focusId || !spell->named.empty())
            continue;
        std::vector<std::pair<uint32, uint32>> wanted = spell->reagents;
        auto const self =
            std::find_if(wanted.begin(), wanted.end(), [item](auto const& part) { return part.first == item->itemId; });
        if (self == wanted.end())
            wanted.emplace_back(item->itemId, 1);
        else if (TakenUpByUse(item->itemId, item->spellId))
            ++self->second;
        MakeFact made = fact;
        made.via = item->itemId;
        if (!AddParts(quest, wanted, made))
            continue;
        fact = std::move(made);
        return true;
    }
    return false;
}

// The item in a container that the quest gives or lets the world drop
bool TakenOut(std::unordered_map<uint32, std::vector<uint32>> const& packed, Quest const& quest, MakeFact& fact)
{
    std::vector<uint32> containers{quest.GetSrcItemId()};
    containers.insert(containers.end(), std::begin(quest.ItemDrop), std::end(quest.ItemDrop));
    for (uint32 const container : containers)
    {
        auto const pack = packed.find(container);
        ItemTemplate const* const info = container ? sObjectMgr->GetItemTemplate(container) : nullptr;
        if (!info || pack == packed.end() || !std::binary_search(pack->second.begin(), pack->second.end(), fact.item))
            continue;
        MakeFact made = fact;
        made.via = container;
        made.opens = true;
        made.key = KeyOf(*info);
        if ((info->LockID && !made.key) || !AddParts(quest, {{container, 1}, {made.key, 1}}, made))
            continue;
        fact = std::move(made);
        return true;
    }
    return false;
}
}  // namespace

std::unordered_map<uint32, std::vector<uint32>> PackedItems()
{
    std::unordered_map<uint32, std::vector<uint32>> packed;
    // A group gives one of its rows: its only row is certain, with no chance written too
    if (QueryResult result = WorldDatabase.Query(
            "SELECT Entry, Item FROM item_loot_template l WHERE Reference = 0 AND ((GroupId = 0 AND Chance >= {}) OR "
            "(GroupId > 0 AND (Chance = 0 OR Chance >= {}) AND NOT EXISTS (SELECT 1 FROM item_loot_template o WHERE "
            "o.Entry = l.Entry AND o.GroupId = l.GroupId AND o.Item <> l.Item))) ORDER BY Entry, Item",
            PACKED_CHANCE, PACKED_CHANCE))
        do
        {
            Field* fields = result->Fetch();
            ItemTemplate const* const container = sObjectMgr->GetItemTemplate(fields[0].Get<uint32>());
            if (container && container->HasFlag(ITEM_FLAG_HAS_LOOT))
                packed[container->ItemId].push_back(fields[1].Get<uint32>());
        } while (result->NextRow());
    return packed;
}

void GatherQuestItems(QuestGather& input, std::function<std::uint8_t(uint32)> const& hostileTo)
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::GatherQuestItems");
    std::unordered_map<uint32, std::vector<uint32>> const packed = PackedItems();
    std::unordered_map<uint32, std::vector<UseItem const*>> usesOf;  // by quest
    for (UseItem const& item : input.uses.items)
        usesOf[item.questId].push_back(&item);
    // What lies in the package that a partner quest's other quest gave (QuestRecord::partnerOf) is given too
    for (QuestRecord& record : input.quests)
    {
        Quest const* const served = record.partnerOf ? sObjectMgr->GetQuestTemplate(record.partnerOf) : nullptr;
        auto const pack = served ? packed.find(served->GetSrcItemId()) : packed.end();
        if (pack == packed.end())
            continue;
        for (QuestObjective& objective : record.objectives)
            if (objective.kind == ObjectiveKind::Item &&
                std::binary_search(pack->second.begin(), pack->second.end(), objective.target))
                objective.given = true;
    }
    std::unordered_set<uint32> wanted;
    for (QuestRecord const& record : input.quests)
    {
        Quest const* const quest = sObjectMgr->GetQuestTemplate(record.id);
        for (QuestObjective const& objective : record.objectives)
        {
            if (!quest || objective.kind != ObjectiveKind::Item || objective.given)
                continue;
            wanted.insert(objective.target);
            if (ItemTemplate const* item = sObjectMgr->GetItemTemplate(objective.target);
                item && item->Class != ITEM_CLASS_QUEST &&
                (item->Bonding == NO_BIND || item->Bonding == BIND_WHEN_EQUIPPED || item->Bonding == BIND_WHEN_USE))
                input.traded.insert(objective.target);
            MakeFact fact{.quest = record.id, .item = objective.target};
            if (PutTogether(input.uses, usesOf[record.id], *quest, fact) || TakenOut(packed, *quest, fact))
                input.makes.push_back(std::move(fact));
        }
    }

    std::vector<SellFact> scarce;
    std::unordered_set<uint32> always;
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
    {
        VendorItemData const* const list =
            info.npcflag & UNIT_NPC_FLAG_VENDOR_MASK ? sObjectMgr->GetNpcVendorItemList(entry) : nullptr;
        if (!list)
            continue;
        for (VendorItem const* offer : list->m_items)
        {
            if (!offer || !wanted.count(offer->item) || offer->ExtendedCost ||
                !sConditionMgr->GetConditionsForNpcVendorEvent(entry, offer->item).empty())
                continue;
            (offer->maxcount ? scarce : input.sells).push_back({offer->item, entry, hostileTo(entry)});
            if (!offer->maxcount)
                always.insert(offer->item);
        }
    }
    std::copy_if(scarce.begin(), scarce.end(), std::back_inserter(input.sells),
                 [&always](SellFact const& sell) { return !always.count(sell.item); });
    std::sort(input.sells.begin(), input.sells.end(), [](SellFact const& a, SellFact const& b)
              { return std::pair(a.item, a.vendor) < std::pair(b.item, b.vendor); });
}
}  // namespace Planner
