/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LootAction.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "BankRulesInput.h"
#include "BotMotion.h"
#include "BroadcastHelper.h"
#include "ChatHelper.h"
#include "CheckMountStateAction.h"
#include "CompanyRules.h"
#include "Event.h"
#include "EventLog.h"
#include "FoodActions.h"
#include "GatherPassBy.h"
#include "GatherRules.h"
#include "Group.h"
#include "GuildMgr.h"
#include "InventorySlots.h"
#include "ItemAnswerLive.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "LootObjectStack.h"
#include "LootStrategyValue.h"
#include "MarketRules.h"
#include "MountRules.h"
#include "NewRpgDoGather.h"
#include "PlannerService.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotSpellRepository.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"
#include "RoomCandidates.h"
#include "ServerFacade.h"
#include "SkillPathLive.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TravelLegRules.h"
#include "UseItemAction.h"
#include "WorldLog.h"

uint32 LootRoom::WorthOf(PlayerbotAI* botAI, Market::View const& market, ItemTemplate const* proto, uint32 count,
                         bool soulbound)
{
    Player* bot = botAI->GetBot();
    // Not the item answer's word: that a carried unit is kept does not make one more of it priceless
    ItemUsage const usage = ItemUsageValue::WithoutAnswer(botAI, std::to_string(proto->ItemId));
    // The best buyer besides the vendor: the disenchanting, or a listing (dungeons WF12a)
    uint32 const disenchant =
        usage == ITEM_USAGE_DISENCHANT ? ItemUsageValue::DisenchantOutletOf(botAI, proto).worthEach : 0;
    uint32 const listing = soulbound ? 0 : Planner::MarketProceeds(market, proto->ItemId);
    return ItemUsageValue::ItemWorth(proto, usage, count, BankMail::CarriedWorthEach(botAI, proto->ItemId),
                                     ItemUse::DemandWorthEach(botAI, proto->ItemId), std::max(disenchant, listing));
}

namespace
{
// From the autostore requests to the bot's next check (questing WQ55)
constexpr uint32 LOOT_TAKE_MS = 300;

// An object worked several times (a vein, a herb, a fishing pool): what a use left in it says nothing about the next
bool WorkedAgain(PlayerbotAI* botAI, ObjectGuid guid)
{
    GameObject* const object = guid.IsGameObject() ? botAI->GetGameObject(guid) : nullptr;
    if (!object)
        return false;
    if (object->GetGoType() == GAMEOBJECT_TYPE_FISHINGHOLE)
        return true;

    LockEntry const* const lock = sLockStore.LookupEntry(object->GetGOInfo()->GetLockId());
    if (!lock)
        return false;
    for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
    {
        if (lock->Type[i] != LOCK_KEY_SKILL)
            continue;
        uint32 const skill = SkillByLockType(LockType(lock->Index[i]));
        if (skill == SKILL_MINING || skill == SKILL_HERBALISM)
            return true;
    }
    return false;
}

// Slots the stored loot newly takes; merging into a stack takes none
float NewSlotsFor(Player* bot, ItemPosCountVec const& dest)
{
    float slots = 0.0f;
    for (ItemPosCount const& position : dest)
        if (!bot->GetItemByPos(position.pos))
            slots += 1.0f;

    return slots;
}

// Full bags of a persistent bot: the lowest-worth item in a general slot it may give up (an index into items) and the
// make-room rule's input for it, the loot's worth not yet set; NO_VICTIM when it keeps every item or destroys nothing.
// reader: CarriedCandidates'
int32 FindVictim(PlayerbotAI* botAI, std::vector<Item*>& items, WorldTravel::DestroyForSpaceInput& input,
                 ItemAnswer::LiveReader* reader = nullptr)
{
    if (!TestConstraints::DestroysForSpace(botAI->testConstraints))
        return WorldTravel::NO_VICTIM;

    WorldTravel::RoomCandidates carried = WorldTravel::CarriedCandidates(botAI, reader);
    int32 const victim = WorldTravel::LowestWorthVictim(carried.stacks);
    if (victim == WorldTravel::NO_VICTIM)
        return victim;

    input.VictimWorth = carried.stacks[victim].Worth;
    items = std::move(carried.items);
    return victim;
}

// Destroys the item given up for room: a destroyed_for_space row and the lost worth
void DestroyVictim(PlayerbotAI* botAI, AiObjectContext* context, Item* item, uint32 worth)
{
    Player* bot = botAI->GetBot();
    WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();

    uint32 const itemId = item->GetEntry();
    std::ostringstream out;
    out << botAI->GetChatHelper()->FormatItem(item->GetTemplate()) << " destroyed";
    botAI->TellMaster(out);
    // Destroyed units are no use: the use measure does not count them (NE8a)
    uint16 const nonUse = Planner::NonUseKindsOf(botAI, item->GetTemplate());
    uint32 const units = item->GetCount();
    bot->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);
    Planner::NoteNonUse(botAI, nonUse, units);

    EventLog::Emit(bot, EventLog::EventType::Inventory, "destroyed_for_space", itemId, worth);
    WorldTravel::AddLostWorth(measure, getMSTime(), worth);
}

