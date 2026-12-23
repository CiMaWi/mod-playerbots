/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RANDOMPLAYERBOTMGR_H
#define PLAYERBOTS_RANDOMPLAYERBOTMGR_H

#include "GameTime.h"
#include "ObjectGuid.h"
#include "PlayerbotCommandServer.h"
#include "PlayerbotMgr.h"
#include "QuestStatTypes.h"
#include "TravelMgr.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <mutex>
#include <set>
#include <unordered_set>

struct BattlegroundInfo
{
    std::vector<uint32> bgInstances;
    std::vector<uint32> ratedArenaInstances;
    std::vector<uint32> skirmishArenaInstances;
    uint32 bgInstanceCount = 0;
    uint32 ratedArenaInstanceCount = 0;
    uint32 skirmishArenaInstanceCount = 0;
    uint32 minLevel = 0;
    uint32 maxLevel = 0;
    uint32 activeRatedArenaQueue = 0;     // 0 = Inactive, 1 = Active
    uint32 activeSkirmishArenaQueue = 0;  // 0 = Inactive, 1 = Active
    uint32 activeBgQueue = 0;             // 0 = Inactive, 1 = Active

    // Bots (Arena)
    uint32 ratedArenaBotCount = 0;
    uint32 skirmishArenaBotCount = 0;

    // Bots (Battleground)
    uint32 bgHordeBotCount = 0;
    uint32 bgAllianceBotCount = 0;
    std::array<uint32, PVP_TEAMS_COUNT> BgHealers{};
    std::array<uint32, PVP_TEAMS_COUNT> BgOpenSinceMs{};  // since when a side has free spots, 0 when it is full

    // Players (Arena)
    uint32 ratedArenaPlayerCount = 0;
    uint32 skirmishArenaPlayerCount = 0;

    // Players (Battleground)
    uint32 bgHordePlayerCount = 0;
    uint32 bgAlliancePlayerCount = 0;

    std::vector<uint32> bgPlayerInstances;
    std::map<uint32, uint32> bgInstanceCapacity;
    std::map<uint32, std::array<uint32, 2>> bgInstanceBots;
    uint32 bgAutoJoinTarget = 0;

    uint32 BgMembers(TeamId team) const
    {
        return team == TEAM_ALLIANCE ? bgAllianceBotCount + bgAlliancePlayerCount
                                     : bgHordeBotCount + bgHordePlayerCount;
    }

    uint32 DemandedBgSlotsPerTeam(uint32 queueTeamSize, TeamId team) const
    {
        uint32 slots = activeBgQueue * queueTeamSize;
        uint32 botOnlyCounted = 0;
        for (auto const& [instanceId, capacity] : bgInstanceCapacity)
        {
            if (std::find(bgPlayerInstances.begin(), bgPlayerInstances.end(), instanceId) != bgPlayerInstances.end())
                slots += capacity;
            else if (botOnlyCounted < bgAutoJoinTarget)
            {
                slots += capacity;
                ++botOnlyCounted;
            }
            // a bot-only instance past the auto-join target only counts the bots it already has
            else if (auto bots = bgInstanceBots.find(instanceId); bots != bgInstanceBots.end())
                slots += bots->second[team];
        }
        return slots;
    }
};

class ChatHandler;
class PerfMonitorOperation;
class WorldLocation;

struct CachedEvent
{
    uint32 value = 0;
    uint32 lastChangeTime = 0;
    uint32 validIn = 0;
    std::string data;

    bool IsEmpty() const { return !lastChangeTime; }
};

struct BotEventCache
{
    bool loaded = false;
    std::unordered_map<std::string, CachedEvent> events;
};

// https://gist.github.com/bradley219/5373998

class botPIDImpl;
class botPID
{
public:
    // Kp -  proportional gain
    // Ki -  Integral gain
    // Kd -  derivative gain
    // dt -  loop interval time
    // max - maximum value of manipulated variable
    // min - minimum value of manipulated variable
    botPID(double dt, double max, double min, double Kp, double Ki, double Kd);
    void adjust(double Kp, double Ki, double Kd);
    void reset();

    double calculate(double setpoint, double pv);
    ~botPID();

private:
    botPIDImpl* pimpl;
};

