/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "UpkeepGear.h"

#include "LoadoutStore.h"
#include "LoadoutStoreRules.h"
#include "Player.h"
#include "StatsWeightCalculator.h"

namespace UpkeepGear
{
Bodies BodiesOf(Player* bot)
{
    return InOrder(!LoadoutStore::StoredSlots(bot, LoadoutStoreRules::PVP_SET).empty(),
                   LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter()));
}

Item* PieceAt(Player* bot, Body body, uint8 slot)
{
    return Listed<Item>(body, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot),
                        LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot));
}

Item* BesideAt(Player* bot, Body body, uint8 slot)
{
    return Beside<Item>(body, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot),
                        LoadoutStore::StoredItem(bot, LoadoutStoreRules::PVP_SET, slot));
}

void SetUp(StatsWeightCalculator& calculator, Player* bot, Body body)
{
    calculator.SetUpForEquipCompare();
    if (PvpWeights(body, LoadoutStore::WearsPvpSet(bot->GetGUID().GetCounter())))
        calculator.SetPvpSpec(true);
}
}  // namespace UpkeepGear
