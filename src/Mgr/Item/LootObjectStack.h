/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_LOOTOBJECTSTACK_H
#define PLAYERBOTS_LOOTOBJECTSTACK_H

#include <array>
#include <chrono>
#include <string_view>

#include "ChestRules.h"
#include "LootInteraction.h"
#include "ObjectGuid.h"

class AiObjectContext;
class Player;
class PlayerbotAI;
class Quest;
class Spell;
class WorldObject;

struct ItemTemplate;

class LootStrategy
{
public:
    LootStrategy() {}
    virtual ~LootStrategy() {};
    virtual bool CanLoot(ItemTemplate const* proto, PlayerbotAI* botAI) = 0;
    virtual std::string const GetName() = 0;
};

constexpr uint8 MAX_LOOT_LOCK_REQUIREMENTS = 8;

struct LootLockRequirement
{
    uint32 SkillId = 0;
    uint32 ReqSkillValue = 0;
    uint32 ReqItem = 0;
    uint32 LockType = 0;
};

class LootObject
{
public:
    LootObject() : skillId(0), reqSkillValue(0), reqItem(0) {}
    LootObject(Player* bot, ObjectGuid guid);
    LootObject(LootObject const& other) = default;
    LootObject& operator=(LootObject const& other) = default;

    bool IsEmpty() { return !guid; }
    // refreshed: the caller built or refreshed this object just now and nothing ran since, so the refresh the test
    // makes would read the same state (LG8)
    bool IsLootPossible(Player* bot, bool refreshed = false);
    // True when the bot is within the server's interaction range for this target: the core
    // creature range for corpses, or the gameobject's own type/display/spell based range.
    bool IsAtInteractDistance(Player* bot);
    void Refresh(Player* bot, ObjectGuid guid);
    WorldObject* GetWorldObject(Player* bot);
    uint32 GetLockType() const { return _lockType; }
    ObjectGuid guid;

    uint32 skillId;
    uint32 reqSkillValue;
    uint32 reqItem;
    // A chest the chest rule took (QT41): fetched from afar, so the bot's height is no test (the walk and the open
    // decide); set by the stack's pick, carried by the loot target
    bool chest = false;

    static bool IsNeededForQuest(Player* bot, uint32 itemId);
    // An item the quest drops for its holder that no objective names (quest_template ItemDrop): wanted below its
    // quantity (questing WT35a; adapted from mod-playerbots PR #2632, head d4e5d110, without its use-reagent branch)
    static bool IsQuestExtraItemWanted(Player* bot, Quest const* quest, uint32 itemId);

private:
    void AddLockRequirement(LootLockRequirement const& requirement);
    // GetWorldObject without its refresh
    WorldObject* FindWorldObject(Player* bot);

    std::array<LootLockRequirement, MAX_LOOT_LOCK_REQUIREMENTS> _lockRequirements;
    uint8 _lockRequirementCount = 0;
    uint32 _lockType = 0;
    bool _hasUnsupportedLockRequirement = false;
};

class LootTarget
{
public:
    LootTarget(ObjectGuid guid);
    LootTarget(ObjectGuid guid, time_t asOfTime);
    LootTarget(LootTarget const& other) = default;

public:
    LootTarget& operator=(LootTarget const& other) = default;
    bool operator<(LootTarget const& other) const;
    // Neither paused nor left
    bool IsReady() const;
    void Defer();
    // A failed try in the chest rule's stay `stay` (ChestRules::Failures)
    void Fail(uint32 stay);
    bool GivenUp() const { return _failures.Left(); }
    bool GivenUpOver(uint32 stay) const;
    // The leaving ended: no pause, nothing counted
    void Reconsider();

public:
    ObjectGuid guid;
    time_t asOfTime;
    LootInteraction::LeftForRoom left;
    float reach{0.0f};  // the yards the target may be fetched from beyond the loot distance (GatherPassBy), 0: none

private:
    std::chrono::steady_clock::time_point _retryUntil;
    uint8 _retryCount = 0;
    ChestRules::Failures _failures;
};

class LootTargetList : public std::set<LootTarget>
{
public:
    void shrink(time_t fromTime);
};

class LootObjectStack
{
public:
    LootObjectStack(Player* bot) : bot(bot) {}

    bool Add(ObjectGuid guid, float reach = 0.0f);
    // A dead target of the bot's enters the list with its kill's reach (MoveToLootRules::KillReach) and the
    // nearest-loot cache (500 ms) is dropped, so the next loot trigger sees the corpse; so is a loot target that is no
    // kill of the bot's (planner PX.14). Returns what Add returns
    bool AddKill(ObjectGuid guid);
    void Remove(ObjectGuid guid);
    // Drops an empty mark: a quest that wants an item from the object still opens it
    void ForgetEmpty(ObjectGuid guid);
    void Clear();
    LootObject GetLoot(float maxDistance = 0);