class ChatHandler;

namespace LifecycleRules
{
enum class CreationStep : uint8_t;
enum class Origin : uint8_t;
}

class RandomPlayerbotMgr : public PlayerbotHolder
{
public:
    static RandomPlayerbotMgr& instance()
    {
        static RandomPlayerbotMgr instance;

        return instance;
    }

    void LogPlayerLocation();
    void UpdateAIInternal(uint32 elapsed, bool minimal = false) override;

    uint32 activeBots = 0;
    static bool HandlePlayerbotConsoleCommand(ChatHandler* handler, char const* args);
    bool IsRandomBot(Player* bot);
    bool IsRandomBot(ObjectGuid::LowType bot);
    // World thread. H4 (a retired bot): drops its event cache entry and its place in the online set
    void ForgetBot(uint32 bot);
    bool IsAddclassBot(Player* bot);
    bool IsAddclassBot(ObjectGuid::LowType bot);
    void Randomize(Player* bot);
    void Clear(Player* bot);
    void RandomizeFirst(Player* bot);
    // The marks of a new character by its origin (LifecycleRules::MarksMadeAtLevel, MarksAsPlayer), set at its save:
    // a resize's bot gets a full first randomize at its level, a stream bot or replacement starts as a player's
    // character (UpdateCreations)
    void MarkOrigin(uint32 bot, LifecycleRules::Origin origin);
    // World thread, a test's fixture: an online persistent bot is to be created as the level-1 stream's
    void MarkNewborn(Player* bot);
    void RandomizeMin(Player* bot);
    void IncreaseLevel(Player* bot);
    void ScheduleTeleport(uint32 bot, uint32 time = 0);
    void ScheduleChangeStrategy(uint32 bot, uint32 time = 0);
    void HandleCommand(uint32 type, std::string const text, Player* fromPlayer, std::string channelName = "");
    std::string const HandleRemoteCommand(std::string const request);
    void OnPlayerLogout(Player* player);
    void OnPlayerLogin(Player* player);
    void OnPlayerLoginError(uint32 bot);
    Player* GetRandomPlayer();
    std::vector<Player*> GetPlayers() { return players; };
    PlayerBotMap GetAllBots() { return playerBots; };
    void InitArenaTeams();
    void PrintStats();
    void PrintQuestTotals(NewRpgStatistic const& stats);
    NewRpgStatistic CollectQuestStats();
    void PrintQuestStats();
    void ExportQuestStatsToJson();
    double GetBuyMultiplier(Player* bot);
    double GetSellMultiplier(Player* bot);
    void AddTradeDiscount(Player* bot, Player* master, int32 value);
    void SetTradeDiscount(Player* bot, Player* master, uint32 value);
    uint32 GetTradeDiscount(Player* bot, Player* master);
    void Refresh(Player* bot);
    // Ladder moves: log a random bot out and keep it out of currentBots, or let it log in again (not over the cap;
    // overCap: a short login that is logged out again at once, e.g. a depart's unwear, also at the cap)
    void LadderLogout(uint32 bot);
    void LadderLogin(uint32 bot, bool overCap = false);
    void RandomTeleportForLevel(Player* bot);
    // The first placement of a bot the factory just made at its level (a persistent bot's only teleport)
    void PlaceNewBot(Player* bot);
    void RandomTeleportGrindForLevel(Player* bot);
    void RandomTeleportForRpg(Player* bot);
    uint32 GetMaxAllowedBotCount();
    bool ProcessBot(Player* player);
    // World thread, every world update: the creations still to be finished, a few bots at a time
    void UpdateCreations();
    void Revive(Player* player);
    // No randomize, refresh or teleport for a busy bot (WorldTravel::IsBusy); bot's map thread or the world thread
    bool IsBusy(Player* bot);
    // The sight rule: on a living world, a real player within Playerbots.WorldTravel.SightYards of the bot or of dest
    // sees a teleport, which is then skipped; always false elsewhere
    bool IsTeleportSeen(Player* bot, WorldPosition const& dest);
    // Playerbots.ArenaOnly.SpreadContinents, world thread: moves a waiting bot (not in a battleground or its queue,
    // alive, out of combat) to its home spot when it stands on another map; true when it teleported
    bool PlaceArenaOnlyHome(Player* bot);
    // The home continent (0 Eastern Kingdoms, 1 Kalimdor, 2 Outland, 3 Northrend) of a key: the bot's first arena
    // team id (both members share it), else its guid; the spot is one of three per continent and faction
    static uint32 ArenaOnlyHomeKey(Player* bot);
    static uint32 ArenaOnlyContinent(uint32 key) { return key % 4; }
    static WorldLocation ArenaOnlyHomeSpot(uint32 key, bool horde);
    // The rated arena queue opening one check sets (Playerbots.RandomBotAutoJoinRatedArenaQueueSlots, ...Uncapped)
    // and whether a bot captain may queue on it (BGJoinAction::shouldJoinBg)
    static uint32 RatedArenaQueueOpening(uint32 slots, uint32 count, uint32 running, bool uncapped);
    static bool RatedArenaCaptainMayQueue(uint32 queuedPlayers, uint32 bracketSize, uint32 opening, uint32 running,
                                          bool uncapped);
    // The arena bracket the rated queues open in: the level cap's (GP17; 14 at 80), or -1 when the arenas have none
    static int32 RatedArenaBracket(uint32 cap);
    // .playerbots arenaonly status | selftest
    static bool HandleArenaOnlyStatusCommand(ChatHandler* handler, char const* args);
    static bool HandleArenaOnlySelftestCommand(ChatHandler* handler, char const* args);
    // Playerbots.ArenaOnly.Enable, any thread: one idle cycle of a bot (back from a battleground -> next queue, ms)
    // and one rated join attempt of a captain (sent: the queue packet went out; else the team was not ready)
    static void NoteArenaOnlyIdle(uint32 ms);
    static void NoteArenaOnlyJoin(bool sent);
    // Any thread, a captain of a standing arena group: busyMember set = its join held back for a member still in a
    // battleground or queue (counted, the wait timed, the first 200 logged under ArenaOnly); null = the group queues
    static void NoteArenaGroupReady(Player* captain, Player* busyMember);
    // Playerbots.ArenaOnly.Enable, any thread: an arena join found no battlemaster loaded on the captain's map
    static void NoteArenaOnlyNoBattlemaster();
    // Playerbots.ArenaOnly.Enable, any thread: an invite accepted by BGStatusCheckAction without the status round trip
    static void NoteArenaOnlyInviteAccepted();
    // Playerbots.ArenaOnly.Enable, the bot's own thread: a random bot has its match strategies only while it stands on
    // its battleground's own map; with a battleground id but elsewhere (accepted, not ported) it still waits
    // (and in a forced open-world fight of PvpTest)
    static bool ArenaOnlyOnMatchMap(Player* bot);
    // Playerbots.ArenaOnly.Enable, map thread (Player::RewardHonor, out-of-arena honorable kill of a random bot): logs
    // the bot's state, counts it and takes the gain back (honor 0, the two kill counts lowered again)
    static void NoteArenaOnlyHonorKill(Player* player, Player* victim, float& honor);
    // .playerbots arenaonly force honor | bg: forced checks of the two guards above (console, world thread)
    static bool HandleArenaOnlyForceCommand(ChatHandler* handler, char const* args);
    void ChangeStrategy(Player* player);
    void ChangeStrategyOnce(Player* player);
    uint32 GetValue(Player* bot, std::string const& type);
    uint32 GetValue(uint32 bot, std::string const& type);
    std::string GetData(uint32 bot, std::string const& type);
    void SetValue(uint32 bot, std::string const& type, uint32 value, std::string const& data = "");
    void SetValue(Player* bot, std::string const& type, uint32 value, std::string const& data = "");
    bool IsSpecPvp(uint32 bot, uint8 cls);
    void Remove(Player* bot);
    // Loads the bot's events into the cache unless loaded; world thread (bot login), so map threads find them cached.
    void PreloadEvents(uint32 bot);
    ObjectGuid GetBattleMasterGUID(Player* bot, BattlegroundTypeId bgTypeId);
    CreatureData const* GetCreatureDataByEntry(uint32 entry);
    void LoadBattleMastersCache();
    std::map<uint32, std::map<uint32, BattlegroundInfo>> BattlegroundData;
    std::map<uint32, std::map<uint32, std::map<TeamId, uint32>>> VisualBots;
    std::map<uint32, std::map<uint32, std::map<uint32, uint32>>> Supporters;
    std::map<TeamId, std::vector<uint32>> LfgDungeons;
    void CheckBgQueue();
    void CheckLfgQueue();
    void CheckPlayers();
    void LogBattlegroundInfo();

