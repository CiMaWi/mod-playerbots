/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Playerbots.h"

#include <mysqld_error.h>

#include "AcquaintanceMgr.h"
#include "ArenaOnlyConfig.h"
#include "ArenaTeamFormation.h"
#include "AssemblyMgr.h"
#include "AuctionIndex.h"
#include "AuctionReference.h"
#include "Awareness.h"
#include "BankMailState.h"
#include "BattlefieldScript.h"
#include "BotArenaTeams.h"
#include "BotCircleMgr.h"
#include "BotEvents.h"
#include "BotKind.h"
#include "BotLinkCensus.h"
#include "BotMotion.h"
#include "BotPastMgr.h"
#include "BotProfessionMgr.h"
#include "BotProfileMgr.h"
#include "BotRecordMgr.h"
#include "BotStores.h"
#include "BotTraitMgr.h"
#include "BotTravel.h"
#include "BotWatch.h"
#include "BridgeNameIndex.h"
#include "BuiltInConfig.h"
#include "Channel.h"
#include "ChatCommandLine.h"
#include "CheckMountStateAction.h"
#include "CombatRecord.h"
#include "Config.h"
#include "CornerSearchTally.h"
#include "CreatureHealers.h"
#include "DBUpdater.h"
#include "DangerRules.h"
#include "DatabaseEnv.h"
#include "DungeonCatalog.h"
#include "DungeonOffer.h"
#include "DungeonRunMgr.h"
#include "DungeonVisits.h"
#include "EarnFeed.h"
#include "EncounterBook.h"
#include "EnemyHarms.h"
#include "EnemyPicture.h"
#include "EventLog.h"
#include "FlightMap.h"
#include "FriendMgr.h"
#include "GatherLive.h"
#include "GatherNodeMgr.h"
#include "GlobalScript.h"
#include "GlyphReader.h"
#include "GroupPlaces.h"
#include "GroupPurposeMgr.h"
#include "GuildBankStore.h"
#include "GuildBook.h"
#include "HiddenMemory.h"
#include "ItemUseIndex.h"
#include "JumpProbe.h"
#include "KeptTeams.h"
#include "LabCopies.h"
#include "LadderMgr.h"
#include "LadderTeams.h"
#include "LoadoutBuy.h"
#include "LoadoutStore.h"
#include "LoadoutSwap.h"
#include "LootAction.h"
#include "LootObjectStack.h"
#include "MatchLog.h"
#include "Matchmaker.h"
#include "NaturalCast.h"
#include "NaturalTrace.h"
#include "NewRpgDoFish.h"
#include "ObjectiveBoard.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveTokens.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PlaceFeed.h"
#include "PlannerFishing.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "PlayerScript.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotCommandScript.h"
#include "PlayerbotSpellRepository.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "PlayerbotsDatabase.h"
#include "PlayerbotsRequiredTables.h"
#include "PvpCatalogue.h"
#include "PvpTestShop.h"
#include "PvpKeep.h"
#include "PvpTest.h"
#include "PvpTestUtil.h"
#include "QuestFailRecord.h"
#include "QuestGroupBoard.h"
#include "RandomPlayerbotMgr.h"
#include "RefusedMove.h"
#include "RouteCheck.h"
#include "RouteService.h"
#include "Scene.h"
#include "ScriptMgr.h"
#include "ServerScript.h"
#include "SessionScript.h"
#include "SidePlan.h"
#include "Stage.h"
#include "StallLog.h"
#include "Steering.h"
#include "StepTrace.h"
#include "TestOrders.h"
#include "TestPlayer.h"
#include "TravelGraph.h"
#include "UnitScript.h"
#include "UnreachedSpawns.h"
#include "WarWatch.h"
#include "WorldLogBotState.h"
#include "WorldLogWriter.h"
#include "WorldScript.h"
#include "WorldThread.h"
#include "WorldTravelConfig.h"
#include "cmath"

