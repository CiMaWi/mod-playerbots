/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WantedThings.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "BotEvents.h"
#include "Creature.h"
#include "GameObject.h"
#include "LootObjectStack.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgQuestCamp.h"
#include "ObjectVisibilityContainer.h"
#include "PerfMonitor.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldObjectScript.h"

namespace
{
using WantedRules::Kind;

// The order may leave a target far off its way and take it from here
constexpr float ORDER_NEAR_YARDS = 40.0f;

// The unit flags that say whether a unit can be used, attacked or skinned
constexpr uint32 USE_FLAGS = UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_IMMUNE_TO_PC |
                             UNIT_FLAG_NON_ATTACKABLE_2 | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_SKINNABLE;

// The distances of the looks that take each kind: FindQuestGiver, SeekTarget and SeekObject, the loot stack (a gather
// node or a chest may be let in from the sight distance), NearestEnemyPlayersValue
WantedRules::Reaches ReachesOf()
{
    PlayerbotAIConfig const& config = sPlayerbotAIConfig;
    WantedRules::Reaches reaches;
    reaches[Kind::Giver] = {NewRpgHelpers::QUEST_GIVER_SEARCH_DISTANCE};
    reaches[Kind::Order] = {std::min(NewRpgInternal::QUEST_SCAN_YARDS, config.SightDistance), ORDER_NEAR_YARDS};
    reaches[Kind::Object] = {config.SightDistance, config.LootDistance};
    reaches[Kind::Corpse] = {config.LootDistance};
    reaches[Kind::Enemy] = {config.GrindDistance};
    return reaches;
}

// Whether the bot's order seeks this thing (QuestOrderRun::seeks, a gather stop's creature)
bool OrderSeeks(PlayerbotAI* botAI, WorldObject const* object)
{
    uint32 const entry = object->GetEntry();
    bool const isObject = object->IsGameObject();
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data))
        return !isObject && gather->creatureEntry == entry;

    auto const* const work = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    if (!work)
        return false;

    for (Planner::QuestOrderSeek const& seek : work->order.seeks)
        if (seek.entry == entry && seek.object == isObject)
            return true;

    // A quest worked without an order names its targets itself
    if (work->order.seeks.empty() && work->quest)
        for (int32 const named : work->quest->RequiredNpcOrGo)
            if (named && named == (isObject ? -static_cast<int32>(entry) : static_cast<int32>(entry)))
                return true;
    return false;
}

// The kinds the thing may be wanted as: a few reads. The full judgement comes when it is near enough (Wants)
uint8 KindsOf(PlayerbotAI* botAI, WorldObject const* object)
{
    Player* const bot = botAI->GetBot();
    uint8 kinds = 0;
    if (Player const* const player = object->ToPlayer())
        return player != bot && player->IsHostileTo(bot) ? WantedRules::Bit(Kind::Enemy) : 0;

    if (Creature const* const creature = object->ToCreature())
    {
        if (!creature->IsAlive())
            return creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE) ||
                           creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE)
                       ? WantedRules::Bit(Kind::Corpse)
                       : 0;

        if (creature->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER))
            kinds |= WantedRules::Bit(Kind::Giver);
    }
    else if (GameObject const* const go = object->ToGameObject())
    {
        if (go->GetGoType() == GAMEOBJECT_TYPE_QUESTGIVER)
            kinds |= WantedRules::Bit(Kind::Giver);
        else if (go->GetGoType() == GAMEOBJECT_TYPE_CHEST &&
                 !sPlayerbotAIConfig.DisallowedGameObjects.contains(go->GetEntry()))
            kinds |= WantedRules::Bit(Kind::Object);
    }
    else
        return 0;

    if (OrderSeeks(botAI, object))
        kinds |= WantedRules::Bit(Kind::Order);
    return kinds;
}

