/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LootObjectStack.h"

#include <algorithm>
#include <optional>
#include <set>

#include "BotKind.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "EventLog.h"
#include "GatherPassBy.h"
#include "GatherRules.h"
#include "InventorySlots.h"
#include "LootMgr.h"
#include "LootTableRules.h"
#include "Map.h"
#include "MoveToLootRules.h"
#include "NewRpgInfo.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "PvpCover.h"
#include "RpgMemos.h"
#include "Spell.h"
#include "Steering.h"
#include "Timer.h"
#include "Unit.h"
#include "WorldLog.h"

#define MAX_LOOT_OBJECT_COUNT 200

constexpr uint8 MAX_LOOT_RETRY_ATTEMPTS = 5;
constexpr std::chrono::seconds LOOT_RETRY_MIN_DELAY(1);
constexpr std::chrono::seconds LOOT_RETRY_MAX_DELAY(16);

namespace
{
bool IsGatheringSkill(uint32 skillId)
{
    return skillId == SKILL_SKINNING || skillId == SKILL_HERBALISM || skillId == SKILL_MINING ||
           skillId == SKILL_ENGINEERING;
}

// Whether the gameobject loot table, its reference tables included, can give an item that is no quest item. False
// for a loot id without a template
bool CanGiveOrdinaryItem(uint32 lootId)
{
    static LootTableRules::OrdinaryFlags flags;
    return flags.Get(lootId,
                     [lootId]
                     {
                         LootTemplate const* lootTemplate = LootTemplates_Gameobject.GetLootFor(lootId);
                         if (!lootTemplate)
                             return false;

                         std::set<uint32> itemIds;
                         lootTemplate->CollectItemIds(itemIds);
                         return LootTableRules::HasOrdinaryItem(
                             itemIds,
                             [](uint32 itemId) -> std::optional<uint32>
                             {
                                 ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
                                 if (!proto)
                                     return std::nullopt;
                                 return proto->Class;
                             },
                             ITEM_CLASS_QUEST);
                     });
}

// The statuses of a bot at work in a place, where the chest rule runs (QT41): a quest, a grind (its walk there and its
// roam), a camp, a gather run, fishing. Travel, errands, a rest, town wandering and world PvP see no chest
bool AtWork(NewRpgStatus status)
{
    switch (status)
    {
        case RPG_GO_GRIND:
        case RPG_GO_CAMP:
        case RPG_WANDER_RANDOM:
        case RPG_DO_QUEST:
        case RPG_DO_GATHER:
        case RPG_DO_FISH:
            return true;
        default:
            return false;
    }
}

// A cancel that is no failure of the target: a fight, a death, a move away or a cleared stack (fights come first)
bool NoFailure(std::string_view reason)
{
    return reason == "combat" || reason == "death" || reason == "owner" || reason == "clear";
}

// Same map as the bot, so its loot may be read here (dungeons-4 WJ7b)
LootInteraction::CorpseLook LookAt(Player const* bot, Creature const* corpse)
{
    auto const rolled = [](LootItem const& item) { return item.is_blocked && !item.is_looted; };
    Loot const& loot = corpse->loot;
    return {.Death = corpse->GetRespawnTime(),
            .Waits = (loot.roundRobinPlayer && loot.roundRobinPlayer != bot->GetGUID()) ||
                     std::ranges::any_of(loot.items, rolled) || std::ranges::any_of(loot.quest_items, rolled),
            .Skinnable = corpse->HasUnitFlag(UNIT_FLAG_SKINNABLE)};
}
}  // namespace

LootTarget::LootTarget(ObjectGuid guid) : guid(guid), asOfTime(GetEpochTime().count()) {}

LootTarget::LootTarget(ObjectGuid guid, time_t asOfTime) : guid(guid), asOfTime(asOfTime) {}

bool LootTarget::operator<(LootTarget const& other) const { return guid < other.guid; }

bool LootTarget::IsReady() const { return !GivenUp() && Acore::Time::SteadyNow() >= _retryUntil; }

void LootTarget::Defer()
{
    _retryCount = std::min<uint8>(_retryCount + 1, MAX_LOOT_RETRY_ATTEMPTS);
    _retryUntil =
        Acore::Time::SteadyNow() + std::min(LOOT_RETRY_MIN_DELAY * (1u << (_retryCount - 1)), LOOT_RETRY_MAX_DELAY);
}

void LootTarget::Fail(uint32 stay)
{
    _failures.Failed(Acore::Time::SteadyNow(), stay);
    Defer();
}

bool LootTarget::GivenUpOver(uint32 stay) const { return _failures.Over(Acore::Time::SteadyNow(), stay); }

void LootTarget::Reconsider()
{
    _failures = {};
    _retryCount = 0;
    _retryUntil = {};
}