    std::map<TeamId, std::map<BattlegroundTypeId, std::vector<uint32>>> getBattleMastersCache()
    {
        return BattleMastersCache;
    }

    float getActivityMod() { return activityMod; }
    float getActivityPercentage() { return activityMod * 100.0f; }
    void setActivityPercentage(float percentage) { activityMod = percentage / 100.0f; }
    static uint8 GetTeamClassIdx(bool isAlliance, uint8 claz) { return isAlliance * 20 + claz; }

    void PrepareAddclassCache();
    void Init();
    std::map<uint8, std::unordered_set<ObjectGuid>> addclassCache;

    // Account type management
    void AssignAccountTypes();
    bool IsAccountType(uint32 accountId, uint8 accountType);
    bool IsAddClassAccount(uint32 accountId) const;

protected:
    void OnBotLoginInternal(Player* const bot) override;

private:
    RandomPlayerbotMgr() : PlayerbotHolder()
    {
        this->playersLevel = sPlayerbotAIConfig.RandomBotStartingLevel;

        if (sPlayerbotAIConfig.Enabled || sPlayerbotAIConfig.RandomBotAutologin)
        {
            PlayerbotCommandServer::instance().Start();
        }

        BattlegroundData.clear();  // Clear here and here only.

        // Cleanup on server start: orphaned pet data that's often left behind by bot pets that no longer exist in the DB
        CharacterDatabase.Execute("DELETE FROM pet_aura WHERE guid NOT IN (SELECT id FROM character_pet)");
        CharacterDatabase.Execute("DELETE FROM pet_spell WHERE guid NOT IN (SELECT id FROM character_pet)");
        CharacterDatabase.Execute("DELETE FROM pet_spell_cooldown WHERE guid NOT IN (SELECT id FROM character_pet)");

        for (int bracket = BG_BRACKET_ID_FIRST; bracket < MAX_BATTLEGROUND_BRACKETS; ++bracket)
        {
            for (int queueType = BATTLEGROUND_QUEUE_AV; queueType < MAX_BATTLEGROUND_QUEUE_TYPES; ++queueType)
            {
                this->BattlegroundData[queueType][bracket] = BattlegroundInfo();
            }
        }

        this->BgCheckTimer = 0;
        this->LfgCheckTimer = 0;
        this->PlayersCheckTimer = 0;
    }

