/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotWatch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Action.h"
#include "AwarenessRules.h"
#include "Bag.h"
#include "BankMailState.h"
#include "BotEvents.h"
#include "BotTravel.h"
#include "BridgeTexts.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "EventTypes.h"
#include "GoalInterface.h"
#include "Group.h"
#include "Item.h"
#include "LoneKeys.h"
#include "Mail.h"
#include "MailMgr.h"
#include "Map.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestLogWalk.h"
#include "Scene.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "StringFormat.h"
#include "TestPlayer.h"
#include "Timer.h"
#include "UpkeepRules.h"
#include "WatchChoice.h"
#include "WatchWords.h"
#include "World.h"
#include "WorldLogFormat.h"
#include "WorldLogStatus.h"
#include "WorldSession.h"

namespace
{
constexpr uint32 TICK_MS = 1000;
// The watcher's body is put on the bot beyond this, so a `.wlog mark` (60 yd) always reaches the bot
constexpr float TETHER_YARDS = 40.0f;
// Decision rows kept between two ticks; more than a bot writes in a second
constexpr size_t THOUGHT_CAP = 200;

// Distinct watched bots, and watchers, at once: one player and his alts on a world, the command's one bot on a lab
constexpr size_t WATCH_SLOTS = 16;

struct Thought
{
    uint32 bot;
    WatchWords::Row row;
};

using Keys = std::array<std::atomic<uint32>, WATCH_SLOTS>;
// The watched bots' and the watchers' guid counters (0: a free slot), written once a tick on the world thread, read
// by NoteDecision, IsWatcher and the hooks on any thread; anyWatch while a slot holds a bot
Keys watchedKeys{};
Keys watcherKeys{};
std::atomic<bool> anyWatch{false};
// The command's watch: every real player watches the named bot (a test lab); it wins over the login watch
std::atomic<bool> namedOn{false};

// What the last mirror set on each watcher (guid counter), put back after each of its updates (HoldVitals). The mirror
// writes on the world thread and the watcher's update reads on its map thread, so both go under heldLock
struct Vitals
{
    uint32 health = 0;
    Powers power = POWER_MANA;
    uint32 value = 0;
};
std::mutex heldLock;
std::unordered_map<uint32, Vitals> heldVitals;

// The worn slots whose items the watcher's invisible body would show in the air
constexpr std::array<uint8, 3> WEAPON_SLOTS = {EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED};

uint32 VisibleEntry(Player const* player, uint8 slot)
{
    return player->GetUInt32Value(PLAYER_VISIBLE_ITEM_1_ENTRYID + slot * 2);
}

bool Holds(Keys const& keys, uint32 key)
{
    if (!key)
        return false;

    for (std::atomic<uint32> const& slot : keys)
        if (slot.load(std::memory_order_relaxed) == key)
            return true;
    return false;
}

void Store(Keys& keys, std::vector<uint32> const& values)
{
    for (size_t i = 0; i < WATCH_SLOTS; ++i)
        keys[i].store(i < values.size() ? values[i] : 0, std::memory_order_relaxed);
}

// World thread only
ObjectGuid watchedGuid;
std::string watchedName;
uint32 tickTimer = 0;
// Decision lines sent to watchers since the server's start
uint32 linesSent = 0;

// The login watch (GP38, Playerbots.Watch.OnLogin): a real player entering the world watches an online bot of its
// race and class. World thread; the logout hook and the next command (any thread) under autoLock
std::mutex autoLock;
// watcher -> its bot; kept over the watcher's logout, so a relog watches the same bot while it is online
std::unordered_map<uint32, ObjectGuid> autoBots;
// the watchers whose login the watch has handled (watching, or left alone); a logout takes the watcher out
std::unordered_set<uint32> decided;
// the watchers that asked for the next bot, and those told that none of their race and class is online
std::unordered_set<uint32> nextAsked;
std::unordered_set<uint32> waiting;

bool AutoOn() { return sPlayerbotAIConfig.Lone.WatchOnLogin; }

std::mutex thoughtLock;
std::vector<Thought> thoughts;
// The last decision rows per watched bot, newest last (`watch why`, AT2b); under thoughtLock
constexpr size_t PAST_ROWS = 5;
struct Past
{
    WorldLogFormat::DecisionKind kind;
    std::string choice;
    std::string reason;
    float value;
    uint32 atMs;
    uint32 seq;  // a running number over all bots (a scene's frame takes each row once, DecisionsAfter)
};
std::unordered_map<uint32, std::deque<Past>> recent;
uint32 pastSeq = 0;
// The last sentence said per watched bot; world thread only
WatchWords::Repeats repeats;

void Keep(Thought&& thought)
{
    std::lock_guard<std::mutex> guard(thoughtLock);
    if (thoughts.size() < THOUGHT_CAP)
        thoughts.push_back(std::move(thought));
}

// A watched bot's progress per held quest at the last tick, what its progress lines are said against
struct QuestProgress
{
    std::array<uint32, QUEST_OBJECTIVES_COUNT> targets{};
    std::array<uint32, QUEST_ITEM_OBJECTIVES_COUNT> items{};
    bool complete{false};
};
// Per watched bot (its guid counter), each compared only with itself; world thread only
std::unordered_map<uint32, std::unordered_map<uint32, QuestProgress>> progress;

// Per watcher (its guid counter) the bot its mirror was last made whole for. A watcher not in the map, or whose bot
// is another, is mirrored from nothing (Mirror's `whole`): a login, a next, a bot gone, a named watch. World thread
// only
std::unordered_map<uint32, ObjectGuid> mirrored;

// What rose at a tick, for the watchers' clients
struct QuestRise
{
    enum class Kind : uint8
    {
        Target,  // a creature or object objective
        Item,
        Complete
    };
    Kind kind;
    uint32 quest;
    uint8 index;
    uint16 count;
};

// The slots mirrored outside the bags' contents: equipment and the four bags, the backpack, keys and currencies
struct SlotRange
{
    uint8 from;
    uint8 to;
};
constexpr std::array<SlotRange, 3> MIRRORED_SLOTS = {{{EQUIPMENT_SLOT_START, INVENTORY_SLOT_BAG_END},
                                                      {INVENTORY_SLOT_ITEM_START, INVENTORY_SLOT_ITEM_END},
                                                      {KEYRING_SLOT_START, CURRENCYTOKEN_SLOT_END}}};

// What makes two items the same in a client's window. An enchantment's duration is left out: it runs down
bool SameItem(Item const* mine, Item const* theirs)
{
    if (!mine || !theirs)
        return mine == theirs;

    if (mine->GetEntry() != theirs->GetEntry())
        return false;

    for (uint16 field :
         {uint16(ITEM_FIELD_STACK_COUNT), uint16(ITEM_FIELD_PROPERTY_SEED), uint16(ITEM_FIELD_RANDOM_PROPERTIES_ID),
          uint16(ITEM_FIELD_DURABILITY), uint16(ITEM_FIELD_MAXDURABILITY)})
        if (mine->GetUInt32Value(field) != theirs->GetUInt32Value(field))
            return false;

    for (uint16 i = 0; i < MAX_ITEM_PROTO_SPELLS; ++i)
        if (mine->GetUInt32Value(ITEM_FIELD_SPELL_CHARGES + i) != theirs->GetUInt32Value(ITEM_FIELD_SPELL_CHARGES + i))
            return false;

    for (uint32 slot = 0; slot < MAX_ENCHANTMENT_SLOT; ++slot)
        if (mine->GetEnchantmentId(EnchantmentSlot(slot)) != theirs->GetEnchantmentId(EnchantmentSlot(slot)))
            return false;

    return true;
}

Item* CopyOf(Item const* source, Player* watcher)
{
    Item* copy = Item::CreateItem(source->GetEntry(), source->GetCount(), watcher);
    if (!copy)
        return nullptr;

    // Charges, flags, every enchantment slot, the random property and the durability: one run of fields
    for (uint16 field = ITEM_FIELD_SPELL_CHARGES; field <= ITEM_FIELD_MAXDURABILITY; ++field)
        copy->SetUInt32Value(field, source->GetUInt32Value(field));
    return copy;
}

// One slot of the watcher made the bot's. A bag that differs goes with what it holds. `force`: whatever is there is
// replaced by a copy, equal or not
void MirrorSlot(Player* watcher, uint8 bag, uint8 slot, Item const* theirs, bool force)
{
    Item* mine = watcher->GetItemByPos(bag, slot);
    if (!force && SameItem(mine, theirs))
        return;

    if (mine)
    {
        if (Bag* held = mine->ToBag())
            for (uint32 i = 0; i < held->GetBagSize(); ++i)
                if (held->GetItemByPos(uint8(i)))
                    watcher->DestroyItem(slot, uint8(i), true);
        watcher->DestroyItem(bag, slot, true);
    }

    if (!theirs)
        return;

    Item* copy = CopyOf(theirs, watcher);
    if (!copy)
        return;

    uint16 const pos = uint16((uint16(bag) << 8) | slot);
    if (bag == INVENTORY_SLOT_BAG_0 && slot < INVENTORY_SLOT_BAG_END)
        watcher->EquipItem(pos, copy, true);
    else
    {
        ItemPosCountVec dest;
        dest.emplace_back(pos, copy->GetCount());
        watcher->StoreItem(dest, copy, true);
    }
}

void MirrorItems(Player* watcher, Player* bot, bool force)
{
    for (SlotRange const& range : MIRRORED_SLOTS)
        for (uint8 slot = range.from; slot < range.to; ++slot)
            MirrorSlot(watcher, INVENTORY_SLOT_BAG_0, slot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), force);

    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
    {
        Bag* theirs = bot->GetBagByPos(bagSlot);
        if (!theirs || !watcher->GetBagByPos(bagSlot))
            continue;

        for (uint32 i = 0; i < theirs->GetBagSize(); ++i)
            MirrorSlot(watcher, bagSlot, uint8(i), theirs->GetItemByPos(uint8(i)), force);
    }
}