// Full bags of a persistent bot: destroys the lowest-worth item in a general slot when loot worth lootWorth beats it
// (WorldTravel::ShouldDestroyFor) and records an Inventory event; true when a slot was freed. victimWorth: what that
// item is worth, unset when the bot may give up none
bool DestroyForLoot(PlayerbotAI* botAI, AiObjectContext* context, uint32 lootWorth, ItemAnswer::LiveReader& reader,
                    std::optional<uint32>& victimWorth)
{
    std::vector<Item*> items;
    WorldTravel::DestroyForSpaceInput input;
    int32 const victim = FindVictim(botAI, items, input, &reader);
    if (victim == WorldTravel::NO_VICTIM)
        return false;
    victimWorth = input.VictimWorth;
    input.LootWorth = lootWorth;
    if (!WorldTravel::ShouldDestroyFor(input))
        return false;
    DestroyVictim(botAI, context, items[victim], input.VictimWorth);
    return true;
}

// An item left for lack of room: its worth, and the worth of the item the bot could have given up for it (unset: none)
struct LeftLoot
{
    uint32 worth{0};
    std::optional<uint32> victimWorth;
};

// What the loot is worth to a persistent bot against what it carries. Loot no full bag would destroy again has no price
// in the item answer: the item usage says what it is worth (CN.80)
uint32 LootWorth(PlayerbotAI* botAI, ItemAnswer::LiveReader& reader, ItemTemplate const* proto, uint32 count)
{
    if (std::optional<uint32> const answered = WorldTravel::WorthOfLoot(reader, proto->ItemId, count))
        return *answered;
    bool const soulbound = proto->Bonding == BIND_WHEN_PICKED_UP || proto->Bonding == BIND_QUEST_ITEM;
    return LootRoom::WorthOf(botAI, Planner::MarketView(), proto, count, soulbound);
}

// One row of the loot window
struct LootSlot
{
    uint32 item{0};
    uint32 count{0};
    uint8 index{0};  // the core's, the store asks for it
    uint8 type{0};   // LootSlotType

    bool Takeable() const { return type == LOOT_SLOT_TYPE_ALLOW_LOOT || type == LOOT_SLOT_TYPE_OWNER; }
};

// Too few free slots for all a persistent bot could take: the most valuable is weighed first (CN.105)
void OrderLoot(PlayerbotAI* botAI, std::vector<LootSlot>& slots)
{
    uint32 wanted = 0;
    for (LootSlot const& slot : slots)
        if (ItemTemplate const* const proto = slot.Takeable() ? sObjectMgr->GetItemTemplate(slot.item) : nullptr)
        {
            uint32 const stack = std::max<uint32>(proto->GetMaxStackSize(), 1);
            wanted += (slot.count + stack - 1) / stack;
        }
    if (wanted < 2 || wanted <= WorldTravel::FreeGeneralSlots(botAI->GetBot()))
        return;

    ItemAnswer::LiveReader reader(botAI);
    std::vector<uint32> worths;
    worths.reserve(slots.size());
    for (LootSlot const& slot : slots)
    {
        ItemTemplate const* const proto = slot.Takeable() ? sObjectMgr->GetItemTemplate(slot.item) : nullptr;
        worths.push_back(proto ? LootWorth(botAI, reader, proto, slot.count) : 0);
    }
    std::vector<LootSlot> ordered;
    ordered.reserve(slots.size());
    for (std::size_t const at : WorldTravel::LootOrder(worths))
        ordered.push_back(slots[at]);
    slots = std::move(ordered);
}

// Persistent bots loot what fits; with full bags they destroy their lowest-worth item for better loot. Loot left
// behind and items destroyed count as lost worth, stored loot as used slots (WorldTravel::SlotMeasure). An item left
// for lack of room sets left and counts as lost only at the open that first leaves its target
// (alreadyLeft false; upkeep WU36).
bool MakeRoomForLoot(Player* bot, AiObjectContext* context, ItemTemplate const* proto, uint32 count, bool alreadyLeft,
                     std::optional<LeftLoot>& left, uint32& reserved)
{
    WorldTravel::SlotMeasure& measure = context->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    ItemPosCountVec dest;
    InventoryResult const result = bot->CanStoreNewItem(INVENTORY_SLOT_BAG_0, NULL_SLOT, dest, proto->ItemId, count);
    // The slots this store newly takes; the live bag does not yet count the response's earlier queued stores
    // (reserved), so a slot one of them will take is not free for this item (PW16: the core refused what the loop had
    // queued)
    float slots = NewSlotsFor(bot, dest);
    if (result == EQUIP_ERR_OK &&
        LootInteraction::FitsAfterQueued(WorldTravel::FreeGeneralSlots(bot), reserved, static_cast<uint32>(slots)))
    {
        reserved += static_cast<uint32>(slots);
        WorldTravel::AddLootSlots(measure, getMSTime(),
                                  WorldTravel::LootSlotsFilled(proto->Quality == ITEM_QUALITY_POOR, slots));
        return true;
    }

    if (result != EQUIP_ERR_OK && result != EQUIP_ERR_INVENTORY_FULL)
        return false;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    ItemAnswer::LiveReader reader(botAI);
    uint32 const worth = LootWorth(botAI, reader, proto, count);
    std::optional<uint32> victimWorth;
    if (DestroyForLoot(botAI, context, worth, reader, victimWorth))
    {
        dest.clear();
        if (bot->CanStoreNewItem(INVENTORY_SLOT_BAG_0, NULL_SLOT, dest, proto->ItemId, count) == EQUIP_ERR_OK)
        {
            slots = NewSlotsFor(bot, dest);
            if (LootInteraction::FitsAfterQueued(WorldTravel::FreeGeneralSlots(bot), reserved,
                                                 static_cast<uint32>(slots)))
            {
                reserved += static_cast<uint32>(slots);
                WorldTravel::AddLootSlots(measure, getMSTime(),
                                          WorldTravel::LootSlotsFilled(proto->Quality == ITEM_QUALITY_POOR, slots));
                return true;
            }
        }
    }

    WorldTravel::AddLeftWorth(measure, getMSTime(), worth, alreadyLeft);
    left = LeftLoot{worth, victimWorth};
    return false;
}
}  // namespace