namespace
{
// The kinds of unit of the corner rows
enum CornerUnitKind : uint8
{
    CORNER_BOT,
    CORNER_PLAYER,
    CORNER_PET,
    CORNER_CREATURE,
    CORNER_KINDS
};

CornerUnitKind CornerKindOf(WorldObject const* source, bool bot)
{
    if (bot)
        return CORNER_BOT;

    if (source && source->IsPlayer())
        return CORNER_PLAYER;

    Creature const* creature = source ? source->ToCreature() : nullptr;
    return creature && (creature->IsPet() || creature->IsControlledByPlayer()) ? CORNER_PET : CORNER_CREATURE;
}

// A monitor row by its name. Rows are never freed, so the row's pointer is kept once found.
PerformanceData* KeptRow(std::atomic<PerformanceData*>& kept, char const* name)
{
    PerformanceData* data = kept.load(std::memory_order_acquire);
    if (!data)
    {
        data = PerfMonitor::instance().acquire(PERF_MON_TOTAL, name);
        kept.store(data, std::memory_order_release);
    }

    return data;
}

// A caller's row of a family; its name is made once, at the row's first sample
PerformanceData* KeptCallerRow(std::atomic<PerformanceData*>& kept, char const* family,
                               Acore::CornerPath::Caller caller)
{
    PerformanceData* data = kept.load(std::memory_order_acquire);
    if (!data)
    {
        data = PerfMonitor::instance().acquire(PERF_MON_TOTAL, std::string("CornerPath::FindPath ") + family + " " +
                                                                   Acore::CornerPath::CallerWord(caller));
        kept.store(data, std::memory_order_release);
    }

    return data;
}

// PathGenerator::CalculatePathTimeHook: the core's path finder (every unit's path answer, bots' or not) as
// PerfMonitor rows while the monitor is on. "PathGenerator::CalculatePath" is the whole call. Its parts, which with
// the "CornerPath::FindPath by <caller>" rows' time sum to it (pathing-cost PC1): "PathGenerator::CalculatePath
// places" and "PathGenerator::CalculatePath heights" for a call that searched, and "PathGenerator::CalculatePath no
// search <reason>" (the whole call) for one that did not. A found way of two corner points, a straight line, counts
// in "CornerPath::FindPath two points <kind>" and "CornerPath::FindPath two points by <caller>".
void RecordCalculatePath(PathGenerator::PathCall const& call)
{
    namespace CP = Acore::CornerPath;
    if (!PerfMonitor::IsEnabled())
        return;

    static std::atomic<PerformanceData*> wholeRow{nullptr};
    if (PerformanceData* data = KeptRow(wholeRow, "PathGenerator::CalculatePath"))
        data->RecordNs(call.nanoseconds);

    static constexpr std::size_t REASONS = std::size_t(PathGenerator::NoSearch::COUNT);
    static constexpr char const* NO_SEARCH_ROWS[REASONS] = {"",
                                                            "PathGenerator::CalculatePath no search no tables",
                                                            "PathGenerator::CalculatePath no search ignore flag",
                                                            "PathGenerator::CalculatePath no search no tile",
                                                            "PathGenerator::CalculatePath no search range",
                                                            "PathGenerator::CalculatePath no search off floor",
                                                            "PathGenerator::CalculatePath no search vessel",
                                                            "PathGenerator::CalculatePath no search ray",
                                                            "PathGenerator::CalculatePath no search transport"};
    static std::atomic<PerformanceData*> noSearchRows[REASONS]{};
    if (call.noSearch != PathGenerator::NoSearch::NONE)
    {
        std::size_t const reason = std::size_t(call.noSearch);
        if (PerformanceData* data = KeptRow(noSearchRows[reason], NO_SEARCH_ROWS[reason]))
            data->RecordNs(call.nanoseconds);

        return;
    }

    static std::atomic<PerformanceData*> placesRow{nullptr};
    static std::atomic<PerformanceData*> heightsRow{nullptr};
    if (PerformanceData* data = KeptRow(placesRow, "PathGenerator::CalculatePath places"))
        data->RecordNs(call.placesNs);
    if (PerformanceData* data = KeptRow(heightsRow, "PathGenerator::CalculatePath heights"))
        data->RecordNs(call.heightsNs);

    if (call.corners != 2)
        return;

    static constexpr char const* TWO_POINT_ROWS[CORNER_KINDS] = {
        "CornerPath::FindPath two points bot", "CornerPath::FindPath two points player",
        "CornerPath::FindPath two points pet", "CornerPath::FindPath two points creature"};
    static std::atomic<PerformanceData*> twoPointRows[CORNER_KINDS]{};
    static std::atomic<PerformanceData*> callerTwoPointRows[CP::CALLER_COUNT]{};
    CornerUnitKind const kind = CornerKindOf(call.source, call.bot);
    if (PerformanceData* data = KeptRow(twoPointRows[kind], TWO_POINT_ROWS[kind]))
        data->Record(0);
    if (PerformanceData* data =
            KeptCallerRow(callerTwoPointRows[std::size_t(call.caller)], "two points by", call.caller))
        data->Record(0);
}

// From RefusedMove::Hook, on the refusing thread: a row under the bot that is the unit or owns it (id the spell,
// amount the creature's entry, 0 for the bot itself), for the night check (pathing PF10a)
void RecordRefusedMove(RefusedMove::Kind kind, Unit& unit, uint32 spellId)
{
    static constexpr char const* WORDS[] = {"far", "speed", "floor"};

    if (Player* const owner = unit.GetCharmerOrOwnerPlayerOrPlayerItself())
        EventLog::Emit(owner, EventLog::EventType::RefusedMove, WORDS[std::size_t(kind)], spellId, unit.GetEntry());
}

// Acore::JumpArc::AskTimeHook: what a choice of an arc took, as the PerfMonitor row of its name: "jump arc" (the arc of
// a connection or of a near move, at its take-off) and "jump near" (a unit's near move, its searches and arcs)
void RecordJumpAsk(char const* what, uint64 nanoseconds)
{
    if (!PerfMonitor::IsEnabled())
        return;

    static std::atomic<PerformanceData*> arcRow{nullptr};
    static std::atomic<PerformanceData*> nearRow{nullptr};
    if (PerformanceData* data = KeptRow(std::string_view(what) == "jump near" ? nearRow : arcRow, what))
        data->RecordNs(nanoseconds);
}

// PathGenerator::CornerSearchHook: every corner search (pathing PA115a; every unit's since PA115d1), on the caller's
// thread. The thread's tally and a test's corner walk count the bots' searches always. While the monitor is on, each
// search is two rows of its kind of unit (bot; player: a real one; pet: a creature that is a pet or that a player
// controls; creature): "CornerPath::FindPath <kind>" (samples = searches, their time) and "CornerPath::FindPath nodes
// <kind>" (the same samples; the nodes made stand where a row has its microseconds), and for a search that refused
// its start or its end as no place on the floor "CornerPath::FindPath refused <kind>" (samples = refusals; the core
// tells only the first 20 in full, pathing G503). A region search (PathGenerator::CalculateRegionPath, pathing PA.40)
// counts in these rows and again in "CornerPath::FindRegion <kind>" and "CornerPath::FindRegion nodes <kind>".
// By the caller (PathGenerator::SetCaller; pathing PA158, the words of SearchBound.h): "CornerPath::FindPath cut
// <caller>" (a search cut at the node limit), "CornerPath::FindPath bound <caller>" (a bounded caller's search that
// found no way within the search bound) and "CornerPath::FindPath range <caller>" (a bounded caller over the range:
// no search ran, and it counts in no other row; a creature's first refused chase, which ends it, counts in
// "CornerPath::FindPath range answer chase" instead, pathing-2 PB47a). Every search also counts in
// "CornerPath::FindPath by <caller>" (its time) and "CornerPath::FindPath nodes by <caller>".
void RecordCornerSearch(PathGenerator::CornerSearch const& search)
{
    namespace CP = Acore::CornerPath;
    if (search.bot && !search.refused)
    {
        CornerSearchTally::Tally& tally = CornerSearchTally::OfThread();
        ++tally.searches;
        tally.nodes += search.nodes;
        tally.lastStatus = search.status;
        tally.lastMicroseconds = search.microseconds;
        if (search.source)
            TravelOrders::CountCornerSearch(search.source->GetGUID().GetRawValue(), search.status, search.nodes,
                                            search.microseconds, search.mapYards);
    }

    if (!PerfMonitor::IsEnabled())
        return;

    static constexpr char const* TIME_ROWS[CORNER_KINDS] = {"CornerPath::FindPath bot", "CornerPath::FindPath player",
                                                            "CornerPath::FindPath pet",
                                                            "CornerPath::FindPath creature"};
    static constexpr char const* NODE_ROWS[CORNER_KINDS] = {
        "CornerPath::FindPath nodes bot", "CornerPath::FindPath nodes player", "CornerPath::FindPath nodes pet",
        "CornerPath::FindPath nodes creature"};
    static constexpr char const* REFUSED_ROWS[CORNER_KINDS] = {
        "CornerPath::FindPath refused bot", "CornerPath::FindPath refused player", "CornerPath::FindPath refused pet",
        "CornerPath::FindPath refused creature"};
    constexpr uint8 CORNER_BAD_INPUT = 3;  // Acore::CornerPath::Status::BAD_INPUT
    static std::atomic<PerformanceData*> timeRows[CORNER_KINDS]{};
    static std::atomic<PerformanceData*> nodeRows[CORNER_KINDS]{};
    static std::atomic<PerformanceData*> refusedRows[CORNER_KINDS]{};
    static constexpr char const* REGION_TIME_ROWS[CORNER_KINDS] = {
        "CornerPath::FindRegion bot", "CornerPath::FindRegion player", "CornerPath::FindRegion pet",
        "CornerPath::FindRegion creature"};
    static constexpr char const* REGION_NODE_ROWS[CORNER_KINDS] = {
        "CornerPath::FindRegion nodes bot", "CornerPath::FindRegion nodes player", "CornerPath::FindRegion nodes pet",
        "CornerPath::FindRegion nodes creature"};
    static std::atomic<PerformanceData*> regionTimeRows[CORNER_KINDS]{};
    static std::atomic<PerformanceData*> regionNodeRows[CORNER_KINDS]{};
    CornerUnitKind const kind = CornerKindOf(search.source, search.bot);

    static std::atomic<PerformanceData*> rangeRows[CP::CALLER_COUNT]{};
    static std::atomic<PerformanceData*> cutRows[CP::CALLER_COUNT]{};
    static std::atomic<PerformanceData*> boundRows[CP::CALLER_COUNT]{};
    std::size_t const caller = std::size_t(search.caller);
    if (search.refused)
    {
        static std::atomic<PerformanceData*> answerRows[CP::CALLER_COUNT]{};
        PerformanceData* const data = search.answer ? KeptCallerRow(answerRows[caller], "range answer", search.caller)
                                                    : KeptCallerRow(rangeRows[caller], "range", search.caller);
        if (data)
            data->Record(0);

        return;
    }

    static std::atomic<PerformanceData*> byRows[CP::CALLER_COUNT]{};
    static std::atomic<PerformanceData*> byNodeRows[CP::CALLER_COUNT]{};
    if (PerformanceData* data = KeptCallerRow(byRows[caller], "by", search.caller))
        data->RecordNs(search.nanoseconds);
    if (PerformanceData* data = KeptCallerRow(byNodeRows[caller], "nodes by", search.caller))
        data->Record(search.nodes);

    if (PerformanceData* data = KeptRow(timeRows[kind], TIME_ROWS[kind]))
        data->Record(search.microseconds);
    if (PerformanceData* data = KeptRow(nodeRows[kind], NODE_ROWS[kind]))
        data->Record(search.nodes);
    if (search.status == CORNER_BAD_INPUT)
        if (PerformanceData* data = KeptRow(refusedRows[kind], REFUSED_ROWS[kind]))
            data->Record(search.microseconds);
    if (search.status == uint8(CP::Status::LIMIT))
        if (PerformanceData* data = KeptCallerRow(cutRows[caller], "cut", search.caller))
            data->Record(search.microseconds);
    if (search.status == uint8(CP::Status::TOO_LONG) && CP::TakesRange(search.caller))
        if (PerformanceData* data = KeptCallerRow(boundRows[caller], "bound", search.caller))
            data->Record(search.microseconds);
    if (search.region)
    {
        if (PerformanceData* data = KeptRow(regionTimeRows[kind], REGION_TIME_ROWS[kind]))
            data->Record(search.microseconds);
        if (PerformanceData* data = KeptRow(regionNodeRows[kind], REGION_NODE_ROWS[kind]))
            data->Record(search.nodes);
    }
}
}  // namespace

class PlayerbotsDatabaseScript : public DatabaseScript
{
public:
    PlayerbotsDatabaseScript() : DatabaseScript("PlayerbotsDatabaseScript") {}