// The client's 25 slots get the bot's held quests, of more than 25 those the planner's worth ranks highest (neutral
// weights at the bot's level, so its colour counts), in the bot's own order. The status map and the rewarded quests
// follow, so the quest givers' marks and menus answer the watcher nearly as they answer the bot. `whole`: every slot,
// the status map and the rewarded quests are rewritten whatever they hold, and the client's quest givers are asked
// again
void MirrorQuests(Player* watcher, Player* bot, bool whole)
{
    struct Held
    {
        uint16 slot;
        uint32 quest;
        float worth;
    };
    std::vector<Held> held;
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestFields::Pricing pricing;
    pricing.level = static_cast<std::uint8_t>(bot->GetLevel());
    pricing.craftQuest = Planner::CraftQuestOf(bot);
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 const quest = bot->GetQuestSlotQuestId(slot);
        if (!quest)
            continue;

        Planner::QuestRecord const* record = index ? index->Find(quest) : nullptr;
        held.push_back({slot, quest, record ? Planner::QuestFields::QuestWorth(*record, pricing, *index) : 0.0f});
    }

    if (held.size() > watcher->GetQuestLogSize())
    {
        std::stable_sort(held.begin(), held.end(), [](Held const& a, Held const& b) { return a.worth > b.worth; });
        held.resize(watcher->GetQuestLogSize());
        std::sort(held.begin(), held.end(), [](Held const& a, Held const& b) { return a.slot < b.slot; });
    }

    bool changed = false;
    for (uint16 slot = 0; slot < watcher->GetQuestLogSize(); ++slot)
    {
        bool const filled = slot < held.size();
        uint16 const from = filled ? held[slot].slot : 0;
        uint32 const quest = filled ? held[slot].quest : 0;
        uint32 const state = filled ? bot->GetQuestSlotState(from) : 0;
        std::array<uint16, QUEST_OBJECTIVES_COUNT> counts{};
        bool same = watcher->GetQuestSlotQuestId(slot) == quest && watcher->GetQuestSlotState(slot) == state;
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            counts[i] = filled ? bot->GetQuestSlotCounter(from, i) : 0;
            same = same && watcher->GetQuestSlotCounter(slot, i) == counts[i];
        }
        if (same && !whole)
            continue;

        watcher->SetQuestSlot(slot, quest, filled ? bot->GetQuestSlotTime(from) : 0);
        if (state)
            watcher->SetQuestSlotState(slot, state);
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
            if (counts[i])
                watcher->SetQuestSlotCounter(slot, i, counts[i]);
        changed = true;
    }

    RewardedQuestSet const& rewarded = bot->getRewardedQuests();
    if (!changed && !whole && rewarded == watcher->getRewardedQuests())
        return;

    // The timers of a bot watched before run on in the watcher: they would fail its quests
    if (whole)
        for (auto const& entry : watcher->getQuestStatusMap())
            watcher->RemoveTimedQuest(entry.first);
    watcher->getQuestStatusMap() = bot->getQuestStatusMap();
    // A bot watched before (the rotation): its rewarded quests go
    std::vector<uint32> extra;
    for (uint32 quest : watcher->getRewardedQuests())
        if (!rewarded.count(quest))
            extra.push_back(quest);
    for (uint32 quest : extra)
        watcher->RemoveRewardedQuest(quest);
    for (uint32 quest : rewarded)
        if (!watcher->getRewardedQuests().count(quest))
            watcher->SetRewardedQuest(quest);

    if (whole)
    {
        // The quest givers around the watcher show the new bot's marks
        watcher->UpdateForQuestWorldObjects();
        WorldPacket asked;
        watcher->GetSession()->HandleQuestgiverStatusMultipleQuery(asked);
    }
}

// The bot's kind of power bar, and its share of health and of that power. The watcher's class may have no pool of that
// kind, so the bot's maximum goes with its value. Both are kept for HoldVitals until the next mirror
void MirrorVitals(Player* watcher, Player* bot)
{
    // A dead bot's watcher shows 1 health, never 0
    uint64 const share = uint64(watcher->GetMaxHealth()) * bot->GetHealth() / std::max(1u, bot->GetMaxHealth());
    watcher->SetHealth(bot->IsAlive() ? std::max(1u, uint32(share)) : 1u);

    Powers const power = bot->getPowerType();
    if (watcher->getPowerType() != power)
        watcher->setPowerType(power);
    watcher->SetMaxPower(power, bot->GetMaxPower(power));
    watcher->SetPower(power, bot->GetPower(power));

    std::lock_guard<std::mutex> guard(heldLock);
    heldVitals[watcher->GetGUID().GetCounter()] = {watcher->GetHealth(), power, watcher->GetPower(power)};
}

// The weapons stay worn (the mirror's copies); only their visible fields are emptied. After the mirror, whose equip
// sets them again
void HideWeapons(Player* watcher)
{
    for (uint8 const slot : WEAPON_SLOTS)
        if (VisibleEntry(watcher, slot))
            watcher->SetVisibleItemSlot(slot, nullptr);
}

// `whole`: the watcher is made the bot's from nothing in this call, not only where it differs (the first mirror of a
// bot: a login with the last watch's leftovers, a next, a bot gone, a named watch). Level and XP are set in either
// case; the money too; items and quests are then replaced as a whole, so the client gets the updates of a real change
void Mirror(Player* watcher, Player* bot, bool whole)
{
    if (watcher->GetLevel() != bot->GetLevel())
        watcher->GiveLevel(bot->GetLevel());
    watcher->SetUInt32Value(PLAYER_XP, bot->GetUInt32Value(PLAYER_XP));
    watcher->SetMoney(bot->GetMoney());
    MirrorItems(watcher, bot, whole);
    MirrorQuests(watcher, bot, whole);
    // After the level and the items, which both recompute the watcher's maxima
    MirrorVitals(watcher, bot);
}

// The invisible stalker's model (the core's DefaultInvisibleModel): a GM-invisible player is still drawn by itself
constexpr uint32 WATCHER_INVISIBLE_DISPLAY = 11686;

// A game master no one sees or attacks, in an invisible model, flying with gravity off. The body, the model and the
// flight are each tested every tick and put back where a teleport or a login dropped them
void Prepare(Player* watcher)
{
    if (!watcher->IsGameMaster() || watcher->isGMVisible())
    {
        watcher->SetGameMaster(true);
        watcher->SetGMVisible(false);
        // The two calls above take the level from the account's; a plain account watches the same way
        watcher->SetServerSideVisibility(SERVERSIDE_VISIBILITY_GM, SEC_GAMEMASTER);
        watcher->SetServerSideVisibilityDetect(SERVERSIDE_VISIBILITY_GM, SEC_GAMEMASTER);
        watcher->SetFaction(FACTION_FRIENDLY);
    }

    if (watcher->GetDisplayId() != WATCHER_INVISIBLE_DISPLAY)
        watcher->SetDisplayId(WATCHER_INVISIBLE_DISPLAY);
    if (!watcher->HasUnitMovementFlag(MOVEMENTFLAG_CAN_FLY))
        watcher->SetCanFly(true);
    // Without it a teleport onto a flying bot leaves the watcher falling until the next one
    if (!watcher->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY))
        watcher->SetDisableGravity(true);
}

// The watch ended for this watcher: the native model, the worn weapons and gravity back (the game master state stays,
// as before)
void Unbody(Player* watcher)
{
    if (watcher->GetDisplayId() == WATCHER_INVISIBLE_DISPLAY)
        watcher->DeMorph();
    for (uint8 const slot : WEAPON_SLOTS)
        if (Item* worn = watcher->GetItemByPos(INVENTORY_SLOT_BAG_0, slot); worn && !VisibleEntry(watcher, slot))
            watcher->SetVisibleItemSlot(slot, worn);
    if (watcher->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY))
        watcher->SetDisableGravity(false);
}

void Unview(Player* watcher, Player* bot)
{
    if (watcher->GetGuidValue(PLAYER_FARSIGHT) == bot->GetGUID())
        watcher->SetViewpoint(bot, false);
}

// The camera on the bot, the body within TETHER_YARDS of it. A viewpoint needs both on one map: the hooks below end it
// before the bot leaves the map, and it ends here before the watcher is sent after the bot
void Follow(Player* watcher, Player* bot)
{
    Map* map = bot->GetMap();
    if (map != watcher->GetMap())
    {
        Unview(watcher, bot);
        // An instance's copy is picked by the entering player: no following into one
        if (!map->Instanceable())
            watcher->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
                                bot->GetOrientation());
        return;
    }

    if (!watcher->IsWithinDist(bot, TETHER_YARDS))
    {
        watcher->TeleportTo(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(),
                            bot->GetOrientation());
        return;
    }

    if (watcher->GetGuidValue(PLAYER_FARSIGHT) != bot->GetGUID())
        watcher->SetViewpoint(bot, true);
}