bool LootRoom::MakeRoomFor(PlayerbotAI* botAI, uint32 itemId, uint32 count, uint32* destroyed)
{
    Player* bot = botAI->GetBot();
    ItemPosCountVec dest;
    InventoryResult const result = bot->CanStoreNewItem(INVENTORY_SLOT_BAG_0, NULL_SLOT, dest, itemId, count);
    if (result != EQUIP_ERR_INVENTORY_FULL)
        return result == EQUIP_ERR_OK;

    AiObjectContext* context = botAI->GetAiObjectContext();
    std::vector<Item*> items;
    WorldTravel::DestroyForSpaceInput input;
    int32 const victim = FindVictim(botAI, items, input);
    if (victim == WorldTravel::NO_VICTIM)
        return false;
    if (destroyed)
        *destroyed = items[victim]->GetEntry();
    DestroyVictim(botAI, context, items[victim], input.VictimWorth);
    dest.clear();
    return bot->CanStoreNewItem(INVENTORY_SLOT_BAG_0, NULL_SLOT, dest, itemId, count) == EQUIP_ERR_OK;
}

void LootRoom::PushOutOf(PlayerbotAI* botAI, Gather::PushOut& out)
{
    out = {};
    std::vector<Item*> items;
    WorldTravel::DestroyForSpaceInput input;
    if (FindVictim(botAI, items, input) == WorldTravel::NO_VICTIM)
        return;
    out.may = true;
    out.victimWorth = input.VictimWorth;
}

namespace
{
// Blood of Innocents is a quest item, so the item class is ignored. Troll Sweat (gray) is listed for a lock.
std::unordered_set<uint32> const& GetLockKeyItems()
{
    static std::unordered_set<uint32> const items = []
    {
        std::unordered_set<uint32> keys;
        for (LockEntry const* lock : sLockStore)
            for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
            {
                if (lock->Type[i] != LOCK_KEY_ITEM || !lock->Index[i])
                    continue;

                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(lock->Index[i]);
                if (proto && proto->Quality > ITEM_QUALITY_POOR)
                    keys.insert(lock->Index[i]);
            }

        return keys;
    }();

    return items;
}

// A SelfBot is its own master and loots keys for itself.
bool HasOtherGameClientMaster(PlayerbotAI* botAI)
{
    return botAI->HasGameClientMaster() && botAI->GetMaster() != botAI->GetBot();
}

// Unique keys cannot be taken by someone who already holds one.
bool CanTakeKey(Player* player, uint32 itemId)
{
    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
    return proto && (!proto->MaxCount || !player->HasItemCount(itemId, proto->MaxCount, true));
}

// A member a person plays (a client's player or a self bot), so a free-for-all group's loot is theirs
bool HasPersonMember(Group* group)
{
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        if (IsPersonPlayer(ref->GetSource()))
            return true;
    }

    return false;
}
// GC7: whether this bot leaves dungeon keys to a person (CompanyRules::LeavesKeyToPerson)
bool LeavesKeys(PlayerbotAI* botAI, Group* group)
{
    return CompanyRules::LeavesKeyToPerson(botAI->GetMaster() == botAI->GetBot(), HasOtherGameClientMaster(botAI),
                                           HasPersonMember(group));
}

// A dungeon key that a player with a game client in the bot's group can still take on this map.
bool IsKeyForHuman(uint32 itemId, PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    Group* group = bot->GetGroup();
    if (!group || !bot->GetMap()->IsNonRaidDungeon() || !GetLockKeyItems().contains(itemId) ||
        !LeavesKeys(botAI, group))
        return false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        // The map test comes first: CanTakeKey reads the member's bags, and a member elsewhere cannot reach the key
        if (member && member->FindMap() == bot->GetMap() && (IsRealPlayer(member) || IsSelfBot(member)) &&
            CanTakeKey(member, itemId))
            return true;
    }

    return false;
}
}  // namespace

bool LootAction::Execute(Event /*event*/)
{
    if (AI_VALUE(LootObjectStack*, "available loot")->HasInteraction() || bot->GetLootGUID() ||
        bot->IsNonMeleeSpellCast(false, false, true))
        return false;

    LootObject lootObject = AI_VALUE(LootObject, "nearest loot");
    if (lootObject.IsEmpty() || !AI_VALUE(LootObjectStack*, "available loot")->CanAttemptLoot(lootObject.guid))
        return false;

    // The pick took no time: the same check orders the walk, also while the bot walks past (logic cost LI27g)
    if (AI_VALUE(LootObject, "loot target").guid != lootObject.guid)
        botAI->ChainOn();
    context->GetValue<LootObject>("loot target")->Set(lootObject);
    return true;
}