    bool IsLootPending() const { return _interaction.Pending(); }
    bool HasInteraction() const { return _interaction.Guid != 0; }
    bool InteractionExpired() const { return _interaction.Expired; }
    ObjectGuid InteractionGuid() const { return ObjectGuid(_interaction.Guid); }
    uint32 InteractionGeneration() const { return _interaction.Generation; }
    // The loot responses the bot took so far: a reader that keeps the count sees whether it opened loot since
    uint32 Opens() const { return _opens; }
    void NoteOpened() { ++_opens; }
    bool PrepareLoot(ObjectGuid guid, bool encounter, uint32 now);
    void BeginLoot(ObjectGuid guid, uint32 now);
    bool OwnsCast(Spell const* spell) const;
    bool LootOpened(ObjectGuid guid);
    // keepsEmpty: a corpse with nothing stored waits like a game object (a dungeon key left for a human, #3102)
    // nothing: a game object or a corpse of which the bot takes nothing (LootInteraction::NothingFor); refused: a game
    // object that keeps items the bot refuses; again: one worked several times (a vein, a herb, a fishing pool);
    // rolling: the window showed a slot under a group roll
    void CompleteResponse(ObjectGuid guid, uint32 gold, uint32 stored, bool leftForRoom, bool keepsEmpty = false,
                          bool nothing = false, bool refused = false, bool again = false, bool rolling = false);
    // The bot still stands after its last release (PY6): the time left, 0 if it may open a window
    uint32 StandLeft(uint32 now) const { return _interaction.StandLeft(now); }
    bool AcceptUnsolicitedLoot(ObjectGuid guid);
    void Cancel(std::string_view reason);
    void Observe(uint32 now, bool canMove);
    bool ConsumeExpiry() { return LootInteraction::ConsumeExpiry(_interaction, *this); }
    void Trace(std::string_view event, std::string_view detail);
    // A failed attempt: the target waits before its next one. leftFor names the failure (walk: not reached, open: not
    // opened; empty: a fight or a move away, no failure): a chest the chest rule took is then left for the stay, any
    // other target after its third (ChestRules::Failures)
    void DeferLoot(ObjectGuid guid, std::string_view leftFor = {});
    bool CanAttemptLoot(ObjectGuid guid) const;
    // True while the target keeps its mark: an item left for lack of room (its worth was counted then) or nothing in
    // it for the bot
    bool WasLeft(ObjectGuid guid) const;
    // Put off: after a failed attempt, or left for room the bags do not have yet
    bool IsDeferred(ObjectGuid guid) const;
    bool Holds(ObjectGuid guid) const { return availableLoot.contains(LootTarget(guid)); }
    // The yards a target may be fetched from beyond the loot distance (the pass-by gate's, GatherPassBy), 0: none
    float Reach(ObjectGuid guid) const;

    // The chest rule (QT41, ChestRules.h): the stay it runs in, 0 while it is off (neither a trip held nor a work
    // status); a new stay forgets the last one's chests and takes their reach
    uint32 ChestStay();
    bool MetChest(ObjectGuid guid) const { return _chests.Met(guid.GetRawValue()); }
    bool TakenChest(ObjectGuid guid) const { return _chests.Taken(guid.GetRawValue()); }
    void TakeChest(ObjectGuid guid, float reach);
    void RefuseChest(ObjectGuid guid);

private:
    LootObject GetNearest(float maxDistance = 0);
    void LeaveLoot(ObjectGuid guid, uint32 stored);
    void LeaveEmptyLoot(ObjectGuid guid, bool rolling);
    // The target's mark stands; a corpse's is asked against the corpse
    bool Marked(LootTarget const& target) const;
    void Finish();
    void ClearSelection(ObjectGuid guid);
    void Unreach(ObjectGuid guid);
    // What ChestStay would return, without beginning it
    uint32 CurrentStay() const;

    Player* bot;
    LootTargetList availableLoot;
    LootInteraction::Transaction _interaction;
    ObjectGuid _interactionMaster;
    uint32 _interactionMap = 0;
    uint32 _interactionInstance = 0;
    uint32 _castSpellId = 0;
    uint32 _opens = 0;
    bool _encounterInteraction = false;
    ChestRules::Ledger _chests;
};

#endif
