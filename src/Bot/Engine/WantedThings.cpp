/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WantedThings.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "BotEvents.h"
#include "Creature.h"
#include "GameEventScript.h"
#include "GameObject.h"
#include "LootObjectStack.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgQuestCamp.h"
#include "ObjectVisibilityContainer.h"
#include "PerfMonitor.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerScript.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestOrderWait.h"
#include "ScriptMgr.h"
#include "SpellMgr.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldObjectScript.h"

namespace
{
using WantedRules::Kind;

// The order may leave a target far off its way and take it from here
constexpr float ORDER_NEAR_YARDS = 40.0f;
// An enemy player in sight is looked at again this often (plan 4, LI27g: every 2 s while something wanted is in sight)
constexpr uint32 ENEMY_AGAIN_MS = 2000;

// The unit flags that say whether a unit can be used, attacked or skinned
constexpr uint32 USE_FLAGS = UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_ATTACKABLE_1 | UNIT_FLAG_IMMUNE_TO_PC |
                             UNIT_FLAG_NON_ATTACKABLE_2 | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_SKINNABLE;

// The starts and stops of game events. A bot compares it with its own copy (Facts): no look of all bots at once
std::atomic<uint32> gameEvents{0};

// FNV-1a over whole numbers
struct Mix
{
    uint64 key = 0;
    void Add(uint32 value) { key = (key ^ value) * 1099511628211ULL; }
};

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
    // Whether a bot enters on an enemy in sight follows its enthusiasm, both sides' health and who stands by
    reaches[Kind::Enemy] = {config.GrindDistance, 0.0f, ENEMY_AGAIN_MS};
    return reaches;
}

// Whether the bot's order seeks this thing (QuestOrderRun::seeks, a gather stop's creature)
bool OrderSeeks(PlayerbotAI* botAI, uint32 entry, bool isObject)
{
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

// The kinds the thing itself is of, the same for every bot: a few reads of the thing, safe where the hooks run
uint8 OwnKinds(WorldObject const* object)
{
    if (object->IsPlayer())
        return WantedRules::Bit(Kind::Enemy);
    if (Creature const* const creature = object->ToCreature())
    {
        if (creature->IsAlive())
            return creature->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) ? WantedRules::Bit(Kind::Giver) : 0;
        return creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE) ||
                       creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE)
                   ? WantedRules::Bit(Kind::Corpse)
                   : 0;
    }
    GameObject const* const go = object->ToGameObject();
    if (go && go->GetGoType() == GAMEOBJECT_TYPE_QUESTGIVER)
        return WantedRules::Bit(Kind::Giver);
    return go && go->GetGoType() == GAMEOBJECT_TYPE_CHEST ? WantedRules::Bit(Kind::Object) : 0;
}

// The kinds the thing may be wanted as: a few reads. The full judgement comes when it is near enough (Wants)
uint8 KindsOf(PlayerbotAI* botAI, WorldObject const* object)
{
    Player* const bot = botAI->GetBot();
    uint8 kinds = 0;
    if (Player const* const player = object->ToPlayer())
        return player != bot && player->IsHostileTo(bot) ? WantedRules::Bit(Kind::Enemy) : 0;

    kinds = OwnKinds(object);
    if (Creature const* const creature = object->ToCreature(); creature && !creature->IsAlive())
        return kinds;
    if (object->IsGameObject() && sPlayerbotAIConfig.DisallowedGameObjects.contains(object->GetEntry()))
        kinds &= ~WantedRules::Bit(Kind::Object);
    if (OrderSeeks(botAI, object->GetEntry(), object->IsGameObject()))
        kinds |= WantedRules::Bit(Kind::Order);
    return kinds;
}

// What the game says about the use of the thing, in one number: the hook names a changed field, this compares its value
uint64 KeyOf(WorldObject const* object)
{
    Mix mix;
    auto const add = [&mix](uint32 value) { mix.Add(value); };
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
    return mix.key;
}

// The full judgement: the tests of the look that would take the thing, without what changes the bot's state
bool Wants(PlayerbotAI* botAI, WorldObject* object, Kind kind)
{
    static PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "sight judgement");
    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? row : nullptr);
    Player* const bot = botAI->GetBot();
    switch (kind)
    {
        case Kind::Giver:
            if (Planner::GiverRefused(botAI, object->GetGUID()))
            {
                uint32 const leftMs = Planner::GiverDueMs(botAI);
                if (leftMs != Planner::QuestFieldExec::NOT_DUE)
                    botAI->wanted->giverDueMs = std::max<uint32>(getMSTime() + leftMs, 1);
                return false;
            }
            return NewRpgHelpers::CanInteractWithQuestGiver(bot, object) &&
                   NewRpgHelpers::HasQuestToAcceptOrReward(bot, object, botAI->testConstraints);
        case Kind::Order:
            return OrderSeeks(botAI, object->GetEntry(), object->IsGameObject());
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
    bool const fixed = object->IsGameObject() && !object->GetTransport();
    botAI->wanted->list.Put(object->GetGUID().GetRawValue(), kinds, kinds ? KeyOf(object) : 0, seen, fixed);
}

