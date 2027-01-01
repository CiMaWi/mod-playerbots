/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERBOTAI_H
#define PLAYERBOTS_PLAYERBOTAI_H

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <stack>
#include <unordered_set>

#include "BotEventTypes.h"
#include "Chat.h"
#include "ChatFilter.h"
#include "ChatHelper.h"
#include "CreatureData.h"
#include "EncounterGateTypes.h"
#include "Event.h"
#include "ForceRebuff.h"
#include "Item.h"
#include "KnownTimes.h"
#include "LFG.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PlayerbotAIBase.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotSecurity.h"
#include "PlayerbotTextMgr.h"
#include "QuestDef.h"
#include "QuestStatTypes.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "Strategy.h"
#include "TacticIds.h"
#include "TestConstraintTypes.h"
#include "Timer.h"
#include "TravelMgr.h"
#include "Util.h"
#include "WorldPacket.h"

class Action;
class AiObjectContext;
class BotSkill;
class BotTactics;
class BotTravel;
class Creature;
class Engine;
class ExternalEventHelper;
class Group;
enum class TurnSnapSite : uint8;  // NaturalTurn.h
struct TurnGoal;                  // NaturalTurn.h
// PvpTestCounters.h
enum class TacticCounter : uint8;
struct PvpTestCounterBlock;
namespace Tune
{
struct TuneSet;  // Tune.h
}
namespace Without
{
struct Set;  // Without.h
}
namespace CombatRecord
{
struct State;  // CombatRecord.h
}
namespace GroupClaims
{
class Store;  // GroupClaims.h
}
class ReactionEngine;
class Gameobject;
class Item;
class Player;
class PlayerbotMgr;
class Spell;
class SpellInfo;
class Unit;
class WorldObject;
class WorldPosition;

// The bot's feature state (BotRpgState.h): only names here, so an edit of these types does not recompile the module
struct BotRpgState;
struct NewRpgInfo;  // NewRpgInfo.h
struct RpgMemos;    // RpgMemos.h
namespace BankMail
{
struct BotBankMail;  // BankMailState.h
}
namespace FishGear
{
struct Held;  // FishGearState.h
}
namespace Objectives
{
struct Memory;  // ObjectiveMemory.h
}
namespace EngineRules
{
// EngineRules.h
class DropMarks;
struct Memory;
}  // namespace EngineRules
namespace CombatTally
{
// CombatTallyState.h
enum class CastRefusal : std::uint8_t;
struct Fight;
struct PowerGate;
}  // namespace CombatTally
namespace Planner
{
struct BotState;  // PlannerBotState.h
}

struct CreatureData;
struct GameObjectData;

namespace WorldLog
{
struct BotLog;
}

namespace WorldPvp
{
struct BotEnthusiasm;
struct FlagState;
struct PlaceMemo;
struct ThreatMemo;
}  // namespace WorldPvp

namespace ItemUse
{
struct BotItems;
struct BotUsable;
}  // namespace ItemUse

namespace Awareness
{
struct Store;
}

namespace TargetPick
{
struct State;
}

namespace TeamRead
{
struct Store;
}
namespace HiddenMemory
{
struct Store;  // closed: only HiddenMemory.cpp knows it
struct Free
{
    void operator()(Store* store) const;
};
}  // namespace HiddenMemory

namespace Steering
{
struct Store;
}
namespace WantedThings
{
struct Store;  // WantedThings.h
}

namespace BotMotion
{
struct Store;
}

namespace EnemyPicture
{
struct Store;
}

enum StrategyType : uint32;

bool IsRealPlayer(Player* player);
// The one answer to "is this a person" (BotKindRules::IsPerson): a client's player, a selfbot included, or the headless
// test player; never a bot, also not one that is still logging in and has no AI yet
bool IsPersonPlayer(Player* player);
bool IsSelfBot(Player* player);
bool IsAlliance(uint8 race);

class PlayerbotChatHandler : protected ChatHandler
{
public:
    explicit PlayerbotChatHandler(Player* pMasterPlayer);
    void sysmessage(std::string const str) { SendSysMessage(str.c_str()); }
    uint32 extractQuestId(std::string const str);
    uint32 extractSpellId(std::string const str)
    {
        char* source = (char*)str.c_str();
        return extractSpellIdFromLink(source);
    }
};

class MinValueCalculator
{
public:
    MinValueCalculator(float def = 0.0f) : param(nullptr), minValue(def) {}

    void probe(float value, void* p)
    {
        if (!param || minValue >= value)
        {
            minValue = value;
            param = p;
        }
    }

    void* param;
    float minValue;
};
enum ChatChannelSource
{
    SRC_GUILD,
    SRC_WORLD,
    SRC_GENERAL,
    SRC_TRADE,
    SRC_LOOKING_FOR_GROUP,
    SRC_LOCAL_DEFENSE,
    SRC_WORLD_DEFENSE,
    SRC_GUILD_RECRUITMENT,

    SRC_SAY,
    SRC_WHISPER,
    SRC_EMOTE,
    SRC_TEXT_EMOTE,
    SRC_YELL,

    SRC_PARTY,
    SRC_RAID,

    SRC_UNDEFINED
};
static std::map<ChatChannelSource, std::string> ChatChannelSourceStr = {
    {SRC_GUILD, "SRC_GUILD"},
    {SRC_WORLD, "SRC_WORLD"},
    {SRC_GENERAL, "SRC_GENERAL"},
    {SRC_TRADE, "SRC_TRADE"},
    {SRC_LOOKING_FOR_GROUP, "SRC_LOOKING_FOR_GROUP"},
    {SRC_LOCAL_DEFENSE, "SRC_LOCAL_DEFENSE"},
    {SRC_WORLD_DEFENSE, "SRC_WORLD_DEFENSE"},
    {SRC_GUILD_RECRUITMENT, "SRC_GUILD_RECRUITMENT"},

    {SRC_SAY, "SRC_SAY"},
    {SRC_WHISPER, "SRC_WHISPER"},
    {SRC_EMOTE, "SRC_EMOTE"},
    {SRC_TEXT_EMOTE, "SRC_TEXT_EMOTE"},
    {SRC_YELL, "SRC_YELL"},

    {SRC_PARTY, "SRC_PARTY"},
    {SRC_RAID, "SRC_RAID"},

    {SRC_UNDEFINED, "SRC_UNDEFINED"}};

enum ChatChannelId
{
    GENERAL = 1,
    TRADE = 2,
    LOCAL_DEFENSE = 22,
    WORLD_DEFENSE = 23,
    LOOKING_FOR_GROUP = 26,
    GUILD_RECRUITMENT = 25,
};

enum class BotTypeNumber : uint8
{
    ACTIVITY_TYPE_NUMBER = 1,
    GROUPER_TYPE_NUMBER = 2,
};

enum class GrouperType : uint8
{
    SOLO = 0,
    MEMBER = 1,
    LEADER_2 = 2,
    LEADER_3 = 3,
    LEADER_4 = 4,
    LEADER_5 = 5
};

enum ActivityType
{
    GRIND_ACTIVITY = 1,
    RPG_ACTIVITY = 2,
    TRAVEL_ACTIVITY = 3,
    OUT_OF_PARTY_ACTIVITY = 4,
    PACKET_ACTIVITY = 5,
    DETAILED_MOVE_ACTIVITY = 6,
    PARTY_ACTIVITY = 7,
    REACT_ACTIVITY = 8,
    ALL_ACTIVITY = 9,