// The bot's shared vision emptied: only watchers are in it, and each is on the bot's map (Follow)
void EndViews(Player* bot)
{
    while (bot->HasSharedVision())
    {
        Player* watcher = bot->GetSharedVisionList().front();
        watcher->SetViewpoint(bot, false);
        bot->RemovePlayerFromVision(watcher);
    }
}

std::string CreatureName(uint32 entry)
{
    CreatureTemplate const* const creature = entry ? sObjectMgr->GetCreatureTemplate(entry) : nullptr;
    return creature ? creature->Name : std::string();
}

std::string ObjectName(uint32 entry)
{
    GameObjectTemplate const* const object = entry ? sObjectMgr->GetGameObjectTemplate(entry) : nullptr;
    return object ? object->name : std::string();
}

std::string ItemName(uint32 entry)
{
    ItemTemplate const* const item = entry ? sObjectMgr->GetItemTemplate(entry) : nullptr;
    return item ? item->Name1 : std::string();
}

std::string SpellName(uint32 id)
{
    SpellInfo const* const spell = id ? sSpellMgr->GetSpellInfo(id) : nullptr;
    char const* const name = spell ? spell->SpellName[LOCALE_enUS] : nullptr;
    return name ? name : "";
}

std::string SkillName(uint32 id)
{
    SkillLineEntry const* const skill = id ? sSkillLineStore.LookupEntry(id) : nullptr;
    char const* const name = skill ? skill->name[LOCALE_enUS] : nullptr;
    return name ? name : "";
}

std::string PlayerName(uint32 counter)
{
    std::string name;
    if (counter)
        sCharacterCache->GetCharacterNameByGuid(ObjectGuid::Create<HighGuid::Player>(counter), name);
    return name;
}

// The area of that id; empty: not known
std::string AreaNameOf(uint32 areaId)
{
    AreaTableEntry const* const area = areaId ? sAreaTableStore.LookupEntry(areaId) : nullptr;
    char const* const name = area ? area->area_name[LOCALE_enUS] : nullptr;
    return name ? name : "";
}

// The area the bot is in; empty: not known
std::string PlaceName(Player* bot)
{
    AreaTableEntry const* const area = bot ? sAreaTableStore.LookupEntry(bot->GetAreaId()) : nullptr;
    char const* const name = area ? area->area_name[LOCALE_enUS] : nullptr;
    return name ? name : "";
}

// The item an attacked creature is wanted for: empty when the creature itself is the quest's kill
std::string DropName(Player* bot, Quest const* quest, uint32 entry)
{
    CreatureTemplate const* const creature = entry ? sObjectMgr->GetCreatureTemplate(entry) : nullptr;
    for (int32 const wanted : quest->RequiredNpcOrGo)
        if (wanted > 0 && creature &&
            (uint32(wanted) == entry || uint32(wanted) == creature->KillCredit[0] ||
             uint32(wanted) == creature->KillCredit[1]))
            return {};

    // The first item the bot still lacks
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (quest->RequiredItemId[i] &&
            (!bot || bot->GetItemCount(quest->RequiredItemId[i], true) < quest->RequiredItemCount[i]))
            return ItemName(quest->RequiredItemId[i]);
    return {};
}

// The NPC or object of the errand stop the bot walks to (empty: it has moved on, or the errand names none)
std::string StopName(Player* bot, std::string const& choice)
{
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    auto const* errands = botAI ? std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data) : nullptr;
    if (!errands || errands->stop >= errands->stops.size())
        return {};

    NewRpgInfo::ErrandStop const& stop = errands->stops[errands->stop];
    if (choice == "vendor" || choice == "sell" || choice == "shop" || choice == "repair" || choice == "buy_bag")
    {
        auto const* const vendor = WorldTravel::FindTask(stop.tasks, WorldTravel::ErrandStep::Vendor);
        return CreatureName(vendor ? vendor->Entry : 0);
    }
    if (choice == "turn_in")
    {
        WorldTravel::ErrandTask const* const turnIn = WorldTravel::NamedTurnIn(stop.tasks);
        if (!turnIn)
            return {};
        return turnIn->IsObject ? ObjectName(turnIn->Entry) : CreatureName(turnIn->Entry);
    }
    auto const* const trainer = WorldTravel::TaskToDo(stop.tasks, WorldTravel::ErrandStep::Trainer);
    return CreatureName(trainer ? trainer->Entry : 0);
}

// The others of the bot's group, "A, B and C" (empty: none)
std::string MemberNames(Player* bot)
{
    Group const* const group = bot ? bot->GetGroup() : nullptr;
    if (!group)
        return {};
    std::vector<std::string> others;
    for (Group::MemberSlot const& slot : group->GetMemberSlots())
        if (slot.guid != bot->GetGUID())
            others.push_back(slot.name);
    std::string text;
    for (size_t i = 0; i < others.size(); ++i)
    {
        if (i)
            text += i + 1 == others.size() ? " and " : ", ";
        text += others[i];
    }
    return text;
}

// The names a row's sentence takes; bot: the watched bot where it is in the world, else null
WatchWords::Names NamesOf(WatchWords::Row const& row, Player* bot)
{
    using Kind = WorldLogFormat::DecisionKind;

    WatchWords::Names names;
    // The quest executor's and the share rows carry their quest as the row's ref
    Quest const* const quest =
        (row.kind == Kind::QuestExec || row.kind == Kind::QuestUse || row.kind == Kind::Share) && row.ref
            ? sObjectMgr->GetQuestTemplate(row.ref)
            : nullptr;
    if (quest)
        names.quest = quest->GetTitle();

    uint32 const entry = row.Id("entry");
    switch (row.kind)
    {
        case Kind::QuestExec:
            if (row.choice == "attack")
            {
                names.who = CreatureName(entry);
                if (quest)
                    names.item = DropName(bot, quest, entry);
            }
            else if (row.choice == "object_used" || row.choice == "chest")
                names.who = ObjectName(entry);
            else if (row.choice == "talk_used")
                names.who = CreatureName(entry);
            else if (row.choice == "walk" || row.choice == "use_pending")
            {
                // A walk's or a use's target is a creature or an object: the held target tells which
                PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
                auto const* doing = botAI ? std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data) : nullptr;
                if (doing && doing->held.targetGuid.IsGameObject() && doing->held.targetGuid.GetEntry() == entry)
                    names.who = ObjectName(entry);
                else
                {
                    names.who = CreatureName(entry);
                    if (names.who.empty())
                        names.who = ObjectName(entry);
                }
            }
            break;
        case Kind::QuestField:
            // The kept order rows (NewRpgInternal::MarkOrderKept) carry their quest as the ref
            if (Quest const* const stop = sObjectMgr->GetQuestTemplate(row.Id("quest") ? row.Id("quest") : row.ref))
                names.quest = stop->GetTitle();
            break;
        case Kind::Trip:
            // A trip's start row names its first stop (PW10): the area, the creature there, the quest handed in
            if (row.choice == "start")
            {
                names.place = AreaNameOf(row.Id("area"));
                names.who = CreatureName(row.Id("entry"));
                if (Quest const* const handIn = sObjectMgr->GetQuestTemplate(row.Id("quest")))
                    names.quest = handIn->GetTitle();
            }
            break;
        case Kind::QuestUse:
            names.item = row.choice == "item" ? ItemName(row.Id("item")) : SpellName(row.Id("spell"));
            names.who = CreatureName(entry);
            break;
        case Kind::Target:
            if (row.choice == "grind")
                names.who = CreatureName(static_cast<uint32>(row.value));
            // Only the executor's `left` row has `ours`, and its ref is the entry; the grind's ref is the worth
            else if (row.choice == "left" && row.Alt("ours"))
                names.who = CreatureName(row.ref);
            break;
        case Kind::Walk:
        case Kind::Shift:
            if (row.ref)
                names.who = CreatureName(row.ref);
            break;
        case Kind::Errand:
            names.who = StopName(bot, row.choice);
            break;
        case Kind::Fight:
            if (row.choice == WatchWords::ATTACKED)
                names.who = CreatureName(entry);
            else if (row.choice == "pass")
                names.who = CreatureName(row.ref);
            else if (row.choice == WatchWords::ATTACKED_PLAYER)
                names.who = PlayerName(row.ref);
            else if (row.choice == WatchWords::DANGER)
                names.place = PlaceName(bot);
            break;
        case Kind::FightStart:
        case Kind::FightJoin:
            names.who = PlayerName(row.ref);
            break;
        case Kind::QGroup:
            if (row.choice == "join")
                names.members = MemberNames(bot);
            else if (row.choice == "joined")
                names.who = PlayerName(row.ref);
            break;
        case Kind::Profession:
            if (uint32 const skin = row.Id("skin"))
                names.who = CreatureName(skin);
            else if (entry)
            {
                names.who = ObjectName(entry);
                if (names.who.empty())
                    names.who = CreatureName(entry);
            }
            if (row.choice == "learn" || row.choice == "rank")
            {
                // The trainer's row (it has a price) names the spell taught; the skill path's choice of a second
                // profession names the skill line
                bool const bought = std::any_of(row.alternatives.begin(), row.alternatives.end(),
                                                [](auto const& entry) { return entry.first == "price"; });
                names.item = bought ? SpellName(row.ref) : SkillName(row.ref);
            }
            break;
        default:
            break;
    }
    if (row.choice == WatchWords::ORDER_END)
        names.place = PlaceName(bot);
    return names;
}