    bool OnModuleDatabasesLoading() override
    {
        std::string const dbString = sConfigMgr->GetOption<std::string>("PlayerbotsDatabaseInfo", "");
        if (dbString.empty())
        {
            LOG_ERROR("server.playerbots", "Playerbots database is not specified in configuration file");
            return false;
        }

        uint8 const workerThreads = sConfigMgr->GetOption<uint8>("PlayerbotsDatabase.WorkerThreads", 1);
        uint8 const synchThreads = sConfigMgr->GetOption<uint8>("PlayerbotsDatabase.SynchThreads", 2);
        PlayerbotsDatabase.SetConnectionInfo(dbString, workerThreads, synchThreads);

        bool const updatesEnabled = sConfigMgr->GetOption<bool>("Playerbots.Updates.EnableDatabases", true);
        if (updatesEnabled && !DBUpdaterUtil::CheckExecutable())
            return false;

        uint32 error = PlayerbotsDatabase.Open();
        if (error == ER_BAD_DB_ERROR && updatesEnabled)
        {
            // Database missing: create it through the mysql CLI and connect again
            if (!ModuleDBUpdater::Create(PlayerbotsDatabase))
                return false;

            error = PlayerbotsDatabase.Open();
        }

        if (error)
        {
            LOG_ERROR("server.playerbots", "Cannot connect to the playerbots database, error {}", error);
            return false;
        }

        if (updatesEnabled)
        {
            DBUpdaterInfo const info = {
                "Playerbots",
                BuiltInConfig::GetSourceDirectory() + "/modules/mod-playerbots",
                BuiltInConfig::GetSourceDirectory() + "/modules/mod-playerbots/data/sql/playerbots/base/",
                "db_playerbot"
            };

            if (!ModuleDBUpdater::Populate(PlayerbotsDatabase, info))
            {
                LOG_ERROR("server.playerbots", "Could not populate the playerbots database, see log for details.");
                return false;
            }

            if (!ModuleDBUpdater::Update(PlayerbotsDatabase, info))
            {
                LOG_ERROR("server.playerbots", "Could not update the playerbots database, see log for details.");
                return false;
            }
        }

        // Before the statements, which name the tables: a database without one refuses the start and names its update
        if (!PlayerbotsRequiredTables::Check())
            return false;

        // Known danger (awareness): read once before the world loads; a table without its generated rows refuses here
        if (!DangerRules::Load())
            return false;

        if (!PlayerbotsDatabase.PrepareStatements())
        {
            LOG_ERROR("server.playerbots", "Could not prepare statements of the playerbots database, see log for details.");
            return false;
        }

        return true;
    }

    void OnModuleDatabasesKeepAlive() override { PlayerbotsDatabase.KeepAlive(); }

    void OnModuleDatabasesClosing() override { PlayerbotsDatabase.Close(); }

    void OnDatabaseWarnAboutSyncQueries(bool apply) override { PlayerbotsDatabase.WarnAboutSyncQueries(apply); }

    void OnDatabaseGetDBRevision(std::map<std::string, std::string>& revisions) override
    {
        std::string revision;
        if (QueryResult resultPlayerbot =
                PlayerbotsDatabase.Query("SELECT date FROM version_db_playerbots ORDER BY date DESC LIMIT 1"))
        {
            Field* fields = resultPlayerbot->Fetch();
            revision = fields[0].Get<std::string>();
        }

        if (revision.empty())
            revision = "Unknown Playerbots Database Revision";

        revisions["Playerbots"] = revision;
    }
};

class PlayerbotsUnitScript : public UnitScript
{
public:
    PlayerbotsUnitScript() : UnitScript("PlayerbotsUnitScript", true, {UNITHOOK_ON_AURA_APPLY}) {}

    // The unit's map thread, every aura of every unit: the callee filters first
    void OnAuraApply(Unit* unit, Aura* aura) override { HiddenMemory::NoteAura(unit, aura); }
};

class PlayerbotsPlayerScript : public PlayerScript
{
public:
    PlayerbotsPlayerScript()
        : PlayerScript("PlayerbotsPlayerScript", {PLAYERHOOK_ON_LOGIN,
                                                  PLAYERHOOK_ON_LOAD_FROM_DB,
                                                  PLAYERHOOK_ON_BEFORE_LOGOUT,
                                                  PLAYERHOOK_ON_AFTER_UPDATE,
                                                  PLAYERHOOK_ON_CREATURE_KILL_CREDIT,
                                                  PLAYERHOOK_ON_BEFORE_PETITION_SIGN,
                                                  PLAYERHOOK_ON_BEFORE_CRITERIA_PROGRESS,
                                                  PLAYERHOOK_ON_BEFORE_ACHI_COMPLETE,
                                                  PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT,
                                                  PLAYERHOOK_CAN_PLAYER_USE_GROUP_CHAT,
                                                  PLAYERHOOK_CAN_PLAYER_USE_GUILD_CHAT,
                                                  PLAYERHOOK_CAN_PLAYER_USE_CHANNEL_CHAT,
                                                  PLAYERHOOK_ON_GIVE_EXP,
                                                  PLAYERHOOK_ON_BEFORE_TELEPORT,
                                                  PLAYERHOOK_ON_MONEY_CHANGED,
                                                  PLAYERHOOK_ON_VICTIM_REWARD_AFTER,
                                                  PLAYERHOOK_ON_SPELL_CAST,
                                                  PLAYERHOOK_ON_SET_SKILL,
                                                  PLAYERHOOK_ON_MAP_CHANGED,
                                                  PLAYERHOOK_ON_PVP_KILL,
                                                  PLAYERHOOK_ON_PLAYER_KILLED_BY_CREATURE,
                                                  PLAYERHOOK_ON_PLAYER_JUST_DIED})
    {
    }

    // The dying player's map thread, once a death, before anyone can offer it a raise: a questing group's member is
    // away (map chunks 2 MD4a), and a company hears of it (groups-3 GC17)
    void OnPlayerJustDied(Player* player) override
    {
        QuestGroupBoard::Instance().NoteDeath(player->GetGUID().GetRawValue());
        GroupPurposeMgr::Instance().NoteDied(player);
    }

    // The match's map thread: the killer's side knows of the death
    void OnPlayerPVPKill(Player* killer, Player* killed) override { SidePlans::NoteKill(killer, killed); }

    void OnPlayerKilledByCreature(Creature* killer, Player* killed) override
    {
        SidePlans::NoteKill(killer->GetCharmerOrOwnerPlayerOrPlayerItself(), killed);
    }

    // The player's thread, every skill line set: a bot's profession learned or lost (WR2's ProfessionHeld row)
    void OnPlayerSetSkill(Player* player, uint32 skillId, uint32 value, uint32 /*max*/, uint32 /*step*/,
                          uint32 newValue) override
    {
        BotProfessionMgr::NoteSkillChange(player, skillId, value, newValue);
    }

    // The caster's map thread, every cast of every player: each part filters first
    void OnPlayerSpellCast(Player* player, Spell* spell, bool /*skipCheck*/) override
    {
        // G5e: a kick used near the bots that fake casts (tactics.kickSeen, tactics.kicksBaited)
        NoteFakeKickCast(player, spell);
        // awareness-4 AU60d: a kiting step's cast went off (Steer `kite end`)
        Steering::NoteCastDone(player, spell);
        EnemyPicture::OnSpellGo(player, spell);
        // A cast that hides, before it takes effect: the bots that see it keep the place
        HiddenMemory::NoteCast(player, spell);
    }

    void OnPlayerVictimRewardAfter(Player* player, Player* victim, uint32& /*killerTitle*/, int32& /*victimRank*/,
                                   float& honor) override
    {
        // Playerbots.ArenaOnly.Enable: the core's out-of-arena honorable kill; a test bot gains nothing outside its
        // matches (M17d-b: logged with the bot's state, counted in "arenaonly status", the gain taken back)
        if (!sPlayerbotAIConfig.ArenaOnly.Enable || !sRandomPlayerbotMgr.IsRandomBot(player))
            return;

        RandomPlayerbotMgr::NoteArenaOnlyHonorKill(player, victim, honor);
    }

    void OnPlayerMoneyChanged(Player* player, int32& amount) override
    {
        EarnFeed::OnMoney(player, amount);  // economy EC4: the bot's income record (O(1), bots only)

        // Playerbots.ArenaOnly.Enable: a test bot's money should not change outside its matches; one line per change
        // (rare), so the cause of any change shows in the log
        if (!sPlayerbotAIConfig.ArenaOnly.Enable || !amount || !sRandomPlayerbotMgr.IsRandomBot(player))
            return;

        LOG_INFO("playerbots",
                 "ARENAONLY money: bot {} <{}> {} copper (had {}), in battleground {}, map {}, dead {}, in combat {}",
                 player->GetGUID().GetCounter(), player->GetName(), amount, player->GetMoney(),
                 player->InBattleground(), player->GetMapId(), player->isDead(), player->IsInCombat());
    }