bool LootAction::isUseful()
{
    if (AI_VALUE(LootObjectStack*, "available loot")->HasInteraction())
        return false;

    // Free for all: bots leave the loot to the people of the group; a group of bots alone (a questing group, WS.27)
    // loots its kills
    Group* group = bot->GetGroup();
    if (!sPlayerbotAIConfig.FreeMethodLoot && group && group->GetLootMethod() == FREE_FOR_ALL && !IsSelfBot(bot) &&
        HasPersonMember(group))
        return false;

    LootObject lootTarget = AI_VALUE(LootObject, "loot target");
    LootObject nearest = AI_VALUE(LootObject, "nearest loot");
    if (lootTarget.IsEmpty() || nearest.IsEmpty() || nearest.guid == lootTarget.guid ||
        !AI_VALUE(LootObjectStack*, "available loot")->CanAttemptLoot(lootTarget.guid))
        return true;

    // Plain lookups: LootObject::GetWorldObject re-runs Refresh, which IsLootPossible below already pays.
    WorldObject* nearestObject = botAI->GetWorldObject(nearest.guid);
    WorldObject* currentObject = botAI->GetWorldObject(lootTarget.guid);
    if (!nearestObject || !currentObject)
        return true;

    // Leave a valid target only for a clearly closer one, so two equidistant corpses on either side
    // of an obstacle do not swap places on every tick.
    constexpr float lootSwitchMargin = 3.0f;
    if (bot->GetDistance(nearestObject) + lootSwitchMargin < bot->GetDistance(currentObject))
        return true;

    return !lootTarget.IsLootPossible(bot);
}

enum ProfessionSpells
{
    ALCHEMY = 2259,
    BLACKSMITHING = 2018,
    COOKING = 2550,
    ENCHANTING = 7411,
    ENGINEERING = 49383,
    FIRST_AID = 3273,
    FISHING = 7620,
    HERB_GATHERING = 2366,
    INSCRIPTION = 45357,
    JEWELCRAFTING = 25229,
    MINING = 2575,
    SKINNING = 8613,
    TAILORING = 3908
};

bool OpenLootAction::Execute(Event /*event*/) { return TryOpen(false) != LootInteraction::Attempt::Failed; }

// The loot of an emptied corpse is a cast (its skin), which a seated bot does not start (economy EC57)
static bool LootsByCast(PlayerbotAI* botAI, ObjectGuid target)
{
    Creature const* const corpse = botAI->GetCreature(target);
    return corpse && !corpse->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE);
}

struct OpenLootAction::InteractionAdapter
{
    OpenLootAction& Action;
    Player& Bot;
    LootObjectStack& Stack;
    LootObject Target;
    bool Encounter;
    uint32 AttemptMs = 0;

    bool Admit()
    {
        if (Target.IsEmpty() || !Stack.CanAttemptLoot(Target.guid) || !Target.IsAtInteractDistance(&Bot))
            return false;
        GameObject* const object = Action.botAI->GetGameObject(Target.guid);
        if (!Target.IsLootPossible(&Bot) || (object && object->GetGoState() != GO_STATE_READY))
        {
            if (Stack.InteractionGuid() == Target.guid)
                Stack.Cancel("invalid");
            return false;
        }
        AttemptMs = getMSTime();
        return Stack.PrepareLoot(Target.guid, Encounter, AttemptMs);
    }

    bool PrepareMotion()
    {
        if (Bot.isMoving() && BotMotion::Stop(Action.botAI, Bot))
        {
            Action.botAI->SetNextCheckDelay(sPlayerbotAIConfig.LootDelay);
            Stack.Trace("prepare", "stop");
            return true;
        }

        if (Bot.IsMounted())
        {
            CheckMountStateAction::Dismount(&Bot, MountRules::How::Loot);
            Action.botAI->SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
            Stack.Trace("prepare", "ground_dismount");
            return true;
        }

        // PlayerbotAI::CastSpell stands a seated bot and fails that call, which would count as a failed attempt
        if (Bot.IsSitState() && LootsByCast(Action.botAI, Target.guid))
        {
            Bot.SetStandState(UNIT_STAND_STATE_STAND);
            Action.botAI->SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
            Stack.Trace("prepare", "stand_up");
            return true;
        }

        // A moment between two loots (PY6): the held transaction consumes the ticks, no window opens yet
        if (uint32 const left = Stack.StandLeft(getMSTime()))
        {
            Action.botAI->SetNextCheckDelay(left);
            Stack.Trace("prepare", "stand");
            return true;
        }

        return false;
    }

    bool Request() { return Action.RequestLoot(Target); }
    void Begin() { Stack.BeginLoot(Target.guid, AttemptMs); }
    void Defer() { Stack.Cancel("dry"); }
};

// In the air: falling, or flying by the flag and above the floor (the higher of ground and water). A bot on its flying
// mount keeps the flag on the ground; it is dismounted for the loot like any mounted bot
static bool LootInTheAir(Player* bot)
{
    if (bot->Unit::IsFalling())
        return true;
    if (!bot->IsFlying())
        return false;
    auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
    return TravelLegs::InTheAir(bot->GetPositionZ(), std::max(groundZ, waterZ));
}

LootInteraction::Attempt OpenLootAction::TryOpen(bool encounter)
{
    LootObjectStack* availableLoot = AI_VALUE(LootObjectStack*, "available loot");
    if (encounter && bot->IsAlive() && botAI->CanMove() && availableLoot->ConsumeExpiry())
        return LootInteraction::Attempt::Prepared;

    if (availableLoot->IsLootPending() || bot->GetLootGUID() || bot->IsNonMeleeSpellCast(false, false, true) ||
        (!encounter && bot->IsInCombat()) || !bot->IsAlive() || !botAI->CanMove() || bot->GetTransport() ||
        bot->GetVehicle() || LootInTheAir(bot))
        return LootInteraction::Attempt::Failed;

    // A meal-seated bot starts no cast that can wait (PT8): the skin waits for the meal's end and is no failed attempt,
    // which would put the hide off (economy EC57)
    LootObject const target = AI_VALUE(LootObject, "loot target");
    if (RestToFullAction::CastKeepsMeal(bot) && LootsByCast(botAI, target.guid))
        return LootInteraction::Attempt::Failed;

    InteractionAdapter adapter{*this, *bot, *availableLoot, target, encounter};
    return LootInteraction::Execute(adapter);
}