    ~RandomPlayerbotMgr() = default;

    RandomPlayerbotMgr(RandomPlayerbotMgr const&) = delete;
    RandomPlayerbotMgr& operator=(RandomPlayerbotMgr const&) = delete;

    RandomPlayerbotMgr(RandomPlayerbotMgr&&) = delete;
    RandomPlayerbotMgr& operator=(RandomPlayerbotMgr&&) = delete;

    // pid values are set in constructor
    botPID pid = botPID(1, 50, -50, 0, 0, 0);
    float activityMod = 0.25;
    bool _isBotInitializing = true;
    bool _isBotLogging = true;
    bool _botCountRolled = false;
    time_t _nextScheduledCountUpdate = 0;
    uint32 _rolledCountMode = 0;
    NewRpgStatistic rpgStasticTotal;
    // Event cache: read from map threads (bot AI) and the world thread, guarded by _eventCacheLock. The helpers below
    // run with the lock held and never hand a pointer into the cache to callers; no DB query runs with the lock held.
    static void CopyEventLocked(BotEventCache& cache, std::string const& event, uint32* value, std::string* data);
    void ReadEvent(uint32 bot, std::string const& event, uint32* value, std::string* data);
    void LoadEvents(uint32 bot, bool lazy);
    uint32 GetEventValue(uint32 bot, std::string const& event);
    std::string GetEventData(uint32 bot, std::string const& event);
    uint32 SetEventValue(uint32 bot, std::string const& event, uint32 value, uint32 validIn,
                         std::string const& data = "");
    void GetBots();
    std::vector<uint32> GetBgBots(uint32 bracket);
    time_t BgCheckTimer;
    void NoteOpenSides();
    std::map<std::pair<uint32, uint32>, std::array<uint32, PVP_TEAMS_COUNT>> _bgOpenSinceMs;  // by queue and bracket
    time_t LfgCheckTimer;
    time_t PlayersCheckTimer;
    time_t RealPlayerLastTimeSeen = 0;
    time_t DelayLoginBotsTimer;
    time_t printStatsTimer;
    uint32 AddRandomBots();
    uint32 RemoveRandomBots();
    uint32 GetScheduledBotCount();
    bool IsRemovableBot(Player* bot);
    // World thread: the rotation's, the trim's and the "add" expiry's logout; writes the world log's Logout row
    // (source: "rotation", "trim" or "expiry")
    void LogoutRandomBot(ObjectGuid guid, char const* source);
    // World thread: the bot is no longer one of the online random bots: its "add" event and currentBots entry go, a
    // login in flight is abandoned, an online bot logs out. source: the Logout event's word, null for no event
    void TakeOutBot(uint32 bot, char const* source);
    bool ProcessBot(uint32 bot);
    // The creation of a persistent bot (LifecycleRules.h), world thread: its login puts it on the list, UpdateCreations
    // looks at it until the step is done or the bot is gone. AdvanceCreation returns whether it leaves the list
    LifecycleRules::CreationStep CreationStepOf(Player* bot);
    void ListForCreation(Player* bot);
    bool AdvanceCreation(Player* bot, bool& factoryRan);
    void ScheduleRandomize(uint32 bot, uint32 time);
    void RandomTeleport(Player* bot, std::vector<WorldLocation>& locs, bool hearth = false);
    // RandomTeleportForLevel's destination roll; placing tags it "mgr_place"
    void TeleportForLevel(Player* bot, bool placing);
    uint32 GetZoneLevel(uint16 mapId, float teleX, float teleY, float teleZ);
    void UpdatePlayerZones();
    std::vector<WorldLocation> GetPlayerZoneTeleportLocations(std::vector<WorldLocation> const& locs, Player* bot);
    std::vector<WorldLocation> GetPlayerZoneHubLocations(std::vector<WorldLocation> const& hubs, Player* bot);
    std::set<std::pair<uint32, uint32>> GetPlayerZones();
    std::vector<WorldLocation> FilterPlayerZoneTeleportLocations(
        std::vector<WorldLocation> const& locs, Player* bot, std::set<std::pair<uint32, uint32>> const& playerMapZones);
    typedef void (RandomPlayerbotMgr::*ConsoleCommandHandler)(Player*);
    std::vector<Player*> players;