// The creature a watched bot's walk waits for, from its `wait` row to the walk's next answer; world thread only
std::unordered_map<uint32, std::string> walkWaits;

// A wait is remembered for the idle line, any other answer of the walk ends it
void NoteWalkWait(uint32 bot, WatchWords::Row const& row, WatchWords::Names const& names)
{
    if (row.kind != WorldLogFormat::DecisionKind::Walk || row.choice == WatchWords::REFUSED)
        return;
    if (row.choice == "wait")
        walkWaits[bot] = WatchWords::Awaited(row, names);
    else
        walkWaits.erase(bot);
}

// The rows kept since the last tick as sentences, each also a "[Watch]" line of Playerbots.log
std::unordered_map<uint32, std::vector<std::string>> TakeThoughts()
{
    std::vector<Thought> taken;
    {
        std::lock_guard<std::mutex> guard(thoughtLock);
        taken.swap(thoughts);
    }

    std::unordered_map<uint32, std::vector<std::string>> lines;
    for (Thought const& thought : taken)
    {
        Player* const bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(thought.bot));
        if (!bot)
            continue;

        WatchWords::Names const names = NamesOf(thought.row, bot->IsInWorld() ? bot : nullptr);
        NoteWalkWait(thought.bot, thought.row, names);
        std::string sentence = WatchWords::Sentence(thought.row, names);
        if (!repeats.Takes(thought.bot, sentence))
            continue;

        LOG_INFO("playerbots", "[Watch] {} {}", bot->GetName(), sentence);
        lines[thought.bot].push_back(std::move(sentence));
    }
    return lines;
}

class BotWatchPlayerScript : public PlayerScript
{
public:
    BotWatchPlayerScript() : PlayerScript("BotWatchPlayerScript", {PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_BEFORE_TELEPORT})
    {
    }

    // On the bot's own thread, before it leaves its map: no watcher keeps a seer on another map
    bool OnPlayerBeforeTeleport(Player* player, uint32 mapId, float /*x*/, float /*y*/, float /*z*/,
                                float /*orientation*/, uint32 /*options*/, Unit* /*target*/) override
    {
        if (anyWatch.load(std::memory_order_relaxed) && player->GetMapId() != mapId &&
            Holds(watchedKeys, player->GetGUID().GetCounter()))
            EndViews(player);
        return true;
    }

    // The bot's object goes: no watcher keeps it as its seer. A watcher that goes gives its viewpoint back; its next
    // login is handled again (its bot is kept)
    void OnPlayerLogout(Player* player) override
    {
        uint32 const key = player->GetGUID().GetCounter();
        if (IsRealPlayer(player))
        {
            std::lock_guard<std::mutex> guard(autoLock);
            decided.erase(key);
            nextAsked.erase(key);
            waiting.erase(key);
        }

        if (!anyWatch.load(std::memory_order_relaxed))
            return;

        if (Holds(watchedKeys, key))
            EndViews(player);
        else if (Player* bot = ObjectAccessor::FindConnectedPlayer(player->GetGuidValue(PLAYER_FARSIGHT)))
            player->SetViewpoint(bot, false);
    }
};

// A watcher's state for the command: what a check without a client reads
std::string StateOf(Player* watcher, Player* bot)
{
    uint32 items = 0;
    uint32 differing = 0;
    auto const count = [&items, &differing](Item const* mine, Item const* theirs)
    {
        items += theirs ? 1 : 0;
        differing += SameItem(mine, theirs) ? 0 : 1;
    };
    for (SlotRange const& range : MIRRORED_SLOTS)
        for (uint8 slot = range.from; slot < range.to; ++slot)
            count(watcher->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag* theirs = bot->GetBagByPos(bagSlot))
            for (uint32 i = 0; i < theirs->GetBagSize(); ++i)
                count(watcher->GetItemByPos(bagSlot, uint8(i)), theirs->GetItemByPos(uint8(i)));

    uint32 shown = 0;
    uint32 held = 0;
    // The kill and object counters of the shown quests, the watcher's and the bot's for the same quests
    uint32 credit = 0;
    uint32 botCredit = 0;
    for (uint16 slot = 0; slot < watcher->GetQuestLogSize(); ++slot)
    {
        uint32 const quest = watcher->GetQuestSlotQuestId(slot);
        if (!quest)
            continue;

        ++shown;
        uint16 const theirs = bot->FindQuestSlot(quest);
        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            credit += watcher->GetQuestSlotCounter(slot, i);
            botCredit += theirs < bot->GetQuestLogSize() ? bot->GetQuestSlotCounter(theirs, i) : 0;
        }
    }
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
        held += bot->GetQuestSlotQuestId(slot) ? 1 : 0;

    // What HoldVitals puts back, and the weapons' visible fields beside the items worn there
    Vitals kept;
    {
        std::lock_guard<std::mutex> guard(heldLock);
        auto const found = heldVitals.find(watcher->GetGUID().GetCounter());
        if (found != heldVitals.end())
            kept = found->second;
    }
    std::string weapons;
    for (uint8 const slot : WEAPON_SLOTS)
        weapons += Acore::StringFormat(" {}", VisibleEntry(watcher, slot));
    weapons += " worn";
    for (uint8 const slot : WEAPON_SLOTS)
    {
        Item const* worn = watcher->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        weapons += Acore::StringFormat(" {}", worn ? worn->GetEntry() : 0);
    }

    bool const sameMap = watcher->GetMap() == bot->GetMap();
    return Acore::StringFormat(
        " (level {} of {}, view {}, {}, items {} differing {}, quests {} of {}, credit {} of {}, money {} of {}, "
        "health {}/{} of {}/{}, power {} {}/{} of {} {}/{}, lines {}, held health {} power {} {}, visible{})",
        watcher->GetLevel(), bot->GetLevel(), watcher->GetGuidValue(PLAYER_FARSIGHT) == bot->GetGUID() ? "yes" : "no",
        sameMap ? Acore::StringFormat("{:.0f} yd", watcher->GetDistance(bot)) : std::string("another map"), items,
        differing, shown, held, credit, botCredit, watcher->GetMoney(), bot->GetMoney(), watcher->GetHealth(),
        watcher->GetMaxHealth(), bot->GetHealth(), bot->GetMaxHealth(), uint32(watcher->getPowerType()),
        watcher->GetPower(watcher->getPowerType()), watcher->GetMaxPower(watcher->getPowerType()),
        uint32(bot->getPowerType()), bot->GetPower(bot->getPowerType()), bot->GetMaxPower(bot->getPowerType()),
        linesSent, kept.health, uint32(kept.power), kept.value, weapons);
}

// One line per objective of a held quest that rose since the last tick, and one when the quest is complete. The mirror
// writes the quest log's fields, which says nothing in the client: the server's progress notices go to the bot only,
// so the rises are also returned for SendRises. A quest seen for the first time is only noted. Also a "[Watch]" line
// in Playerbots.log
void ProgressLines(Player* bot, std::vector<std::string>& lines, std::vector<QuestRise>& rises)
{
    std::unordered_map<uint32, QuestProgress>& last = progress[bot->GetGUID().GetCounter()];
    std::unordered_map<uint32, QuestProgress> now;
    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 const id = bot->GetQuestSlotQuestId(slot);
        Quest const* const quest = id ? sObjectMgr->GetQuestTemplate(id) : nullptr;
        if (!quest)
            continue;

        auto const found = last.find(id);
        QuestProgress const* const before = found == last.end() ? nullptr : &found->second;
        QuestProgress& mine = now[id];
        auto const say = [&](std::string const& what)
        {
            std::string line = Acore::StringFormat("> quest {}: {}", quest->GetTitle(), what);
            LOG_INFO("playerbots", "[Watch] {} {}", bot->GetName(), line);
            lines.push_back(std::move(line));
        };

        for (uint8 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
        {
            int32 const entry = quest->RequiredNpcOrGo[i];
            uint32 const need = quest->RequiredNpcOrGoCount[i];
            if (!entry || !need)
                continue;

            mine.targets[i] = bot->GetQuestSlotCounter(slot, i);
            if (!before || mine.targets[i] <= before->targets[i])
                continue;

            std::string name = quest->ObjectiveText[i];
            if (name.empty() && entry > 0)
            {
                CreatureTemplate const* const creature = sObjectMgr->GetCreatureTemplate(uint32(entry));
                name = creature ? creature->Name : "creature";
            }
            else if (name.empty())
            {
                GameObjectTemplate const* const object = sObjectMgr->GetGameObjectTemplate(uint32(-entry));
                name = object ? object->name : "object";
            }
            say(Acore::StringFormat("{} {}/{}", name, mine.targets[i], need));
            rises.push_back({QuestRise::Kind::Target, id, i, uint16(mine.targets[i])});
        }

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        {
            uint32 const item = quest->RequiredItemId[i];
            uint32 const need = quest->RequiredItemCount[i];
            if (!item || !need)
                continue;

            mine.items[i] = std::min(bot->GetItemCount(item), need);
            ItemTemplate const* const proto = sObjectMgr->GetItemTemplate(item);
            if (before && mine.items[i] > before->items[i] && proto)
            {
                say(Acore::StringFormat("{} {}/{}", proto->Name1, mine.items[i], need));
                rises.push_back({QuestRise::Kind::Item, id, i, uint16(mine.items[i])});
            }
        }

        mine.complete = (bot->GetQuestSlotState(slot) & QUEST_STATE_COMPLETE) != 0;
        if (before && mine.complete && !before->complete)
        {
            say("complete");
            rises.push_back({QuestRise::Kind::Complete, id, 0, 0});
        }
    }
    last.swap(now);
}

