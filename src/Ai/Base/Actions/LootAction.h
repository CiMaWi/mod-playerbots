/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LOOTACTION_H
#define PLAYERBOTS_LOOTACTION_H

#include "InventoryAction.h"
#include "LootInteraction.h"
#include "MovementActions.h"

class GameObject;
class LootObject;
class PlayerbotAI;
class SpellInfo;
struct ItemTemplate;

namespace Market
{
struct View;
}

// Room in full bags: what is given up is priced one way, for loot, a hand-in and a driver's grant (WF12a, WF.3)
namespace LootRoom
{
// Worth in copper of count of the item by its usage: ItemUsageValue::ItemWorth at its best buyer, a vendor, the
// disenchanting or a listing (none for a soulbound stack). For bots without possessions and for loot the item answer
// calls untouchable; it prices all else in a persistent bot's bags. One market view per computation
uint32 WorthOf(PlayerbotAI* botAI, Market::View const& market, ItemTemplate const* proto, uint32 count, bool soulbound);

// Makes room for one item that must fit: the item worth least goes (a destroyed_for_space row); quest items, upgrades
// and the kept stock stay. True when count of itemId can be stored now; destroyed gets the entry given up, if any
bool MakeRoomFor(PlayerbotAI* botAI, uint32 itemId, uint32 count = 1, uint32* destroyed = nullptr);
}  // namespace LootRoom

class LootAction : public MovementAction
{
public:
    LootAction(PlayerbotAI* botAI) : MovementAction(botAI, "loot") {}

    bool Execute(Event event) override;
    bool isUseful() override;
};

class OpenLootAction : public MovementAction
{
public:
    OpenLootAction(PlayerbotAI* botAI) : MovementAction(botAI, "open loot") {}

    bool Execute(Event event) override;
    LootInteraction::Attempt TryOpen(bool encounter);

private:
    struct InteractionAdapter;
    bool RequestLoot(LootObject& lootObject);
    uint32 GetOpeningSpell(LootObject& lootObject);
    uint32 GetOpeningSpell(LootObject& lootObject, GameObject* go);
    bool CanOpenLock(LootObject& lootObject, SpellInfo const* spellInfo, GameObject* go);
    bool CanOpenLock(uint32 skillId, uint32 reqSkillValue);
};

class StoreLootAction : public InventoryAction
{
public:
    StoreLootAction(PlayerbotAI* botAI) : InventoryAction(botAI, "store loot") {}

    bool Execute(Event event) override;
    static bool IsLootAllowed(uint32 itemid, PlayerbotAI* botAI);
    static void HandOffKeyClaim(Creature* creature);
};

class ReleaseLootAction : public InventoryAction
{
public:
    ReleaseLootAction(PlayerbotAI* botAI) : InventoryAction(botAI, "release loot") {}

    bool Execute(Event event) override;
};

#endif