    MAX_ACTIVITY_TYPE
};

// Playerbots.ArenaOnly.Enable: the strategy set AiFactory gave a random bot at its last reset
enum class ArenaOnlyState : uint8
{
    Off,             // not an arena-only bot
    Waiting,         // outside a battleground: the waiting strategies only
    InBattleground,  // inside: the full strategies
};

enum BotRoles : uint8
{
    BOT_ROLE_NONE = 0x00,
    BOT_ROLE_TANK = 0x01,
    BOT_ROLE_HEALER = 0x02,
    BOT_ROLE_DPS = 0x04
};

enum HUNTER_TABS
{
    HUNTER_TAB_BEAST_MASTERY,
    HUNTER_TAB_MARKSMANSHIP,
    HUNTER_TAB_SURVIVAL,
};

enum ROGUE_TABS
{
    ROGUE_TAB_ASSASSINATION,
    ROGUE_TAB_COMBAT,
    ROGUE_TAB_SUBTLETY,
};

enum PRIEST_TABS
{
    PRIEST_TAB_DISCIPLINE,
    PRIEST_TAB_HOLY,
    PRIEST_TAB_SHADOW,
};

enum DEATH_KNIGHT_TABS
{
    DEATH_KNIGHT_TAB_BLOOD,
    DEATH_KNIGHT_TAB_FROST,
    DEATH_KNIGHT_TAB_UNHOLY,
};

enum DRUID_TABS
{
    DRUID_TAB_BALANCE,
    DRUID_TAB_FERAL,
    DRUID_TAB_RESTORATION,
};

enum MAGE_TABS
{
    MAGE_TAB_ARCANE,
    MAGE_TAB_FIRE,
    MAGE_TAB_FROST,
};

enum SHAMAN_TABS
{
    SHAMAN_TAB_ELEMENTAL,
    SHAMAN_TAB_ENHANCEMENT,
    SHAMAN_TAB_RESTORATION,
};

enum PALADIN_TABS
{
    PALADIN_TAB_HOLY,
    PALADIN_TAB_PROTECTION,
    PALADIN_TAB_RETRIBUTION,
};

enum WARLOCK_TABS
{
    WARLOCK_TAB_AFFLICTION,
    WARLOCK_TAB_DEMONOLOGY,
    WARLOCK_TAB_DESTRUCTION,
};

enum WARRIOR_TABS
{
    WARRIOR_TAB_ARMS,
    WARRIOR_TAB_FURY,
    WARRIOR_TAB_PROTECTION,
};

class PacketHandlingHelper
{
public:
    void AddHandler(uint16 opcode, std::string const handler);
    void Handle(ExternalEventHelper& helper);
    // Queues a packet that has a handler; true when it also brings the bot's next look (ClockFinds::LeftOutReason)
    bool AddPacket(WorldPacket const& packet);

private:
    std::map<uint16, std::string> handlers;  // filled by the constructor, read only afterwards
    // AddPacket pushes on the sender's thread (any map's or chunk's, the world thread), Handle drains on the bot's
    // own update: queueLock (a leaf) guards queue, and no packet is handled while it is held
    std::mutex queueLock;
    std::stack<WorldPacket> queue;
};

class ChatCommandHolder
{
public:
    ChatCommandHolder(std::string const command, ObjectGuid owner, PlayerbotSecurityLevel requiredLevel,
                      uint32 type = CHAT_MSG_WHISPER, time_t time = 0)
        : command(command), owner(owner), requiredLevel(requiredLevel), type(type), time(time)
    {
    }
    ChatCommandHolder(ChatCommandHolder const& other)
        : command(other.command),
          owner(other.owner),
          requiredLevel(other.requiredLevel),
          type(other.type),
          time(other.time)
    {
    }

    std::string const& GetCommand() { return command; }
    ObjectGuid GetOwnerGuid() { return owner; }
    PlayerbotSecurityLevel GetRequiredLevel() { return requiredLevel; }
    uint32& GetType() { return type; }
    time_t& GetTime() { return time; }

private:
    std::string const command;
    ObjectGuid owner;
    PlayerbotSecurityLevel requiredLevel;  // what the sender needed when the command was accepted
    uint32 type;
    time_t time;
};

// Verdicts of the skill multiplier (SkillStrategy) per notice category, counted since the skill was last set. Only the
// GM command .playerbots skill <bot> shows them.
struct SkillNoticeCounters
{
    static constexpr size_t Categories = 6;
    std::array<uint32, Categories> blocked{};
    std::array<uint32, Categories> allowed{};
};

// The work mask's bits (CS5 design 6.3): a subsystem sets its bit while it has work for the bot, and UpdateAI runs
// that pre-gate step only while the bit is set (two loads; a step that runs re-tests its bit on a fresh load)
namespace BotWork
{
enum : uint32
{
    Order = 1u << 0,        // a test's order waits (TravelOrders, under its lock; also on the world thread)
    Constraints = 1u << 1,  // a test's state constraints are kept (TestConstraints::STATES; ApplyConstraints)
    Visit = 1u << 2,        // a bank, mail or craft visit runs (its start; UpdateAI clears it when none runs)
    TimingRow = 1u << 3,    // the bot is in a timed fight (BotTactics::RefreshNaturalTiming)
    PreGateStep = 1u << 4,  // a fake cast or a turn steps before the gates (BotTactics::StepNaturalPreGate clears it)
    Aboard = 1u << 5,       // a test's aboard placement waits (BotTravel::BeginAboard; its PreGate decides it)
    Dismount = 1u << 6,     // a server dismount waits for the bot's own (SMSG_DISMOUNT; BotTravel::PreGate)
    Loot = 1u << 7,         // a loot interaction runs (LootObjectStack)
    MountTrace = 1u << 8,   // a traced mount waits for its state (BotTravel::TraceTravelMount, ForgetMountTrace)
    ItemOrder = 1u << 9,    // a test's item use order waits (ItemUse::PostOrder, under its lock; TakeOrders)
    ItemTimed = 1u << 10,   // a timed item use waits for its end (ItemUse::Use; ItemUse::Update ends it)
    ItemUsable = 1u << 11,  // a test's usable print waits (playerbots item usable; ItemUse::TakeUsablePrints)
    Steer = 1u << 12,       // the steering layer has entries, or a test post waits for it (Steering::Update)
    Hidden = 1u << 13,      // an enemy that can hide is near, or was (HiddenMemory::Update clears it)
    TestCast = 1u << 14,    // a test's casts and hits wait or run (TestCaster::Update)
    Sight = 1u << 15,       // things the bot may want are in view, or notes of them wait (WantedThings::Update)
    Last = Sight,           // the highest bit: WorkTally.cpp names each up to it
};
}  // namespace BotWork

enum class TargetValueExclusionType : uint8;

class PlayerbotAI : public PlayerbotAIBase
{
    // Consumes queued chat commands from FindReaction(); needs HandleCommands().
    friend class ReactionEngine;

public:
    PlayerbotAI();
    PlayerbotAI(Player* bot);
    virtual ~PlayerbotAI();

    void UpdateAI(uint32 elapsed, bool minimal = false) override;
    void UpdateAIInternal(uint32 elapsed, bool minimal = false) override;
    bool UpdateAIReaction(uint32 elapsed, bool minimal, bool canControlSelf);
    Engine* GetCurrentEngine() const { return currentEngine; }
    Engine const* GetEngine(BotState type) const { return engines[type]; }
    void SetActionDuration(Action const* action);
    using PlayerbotAIBase::SetActionDuration;