// The notices the game sends its own player at a credit, so the watcher's client counts the quest on its tracker. Only
// for quests the mirror put into the watcher's log: call after Mirror
void SendRises(Player* watcher, std::vector<QuestRise> const& rises)
{
    for (QuestRise const& rise : rises)
    {
        Quest const* const quest = sObjectMgr->GetQuestTemplate(rise.quest);
        if (!quest || !InLog(watcher, rise.quest))
            continue;

        switch (rise.kind)
        {
            case QuestRise::Kind::Target:
                // The last argument is added to the watcher's own counter, which the mirror has set already: 0
                watcher->SendQuestUpdateAddCreatureOrGo(quest, ObjectGuid::Empty, rise.index, rise.count, 0);
                break;
            case QuestRise::Kind::Item:
                watcher->SendQuestUpdateAddItem(quest, rise.index, rise.count);
                break;
            case QuestRise::Kind::Complete:
                watcher->SendQuestComplete(rise.quest);
                break;
        }
    }
}

// The idle line: a watched bot that stands (alive, out of combat, no move, no cast, no flight) for IDLE_FIRST_S says
// what it waits for, again every IDLE_AGAIN_S, and how long it stood when it goes on. The watchers' chat gets the
// plain words (WatchWords::Waiting), Playerbots.log the AI's detail as a "[Watch]" line
constexpr uint32 IDLE_FIRST_S = 2;
constexpr uint32 IDLE_AGAIN_S = 3;
struct Idle
{
    uint32 sinceMs = 0;
    uint32 nextS = 0;
};
// Per watched bot, world thread
std::unordered_map<uint32, Idle> idles;

WatchWords::Standing StandingOf(Player* bot, PlayerbotAI* botAI)
{
    WatchWords::Standing standing;
    standing.plan = botAI->planner.pending;
    standing.rests = botAI->rpgInfo.GetStatus() == RPG_REST || bot->IsSitState();
    standing.sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    standing.lowMana =
        bot->GetMaxPower(POWER_MANA) && bot->GetPowerPct(POWER_MANA) < float(sPlayerbotAIConfig.MediumMana);
    standing.lowHealth = bot->GetHealthPct() < float(sPlayerbotAIConfig.MediumHealth);
    auto const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    standing.respawn = doing && doing->order.emptyAt;
    if (Quest const* const quest = doing ? sObjectMgr->GetQuestTemplate(doing->questId) : nullptr)
        standing.quest = quest->GetTitle();
    if (auto const awaited = walkWaits.find(bot->GetGUID().GetCounter()); awaited != walkWaits.end())
        standing.awaits = awaited->second;
    return standing;
}

void IdleLine(Player* bot, std::vector<std::string>& lines)
{
    Idle& state = idles[bot->GetGUID().GetCounter()];
    uint32& idleSinceMs = state.sinceMs;
    uint32& idleNextS = state.nextS;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    uint32 const nowMs = getMSTime();
    bool const idle = botAI && bot->IsAlive() && !bot->IsInCombat() && !bot->isMoving() &&
                      !bot->IsNonMeleeSpellCast(false) && !bot->IsInFlight();
    std::string line;
    std::string said;
    if (!idle)
    {
        if (idleSinceMs && idleNextS > IDLE_FIRST_S)
            line = Acore::StringFormat("~ went on after {} s", getMSTimeDiff(idleSinceMs, nowMs) / IN_MILLISECONDS);
        // It went on: what its walk waited for is over
        if (idleSinceMs)
            walkWaits.erase(bot->GetGUID().GetCounter());
        idleSinceMs = 0;
    }
    else
    {
        if (!idleSinceMs)
        {
            idleSinceMs = nowMs ? nowMs : 1;
            idleNextS = IDLE_FIRST_S;
        }
        uint32 const seconds = getMSTimeDiff(idleSinceMs, nowMs) / IN_MILLISECONDS;
        if (seconds >= idleNextS)
        {
            idleNextS = seconds + IDLE_AGAIN_S;
            Action* const last = botAI->LastRan();
            BotState const state = botAI->GetState();
            line = Acore::StringFormat(
                "~ idle {} s: {} engine, status {}, next check in {:.1f} s ({:.1f} s asked), last check by {}{}, last "
                "action {} {:.1f} s ago{}",
                seconds, state == BOT_STATE_COMBAT ? "combat" : (state == BOT_STATE_DEAD ? "dead" : "non-combat"),
                WorldLog::NewRpgStatusWord(static_cast<int32>(botAI->rpgInfo.GetStatus())),
                botAI->CheckDelayMs() / 1000.0f, botAI->HoldDelayMs() / 1000.0f,
                BotEvents::CauseName(botAI->LastCause()),
                botAI->LastCause() == BotEvents::Cause::Event ? " (" + BotEvents::Names(botAI->LastWokenBy()) + ")"
                                                              : std::string(),
                last ? last->getName() : std::string("none"),
                last ? getMSTimeDiff(botAI->LastRanMs(), nowMs) / 1000.0f : 0.0f,
                botAI->planner.pending ? ", plan asked" : "");
            said = WatchWords::Waiting(seconds, StandingOf(bot, botAI),
                                       WorldLog::NewRpgStatusWord(static_cast<int32>(botAI->rpgInfo.GetStatus())));
        }
    }
    if (line.empty())
        return;
    LOG_INFO("playerbots", "[Watch] {} {}", bot->GetName(), line);
    if (!said.empty())
    {
        LOG_INFO("playerbots", "[Watch] {} {}", bot->GetName(), said);
        lines.push_back(std::move(said));
    }
}

// "playerbots watch fresh <bot>": the online bot as its race and class are created (Player::Create's outfit, spells,
// skills and money), at level 1 with nothing else: every item of its equipment, bags, bank and key ring is destroyed,
// and every mail deleted (a bot set to a lower level is mailed the gear it may no longer wear at its login)
bool Fresh(Player* bot, uint32& mails)
{
    PlayerInfo const* const info = sObjectMgr->GetPlayerInfo(bot->getRace(), bot->getClass());
    if (!info)
        return false;

    for (uint8 slot = EQUIPMENT_SLOT_START; slot < CURRENCYTOKEN_SLOT_END; ++slot)
        if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            bot->DestroyItem(INVENTORY_SLOT_BAG_0, slot, true);

    if (bot->GetLevel() != 1)
        bot->GiveLevel(1);
    bot->SetUInt32Value(PLAYER_XP, 0);
    bot->SetMoney(sWorld->getIntConfig(CONFIG_START_PLAYER_MONEY));
    bot->resetTalents(true);
    std::vector<uint16> skills;
    for (auto const& [skill, status] : bot->GetSkillStatusMap())
        if (status.uState != SKILL_DELETED)
            skills.push_back(static_cast<uint16>(skill));
    for (uint16 const skill : skills)
        bot->SetSkill(skill, 0, 0, 0);
    bot->resetSpells();
    bot->GetSpellHistory()->ResetAllCooldowns();

    // The outfit, as Player::Create gives it
    if (CharStartOutfitEntry const* const outfit =
            GetCharStartOutfitEntry(bot->getRace(), bot->getClass(), bot->getGender()))
    {
        for (int32 const itemId : outfit->ItemId)
        {
            ItemTemplate const* const proto = itemId > 0 ? sObjectMgr->GetItemTemplate(itemId) : nullptr;
            if (!proto)
                continue;
            uint32 count = proto->BuyCount;
            if (proto->Class == ITEM_CLASS_CONSUMABLE && proto->SubClass == ITEM_SUBCLASS_FOOD)
            {
                if (proto->Spells[0].SpellCategory == SPELL_CATEGORY_FOOD)
                    count = 4;
                else if (proto->Spells[0].SpellCategory == SPELL_CATEGORY_DRINK)
                    count = 2;
                count = std::min(count, proto->GetMaxStackSize());
            }
            bot->StoreNewItemInBestSlots(itemId, count);
        }
    }
    for (PlayerCreateInfoItem const& item : info->item)
        bot->StoreNewItemInBestSlots(item.item_id, item.item_amount);
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
    {
        Item* const item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        uint16 dest = 0;
        if (!item || bot->CanEquipItem(NULL_SLOT, dest, item, false) != EQUIP_ERR_OK)
            continue;
        bot->RemoveItem(INVENTORY_SLOT_BAG_0, slot, true);
        bot->EquipItem(dest, item, true);
    }

    // The save below drops the deleted mails with their items
    mails = 0;
    for (Mail* const mail : bot->GetMails())
    {
        if (mail->state == MAIL_STATE_DELETED)
            continue;

        mail->state = MAIL_STATE_DELETED;
        sMailMgr->OnMailDeleted(bot->GetGUID().GetCounter());
        bot->m_mailsUpdated = true;
        ++mails;
    }

    bot->UpdateSkillsForLevel();
    bot->UpdateAllStats();
    bot->SetFullHealth();
    bot->SaveToDB(false, false);
    bot->UpdateNextMailTimeAndUnreads();
    // What the bot knew of its box goes with it
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->bankMail.mail = {};
    return true;
}