void LootTargetList::shrink(time_t fromTime)
{
    for (std::set<LootTarget>::iterator i = begin(); i != end();)
    {
        // A marked target stays until its object is gone (GetNearest), or a re-add would open it again
        if (i->asOfTime <= fromTime && i->IsReady() && !i->left.Left)
            erase(i++);
        else
            ++i;
    }
}

LootObject::LootObject(Player* bot, ObjectGuid guid) : guid(), skillId(SKILL_NONE), reqSkillValue(0), reqItem(0)
{
    Refresh(bot, guid);
}

void LootObject::Refresh(Player* bot, ObjectGuid lootGUID)
{
    // Logic cost LG4: a count row, one per refresh (the row is kept once found)
    if (PerfMonitor::IsEnabled())
    {
        static PerformanceData* const refreshRow = sPerfMonitor.acquire(PERF_MON_TOTAL, "loot refresh");
        PerfMonitor::CountCall(refreshRow);
    }
    skillId = SKILL_NONE;
    reqSkillValue = 0;
    reqItem = 0;
    _lockRequirementCount = 0;
    _lockType = 0;
    _hasUnsupportedLockRequirement = false;
    guid.Clear();

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
    {
        return;
    }
    Creature* creature = botAI->GetCreature(lootGUID);
    if (creature && creature->getDeathState() == DeathState::Corpse)
    {
        if (creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE))
            guid = lootGUID;

        if (creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE))
        {
            skillId = creature->GetCreatureTemplate()->GetRequiredLootSkill();
            uint32 targetLevel = creature->GetLevel();
            reqSkillValue = targetLevel < 10 ? 1 : targetLevel < 20 ? (targetLevel - 10) * 10 : targetLevel * 5;
            if (botAI->HasSkill((SkillType)skillId) && bot->GetSkillValue(skillId) >= reqSkillValue)
                guid = lootGUID;
        }

        return;
    }

    GameObject* go = botAI->GetGameObject(lootGUID);
    if (go && go->isSpawned() && go->GetGoState() == GO_STATE_READY)
    {
        // The client refuses to use hostile game objects.
        if (go->IsHostileTo(bot))
            return;

        bool onlyHasQuestItems = true;
        bool hasAnyQuestItems = false;
        bool neededQuestItem = false;

        GameObjectQuestItemList const* items = sObjectMgr->GetGameObjectQuestItemList(go->GetEntry());
        for (size_t i = 0; i < MAX_GAMEOBJECT_QUEST_ITEMS; i++)
        {
            if (!items || i >= items->size())
                break;

            uint32 itemId = uint32((*items)[i]);
            if (!itemId)
                continue;

            hasAnyQuestItems = true;

            if (IsNeededForQuest(bot, itemId))
            {
                // A gathering node can also drop a needed quest item (e.g.
                // Root Sample off Barrens herbs); gathering yields both, so
                // keep reading the lock below to set skillId rather than
                // bailing here.
                this->guid = lootGUID;
                neededQuestItem = true;
            }

            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
            if (!proto)
                continue;

            if (proto->Class != ITEM_CLASS_QUEST)
            {
                onlyHasQuestItems = false;
            }
        }

        // Retrieve the correct loot table entry
        uint32 lootEntry = go->GetGOInfo()->GetLootId();
        if (lootEntry == 0)
            return;

        // The loot table decides what the quest item list leaves open: nothing once a quest item is needed, the object
        // lists none, or one listed is no quest item (mod-playerbots PR #3158, head 9711994978c8)
        if (!neededQuestItem && hasAnyQuestItems && onlyHasQuestItems)
            onlyHasQuestItems = !CanGiveOrdinaryItem(lootEntry);

        // If gameobject has only quest items that bot doesn’t need, skip it.
        if (!neededQuestItem && hasAnyQuestItems && onlyHasQuestItems)
            return;

        // Otherwise, loot it.
        guid = lootGUID;

        uint32 goId = go->GetEntry();
        uint32 lockId = go->GetGOInfo()->GetLockId();
        if (!lockId)
            return;

        LockEntry const* lockInfo = sLockStore.LookupEntry(lockId);
        if (!lockInfo)
        {
            _hasUnsupportedLockRequirement = true;
            return;
        }

        for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
        {
            switch (lockInfo->Type[i])
            {
                case LOCK_KEY_ITEM:
                    if (lockInfo->Index[i])
                        AddLockRequirement({SKILL_NONE, 0, lockInfo->Index[i], 0});
                    else
                        _hasUnsupportedLockRequirement = true;
                    break;
                case LOCK_KEY_SKILL:
                    if (!lockInfo->Index[i])
                    {
                        _hasUnsupportedLockRequirement = true;
                        break;
                    }

                    if (goId == 13891 || goId == 19535)
                        AddLockRequirement({SKILL_NONE, 0, 0, lockInfo->Index[i]});
                    else
                        AddLockRequirement({uint32(SkillByLockType(LockType(lockInfo->Index[i]))),
                                            std::max(1u, lockInfo->Skill[i]), 0, lockInfo->Index[i]});
                    break;
                case LOCK_KEY_NONE:
                    break;
                default:
                    _hasUnsupportedLockRequirement = true;
                    break;
            }
        }
    }
}

