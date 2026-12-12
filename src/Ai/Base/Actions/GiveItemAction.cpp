/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GiveItemAction.h"

#include "EventLogFormat.h"
#include "PartyMemberWithoutItemValue.h"
#include "Playerbots.h"
#include "WorldLog.h"

bool GiveItemAction::Execute(Event /*event*/)
{
    Unit* target = GetTarget();
    Player* receiver = target ? target->ToPlayer() : nullptr;
    if (!receiver)
        return false;

    Item* give = nullptr;
    ItemPosCountVec dest;
    for (Item* item : Handout::Stacks(botAI, kind))
    {
        ItemPosCountVec room;
        if ((give && item->GetCount() <= give->GetCount()) ||
            receiver->CanUseItem(item->GetTemplate()) != EQUIP_ERR_OK ||
            receiver->CanStoreItem(NULL_BAG, NULL_SLOT, room, item, false) != EQUIP_ERR_OK)
            continue;

        give = item;
        dest = room;
    }

    if (!give)
        return false;

    // Read before the move: the item may merge into the receiver's own stack and be gone
    uint32 const entry = give->GetEntry();
    float const count = static_cast<float>(give->GetCount());

    bot->MoveItemFromInventory(give->GetBagSlot(), give->GetSlot(), true);
    give->SetOwnerGUID(receiver->GetGUID());
    receiver->MoveItemToInventory(dest, give, true);

    WorldLog::Decision(receiver, WorldLogFormat::DecisionKind::Upkeep, "given", "conjured", count,
                       {{kind == Planner::UpkeepStock::Food ? "food" : "water", count}}, entry);
    return true;
}

bool GiveItemAction::isUseful() { return GetTarget() != nullptr; }

Unit* GiveFoodAction::GetTarget() { return AI_VALUE(Unit*, "party member without food"); }

Unit* GiveWaterAction::GetTarget() { return AI_VALUE(Unit*, "party member without water"); }
