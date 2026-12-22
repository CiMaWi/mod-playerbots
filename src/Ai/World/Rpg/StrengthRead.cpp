/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StrengthRead.h"

#include <algorithm>
#include <chrono>
#include <memory>

#include "Item.h"
#include "ItemTemplate.h"
#include "PerfMonitor.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "SharedDefines.h"

namespace Strength
{
// StrengthRules.h numbers slots and classes as the core does
static_assert(EQUIPMENT_SLOT_END == EQUIPMENT_SLOTS && EQUIPMENT_SLOT_START == SLOT_HEAD &&
                  EQUIPMENT_SLOT_BODY == SLOT_SHIRT && EQUIPMENT_SLOT_MAINHAND == SLOT_MAIN_HAND &&
                  EQUIPMENT_SLOT_OFFHAND == SLOT_OFF_HAND && EQUIPMENT_SLOT_RANGED == SLOT_RANGED &&
                  EQUIPMENT_SLOT_TABARD == SLOT_TABARD,
              "StrengthRules.h's slots are the core's EQUIPMENT_SLOT_*");
static_assert(::CLASS_HUNTER == CLASS_HUNTER && ::CLASS_PALADIN == CLASS_PALADIN && ::CLASS_PRIEST == CLASS_PRIEST &&
                  ::CLASS_DEATH_KNIGHT == CLASS_DEATH_KNIGHT && ::CLASS_SHAMAN == CLASS_SHAMAN &&
                  ::CLASS_MAGE == CLASS_MAGE && ::CLASS_WARLOCK == CLASS_WARLOCK && ::CLASS_DRUID == CLASS_DRUID,
              "StrengthRules.h's classes are the core's CLASS_*");

GearReading ReadGear(Player* bot)
{
    GearReading reading;
    Gear& gear = reading.gear;
    gear.level = bot->GetLevel();
    gear.playerClass = bot->getClass();
    gear.mainHandFillsOffHand = bot->IsTwoHandUsed();
    std::uint32_t const reference = ReferenceItemLevel(gear.level);
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        if (!proto)
            continue;

        Slot& entry = gear.slots[slot];
        entry.worn = true;
        if (proto->ScalingStatDistribution)
        {
            entry.itemLevel = reference;
            reading.scaling |= 1u << slot;
        }
        else
            entry.itemLevel = proto->ItemLevel;
    }

    reading.lag = GearLag(gear);
    return reading;
}

Reading ReadNow(Player* bot, PlayerbotAI* botAI)
{
    auto const started = std::chrono::steady_clock::now();
    Reading reading;
    Planner::Snapshot const snapshot = Planner::FillSnapshot(bot, 0);
    reading.parts = snapshot.strength;
    reading.slotsCounted = snapshot.strengthSlots;
    std::shared_ptr<Planner::UpkeepIndex const> const index =
        Planner::UpkeepIndexReady() ? Planner::CurrentUpkeepIndex() : nullptr;
    if (index && botAI && UpkeepNeeds::BitsAlign(*index, snapshot))
    {
        CompleteParts(reading.parts,
                      UpkeepNeeds::ComputeNeeds(snapshot, *index, Planner::BotNeedRates(botAI, snapshot)));
        reading.needsRead = true;
    }

    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "strength read"))
        row->Record(static_cast<uint64>(std::max<long long>(us, 0)));
    return reading;
}
}  // namespace Strength