// What the game says about the use of the thing, in one number: the hook names a changed field, this compares its value
uint64 KeyOf(WorldObject const* object)
{
    constexpr uint64 MIX_PRIME = 1099511628211ULL;  // FNV-1a's
    uint64 key = 0;
    auto const add = [&key](uint32 value) { key = (key ^ value) * MIX_PRIME; };
    if (Unit const* const unit = object->ToUnit())
    {
        add(unit->GetUInt32Value(UNIT_FIELD_FLAGS) & USE_FLAGS);
        add(unit->GetFaction());
        add(unit->IsAlive());
        if (unit->IsPlayer())
        {
            add(unit->IsPvP());
            add(unit->IsFFAPvP());
        }
        else
        {
            add(unit->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER));
            add(unit->GetUInt32Value(UNIT_DYNAMIC_FLAGS) & UNIT_DYNFLAG_LOOTABLE);
        }
    }
    else if (GameObject const* const go = object->ToGameObject())
    {
        add(go->GetUInt32Value(GAMEOBJECT_FLAGS));
        add(go->GetUInt32Value(GAMEOBJECT_FACTION));
        add(go->GetGoState());
        add(go->isSpawned());
    }
    return key;
}

// The full judgement: the tests of the look that would take the thing, without what changes the bot's state
bool Wants(PlayerbotAI* botAI, WorldObject* object, Kind kind)
{
    Player* const bot = botAI->GetBot();
    switch (kind)
    {
        case Kind::Giver:
            return !Planner::GiverRefused(botAI, object->GetGUID()) &&
                   NewRpgHelpers::CanInteractWithQuestGiver(bot, object) &&
                   NewRpgHelpers::HasQuestToAcceptOrReward(bot, object, botAI->testConstraints);
        case Kind::Order:
            return OrderSeeks(botAI, object);
        case Kind::Object:
        case Kind::Corpse:
        {
            LootObject loot(bot, object->GetGUID());
            return !loot.IsEmpty() && loot.IsLootPossible(bot, true);
        }
        case Kind::Enemy:
            return bot->IsValidAttackTarget(object->ToPlayer());
        default:
            return false;
    }
}

void Judge(PlayerbotAI* botAI, WorldObject const* object, bool seen)
{
    uint8 const kinds = KindsOf(botAI, object);
    botAI->wanted->list.Put(object->GetGUID().GetRawValue(), kinds, kinds ? KeyOf(object) : 0, seen);
}

// The list follows the notes, or the whole view after a change of the bot
void TakeNotes(PlayerbotAI* botAI, VisibleWorldObjectsMap const& view)
{
    WantedThings::Store& store = *botAI->wanted;
    bool sort = false;
    store.taken.clear();
    {
        std::lock_guard<std::mutex> guard(store.notesLock);
        store.taken.swap(store.notes);
        sort = std::exchange(store.sortDue, false);
    }

    if (sort)
    {
        store.list.Clear();
        for (auto const& [guid, object] : view)
            Judge(botAI, object, true);
        return;
    }

    for (WantedThings::Note const& note : store.taken)
        if (auto const found = view.find(note.guid); found != view.end())
            Judge(botAI, found->second, note.seen);
}

void Add(PlayerbotAI* botAI, WorldObject const* object, bool seen)
{
    if (!object->IsUnit() && !object->IsGameObject())
        return;

    WantedThings::Store& store = *botAI->wanted;
    std::lock_guard<std::mutex> guard(store.notesLock);
    store.notes.push_back({object->GetGUID(), seen});
    // Under the lock, as Update ends the bit under it: no note is left without its bit
    botAI->AddWork(BotWork::Sight);
}

// What the looks read from a cache is read anew: the thing may have come after the last read
void ForgetCaches(PlayerbotAI* botAI, uint8 asks)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (asks & WantedRules::Bit(Kind::Giver))
        context->GetValue<ObjectGuid>("new rpg quest giver")->Reset();
    if (asks & WantedRules::Bit(Kind::Object))
        context->GetValue<GuidVector>("nearest game objects")->Reset();
    if (asks & WantedRules::Bit(Kind::Enemy))
        context->GetValue<GuidVector>("nearest enemy players")->Reset();
}