    std::string const HandleRemoteCommand(std::string const command);
    void HandleCommand(uint32 type, std::string const text, Player* fromPlayer);
    void QueueChatResponse(const ChatQueuedReply reply);
    void HandleBotOutgoingPacket(WorldPacket const& packet);
    // A knockback's vertical speed, lowered to end under the first ceiling above the bot (PlayerbotAIKnockback.cpp)
    float SpeedUnderCeiling(float verticalSpeed) const;
    void HandleMasterIncomingPacket(WorldPacket const& packet);
    void HandleMasterOutgoingPacket(WorldPacket const& packet);
    void HandleTeleportAck();
    void ChangeEngine(BotState type);
    void ChangeEngineOnCombat();
    void ChangeEngineOnNonCombat();
    void DoNextAction(bool minimal = false);
    virtual bool DoSpecificAction(std::string const name, Event event = Event(), bool silent = false,
                                  std::string const qualifier = "");
    void ChangeStrategy(std::string const name, BotState type);
    void ClearStrategies(BotState type);
    void SelectiveResetStrategies(BotState type);
    std::vector<std::string> GetStrategies(BotState type);
    Strategy* GetStrategy(std::string const name, BotState type);
    void ApplyInstanceStrategies(uint32 mapId, bool tellMaster = false);
    bool IsInNonRaidDungeon() const;
    // Adds the units that the combat strategies keep out of the target picks
    void AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type);
    // Copies what the bot knows of the encounters (EncounterBook) when it is in another instance than at the last copy:
    // a clear counts from the next entry on
    void TakeEncounterKnowledge();
    EncounterBookRules::View const& GetEncounterKnowledge() const;
    // What the bot plays with of the strategy of the instance `mapId`
    EncounterGate::Gate EncounterGateOf(Strategy const& strategy, uint32 mapId) const;
    void EvaluateHealerDpsStrategy();
    bool ContainsStrategy(StrategyType type);
    bool HasStrategy(std::string const name, BotState type);
    BotState GetState() { return currentState; };
    void ResetStrategies(bool load = false);
    void ReInitCurrentEngine();
    void Reset(bool full = false, bool farTeleport = false);
    // Queues the bot's leave (a leader's group passes on) and writes its `GroupLeave` row with the cause (a short
    // word, a string literal): every leave of a bot has a cause (groups and guilds WS10). A self bot or a bot in no
    // group: nothing, no row
    void LeaveOrDisbandGroup(char const* cause);
    // mod-ale's Lua binding (an upstream module we do not edit) calls this; module code passes its cause
    void LeaveOrDisbandGroup() { LeaveOrDisbandGroup("lua"); }
    static bool IsTank(Player* player, bool bySpec = false);
    static bool IsHeal(Player* player, bool bySpec = false);
    static bool IsDps(Player* player, bool bySpec = false);
    static bool IsRanged(Player* player, bool bySpec = false);
    static bool IsMelee(Player* player, bool bySpec = false);
    static bool IsCaster(Player* player, bool bySpec = false);
    static bool IsRangedDps(Player* player, bool bySpec = false);
    static bool IsCombo(Player* player);
    // The role questions below count the group members within the reach of the player they ask about (C11, map chunks
    // MD4c); in an instance that is every member on its map.
    // The member flagged Main Tank, at any distance, else the first living tank within reach
    static ObjectGuid GetMainTankGuid(Player* player);
    // mod-ale's Lua binding (an upstream module we do not edit) calls this; module code passes the player
    static ObjectGuid GetMainTankGuid(Group* group);
    static bool IsMainTank(Player* player);
    static bool IsExplicitMainTank(Player* player);
    static bool IsBotMainTank(Player* player);
    static uint32 GetGroupTankNum(Player* player);
    static bool IsAssistTank(Player* player);
    static bool IsAssistTankOfIndex(Player* player, uint8 index, bool indexLivingOnly = false);
    static bool IsAssistHealOfIndex(Player* player, uint8 index, bool indexLivingOnly = false);
    static bool IsAssistRangedDpsOfIndex(Player* player, uint8 index, bool indexLivingOnly = false);
    bool HasAggro(Unit* unit);
    bool IsMovementImpaired(Unit* unit);
    static int32 GetAssistTankIndex(Player* player);
    int32 GetGroupSlotIndex(Player* player);
    int32 GetRangedIndex(Player* player);
    int32 GetClassIndex(Player* player, uint8 cls);
    int32 GetRangedDpsIndex(Player* player);
    int32 GetMeleeIndex(Player* player);

    Creature* GetCreature(ObjectGuid guid);
    Unit* GetUnit(ObjectGuid guid);
    Player* GetPlayer(ObjectGuid guid);
    static Unit* GetUnit(CreatureData const* creatureData);
    GameObject* GetGameObject(ObjectGuid guid);
    // static GameObject* GetGameObject(GameObjectData const* gameObjectData);
    WorldObject* GetWorldObject(ObjectGuid guid);
    std::vector<Player*> GetAllPlayersInGroup();
    std::vector<Player*> GetRealPlayersInGroup();
    AreaTableEntry const* GetCurrentArea();
    AreaTableEntry const* GetCurrentZone();
    static std::string GetLocalizedAreaName(AreaTableEntry const* entry);
    static std::string GetLocalizedCreatureName(uint32 entry);
    static std::string GetLocalizedGameObjectName(uint32 entry);
    static constexpr size_t MAX_CHAT_MESSAGE_BYTES = 255;
    bool TellMaster(std::ostringstream& stream, PlayerbotSecurityLevel securityLevel = PLAYERBOT_SECURITY_ALLOW_ALL);
    bool TellMaster(std::string const text, PlayerbotSecurityLevel securityLevel = PLAYERBOT_SECURITY_ALLOW_ALL);
    bool TellMasterNoFacing(std::ostringstream& stream,
                            PlayerbotSecurityLevel securityLevel = PLAYERBOT_SECURITY_ALLOW_ALL);
    bool TellMasterNoFacing(std::string const text,
                            PlayerbotSecurityLevel securityLevel = PLAYERBOT_SECURITY_ALLOW_ALL);
    bool TellError(std::string const text, PlayerbotSecurityLevel securityLevel = PLAYERBOT_SECURITY_ALLOW_ALL);
    bool SayToGuild(std::string const& msg);
    bool SayToWorld(std::string const& msg);
    bool SayToChannel(std::string const& msg, ChatChannelId const& chanId);
    bool SayToParty(std::string const& msg);
    bool SayToRaid(std::string const& msg);
    bool Yell(std::string const& msg);
    bool Say(std::string const& msg);
    bool Whisper(std::string const& msg, std::string const& receiverName);

    void SpellInterrupted(uint32 spellid);
    int32 CalculateGlobalCooldown(uint32 spellid);
    void RequestSpellInterrupt();
    void RemoveAura(std::string const name);
    void RemoveShapeshift();
    void WaitForSpellCast(Spell* spell);
    bool PlaySound(uint32 emote);
    bool PlayEmote(uint32 emote);
    void Ping(float x, float y);
    Item* FindAmmo() const;
    Item* FindOpenableItem() const;
    Item* FindOpenJunkItem() const;
    Item* FindLockedItem() const;
    // mod-ale's Lua API binds these (PlayerBotAIMethods.h): a stone or an oil is the buff strategy's coating pick for
    // the weapon's hand, a use goes through the item use path (caller script); item-use WI19
    Item* FindPoison() const;
    Item* FindBandage() const;
    Item* FindConsumable(uint32 itemId) const;
    Item* FindStoneFor(Item* weapon);
    Item* FindOilFor(Item* weapon);
    void ImbueItem(Item* item, Unit* target = nullptr);
    void EnchantItemT(uint32 spellid, uint8 slot);
    int32 GetNearGroupMemberCount(float dis = sPlayerbotAIConfig.SightDistance);

    virtual bool CanCastSpell(std::string const name, Unit* target, Item* itemTarget = nullptr);
    virtual bool CastSpell(std::string const name, Unit* target, Item* itemTarget = nullptr);
    virtual bool HasSpell(std::string const spellName) const;
    virtual bool HasAura(std::string const& spellName, Unit* player, bool maxStack = false, bool checkIsOwner = false,
                         int maxAmount = -1, bool checkDuration = false);
    virtual bool HasAnyAuraOf(Unit* player, ...);

    virtual bool IsInterruptableSpellCasting(Unit* player, std::string const spell);
    virtual bool HasAuraToDispel(Unit* player, uint32 dispelType);
    bool CanCastSpell(uint32 spellid, Unit* target, bool checkHasSpell = true, Item* itemTarget = nullptr,
                      Item* castItem = nullptr);
    bool CanCastSpell(uint32 spellid, GameObject* goTarget, bool checkHasSpell = true, Item* castItem = nullptr);
    bool CanCastSpell(uint32 spellid, float x, float y, float z, bool checkHasSpell = true, Item* itemTarget = nullptr);

    Aura* GetAura(std::string const& spellName, Unit* unit, bool checkIsOwner = false, bool checkDuration = false,
                  int checkStack = -1);
    bool CastSpell(uint32 spellId, Unit* target, Item* itemTarget = nullptr);
    // The core's SpellCastResult when the last CastSpell(spellId, target) failed in Spell::prepare(), else -1 (upkeep
    // WU11b fix 7: why a flying mount the cast check allowed was not cast); read right after the call
    int32 LastPrepareResult() const { return lastPrepareResult; }
    // The fight tally and trace (Engine::DoNextAction): an action that casts nothing leaves no stale result
    void ClearPrepareResult() { lastPrepareResult = -1; }
    bool CastSpell(uint32 spellId, float x, float y, float z, Item* itemTarget = nullptr);
    bool canDispel(SpellInfo const* spellInfo, uint32 dispelType);

    bool CanCastVehicleSpell(uint32 spellid, Unit* target);
    bool CastVehicleSpell(uint32 spellId, Unit* target);
    bool CastVehicleSpell(uint32 spellId, float x, float y, float z);
    bool IsInVehicle(bool canControl = false, bool canCast = false, bool canAttack = false, bool canTurn = false,
                     bool fixed = false);

    uint32 GetEquipGearScore(Player* player);
    // uint32 GetEquipGearScore(Player* player, bool withBags, bool withBank);
    static uint32 GetMixedGearScore(Player* player, bool withBags, bool withBank, uint32 topN = 0);
    bool HasSkill(SkillType skill);
    bool IsAllowedCommand(std::string const text);
    float GetRange(std::string const type);

    Player* GetBot() { return bot; }
    Player* GetMaster() { return master; }
    Player* FindNewMaster();

    // Get the group leader or the master of the bot.
    // Checks if the bot is summoned an altbot of a player
    bool IsAltBot();
    bool HasGameClientMaster();
    // The bot-kind facts (BotKind.h, BotKindRules.h): a random bot of a living world, and one nobody at a game
    // client leads. RefreshKind reads B again; it runs after the AI is attached and in SetMaster.
    bool IsPersistentBot() const;
    bool KeepsPossessions();
    void RefreshKind();
    Player* GetGroupLeader();
    uint32 GetFixedBotNumber(uint32 maxNum = 100);
    GrouperType GetGrouperType();
    // Only because mod-ale (upstream) binds it: there is no guilder type, every bot reads 0
    uint8 GetGuilderType() const { return 0; }
    bool HasPlayerNearby(WorldPosition* pos, float range = sPlayerbotAIConfig.ReactDistance);
    bool HasPlayerNearby(float range = sPlayerbotAIConfig.ReactDistance);
    bool AllowActive(ActivityType activityType);
    bool AllowActivity(ActivityType activityType = ALL_ACTIVITY, bool checkNow = false);
    // mod-ale Lua binding: kept so upstream's module still builds; under always-active the answers are exact
    bool IsActivityAllowedCached() const { return true; }
    uint32 AutoScaleActivity(uint32 mod) { return mod; }
    // LFG state of the bot and of its group, cached because LFGMgr's getters insert on read and must not run on a map
    // thread. RefreshLfgState runs on the world thread only (PlayerbotsMgr::RefreshLfgStates, about once a second).
    void RefreshLfgState();
    lfg::LfgState GetCachedLfgState() const { return lfgBotState; }
    // Called after queueing CMSG_LFG_JOIN, so the bot does not join again before the next refresh reads the real state
    void MarkLfgJoinQueued() { lfgBotState = lfg::LFG_STATE_QUEUED; }

    // Check if player is safe to use.
    bool IsSafe(Player* player);
    bool IsSafe(WorldObject* obj);
    ChatChannelSource GetChatChannelSource(Player* bot, uint32 type, std::string channelName);

    bool StarterLevelDistanceCheck(Player* player, WorldLocation const& loc, bool fromStartUp = false);

    bool HasCheat(BotCheatMask mask)
    {
        return ((uint32)mask & (uint32)cheatMask) != 0 || ((uint32)mask & (uint32)sPlayerbotAIConfig.BotCheatMask) != 0;
    }
    BotCheatMask GetCheat() { return cheatMask; }
    void SetCheat(BotCheatMask mask) { cheatMask = mask; }

    void SetMaster(Player* newMaster)
    {
        master = newMaster;
        RefreshKind();
    }
    AiObjectContext* GetAiObjectContext() { return aiObjectContext; }
    ChatHelper* GetChatHelper() { return &chatHelper; }
    bool IsOpposing(Player* player);
    static bool IsOpposing(uint8 race1, uint8 race2);
    PlayerbotSecurity* GetSecurity() { return &security; }

    Position GetJumpDestination() { return jumpDestination; }
    void SetJumpDestination(Position pos) { jumpDestination = pos; }
    void ResetJumpDestination() { jumpDestination = Position(); }

    bool CanMove();
    bool IsInRealGuild();
    static std::vector<std::string> dispel_whitelist;
    bool EqualLowercaseName(std::string s1, std::string s2);
    InventoryResult CanEquipItem(uint8 slot, uint16& dest, Item* pItem, bool swap, bool not_loading = true) const;
    uint8 FindEquipSlot(ItemTemplate const* proto, uint32 slot, bool swap) const;
    std::vector<Item*> GetInventoryAndEquippedItems();
    std::vector<Item*> GetInventoryItems();
    uint32 GetInventoryItemsCountWithId(uint32 itemId);

    /**
     * Consolidate all stackable items in the bot's bags: merge partial stacks of the same
     * entry into the fullest stacks until at most one partial stack remains per entry
     * (the client's "Consolidate" button; WotLK has no server-side equivalent). Uses the
     * core's SwapItem merge path, so no quest/progress hooks fire for moved stacks.
     */
    void ConsolidateItems();
    bool HasItemInInventory(uint32 itemId);
    std::vector<std::pair<Quest const*, uint32>> GetCurrentQuestsRequiringItemId(uint32 itemId);
    uint32 GetReactDelay();
    uint32 ComputeReactDelay();
    // Hidden PvP skill 1-99 (BotProfileMgr), set at login; 0 until then. Only GM commands and
    // the PvP harness records may show it.
    uint8 GetPvpSkill() const { return pvpSkill; }
    // firstRoll (G6b, DT.14): the skill the fixed attributes read; 0 = the skill itself (no growth)
    void SetPvpSkill(uint8 skill, uint8 firstRoll = 0);
    // The first roll SetPvpSkill was given (the skill when it had none), 0 before the first call
    uint8 GetPvpSkillFirstRoll() const { return pvpSkillFirstRoll; }
    // The bot's hidden skill and what it derives (BotSkill.h)
    BotSkill& GetBotSkill() { return *botSkill; }
    BotSkill const& GetBotSkill() const { return *botSkill; }
    // The bot's tactics (BotTactics.h): natural timing, opponent memory and tactic states
    BotTactics& GetTactics() { return *tactics; }
    BotTactics const& GetTactics() const { return *tactics; }
    // The bot's travel block (BotTravel.h): passenger check, aboard placement, loot interaction, travel trace
    BotTravel& GetTravel() { return *botTravel; }
    BotTravel const& GetTravel() const { return *botTravel; }
    void SetArenaOnlyState(ArenaOnlyState state) { arenaOnlyState = state; }
    // The bot's last map update diff (ms): the natural reaction's server ticks are half of it
    uint32 GetLastUpdateDiff() const { return lastUpdateDiff; }
    // PvP fight: battleground, arena, duel or PvP combat. Everything else counts as PvE for the skill knobs.
    bool IsPvpFight() const;
    // The same test for any player (situation budgets classify the real players with it). World thread or the
    // player's own map thread.
    static bool IsPlayerInPvpFight(Player* player);
    SkillNoticeCounters& GetSkillNoticeCounters() { return skillNoticeCounters; }
    // The reaction engine, for the world log's case hold line (null before the engines are made)
    ReactionEngine const* GetReactionEngine() const { return reactionEngine; }
    // PvP test harness (PvpTestCounters.h): while a match runs, the actions of the notice categories that executed
    // (cast successfully), crowd control by DR group (casts, receipts, trinket and racial breaks) and the tactics'
    // named counters. Turning counting on makes the block at the first time and zeroes it; outside a match each count
    // costs one flag test. The block stays until logout; a bot that never counted reads an empty one.
    void SetPvpTestCounting(bool on);
    bool IsPvpTestCounting() const { return pvpTestCounting; }
    // VT6, while counting only: a death of the bot (spiritForm: it goes into Spirit of Redemption), and its health and
    // mana at the arena's end
    void AddPvpTestDeath(bool spiritForm = false);
    // A death the core has counted (`deaths`, the score's) and no death hook has told yet is noted now
    void AddPvpTestMissedDeath(uint32 deaths);
    void ReadPvpTestEndState();
    PvpTestCounterBlock const& GetPvpTestCounters() const;
    // The block to write into while the match counts, else null (Occasion)
    PvpTestCounterBlock* GetPvpTestCountingBlock() { return pvpTestCounting ? pvpTestCounters.get() : nullptr; }
    void CountPvpTestReceivedCc(uint32 drGroup);
    void CountPvpTestCast(uint32 spellId, uint32 drGroup, bool atImmune);
    void CountPvpTestOwnBreak()
    {
        if (pvpTestCounting)
            AddPvpTestOwnBreak();
    }
    // G5a: the bot dispelled a partner's CC that had been on it ageMs
    void CountPvpTestPartnerDispel(uint32 ageMs)
    {
        if (pvpTestCounting)
            AddPvpTestPartnerDispel(ageMs);
    }
    void CountTactic(TacticCounter counter, uint32 amount = 1)
    {
        if (pvpTestCounting)
            AddPvpTestTactic(counter, amount);
    }
    // Tactics (Tactics.h): one bit per TacticId, empty at login. The test constraint row `tactics` sets it to its
    // order's set and empties it when cleared (CF.335; the PvP harness posts the row per side for a match). Written
    // on the bot's map thread, read by its update and the world thread's commands: atomic.
    uint32 GetTacticMask() const { return tacticMask.load(std::memory_order_relaxed); }
    void SetTacticMask(uint32 mask);
    // The context probed at the start of the bot's last update (Pve before the first)
    TacticContext GetTacticContext() const
    {
        return static_cast<TacticContext>(tacticContext.load(std::memory_order_relaxed));
    }
    static TacticContext ProbeTacticContext(Player* player);
    // The current context is in the tactic's base scope (CF.338), or the tactic is in the bot's mask and its default
    // scope holds the context (CF.335): one atomic read, no config. No master exemption (DT.2).
    bool TacticEnabledHere(TacticId id) const
    {
        return TacticOnHere(TacticBaseScope(id), GetTacticMask(), id, TacticDefaultScope(id), GetTacticContext());
    }
    // Playerbots.Skill.ExemptRealMasterBots 1 and a game-client master: the skill knobs and the tactic gate leave the
    // bot at full ability. Asks the master (not free) only while the option is on: call it after the cheap exits.
    bool IsSkillExempt();
    // The scheduler (BotEvents.h): events that happened to the bot (any thread; its next update takes them), and the
    // action the engine ran in this pass
    void Notify(uint32 kinds) { events.fetch_or(kinds, std::memory_order_relaxed); }
    void NoteExecuted(Action* action) { chainRan = action; }
    // After the kill of `killed` with no enemy left: the bot's next check waits BotEvents::KILL_HOLD_MS (QT39)
    void HoldAfterKill(ObjectGuid killed);
    // The units the engine rule dropped while their marks last (EngineRules::DropMarks, CF9d): CombatTarget's refusal
    EngineRules::DropMarks const& EngineDropMarks() const { return engineDropMarks; }
    // The bot chose a creature and its fight did not begin (EngineRules::ChosenNotBegun, AX.4), until combat begins; of
    // this unit
    bool ChosenNotBegun() const;
    bool ChosenNotBegun(ObjectGuid unit) const { return chosenNotBegun == unit && ChosenNotBegun(); }
    // The watch's idle line (BotWatch): the wait to the next check, the part of it an action asked for, the action
    // the engine ran last and when, and what brought the last check (its events for an event's)
    uint32 CheckDelayMs() const { return nextAICheckDelay; }
    uint32 HoldDelayMs() const { return holdDelay; }
    // For a rule whose next moment only it knows: the bot looks again this soon, once. Said anew in each check
    void LookAgainIn(uint32 ms) { lookAgainMs = std::min(lookAgainMs, ms); }
    // Logic cost LI27h: a wait outside a fight names its end (KnownTimes.h): the bot looks then, whatever looks before
    void LookAt(BotEvents::Due due, uint32 inMs) { knownTimes.Name(due, getMSTime(), inMs); }
    // Whether a time of this kind was named and lies ahead
    bool TimeAhead(BotEvents::Due due) const { return knownTimes.Ahead(due, getMSTime()); }
    // Logic cost LI27k: what the bot waits for hangs on its own walk (BotEvents::WAY_LOOK_MS); nothing while it stands
    void LookOnWay(BotEvents::Due due, uint32 inMs = BotEvents::WAY_LOOK_MS);
    // Whether a wait of `ms` since `sinceMs` goes on; it names its end
    bool Waits(uint32 sinceMs, uint32 ms, BotEvents::Due due)
    {
        uint32 const left = BotEvents::WaitLeftMs(sinceMs, ms, getMSTime());
        if (left)
            LookAt(due, left);
        return left != 0;
    }
    // Logic cost LI27j: this check ran an action that did something
    void NoteActed() { acted = true; }
    Action* LastRan() const { return chainLast; }
    uint32 LastRanMs() const { return chainLastMs; }
    BotEvents::Cause LastCause() const { return lastCause; }
    // The next check, of both engines, no later than the earliest due time of what the bot has seen; after the delay
    // was set
    void WakeForDue();
    // The pace (Pace.h) runs: the bot's combat engine is on and it is not at full ability
    bool PaceRuns() const;
    // What is left of the bot's global cooldown or its own cast, the longer one
    uint32 BusyMs();
    uint32 LastWokenBy() const { return lastWokenBy; }
    // The one door a fighting bot turns by (VP24), to an object, a point or a direction: true when a cast that needs
    // the goal may go now. site: the caller, for the trace line
    bool Face(TurnGoal const& goal, TurnSnapSite site);
    // Debug snapshot for .playerbots tactics show (world thread): the strategy lists, taken at the bot's next
    // update after a request
    void RequestStrategySnapshot() { strategySnapshotRequested.store(true, std::memory_order_relaxed); }
    bool GetStrategySnapshot(std::string& text, uint32& takenMs) const;
    // The combat engine's build count (Engine::GetBuildCount); a spec table row re-resolves its strategy when it moves
    uint32 GetCombatEngineBuild() const;
    // The combat engine's queue holds an action pushed again after its prerequisites (spec table Form rows wait)
    bool CombatAgainQueued() const;
    // Debug snapshot for .playerbots combat table (world thread): the bot's table rows and their standing state,
    // taken at the bot's next update after a request
    void RequestCombatTableSnapshot() { combatTableSnapshotRequested.store(true, std::memory_order_relaxed); }
    bool GetCombatTableSnapshot(std::string& text, uint32& takenMs) const;
    // Around Action::Execute: Begin returns the category (0 = not counted) and the current target for a target switch,
    // End counts the action once it has executed (a target switch only when the current target changed)
    uint8 BeginExecutedCount(Action* action, ObjectGuid& previousTarget);
    void EndExecutedCount(uint8 category, ObjectGuid previousTarget);
    // What the counting cost since the start of the process, all bots: the actions that went through
    // BeginExecutedCount (a multiple of 8 per thread) and the summed time of the sampled lookups
    struct CountingStats
    {
        uint64 Calls = 0;
        uint64 Samples = 0;
        uint64 SampledNs = 0;
    };
    static CountingStats GetCountingStats();

    std::vector<Quest const*> GetAllCurrentQuests();
    std::vector<Quest const*> GetCurrentIncompleteQuests();
    std::set<uint32> GetAllCurrentQuestIds();
    std::set<uint32> GetCurrentIncompleteQuestIds();
    void PetFollow();
    void StopPetAttack();
    bool HasPendingDismount() const { return (work.load(std::memory_order_relaxed) & BotWork::Dismount) != 0; }
    // The work mask (BotWork): AddWork from any thread; EndWork returns the word before the clear (a one-shot bit's
    // test); GetWork is the update's acquire load
    void AddWork(uint32 bits) { work.fetch_or(bits, std::memory_order_release); }
    uint32 EndWork(uint32 bits) { return work.fetch_and(~bits, std::memory_order_acq_rel); }
    void SetWork(uint32 bits, bool on)
    {
        if (on)
            AddWork(bits);
        else
            EndWork(bits);
    }
    uint32 GetWork() const { return work.load(std::memory_order_acquire); }
    static float GetItemScoreMultiplier(ItemQualities quality);
    static bool IsHealingSpell(uint32 spellFamilyName, flag96 spellFamilyFlags);
    static SpellFamilyNames Class2SpellFamilyName(uint8 cls);
    // The feature state, and references to its parts; a file that uses a part includes that part's header
    std::unique_ptr<BotRpgState> const rpgState;
    NewRpgInfo& rpgInfo;
    // The planner's view of the bot (PlannerBotState.h); a reset starts it fresh
    Planner::BotState& planner;
    // Mail and bank knowledge and visits (BankMailState.h); a status change keeps it, so a visit survives it; a far
    // teleport or PlayerbotAI::Reset(true) keeps the knowledge and ends the visit (BankMail::AfterReset)
    BankMail::BotBankMail& bankMail;
    // The weapons a fishing pole replaced, until they are back in hand (FishGearState.h)
    FishGear::Held& fishGear;
    // A test's constraints (a TestConstraints::Set, `playerbots route constraint`); a reset keeps them; not saved
    TestConstraints::Set testConstraints{0};
    // The settings the row `tactics` gave the bot (Tune.h, read by Tune::Value only); null without them; not saved
    std::shared_ptr<Tune::TuneSet const> testTune;
    // What the row `tactics` leaves out for the bot (Without.h); null without it; not saved
    std::shared_ptr<Without::Set const> testWithout;
    // Whether the spell is of a kind a test leaves out (the cast gate of CanCastSpell and CastSpell)
    bool LeftOutSpell(uint32 spellId) const;
    // A stealthed rogue: what would end its stealth waits while an opener can still land. Against a creature only a
    // melee strike waits (RogueOpeningRules.h)
    bool OpenerFirst(uint32 spellId);
    // A test's crew (`playerbots route crew`, TestConstraints::ReadsOffer): the console writes it on the world thread,
    // the bot's map thread and assembly read it; 0 outside a case; a reset keeps it; not saved
    std::atomic<uint32> testCrew{0};
    // The open fight's tally (CombatTallyState.h; the core's combat edges open and close it, the combat engine's ticks
    // fill it); numbers only
    CombatTally::Fight& fightTally;
    // Why CanCastSpell(spell id, unit) last said no; the combat engine clears it before a candidate's tests
    CombatTally::CastRefusal& castRefusal;
    // The lowest unmet power gate of the engine's tick (a table row's power term, the base's power triggers)
    CombatTally::PowerGate& powerGate;
    // casttrace: the combat record's per-bot block (CombatRecord.h), made at the first traced tick
    std::shared_ptr<CombatRecord::State> combatRecord;
    // casttrace: the known abilities were written (CombatTrace::Known); clearing the constraint clears it
    bool combatKnownTraced = false;
    // The RPG actions' memos (RpgMemos.h): the inn checks, the move-far progress, the ghost's and the quest
    // giver's; a reset starts them fresh
    RpgMemos& rpgMemos;
    // What the bot saw of the outdoor PvP areas and when it left them (ObjectiveMemory.h); a reset keeps it; not saved
    Objectives::Memory& objectiveMemory;
    NewRpgStatistic rpgStatistic;
    std::unique_ptr<WorldLog::BotLog> worldLog;  // the world log's state (WorldLogBotState.h), lazily
    // World PvP's enthusiasm and the bot's killers (FightEnthusiasm.h), lazily; saved by PvpKeep.h
    std::unique_ptr<WorldPvp::BotEnthusiasm> enthusiasm;
    // Why the bot wants its PvP flag up and how far the way down is (PvpFlag.h), lazily; not saved
    std::unique_ptr<WorldPvp::FlagState> pvpFlag;
    // The flagged enemy players the bot keeps away from (PvpThreat.h), at the first one; not saved
    std::unique_ptr<WorldPvp::ThreatMemo> pvpThreats;
    // The place it may give up because of one (PvpPlace.h), at the first threat or fight it left; not saved
    std::unique_ptr<WorldPvp::PlaceMemo> pvpPlace;
    // The last search for one near the bot (WorldPvp::LookForThreats)
    std::uint32_t pvpLookMs{0};
    // The fight episode (in PvP combat or engaged) at the last update: its falling edge ends the flight's stand
    // (FleeRules::EpisodeFell, WorldPvp::NoteEpisode)
    bool pvpEpisode{false};
    // When the bot last held off an attacker at hand (open-world fights VW13), 0: never. Not in the enthusiasm: a bot
    // that is not persistent has none
    uint32 heldOffMs{0};
    // A flight holds back the visit of the zone it ends in (BotRecordMgr::OnZoneEnter, RecordRules::EntersZone); only
    // the bot's map thread touches it
    bool landingDue{false};
    // The item use path's timed use until its row (ItemUse.h), lazily; not saved
    std::unique_ptr<ItemUse::BotItems> botItems;
    // The usable list and the situation's cache (ItemUsable.h), lazily; not saved
    std::unique_ptr<ItemUse::BotUsable> botUsable;
    // Which enemy player the bot fights and since when (PlayerTargetPick.h), lazily in its first such fight; not saved
    std::unique_ptr<TargetPick::State> targetPick;
    // The picture of the units around the bot (Awareness.h), lazily on the first Awareness::Look; not saved
    std::unique_ptr<Awareness::Store> awareness;
    // The memory of hidden enemies (HiddenMemory.h), while an enemy that can hide is near; not saved
    std::unique_ptr<HiddenMemory::Store, HiddenMemory::Free> hidden;
    // The steering layer's list, clock and order (Steering.h), at its first entries; not saved
    std::unique_ptr<Steering::Store> steering;
    // The wanted things in the bot's view (WantedThings.h), from the start: the core's hooks write it on other threads
    std::unique_ptr<WantedThings::Store> const wanted;
    // The record of the bot's last movement order (BotMotion.h), at its first launch; not saved
    std::unique_ptr<BotMotion::Store> motion;
    // The number of the last movement order that was looked at (BotMotion::SeeUnrecorded)
    std::uint32_t seenOrder = 0;
    // The group's claims (GroupClaims.h, CF.125): the bot's presses that claim a cast or a unit, made at its first such
    // press; a reader never makes it; not saved
    std::unique_ptr<GroupClaims::Store> groupClaims;
    // What the bot saw of its enemies (EnemyPicture.h), made at the first note or question in a fight with
    // players; not saved
    std::unique_ptr<EnemyPicture::Store> enemyPicture;
    // How the bot reads its team's fight in an arena (TeamRead.h), made when first asked; not saved
    std::unique_ptr<TeamRead::Store> teamRead;
    uint32 teamWordsMs{0};  // when it last looked whether a person in its arena team needs a word (TeamWords.h)
    std::unordered_set<uint32> countedQuestCompletions;
    // Planner PQ9: when each quest of the log turned complete (getMSTime), until its QuestReady row takes it
    std::unordered_map<uint32, uint32> questCompleteMs;
    void RecordQuestAccepted(uint32 questId);
    void RecordQuestCompleted(uint32 questId);
    void RecordQuestRewarded(uint32 questId);
    void RecordQuestDropped(uint32 questId, QuestDropReason reason);
    void RecordQuestAbandoned(uint32 questId, QuestAbandonReason reason);
    time_t bgReleaseAttemptTime = 0;
    ForceRebuffState forceRebuff;

    // Schedules a callback to run once after <delayMs> milliseconds.
    void AddTimedEvent(std::function<void()> callback, uint32 delayMs);

