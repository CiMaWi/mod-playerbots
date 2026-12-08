/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AddLootAction.h"

#include "CellImpl.h"
#include "Event.h"
#include "GameObject.h"
#include "GatherPassBy.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "LootObjectStack.h"
#include "ObjectMgr.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "WorldLog.h"

bool AddLootAction::Execute(Event event)
{
    ObjectGuid guid = event.getObject();
    if (!guid)
        return false;

    GameObject* go = botAI->GetGameObject(guid);
    if (!go || go->GetGoType() == GAMEOBJECT_TYPE_QUESTGIVER ||
        sPlayerbotAIConfig.DisallowedGameObjects.contains(go->GetEntry()))
        return false;

    LootObject loot(bot, guid);
    if (loot.IsEmpty() || !loot.IsLootPossible(bot))
        return false;

    return AI_VALUE(LootObjectStack*, "available loot")->Add(guid);
}

bool AddAllLootAction::Execute(Event /*event*/)
{
    bool added = false;

    GuidVector gos = context->GetValue<GuidVector>("nearest game objects")->Get();
    for (GuidVector::iterator i = gos.begin(); i != gos.end(); i++)
        added |= AddLoot(*i);

    GuidVector corpses = context->GetValue<GuidVector>("nearest corpses")->Get();
    for (GuidVector::iterator i = corpses.begin(); i != corpses.end(); i++)
        added |= AddLoot(*i);

    return added;
}

bool AddLootAction::isUseful() { return true; }

bool AddAllLootAction::isUseful() { return true; }

bool AddAllLootAction::AddLoot(ObjectGuid guid)
{
    if (guid.IsGameObject() && sPlayerbotAIConfig.DisallowedGameObjects.contains(guid.GetEntry()))
        return false;

    // A gather node or a skinnable corpse passes the gather rules first (professions WR13c)
    float reach = 0.0f;
    if (!GatherPassBy::Admit(botAI, guid, reach))
        return false;
    return AI_VALUE(LootObjectStack*, "available loot")->Add(guid, reach);
}

// Once a second (the timer, no chance): each chest of the bot's nearest objects is judged once per stay. Not one the
// rule takes (gather nodes keep the gather rules, quest objects their quest), or one the bot cannot open: refused for
// the stay. One not ready, out of sight or out of line of sight: judged again at a later scan. One it can open: a loot
// target fetched from the sight distance, the loot path's from there (walk, open, loot), kept in the stack while it
// stands ready in sight (the stack forgets a target 30 s after its last add). Off during a trip. Its cost
// is the engine's PerfMonitor action row "add chest loot" (QT.37: the nights read it).
bool AddChestLootAction::Execute(Event /*event*/)
{
    LootObjectStack* const stack = AI_VALUE(LootObjectStack*, "available loot");
    if (!stack->ChestStay())
        return false;

    float const sight = std::min(ChestRules::SIGHT_CAP_YARDS, sPlayerbotAIConfig.SightDistance);
    bool taken = false;
    for (ObjectGuid const guid : AI_VALUE(GuidVector, "nearest game objects"))
    {
        if (!guid.IsGameObject())
            continue;
        bool const kept = stack->TakenChest(guid);
        if (!kept && stack->MetChest(guid))
            continue;
        GameObject* const go = botAI->GetGameObject(guid);
        if (!go || go->GetGoType() != GAMEOBJECT_TYPE_CHEST)
            continue;

        GameObjectTemplate const* const info = go->GetGOInfo();
        GameObjectQuestItemList const* const questItems = sObjectMgr->GetGameObjectQuestItemList(go->GetEntry());
        if (!kept &&
            (!info->chest.lootId || info->chest.questId || go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_INTERACT_COND) ||
             (questItems && !questItems->empty()) || sPlayerbotAIConfig.DisallowedGameObjects.contains(go->GetEntry())))
        {
            stack->RefuseChest(guid);
            continue;
        }

        float const yards = bot->GetExactDist(go);
        if (!go->isSpawned() || go->GetGoState() != GO_STATE_READY || yards > sight)
            continue;
        if (kept)
        {
            stack->Add(guid, sight);
            continue;
        }
        // the static world only: the object's own model would hide its centre
        if (!bot->IsWithinLOSInMap(go, VMAP::ModelIgnoreFlags::M2, LINEOFSIGHT_CHECK_VMAP))
            continue;

        // The loot's own reading: a lock the bot has no key or skill for, a gather node's skill, nothing to loot
        LootObject loot(bot, guid);
        loot.chest = true;
        if (loot.IsEmpty() || loot.skillId == SKILL_HERBALISM || loot.skillId == SKILL_MINING ||
            !loot.IsLootPossible(bot))
        {
            stack->RefuseChest(guid);
            continue;
        }

        stack->TakeChest(guid, sight);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "chest", "seen", yards,
                           {{"entry", static_cast<float>(go->GetEntry())}});
        taken = true;
    }
    return taken;
}

bool AddGatheringLootAction::AddLoot(ObjectGuid guid)
{
    LootObject loot(bot, guid);
    if (loot.IsEmpty() || !loot.IsLootPossible(bot) || loot.skillId == SKILL_NONE)
        return false;

    return AddAllLootAction::AddLoot(guid);
}