bool LootObject::IsNeededForQuest(Player* bot, uint32 itemId)
{
    for (uint16 qs = 0; qs < bot->GetQuestLogSize(); ++qs)
    {
        uint32 questId = bot->GetQuestSlotQuestId(qs);
        if (questId == 0)
            continue;

        QuestStatusData& qData = bot->getQuestStatusMap()[questId];
        if (qData.Status != QUEST_STATUS_INCOMPLETE)
            continue;

        Quest const* qInfo = sObjectMgr->GetQuestTemplate(questId);
        if (!qInfo)
            continue;

        for (int i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            if (!qInfo->RequiredItemCount[i] || (qInfo->RequiredItemCount[i] - qData.ItemCount[i]) <= 0)
                continue;

            if (qInfo->RequiredItemId[i] != itemId)
                continue;

            return true;
        }

        if (IsQuestExtraItemWanted(bot, qInfo, itemId))
            return true;
    }

    return false;
}

// Ported/adapted from mod-playerbots PR #2632 (head d4e5d110): the ItemDrop branch of IsQuestExtraItemWanted
bool LootObject::IsQuestExtraItemWanted(Player* bot, Quest const* quest, uint32 itemId)
{
    if (!bot || !quest || !itemId)
        return false;

    for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
    {
        if (quest->ItemDrop[i] != itemId)
            continue;

        uint32 const need = quest->ItemDropQuantity[i];
        return !need || bot->GetItemCount(itemId, false) < need;
    }

    return false;
}

WorldObject* LootObject::GetWorldObject(Player* bot)
{
    Refresh(bot, guid);
    return FindWorldObject(bot);
}

WorldObject* LootObject::FindWorldObject(Player* bot)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
    {
        return nullptr;
    }
    Creature* creature = botAI->GetCreature(guid);
    if (creature && creature->getDeathState() == DeathState::Corpse && creature->IsInWorld())
        return creature;

    GameObject* go = botAI->GetGameObject(guid);
    if (go && go->isSpawned() && go->IsInWorld())
        return go;

    return nullptr;
}

void LootObject::AddLockRequirement(LootLockRequirement const& requirement)
{
    if (_lockRequirementCount < _lockRequirements.size())
        _lockRequirements[_lockRequirementCount++] = requirement;
}

bool LootObject::IsAtInteractDistance(Player* bot)
{
    if (IsEmpty() || !bot)
        return false;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return false;

    if (Creature* creature = botAI->GetCreature(guid))
        return bot->IsWithinDistInMap(creature, INTERACTION_DISTANCE);

    // A player's distance for the object's type, not the opening spell's range, which the core's check of the player
    // takes for a locked object
    if (GameObject* go = botAI->GetGameObject(guid))
        return go->IsAtInteractDistance(*bot, go->GetInteractionDistance());

    return false;
}