WantedThings::Facts FactsOf(Player* bot)
{
    WantedThings::Facts facts;
    Mix mix;
    // All of the log: a bot's has no limit of 25 (questing WQ40)
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        mix.Add(bot->GetQuestSlotQuestId(slot));
        mix.Add(bot->GetQuestSlotState(slot));
    }
    facts.quests = mix.key;
    facts.gameEvents = gameEvents.load(std::memory_order_relaxed);
    facts.level = bot->GetLevel();
    // The byte of the flags for open to attack, free for all and sanctuary (UnitPVPStateFlags)
    facts.pvp = bot->GetByteValue(UNIT_FIELD_BYTES_2, 1);
    facts.dailyDone = bot->GetUInt32Value(PLAYER_FIELD_DAILY_QUESTS_1) != 0;
    return facts;
}

// The free slots of all bags, special ones too
uint32 FreeSlots(Player* bot)
{
    uint32 free = 0;
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (!bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            ++free;
    for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
        if (Bag const* const bag = bot->GetBagByPos(slot))
            free += bag->GetFreeSlots();
    return free;
}

// What changed about the bot since the last compare renews its list: a giver counts as new after a change of the quests
// (the log's or a game event's), what was refused is judged again after any change
void RenewByFacts(PlayerbotAI* botAI)
{
    WantedThings::Store& store = *botAI->wanted;
    if (!store.factsRead)
        return;
    Player* const bot = botAI->GetBot();
    WantedThings::Facts const facts = FactsOf(bot);
    bool renew = facts != store.facts;
    uint8 const newKinds = facts.quests != store.facts.quests || facts.gameEvents != store.facts.gameEvents
                               ? WantedRules::Bit(Kind::Giver)
                               : 0;
    store.facts = facts;
    if (store.freeSlots != WantedThings::SLOTS_UNREAD)
        renew |= FreeSlots(bot) != store.freeSlots;

    if (store.giverDueMs && static_cast<int32>(getMSTime() - store.giverDueMs) >= 0)
    {
        store.giverDueMs = 0;
        renew = true;
    }
    if (!renew)
        return;
    if (PerfMonitor::IsEnabled())
        PerfMonitor::CountCall(sPerfMonitor.acquire(PERF_MON_TOTAL, "sight renewal"));
    store.list.Renew(newKinds);
}

// After a compare: what it judged was judged with the bot as it is now, so from here on a change counts
void KeepFacts(PlayerbotAI* botAI, bool refusedNow)
{
    WantedThings::Store& store = *botAI->wanted;
    if (!store.list.AnyJudged())
    {
        store.factsRead = false;
        store.freeSlots = WantedThings::SLOTS_UNREAD;
        return;
    }
    if (!store.factsRead)
        store.facts = FactsOf(botAI->GetBot());
    store.factsRead = true;
    // Room for the loot or a quest's reward
    if (!store.list.AnyRefused())
        store.freeSlots = WantedThings::SLOTS_UNREAD;
    else if (refusedNow || store.freeSlots != WantedThings::SLOTS_UNREAD)
    {
        uint32 const slots = FreeSlots(botAI->GetBot());
        store.freeSlots = slots <= WantedThings::ROOM_SLOTS ? slots : WantedThings::SLOTS_UNREAD;
    }
}

// The list follows the notes and what changed about the bot; a new order sorts the whole view
void TakeNotes(PlayerbotAI* botAI, VisibleWorldObjectsMap const& view)
{
    WantedThings::Store& store = *botAI->wanted;
    bool sort = false;
    bool renew = false;
    uint8 newKinds = 0;
    bool viewDue = false;
    {
        std::lock_guard<std::mutex> guard(store.notesLock);
        viewDue = store.notes.Take(store.taken);
        sort = std::exchange(store.sortDue, false);
        renew = std::exchange(store.renewDue, false);
        newKinds = std::exchange(store.newKinds, 0);
    }

    if (renew)
        store.list.Renew(newKinds);
    if (sort || viewDue)
        for (auto const& [guid, object] : view)
            Judge(botAI, object, viewDue);

    for (WantedThings::Note const& note : store.taken)
    {
        if (!note.of && !OrderSeeks(botAI, note.entry, note.object))
            store.list.Put(note.guid.GetRawValue(), 0, 0, note.seen);
        else if (auto const found = view.find(note.guid); found != view.end())
            Judge(botAI, found->second, note.seen);
    }

    RenewByFacts(botAI);
}

void Add(PlayerbotAI* botAI, WorldObject const* object, bool seen)
{
    if (!object->IsUnit() && !object->IsGameObject())
        return;

    WantedThings::Note const note{object->GetGUID(), object->GetEntry(), object->IsGameObject(), OwnKinds(object) != 0,
                                  seen};
    WantedThings::Store& store = *botAI->wanted;
    std::lock_guard<std::mutex> guard(store.notesLock);
    store.notes.Add(note);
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

void WantedThings::NoteBotChanged(PlayerbotAI* botAI, std::uint8_t newKinds)
{
    Store& store = *botAI->wanted;
    std::lock_guard<std::mutex> guard(store.notesLock);
    store.renewDue = true;
    store.newKinds |= newKinds;
    store.sortDue |= WantedRules::SortsView(newKinds);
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

    static PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "sight compare");
    PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? row : nullptr);
    store.comparedMs = now;
    VisibleWorldObjectsMap const* const view = bot->GetObjectVisibilityContainer().GetVisibleWorldObjectsMap();
    if (!view)
        return;

    // A battleground's own looks go on; the bot sees all things anew when it leaves
    if (bot->InBattleground())
    {
        store.list.Clear();
        std::lock_guard<std::mutex> guard(store.notesLock);
        store.notes.Clear();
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
    bool refusedNow = false;
    auto const judge = [&](std::uint64_t /*guid*/, Kind kind)
    {
        bool const wants = Wants(botAI, object, kind);
        refusedNow |= !wants;
        return wants;
    };
    WantedRules::Moment const here{now, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    uint8 const asks = store.list.Compare(ReachesOf(), here, yardsOf, judge);
    KeepFacts(botAI, refusedNow);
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
    if (store.notes.Empty() && !store.sortDue && !store.renewDue)
        botAI->EndWork(BotWork::Sight);
}

void WantedThings::Looked(PlayerbotAI* botAI) { botAI->wanted->list.Looked(getMSTime()); }

bool WantedThings::OrderInSight(PlayerbotAI* botAI) { return botAI->wanted->list.Near(Kind::Order); }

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

// What the judgements read of the bot beside Facts: a skill that opens a node or a lock, a skill or a spell learned, a
// reputation's rank, a tool or a key; and who is its enemy at all, which changes as it turns free-for-all. Each on the
// player's own map thread
class WantedPlayerScript : public PlayerScript
{
public:
    WantedPlayerScript()
        : PlayerScript("WantedPlayerScript",
                       {PLAYERHOOK_ON_UPDATE_SKILL, PLAYERHOOK_ON_LEARN_SPELL, PLAYERHOOK_ON_REPUTATION_RANK_CHANGE,
                        PLAYERHOOK_ON_STORE_NEW_ITEM, PLAYERHOOK_ON_FFA_PVP_STATE_UPDATE})
    {
    }

    void OnPlayerUpdateSkill(Player* player, uint32 skillId, uint32 /*value*/, uint32 /*max*/, uint32 /*step*/,
                             uint32 /*newValue*/) override
    {
        if (IsProfessionOrRidingSkill(skillId) || skillId == SKILL_LOCKPICKING)
            Changed(player);
    }

    void OnPlayerLearnSpell(Player* player, uint32 /*spellId*/) override { Changed(player); }

    void OnPlayerReputationRankChange(Player* player, uint32 /*factionId*/, ReputationRank /*newRank*/,
                                      ReputationRank /*oldRank*/, bool /*increased*/) override
    {
        Changed(player);
    }

    void OnPlayerStoreNewItem(Player* player, Item* item, uint32 /*count*/) override
    {
        ItemTemplate const* const kind = item ? item->GetTemplate() : nullptr;
        if (kind && (kind->TotemCategory || kind->Class == ITEM_CLASS_KEY || kind->Class == ITEM_CLASS_QUEST))
            Changed(player);
    }

    void OnPlayerFfaPvpStateUpdate(Player* player, bool /*result*/) override
    {
        Changed(player, WantedRules::Bit(Kind::Enemy));
    }

private:
    static void Changed(Player* player, uint8 newKinds = 0)
    {
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player))
            WantedThings::NoteBotChanged(botAI, newKinds);
    }
};

// An event's start or stop changes the quests of givers in view. What it spawns or changes the flags of comes by the
// hooks above
class WantedGameEventScript : public GameEventScript
{
public:
    WantedGameEventScript() : GameEventScript("WantedGameEventScript", {GAMEEVENTHOOK_ON_START, GAMEEVENTHOOK_ON_STOP})
    {
    }

    void OnStart(uint16 /*eventId*/) override { gameEvents.fetch_add(1, std::memory_order_relaxed); }
    void OnStop(uint16 /*eventId*/) override { gameEvents.fetch_add(1, std::memory_order_relaxed); }
};
}  // namespace

void AddWantedScripts()
{
    new WantedWorldObjectScript();
    new WantedPlayerScript();
    new WantedGameEventScript();
}