// A person who may watch: a client's player or the headless test player, without bot AI and not of a random-bot
// account. A bot is in the world for a few ticks before its PlayerbotAI is attached (OnBotLoginOperation, after this
// hook), and has no client then
bool IsPerson(Player* player)
{
    WorldSession* const session = player ? player->GetSession() : nullptr;
    return session && IsRealPlayer(player) &&
           (session->HasClient() || TestPlayerMgr::Instance().IsTestPlayer(player)) &&
           !sPlayerbotAIConfig.IsInRandomAccountList(session->GetAccountId());
}

std::vector<Player*> Watchers()
{
    std::vector<Player*> watchers;
    std::shared_lock<std::shared_mutex> guard(*HashMapHolder<Player>::GetLock());
    for (auto const& pair : ObjectAccessor::GetPlayers())
    {
        Player* player = pair.second;
        if (player && player->IsInWorld() && !player->IsBeingTeleported() && IsPerson(player))
            watchers.push_back(player);
    }
    return watchers;
}

// The command's watch ends: no watcher keeps its bot as seer (the login watch, where on, goes on at the next tick)
void End()
{
    progress.erase(watchedGuid.GetCounter());
    if (Player* bot = ObjectAccessor::FindConnectedPlayer(watchedGuid))
        EndViews(bot);
    namedOn.store(false, std::memory_order_relaxed);
    watchedGuid.Clear();
    watchedName.clear();
}

// The watcher's viewpoint given back when it is on a player other than `keep` (the bot watched before: the rotation,
// a bot gone, a switch between the command's and the login watch, the login watch switched off)
void Release(Player* watcher, ObjectGuid keep)
{
    ObjectGuid const seen = watcher->GetGuidValue(PLAYER_FARSIGHT);
    if (seen && seen != keep)
        if (Player* before = ObjectAccessor::FindConnectedPlayer(seen))
            watcher->SetViewpoint(before, false);
}

// The online bots of the watcher's race and class outside an instance (the watch follows into none)
std::vector<uint32> CandidatesOf(Player* watcher)
{
    std::vector<uint32> found;
    std::shared_lock<std::shared_mutex> guard(*HashMapHolder<Player>::GetLock());
    for (auto const& pair : ObjectAccessor::GetPlayers())
    {
        Player* const bot = pair.second;
        if (bot && !IsRealPlayer(bot) && bot->IsInWorld() && bot->getRace() == watcher->getRace() &&
            bot->getClass() == watcher->getClass() && !bot->GetMap()->Instanceable())
            found.push_back(bot->GetGUID().GetCounter());
    }
    return found;
}

std::string Describe(Player* bot, std::vector<uint32> const& candidates)
{
    uint8 const race = bot->getRace();
    uint8 const cls = bot->getClass();
    return Acore::StringFormat(
        "{}, level {} {} {} on map {}, {} of {} online", bot->GetName(), bot->GetLevel(),
        race < std::size(BridgeTexts::Facts::RACE_WORDS) ? BridgeTexts::Facts::RACE_WORDS[race] : "",
        cls < std::size(BridgeTexts::Facts::CLASS_WORDS) ? BridgeTexts::Facts::CLASS_WORDS[cls] : "", bot->GetMapId(),
        WatchChoice::PlaceOf(candidates, bot->GetGUID().GetCounter()), WatchChoice::CountOf(candidates));
}

void Say(Player* watcher, std::string const& line)
{
    ChatHandler(watcher->GetSession()).SendSysMessage(line);
    LOG_INFO("playerbots", "[Watch] login watch: {} {}", watcher->GetName(), line);
}

// The login watch's bot of one watcher this tick, empty when the watcher is left alone. At its login (and on its
// next command while alone) the watch picks the online bot of its race and class it watched last, else the first
// by guid; when that bot is gone, or on the next command, the next one. Under autoLock
ObjectGuid AutoBotOf(Player* watcher)
{
    uint32 const key = watcher->GetGUID().GetCounter();
    auto const held = autoBots.find(key);
    ObjectGuid const before = held == autoBots.end() ? ObjectGuid() : held->second;
    bool const fresh = decided.insert(key).second;
    bool const next = nextAsked.erase(key) > 0;
    if (!fresh && before.IsEmpty())
        return ObjectGuid();

    bool const there = !before.IsEmpty() && ObjectAccessor::FindConnectedPlayer(before);
    if (!fresh && !next && there)
        return before;

    std::vector<uint32> const candidates = CandidatesOf(watcher);
    uint32 const pick = WatchChoice::Pick(candidates, before.GetCounter(), !next);
    if (!pick)
    {
        if (fresh)
        {
            autoBots.erase(key);
            Say(watcher,
                "WATCH: no bot of your race and class is online, so this login stays a normal one "
                "(.playerbots watch next asks again)");
            return ObjectGuid();
        }

        if (waiting.insert(key).second)
            Say(watcher,
                "WATCH: the bot you watched is gone and no other bot of your race and class is online; the "
                "watch waits for one");
        return before;
    }

    ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(pick);
    Player* const bot = ObjectAccessor::FindConnectedPlayer(guid);
    if (next && guid == before)
    {
        Say(watcher, "WATCH: no other bot of your race and class is online");
        return before;
    }

    autoBots[key] = guid;
    waiting.erase(key);
    if (bot)
        Say(watcher,
            Acore::StringFormat("WATCH: {}you watch {} (.playerbots watch next: the next one)",
                                !fresh && !next ? "the bot you watched is gone; " : "", Describe(bot, candidates)));
    // WS18i (WS.67): a grouped bot's group is named as the watch starts
    if (bot)
        if (std::string const group = WatchWords::GroupLine(MemberNames(bot)); !group.empty())
            Say(watcher, "WATCH: " + group);
    return guid;
}
void Remember(WorldLogFormat::DecisionRow const& row)
{
    Past past{row.kind, std::string(row.choice), std::string(row.reason), row.value, getMSTime(), 0};
    std::lock_guard<std::mutex> guard(thoughtLock);
    past.seq = ++pastSeq;
    std::deque<Past>& rows = recent[static_cast<uint32>(row.bot)];
    rows.push_back(std::move(past));
    if (rows.size() > PAST_ROWS)
        rows.pop_front();
}

char const* LegWord(TravelRoute::LegType type)
{
    switch (type)
    {
        case TravelRoute::LegType::Walk:
            return "walk";
        case TravelRoute::LegType::Portal:
            return "portal";
        case TravelRoute::LegType::Flight:
            return "flight";
        case TravelRoute::LegType::Transport:
            return "transport";
        case TravelRoute::LegType::Hearth:
            return "hearth";
        case TravelRoute::LegType::Fly:
            return "fly";
        case TravelRoute::LegType::StaticPortal:
            return "static_portal";
        case TravelRoute::LegType::Teleport:
            return "teleport";
    }
    return "other";
}

// `watch why`: the watched bot's goal, status, order, trip, steering and last decisions, a line each; world thread
void TellWhy(ChatHandler* handler, Player* bot, PlayerbotAI* botAI)
{
    handler->PSendSysMessage("WATCH: why {}", bot->GetName());

    Planner::GoalApply::BotGoals const* const goals = botAI->planner.goals.get();
    if (goals && goals->slot.Query().Is())
    {
        Planner::GoalApply::Active const& goal = goals->slot.Query();
        handler->PSendSysMessage("WATCH: goal: {} {} ({}), from the {}", Planner::Goals::KindWord(goal.kind),
                                 goal.target, goal.reason, Planner::GoalApply::SourceWord(goal.source));
    }
    else
        handler->PSendSysMessage("WATCH: goal: none");

    handler->PSendSysMessage("WATCH: status: {}",
                             WorldLog::NewRpgStatusWord(static_cast<int32>(botAI->rpgInfo.GetStatus())));

    std::string const order = BotWatch::OrderText(botAI);
    handler->PSendSysMessage("WATCH: order: {}", order.empty() ? "none" : order);

    if (HeldTrip const* const trip = botAI->GetTravel().Trip())
    {
        TravelRoute::Leg const* const leg = trip->CurrentLeg();
        std::string const where =
            leg ? Acore::StringFormat("leg {}/{} {}", trip->trip.legIdx + 1, trip->trip.legs.size(), LegWord(leg->type))
                : std::string("no leg yet");
        handler->PSendSysMessage("WATCH: trip: to map {} {:.0f} {:.0f}, {}", trip->dest.GetMapId(),
                                 trip->dest.GetPositionX(), trip->dest.GetPositionY(), where);
    }
    else
        handler->PSendSysMessage("WATCH: trip: none");

    std::string const sources = Steering::Sources(botAI);
    handler->PSendSysMessage("WATCH: steering: {}", sources.empty() ? "off" : sources);

    std::vector<Past> past;
    {
        std::lock_guard<std::mutex> guard(thoughtLock);
        auto const rows = recent.find(bot->GetGUID().GetCounter());
        if (rows != recent.end())
            past.assign(rows->second.rbegin(), rows->second.rend());
    }
    if (past.empty())
        handler->PSendSysMessage("WATCH: decisions: none yet");
    for (size_t i = 0; i < past.size(); ++i)
        handler->PSendSysMessage("WATCH: decision {}: {} s ago, {} {}, reason {}, value {:.1f}", i + 1,
                                 GetMSTimeDiffToNow(past[i].atMs) / IN_MILLISECONDS,
                                 WorldLogFormat::DecisionKindWord(past[i].kind), past[i].choice,
                                 past[i].reason.empty() ? "-" : past[i].reason, past[i].value);
}