    // Player::LoadFromDB calls this before the quests load: a bot no client ever plays holds quests without a limit
    // (questing WQ40), every other character keeps the client's 25 slots
    void OnPlayerLoadFromDB(Player* player) override { player->SetUnlimitedQuestLog(BotKind::NoClientPlays(player)); }

    void OnPlayerLogin(Player* player) override
    {
        if (!player->GetSession()->IsHeadless())
        {
            PlayerbotsMgr::instance().AddPlayerbotData(player, false);
            sRandomPlayerbotMgr.OnPlayerLogin(player);

            // Before modifying the following messages, please make sure it does not violate the GNU GPLv2
            // license especially if you are distributing a repack or hosting a public server
            // e.g. you can replace the URL with your own repository,
            // but it should be publicly accessible and include all modifications you've made
            if (sPlayerbotAIConfig.Enabled)
            {
                ChatHandler(player->GetSession()).SendSysMessage(
                    "|cff00ff00This server runs with |cff00ccffmod-playerbots|r "
                    "|cffcccccchttps://github.com/mod-playerbots/mod-playerbots|r");
            }

            if (sPlayerbotAIConfig.Enabled || sPlayerbotAIConfig.RandomBotAutologin)
            {
                std::string maxAllowedBotCount = std::to_string(sRandomPlayerbotMgr.GetMaxAllowedBotCount());

                ChatHandler(player->GetSession()).SendSysMessage(
                    "|cff00ff00Playerbots:|r The server is configured with " + maxAllowedBotCount + " bots.");
            }
        }
    }

    void OnPlayerBeforeLogout(Player* player) override
    {
        // A bot's mailbox or bank visit and its fishing trip end with their row while its AI is still there (any logout
        // path); the core saves the character after this hook, so the weapons are saved in hand
        if (PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player))
        {
            BankMail::EndVisits(botAI, BankMail::VisitEnd::Logout);
            NewRpgDoFishAction::OnLogout(botAI);
        }

        WorldLog::WriteLogoutCarry(player);

        if (PlayerbotMgr* playerbotMgr = GET_PLAYERBOT_MGR(player))
        {
            PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);

            if (botAI == nullptr || IsSelfBot(player))
                playerbotMgr->LogoutAllBots();
        }

        sRandomPlayerbotMgr.OnPlayerLogout(player);
        if (NaturalTrace::Any())
            NaturalTrace::OnLogout(player);
        if (CombatRecord::Any())
            CombatRecord::OnLogout(player);
        // A staging player's try is written, its copies go and its phase comes back (awareness-4 AU41/AU42); first, so
        // the try's recording goes to the stage's file and not to an ordinary scene named logout
        if (Stage::Any())
            Stage::OnLogout(player);
        // A player's scene recording is written and ends (awareness-3 AT3b)
        if (Scene::AnyPlayer())
            Scene::OnLogout(player);

        // G0j-b: a lab copy logged out by another path than LogoutPlayerBot, before the logout's save
        LabCopyMgr::Instance().OnLogout(player);
        LoadoutStore::OnLogout(player);  // WLO4: its stored Items are freed, their rows stay
        // WLO6b: its PvP buy picks are dropped
        Loadout::ForgetBuyPick(player->GetGUID().GetCounter());
        GlyphReader::Forget(player->GetGUID().GetCounter());
    }

    void OnPlayerCreatureKillCredit(Player* player, Creature* killed) override
    {
        StoreLootAction::HandOffKeyClaim(killed);
        // The bot's own kill (its pet's, its totem's, a tapped one: the hook fires for the loot recipient) enters its
        // loot list at once (WT44): found only by the "often" scan, the corpse lay out of reach when a trip or the
        // mount carried the bot on first. AddKill records the guid with the kill's reach and drops the nearest-loot
        // cache (500 ms), so the next loot trigger and mount request see the corpse; whether it can be looted is
        // checked when picked
        PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;
        botAI->Notify(BotEvents::Kill);
        AiObjectContext* const context = botAI->GetAiObjectContext();
        bool const added = context->GetValue<LootObjectStack*>("available loot")->Get()->AddKill(killed->GetGUID());
        char const* word = "known";
        if (added)
            word = killed->HasDynamicFlag(UNIT_DYNFLAG_LOOTABLE) ? "lootable" : "empty";
        botAI->GetTravel().TraceTravelInteraction("loot_add", word, killed->GetGUID());
    }

    void OnPlayerBeforePetitionSign(Player* player, ObjectGuid /*petitionGuid*/, bool& alreadySignedByAccount) override
    {
        if (!alreadySignedByAccount)
            return;

        // bots share accounts, so the same-account rule must not stop them from signing each other
        if (PlayerbotsMgr::instance().GetPlayerbotAI(player) != nullptr)
            alreadySignedByAccount = false;
    }

    bool OnPlayerBeforeTeleport(Player* /*player*/, uint32 /*mapid*/, float /*x*/, float /*y*/, float /*z*/,
                                float /*orientation*/, uint32 /*options*/, Unit* /*target*/) override
    {
        /* for now commmented out until proven its actually required
        * havent seen any proof CleanVisibilityReferences() is needed

        // If the player is not safe to touch, do nothing
        if (!player)
            return true;

        // If same map or not in world do nothing
        if (!player->IsInWorld() || player->GetMapId() == mapid)
            return true;

        // If this is a SelfBot, do nothing
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI || IsSelfBot(player))
            return true;

        // Cross-map bot teleport: defer visibility reference cleanup.
        // CleanVisibilityReferences() erases this bot's GUID from other objects' visibility containers.
        // This is intentionally done via the event queue (instead of directly here) because erasing
        // from other players' visibility maps inside the teleport call stack can hit unsafe re-entrancy
        // or iterator invalidation while visibility updates are in progress
        ObjectGuid guid = player->GetGUID();
        player->m_Events.AddEventAtOffset(
            [guid, mapid]()
            {
                // do nothing, if the player is not safe to touch
                Player* p = ObjectAccessor::FindPlayer(guid);
                if (!p || !p->IsInWorld() || p->IsDuringRemoveFromWorld())
                    return;

                // do nothing if we are already on the target map
                if (p->GetMapId() == mapid)
                    return;

                p->GetObjectVisibilityContainer().CleanVisibilityReferences();
            },
            Milliseconds(0));

        */

        return true;
    }

    // Bots update map strategies in HandleTeleportAck, which selfbots never reach.
    // The player's map thread, every map arrival
    void OnPlayerMapChanged(Player* player) override
    {
        // A bot whose active talent group is not its place's queues the context swap (loadouts WLO3; the carrier of the
        // leave's teleport and of a deferral)
        Loadout::OnMapChanged(player);
        // Groups-3 GC9: a person that walks into a dungeon with its company (one pointer check ungrouped)
        GroupPurposeMgr::Instance().NotePersonArrived(player);

        if (!IsSelfBot(player))
            return;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);

        if (sPlayerbotAIConfig.ApplyInstanceStrategies)
            botAI->ApplyInstanceStrategies(player->GetMapId(), true);

        if (sPlayerbotAIConfig.RestrictHealerDPS)
            botAI->EvaluateHealerDpsStrategy();
    }

    void OnPlayerAfterUpdate(Player* player, uint32 diff) override
    {
        PlayerbotAI* const botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);

        if (botAI != nullptr)
        {
            botAI->UpdateAI(diff);
            Awareness::StepPullPet(botAI);
            // Record (LC18e): the visit of the zone a flight ends in; one flag for a bot that does not fly
            if (botAI->landingDue && !player->IsInFlight())
                BotRecordMgr::Instance().OnZoneEnter(player, player->GetZoneId(), player->GetAreaId());
            // A traced bot's place, after the orders of this update (pathing-2 PB31)
            if (StepTrace::Any())
                StepTrace::Sample(botAI, player);
        }
        else
        {
            // A watcher's health and power as the mirror set them, after the regeneration of this update
            BotWatch::HoldVitals(player);
            // G0e: a traced real player (or the headless test player) is sampled after its update
            if (NaturalTrace::Any())
                NaturalTrace::Sample(player);
            // A recording player's scene frame (awareness-3 AT3b): one relaxed load while no player records
            if (Scene::AnyPlayer())
                Scene::SamplePlayer(player);
            // Groups-2 GR14: a person in a company writes its inputs to the board (one pointer check ungrouped)
            Planner::PersonWrite(player);
        }

        if (PlayerbotMgr* playerbotMgr = GET_PLAYERBOT_MGR(player))
        {
            playerbotMgr->UpdateAI(diff);
        }
    }

    using PlayerScript::OnPlayerCanUseChat;  // keep the base overloads visible

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Player* receiver) override
    {
        if (type != CHAT_MSG_WHISPER || lang == LANG_ADDON)
        {
            return true;
        }

        PlayerbotAI* const botAI = PlayerbotsMgr::instance().GetPlayerbotAI(receiver);

        if (botAI == nullptr)
        {
            return true;
        }

        // The whisper itself is always delivered; only a command line (see ChatCommandLine.h) commands the bot.
        std::string command;
        if (!PlayerbotBridge::ExtractChatCommand(msg, command))
            return true;

        botAI->HandleCommand(type, command, player);

        // hotfix; otherwise the server will crash when whispering logout
        // https://github.com/mod-playerbots/mod-playerbots/pull/1838
        // TODO: find the root cause and solve it. (does not happen in party chat)
        if (command == "logout")
            return false;

        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Group* group) override
    {
        // Addon traffic (DBM, Carbonite, ...) is no bot command; its text used to trigger item commands like trade.
        if (lang == LANG_ADDON)
            return true;

        std::string command;
        if (!PlayerbotBridge::ExtractChatCommand(msg, command))
            return true;

        for (GroupReference* itr = group->GetFirstMember(); itr != nullptr; itr = itr->next())
        {
            Player* const member = itr->GetSource();

            if (member == nullptr)
                continue;

            PlayerbotAI* const botAI = PlayerbotsMgr::instance().GetPlayerbotAI(member);

            if (botAI == nullptr)
                continue;

            botAI->HandleCommand(type, command, player);
        }

        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 lang, std::string& msg, Guild* /*guild*/) override
    {
        if (type != CHAT_MSG_GUILD || lang == LANG_ADDON)
            return true;

        std::string command;
        if (!PlayerbotBridge::ExtractChatCommand(msg, command))
            return true;

        PlayerbotMgr* playerbotMgr = PlayerbotsMgr::instance().GetPlayerbotMgr(player);

        if (playerbotMgr == nullptr)
            return true;

        for (PlayerBotMap::const_iterator it = playerbotMgr->GetPlayerBotsBegin(); it != playerbotMgr->GetPlayerBotsEnd(); ++it)
        {
            Player* const bot = it->second;

            if (bot == nullptr)
                continue;

            if (bot->GetGuildId() != player->GetGuildId())
                continue;

            PlayerbotsMgr::instance().GetPlayerbotAI(bot)->HandleCommand(type, command, player);
        }

        return true;
    }

    bool OnPlayerCanUseChat(Player* player, uint32 type, uint32 /*lang*/, std::string& msg, Channel* channel) override
    {
        std::string command;
        if (!PlayerbotBridge::ExtractChatCommand(msg, command))
            return true;

        PlayerbotMgr* const playerbotMgr = PlayerbotsMgr::instance().GetPlayerbotMgr(player);

        if (playerbotMgr != nullptr && channel->GetFlags() & 0x18)
            playerbotMgr->HandleCommand(type, command);

        return true;
    }

    bool OnPlayerBeforeAchievementComplete(Player* player, AchievementEntry const* achievement) override
    {
        if ((achievement->flags & (ACHIEVEMENT_FLAG_REALM_FIRST_REACH | ACHIEVEMENT_FLAG_REALM_FIRST_KILL)) &&
            (sRandomPlayerbotMgr.IsRandomBot(player) || sRandomPlayerbotMgr.IsAddclassBot(player)))
        {
            return false;
        }

        return true;
    }

    void OnPlayerGiveXP(Player* player, uint32& amount, Unit* /*victim*/, uint8 /*xpSource*/) override
    {
        // early return
        if (sPlayerbotAIConfig.RandomBotXPRate == 1.0 || !player)
            return;

        // no XP multiplier, when player is no bot.
        if (!player->GetSession()->IsHeadless() || !sRandomPlayerbotMgr.IsRandomBot(player))
            return;

        // no XP multiplier, when bot is in a group with a real player.
        if (Group* group = player->GetGroup())
        {
            for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
            {
                Player* member = gref->GetSource();
                if (!member)
                    continue;

                if (!member->GetSession()->IsHeadless())
                    return;
            }
        }

        // otherwise apply bot XP multiplier.
        amount = static_cast<uint32>(std::round(static_cast<float>(amount) * sPlayerbotAIConfig.RandomBotXPRate));
    }
};

