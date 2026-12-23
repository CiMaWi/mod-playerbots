/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AmmoFit.h"

#include "Bag.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotFactory.h"
#include "Upkeep.h"
#include "UpkeepRules.h"

namespace
{
ItemTemplate const* WornRanged(Player const* bot)
{
    Item const* const weapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED);
    return weapon ? weapon->GetTemplate() : nullptr;
}
}  // namespace

uint32 AmmoFit::KindOf(ItemTemplate const* weapon)
{
    if (!weapon || weapon->Class != ITEM_CLASS_WEAPON)
        return 0;

    switch (weapon->SubClass)
    {
        case ITEM_SUBCLASS_WEAPON_GUN:
            return ITEM_SUBCLASS_BULLET;
        case ITEM_SUBCLASS_WEAPON_BOW:
        case ITEM_SUBCLASS_WEAPON_CROSSBOW:
            return ITEM_SUBCLASS_ARROW;
        default:
            return 0;
    }
}

bool AmmoFit::Selected(Player const* bot, ItemTemplate const* weapon)
{
    uint32 const kind = KindOf(weapon);
    if (!kind)
        return true;

    uint32 const selected = bot->GetUInt32Value(PLAYER_AMMO_ID);
    ItemTemplate const* const ammo = selected ? sObjectMgr->GetItemTemplate(selected) : nullptr;
    return ammo && ammo->Class == ITEM_CLASS_PROJECTILE && ammo->SubClass == kind && bot->HasItemCount(selected, 1);
}

uint32 AmmoFit::Carried(Player* bot, uint32 kind)
{
    uint32 best = 0;
    float bestDamage = -1.0f;
    auto const weigh = [&](Item const* item)
    {
        ItemTemplate const* const ammo = item ? item->GetTemplate() : nullptr;
        if (!ammo || ammo->Class != ITEM_CLASS_PROJECTILE || ammo->SubClass != kind)
            return;

        float const damage = ammo->Damage[0].DamageMin + ammo->Damage[0].DamageMax;
        if (damage > bestDamage && bot->CanUseItem(ammo) == EQUIP_ERR_OK)
        {
            best = ammo->ItemId;
            bestDamage = damage;
        }
    };

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        weigh(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* const bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                weigh(bag->GetItemByPos(static_cast<uint8>(slot)));
    return best;
}

bool AmmoFit::CanFire(Player* bot, ItemTemplate const* weapon)
{
    uint32 const kind = KindOf(weapon);
    return !kind || Selected(bot, weapon) || Carried(bot, kind) || Upkeep::Granted(bot, UpkeepKind::Ammo);
}

bool AmmoFit::Disarms(Player* bot, ItemTemplate const* weapon)
{
    ItemTemplate const* const worn = WornRanged(bot);
    return bot->getClass() == CLASS_HUNTER && KindOf(weapon) && worn && KindOf(worn) != KindOf(weapon) &&
           !CanFire(bot, weapon) && CanFire(bot, worn);
}

void AmmoFit::Fit(Player* bot)
{
    ItemTemplate const* const worn = WornRanged(bot);
    if (Selected(bot, worn))
        return;

    if (uint32 const carried = Carried(bot, KindOf(worn)))
        bot->SetAmmo(carried);
    else if (Upkeep::Granted(bot, UpkeepKind::Ammo))
        PlayerbotFactory(bot, bot->GetLevel()).InitAmmo();
}