private:
    // BotTactics steps the AI's own cadence in place: nextAICheckDelay, currentState
    friend class BotTactics;

    // The miss switch's pre-gate half (Playerbots.Test.MissLog): a step's old guard that passes while its bit is clear
    void LogPreGateMisses() const;

    static void _fillGearScoreData(Player* player, Item* item, std::vector<uint32>* gearScore, uint32& twoHandScore,
                                   bool mixed = false);
    bool IsTellAllowed(PlayerbotSecurityLevel securityLevel = PLAYERBOT_SECURITY_ALLOW_ALL);
    // UpdateAI's stages in their order; a bool stage returns true where the update ends in it
    struct UpdateFrame;                                                 // what they share (PlayerbotAI.cpp)
    bool TestWork(UpdateFrame const& frame);                            // a lab test's orders, item uses and walks
    void Observe(uint32 elapsed, UpdateFrame& frame);                   // the records: position, episode, tallies
    bool Gates(uint32 elapsed, bool minimal, UpdateFrame& frame);       // what holds the check back
    bool CastWait(UpdateFrame& frame);                                  // the bot's own cast or channel
    void Step(uint32 elapsed, bool minimal, UpdateFrame const& frame);  // the engine, the work chain, the sleep
    void UpdateAIGroupMaster();
    // The counts behind CountPvpTestOwnBreak, CountPvpTestPartnerDispel and CountTactic, once the flag is set
    // (PvpTestCounters.cpp)
    void AddPvpTestOwnBreak();
    void AddPvpTestPartnerDispel(uint32 ageMs);
    void AddPvpTestTactic(TacticCounter counter, uint32 amount);
    Item* FindItemInInventory(std::function<bool(ItemTemplate const*)> checkItem) const;
    void HandleCommands();
    void HandleCommand(uint32 type, std::string const& text, Player& fromPlayer, const uint32 lang = LANG_UNIVERSAL);
    inline bool IsValidUnit(Unit const* unit) const
    {
        return unit && unit->IsInWorld() && !unit->IsDuringRemoveFromWorld();
    }
    inline bool IsValidPlayer(Player const* player) const
    {
        return player && player->GetSession() && player->IsInWorld() && !player->IsDuringRemoveFromWorld() &&
               !player->IsBeingTeleported();
    }