    // std::map<uint32, std::vector<WorldLocation>> rpgLocsCache;
    std::map<uint32, std::map<uint32, std::vector<WorldLocation>>> rpgLocsCacheLevel;
    std::map<TeamId, std::map<BattlegroundTypeId, std::vector<uint32>>> BattleMastersCache;
    std::unordered_map<uint32, ObjectGuid::LowType> BattleMasterSpawnIds;
    std::unordered_map<uint32, BotEventCache> eventCache;
    std::mutex _eventCacheLock;
    std::atomic<uint32> _offThreadEventLoads{0};  // lazy event loads that ran off the world thread
    std::unordered_set<uint32> currentBots;
    std::deque<uint32> _creationsPending;  // world thread
    uint32 playersLevel;
    // Written on the world thread, read from map threads.
    std::set<std::pair<uint32, uint32>> _playerZones;
    std::mutex _playerZonesLock;

    // Account lists
    std::vector<uint32> rndBotTypeAccounts;             // Accounts marked as RNDbot (type 1)
    std::vector<uint32> addClassTypeAccounts;           // Accounts marked as AddClass (type 2)

    //void ScaleBotActivity();      // Deprecated function
    static inline uint32 NowSeconds() { return static_cast<uint32>(GameTime::GetGameTime().count()); }
};

#define sRandomPlayerbotMgr RandomPlayerbotMgr::instance()

#endif