bool OpenLootAction::RequestLoot(LootObject& lootObject)
{
    Creature* creature = botAI->GetCreature(lootObject.guid);
    if (creature && creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE))
    {
        WorldPacket* packet = new WorldPacket(CMSG_LOOT, 8);
        *packet << lootObject.guid;
        bot->GetSession()->QueuePacket(packet);
        // bot->GetSession()->HandleLootOpcode(packet);
        // The loot window's packet wakes the bot (questing WQ55); the loot delay is the longest wait for it
        botAI->SetPollDelay(sPlayerbotAIConfig.LootDelay);
        return true;
    }

    if (creature)
    {
        SkillType skill = creature->GetCreatureTemplate()->GetRequiredLootSkill();
        if (!CanOpenLock(skill, lootObject.reqSkillValue))
            return false;

        switch (skill)
        {
            case SKILL_ENGINEERING:
                return botAI->HasSkill(SKILL_ENGINEERING) ? botAI->CastSpell(ENGINEERING, creature) : false;
            case SKILL_HERBALISM:
                return botAI->HasSkill(SKILL_HERBALISM) ? botAI->CastSpell(32605, creature) : false;
            case SKILL_MINING:
                return botAI->HasSkill(SKILL_MINING) ? botAI->CastSpell(32606, creature) : false;
            default:
                if (!botAI->HasSkill(SKILL_SKINNING) || !GatherPassBy::Skins(botAI, lootObject.guid) ||
                    !botAI->CastSpell(SKINNING, creature))
                {
                    // EC57: why the loot of an emptied corpse was dropped as dry (the core's cast result, -1: no cast)
                    LOG_DEBUG("playerbots", "{} skins no {}: cast result {}, stand state {}, corpse emptied {}",
                              bot->GetName(), creature->GetEntry(), botAI->LastPrepareResult(), bot->getStandState(),
                              creature->loot.isLooted());
                    return false;
                }
                NewRpgDoGatherAction::NoteHarvestCast(botAI, lootObject.guid);  // a creature stop's skin (WR20c)
                GatherPassBy::NoteTake(botAI, lootObject.guid, true);           // a hide that paid (WR13c)
                return true;
        }
    }

    if (lootObject.reqItem)
    {
        Item* key = bot->GetItemByEntry(lootObject.reqItem);
        if (!key)
            return false;

        UseItemAction useItem(botAI, "use", false, "", ItemUse::Caller::Errand);
        return useItem.UseItemOnGameObject(key, lootObject.guid);
    }

    if (lootObject.skillId == SKILL_MINING || lootObject.skillId == SKILL_HERBALISM)
    {
        bool const mining = lootObject.skillId == SKILL_MINING;
        if (!botAI->HasSkill(mining ? SKILL_MINING : SKILL_HERBALISM) ||
            !botAI->CastSpell(mining ? MINING : HERB_GATHERING, bot))
            return false;
        // A planned gather stop taken by this bot's own harvest (professions WR13b)
        NewRpgDoGatherAction::NoteHarvestCast(botAI, lootObject.guid);
        GatherPassBy::NoteTake(botAI, lootObject.guid, false);  // a node passed by and taken (WR13c)
        return true;
    }

    uint32 spellId = GetOpeningSpell(lootObject);
    if (!spellId)
        return false;

    return botAI->CastSpell(spellId, bot);
}

uint32 OpenLootAction::GetOpeningSpell(LootObject& lootObject)
{
    if (GameObject* go = botAI->GetGameObject(lootObject.guid))
        if (go->isSpawned())
            return GetOpeningSpell(lootObject, go);

    return 0;
}

uint32 OpenLootAction::GetOpeningSpell(LootObject& lootObject, GameObject* go)
{
    for (PlayerSpellMap::iterator itr = bot->GetSpellMap().begin(); itr != bot->GetSpellMap().end(); ++itr)
    {
        uint32 spellId = itr->first;

        if (itr->second->State == PLAYERSPELL_REMOVED || !itr->second->Active)
            continue;

        if (spellId == MINING || spellId == HERB_GATHERING)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        if (CanOpenLock(lootObject, spellInfo, go))
            return spellId;
    }

    for (uint32 spellId : PlayerbotSpellRepository::Instance().GetOpeningSpells(lootObject.GetLockType()))
    {
        if (spellId == MINING || spellId == HERB_GATHERING)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (spellInfo && CanOpenLock(lootObject, spellInfo, go))
            return spellId;
    }

    return sPlayerbotAIConfig.OpenGoSpell;
}

bool OpenLootAction::CanOpenLock(LootObject& lootObject, SpellInfo const* spellInfo, GameObject* /*go*/)
{
    if (!lootObject.GetLockType())
        return false;

    for (uint8 effIndex = 0; effIndex <= EFFECT_2; effIndex++)
    {
        if (spellInfo->Effects[effIndex].Effect != SPELL_EFFECT_OPEN_LOCK &&
            spellInfo->Effects[effIndex].Effect != SPELL_EFFECT_SKINNING)
            continue;

        if (uint32(spellInfo->Effects[effIndex].MiscValue) == lootObject.GetLockType())
            return CanOpenLock(lootObject.skillId, lootObject.reqSkillValue);
    }

    return false;
}