class PlayerbotsMiscScript : public MiscScript
{
public:
    PlayerbotsMiscScript() : MiscScript("PlayerbotsMiscScript", {MISCHOOK_ON_DESTRUCT_PLAYER}) {}

    void OnDestructPlayer(Player* player) override
    {
        PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);

        if (botAI != nullptr)
            delete botAI;

        if (PlayerbotMgr* playerbotMgr = GET_PLAYERBOT_MGR(player))
            delete playerbotMgr;
    }
};

static_assert(CompanyRules::OPCODE_PUSH_QUEST_TO_PARTY == CMSG_PUSHQUESTTOPARTY);
static_assert(CompanyRules::OPCODE_RAID_READY_CHECK == MSG_RAID_READY_CHECK);
static_assert(CompanyRules::OPCODE_RAID_READY_CHECK_FINISHED == MSG_RAID_READY_CHECK_FINISHED);

// GC7 (GR.25): the game's own buttons of a person also reach the random bots of their group (CompanyRules'
// opcode list, asked before anything else). A person without a PlayerbotMgr (the test player) feeds them too; a bot the
// mgr already feeds (an account alt, a bot whose master is this person) is not fed twice. World thread: all three
// packets are handled there
static void FeedCompanyBots(Player* person, WorldPacket const& packet, bool incoming)
{
    if (!CompanyRules::ReachesCompany(packet.GetOpcode()) || !IsPersonPlayer(person))
        return;

    Group* group = person->GetGroup();
    if (!group)
        return;

    bool const hasMgr = GET_PLAYERBOT_MGR(person) != nullptr;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || member == person || GroupPurposeMgr::WhoIs(member) != CompanyRules::Who::RandomBot)
            continue;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(member);
        if (!botAI || (hasMgr && botAI->GetMaster() == person))
            continue;

        if (incoming)
            botAI->HandleMasterIncomingPacket(packet);
        else
            botAI->HandleMasterOutgoingPacket(packet);
    }
}

class PlayerbotsServerScript : public ServerScript
{
public:
    PlayerbotsServerScript() : ServerScript("PlayerbotsServerScript", {
        SERVERHOOK_ON_PACKET_SENT,
        SERVERHOOK_CAN_PACKET_RECEIVE
    }) {}

    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        Player* player = session->GetPlayer();

        if (player == nullptr)
            return;

        PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);

        if (botAI != nullptr)
            botAI->HandleBotOutgoingPacket(packet);

        if (StepTrace::Any())
            StepTrace::OnPacket(player, botAI != nullptr, packet);

        // A ready check answer, to whichever leader the test seam opened a check for; a chat line that reached a player
        // without a bot AI, of which the test seam keeps the test player's, as a proposal of the dungeon finder
        if (packet.GetOpcode() == MSG_RAID_READY_CHECK_CONFIRM ||
            (!botAI && (packet.GetOpcode() == SMSG_MESSAGECHAT || packet.GetOpcode() == SMSG_LFG_PROPOSAL_UPDATE)))
            TestPlayerMgr::Instance().OnPacketSent(player->GetGUID(), packet);

        if (packet.GetOpcode() == SMSG_RESURRECT_REQUEST)
            GroupPurposeMgr::Instance().NoteRaiseOffered(player);

        // The quest progress notices a real player gets, counted for the test seam (the watch's check)
        uint16 const opcode = packet.GetOpcode();
        if (!botAI && (opcode == SMSG_QUESTUPDATE_ADD_KILL || opcode == SMSG_QUESTUPDATE_ADD_ITEM ||
                       opcode == SMSG_QUESTUPDATE_COMPLETE))
            TestPlayerMgr::Instance().CountQuestPacket(opcode);

        if (PlayerbotMgr* playerbotMgr = GET_PLAYERBOT_MGR(player))
            playerbotMgr->HandleMasterOutgoingPacket(packet);

        if (!botAI)
        {
            FeedCompanyBots(player, packet, false);
            if (packet.GetOpcode() == MSG_RAID_READY_CHECK || packet.GetOpcode() == MSG_RAID_READY_CHECK_CONFIRM)
                GroupPurposeMgr::Instance().NoteReadyCheck(player, packet);
        }
    }

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        if (Player* player = session->GetPlayer())
        {
            if (PlayerbotMgr* playerbotMgr = GET_PLAYERBOT_MGR(player))
                playerbotMgr->HandleMasterIncomingPacket(packet);

            FeedCompanyBots(player, packet, true);
        }

        return true;
    }
};