bool LootObject::IsLootPossible(Player* bot, bool refreshed)
{
    if (IsEmpty() || !bot)
        return false;

    // A refresh of the same state sets every member as it stands (LG8)
    WorldObject* worldObj = refreshed ? FindWorldObject(bot) : GetWorldObject(bot);
    if (!worldObj)
        return false;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return false;

    // The game's reach is three-dimensional (planner-4 PW17): height refuses a target only where the bot stands within
    // reach of it on the ground; a far one is judged like any other (GatherRules.h HeightRefuses). A target under water
    // is one the bot swims to, so height says nothing of it (water-movement WM9a)
    if (Gather::HeightRefuses(bot->GetExactDist2d(worldObj), worldObj->GetPositionZ() - bot->GetPositionZ(),
                              INTERACTION_DISTANCE, chest) &&
        !BotMotion::WaterHolds(*bot->GetMap(), bot->GetPhaseMask(), worldObj->GetPositionX(), worldObj->GetPositionY(),
                               worldObj->GetPositionZ()))
        return false;

    Creature* creature = botAI->GetCreature(guid);
    if (creature && creature->getDeathState() == DeathState::Corpse)
    {
        // Gathering does not need loot rights.
        if (!bot->isAllowedToLoot(creature) && !IsGatheringSkill(skillId))
            return false;
    }

    // Prevent bot from running to chests that are unlootable (e.g. Gunship Armory before completing the event) or on
    // respawn time
    GameObject* go = botAI->GetGameObject(guid);
    if (go && (go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NOT_SELECTABLE) || !go->isSpawned()))
        return false;

    // Conditional objects (quest chests, goobers, ...) are gated client-side on quest state.
    // A bot has no client, so make the same call the server makes for one.
    if (go && go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_INTERACT_COND) && !go->ActivateToQuest(bot))
        return false;

    auto canUseRequirement = [this, bot, botAI](LootLockRequirement const& requirement)
    {
        if (requirement.ReqItem)
            return bot->HasItemCount(requirement.ReqItem, 1);

        if (requirement.SkillId == SKILL_NONE)
            return true;

        bool const gatheringObject = requirement.SkillId == SKILL_HERBALISM || requirement.SkillId == SKILL_MINING ||
                                     requirement.SkillId == SKILL_SKINNING || requirement.SkillId == SKILL_ENGINEERING;
        Player* master = botAI->GetMaster();
        bool const hasActivePlayerMaster = master && !GET_PLAYERBOT_AI(master);
        // Economy EC5 (DECISIONS EC.11): room for the single take (its yield stacks, a slot is free, or full bags may
        // push out an item it beats), not a bag fill limit
        if (gatheringObject && !hasActivePlayerMaster && !GatherPassBy::HasRoom(botAI, guid))
            return false;

        if (requirement.SkillId == SKILL_FISHING || !botAI->HasSkill((SkillType)requirement.SkillId) ||
            requirement.ReqSkillValue > uint32(bot->GetSkillValue(requirement.SkillId)))
            return false;

        if (requirement.SkillId == SKILL_MINING && !bot->HasItemCount(756, 1) && !bot->HasItemCount(778, 1) &&
            !bot->HasItemCount(1819, 1) && !bot->HasItemCount(1893, 1) && !bot->HasItemCount(1959, 1) &&
            !bot->HasItemCount(2901, 1) && !bot->HasItemCount(9465, 1) && !bot->HasItemCount(20723, 1) &&
            !bot->HasItemCount(40772, 1) && !bot->HasItemCount(40892, 1) && !bot->HasItemCount(40893, 1))
            return false;

        if (requirement.SkillId == SKILL_SKINNING && !bot->HasItemCount(7005, 1) && !bot->HasItemCount(40772, 1) &&
            !bot->HasItemCount(40893, 1) && !bot->HasItemCount(12709, 1) && !bot->HasItemCount(19901, 1))
            return false;

        return true;
    };

    if (_lockRequirementCount)
    {
        for (uint8 i = 0; i < _lockRequirementCount; ++i)
        {
            LootLockRequirement const& requirement = _lockRequirements[i];
            if (go && go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_LOCKED) && !requirement.ReqItem &&
                requirement.SkillId == SKILL_NONE)
                continue;

            if (!canUseRequirement(requirement))
                continue;

            skillId = requirement.SkillId;
            reqSkillValue = requirement.ReqSkillValue;
            reqItem = requirement.ReqItem;
            _lockType = requirement.LockType;
            return true;
        }

        return false;
    }

    return !_hasUnsupportedLockRequirement && canUseRequirement({skillId, reqSkillValue, reqItem, 0});
}

bool LootObjectStack::AddKill(ObjectGuid guid)
{
    bool const instance = bot->GetMap()->Instanceable();
    bool const added = Add(guid, MoveToLootRules::KillReach(BotKind::KeepsPossessions(bot), instance));
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return added;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    context->GetValue<LootObject>("nearest loot")->Reset();
    // The walk to a chest or a node keeps its target while it runs: the kill comes before it (planner PX.14)
    ObjectGuid const target = context->GetValue<LootObject>("loot target")->Get().guid;
    if (target && !HasInteraction() && !MoveToLootRules::OwnKill(target.IsCreature(), Reach(target)) &&
        MoveToLootRules::OwnKill(guid.IsCreature(), Reach(guid)))
        ClearSelection(target);
    return added;
}