bool OpenLootAction::CanOpenLock(uint32 skillId, uint32 reqSkillValue)
{
    if (skillId == SKILL_NONE)
        return true;

    uint32 skillValue = bot->GetSkillValue(skillId);
    return skillValue >= reqSkillValue || !reqSkillValue;
}

bool StoreLootAction::Execute(Event event)
{
    WorldPacket p(event.getPacket());  // (8+1+4+1+1+4+4+4+4+4+1)
    ObjectGuid guid;
    uint8 loot_type;
    uint32 gold = 0;
    uint8 items = 0;
    uint8 autostored = 0;
    uint32 reserved = 0;  // the new slots this response's queued stores will take (FitsAfterQueued)

    p.rpos(0);
    if (p.size() < 9)
        return false;

    p >> guid;       // 8 corpse/gameobject guid
    p >> loot_type;  // 1 loot type

    LootObjectStack* availableLoot = AI_VALUE(LootObjectStack*, "available loot");
    ObjectGuid currentLoot = bot->GetLootGUID();
    if (loot_type == LOOT_NONE)
    {
        if (availableLoot->InteractionGuid() == guid && availableLoot->IsLootPending() &&
            !availableLoot->InteractionExpired())
            availableLoot->Cancel("response_error");
        return false;
    }

    if (currentLoot != guid)
        return false;

    if (p.size() < 14)
        return false;

    p >> gold;
    p >> items;
    if (p.size() - p.rpos() < size_t(items) * 22)
        return false;

    if (!availableLoot->LootOpened(guid) && !availableLoot->AcceptUnsolicitedLoot(guid))
        return false;
    availableLoot->NoteOpened();

    if (gold > 0)
    {
        WorldPacket* packet = new WorldPacket(CMSG_LOOT_MONEY, 0);
        bot->GetSession()->QueuePacket(packet);
        // bot->GetSession()->HandleLootMoneyOpcode(packet);
    }

    // Persistent bots weigh full bags by item worth (WT.5); other setups keep the bag space rule below
    bool const honestSpace = botAI->KeepsPossessions();
    bool const alreadyLeft = honestSpace && availableLoot->WasLeft(guid);
    uint32 leftItem = 0;
    uint32 leftCopper = 0;  // the counted worth: a priceless item adds none
    uint32 leftMost = 0;
    // A skinner loots a corpse whose hide pays empty, or it can never be skinned (professions WR13c)
    bool const emptyFirst = loot_type == LOOT_CORPSE && GatherPassBy::LootsEmpty(botAI, guid);
    // The loot of the bot's own item (a container it opened; an item it disenchanted, prospected or milled) is taken
    // whole, as NormalLootStrategy means to: its "loot target" check never sees such a response, which comes unasked
    bool const ownItem = guid.IsItem();
    // The loot room trace (planner PW15): a persistent bot's response with more items than the free general slots it
    // sees writes one upkeep row per item it weighs (loot_item) and one at its end (loot_response). Each store is a
    // queued packet; the core's answer comes later as an ItemIn loot row or an upkeep loot_refused row
    // (InventoryChangeFailureAction). A response that fits writes nothing
    uint32 const freeAtResponse = honestSpace ? WorldTravel::FreeGeneralSlots(bot) : 0;
    bool const traced = honestSpace && freeAtResponse < items;
    uint32 const generation = availableLoot->InteractionGeneration();
    bool keyLeft = false;  // a dungeon key stays for a human (IsKeyForHuman)
    uint32 offered = 0;    // the slots the bot could take
    uint32 refused = 0;    // of those, the ones it never will: unwanted, or a unique item it already has
    bool rolling = false;  // a slot under a group roll: it may open to the bot later
    std::vector<LootSlot> slots(items);
    for (LootSlot& slot : slots)
    {
        p >> slot.index;
        p >> slot.item;
        p >> slot.count;
        p.read_skip<uint32>();  // display id
        p.read_skip<uint32>();  // randomSuffix
        p.read_skip<uint32>();  // randomPropertyId
        p >> slot.type;         // 0 = can get, 1 = look only, 2 = master get
    }
    if (honestSpace)
        OrderLoot(botAI, slots);
    for (LootSlot const& slot : slots)
    {
        uint32 const itemid = slot.item;
        uint32 const itemcount = slot.count;
        uint8 const itemindex = slot.index;

        rolling = rolling || slot.type == LOOT_SLOT_TYPE_ROLL_ONGOING;
        if (!slot.Takeable())
            continue;

        ++offered;
        if (ownItem && loot_type != LOOT_SKINNING && !IsLootAllowed(itemid, botAI))
            LOG_DEBUG("playerbots",
                      "[Loot] {} takes item {} x{} from its own item (loot type {}): the loot strategy "
                      "alone would leave it",
                      bot->GetName(), itemid, itemcount, uint32(loot_type));
        else if (loot_type != LOOT_SKINNING && !emptyFirst && !IsLootAllowed(itemid, botAI))
        {
            keyLeft = keyLeft || IsKeyForHuman(itemid, botAI);
            ++refused;
            continue;
        }

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemid);
        if (!proto)
            continue;

        if (honestSpace)
        {
            std::optional<LeftLoot> left;
            uint32 const freeBefore = traced ? WorldTravel::FreeGeneralSlots(bot) : 0;
            bool const room = MakeRoomForLoot(bot, context, proto, itemcount, alreadyLeft, left, reserved);
            if (traced)
            {
                // reason: fits (stored without a destroy), destroyed (a destroy freed the slot), left (no room made).
                // An item left writes its worth and that of the item the bot could have given up for it (-1: none)
                uint32 const freeAfter = WorldTravel::FreeGeneralSlots(bot);
                float const before = static_cast<float>(freeBefore);
                float const after = static_cast<float>(freeAfter);
                float const taken = static_cast<float>(reserved);
                WorldLogFormat::Alternatives const alternatives =
                    left ? WorldLogFormat::Alternatives{{"worth", static_cast<float>(left->worth)},
                                                        {"victim", left->victimWorth
                                                                       ? static_cast<float>(*left->victimWorth)
                                                                       : -1.0f},
                                                        {"before", before},
                                                        {"after", after},
                                                        {"reserved", taken}}
                         : WorldLogFormat::Alternatives{{"index", static_cast<float>(itemindex)},
                                                        {"before", before},
                                                        {"after", after},
                                                        {"queued", static_cast<float>(autostored + (room ? 1 : 0))},
                                                        {"reserved", taken}};
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "loot_item",
                                   !room                    ? "left"
                                   : freeAfter > freeBefore ? "destroyed"
                                                            : "fits",
                                   static_cast<float>(itemid), alternatives, generation);
            }
            if (!room)
            {
                if (left && (!leftItem || left->worth > leftMost))
                {
                    leftItem = itemid;
                    leftMost = left->worth;
                }
                if (left && left->worth != WorldTravel::WORTH_PRICELESS)
                    leftCopper += left->worth;
                if (!left)
                    ++refused;  // the store failed for another reason than room
                continue;
            }
        }
        // Skip loot that isn't useful when bags are nearly full.
        else if (!IsRealPlayer(botAI->GetMaster()) && AI_VALUE(uint8, "bag space") > 80)
        {
            // As in WorthOf: one more unit than the bot carries
            ItemUsage const usage = ItemUsageValue::WithoutAnswer(botAI, std::to_string(itemid));
            bool const isUsefulItem =
                proto->StartQuest || (usage != ITEM_USAGE_NONE && usage != ITEM_USAGE_VENDOR && usage != ITEM_USAGE_AH);

            if (isUsefulItem)
            {
                ItemPosCountVec dest;
                if (bot->CanStoreNewItem(INVENTORY_SLOT_BAG_0, NULL_SLOT, dest, itemid, itemcount) != EQUIP_ERR_OK)
                    continue;
            }
            else
            {
                uint32 maxStack = proto->GetMaxStackSize();
                if (maxStack == 1)
                    continue;

                std::vector<Item*> found = parseItems(chat->FormatItem(proto));
                bool hasFreeStack = false;
                for (auto stack : found)
                {
                    if (stack->GetCount() + itemcount < maxStack)
                    {
                        hasFreeStack = true;
                        break;
                    }
                }

                if (!hasFreeStack)
                    continue;
            }
        }

        Player* master = botAI->GetMaster();
        if (sRandomPlayerbotMgr.IsRandomBot(bot) && master)
        {
            uint32 price = itemcount * proto->BuyPrice * sRandomPlayerbotMgr.GetBuyMultiplier(bot) + gold;
            if (price)
                sRandomPlayerbotMgr.AddTradeDiscount(bot, master, price);
        }

        WorldPacket* packet = new WorldPacket(CMSG_AUTOSTORE_LOOT_ITEM, 1);
        *packet << itemindex;
        bot->GetSession()->QueuePacket(packet);
        // bot->GetSession()->HandleAutostoreLootItemOpcode(packet);
        // Taking what fits takes a moment, not the loot delay (questing WQ55): the session stores the items first
        botAI->SetThinkDelay(LOOT_TAKE_MS);
        ++autostored;

        if (proto->Quality > ITEM_QUALITY_NORMAL && !urand(0, 50) &&
            botAI->HasStrategy("emote", BOT_STATE_NON_COMBAT) && sPlayerbotAIConfig.RandomBotEmote)
            botAI->PlayEmote(TEXT_EMOTE_CHEER);

        if (proto->Quality >= ITEM_QUALITY_RARE && !urand(0, 1) && botAI->HasStrategy("emote", BOT_STATE_NON_COMBAT) &&
            sPlayerbotAIConfig.RandomBotEmote)
            botAI->PlayEmote(TEXT_EMOTE_CHEER);

        BroadcastHelper::BroadcastLootingItem(botAI, bot, proto);
    }

    if (AI_VALUE(LootObject, "loot target").guid == guid)
        context->GetValue<LootObject>("loot target")->Set(LootObject());

    // One outcome row per target left for room (id the most worth item left, amount the worth counted as lost)
    if (leftItem && !alreadyLeft)
        EventLog::Emit(bot, EventLog::EventType::Inventory, "loot_left", leftItem, leftCopper);

    // An empty window (0 offered) has nothing to take either (planner PX3)
    bool const nothing = LootInteraction::NothingFor(
        guid.IsGameObject(), guid.IsCreatureOrVehicle() && loot_type == LOOT_CORPSE, keyLeft, offered, refused);
    // Items the bot refuses stay in it: it is not opened again for them (planner PQ16)
    bool const unwanted = guid.IsGameObject() && refused > 0;
    bool const again = WorkedAgain(botAI, guid);
    availableLoot->CompleteResponse(guid, gold, autostored, leftItem != 0, keyLeft, nothing, unwanted, again, rolling);
    // The trace's end row: the disposition by CompleteResponse's own predicate (LootInteraction.h), value the stores
    // queued; free_end the free slots after the destroys, before the queued stores run
    if (traced)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "loot_response",
                           leftItem                                              ? "leave"
                           : (unwanted && !again) || (nothing && !gold)          ? "empty"
                           : autostored == 0 && (guid.IsGameObject() || keyLeft) ? "defer"
                                                                                 : "remove",
                           static_cast<float>(autostored),
                           {{"items", static_cast<float>(items)},
                            {"free", static_cast<float>(freeAtResponse)},
                            {"free_end", static_cast<float>(WorldTravel::FreeGeneralSlots(bot))},
                            {"left", static_cast<float>(leftItem)},
                            {"gold", static_cast<float>(gold)}},
                           generation);
    // The nearest-loot answer (kept 500 ms) still names this corpse: the next check would pick it again and do
    // nothing else (questing WQ55)
    context->GetValue<LootObject>("nearest loot")->Reset();
    return true;
}