// `watch why [<bot>]`: without a name the named watch's bot, else the one the calling player watches
void Why(ChatHandler* handler, std::string who)
{
    Player* bot = nullptr;
    bool const named = namedOn.load(std::memory_order_relaxed);
    if (!who.empty())
    {
        bot = normalizePlayerName(who) ? ObjectAccessor::FindPlayerByName(who) : nullptr;
        if (!bot)
        {
            handler->PSendSysMessage("WATCH: why: no online bot named {}", who);
            return;
        }
    }
    else
    {
        WorldSession* const session = handler->GetSession();
        bot = BotWatch::WatchedBotOf(session ? session->GetPlayer() : nullptr);
    }

    if (!bot)
        handler->PSendSysMessage("WATCH: why: no watched bot is online");
    else if (!Holds(watchedKeys, bot->GetGUID().GetCounter()) && !(named && bot->GetGUID() == watchedGuid))
        handler->PSendSysMessage("WATCH: why: {} is not watched", bot->GetName());
    else if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        TellWhy(handler, bot, botAI);
    else
        handler->PSendSysMessage("WATCH: why: {} is no bot", bot->GetName());
}

// `watch scene [<bot>] [<name>]` (awareness-3 AT3a): a first word that is an online bot names the bot and the rest
// the file; otherwise all of it is the name and the bot is the one `why` takes without a word
void SceneCommand(ChatHandler* handler, std::string const& args)
{
    size_t const space = args.find(' ');
    std::string who = args.substr(0, space);
    std::string const rest = space == std::string::npos ? std::string() : args.substr(space + 1);
    Player* bot = !who.empty() && normalizePlayerName(who) ? ObjectAccessor::FindPlayerByName(who) : nullptr;
    if (bot && !GET_PLAYERBOT_AI(bot))
        bot = nullptr;
    std::string const name = bot ? rest : args;
    if (!bot)
    {
        WorldSession* const session = handler->GetSession();
        bot = BotWatch::WatchedBotOf(session ? session->GetPlayer() : nullptr);
    }

    if (!bot)
        handler->PSendSysMessage("WATCH: scene: no watched bot is online");
    else if (!GET_PLAYERBOT_AI(bot))
        handler->PSendSysMessage("WATCH: scene: {} is no bot", bot->GetName());
    else
        handler->PSendSysMessage("WATCH: scene {}: {}", bot->GetName(), Scene::Write(bot, name));
}
}  // namespace

std::string BotWatch::OrderText(PlayerbotAI* botAI)
{
    NewRpgInfo::DoQuest const* const doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    Planner::QuestOrderRun const* const run = doing ? &doing->order : nullptr;
    // The quest the executor picked last; before its first pick the order's first expected one
    uint32 questId = doing ? doing->questId : 0;
    if (!questId && run && !run->order.expected.empty())
        questId = run->order.expected.front().quest;
    if (!run)
        return {};

    Quest const* const quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
    return Acore::StringFormat("{}, quest {} {}", Planner::QuestOrderWordName(run->order.word), questId,
                               quest ? quest->GetTitle() : "(none)");
}

void BotWatch::DecisionsAfter(uint32 bot, uint32& afterSeq,
                              std::function<void(std::string_view kind, std::string const& choice,
                                                 std::string const& reason, float value)> const& take)
{
    std::lock_guard<std::mutex> guard(thoughtLock);
    auto const rows = recent.find(bot);
    if (rows == recent.end())
        return;

    for (Past const& past : rows->second)
        if (past.seq > afterSeq)
        {
            take(WorldLogFormat::DecisionKindWord(past.kind), past.choice, past.reason, past.value);
            afterSeq = past.seq;
        }
}

Player* BotWatch::WatchedBotOf(Player const* watcher)
{
    if (namedOn.load(std::memory_order_relaxed))
        return ObjectAccessor::FindConnectedPlayer(watchedGuid);
    if (!watcher)
        return nullptr;

    std::lock_guard<std::mutex> guard(autoLock);
    auto const held = autoBots.find(watcher->GetGUID().GetCounter());
    return held == autoBots.end() ? nullptr : ObjectAccessor::FindConnectedPlayer(held->second);
}

void BotWatch::NoteDecision(WorldLogFormat::DecisionRow const& row)
{
    if (!anyWatch.load(std::memory_order_relaxed) || !Holds(watchedKeys, static_cast<uint32>(row.bot)) ||
        row.kind == WorldLogFormat::DecisionKind::CombatAction)
        return;

    Remember(row);
    if (!WatchWords::Listens(row.kind))
        return;

    Thought thought{static_cast<uint32>(row.bot), {}};
    thought.row.kind = row.kind;
    thought.row.choice = row.choice;
    thought.row.reason = row.reason;
    thought.row.value = row.value;
    thought.row.ref = row.ref;
    for (size_t i = 0; i < row.alternatives.Count(); ++i)
        thought.row.alternatives.emplace_back(row.alternatives[i].word, row.alternatives[i].value);
    Keep(std::move(thought));
}

void BotWatch::NoteAttacked(Player const* bot, Unit const* attacker)
{
    if (!anyWatch.load(std::memory_order_relaxed) || !bot || !attacker ||
        !Holds(watchedKeys, bot->GetGUID().GetCounter()))
        return;

    Thought thought{bot->GetGUID().GetCounter(), {}};
    thought.row.kind = WorldLogFormat::DecisionKind::Fight;
    // A player's pet or charm is the player's fight
    if (Player const* const player = attacker->GetCharmerOrOwnerPlayerOrPlayerItself())
    {
        thought.row.choice = WatchWords::ATTACKED_PLAYER;
        thought.row.ref = player->GetGUID().GetCounter();
    }
    else
    {
        thought.row.choice = WatchWords::ATTACKED;
        thought.row.alternatives.emplace_back("entry", float(attacker->GetEntry()));
    }
    Keep(std::move(thought));
}

void BotWatch::NoteEvent(Player const* bot, EventLog::EventType type, std::string_view source, uint32 id)
{
    if (!anyWatch.load(std::memory_order_relaxed) || !bot || !Holds(watchedKeys, bot->GetGUID().GetCounter()))
        return;

    WatchWords::Event event;
    switch (type)
    {
        case EventLog::EventType::QuestOrder:
            event = WatchWords::Event::Order;
            break;
        case EventLog::EventType::Retreat:
            event = WatchWords::Event::Retreat;
            break;
        case EventLog::EventType::Travel:
            event = WatchWords::Event::Travel;
            break;
        default:
            return;
    }
    Thought thought{bot->GetGUID().GetCounter(), {}};
    if (!WatchWords::EventRow(event, source, thought.row))
        return;
    if (thought.row.choice == WatchWords::DANGER)
        thought.row.reason = AwarenessRules::Word(static_cast<AwarenessRules::DangerCause>(id));
    Keep(std::move(thought));
}

bool BotWatch::IsWatcher(Player const* player)
{
    return player && anyWatch.load(std::memory_order_relaxed) && Holds(watcherKeys, player->GetGUID().GetCounter());
}

void BotWatch::HoldVitals(Player* player)
{
    if (!IsWatcher(player))
        return;

    Vitals kept;
    {
        std::lock_guard<std::mutex> guard(heldLock);
        auto const found = heldVitals.find(player->GetGUID().GetCounter());
        if (found == heldVitals.end())
            return;
        kept = found->second;
    }

    if (player->IsAlive() && player->GetHealth() != kept.health)
        player->SetHealth(kept.health);
    if (player->getPowerType() == kept.power && player->GetPower(kept.power) != kept.value)
        player->SetPower(kept.power, kept.value);
}

