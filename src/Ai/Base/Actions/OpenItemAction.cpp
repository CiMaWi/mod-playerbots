/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "OpenItemAction.h"
#include "AiObjectContext.h"
#include "ItemTemplate.h"
#include "LootObjectStack.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "WorldPacket.h"

// PlayerbotAI::FindOpenJunkItem is defined here, beside its one caller, and not in PlayerbotAI.cpp (upstream #3058
// has it there): that file is at its size ceiling (consolidation CS16)
namespace
{
    // Items like clams loot via an on-use SPELL_EFFECT_CREATE_RANDOM_ITEM spell, not ITEM_FLAG_HAS_LOOT.
    bool IsCreateRandomItemSpell(uint32 spellId)
    {
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo || spellInfo->Effects[0].Effect != SPELL_EFFECT_CREATE_RANDOM_ITEM)
            return false;

        return spellInfo->TargetCreatureType == 0 && spellInfo->RequiresSpellFocus == 0 &&
               spellInfo->CasterAuraState == 0 && spellInfo->TargetAuraState == 0 && spellInfo->MaxLevel == 0 &&
               spellInfo->BaseLevel == 0;
    }
}

Item* PlayerbotAI::FindOpenJunkItem() const
{
    return FindItemInInventory(
        [](ItemTemplate const* itemTemplate) -> bool
        {
            // Misc/Junk is accepted for custom content; stock data only matches clams.
            bool const openJunkClass =
                (itemTemplate->Class == ITEM_CLASS_TRADE_GOODS &&
                 itemTemplate->SubClass == ITEM_SUBCLASS_TRADE_GOODS_OTHER) ||
                (itemTemplate->Class == ITEM_CLASS_MISC && itemTemplate->SubClass == ITEM_SUBCLASS_JUNK);
            // UseItemAuto would accept a StartQuest item's quest instead of casting its loot spell.
            if (!openJunkClass || !itemTemplate->HasFlag(ITEM_FLAG_PLAYERCAST) || itemTemplate->StartQuest != 0)
                return false;

            return itemTemplate->Spells[0].SpellId != 0 &&
                   itemTemplate->Spells[0].SpellTrigger == ITEM_SPELLTRIGGER_ON_USE &&
                   IsCreateRandomItemSpell(itemTemplate->Spells[0].SpellId);
        });
}

bool OpenItemAction::Execute(Event /*event*/)
{
    if (Item* item = botAI->FindOpenableItem())
    {
        uint8 bag = item->GetBagSlot();  // Retrieves the bag slot (0 for main inventory)
        uint8 slot = item->GetSlot();    // Retrieves the actual slot inside the bag

        OpenItem(item, bag, slot);
        return true;
    }

    if (Item* item = botAI->FindOpenJunkItem())
        return UseItemAuto(item);

    return false;
}

void OpenItemAction::OpenItem(Item* item, uint8 bag, uint8 slot)
{
    ObjectGuid const itemGuid = item->GetGUID();
    std::ostringstream out;
    out << "Opened item: " << item->GetTemplate()->Name1;

    WorldPacket packet(CMSG_OPEN_ITEM);
    packet << bag << slot;
    bot->GetSession()->HandleOpenItemOpcode(packet);

    // Store the item GUID as the loot target
    LootObject lootObject;
    lootObject.guid = itemGuid;
    botAI->GetAiObjectContext()->GetValue<LootObject>("loot target")->Set(lootObject);

    botAI->TellMaster(out.str());
}