bool StoreLootAction::IsLootAllowed(uint32 itemid, PlayerbotAI* botAI)
{
    AiObjectContext* context = botAI->GetAiObjectContext();
    LootStrategy* lootStrategy = AI_VALUE(LootStrategy*, "loot strategy");

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemid);
    if (!proto)
        return false;

    std::set<uint32>& lootItems = AI_VALUE(std::set<uint32>&, "always loot list");
    if (lootItems.find(itemid) != lootItems.end())
        return true;

    uint32 max = proto->MaxCount;
    if (max > 0 && botAI->GetBot()->HasItemCount(itemid, max, true))
        return false;

    if (proto->StartQuest)
    {
        return true;
    }

    for (uint16 slot = 0; slot < botAI->GetBot()->GetQuestLogSize(); ++slot)
    {
        uint32 entry = botAI->GetBot()->GetQuestSlotQuestId(slot);
        Quest const* quest = sObjectMgr->GetQuestTemplate(entry);
        if (!quest)
            continue;

        // An ItemDrop: needed for the quest, but named by no RequiredItemId (adapted from mod-playerbots PR #2632)
        if (LootObject::IsQuestExtraItemWanted(botAI->GetBot(), quest, itemid))
            return true;

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; i++)
        {
            if (quest->RequiredItemId[i] == itemid)
            {
                // if (AI_VALUE2(uint32, "item count", proto->Name1) < quest->RequiredItemCount[i])
                // {
                //     if (botAI->GetMaster() && sPlayerbotAIConfig.SyncQuestWithPlayer)
                //         return false; //Quest is autocomplete for the bot so no item needed.
                // }

                return true;
            }
        }
    }

    // if (proto->Bonding == BIND_QUEST_ITEM ||  //Still testing if it works ok without these lines.
    //     proto->Bonding == BIND_QUEST_ITEM1 || //Eventually this has to be removed.
    //     proto->Class == ITEM_CLASS_QUEST)
    //{

    if (IsKeyForHuman(itemid, botAI))
        return false;

    bool canLoot = lootStrategy->CanLoot(proto, botAI);
    // if (canLoot && proto->Bonding == BIND_WHEN_PICKED_UP && IsRealPlayer(botAI->GetMaster()))
    // canLoot = sPlayerbotAIConfig.IsInRandomAccountList(botAI->GetBot()->GetSession()->GetAccountId());

    return canLoot;
}