class PlayerbotsSessionScript : public SessionScript
{
public:
    PlayerbotsSessionScript() : SessionScript("PlayerbotsSessionScript", {
        SESSIONHOOK_ON_UPDATE
    }) {}

    // Runs on the world thread for every real session: drains the packet queues of the bots it owns
    void OnSessionUpdate(WorldSession* session, uint32 /*diff*/) override
    {
        if (Player* player = session->GetPlayer())
            if (PlayerbotMgr* playerbotMgr = GET_PLAYERBOT_MGR(player))
                playerbotMgr->UpdateSessions();
    }
};

class PlayerbotsGlobalScript : public GlobalScript
{
public:
    PlayerbotsGlobalScript() : GlobalScript("PlayerbotsGlobalScript", {
        GLOBALHOOK_CAN_CREATE_LFG_PROPOSAL,
        GLOBALHOOK_ON_AFTER_UPDATE_ENCOUNTER_STATE
    }) {}

    // Never form a dungeon group made only of bots
    bool CanCreateLfgProposal(lfg::Lfg5Guids const& guids) override
    {
        for (ObjectGuid const& guid : guids.guids)
        {
            Player* player = ObjectAccessor::FindPlayer(guid);

            if (guid.IsGroup() || IsRealPlayer(player) || IsSelfBot(player))
                return true;
        }

        return false;
    }

    // The instance's map thread, at every credited kill or spell of an encounter
    void OnAfterUpdateEncounterState(Map* map, EncounterCreditType type, uint32 creditEntry, Unit* /*source*/,
                                     Difficulty /*difficulty*/, std::list<DungeonEncounter const*> const* encounters,
                                     uint32 /*dungeonCompleted*/, bool /*updated*/) override
    {
        if (!map || !encounters)
            return;

        // The entries the core credited (Map::UpdateEncounterState). Its `updated` is no help: it is false without a
        // source or an instance script too
        std::vector<uint32> credited;
        for (DungeonEncounter const* encounter : *encounters)
            if (encounter->creditType == type && encounter->creditEntry == creditEntry)
                credited.push_back(encounter->dbcEntry->id);

        if (!credited.empty())
            EncounterBook::Instance().OnCredit(map, credited);
    }
};

class PlayerbotsWorldScript : public WorldScript
{
    // One call of the world hook under its own PerfMonitor row (a no-op scope when the monitor is off)
    template <typename Call>
    static void TimeHookCall(std::string_view name, Call&& call)
    {
        PerfMonitorScope const scope(sPerfMonitor.acquire(PERF_MON_TOTAL, name));
        call();
    }

public:
    PlayerbotsWorldScript() : WorldScript("PlayerbotsWorldScript", {
        WORLDHOOK_ON_BEFORE_WORLD_INITIALIZED,
        WORLDHOOK_ON_UPDATE,
        WORLDHOOK_ON_SHUTDOWN
    }) {}

    void OnBeforeWorldInitialized() override
    {
        // Before modifying the following messages, please make sure it does not violate the GNU GPLv2
        // license especially if you are distributing a repack or hosting a public server
        // e.g. you can replace the URL with your own repository,
        // but it should be publicly accessible and include all modifications you've made
        LOG_INFO("server.loading", "╔══════════════════════════════════════════════════════════╗");
        LOG_INFO("server.loading", "║                                                          ║");
        LOG_INFO("server.loading", "║              AzerothCore Playerbots Module               ║");
        LOG_INFO("server.loading", "║                                                          ║");
        LOG_INFO("server.loading", "╟──────────────────────────────────────────────────────────╢");
        LOG_INFO("server.loading", "║     mod-playerbots is a community-driven open-source     ║");
        LOG_INFO("server.loading", "║  project based on AzerothCore, licensed under GNU GPLv2  ║");
        LOG_INFO("server.loading", "╟──────────────────────────────────────────────────────────╢");
        LOG_INFO("server.loading", "║     https://github.com/mod-playerbots/mod-playerbots     ║");
        LOG_INFO("server.loading", "╚══════════════════════════════════════════════════════════╝");

        uint32 oldMSTime = getMSTime();

        LOG_INFO("server.loading", " ");
        LOG_INFO("server.loading", "Load Playerbots Config...");

        sPlayerbotAIConfig.Initialize();
        PathGenerator::CalculatePathTimeHook = &RecordCalculatePath;
        PathGenerator::CornerSearchHook = &RecordCornerSearch;
        BotMotion::SetSwimLimitsHook();
        Acore::JumpArc::AskTimeHook = &RecordJumpAsk;
        RefusedMove::Hook = &RecordRefusedMove;
        RegisterBotLinkCensus();
        // The stores' forgets of a deleted bot (BotStores::Delete), in order; the roster's comes last (OnStartup)
        BotStores::RegisterForget("random bots", [](uint32 guid) { sRandomPlayerbotMgr.ForgetBot(guid); });

        LOG_INFO("server.loading", ">> Loaded playerbots config in {} ms", GetMSTimeDiffToNow(oldMSTime));
        LOG_INFO("server.loading", " ");

        PlayerbotSpellRepository::Instance().Initialize();
        CheckMountStateAction::LoadPreferredMounts();
        BotStores::RegisterForget("preferred mounts", CheckMountStateAction::ForgetBot);
        Awareness::LoadCasting();  // AS28: the creature kinds that keep a spell's range, from the scripts just loaded
        LoadCreatureHealers();     // KE2h: the creature kinds that heal, from the same spells and scripts
        EnemyHarms::LoadDeathStrikes();  // AZ9: the creature kinds whose death harms those near, from the same

        // pathing PA199e: one query, an immutable table before any bot runs; the gather index asks it (PB13g)
        UnreachedSpawns::Load();
        LOG_INFO("server.loading", "Loading gather node index...");
        GatherNodeMgr::instance().Load();
        BotProfileMgr::instance().Load();  // One query for all rows, before any bot logs in; registers its forget
        BotTraitMgr::instance().Load();    // One query for all rows, before any bot logs in; registers its forget
        BotRecordMgr::Instance().Load();   // The bots' record: one query for all rows, before any bot logs in
        BotStores::RegisterForget("record", [](uint32 guid) { BotRecordMgr::Instance().Forget(guid); });
        BotPastMgr::Instance().Load();  // The bots' past (LC20a): one query per table, before any bot logs in
        BotStores::RegisterForget("past", [](uint32 guid) { BotPastMgr::Instance().Forget(guid); });
        BotCircleMgr::Instance().Load();  // Who knew whom (LC20d): one query, after the pasts; registers its forget
        QuestFailRecord::Load();  // The quests the bots gave up: one query before any bot logs in; registers a forget
        DungeonVisits::Load();    // The dungeons the bots finished (WD5d): the same
        EncounterBook::Instance().Load();    // The encounters a person cleared (WPE21): one query before any map runs
        AcquaintanceMgr::Instance().Load();  // One query for all rows, before any map runs
        BotStores::RegisterForget("acquaintance", [](uint32 guid) { AcquaintanceMgr::Instance().ForgetBot(guid); });
        GroupPurposeMgr::Instance().Load();  // The groups' purposes (WS10): one query, before any bot logs in
        BotStores::RegisterForget("group purpose", [](uint32 guid) { GroupPurposeMgr::Instance().ForgetBot(guid); });
        DungeonRunMgr::Instance().Load();  // The runs saved at a stop (WD9c): one query, after the purposes it keys on
        // Assembly's requests (WS12b): from the purposes just loaded, no query of its own
        AssemblyMgr::Instance().Load();
        FriendMgr::Instance().Load();  // The bots' friendships (WS11a): one query, before any bot logs in
        BotStores::RegisterForget("friendship", [](uint32 guid) { FriendMgr::Instance().ForgetBot(guid); });
        GuildBook::Instance().Load();  // The bots' guilds and charters: a few queries, after the core's guilds
        BotStores::RegisterForget("guild book", [](uint32 guid) { GuildBook::Instance().ForgetBot(guid); });
        // What the bots took from their guild's bank: one query; registers its forget
        GuildBankStore::Load();
        PvpCatalogue::Instance().Load();
        PvpTestShop::Instance().Load();  // reads the catalogue
        LoadoutStore::Load();  // The loadout store (WLO4): one query, before any bot logs in; registers its forget
        BotStores::RegisterForget("pvp gear", [](uint32 guid) { PvpTestShop::Instance().ForgetBot(guid); });
        Awareness::LoadGraveSides();  // AW38a: which side may use each grave, one query before any bot dies
        BotProfessionMgr::instance().Load();  // One query for all rows, before any bot logs in; registers its forget
        EarnFeed::Load();                     // The bots' income records (economy EC4): the same
        PlaceFeed::Load();                    // The greedy bots' memory of places (economy EC36b): the same
        WorldPvp::LoadKept();                 // The bots' enthusiasm and killers (WP60): the same
        // The shipped travel graph loads on its own thread and never delays the world; IsReady() tells users
        // Route searches run on the route service's own workers; it refuses requests until the graph is ready
        if (sPlayerbotAIConfig.Enabled)
        {
            TravelGraph::Instance().Start();
            TravelRoute::StartRouteService();
            Planner::StartPlanner();
            Planner::StartPlannerIndexes();  // gathers on this thread, builds on a planner worker
            Planner::LoadNodeTargets();      // QS23: one query per table; built from the quest gather, below
            Planner::StartQuestIndex();      // the same for the quest index
            // On this thread, from the loaded stores; immutable afterwards. Before the upkeep index, whose gather reads
            // which food and water restore something (NE8a)
            ItemUseIndex::Build();
            Planner::StartUpkeepIndex();        // and for the upkeep index
            // The dungeon catalogue (WD5b): one query and the finder's facts now; provisions once the indexes are built
            DungeonCatalog::Load();
            // The outdoor PvP objectives' table against the loaded world (outdoor-pvp-objectives WOP10)
            ObjectiveCatalog::Load();
            ObjectiveTokens::Load();
            // The joiner's dungeon offer worth (WD5d): registered before any planner job, which only reads it
            DungeonOffer::Register();
            AuctionReference::Gather();         // the item templates for the reference table (auction WA2a)
            Planner::StartRecipeIndex();        // and for the recipe index (professions WR3a)
            Planner::StartFishIndex();          // and for the fishing index (professions WR16a)
            Planner::StartFlightMap();          // the flying height maps, read on their own thread
            PlayerbotBridge::StartNameIndex();  // the same: the item and quest names for the what topic
        }

        LOG_INFO("server.loading", "Playerbots World Thread Processor initialized");
    }