bool LootObjectStack::Add(ObjectGuid guid, float reach)
{
    // A chest left in this stay is taken by no scan (QT41); a new stay, or the rule off, forgets it
    if (guid.IsGameObject() && _chests.Left(guid.GetRawValue()))
    {
        ChestStay();
        if (_chests.Left(guid.GetRawValue()))
            return false;
    }

    LootTargetList::iterator itr = availableLoot.find(guid);
    if (itr != availableLoot.end())
    {
        // Refresh instead of dropping the re-add, or the entry expires 30s after the first add
        // while the corpse is still there.
        LootTarget target = *itr;
        target.asOfTime = GetEpochTime().count();
        target.reach = std::max(target.reach, reach);
        availableLoot.erase(itr);
        availableLoot.insert(target);
        return false;
    }

    if (availableLoot.size() >= MAX_LOOT_OBJECT_COUNT)
        availableLoot.shrink(GetEpochTime().count() - 30);
    // A marked target stays here too (shrink): evicted, a later scan would open it and count its worth again
    if (availableLoot.size() >= MAX_LOOT_OBJECT_COUNT)
        std::erase_if(availableLoot, [](LootTarget const& target) { return target.IsReady() && !target.left.Left; });
    // Empty marks last until their object goes (PQ16), so a full list gives up the one seen longest ago
    if (availableLoot.size() >= MAX_LOOT_OBJECT_COUNT)
    {
        LootTargetList::iterator oldest = availableLoot.end();
        for (LootTargetList::iterator i = availableLoot.begin(); i != availableLoot.end(); ++i)
            if (i->left.Empty && (oldest == availableLoot.end() || i->asOfTime < oldest->asOfTime))
                oldest = i;
        if (oldest != availableLoot.end())
            availableLoot.erase(oldest);
    }
    if (availableLoot.size() >= MAX_LOOT_OBJECT_COUNT)
        return false;

    LootTarget target(guid);
    target.reach = reach;
    return availableLoot.insert(target).second;
}

void LootObjectStack::Remove(ObjectGuid guid)
{
    LootTargetList::iterator i = availableLoot.find(guid);
    if (i != availableLoot.end())
        availableLoot.erase(i);
}

void LootObjectStack::ForgetEmpty(ObjectGuid guid)
{
    LootTargetList::iterator itr = availableLoot.find(guid);
    if (itr != availableLoot.end() && itr->left.Empty)
        availableLoot.erase(itr);
}

void LootObjectStack::Clear()
{
    if (HasInteraction())
        Cancel("clear");
    availableLoot.clear();
}

bool LootObjectStack::PrepareLoot(ObjectGuid guid, bool encounter, uint32 now)
{
    _interaction.Observe(now, false);
    if (!CanAttemptLoot(guid))
        return false;

    bool const starting = !HasInteraction();
    if (!_interaction.Prepare(guid.GetRawValue(), now))
        return false;
    if (!starting)
        return true;

    PlayerbotAI* const ai = GET_PLAYERBOT_AI(bot);
    Player* const master = ai->GetMaster();
    _interactionMaster = master ? master->GetGUID() : ObjectGuid::Empty;
    _interactionMap = bot->GetMapId();
    _interactionInstance = bot->GetInstanceId();
    _encounterInteraction = encounter;
    ai->GetTravel().activeLootInteraction = this;
    ai->AddWork(BotWork::Loot);
    return true;
}

void LootObjectStack::BeginLoot(ObjectGuid guid, uint32 now)
{
    if ((!HasInteraction() && !PrepareLoot(guid, false, now)) || !_interaction.Begin(guid.GetRawValue(), now))
        return;

    Spell const* spell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!spell)
        spell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (spell && (spell->m_targets.GetGOTargetGUID() == guid || spell->m_targets.GetUnitTargetGUID() == guid))
        _castSpellId = spell->GetSpellInfo()->Id;

    Trace("request", "issued");
}

bool LootObjectStack::OwnsCast(Spell const* spell) const
{
    if (!spell || !_castSpellId || spell->GetSpellInfo()->Id != _castSpellId)
        return false;

    ObjectGuid const guid = InteractionGuid();
    return guid && (spell->m_targets.GetGOTargetGUID() == guid || spell->m_targets.GetUnitTargetGUID() == guid);
}

static void QueueLootRelease(Player* bot, ObjectGuid guid)
{
    WorldPacket* packet = new WorldPacket(CMSG_LOOT_RELEASE, 8);
    *packet << guid;
    bot->GetSession()->QueuePacket(packet);
}

bool LootObjectStack::LootOpened(ObjectGuid guid)
{
    if (!_interaction.Open(guid.GetRawValue(), getMSTime()))
        return false;

    // The open's row (planner PN40): its TravelLootRelease comes at least the window's hold later
    EventLog::Emit(bot, EventLog::EventType::TravelLootOpen,
                   guid.IsGameObject() ? "object"
                   : guid.IsItem()     ? "item"
                                       : "corpse",
                   InteractionGeneration(), static_cast<int64>(guid.GetRawValue()));
    Trace("open", "response");
    return true;
}