void BotWatch::Update(uint32 diff)
{
    tickTimer += diff;
    if (tickTimer < TICK_MS)
        return;
    tickTimer = 0;

    bool const named = namedOn.load(std::memory_order_relaxed);
    bool const autoOn = !named && AutoOn();
    if (!named && !autoOn && !anyWatch.load(std::memory_order_relaxed))
    {
        std::lock_guard<std::mutex> guard(autoLock);
        autoBots.clear();
        decided.clear();
        nextAsked.clear();
        waiting.clear();
        mirrored.clear();
        repeats.Keep({});
        walkWaits.clear();
        std::lock_guard<std::mutex> thoughtGuard(thoughtLock);
        recent.clear();
        {
            std::lock_guard<std::mutex> heldGuard(heldLock);  // innermost: released before any call out
            heldVitals.clear();
        }
        Scene::Follow({});
        return;
    }

    // Who watches whom this tick: every real player the command's bot, else each the login watch's bot of its own
    std::vector<Player*> const watchers = Watchers();
    std::vector<std::pair<Player*, ObjectGuid>> pairs;
    if (named)
        for (Player* watcher : watchers)
            pairs.emplace_back(watcher, watchedGuid);
    else if (autoOn)
    {
        std::lock_guard<std::mutex> guard(autoLock);
        for (Player* watcher : watchers)
            if (ObjectGuid const bot = AutoBotOf(watcher))
                pairs.emplace_back(watcher, bot);
    }

    // The command's bot is watched with or without a watcher (its idle lines go to the log)
    std::vector<uint32> bots;
    if (named)
        bots.push_back(watchedGuid.GetCounter());
    std::vector<uint32> watcherIds;
    std::vector<std::pair<Player*, ObjectGuid>> served;
    for (auto const& [watcher, guid] : pairs)
    {
        bool const known = std::find(bots.begin(), bots.end(), guid.GetCounter()) != bots.end();
        if ((!known && bots.size() >= WATCH_SLOTS) || watcherIds.size() >= WATCH_SLOTS)
            continue;
        if (!known)
            bots.push_back(guid.GetCounter());
        watcherIds.push_back(watcher->GetGUID().GetCounter());
        served.emplace_back(watcher, guid);
    }

    // A watcher of the last tick that watches nothing now gives its viewpoint back before its bot leaves the keys
    for (Player* watcher : watchers)
        if (Holds(watcherKeys, watcher->GetGUID().GetCounter()) &&
            std::find(watcherIds.begin(), watcherIds.end(), watcher->GetGUID().GetCounter()) == watcherIds.end())
        {
            Release(watcher, ObjectGuid());
            Unbody(watcher);
        }
    Store(watchedKeys, bots);
    Store(watcherKeys, watcherIds);
    // The scene's rings follow the watched bots, with or without a watcher (Scene.h)
    Scene::Follow(bots);
    anyWatch.store(!bots.empty(), std::memory_order_relaxed);
    for (auto it = idles.begin(); it != idles.end();)
        it = std::find(bots.begin(), bots.end(), it->first) == bots.end() ? idles.erase(it) : std::next(it);
    for (auto it = mirrored.begin(); it != mirrored.end();)
    {
        bool const gone = std::find(watcherIds.begin(), watcherIds.end(), it->first) == watcherIds.end();
        it = gone ? mirrored.erase(it) : std::next(it);
    }
    {
        std::lock_guard<std::mutex> guard(heldLock);
        std::erase_if(heldVitals, [&watcherIds](auto const& entry)
                      { return std::find(watcherIds.begin(), watcherIds.end(), entry.first) == watcherIds.end(); });
    }
    for (auto it = progress.begin(); it != progress.end();)
        it = std::find(bots.begin(), bots.end(), it->first) == bots.end() ? progress.erase(it) : std::next(it);

    repeats.Keep(bots);
    {
        std::lock_guard<std::mutex> guard(thoughtLock);
        std::erase_if(recent, [&bots](auto const& entry)
                      { return std::find(bots.begin(), bots.end(), entry.first) == bots.end(); });
    }
    for (auto it = walkWaits.begin(); it != walkWaits.end();)
        it = std::find(bots.begin(), bots.end(), it->first) == bots.end() ? walkWaits.erase(it) : std::next(it);

    std::unordered_map<uint32, std::vector<std::string>> lines = TakeThoughts();
    std::unordered_map<uint32, std::vector<QuestRise>> rises;
    for (uint32 const key : bots)
    {
        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(key));
        if (bot && bot->IsInWorld() && !bot->IsBeingTeleported())
        {
            ProgressLines(bot, lines[key], rises[key]);
            IdleLine(bot, lines[key]);
        }
    }

    for (auto const& [watcher, guid] : served)
    {
        Release(watcher, guid);
        Prepare(watcher);
        Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
        if (bot && bot->IsInWorld() && !bot->IsBeingTeleported())
        {
            Follow(watcher, bot);
            ObjectGuid& last = mirrored[watcher->GetGUID().GetCounter()];
            Mirror(watcher, bot, last != guid);
            last = guid;
            auto const rose = rises.find(guid.GetCounter());
            if (rose != rises.end())
                SendRises(watcher, rose->second);
        }
        HideWeapons(watcher);

        auto const said = lines.find(guid.GetCounter());
        if (said == lines.end())
            continue;

        ChatHandler chat(watcher->GetSession());
        for (std::string const& line : said->second)
            chat.SendSysMessage(line);
        linesSent += uint32(said->second.size());
    }
}

bool BotWatch::HandleNextCommand(ChatHandler* handler, char const* args)
{
    WorldSession* const session = handler->GetSession();
    std::string who = args ? args : "";
    who = who.substr(0, who.find(' '));
    Player* watcher = nullptr;
    if (!who.empty() && (!session || session->GetSecurity() >= SEC_GAMEMASTER))
        watcher = normalizePlayerName(who) ? ObjectAccessor::FindPlayerByName(who) : nullptr;
    else if (session)
        watcher = session->GetPlayer();

    if (!watcher || !IsPerson(watcher))
    {
        handler->PSendSysMessage("WATCH: next: no player {}in the world", who.empty() ? "" : who + " ");
        return true;
    }

    if (namedOn.load(std::memory_order_relaxed) || !AutoOn())
    {
        handler->PSendSysMessage("WATCH: next: the login watch is off here");
        return true;
    }

    {
        std::lock_guard<std::mutex> guard(autoLock);
        uint32 const key = watcher->GetGUID().GetCounter();
        // Left alone at its login: the login is handled again
        if (!autoBots.count(key))
            decided.erase(key);
        nextAsked.insert(key);
    }
    handler->PSendSysMessage("WATCH: next: {} switches within a second", watcher->GetName());
    return true;
}

bool BotWatch::HandleCommand(ChatHandler* handler, char const* args)
{
    std::string name = args ? args : "";
    std::string const second = name.find(' ') == std::string::npos ? "" : name.substr(name.find(' ') + 1);
    name = name.substr(0, name.find(' '));
    if (name == "fresh")
    {
        std::string who = second.substr(0, second.find(' '));
        Player* const bot = normalizePlayerName(who) ? ObjectAccessor::FindPlayerByName(who) : nullptr;
        uint32 mails = 0;
        if (!bot || !GET_PLAYERBOT_AI(bot))
            handler->PSendSysMessage("WATCH: fresh: no online bot named {}", who);
        else if (!Fresh(bot, mails))
            handler->PSendSysMessage("WATCH: fresh: no creation data for {}", who);
        else
            handler->PSendSysMessage(
                "WATCH: fresh: {} is a new race {} class {} character, level {}, {} copper, {} mails deleted", who,
                bot->getRace(), bot->getClass(), bot->GetLevel(), bot->GetMoney(), mails);
        return true;
    }

    if (name == "why")
    {
        Why(handler, second.substr(0, second.find(' ')));
        return true;
    }

    if (name == "scene")
    {
        SceneCommand(handler, second);
        return true;
    }

    if (name.empty())
    {
        if (!watchedName.empty())
        {
            Player* bot = ObjectAccessor::FindConnectedPlayer(watchedGuid);
            std::string watchers;
            for (Player* watcher : Watchers())
                watchers += " " + watcher->GetName() + (bot ? StateOf(watcher, bot) : std::string());
            handler->PSendSysMessage("WATCH: {} (guid {}), watchers:{}", watchedName, watchedGuid.GetCounter(),
                                     watchers.empty() ? " none" : watchers);
        }
        else if (AutoOn())
        {
            // The login watch: "<watcher> > <bot> (guid N) (state)" or "<watcher> alone" per real player
            std::string watchers;
            std::lock_guard<std::mutex> guard(autoLock);
            for (Player* watcher : Watchers())
            {
                auto const held = autoBots.find(watcher->GetGUID().GetCounter());
                Player* bot = held == autoBots.end() ? nullptr : ObjectAccessor::FindConnectedPlayer(held->second);
                if (held == autoBots.end())
                    watchers += " " + watcher->GetName() + " alone;";
                else
                    watchers += Acore::StringFormat(
                        " {} > {} (guid {}){};", watcher->GetName(), bot ? bot->GetName() : std::string("gone"),
                        held->second.GetCounter(), bot ? StateOf(watcher, bot) : std::string());
            }
            handler->PSendSysMessage("WATCH: login watch, watchers:{}", watchers.empty() ? " none" : watchers);
        }
        else
            handler->PSendSysMessage("WATCH: none (usage: playerbots watch <bot name>|off|fresh <bot name>|next)");
        return true;
    }

    if (name == "off")
    {
        End();
        handler->PSendSysMessage("WATCH: off");
        return true;
    }

    ObjectGuid const guid = normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid();
    if (!guid)
    {
        handler->PSendSysMessage("WATCH: no character named {}", name);
        return true;
    }

    End();
    watchedGuid = guid;
    watchedName = name;
    tickTimer = TICK_MS;
    namedOn.store(true, std::memory_order_relaxed);

    Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
    if (bot)
    {
        handler->PSendSysMessage("WATCH: {} (guid {}): race {} class {} level {}, {}", name, guid.GetCounter(),
                                 bot->getRace(), bot->getClass(), bot->GetLevel(),
                                 GET_PLAYERBOT_AI(bot) ? "a bot" : "no bot");
        // WS18i (WS.67): a grouped bot's group is named as the watch starts
        if (std::string const group = WatchWords::GroupLine(MemberNames(bot)); !group.empty())
            handler->PSendSysMessage("WATCH: {}", group);
    }
    else
        handler->PSendSysMessage("WATCH: {} (guid {}): not online yet", name, guid.GetCounter());
    return true;
}

void AddSC_bot_watch() { new BotWatchPlayerScript(); }