protected:
    Player* bot;
    Player* master;
    std::atomic<bool> randomBot{false};  // B, a random bot (RefreshKind); written where master is, read anywhere
    uint32 accountId;
    AiObjectContext* aiObjectContext;
    Engine* currentEngine;
    Engine* engines[BOT_STATE_MAX];
    BotState currentState;
    ChatHelper chatHelper;
    std::list<ChatCommandHolder> chatCommands;
    // Any thread: the sender's. The command is queued and the bot looks at it at once, or at the command's own time
    void QueueCommand(ChatCommandHolder const& command);
    // The time to the first queued reply or command, 0 for one that is due; UINT32_MAX for none
    uint32 ChatDueMs();
    // Whether a chat line may get an answer (HandleChatPacket): no system line, no monster's, not the bot's own
    bool Hears(WorldPacket const& packet) const;
    // Chat the bot hears (SMSG_MESSAGECHAT while Playerbots.RandomBotTalk) arrives on the sender's thread: the hook
    // only queues it, and the bot's own update decides on it (HandleChatPacket) and sends the replies that are due.
    // chatLock (a leaf, never held while a packet, a reply or a command is handled) guards chatInbox, chatReplies and
    // chatCommands
    void HandleChatPacket(WorldPacket const& packet);
    std::mutex chatLock;
    std::vector<WorldPacket> chatInbox;
    std::list<ChatQueuedReply> chatReplies;
    PacketHandlingHelper botOutgoingPacketHandlers;
    PacketHandlingHelper masterIncomingPacketHandlers;
    PacketHandlingHelper masterOutgoingPacketHandlers;
    CompositeChatFilter chatFilter;
    PlayerbotSecurity security;
    std::map<std::string, time_t> whispers;
    std::pair<ChatMsg, time_t> currentChat;
    static std::set<std::string> const unsecuredCommands;
    // Written by RefreshLfgState (world thread, maps parked) and by MarkLfgJoinQueued (the bot's own update)
    lfg::LfgState lfgBotState = lfg::LFG_STATE_NONE;
    lfg::LfgState lfgGroupState = lfg::LFG_STATE_NONE;
    ReactionEngine* reactionEngine = nullptr;
    // TakeEncounterKnowledge's copy and the instance it was taken in; no view: nothing is known
    struct EncounterKnowledge
    {
        std::shared_ptr<EncounterBookRules::View const> View;
        uint32 Map = 0;
        uint32 Instance = 0;
        uint32 Difficulty = 0;
    } encounterKnowledge;
    bool inCombat = false;
    // The scheduler (BotEvents.h): the events noted since the last update, the last update's moving and casting
    // flags and victim (their edges are events), what will bring the next check and what brought the last one, the
    // action the engine ran in this pass and the one that ran last before it
    std::atomic<uint32> events{0};
    bool wasMoving = false;
    bool wasOutdoors = false;
    bool wasCasting = false;
    uint32 lastEngineMs = 0;  // the check the engine ran in last
    ObjectGuid lastVictim;
    BotEvents::VictimPlace victimPlace;
    // CF.336: the pet last seen out; a new one that came out passive is set to the default stance
    ObjectGuid petSeen;
    // The hold after a kill (HoldAfterKill) while it goes on, and when it began
    bool killHold = false;
    uint32 killHoldAtMs = 0;
    uint32 wokenBy = 0;
    uint32 lastWokenBy = 0;
    BotEvents::Cause sleepCause = BotEvents::Cause::Fallback;
    BotEvents::Cause lastCause = BotEvents::Cause::Fallback;
    // LI27a: whether the last check ended the order's wait at its due time; whether the travel pace timed the sleep
    // before it (GetReactDelay says which, SleepUntil keeps it)
    bool lastOrderDue = false;
    bool reactPaced = false;
    bool sleepPaced = false;
    bool lastPaced = false;
    // LI27j: whether this check did something (NoteActed, a packet, a command, a new status); then the next look
    // follows after the clock's delay, and whether the last look came that way
    bool acted = false;
    bool sleepFollows = false;
    bool lastFollows = false;
    // LI27k: whether this sleep is as long as a sleep gets (about 30 s), and whether the last one was; the habit's time
    // that ends this sleep, and the habit whose time alone brought the last look (Count: none)
    bool sleepNet = false;
    bool lastNet = false;
    BotEvents::HabitWait habitWait;
    BotEvents::Due lastHabit = BotEvents::Due::Count;
    Action* chainRan = nullptr;
    Action* chainLast = nullptr;
    uint32 chainLastMs = 0;
    // The update's events and edges, turned into the wake they ask for
    void TakeEvents(bool isCasting);
    // The bot's reaction time to a surprise (0 where a reaction model or a real player's pace times it)
    uint32 EventReactMs();
    // The engine rule (EngineRules.h, CF9e): its memory, the ask an event made due and when, the last ask, the victim
    // whose health it watches, that health and when it last fell (or the victim was picked)
    EngineRules::Memory& engineMemory;
    bool engineAskDue = false;
    uint32 engineAskAtMs = 0;
    uint32 engineAskedMs = 0;
    ObjectGuid engineVictim;
    uint32 engineVictimHealth = 0;
    uint32 engineVictimFallMs = 0;
    // Since when the bot could begin its chosen fight, and the last ask's unit whose fight did not begin (empty: none)
    uint32 engineReadyMs = 0;
    ObjectGuid chosenNotBegun;
    // The units step 6 dropped, each marked for EngineRules::DROP_MARK_MS from its drop; only time ends a mark (CF.76)
    EngineRules::DropMarks& engineDropMarks;
    // An event makes the ask due in inMs (an earlier due time stays)
    void DueEngineAsk(uint32 inMs);
    // The ask, when due or once a second in combat: the rule's facts, its step and what the step does
    void AskEngineRules();
    // The sleep after a check: to the first timer or the regular check (Sleep: the timers the bot's state gives)
    void Sleep();
    void SleepUntil(uint32 otherMs);
    uint32 NextTimerMs();
    // A fight, a battleground and a real player's bot keep the clock's short looks (LI27k)
    bool KeepsClock();
    // LI27h: the first time a bot outside a fight waits for; UINT32_MAX for none
    uint32 KnownMs();
    // The first time the bot named itself; the habits' first goes to habitNext, for SleepUntil
    uint32 NamedMs();
    BotEvents::KnownTimes knownTimes;
    BotEvents::HabitTime habitNext;
    bool planWasAsked = false;                                // at the last sleep (BotEvents::PlanWait::askedNew)
    uint32 trailWaitMs = std::numeric_limits<uint32>::max();  // since the way the bot came was last kept
    uint32 lookAgainMs = std::numeric_limits<uint32>::max();  // LookAgainIn, until the next sleep
    // The bot's last action left it busy: a wait, a cast, a global cooldown with its mash gap, out of combat a move
    bool TookTime();
    bool GcdRunning(uint32* leftMs = nullptr);
    // A check inside the mash gap (Pace.h) sleeps to the gap's end
    bool SleepsOutGap(uint32 nowMs);
    uint32 gcdSpell = 0;  // the last cast that began a global cooldown (BusyMs)
    void RunWorkChain(bool minimal);
    BotCheatMask cheatMask = BotCheatMask::none;
    Position jumpDestination = Position();
    bool spellInterruptRequested = false;
    uint8 pvpSkill = 0;
    uint8 pvpSkillFirstRoll = 0;
    ArenaOnlyState arenaOnlyState = ArenaOnlyState::Off;
    uint32 arenaOnlyLeftAt = 0;  // getMSTime() when the bot came back from a battleground, 0 once it queued again
    SkillNoticeCounters skillNoticeCounters;
    uint32 lastUpdateDiff = 0;
    bool pvpTestCounting = false;
    int32 lastPrepareResult = -1;  // LastPrepareResult
    // Made by SetPvpTestCounting(true), kept until logout
    std::unique_ptr<PvpTestCounterBlock> pvpTestCounters;
    std::atomic<uint32> tacticMask{0};
    std::atomic<uint8> tacticContext{static_cast<uint8>(TacticContext::Pve)};
    // Made by the constructors, never null (CS5 design 4.1)
    std::unique_ptr<BotSkill> botSkill;  // before tactics, which holds a reference
    std::unique_ptr<BotTactics> tactics;
    std::unique_ptr<BotTravel> botTravel;
    // The work mask (CS5 design 6.2; BotWork's bits)
    std::atomic<uint32> work{0};
    std::atomic<bool> strategySnapshotRequested{false};
    mutable std::mutex strategySnapshotLock;
    std::string strategySnapshot;
    uint32 strategySnapshotMs = 0;
    void TakeStrategySnapshot();
    std::atomic<bool> combatTableSnapshotRequested{false};
    mutable std::mutex combatTableSnapshotLock;
    std::string combatTableSnapshot;
    uint32 combatTableSnapshotMs = 0;
    void TakeCombatTableSnapshot();
};

#endif