void LootObjectStack::CompleteResponse(ObjectGuid guid, uint32 gold, uint32 stored, bool leftForRoom, bool keepsEmpty,
                                       bool nothing, bool refused, bool again, bool rolling)
{
    LootInteraction::CompleteResponse(
        _interaction, guid.GetRawValue(), gold, stored, guid.IsGameObject() || keepsEmpty, leftForRoom, nothing,
        refused, again, getMSTime(), LootInteraction::HoldMs(urand(0, LootInteraction::HoldSpreadMs), stored),
        [&] { DeferLoot(guid, "open"); }, [&] { LeaveLoot(guid, stored); }, [&] { LeaveEmptyLoot(guid, rolling); },
        [&] { Remove(guid); }, [&] { QueueLootRelease(bot, guid); });
}

bool LootObjectStack::AcceptUnsolicitedLoot(ObjectGuid guid)
{
    if (guid == InteractionGuid())
        return false;
    if (IsDeferred(guid))
    {
        if (bot->GetLootGUID() == guid)
            bot->GetSession()->DoLootRelease(guid);
        return false;
    }
    return bot->GetLootGUID() == guid;
}

void LootObjectStack::ClearSelection(ObjectGuid guid)
{
    AiObjectContext* const context = GET_PLAYERBOT_AI(bot)->GetAiObjectContext();
    auto* const target = context->GetValue<LootObject>("loot target");
    if (target->Get().guid == guid)
        target->Set(LootObject());
    context->GetValue<bool>("can loot")->Reset();
}

void LootObjectStack::Finish()
{
    ClearSelection(InteractionGuid());
    _interaction.Clear();
    _castSpellId = 0;
    PlayerbotAI* const owner = GET_PLAYERBOT_AI(bot);
    owner->GetTravel().activeLootInteraction = nullptr;
    owner->EndWork(BotWork::Loot);
}

void LootObjectStack::Cancel(std::string_view reason)
{
    ObjectGuid const guid = InteractionGuid();
    if (!guid)
        return;

    for (CurrentSpellTypes const slot : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (OwnsCast(bot->GetCurrentSpell(slot)))
            bot->InterruptSpell(slot);

    if (bot->GetLootGUID() == guid)
    {
        bot->GetSession()->DoLootRelease(guid);
        Trace("release", reason);
    }
    DeferLoot(guid, NoFailure(reason) ? std::string_view() : std::string_view("open"));
    if (WorldLog::Active())
        EventLog::Emit(bot, EventLog::EventType::TravelLootDefer, std::string(reason).c_str(), InteractionGeneration(),
                       static_cast<int64>(guid.GetRawValue()));
    Trace("defer", reason);
    Finish();
}

void LootObjectStack::Observe(uint32 now, bool canMove)
{
    ObjectGuid const guid = InteractionGuid();
    if (!guid)
        return;

    Player* const master = GET_PLAYERBOT_AI(bot)->GetMaster();
    if (bot->GetMapId() != _interactionMap || bot->GetInstanceId() != _interactionInstance ||
        (master ? master->GetGUID() : ObjectGuid::Empty) != _interactionMaster)
        return Cancel("owner");
    if (!bot->IsAlive())
        return Cancel("death");
    if (bot->IsInCombat() && !_encounterInteraction)
        return Cancel("combat");

    if (_interaction.Current == LootInteraction::Phase::AwaitingRelease)
    {
        // The held window's release when its hold has passed (planner PN40); the core closes it before a later look
        LootInteraction::ReleaseWhenDue(_interaction, now,
                                        [&]
                                        {
                                            QueueLootRelease(bot, guid);
                                            Trace("hold", "due");
                                        });
        if (LootInteraction::ConsumeClosed(
                _interaction, bot->GetLootGUID().GetRawValue(),
                GET_PLAYERBOT_AI(bot)->GetTravel().completedLootInteractions,
                [&](char const* detail)
                {
                    _interaction.Released(now, urand(LootInteraction::StandMinMs, LootInteraction::StandMaxMs));
                    EventLog::Emit(bot, EventLog::EventType::TravelLootRelease, detail, InteractionGeneration(),
                                   static_cast<int64>(guid.GetRawValue()));
                    Trace("release", detail);
                    Finish();
                    GatherPassBy::OfferHide(GET_PLAYERBOT_AI(bot), guid);
                }))
            return;
    }
    else
    {
        WorldObject* const object = ObjectAccessor::GetWorldObject(*bot, guid);
        if (!object || (object->IsGameObject() && !object->ToGameObject()->isSpawned()) ||
            (object->IsCreature() && object->ToCreature()->IsAlive()))
            return Cancel("invalid");
    }

    _interaction.Observe(now, !canMove);
}

void LootObjectStack::Trace(std::string_view event, std::string_view detail)
{
    GET_PLAYERBOT_AI(bot)->GetTravel().TraceTravelInteraction(event, detail, InteractionGuid(),
                                                              InteractionGeneration());
}

void LootObjectStack::DeferLoot(ObjectGuid guid, std::string_view leftFor)
{
    // A chest the rule took is tried once: not reached or not opened, it is left for the stay
    if (!leftFor.empty() && _chests.Leave(guid.GetRawValue()))
    {
        WorldObject* const object = ObjectAccessor::GetWorldObject(*bot, guid);
        float const trip = GET_PLAYERBOT_AI(bot)->GetTravel().Trip() ? 1.0f : 0.0f;
        Remove(guid);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "chest", leftFor,
                           object ? bot->GetExactDist(object) : 0.0f,
                           {{"entry", static_cast<float>(guid.GetEntry())}, {"trip", trip}});
        return;
    }

    LootTargetList::iterator const itr = availableLoot.find(guid);
    LootTarget target = itr == availableLoot.end() ? LootTarget(guid) : *itr;
    if (itr != availableLoot.end())
        availableLoot.erase(itr);
    target.asOfTime = GetEpochTime().count();
    if (leftFor.empty())
        target.Defer();
    else
        target.Fail(CurrentStay());
    availableLoot.insert(target);
}