// A white key is visible only to the round-robin looter until they release the corpse, which a busy bot may do late.
void StoreLootAction::HandOffKeyClaim(Creature* creature)
{
    if (!creature || !creature->GetMap()->IsNonRaidDungeon() || !creature->loot.roundRobinPlayer)
        return;

    Player* holder = ObjectAccessor::FindPlayer(creature->loot.roundRobinPlayer);
    PlayerbotAI* botAI = holder ? GET_PLAYERBOT_AI(holder) : nullptr;
    // Under master loot a white key stays behind the round-robin claim too.
    Group* group = botAI ? holder->GetGroup() : nullptr;
    if (!group || !LeavesKeys(botAI, group) || group->GetLootMethod() == FREE_FOR_ALL)
        return;

    bool const roundRobin = group->GetLootMethod() == ROUND_ROBIN;
    uint32 keyId = 0;
    for (LootItem const& item : creature->loot.items)
    {
        // Free-for-all keys (Crescent Key) give every player their own copy.
        if (!item.is_looted && !item.freeforall && (item.is_underthreshold || roundRobin) &&
            GetLockKeyItems().contains(item.itemid) && !IsLootAllowed(item.itemid, botAI))
        {
            keyId = item.itemid;
            break;
        }
    }

    if (!keyId)
        return;

    Player* newLooter = nullptr;
    Player* master = botAI->GetMaster();
    if (master && master->GetGroup() == group && master->IsAtLootRewardDistance(creature) && CanTakeKey(master, keyId))
        newLooter = master;

    for (GroupReference* ref = group->GetFirstMember(); ref && !newLooter; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (member && (IsRealPlayer(member) || IsSelfBot(member)) && ReachRule::InReach(holder, member) &&
            member->IsAtLootRewardDistance(creature) && CanTakeKey(member, keyId))
            newLooter = member;
    }

    if (!newLooter)
        return;

    creature->loot.roundRobinPlayer = newLooter->GetGUID();
    group->SendLooter(creature, newLooter);
    creature->ForceValuesUpdateAtIndex(UNIT_DYNAMIC_FLAGS);
}

bool ReleaseLootAction::Execute(Event /*event*/)
{
    ObjectGuid guid = bot->GetLootGUID();
    if (!guid)
        return false;

    WorldPacket* packet = new WorldPacket(CMSG_LOOT_RELEASE, 8);
    *packet << guid;
    bot->GetSession()->QueuePacket(packet);
    return true;
}