    void OnUpdate(uint32 diff) override
    {
        PlayerbotThreadCheck::SetWorldThread();  // Thread checks (Playerbots.DebugThreadChecks) compare against this
        {
            // Playerbots.PerfMonEnabled: one PerfMonitor row per call ("WorldHook ...", totals per world tick), so
            // the pmon dump splits the serial world-thread cost. A stall scope keeps the row: a slow hook names its
            // longest part (StallLog.h)
            StallScope const hookScope("WorldHook total", sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldHook total"));
            // Headless sessions whose login holder is in flight
            TimeHookCall("WorldHook PendingLogins", [] { PlayerbotHolder::UpdatePendingLogins(); });
            // Per-bot packet queues, world thread only
            TimeHookCall("WorldHook UpdateSessions", [] { sRandomPlayerbotMgr.UpdateSessions(); });
            // Where each grouped player is (map chunks MC35): every map has finished, none runs until the next tick
            TimeHookCall("WorldHook GroupPlaces", [] { GroupPlaces::Update(); });
            // A staging player's phase held, its copies placed once it has landed, its try run and ended (awareness-4
            // AU41/AU42); before the test player's update, so a staged death is the stage's (its revive on the spot)
            if (Stage::Any())
                Stage::Update();
            // Headless test player; returns at once when there is none
            TimeHookCall("WorldHook TestPlayer", [diff] { TestPlayerMgr::Instance().Update(diff); });
            // The watch (questing WQ53); returns at once while no bot is watched
            TimeHookCall("WorldHook BotWatch", [diff] { BotWatch::Update(diff); });
            // A player's scene recording that reached thirty minutes is written (awareness-3 AT3b)
            if (Scene::AnyPlayer())
                Scene::UpdatePlayers();
            // The world log's state pass and writer start; returns at once when the world log is off
            TimeHookCall("WorldHook WorldLog", [diff] { WorldLogWriter::Instance().Update(diff); });
            // Bots and players per area for the planner; a timer add between refreshes
            TimeHookCall("WorldHook PlannerCrowding", [diff] { Planner::UpdateCrowding(diff); });
            // The auction price index: a timer add; every PublishSeconds a refresh of the listed auctions
            TimeHookCall("WorldHook AuctionIndex", [diff] { AuctionIndex::Update(diff); });
            // The observed minutes per take (professions WPC13b): a timer add; every 15 s a fade and a publication
            TimeHookCall("WorldHook GatherRates", [diff] { Planner::UpdateGatherRates(diff); });
            // Population quest statistics: a timer add; every 300 s an asynchronous write of the changed cells
            TimeHookCall("WorldHook PlannerQuestStats", [diff] { Planner::UpdateQuestStats(diff); });
            // The quest failure record: a timer add; every 300 s an asynchronous write of the changed rows
            TimeHookCall("WorldHook QuestFailRecord", [diff] { QuestFailRecord::Update(diff); });
            // Opt-in; drains the hook events, writes in batches
            TimeHookCall("WorldHook Acquaintance", [diff] { AcquaintanceMgr::Instance().Update(diff); });
            // The groups' purposes: drains the group hooks; once a second the deadlines of the live purposes
            TimeHookCall("WorldHook GroupPurpose", [diff] { GroupPurposeMgr::Instance().Update(diff); });
            // Dungeon runs across a stop (WD9c): once a second, a pass over the tracked runs (nothing when none)
            TimeHookCall("WorldHook DungeonRun", [diff] { DungeonRunMgr::Instance().Update(diff); });
            // Assembly: the requests whose step time or deadline has come (a heap; nothing when none is due)
            TimeHookCall("WorldHook Assembly", [diff] { AssemblyMgr::Instance().Update(diff); });
            // Questing groups' forming (WS13c): the evaluation jobs' answers (nothing when none waits)
            TimeHookCall("WorldHook QuestGroup", [] { QuestGroupBoard::Instance().Update(); });
            // The bots' friendships: a pass over the groups every group sample, a write every FlushSeconds
            TimeHookCall("WorldHook Friends", [diff] { FriendMgr::Instance().Update(diff); });
            // The guild book: one guild, one charter and a few wishes judged per tick, a write when something changed
            TimeHookCall("WorldHook GuildBook", [] { GuildBook::Instance().Update(); });
            // Loadouts WLO6b: the PvP buy picks, every online random bot once per 300 s, a few per tick
            TimeHookCall("WorldHook LoadoutBuy", [diff] { Loadout::UpdateBuyPicks(diff); });
            // The dungeon catalogue's provisions places: once, when the indexes are built; afterwards one bool
            TimeHookCall("WorldHook DungeonCatalog", [] { DungeonCatalog::TryResolve(); });
            // The outdoor PvP areas as a player there sees them, once a second; the table's ways once at the start
            TimeHookCall("WorldHook Objectives",
                         [diff]
                         {
                             ObjectiveBoard::Update(diff);
                             ObjectiveCatalog::TryResolve();
                         });
            // Opt-in; bot arena team rosters, every UpdateSeconds
            TimeHookCall("WorldHook ArenaTeamFormation", [diff] { ArenaTeamFormation::Instance().Update(diff); });
            // Wintergrasp: a timer add; once a second its invitations and the plans of its sides
            TimeHookCall("WorldHook War", [diff] { WarWatch::Update(diff); });
            // Opt-in PvP test jobs; returns at once when none runs
            TimeHookCall("WorldHook PvpTest", [diff] { PvpTestMgr::Instance().Update(diff); });
            // Opt-in arena team moves; returns at once when none is pending
            TimeHookCall("WorldHook Ladder", [diff] { LadderMgr::Instance().Update(diff); });
            TimeHookCall("WorldHook LadderTeams", [diff] { LadderTeams::Instance().Update(diff); });
            // Main: whole ladder teams kept online; returns at once with any other role
            TimeHookCall("WorldHook KeptTeams", [diff] { KeptTeams::Instance().Update(diff); });
            // Opt-in answers to real players' arena queues; idle without one
            TimeHookCall("WorldHook Matchmaker", [diff] { Matchmaker::Instance().Update(diff); });
            // Deferred PvP gear unwears, opt-in buying; returns at once when idle
            TimeHookCall("WorldHook PvpGear", [diff] { PvpTestShop::Instance().Update(diff); });
            // Queued world-thread operations (arena group formation, PvP gear swaps, ...)
            TimeHookCall("WorldHook Operations", [diff] { PlayerbotWorldThreadProcessor::instance().Update(diff); });
            // Grown skills for logged-in bots outside a fight; returns at once when none is queued
            TimeHookCall("WorldHook SkillGrowth", [] { BotProfileMgr::instance().UpdateGrowth(); });
            // Stuck reports from map threads become the route search's stuck edges; returns at once when idle
            TimeHookCall("WorldHook StuckEdges",
                         []
                         {
                             TravelRoute::StuckBook::Instance().Update(
                                 TravelGraph::Instance(), getMSTime(),
                                 sPlayerbotAIConfig.WorldTravel.StuckAvoidSeconds * IN_MILLISECONDS);
                         });
            // Cached LFG state per bot, read on map threads
            TimeHookCall("WorldHook LfgStates", [diff] { PlayerbotsMgr::instance().RefreshLfgStates(diff); });
            // Persistent bots whose creation is not finished; returns at once when there is none
            TimeHookCall("WorldHook Creations", [] { sRandomPlayerbotMgr.UpdateCreations(); });
            // World thread only; a stall scope of its own, since the manager's tick has timed parts of its own
            {
                StallScope const managerScope("WorldHook UpdateAI",
                                              sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldHook UpdateAI"));
                sRandomPlayerbotMgr.UpdateAI(diff);
            }
        }
    }

    // Runs before the sessions are kicked on server shutdown
    void OnShutdown() override
    {
        RouteCheck::Shutdown();  // a running route check ends; its probe is freed while the maps exist
        Planner::QuestStatsShutdown();                 // the last asynchronous write of the quest statistics
        QuestFailRecord::Shutdown();                   // the same for the quest failure record
        Planner::StopPlanner();                        // joins the planner workers; waiting jobs are dropped
        TravelRoute::RouteService::Instance().Stop();  // joins the route workers; waiting requests are dropped
        TravelGraph::Instance().Shutdown();  // a load still running stops at its next chunk, before the pools close
        Planner::StopFlightMap();            // the same for the flight maps, at their next terrain file
        TestPlayerMgr::Instance().Shutdown();
        // QU4: the bots' logout rows go while the writer still runs; the logouts below find it stopped
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
            WorldLog::WriteLogoutCarry(player);
        GuildBook::Instance().Shutdown();  // the last words of the guild orders write rows too
        WorldLogWriter::Instance().Shutdown();
        AcquaintanceMgr::Instance().Shutdown();
        FriendMgr::Instance().Shutdown();
        // The natural traces end before the writer they share with the pvptest records stops
        NaturalTrace::Shutdown();
        PvpTestMgr::Instance().Shutdown();
        // G0j-b: the lab copies get their own talents back before the bots' logout saves
        if (LabCopyMgr::Instance().Any())
            LabCopyMgr::Instance().UnpinAll();

        LOG_INFO("playerbots", "Logging out all bots...");
        sRandomPlayerbotMgr.LogoutAllBots();
        PlayerbotHolder::ClearPendingLogins();
    }
};

class PlayerBotsBGScript : public BGScript
{
public:
    PlayerBotsBGScript() : BGScript("PlayerBotsBGScript") {}

    // World thread, after all maps
    void OnBattlegroundUpdate(Battleground* bg, uint32 /*diff*/) override { SidePlans::Update(bg); }

    void OnBattlegroundDestroy(Battleground* bg) override { SidePlans::Remove(bg->GetInstanceID()); }

    // Map thread (the harness's timeout: world thread), after the core revived the dead and before it refills the
    // living: the end state of a counting bot (test bench VT6)
    void OnBattlegroundEndReward(Battleground* bg, Player* player, TeamId /*winnerTeam*/) override
    {
        PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
        if (!botAI)
            return;

        auto const score = bg->GetPlayerScores()->find(player->GetGUID().GetCounter());
        if (score != bg->GetPlayerScores()->end())
            botAI->AddPvpTestMissedDeath(score->second->GetDeaths());

        botAI->ReadPvpTestEndState();
    }

    void OnBattlegroundEnd(Battleground* bg, TeamId winnerTeam) override
    {
        SidePlans::End(bg->GetInstanceID());
        MatchLog::OnEnd(bg, winnerTeam);               // Map thread: an arena's record
        BotArenaTeams::QueueMatchEnd(bg, winnerTeam);  // Map thread: the bots' losses in their arena teams
        PvpTestShop::QueueMatchEnd(bg);    // Map thread: a rated arena's players get a buy check on the world thread
        BotProfileMgr::QueueMatchEnd(bg);  // Map thread: the bots' skill growth (Playerbots.Skill.Growth.Enable)
    }

    // Map thread: the PvP build and set go on (queued to the world thread)
    void OnBattlegroundAddPlayer(Battleground* /*bg*/, Player* player) override
    {
        PvpTestShop::QueueGrant(player);  // loadouts WLO7: a ladder bot's set 1 on a test server, before the swap
        Loadout::QueueConverge(player);  // loadouts WLO3: the PvP build and set, before the gates open
    }

    // Map thread: the PvE build and set come back (queued to the world thread)
    void OnBattlegroundRemovePlayerAtLeave(Battleground* bg, Player* player) override
    {
        MatchLog::OnLeave(bg, player);   // Map thread: an arena bot stops counting and keeps its casts
        Loadout::QueueConverge(player);  // loadouts WLO3: the PvE build (the map arrival after the teleport carries it)
    }
};

// Workaround for missing InitEnabledHooksIfNeeded for new BattlefieldScript in ScriptMgr
class PlayerbotsBattlefieldScript : public BattlefieldScript
{
public:
    PlayerbotsBattlefieldScript() : BattlefieldScript("PlayerbotsBattlefieldScript") { }
};

void AddPlayerbotsSecureLoginScripts();
void AddPlayerbotsSelfBotAfkScripts();
void AddPvpTestFightScripts();
void AddWorldPvpScripts();
void AddCcTacticScripts(bool harness);
void AddItemUsableScripts();
void AddSC_Aq40BotScripts();
void AddSC_BlackTempleBotScripts();
void AddSC_HyjalBotScripts();
void AddSC_IcecrownBotScripts();
void AddSC_MagtheridonBotScripts();
void AddSC_RubySanctumBotScripts();
void AddSC_SerpentshrineCavernBotScripts();
void AddSC_TempestKeepBotScripts();
void AddSC_SunwellBotScripts();
void AddSC_randombot_level_mgr();
void AddSC_world_log();
void AddSC_bot_watch();
void AddSC_acquaintance();
void AddSC_match_log();
void AddSC_match_trace();
void AddSC_combat_record();
void AddSC_arena_recruit();
void AddSC_matchmaker();
void AddSC_natural_trace();
void AddSC_population();
void AddSC_config_tables();
void AddSC_auction_index();

void AddPlayerbotsScripts()
{
    new PlayerbotsBattlefieldScript();
    new PlayerbotsDatabaseScript();
    new PlayerbotsPlayerScript();
    new PlayerbotsUnitScript();
    new PlayerbotsMiscScript();
    new PlayerbotsServerScript();
    new PlayerbotsSessionScript();
    new PlayerbotsGlobalScript();
    new PlayerbotsWorldScript();
    new PlayerBotsBGScript();
    AddPlayerbotsSecureLoginScripts();
    AddPlayerbotsSelfBotAfkScripts();
    // CS25b: the PvP harness's hooks only where Playerbots.PvpTest.Enable is on at startup. The config files are
    // loaded by now, PlayerbotAIConfig only later (OnBeforeWorldInitialized): read the option itself.
    bool const pvpTestHooks = sConfigMgr->GetOption<bool>("Playerbots.PvpTest.Enable", false);
    SetPvpTestHooks(pvpTestHooks);
    LOG_INFO("server.loading", "PvpTest harness hooks: {} (Playerbots.PvpTest.Enable = {})",
             pvpTestHooks ? "registered" : "not registered", pvpTestHooks ? 1 : 0);
    if (pvpTestHooks)
        AddPvpTestFightScripts();
    AddWorldPvpScripts();
    AddCcTacticScripts(pvpTestHooks);
    AddBotEventScripts();
    AddItemUsableScripts();
    AddPlayerbotsCommandscripts();
    AddSC_Aq40BotScripts();
    AddSC_BlackTempleBotScripts();
    AddSC_HyjalBotScripts();
    AddSC_IcecrownBotScripts();
    AddSC_MagtheridonBotScripts();
    AddSC_RubySanctumBotScripts();
    AddSC_SerpentshrineCavernBotScripts();
    AddSC_TempestKeepBotScripts();
    AddSC_SunwellBotScripts();
    AddSC_randombot_level_mgr();
    AddSC_world_log();
    AddSC_bot_watch();
    AddSC_acquaintance();
    AddSC_group_purpose();
    AddSC_match_log();
    AddSC_match_trace();
    AddSC_combat_record();
    AddSC_arena_recruit();
    AddSC_matchmaker();
    AddSC_natural_trace();
    AddSC_population();
    AddSC_config_tables();
    AddSC_auction_index();
}
