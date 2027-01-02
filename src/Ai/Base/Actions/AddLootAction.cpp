/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AddLootAction.h"

#include "BotTravel.h"
#include "CellImpl.h"
#include "DBCStores.h"
#include "Event.h"
#include "GameObject.h"
#include "GatherPassBy.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "LootObjectStack.h"
#include "MoveSpline.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "RpgMemos.h"
#include "ServerFacade.h"
#include "WorldLog.h"

namespace
{
// The two ways a loot object comes out with a skill (LootObject::Refresh, IsLootPossible), tested on the objects
// Refresh reads: a skinnable corpse, or a game object whose lock has a skill case with an index and a skill (the two
// ids Refresh reads as a plain lock have none). False: the loot object's skill stays SKILL_NONE (LG8)
bool MayGetSkill(PlayerbotAI* botAI, ObjectGuid guid)
{
    if (Creature* creature = botAI->GetCreature(guid))
        return creature->getDeathState() == DeathState::Corpse &&
               creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE);

    GameObject* go = botAI->GetGameObject(guid);
    if (!go || go->GetEntry() == 13891 || go->GetEntry() == 19535)
        return false;
    uint32 const lockId = go->GetGOInfo()->GetLockId();
    LockEntry const* lock = lockId ? sLockStore.LookupEntry(lockId) : nullptr;
    if (!lock)
        return false;
    for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
        if (lock->Type[i] == LOCK_KEY_SKILL && lock->Index[i] &&
            SkillByLockType(LockType(lock->Index[i])) != SKILL_NONE)
            return true;
    return false;
}

// AddAllLootAction::AddLoot; known: GatherPassBy::Admit's
bool AddPassed(PlayerbotAI* botAI, ObjectGuid guid, LootObject const* known)
{
    if (guid.IsGameObject() && sPlayerbotAIConfig.DisallowedGameObjects.contains(guid.GetEntry()))
        return false;

    // A gather node or a skinnable corpse passes the gather rules first (professions WR13c); refused, it leaves the
    // stack (planner-4 PW17)
    return GatherPassBy::Settle(botAI, guid, known);
}

// Within the loot distance of the bot or of the walk that runs, from the bot to the walk's end (planner PK.5b)
bool BesideTheWay(Player* bot, GameObject const* go)
{
    float const lootYards = sPlayerbotAIConfig.LootDistance;
    if (bot->GetExactDist(go) <= lootYards)
        return true;
    Movement::MoveSpline const* const spline = bot->movespline;
    if (spline->Finalized() || spline->onTransport)
        return false;

    ChestRules::Point const chest{go->GetPositionX(), go->GetPositionY(), go->GetPositionZ()};
    ChestRules::Point from{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    for (int32 i = spline->_currentSplineIdx() + 1; i <= spline->_Spline().last(); ++i)
    {
        G3D::Vector3 const& point = spline->_Spline().getPoint(i);
        ChestRules::Point const to{point.x, point.y, point.z};
        if (ChestRules::YardsToWay(chest, from, to) <= lootYards)
            return true;
        from = to;
    }
    return false;
}
}  // namespace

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

    // A gather node passes the gather rules here too, as at a scan (planner-4 PW17)
    return GatherPassBy::Settle(botAI, guid);
}

bool AddAllLootAction::Execute(Event /*event*/)
{
    bool added = false;

    // A bot that guards a quest's giver looks for corpses only (planner PQ18)
    bool const guards = botAI->rpgMemos.scene.quest;
    if (!guards)
    {
        GuidVector gos = context->GetValue<GuidVector>("nearest game objects")->Get();
        for (GuidVector::iterator i = gos.begin(); i != gos.end(); i++)
            added |= AddLoot(*i);
    }

    GuidVector corpses = context->GetValue<GuidVector>("nearest corpses")->Get();
    for (GuidVector::iterator i = corpses.begin(); i != corpses.end(); i++)
        added |= AddLoot(*i);

    // The same look offers a living creature that gives a material the skill path lacks (economy EC9b)
    if (!guards)
        GatherPassBy::LookForKill(botAI);

    return added;
}

bool AddLootAction::isUseful() { return true; }

bool AddAllLootAction::isUseful() { return true; }

bool AddAllLootAction::AddLoot(ObjectGuid guid) { return AddPassed(botAI, guid, nullptr); }

// Once a second (the timer, no chance): each chest of the bot's nearest objects is judged once per stay. Not one the
// rule takes (gather nodes keep the gather rules, quest objects their quest), or one the bot cannot open: refused for
// the stay. One not ready, out of sight or out of line of sight: judged again at a later scan. One it can open: a loot
// target fetched from the sight distance, the loot path's from there (walk, open, loot), kept in the stack while it
// stands ready in sight (the stack forgets a target 30 s after its last add). On a trip the bot looks on foot only and
// takes what stands beside its way (planner PK.5b), from the sight distance too: a walking bot checks 5 s and more
// apart, 35 yd and farther, and its walk keeps the order to the chest waiting for up to 5 s. Its cost is the engine's
// PerfMonitor action row "add chest loot" (QT.37: the nights read it).
bool AddChestLootAction::Execute(Event /*event*/)
{
    LootObjectStack* const stack = AI_VALUE(LootObjectStack*, "available loot");
    bool const trip = botAI->GetTravel().Trip();
    bool const carried = bot->IsMounted() || bot->IsInFlight() || bot->IsFlying() || bot->GetTransport();
    if (!ChestRules::Looks(stack->ChestStay(), trip, carried))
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
        if (trip && !BesideTheWay(bot, go))
            continue;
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
                           {{"entry", static_cast<float>(go->GetEntry())}, {"trip", trip ? 1.0f : 0.0f}});
        taken = true;
    }
    return taken;
}

bool AddGatheringLootAction::AddLoot(ObjectGuid guid)
{
    // A count row, one per object offered: the step's `loot refresh` reads per object against it (LG8)
    if (PerfMonitor::IsEnabled())
    {
        static PerformanceData* const objectRow = sPerfMonitor.acquire(PERF_MON_TOTAL, "gathering loot object");
        PerfMonitor::CountCall(objectRow);
    }

    // One the skill test below refuses is refused before its loot object is built (LG8)
    if (!MayGetSkill(botAI, guid))
        return false;

    LootObject loot(bot, guid);
    if (loot.IsEmpty() || !loot.IsLootPossible(bot, true) || loot.skillId == SKILL_NONE)
        return false;

    return AddPassed(botAI, guid, &loot);
}