void CountWakes(uint8 asks)
{
    for (uint8 kind = 0; kind < WantedRules::KINDS; ++kind)
        if (asks & WantedRules::Bit(Kind(kind)))
            PerfMonitor::CountCall(
                sPerfMonitor.acquire(PERF_MON_TOTAL, std::string("Sight wake: ") + WantedRules::Name(Kind(kind))));
}
}  // namespace

void WantedThings::NoteSeen(PlayerbotAI* botAI, WorldObject const* object) { Add(botAI, object, true); }

void WantedThings::NoteUseChanged(PlayerbotAI* botAI, WorldObject const* object) { Add(botAI, object, false); }

void WantedThings::NoteBotChanged(PlayerbotAI* botAI)
{
    Store& store = *botAI->wanted;
    std::lock_guard<std::mutex> guard(store.notesLock);
    store.sortDue = true;
    botAI->AddWork(BotWork::Sight);
}

void WantedThings::Update(PlayerbotAI* botAI)
{
    Store& store = *botAI->wanted;
    Player* const bot = botAI->GetBot();
    uint32 const now = getMSTime();
    if (getMSTimeDiff(store.comparedMs, now) < WantedRules::CompareMs(bot->isMoving()))
        return;

    // A fight has its own looks; what the bot sees meanwhile waits on the list for its end
    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsInFlight())
        return;

    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "sight compare")
                                                          : nullptr);
    store.comparedMs = now;
    VisibleWorldObjectsMap const* const view = bot->GetObjectVisibilityContainer().GetVisibleWorldObjectsMap();
    if (!view)
        return;

    // A battleground's own looks go on; the bot sees all things anew when it leaves
    if (bot->InBattleground())
    {
        store.list.Clear();
        std::lock_guard<std::mutex> guard(store.notesLock);
        store.notes.clear();
        botAI->EndWork(BotWork::Sight);
        return;
    }

    TakeNotes(botAI, *view);

    WorldObject* object = nullptr;  // the thing yardsOf measured, for the judgement
    auto const yardsOf = [&](std::uint64_t guid) -> std::optional<float>
    {
        auto const found = view->find(ObjectGuid(guid));
        if (found == view->end())
            return std::nullopt;
        object = found->second;
        return bot->GetDistance(object);
    };
    auto const judge = [&](std::uint64_t /*guid*/, Kind kind) { return Wants(botAI, object, kind); };
    uint8 const asks = store.list.Compare(ReachesOf(), yardsOf, judge);
    if (asks && !TestConstraints::SightStopped(botAI->testConstraints))
    {
        botAI->Notify(BotEvents::Sight);
        ForgetCaches(botAI, asks);
        if (PerfMonitor::IsEnabled())
            CountWakes(asks);
    }

    if (!store.list.Empty())
        return;
    std::lock_guard<std::mutex> guard(store.notesLock);
    if (store.notes.empty() && !store.sortDue)
        botAI->EndWork(BotWork::Sight);
}

void WantedThings::Looked(PlayerbotAI* botAI) { botAI->wanted->list.Looked(); }

namespace
{
class WantedWorldObjectScript : public WorldObjectScript
{
public:
    WantedWorldObjectScript()
        : WorldObjectScript("WantedWorldObjectScript",
                            {WORLDOBJECTHOOK_ON_WORLD_OBJECT_SEEN, WORLDOBJECTHOOK_ON_WORLD_OBJECT_USE_CHANGED})
    {
    }

    void OnWorldObjectSeen(WorldObject* object, Player* player) override
    {
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player))
            WantedThings::NoteSeen(botAI, object);
    }

    void OnWorldObjectUseChanged(WorldObject* object, Player* player, uint8 /*changes*/) override
    {
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player))
            WantedThings::NoteUseChanged(botAI, object);
    }
};
}  // namespace

void AddWantedScripts() { new WantedWorldObjectScript(); }