void LootObjectStack::LeaveLoot(ObjectGuid guid, uint32 stored)
{
    LootTarget target(guid);
    LootTargetList::iterator itr = availableLoot.find(guid);
    if (itr != availableLoot.end())
    {
        target = *itr;
        availableLoot.erase(itr);
    }

    target.asOfTime = GetEpochTime().count();
    target.left.Leave(LootInteraction::FreeAfterStore(WorldTravel::FreeGeneralSlots(bot), stored));
    availableLoot.insert(target);
}

void LootObjectStack::LeaveEmptyLoot(ObjectGuid guid, bool rolling)
{
    LootTarget target(guid);
    LootTargetList::iterator itr = availableLoot.find(guid);
    if (itr != availableLoot.end())
    {
        target = *itr;
        availableLoot.erase(itr);
    }

    target.asOfTime = GetEpochTime().count();
    Creature const* const corpse = guid.IsGameObject() ? nullptr : ObjectAccessor::GetCreature(*bot, guid);
    if (corpse)
    {
        // The window is older than the corpse's state now: a roll it showed may have ended since, which is one more
        // look
        LootInteraction::CorpseLook look = LookAt(bot, corpse);
        look.Waits |= rolling;
        target.left.LeaveCorpse(look);
    }
    else
        target.left.LeaveEmpty();
    availableLoot.insert(target);
}

bool LootObjectStack::CanAttemptLoot(ObjectGuid guid) const
{
    return _interaction.AllowsAttempt(guid.GetRawValue()) && !IsDeferred(guid);
}

bool LootObjectStack::WasLeft(ObjectGuid guid) const
{
    LootTargetList::const_iterator itr = availableLoot.find(guid);
    return itr != availableLoot.end() && Marked(*itr);
}

bool LootObjectStack::Marked(LootTarget const& target) const
{
    if (!target.left.Left || !target.left.Corpse)
        return target.left.Left;
    Creature const* const corpse = ObjectAccessor::GetCreature(*bot, target.guid);
    return !corpse || target.left.StandsOn(LookAt(bot, corpse));
}

float LootObjectStack::Reach(ObjectGuid guid) const
{
    LootTargetList::const_iterator itr = availableLoot.find(guid);
    return itr != availableLoot.end() ? itr->reach : 0.0f;
}

uint32 LootObjectStack::CurrentStay() const
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return 0;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    return ChestRules::StayOf(trip, trip ? trip->tripId : 0, bot->IsInFlight(), AtWork(botAI->rpgInfo.GetStatus()),
                              botAI->rpgInfo.startT);
}

uint32 LootObjectStack::ChestStay()
{
    uint32 const stay = CurrentStay();
    if (stay == _chests.Stay())
        return stay;

    // The last stay's chests are fetched from afar no longer
    for (ChestRules::Ledger::Entry const& entry : _chests.Chests())
        if (entry.state == ChestRules::Ledger::State::Taken)
            Unreach(ObjectGuid(entry.chest));
    _chests.Begin(stay);
    return stay;
}

void LootObjectStack::TakeChest(ObjectGuid guid, float reach)
{
    if (uint64 const forgotten = _chests.Take(guid.GetRawValue()))
        Unreach(ObjectGuid(forgotten));
    Add(guid, reach);
}

void LootObjectStack::RefuseChest(ObjectGuid guid)
{
    if (uint64 const forgotten = _chests.Refuse(guid.GetRawValue()))
        Unreach(ObjectGuid(forgotten));
}

void LootObjectStack::Unreach(ObjectGuid guid)
{
    LootTargetList::iterator itr = availableLoot.find(guid);
    if (itr == availableLoot.end() || itr->reach <= 0.0f)
        return;

    LootTarget target = *itr;
    target.reach = 0.0f;
    availableLoot.erase(itr);
    availableLoot.insert(target);
}

bool LootObjectStack::IsDeferred(ObjectGuid guid) const
{
    LootTargetList::const_iterator itr = availableLoot.find(guid);
    if (itr == availableLoot.end())
        return false;

    if (itr->GivenUp() ? !itr->GivenUpOver(CurrentStay()) : !itr->IsReady())
        return true;
    // The bag scan runs only for a target left for room
    if (!itr->left.Left)
        return false;
    return itr->left.Empty ? Marked(*itr) : itr->left.Blocks(WorldTravel::FreeGeneralSlots(bot));
}

LootObject LootObjectStack::GetLoot(float maxDistance) { return GetNearest(maxDistance); }

LootObject LootObjectStack::GetNearest(float maxDistance)
{
    availableLoot.shrink(GetEpochTime().count() - 30);
    if (!_chests.Empty())
        ChestStay();  // a chest of a stay that ended is an ordinary target again

    LootObject nearest;
    float nearestDistance = std::numeric_limits<float>::max();
    bool nearestOwnKill = false;
    std::optional<uint32> freeSlots;       // read once, and only when a target was left for room
    std::optional<WorldPvp::Cover> cover;  // World PvP WP67b: read once, for the first target the bot would walk to
    std::optional<uint32> stay;            // read once, and only when a target was given up
    // While the bot guards a quest's giver it takes no chest, vein or herb (planner PQ18); their marks stay
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    bool const guards = botAI && botAI->rpgMemos.scene.quest;
    // A bot told to wait walks to no loot, so only what it reaches from where it stands is loot for it: anything
    // farther would hold its rest (dungeons DN24a)
    bool const waits = botAI && botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT);

    for (LootTargetList::iterator i = availableLoot.begin(); i != availableLoot.end();)
    {
        ObjectGuid guid = i->guid;

        if ((!i->GivenUp() && !i->IsReady()) || (guards && guid.IsGameObject()))
        {
            ++i;
            continue;
        }

        WorldObject* worldObj = ObjectAccessor::GetWorldObject(*bot, guid);
        if (!worldObj)
        {
            i = availableLoot.erase(i);
            continue;
        }

        if (i->GivenUp())
        {
            if (!stay)
                stay = CurrentStay();
            if (!i->GivenUpOver(*stay))
            {
                ++i;
                continue;
            }
            LootTarget target = *i;
            target.Reconsider();
            target.asOfTime = GetEpochTime().count();
            i = availableLoot.insert(availableLoot.erase(i), target);
        }

        // A corpse's mark that ended (LeftForRoom::StandsOn) leaves an ordinary target
        if (i->left.Corpse && !Marked(*i))
        {
            LootTarget target = *i;
            target.left = {};
            target.asOfTime = GetEpochTime().count();
            i = availableLoot.insert(availableLoot.erase(i), target);
        }

        GameObject const* const object = i->left.Empty ? worldObj->ToGameObject() : nullptr;
        if (object && i->left.EmptyEnds(object->isSpawned()))
        {
            i = availableLoot.erase(i);
            continue;
        }

        if (i->left.Left && !i->left.Empty && !freeSlots)
            freeSlots = WorldTravel::FreeGeneralSlots(bot);
        if (i->left.Left && i->left.Blocks(freeSlots.value_or(0)))
        {
            ++i;
            continue;
        }

        float distance = bot->GetDistance(worldObj);

        // A target the pass-by gate let through (professions WR13c) is fetched from its reach
        bool const ownKill = MoveToLootRules::OwnKill(guid.IsCreature(), i->reach);
        if (!MoveToLootRules::Sooner(ownKill, distance, nearestOwnKill, nearestDistance) ||
            (maxDistance && distance > std::max(maxDistance, i->reach)))
        {
            ++i;
            continue;
        }

        // Loot beside a player the bot keeps away from stays there, unless the bot stands at it
        if (distance > INTERACTION_DISTANCE)
        {
            if (!cover)
                cover = WorldPvp::LookForCover(botAI);
            if (WorldPvp::Covers(*cover, bot, worldObj) && !Steering::HeldByThreat(botAI, false))
            {
                ++i;
                continue;
            }
        }

        LootObject lootObject(bot, guid);
        lootObject.chest = _chests.Taken(guid.GetRawValue());
        if (!lootObject.IsLootPossible(bot) || (waits && !lootObject.IsAtInteractDistance(bot)))
        {
            ++i;
            continue;
        }

        nearestDistance = distance;
        nearestOwnKill = ownKill;
        nearest = lootObject;
        ++i;
    }

    return nearest;
}
