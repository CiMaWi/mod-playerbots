/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <list>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "AcquaintanceMgr.h"
#include "ArenaOnlyConfig.h"
#include "ArenaRecruit.h"
#include "ArenaTeamFormation.h"
#include "AssemblyMgr.h"
#include "AuctionFixture.h"
#include "AuctionIndex.h"
#include "AuctionReference.h"
#include "AuctionVisit.h"
#include "Awareness.h"
#include "AwarenessRedirect.h"
#include "AwarenessWalk.h"
#include "BankCommands.h"
#include "BattleGroundTactics.h"
#include "BotKind.h"
#include "BotPastMgr.h"
#include "BotProfessionMgr.h"
#include "BotProfileMgr.h"
#include "BotRecordMgr.h"
#include "BotTraitMgr.h"
#include "BotWatch.h"
#include "BridgeAbilities.h"
#include "BridgeBotFacts.h"
#include "BridgeBotState.h"
#include "BridgeBotTraits.h"
#include "CellImpl.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CombatNames.h"
#include "ConditionMgr.h"
#include "ConfigTables.h"
#include "CraftCommands.h"
#include "DBCStores.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonRunMgr.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "FightListValue.h"
#include "Fixture.h"
#include "FriendMgr.h"
#include "GearSweep.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupPurposeMgr.h"
#include "GuildTaskMgr.h"
#include "ItemFightCommands.h"
#include "ItemUseCommands.h"
#include "LFGMgr.h"
#include "LabCopies.h"
#include "LadderMgr.h"
#include "LightweightPerf.h"
#include "Loadout.h"
#include "MailCommands.h"
#include "MapMgr.h"
#include "MatchLog.h"
#include "MatchTrace.h"
#include "Matchmaker.h"
#include "Metric.h"
#include "MoveSplineInit.h"
#include "NaturalTrace.h"
#include "NewRpgAction.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "Opcodes.h"
#include "PerfMonitor.h"
#include "PlannerService.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotMgr.h"
#include "Population.h"
#include "PvpFlag.h"
#include "PvpThreat.h"
#include "PvpGearMgr.h"
#include "PvpTest.h"
#include "QuestGroupBoard.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "RouteCheck.h"
#include "RouteCheckOutdoor.h"
#include "RouteCheckStops.h"
#include "RouteCheckTargets.h"
#include "RouteCheckVessel.h"
#include "RouteQuery.h"
#include "Scene.h"
#include "ScriptMgr.h"
#include "SpecTableStrategy.h"
#include "Stage.h"
#include "Steering.h"
#include "StepTrace.h"
#include "StrengthBuy.h"
#include "StrengthRead.h"
#include "StringConvert.h"
#include "Tactics.h"
#include "TestConstraintStates.h"
#include "TestConstraints.h"
#include "TestOrderStatus.h"
#include "TestOrders.h"
#include "TestPlayer.h"
#include "ThreadCheck.h"
#include "Tokenize.h"
#include "Transport.h"
#include "TransportMgr.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelPlaces.h"
#include "WorldLog.h"
#include "WorldLogBotState.h"
#include "WorldPacket.h"
#include "WorldPvp.h"
#include "WorldSession.h"

using namespace Acore::ChatCommands;

// `route move`'s jump (PA170 tests): a player's run speed across, a small rise (the core's MoveJump arc)
constexpr float ROUTE_MOVE_JUMP_SPEED = 7.0f;
constexpr float ROUTE_MOVE_JUMP_RISE = 4.0f;

class playerbots_commandscript : public CommandScript
{
public:
    playerbots_commandscript() : CommandScript("playerbots_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable playerbotsDebugCommandTable = {
            {"bg", HandleDebugBGCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsAccountCommandTable = {
            {"setKey", HandleSetSecurityKeyCommand, SEC_PLAYER, Console::No},
            {"link", HandleLinkAccountCommand, SEC_PLAYER, Console::No},
            {"linkedAccounts", HandleViewLinkedAccountsCommand, SEC_PLAYER, Console::No},
            {"unlink", HandleUnlinkAccountCommand, SEC_PLAYER, Console::No},
        };

        static ChatCommandTable playerbotsTestPlayerCommandTable = {
            {"login", TestPlayerMgr::HandleLoginCommand, SEC_GAMEMASTER, Console::Yes},
            {"route", TestPlayerMgr::HandleRouteCommand, SEC_GAMEMASTER, Console::Yes},
            {"walk", TestPlayerMgr::HandleWalkCommand, SEC_GAMEMASTER, Console::Yes},
            {"logout", TestPlayerMgr::HandleLogoutCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", TestPlayerMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"whisper", TestPlayerMgr::HandleWhisperCommand, SEC_GAMEMASTER, Console::Yes},
            {"party", TestPlayerMgr::HandlePartyCommand, SEC_GAMEMASTER, Console::Yes},
            {"group", TestPlayerMgr::HandleGroupCommand, SEC_GAMEMASTER, Console::Yes},
            {"invite", TestPlayerMgr::HandleInviteCommand, SEC_GAMEMASTER, Console::Yes},
            {"leave", TestPlayerMgr::HandleLeaveCommand, SEC_GAMEMASTER, Console::Yes},
            {"decline", TestPlayerMgr::HandleDeclineCommand, SEC_GAMEMASTER, Console::Yes},
            {"wish", TestPlayerMgr::HandleWishCommand, SEC_GAMEMASTER, Console::Yes},
            {"join", TestPlayerMgr::HandleJoinCommand, SEC_GAMEMASTER, Console::Yes},
            {"take", TestPlayerMgr::HandleTakeCommand, SEC_GAMEMASTER, Console::Yes},
            {"aim", TestPlayerMgr::HandleAimCommand, SEC_GAMEMASTER, Console::Yes},
            {"follow", TestPlayerMgr::HandleFollowCommand, SEC_GAMEMASTER, Console::Yes},
            {"quest", TestPlayerMgr::HandleQuestCommand, SEC_GAMEMASTER, Console::Yes},
            {"accept", TestPlayerMgr::HandleAcceptCommand, SEC_GAMEMASTER, Console::Yes},
            {"attack", TestPlayerMgr::HandleAttackCommand, SEC_GAMEMASTER, Console::Yes},
            {"arenaqueue", TestPlayerMgr::HandleArenaQueueCommand, SEC_GAMEMASTER, Console::Yes},
            {"readycheck", TestPlayerMgr::HandleReadyCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"readyanswer", TestPlayerMgr::HandleReadyAnswerCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsPvpTestPlanCommandTable = {
            {"start", PvpTestMgr::HandlePlanStartCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", PvpTestMgr::HandlePlanStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"stop", PvpTestMgr::HandlePlanStopCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsPvpTestCommandTable = {
            {"arena", PvpTestMgr::HandleArenaCommand, SEC_GAMEMASTER, Console::Yes},
            {"duel", PvpTestMgr::HandleDuelCommand, SEC_GAMEMASTER, Console::Yes},
            {"brawl", PvpTestMgr::HandleBrawlCommand, SEC_GAMEMASTER, Console::Yes},
            {"pillars", PvpTestMgr::HandlePillarsCommand, SEC_GAMEMASTER, Console::Yes},
            {"plan", playerbotsPvpTestPlanCommandTable},
            {"status", PvpTestMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"stop", PvpTestMgr::HandleStopCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsArenaCommandTable = {
            {"resetratings", HandleArenaResetRatingsCommand, SEC_GAMEMASTER, Console::Yes},
            {"teams", ArenaTeamFormation::HandleTeamsCommand, SEC_GAMEMASTER, Console::Yes},
            {"comps", ArenaTeamFormation::HandleCompsCommand, SEC_GAMEMASTER, Console::Yes},
            {"recruit", ArenaRecruit::HandleRecruitCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsLadderPoolCommandTable = {
            {"status", LadderMgr::HandlePoolStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"build", LadderMgr::HandlePoolBuildCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", LadderMgr::HandlePoolSelftestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsLadderMatchmakerCommandTable = {
            {"status", Matchmaker::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"candidates", Matchmaker::HandleCandidatesCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", Matchmaker::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsLadderCommandTable = {
            {"depart", LadderMgr::HandleDepartCommand, SEC_GAMEMASTER, Console::Yes},
            {"arrive", LadderMgr::HandleArriveCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", LadderMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"teams", LadderMgr::HandleTeamsCommand, SEC_GAMEMASTER, Console::Yes},
            {"pin", LadderMgr::HandlePinCommand, SEC_GAMEMASTER, Console::Yes},
            {"drain", LadderMgr::HandleDrainCommand, SEC_GAMEMASTER, Console::Yes},
            {"undrain", LadderMgr::HandleUndrainCommand, SEC_GAMEMASTER, Console::Yes},
            {"pool", playerbotsLadderPoolCommandTable},
            {"matchmaker", playerbotsLadderMatchmakerCommandTable},
        };

        static ChatCommandTable playerbotsPvpGearCommandTable = {
            {"reset", PvpGearMgr::HandleResetCommand, SEC_GAMEMASTER, Console::Yes},
            {"show", PvpGearMgr::HandleShowCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", PvpGearMgr::HandleCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", PvpGearMgr::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", PvpGearMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"stats", PvpGearMgr::HandleStatsCommand, SEC_GAMEMASTER, Console::Yes},
            {"grant", PvpGearMgr::HandleGrantCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsMatchLogCommandTable = {
            {"status", MatchLog::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", MatchLog::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"traceselftest", MatchTrace::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsTacticsCoverCommandTable = {
            {"scan", TacticCommands::HandleCoverCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsTacticsJumpCommandTable = {
            {"scan", TacticCommands::HandleJumpScanCommand, SEC_GAMEMASTER, Console::Yes},
            {"test", TacticCommands::HandleJumpTestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsTacticsCommandTable = {
            {"show", TacticCommands::HandleShowCommand, SEC_GAMEMASTER, Console::Yes},
            {"stats", TacticCommands::HandleStatsCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", TacticCommands::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"cover", playerbotsTacticsCoverCommandTable},
            {"jump", playerbotsTacticsJumpCommandTable},
        };

        static ChatCommandTable playerbotsAttributesCommandTable = {
            {"pin", LabCopyMgr::HandlePinCommand, SEC_GAMEMASTER, Console::Yes},
            {"unpin", LabCopyMgr::HandleUnpinCommand, SEC_GAMEMASTER, Console::Yes},
            {"show", LabCopyMgr::HandleShowCommand, SEC_GAMEMASTER, Console::Yes},
            {"reapply", LabCopyMgr::HandleReapplyCommand, SEC_GAMEMASTER, Console::Yes},
            {"logout", LabCopyMgr::HandleLogoutCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsArenaOnlyCommandTable = {
            {"status", RandomPlayerbotMgr::HandleArenaOnlyStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", RandomPlayerbotMgr::HandleArenaOnlySelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"kill", HandleArenaOnlyKillCommand, SEC_GAMEMASTER, Console::Yes},
            {"botstate", HandleArenaOnlyBotStateCommand, SEC_GAMEMASTER, Console::Yes},
            {"force", RandomPlayerbotMgr::HandleArenaOnlyForceCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsNaturalCommandTable = {
            {"trace", NaturalTrace::HandleTraceCommand, SEC_GAMEMASTER, Console::Yes},
            {"sample", NaturalTrace::HandleSampleCommand, SEC_GAMEMASTER, Console::Yes},
            {"organic", NaturalTrace::HandleOrganicCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", NaturalTrace::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", NaturalTrace::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsPopulationCommandTable = {
            {"status", Population::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"resize", Population::HandleResizeCommand, SEC_CONSOLE, Console::Yes},
            {"retire", Population::HandleRetireCommand, SEC_CONSOLE, Console::Yes},
        };

        static ChatCommandTable playerbotsRouteCheckCommandTable = {
            {"links", RouteCheck::HandleLinksCommand, SEC_PLAYER, Console::Yes},
            {"outdoor", RouteCheckOutdoor::HandleOutdoorCommand, SEC_GAMEMASTER, Console::Yes},
            {"pairs", RouteCheck::HandlePairsCommand, SEC_GAMEMASTER, Console::Yes},
            {"stops", RouteCheckStops::HandleStopsCommand, SEC_PLAYER, Console::Yes},
            {"targets", RouteCheckTargets::HandleTargetsCommand, SEC_GAMEMASTER, Console::Yes},
            {"vessel", RouteCheckVessel::HandleVesselCommand, SEC_PLAYER, Console::Yes},
        };

        static ChatCommandTable playerbotsRouteCommandTable = {
            {"status", TravelGraph::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", TravelGraph::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"go", HandleRouteGoCommand, SEC_GAMEMASTER, Console::Yes},
            {"corner", HandleRouteCornerCommand, SEC_GAMEMASTER, Console::Yes},
            {"move", HandleRouteMoveCommand, SEC_GAMEMASTER, Console::Yes},
            {"stop", HandleRouteStopCommand, SEC_GAMEMASTER, Console::Yes},
            {"transport", HandleRouteTransportCommand, SEC_GAMEMASTER, Console::Yes},
            {"hold", HandleRouteHoldCommand, SEC_GAMEMASTER, Console::Yes},
            {"relog", HandleRouteRelogCommand, SEC_GAMEMASTER, Console::Yes},
            {"probe", HandleRouteProbeCommand, SEC_GAMEMASTER, Console::Yes},
            {"clearevent", HandleRouteClearEventCommand, SEC_GAMEMASTER, Console::Yes},
            {"release", HandleRouteReleaseCommand, SEC_GAMEMASTER, Console::Yes},
            {"constraint", HandleRouteConstraintCommand, SEC_GAMEMASTER, Console::Yes},
            {"crew", HandleRouteCrewCommand, SEC_GAMEMASTER, Console::Yes},
            {"constraints", HandleRouteConstraintsCommand, SEC_PLAYER, Console::Yes},
            {"aboard", HandleRouteAboardCommand, SEC_GAMEMASTER, Console::Yes},
            {"quest", HandleRouteQuestCommand, SEC_GAMEMASTER, Console::Yes},
            {"questlog", HandleRouteQuestLogCommand, SEC_GAMEMASTER, Console::Yes},
            {"stopfight", HandleRouteStopFightCommand, SEC_GAMEMASTER, Console::Yes},
            {"creditcost", HandleRouteCreditCostCommand, SEC_GAMEMASTER, Console::Yes},
            {"field", HandleRouteFieldCommand, SEC_GAMEMASTER, Console::Yes},
            {"remember", HandleRouteRememberCommand, SEC_GAMEMASTER, Console::Yes},
            {"way", HandleRouteWayCommand, SEC_GAMEMASTER, Console::Yes},
            {"start", HandleRouteStartCommand, SEC_GAMEMASTER, Console::Yes},
            {"flush", HandleRouteFlushCommand, SEC_GAMEMASTER, Console::Yes},
            {"sight", HandleRouteSightCommand, SEC_GAMEMASTER, Console::Yes},
            {"links", HandleRouteLinksCommand, SEC_PLAYER, Console::Yes},
            {"query", RouteQuery::HandleCommand, SEC_PLAYER, Console::Yes},
            {"check", playerbotsRouteCheckCommandTable},
        };

        static ChatCommandTable playerbotsPlannerCommandTable = {
            {"status", Planner::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"selftest", Planner::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"indexes", Planner::HandleIndexesCommand, SEC_GAMEMASTER, Console::Yes},
            {"hub", Planner::HandleHubCommand, SEC_GAMEMASTER, Console::Yes},
            {"service", Planner::HandleServiceCommand, SEC_GAMEMASTER, Console::Yes},
            {"crowd", Planner::HandleCrowdCommand, SEC_GAMEMASTER, Console::Yes},
            {"quest", Planner::HandleQuestCommand, SEC_GAMEMASTER, Console::Yes},
            {"questuse", Planner::HandleQuestUseCommand, SEC_PLAYER, Console::Yes},
            {"capability", Planner::HandleCapabilityCommand, SEC_PLAYER, Console::Yes},
            {"classquests", Planner::HandleClassQuestsCommand, SEC_PLAYER, Console::Yes},
            {"sources", Planner::HandleSourcesCommand, SEC_PLAYER, Console::Yes},
            {"places", Planner::HandlePlacesCommand, SEC_PLAYER, Console::Yes},
            {"needs", Planner::HandleNeedsCommand, SEC_GAMEMASTER, Console::Yes},
            {"pet", Planner::HandlePetCommand, SEC_GAMEMASTER, Console::Yes},
            {"goals", Planner::HandleGoalsCommand, SEC_GAMEMASTER, Console::Yes},
            {"goal", Planner::HandleGoalCommand, SEC_GAMEMASTER, Console::Yes},
            {"benchfixture", Planner::HandleBenchFixtureCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsFieldsCommandTable = {
            {"status", Planner::HandleFieldsStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"at", Planner::HandleFieldsAtCommand, SEC_PLAYER, Console::Yes},
            {"dump", Planner::HandleFieldsDumpCommand, SEC_GAMEMASTER, Console::Yes},
            {"census", Planner::HandleFieldsCensusCommand, SEC_PLAYER, Console::Yes},
        };

        static ChatCommandTable playerbotsMailCommandTable = {
            {"status", BankMail::HandleMailStatusCommand, SEC_PLAYER, Console::Yes},
            {"visit", BankMail::HandleMailVisitCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsBankCommandTable = {
            {"status", BankMail::HandleBankStatusCommand, SEC_PLAYER, Console::Yes},
            {"visit", BankMail::HandleBankVisitCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Test commands that make a bot cast (professions WR7): GM only, the counters line too
        static ChatCommandTable playerbotsCraftCommandTable = {
            {"visit", BankMail::HandleCraftVisitCommand, SEC_GAMEMASTER, Console::Yes},
            {"process", BankMail::HandleCraftProcessCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsWorldLogCommandTable = {
            {"selftest", WorldLog::HandleSelftestCommand, SEC_GAMEMASTER, Console::Yes},
            {"case", WorldLog::HandleCaseCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", WorldLog::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // World PvP (WP23): enthusiasm shows a bot's value and thresholds and sets the value. list (VW5): who is in a
        // bot's fight, with the names of players around it, so it is for game masters. flag (WP58): the bot's PvP flag
        // and why; it also raises the flag for a test, and the bot's own choice (WP59). threats (WP66): which enemy
        // players around the bot it keeps away from
        static ChatCommandTable playerbotsFightCommandTable = {
            {"enthusiasm", HandleFightEnthusiasmCommand, SEC_GAMEMASTER, Console::Yes},
            {"list", HandleFightListCommand, SEC_GAMEMASTER, Console::Yes},
            {"flag", HandleFightFlagCommand, SEC_GAMEMASTER, Console::Yes},
            {"threats", HandleFightThreatsCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Awareness AW3: a bot's picture (look), a test's check of it and the counters (stats). look and check show
        // what stands around any bot, players of the other faction too, so they are for game masters
        static ChatCommandTable playerbotsAwCommandTable = {
            {"look", HandleAwLookCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", HandleAwCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"stats", HandleAwStatsCommand, SEC_PLAYER, Console::Yes},
            {"judge", HandleAwJudgeCommand, SEC_GAMEMASTER, Console::Yes},
            {"safe", HandleAwSafeCommand, SEC_GAMEMASTER, Console::Yes},
            {"danger", HandleAwDangerCommand, SEC_PLAYER, Console::Yes},
            {"way", HandleAwWayCommand, SEC_GAMEMASTER, Console::Yes},
            {"ways", HandleAwWaysCommand, SEC_GAMEMASTER, Console::Yes},
            {"term", HandleAwTermCommand, SEC_GAMEMASTER, Console::Yes},
            {"walk", HandleAwWalkCommand, SEC_GAMEMASTER, Console::Yes},
            {"redirect", HandleAwRedirectCommand, SEC_GAMEMASTER, Console::Yes},
            {"steer", HandleAwSteerCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Combat foundation CF4: the names no strategy, trigger or action resolves, per class (read-only)
        static ChatCommandTable playerbotsCombatCommandTable = {
            {"names", CombatNames::HandleNamesCommand, SEC_PLAYER, Console::Yes},
            {"table", SpecTableView::HandleTableCommand, SEC_PLAYER, Console::Yes},
            {"mark", HandleCombatMarkCommand, SEC_PLAYER, Console::Yes},
            {"step", HandleCombatStepCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Living conversation LC8: what the conversation bridge reads of a bot (LC9 adds facts; learnflight is the
        // record test's fixture, LC6; LC18g's sides: every town's and service NPC's side, Planner::HandleSidesCommand)
        static ChatCommandTable playerbotsBridgeCommandTable = {
            {"state", HandleBridgeStateCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", HandleBridgeCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"facts", HandleBridgeFactsCommand, SEC_GAMEMASTER, Console::Yes},
            {"traits", HandleBridgeTraitsCommand, SEC_GAMEMASTER, Console::Yes},
            {"learnflight", HandleBridgeLearnFlightCommand, SEC_GAMEMASTER, Console::Yes},
            {"sides", Planner::HandleSidesCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Item use WI2c: the index census, one record and the dump (read only); WI3: a test's use order; WI8a: the
        // test's Ahead of a bot; WI9a: a bot's demand (read only)
        static ChatCommandTable playerbotsItemCommandTable = {
            {"census", ItemUse::HandleCensusCommand, SEC_PLAYER, Console::Yes},
            {"info", ItemUse::HandleInfoCommand, SEC_PLAYER, Console::Yes},
            {"dump", ItemUse::HandleDumpCommand, SEC_PLAYER, Console::Yes},
            {"use", ItemUse::HandleUseCommand, SEC_GAMEMASTER, Console::Yes},
            {"ahead", ItemUse::HandleAheadCommand, SEC_GAMEMASTER, Console::Yes},
            {"demand", ItemUse::HandleDemandCommand, SEC_PLAYER, Console::Yes},
            {"items", ItemUse::HandleItemsCommand, SEC_PLAYER, Console::Yes},
            {"usable", ItemUse::HandleUsableCommand, SEC_GAMEMASTER, Console::Yes},
            {"spend", ItemUse::HandleSpendCommand, SEC_PLAYER, Console::Yes},
        };

        // Auction WA1b: an item's entry in the price index (read only); WA1c: the test fixture's verbs; WA2a: an
        // item's reference value (read only)
        static ChatCommandTable playerbotsAuctionCommandTable = {
            {"index", AuctionIndex::HandleIndexCommand, SEC_PLAYER, Console::Yes},
            {"ref", AuctionReference::HandleRefCommand, SEC_PLAYER, Console::Yes},
            {"fixture", AuctionFixture::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"visit", BankMail::HandleAuctionVisitCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Gear WG1: the upgrade rule's answers over real items and its invariant counts (read only)
        static ChatCommandTable playerbotsGearCommandTable = {
            {"sweep", GearSweep::HandleSweepCommand, SEC_PLAYER, Console::Yes},
        };

        // "next" is the player's own (the login watch, GP38); the rest names the command's bot for every player
        static ChatCommandTable playerbotsWatchCommandTable = {
            {"next", BotWatch::HandleNextCommand, SEC_PLAYER, Console::Yes},
            // Pathing-2 PB31: a bot's place at each update and the moves a client is sent for it, to a file
            {"steps", StepTrace::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"", BotWatch::HandleCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Groups and guilds WS10: the bot-led groups and their purposes. list and check read; a purpose's set and end
        // change the world
        static ChatCommandTable playerbotsGroupPurposeCommandTable = {
            {"end", GroupPurposeMgr::HandlePurposeEndCommand, SEC_GAMEMASTER, Console::Yes},
            {"", GroupPurposeMgr::HandlePurposeCommand, SEC_GAMEMASTER, Console::Yes},
        };

        // Show and check are read-only; set changes the world
        static ChatCommandTable playerbotsFriendsCommandTable = {
            {"set", FriendMgr::HandleSetCommand, SEC_GAMEMASTER, Console::Yes},
            {"check", FriendMgr::HandleCheckCommand, SEC_PLAYER, Console::Yes},
            {"", FriendMgr::HandleListCommand, SEC_PLAYER, Console::Yes},
        };

        // Groups and guilds WS12b: a bot's request for members; want changes the world, list reads
        static ChatCommandTable playerbotsAssemblyCommandTable = {
            {"want", AssemblyMgr::HandleWantCommand, SEC_GAMEMASTER, Console::Yes},
            {"list", AssemblyMgr::HandleListCommand, SEC_PLAYER, Console::Yes},
        };

        // Groups and guilds WS13a: questing groups; form changes the world, list reads
        static ChatCommandTable playerbotsQuestGroupCommandTable = {
            {"form", QuestGroupBoard::HandleFormCommand, SEC_GAMEMASTER, Console::Yes},
            {"list", QuestGroupBoard::HandleListCommand, SEC_PLAYER, Console::Yes},
            {"check", QuestGroupBoard::HandleCheckCommand, SEC_PLAYER, Console::Yes},
        };

        static ChatCommandTable playerbotsGroupCommandTable = {
            {"list", GroupPurposeMgr::HandleListCommand, SEC_PLAYER, Console::Yes},
            {"check", GroupPurposeMgr::HandleCheckCommand, SEC_PLAYER, Console::Yes},
            {"show", QuestGroupBoard::HandleShowCommand, SEC_PLAYER, Console::Yes},
            {"purpose", playerbotsGroupPurposeCommandTable},
        };

        // Dungeons WD5b: the dungeon catalogue (read only); WD5e-ii: want, a bot's own request (changes the world);
        // WD9c: prepare a stop (changes the world), the runs (read only)
        static ChatCommandTable playerbotsDungeonCommandTable = {
            {"catalogue", DungeonCatalog::HandleCatalogueCommand, SEC_PLAYER, Console::Yes},
            {"want", DungeonAsk::HandleWantCommand, SEC_GAMEMASTER, Console::Yes},
            {"prepare", DungeonRunMgr::HandlePrepareCommand, SEC_GAMEMASTER, Console::Yes},
            {"runs", DungeonRunMgr::HandleRunsCommand, SEC_PLAYER, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"bot", HandlePlayerbotCommand, SEC_PLAYER, Console::No},
            {"exec", HandleExecCommand, SEC_GAMEMASTER, Console::Yes},
            {"inspect", HandleInspectCommand, SEC_GAMEMASTER, Console::Yes},
            {"gtask", HandleGuildTaskCommand, SEC_GAMEMASTER, Console::Yes},
            {"config", HandleConfigCommand, SEC_GAMEMASTER, Console::Yes},
            {"pmon", HandlePerfMonCommand, SEC_GAMEMASTER, Console::Yes},
            {"tickperf", HandleTickPerfCommand, SEC_PLAYER, Console::Yes},
            {"rndbot", HandleRandomPlayerbotCommand, SEC_GAMEMASTER, Console::Yes},
            {"skill", BotProfileMgr::HandleSkillCommand, SEC_GAMEMASTER, Console::Yes},
            {"traits", BotTraitMgr::HandleTraitsCommand, SEC_GAMEMASTER, Console::Yes},
            // Shows are read-only; set and reroll check for a game master themselves
            {"professions", BotProfessionMgr::HandleProfessionsCommand, SEC_PLAYER, Console::Yes},
            {"record", BotRecordMgr::HandleRecordCommand, SEC_GAMEMASTER, Console::Yes},
            {"carry", HandleCarryCommand, SEC_PLAYER, Console::Yes},
            {"strength", HandleStrengthCommand, SEC_PLAYER, Console::Yes},
            {"past", BotPastMgr::HandlePastCommand, SEC_GAMEMASTER, Console::Yes},
            {"acquaintances", AcquaintanceMgr::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"friends", playerbotsFriendsCommandTable},
            {"debug", playerbotsDebugCommandTable},
            {"account", playerbotsAccountCommandTable},
            {"testplayer", playerbotsTestPlayerCommandTable},
            {"pvptest", playerbotsPvpTestCommandTable},
            {"arena", playerbotsArenaCommandTable},
            {"ladder", playerbotsLadderCommandTable},
            {"gear", playerbotsGearCommandTable},
            {"pvpgear", playerbotsPvpGearCommandTable},
            {"matchlog", playerbotsMatchLogCommandTable},
            {"tactics", playerbotsTacticsCommandTable},
            {"attributes", playerbotsAttributesCommandTable},
            {"arenaonly", playerbotsArenaOnlyCommandTable},
            {"natural", playerbotsNaturalCommandTable},
            {"population", playerbotsPopulationCommandTable},
            {"route", playerbotsRouteCommandTable},
            {"planner", playerbotsPlannerCommandTable},
            {"fields", playerbotsFieldsCommandTable},
            {"mail", playerbotsMailCommandTable},
            {"bank", playerbotsBankCommandTable},
            {"craft", playerbotsCraftCommandTable},
            {"worldlog", playerbotsWorldLogCommandTable},
            {"fight", playerbotsFightCommandTable},
            {"aw", playerbotsAwCommandTable},
            {"combat", playerbotsCombatCommandTable},
            {"fixture", Fixture::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            // Loadouts WLO1b: a bot's talent groups (read only)
            {"loadout", Loadout::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"watch", playerbotsWatchCommandTable},
            // Awareness-3 AT3b: a player's own scene recording (only reads the player and the world)
            {"scene", Scene::HandleCommand, SEC_PLAYER, Console::Yes},
            // Awareness-4 AU41: a player put into a recorded scene's moment (it changes the player: a cheat)
            {"stage", Stage::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"bridge", playerbotsBridgeCommandTable},
            {"item", playerbotsItemCommandTable},
            {"auction", playerbotsAuctionCommandTable},
            {"group", playerbotsGroupCommandTable},
            {"assembly", playerbotsAssemblyCommandTable},
            {"dungeon", playerbotsDungeonCommandTable},
            {"qgroup", playerbotsQuestGroupCommandTable},
            // Outdoor PvP objectives WOP11: the areas as a player there sees them (read only)
            {"objectives", ObjectiveBoard::HandleCommand, SEC_PLAYER, Console::Yes},
            // Groups and guilds WS11b: the online random bots of a zone (read only)
            {"who", Planner::HandleWhoCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable wlogCommandTable = {
            {"mark", WorldLog::HandleMarkCommand, SEC_PLAYER, Console::No},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
            {"wlog", wlogCommandTable},
        };

        return commandTable;
    }

    // playerbots config [prefix]: the config table rows under the prefix with their values (CS22b)
    static bool HandleConfigCommand(ChatHandler* handler, char const* args)
    {
        std::string prefix = args ? args : "";
        prefix.erase(0, prefix.find_first_not_of(" 	"));
        prefix.erase(prefix.find_last_not_of(" 	") + 1);
        PrintConfigTables(handler, prefix);
        return true;
    }

    static bool HandleTickPerfCommand(ChatHandler* handler, char const* args)
    {
        if (handler->GetSession() || !PlayerbotThreadCheck::IsWorldThread())
        {
            handler->SendSysMessage("Tick performance snapshots require the world-thread console");
            return false;
        }
        std::string_view const command(args ? args : "");
        if (command != "reset" && command != "take")
            return false;

        handler->PSendSysMessage("TICKPERF {}", LightweightPerf::Snapshot(command == "reset", sMetric->IsEnabled()));
        // The picture's reads and rebuilds since the last reset (module counters; the core meter has no module row)
        handler->SendSysMessage(Awareness::MeterLine(command == "reset"));
        return true;
    }

    static bool HandlePlayerbotCommand(ChatHandler* handler, char const* args)
    {
        return PlayerbotMgr::HandlePlayerbotMgrCommand(handler, args);
    }

    // Sends its own error so the core does not append its generic help text.
    static PlayerbotAI* GetOnlineBotAI(ChatHandler* handler, PlayerIdentifier const& target)
    {
        Player* player = target.GetConnectedPlayer();
        PlayerbotAI* botAI = player ? PlayerbotsMgr::instance().GetPlayerbotAI(player) : nullptr;
        if (!botAI)
            handler->SendErrorMessage("{} is not an online bot", target.GetName());
        return botAI;
    }

    // The world log's Carry row of a bot now (questing QU4): it only logs
    static bool HandleCarryCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        if (!WorldLog::Active() || IsSelfBot(botAI->GetBot()))
        {
            handler->SendErrorMessage("no carry row: the world log is off, or this is a selfbot");
            return false;
        }

        WorldLog::WriteCarry(botAI->GetBot(), EventLog::CARRY_ASK);
        handler->PSendSysMessage("{}: carry row written", target.GetName());
        return true;
    }

    static char const* StrengthLevelWord(Strength::PartLevel level)
    {
        switch (level)
        {
            case Strength::PartLevel::Behind:
                return "behind";
            case Strength::PartLevel::FarBehind:
                return "far behind";
            default:
                return "fine";
        }
    }

    // A bot's lag behind its level (strength SG3, StrengthRules.h): each part's lag and level, then each counted slot's
    // item level, lag and weight, and the typical upgrade's price the buy trip reads (SG7). It reads only. SG7, a
    // test's `checkpoint`: a checkpoint's strength choice is due and a plan is asked (Planner::StrengthCheckpoint); it
    // forces a planner moment, so game masters only (WPC29: `session`, the same for the session's choice only). SG8, a
    // test's `age <minutes>`: the earning under way started that
    // much earlier, so its bound passes without the wait (Planner::StrengthAge); game masters only
    static bool HandleStrengthCommand(ChatHandler* handler, PlayerIdentifier target, Optional<std::string_view> word,
                                      Optional<uint32> minutes)
    {
        bool const age = word && *word == "age";
        bool const session = word && *word == "session";
        if ((word && *word != "checkpoint" && !age && !session) || (age && !minutes))
        {
            handler->SendErrorMessage("usage: playerbots strength <bot> [checkpoint | session | age <minutes>]");
            return false;
        }
        if (word && handler->GetSession() && handler->GetSession()->GetSecurity() < SEC_GAMEMASTER)
        {
            handler->SendErrorMessage("playerbots strength <bot> checkpoint, session or age: game masters only");
            return false;
        }
        static constexpr std::array<char const*, Strength::EQUIPMENT_SLOTS> SLOT_NAMES = {
            "head", "neck",      "shoulders", "shirt",    "chest",    "waist",     "legs",
            "feet", "wrists",    "hands",     "finger 1", "finger 2", "trinket 1", "trinket 2",
            "back", "main hand", "off hand",  "ranged",   "tabard"};
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        Player* bot = botAI->GetBot();
        if (age)
        {
            if (!Planner::StrengthAge(botAI, static_cast<float>(*minutes)))
            {
                handler->PSendSysMessage("{}: no earning under way", target.GetName());
                return false;
            }
            handler->PSendSysMessage("{}: the earning started {} minutes earlier", target.GetName(), *minutes);
            return true;
        }
        if (session)  // profession coverage WPC29: a checkpoint's session choice only
        {
            Planner::SessionCheckpoint(botAI);
            handler->PSendSysMessage("{}: session checkpoint set, a plan asked", target.GetName());
            return true;
        }
        if (word)
        {
            Planner::StrengthCheckpoint(botAI);
            handler->PSendSysMessage("{}: strength checkpoint set, a plan asked", target.GetName());
            return true;
        }
        Strength::Reading const reading = Strength::ReadNow(bot, botAI);
        Strength::Parts const& parts = reading.parts;
        uint32 const tenths = Strength::GearTenths(parts);
        handler->PSendSysMessage(
            "{}: level {}; gear lag {}.{} over {} slots ({}); training lag {}, {} waiting ({}); "
            "riding lag {}, rank level {} ({}){}",
            target.GetName(), parts.level, tenths / 10, tenths % 10, reading.slotsCounted,
            StrengthLevelWord(Strength::LevelOf(Strength::Part::Gear, parts)), parts.trainLag, parts.trainWaiting,
            StrengthLevelWord(Strength::LevelOf(Strength::Part::Training, parts)), Strength::RidingLag(parts),
            parts.rideRankLevel, StrengthLevelWord(Strength::LevelOf(Strength::Part::Riding, parts)),
            reading.needsRead ? "" : "; training and riding unread: the upkeep index is not ready");
        std::shared_ptr<AuctionIndex::Snapshot const> const market = AuctionIndex::Current();
        handler->PSendSysMessage("  typical green upgrade for level {}: {} copper{}", parts.level,
                                 market ? Strength::TypicalGearPrice(market->items, parts.level) : 0,
                                 market ? "" : " (the market index is not published)");

        Strength::GearReading const gear = Strength::ReadGear(bot);
        for (uint8 slot = 0; slot < Strength::EQUIPMENT_SLOTS; ++slot)
        {
            Strength::SlotLag const& lag = gear.lag.slots[slot];
            if (!lag.counts)
                continue;

            Strength::Slot const& worn = gear.gear.slots[slot];
            std::string piece = "empty";
            if (slot == Strength::SLOT_OFF_HAND && gear.gear.mainHandFillsOffHand)
                piece = "the two-hander's";
            else if (worn.worn)
                piece = Acore::StringFormat("item level {}{}", worn.itemLevel,
                                            gear.scaling & (1u << slot) ? " (scales)" : "");
            handler->PSendSysMessage("  {}: {}, lag {:.1f} x{}", SLOT_NAMES[slot], piece, lag.lag, lag.weight);
        }

        return true;
    }

    // Why `route go` and `route transport` refuse a bot (the same six checks, in this order), or null
    static char const* RouteRefusal(PlayerbotAI* botAI, Player* bot)
    {
        if (!TravelGraph::Instance().IsReady())
            return "the travel graph is not ready";
        if (!BotKind::KeepsPossessions(bot))
            return "not a persistent bot (honest travel, random bot, no real master)";
        if (!botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
            return "the bot does not run the new rpg strategy";
        if (!bot->IsAlive())
            return "dead";
        if (bot->IsInFlight())
            return "in flight";
        if (bot->GetMap()->Instanceable())
            return "in an instance";
        return nullptr;
    }

    // From the console or SOAP there is no player object to send the command, so the bot sends it to itself.
    // The bot's security check always lets a bot command itself.
    static bool HandleExecCommand(ChatHandler* handler, PlayerIdentifier target, Tail command)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        if (command.empty())
        {
            handler->SendErrorMessage(
                "Usage: .playerbots exec <bot> <command> (state-changing commands; "
                "query replies go to the bot's master - use inspect)");
            return false;
        }

        Player* from = handler->GetSession() ? handler->GetSession()->GetPlayer() : botAI->GetBot();
        botAI->HandleCommand(CHAT_MSG_WHISPER, std::string(command), from);
        handler->PSendSysMessage("{}: '{}' sent", target.GetName(), std::string(command));
        return true;
    }

    // `playerbots route go <bot> <place>` (WT8, tests): sends a persistent bot on a planned trip to a named place
    // (TravelPlaces.h) or "x,y,z,map". World thread: the order waits for the bot's map thread, which checks the bot
    // again and logs `[Route] <bot> travel to <place>: <n> legs, <s> s` once the route returns
    static bool HandleRouteGoCommand(ChatHandler* handler, PlayerIdentifier target, Tail place)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        std::string const text(place);
        std::optional<TravelRoute::Point> const dest = TravelPlaces::Resolve(text);
        if (!dest)
        {
            handler->SendErrorMessage("Usage: .playerbots route go <bot> <place>|<x,y,z,map>; places: {}",
                                      TravelPlaces::Names());
            return false;
        }

        char const* refusal = RouteRefusal(botAI, bot);
        MapEntry const* destMap = sMapStore.LookupEntry(dest->mapId);
        if (!refusal && (!destMap || destMap->Instanceable()))
            refusal = "the destination is not on a continent";
        if (refusal)
        {
            handler->SendErrorMessage("ROUTE go: {} refused: {}", target.GetName(), refusal);
            return false;
        }

        TravelPlaces::Place const* named = TravelPlaces::Find(text);
        TravelOrder order;
        order.dest = WorldPosition(dest->mapId, dest->x, dest->y, dest->z);
        order.place = named ? named->name : text;
        order.postedMs = getMSTime();
        handler->PSendSysMessage("ROUTE go: {} -> {} ({}, {:.0f}, {:.0f}, {:.0f}) ordered; see [Route] {} travel to {}",
                                 target.GetName(), order.place, dest->mapId, dest->x, dest->y, dest->z,
                                 target.GetName(), order.place);
        TravelOrders::Post(botAI, std::move(order));
        return true;
    }

    // `playerbots route move <bot> walk|jump <x,y,z,map>` (tests, pathing PA170): a player-like master's own move (the
    // test row asplayer) with no trip and no route: walk, the engine's point move with a path; jump, the core's
    // MoveJump to the point (a ledge's drop, a jump into water). A point on the bot's map only
    static bool HandleRouteMoveCommand(ChatHandler* handler, PlayerIdentifier target, Tail args)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* const bot = botAI->GetBot();
        std::string const text(args);
        std::size_t const space = text.find(' ');
        std::string const kind = text.substr(0, space);
        std::optional<TravelRoute::Point> const dest =
            space == std::string::npos ? std::nullopt : TravelPlaces::Resolve(text.substr(space + 1));
        if ((kind != "walk" && kind != "jump") || !dest || dest->mapId != bot->GetMapId())
        {
            handler->SendErrorMessage(
                "Usage: .playerbots route move <bot> walk|jump <x,y,z,map>, a point on the bot's map");
            return false;
        }
        if (kind == "jump")
            bot->GetMotionMaster()->MoveJump(dest->x, dest->y, dest->z, ROUTE_MOVE_JUMP_SPEED, ROUTE_MOVE_JUMP_RISE);
        else
            bot->GetMotionMaster()->MovePoint(0, dest->x, dest->y, dest->z);
        handler->PSendSysMessage("ROUTE move: {} {} to ({:.1f}, {:.1f}, {:.1f})", target.GetName(), kind, dest->x,
                                 dest->y, dest->z);
        return true;
    }

    // `playerbots route corner <bot> <x,y,z,map>` (tests, pathing PA115a): one engine point move with a path from
    // where the bot stands; its outcome is the bot's Travel rows corner:order|noway|arrived|stopped (TestOrders.h)
    static bool HandleRouteCornerCommand(ChatHandler* handler, PlayerIdentifier target, Tail place)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        std::optional<TravelRoute::Point> const dest = TravelPlaces::Resolve(std::string(place));
        if (!dest || dest->mapId != botAI->GetBot()->GetMapId())
        {
            handler->SendErrorMessage("Usage: .playerbots route corner <bot> <x,y,z,map>, a point on the bot's map");
            return false;
        }

        handler->PSendSysMessage("ROUTE corner: {} -> ({:.1f}, {:.1f}, {:.1f}) ordered; see [Route] {} corner",
                                 target.GetName(), dest->x, dest->y, dest->z, target.GetName());
        TravelOrders::PostCornerWalk(botAI, dest->x, dest->y, dest->z);
        return true;
    }

    static std::string LowerCase(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
        return text;
    }

    // A transport link's name: its gameobject's ("Ship (The Bravery)", "Subway", "Undervator")
    static std::string TransportName(uint32 entry)
    {
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
        return info && !info->name.empty() ? info->name : "transport " + std::to_string(entry);
    }

    // `playerbots route transport <bot> <name>|<entry>` (WT19, tests): sends a persistent bot over a transport. The
    // travel graph's transport links of that gameobject entry, or with that part of its name (any case); of them the
    // one starting nearest the bot on its map, else the first. The order's destination is that link's end: the route
    // search picks the way (its [Route] line shows whether it takes the transport); the trip ends as arrived when its
    // first transport leg is done (PA166b: a zeppelin's end node hangs in the air, no walk reaches it). A Deeprun Tram
    // car starts on map
    // 369: from Stormwind or Ironforge name the car's entry
    static bool HandleRouteTransportCommand(ChatHandler* handler, PlayerIdentifier target, Tail name)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        TravelGraph const& graph = TravelGraph::Instance();
        char const* refusal = RouteRefusal(botAI, bot);
        if (refusal)
        {
            handler->SendErrorMessage("ROUTE transport: {} refused: {}", target.GetName(), refusal);
            return false;
        }

        std::string const text = LowerCase(std::string(name));
        bool const byEntry = !text.empty() && std::all_of(text.begin(), text.end(),
                                                          [](unsigned char letter) { return std::isdigit(letter); });
        uint32 const entry = byEntry ? static_cast<uint32>(std::strtoul(text.c_str(), nullptr, 10)) : 0;
        TravelGraphLink const* chosen = nullptr;
        float chosenYards = std::numeric_limits<float>::max();
        std::vector<uint32> entries;  // every transport of the graph, for the usage line
        for (std::uint32_t i = 0; i < graph.LinkCount(); ++i)
        {
            TravelGraphLink const& link = graph.GetLink(i);
            if (link.type != TravelLinkType::Transport || !link.object)  // a wait point's link: no transport
                continue;
            if (std::find(entries.begin(), entries.end(), link.object) == entries.end())
                entries.push_back(link.object);
            bool const matches =
                byEntry ? link.object == entry
                        : !text.empty() && LowerCase(TransportName(link.object)).find(text) != std::string::npos;
            if (!matches)
                continue;
            TravelGraphNode const& from = graph.GetNode(link.from);
            float const yards = from.mapId == bot->GetMapId() ? bot->GetExactDist(from.x, from.y, from.z)
                                                              : std::numeric_limits<float>::max();
            if (!chosen || yards < chosenYards)
            {
                chosen = &link;
                chosenYards = yards;
            }
        }
        if (!chosen)
        {
            std::string names;
            for (uint32 known : entries)
                names += (names.empty() ? "" : ", ") + TransportName(known) + " " + std::to_string(known);
            handler->SendErrorMessage("Usage: .playerbots route transport <bot> <name>|<entry>; transports: {}", names);
            return false;
        }

        TravelGraphNode const& from = graph.GetNode(chosen->from);
        TravelGraphNode const& to = graph.GetNode(chosen->to);
        TravelOrder order;
        order.dest = WorldPosition(to.mapId, to.x, to.y, to.z);
        order.place = TransportName(chosen->object);
        order.postedMs = getMSTime();
        handler->PSendSysMessage(
            "ROUTE transport: {} -> {} {} from node {} ({}, {:.0f}, {:.0f}, {:.0f}) to node {} ({}, "
            "{:.0f}, {:.0f}, {:.0f}) ordered; see [Route] {} travel to {}",
            target.GetName(), order.place, chosen->object, from.id, from.mapId, from.x, from.y, from.z, to.id, to.mapId,
            to.x, to.y, to.z, target.GetName(), order.place);
        TravelOrders::EndAtArrival(botAI);
        TravelOrders::Post(botAI, std::move(order));
        return true;
    }

    // `playerbots fight enthusiasm <bot> [set|rise <0..100>]`: the bot's enthusiasm, its thresholds and the cached
    // terms; `set` and `rise` write the value (a cheat). The world thread runs commands between map updates, so the
    // bot's AI is read and written here directly
    static bool HandleFightEnthusiasmCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleEnthusiasmCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight list <bot> [expect=..]` (VW5): who is in the bot's fight and why (FightListValue.h)
    static bool HandleFightListCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && FightListValue::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight flag <bot> [test|willing on|off]` (WP58): the bot's PvP flag, its reasons and timer (PvpFlag.h)
    static bool HandleFightFlagCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleFlagCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots fight threats <bot> [expect=..]` (WP66): the enemy players the bot sees and what each is to it
    // (PvpThreat.h)
    static bool HandleFightThreatsCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && WorldPvp::HandleThreatsCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw look <bot> [target=<..>]`: the bot's picture, rebuilt first when it is older than its age, and
    // who would join the target. The world thread runs commands between map updates, so the bot's AI is read here
    static bool HandleAwLookCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleLookCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw check <bot> <wants>`: a test's verdict on the picture (FIXTURE check line), the listing to the log
    static bool HandleAwCheckCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleCheckCommand(handler, botAI, std::string_view(rest));
    }

    static bool HandleAwStatsCommand(ChatHandler* handler) { return Awareness::HandleStatsCommand(handler); }

    // `playerbots aw judge <bot> point <x> <y> <z> [expect=..]` (AW7): who reaches that point of the bot's map
    static bool HandleAwJudgeCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleJudgeCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw safe <bot> <radius> [expect=..]` (AW7): where within the radius of the bot nobody reaches
    static bool HandleAwSafeCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleSafeCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw danger [<player>] | <map> <x> <y> <z> <side> <level>` (AW36b): the known danger of a place, from
    // the world data; naming another player is for game masters (the handler checks)
    static bool HandleAwDangerCommand(ChatHandler* handler, Tail rest)
    {
        return Awareness::HandleDangerCommand(handler, std::string_view(rest));
    }

    // `playerbots aw way <bot> <map> <x> <y> <z> [expect=..]` (AW37a): the way the search answers for the bot now and
    // its danger
    static bool HandleAwWayCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Awareness::HandleWayCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw ways <side> <level> | all` (AW37a): the capitals' ways to the hubs a level plays, judged; the
    // world thread waits for its searches
    static bool HandleAwWaysCommand(ChatHandler* handler, Tail rest)
    {
        return Awareness::HandleWaysCommand(handler, std::string_view(rest));
    }

    // `playerbots aw term off|on` (AW37a): the route search's danger term off or on again
    static bool HandleAwTermCommand(ChatHandler* handler, Tail rest)
    {
        return Awareness::HandleTermCommand(handler, std::string_view(rest));
    }

    // `playerbots aw walk <bot> away <yd> | to <x> <y> <z>` (tests, AW16): the bot walks away from its fight under the
    // constraint passive; its Mark rows walk_* say what its chasers did (AwarenessWalk.h)
    static bool HandleAwWalkCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && AwarenessWalk::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw redirect <bot> <interval ms> <course> ..` (tests, awareness-2 AS1): the scripted mover replaces
    // the bot's movement order every interval along a course; its Mark rows redirect_* (AwarenessRedirect.h)
    static bool HandleAwRedirectCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && AwarenessRedirect::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots aw steer <bot> [clear | set [once <ms>] <item> ..]` (tests, awareness-2 AS5b): the steering layer's
    // test source; with no verb a print of the bot's list, report and counters (Steering.h)
    static bool HandleAwSteerCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        return botAI && Steering::HandleCommand(handler, botAI, std::string_view(rest));
    }

    // `playerbots route stop <bot>`: ends the bot's trip (RPG_TRAVEL -> IDLE) at its next status update
    static bool HandleRouteStopCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        TravelOrder order;
        order.stop = true;
        order.place = "stop";
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE stop: {} ordered", target.GetName());
        return true;
    }

    // A test's constraint change (TestConstraints, functional tests): posted like a travel order, so the bot's map
    // thread applies it ahead of the AI's delays and writes a Constraint row
    static void PostConstraints(PlayerbotAI* botAI, TestConstraints::Set on, TestConstraints::Set off,
                                uint32 tactics = 0)
    {
        TravelOrder order;
        order.on = on;
        order.off = off;
        order.tactics = tactics;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
    }

    // `playerbots route constraint <bot> <name>[,<name>..] on|off`: sets or clears any row of `route constraints`; the
    // row tactics carries its set when turned on: `tactics=<name>+<name>` (CF.335)
    static bool HandleRouteConstraintCommand(ChatHandler* handler, PlayerIdentifier target, Tail rest)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        std::string_view text(rest);
        while (!text.empty() && text.back() == ' ')
            text.remove_suffix(1);
        size_t const cut = text.find_last_of(' ');
        std::string_view const state = cut == std::string_view::npos ? std::string_view() : text.substr(cut + 1);
        bool const on = state == "on";
        std::string list(cut == std::string_view::npos ? std::string_view() : text.substr(0, cut));
        uint32 tacticSet = 0;
        constexpr std::string_view TACTICS_KEY = "tactics=";
        if (size_t const at = list.find(TACTICS_KEY); at != std::string::npos)
        {
            size_t const end = list.find_first_of(", ", at);
            size_t const length = (end == std::string::npos ? list.size() : end) - at;
            std::string error;
            if (!ParseTacticSet(list.substr(at + TACTICS_KEY.size(), length - TACTICS_KEY.size()), tacticSet, error))
            {
                handler->SendErrorMessage("ROUTE constraint: {}", error);
                return false;
            }
            list.replace(at, length, "tactics");
        }
        TestConstraints::Parsed const parsed = TestConstraints::Parse(list);
        if ((!on && state != "off") || (!parsed.set && parsed.bad.empty()))
        {
            handler->SendErrorMessage("Usage: .playerbots route constraint <bot> <name>[,<name>..] on|off; names: {}",
                                      TestConstraints::Names());
            return false;
        }
        if (!parsed.set)
        {
            handler->SendErrorMessage("ROUTE constraint: unknown '{}' ({})", parsed.bad, TestConstraints::Names());
            return false;
        }
        if (on && (parsed.set & TestConstraints::TACTICS) && !tacticSet)
        {
            handler->SendErrorMessage("ROUTE constraint: tactics needs its set: tactics=<name>+<name> ({})",
                                      TacticNameList());
            return false;
        }
        PostConstraints(botAI, on ? parsed.set : 0, on ? 0 : parsed.set, on ? tacticSet : 0);
        handler->PSendSysMessage("ROUTE constraint: {} {} {} ordered", target.GetName(),
                                 TestConstraints::Format(parsed.set), std::string(state));
        return true;
    }

    // `playerbots route crew <bot> <number>` (test-tools-4 TV.8): the bot's test crew, 0 for none; a bot under
    // constraints reads only its crew's offers (TestConstraints::ReadsOffer). Written at once, as map threads read it
    // atomically; a relog clears it with the constraints. The bot's own assembly request and its offers take it too
    // (AssemblyMgr::SetCrew: a request loaded after a restart has no crew until it is posted again)
    static bool HandleRouteCrewCommand(ChatHandler* handler, PlayerIdentifier target, uint32 crew)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        botAI->testCrew.store(crew, std::memory_order_relaxed);
        AssemblyMgr::Instance().SetCrew(target.GetGUID().GetCounter(), crew);
        handler->PSendSysMessage("ROUTE crew: {} {}", target.GetName(), crew);
        return true;
    }

    // `playerbots combat mark <bot> <word> <id> <amount>`: a test's mark (combat-foundation CFM3b, MEASURES §1 and §4),
    // the event row Mark (src the word) with the server's time; it changes nothing about the bot. Console commands run
    // on the world thread between map updates, and the row is queued at once, so it is written here
    static bool HandleCombatMarkCommand(ChatHandler* handler, PlayerIdentifier target, std::string word, uint32 id,
                                        int64 amount)
    {
        constexpr std::size_t MARK_WORD_MAX = 32;
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        bool const plain =
            std::all_of(word.begin(), word.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
        if (word.empty() || word.size() > MARK_WORD_MAX || !plain)
        {
            handler->SendErrorMessage("COMBAT mark: '{}' is not a word (letters, digits, '_', at most {})", word,
                                      MARK_WORD_MAX);
            return false;
        }
        EventLog::Emit(botAI->GetBot(), EventLog::EventType::Mark, word.c_str(), id, amount);
        handler->PSendSysMessage("COMBAT mark: {} {} {} {}", target.GetName(), word, id, amount);
        return true;
    }

    // `playerbots combat step <bot> <yards>`: a test's move (combat-foundation CFD1b), a bare spline along the bot's
    // facing. A movement generator refuses to move a unit in a cast time, so no other order shows the core's cancel of
    // a cast for the caster's own move
    static bool HandleCombatStepCommand(ChatHandler* handler, PlayerIdentifier target, float yards)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* const bot = botAI->GetBot();
        bot->GetMotionMaster()->Clear();
        Movement::MoveSplineInit init(bot);
        float const facing = bot->GetOrientation();
        init.MoveTo(bot->GetPositionX() + yards * std::cos(facing), bot->GetPositionY() + yards * std::sin(facing),
                    bot->GetPositionZ(), false, false);
        init.Launch();
        handler->PSendSysMessage("COMBAT step: {} {} yd", target.GetName(), yards);
        return true;
    }

    // `playerbots route constraints`: the constraint table, a line per row (the runner and the docs take names here)
    static bool HandleRouteConstraintsCommand(ChatHandler* handler)
    {
        for (TestConstraints::Row const& row : TestConstraints::ROWS)
            handler->PSendSysMessage("ROUTE constraint {} {} {}", row.name, TestConstraints::KindName(row.kind),
                                     row.where);
        handler->PSendSysMessage("ROUTE constraints: {}", std::size(TestConstraints::ROWS));
        return true;
    }

    // `playerbots route hold <bot>`: the four choice rows on; the bot ends its status and chooses nothing on its own
    // (no planner goal, random status, errand, inn bind or hearth); orders still run, then it holds again
    static bool HandleRouteHoldCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        PostConstraints(botAI, TestConstraints::HOLD, 0);
        handler->PSendSysMessage("ROUTE hold: {} ordered", target.GetName());
        return true;
    }

    // `playerbots route relog <bot>` (tests, upkeep WU33b): logs a random bot out as the rotation does (its save, a
    // `Logout relog` row) and queues its login again at once, so a case sees a bot back from out of the world (a ghost
    // stays a ghost). Its constraints go with the logout: a case sets them again once the bot is in. The world thread
    // runs console commands, as LogoutPlayerBot asks
    static bool HandleRouteRelogCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        ObjectGuid const guid = bot->GetGUID();
        std::string const name = bot->GetName();
        if (sRandomPlayerbotMgr.GetPlayerBot(guid) != bot)
        {
            handler->SendErrorMessage("ROUTE relog: {} is not a random bot", name);
            return false;
        }
        PLAYERBOT_CHECK_WORLD_THREAD("HandleRouteRelogCommand");
        EventLog::Emit(bot, EventLog::EventType::Logout, "relog");
        sRandomPlayerbotMgr.LogoutPlayerBot(guid);
        sRandomPlayerbotMgr.AddPlayerBot(guid, 0);
        handler->PSendSysMessage("ROUTE relog: {} logged out, login queued", name);
        return true;
    }

    // `playerbots route probe <bot> trigger|summon|lfg|quest|vessel <id> [<x> <y> <z>]` (tests, global progression
    // GP11): one try at a place by the core's own path, as a player makes it, and its outcome as the event row Mark
    // (src the outcome word, id the place, amount 1 when the locks close the place, else 0):
    // - trigger <areatrigger>: the area trigger's packet (the bot must stand in the trigger); lock_moves (a teleport
    //   began) or lock_stays, id the target map, closed = a map disable for the bot;
    // - summon <map> <x> <y> <z>: an accepted summon to that point; lock_moves or lock_stays, id the map;
    // - lfg <map>: a dungeon finder join for the map's normal dungeon as damage, left again at once when queued;
    //   lock_lfg_queued or lock_lfg_kept, id the map, closed = the finder's disable test;
    // - quest <id>: the quest giver's accept test (CanTakeQuest, CanAddQuest) and the add; lock_quest_taken or
    //   lock_quest_kept, closed = a quest disable;
    // - vessel <entry>: a transport of that entry on map 0 or 1; lock_vessel_here or lock_vessel_none (closed).
    // Console commands run on the world thread between map updates, where the core's handlers run too
    static bool HandleRouteProbeCommand(ChatHandler* handler, PlayerIdentifier target, std::string way, uint32 id,
                                        Optional<float> x, Optional<float> y, Optional<float> z)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        PLAYERBOT_CHECK_WORLD_THREAD("HandleRouteProbeCommand");
        Player* bot = botAI->GetBot();
        std::string const name = bot->GetName();
        uint32 const fromMap = bot->GetMapId();
        auto const mark = [&](char const* word, uint32 place, bool closed, std::string const& detail)
        {
            EventLog::Emit(bot, EventLog::EventType::Mark, word, place, closed ? 1 : 0);
            handler->PSendSysMessage("ROUTE probe: {} {} {} {} ({})", name, word, place, closed ? 1 : 0, detail);
            return true;
        };
        auto const moved = [&]() { return bot->IsBeingTeleported() || bot->GetMapId() != fromMap; };

        if (way == "trigger")
        {
            AreaTrigger const* at = sObjectMgr->GetAreaTrigger(id);
            AreaTriggerTeleport const* to = sObjectMgr->GetAreaTriggerTeleport(id);
            if (!at || !to)
            {
                handler->SendErrorMessage("ROUTE probe: area trigger {} has no teleport", id);
                return false;
            }
            // outside the trigger the core's handler returns silently, which would read as a stay
            if (!bot->IsInAreaTriggerRadius(at))
            {
                handler->SendErrorMessage(
                    "ROUTE probe: {} stands outside area trigger {} (map {} at {:.1f} {:.1f} {:.1f})", name, id,
                    fromMap, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
                return false;
            }
            WorldPacket packet(CMSG_AREATRIGGER, 4);
            packet << id;
            bot->GetSession()->HandleAreaTriggerOpcode(packet);
            bool const closed = sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, to->target_mapId, bot);
            return mark(moved() ? "lock_moves" : "lock_stays", to->target_mapId, closed,
                        "trigger " + std::to_string(id) + ", from map " + std::to_string(fromMap));
        }
        if (way == "summon")
        {
            if (!x || !y || !z)
            {
                handler->SendErrorMessage("ROUTE probe: summon needs <map> <x> <y> <z>");
                return false;
            }
            bot->SetSummonPoint(id, *x, *y, *z);
            bot->SummonIfPossible(true, ObjectGuid::Empty);
            bool const closed = sDisableMgr->IsDisabledFor(DISABLE_TYPE_MAP, id, bot);
            return mark(moved() ? "lock_moves" : "lock_stays", id, closed,
                        "summon, from map " + std::to_string(fromMap));
        }
        if (way == "lfg")
        {
            if (!sLFGMgr->isOptionEnabled(lfg::LFG_OPTION_ENABLE_DUNGEON_FINDER))
            {
                handler->SendErrorMessage("ROUTE probe: the dungeon finder is off (DungeonFinder.OptionsMask)");
                return false;
            }
            LFGDungeonEntry const* dungeon = nullptr;
            for (uint32 row = 0; row < sLFGDungeonStore.GetNumRows() && !dungeon; ++row)
            {
                LFGDungeonEntry const* entry = sLFGDungeonStore.LookupEntry(row);
                if (entry && entry->MapID == id && entry->Difficulty == DUNGEON_DIFFICULTY_NORMAL &&
                    entry->TypeID == lfg::LFG_TYPE_DUNGEON)
                    dungeon = entry;
            }
            if (!dungeon)
            {
                handler->SendErrorMessage("ROUTE probe: map {} has no normal finder dungeon", id);
                return false;
            }
            ObjectGuid const guid = bot->GetGUID();
            lfg::LfgDungeonSet dungeons = {dungeon->ID};
            sLFGMgr->JoinLfg(bot, lfg::PLAYER_ROLE_DAMAGE, dungeons, "");
            bool const queued = sLFGMgr->GetState(guid) == lfg::LFG_STATE_QUEUED;
            // the finder keys its lock list by the dungeon's entry: its id with the type in the top byte
            lfg::LfgLockMap const& locks = sLFGMgr->GetLockedDungeons(guid);
            auto const lock = locks.find(dungeon->ID + (dungeon->TypeID << 24));
            uint32 const status = lock == locks.end() ? 0 : lock->second;
            if (queued)
                sLFGMgr->LeaveLfg(guid);
            bool const closed = sLFGMgr->IsDungeonDisabled(id, Difficulty(dungeon->Difficulty));
            return mark(queued ? "lock_lfg_queued" : "lock_lfg_kept", id, closed,
                        "dungeon " + std::to_string(dungeon->ID) + ", lock status " + std::to_string(status));
        }
        if (way == "quest")
        {
            Quest const* quest = sObjectMgr->GetQuestTemplate(id);
            if (!quest)
            {
                handler->SendErrorMessage("ROUTE probe: no quest {}", id);
                return false;
            }
            bool const closed = sDisableMgr->IsDisabledFor(DISABLE_TYPE_QUEST, id, bot);
            bool const take = bot->GetQuestStatus(id) == QUEST_STATUS_NONE && bot->CanTakeQuest(quest, false) &&
                              bot->CanAddQuest(quest, false);
            if (take)
                bot->AddQuestAndCheckCompletion(quest, nullptr);
            return mark(take ? "lock_quest_taken" : "lock_quest_kept", id, closed,
                        "status " + std::to_string(bot->GetQuestStatus(id)));
        }
        if (way == "vessel")
        {
            uint32 found = 0;
            for (uint32 const mapId : {0u, 1u})
                if (Map* map = sMapMgr->FindBaseNonInstanceMap(mapId))
                    for (Transport* transport : map->GetAllTransports())
                        if (transport->GetEntry() == id)
                            ++found;
            return mark(found ? "lock_vessel_here" : "lock_vessel_none", id, !found,
                        std::to_string(found) + " on maps 0 and 1");
        }
        handler->SendErrorMessage("ROUTE probe: way '{}' is not trigger, summon, lfg, quest or vessel", way);
        return false;
    }

    // `playerbots route questlog <bot> [<count> [<quest> [<credit> [<slot>]]]]` (tests, questing WQ40): the quest log
    // as the bot's slots hold it, beside the quests its status map holds. The core credits a quest only through its
    // slot, so a held quest without one never completes, and `scnfix has <bot> quest` (the status) does not show it.
    // An error when the two counts differ; with <count>, when the slots hold another number; with <quest>, when it
    // sits in no slot or in one before <slot>, or its slot's counters sum to less than <credit> or differ from the
    // status map's
    static bool HandleRouteQuestLogCommand(ChatHandler* handler, PlayerIdentifier target, Optional<uint32> count,
                                           Optional<uint32> questId, Optional<uint32> credit, Optional<uint32> minSlot)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        uint32 inSlots = 0;
        Optional<uint16> questSlot;
        for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
        {
            uint32 const held = bot->GetQuestSlotQuestId(slot);
            if (!held)
                continue;
            ++inSlots;
            if (questId && held == *questId && !questSlot)
                questSlot = slot;
        }
        uint32 inStatus = 0;
        uint32 statusCredit = 0;
        for (auto const& [id, data] : bot->getQuestStatusMap())
        {
            if (data.Status == QUEST_STATUS_NONE)
                continue;
            ++inStatus;
            if (questId && id == *questId)
                for (uint16 const objective : data.CreatureOrGOCount)
                    statusCredit += objective;
        }

        std::string text = Acore::StringFormat("{} quests in slots, {} held", inSlots, inStatus);
        std::string faults;
        if (inSlots != inStatus)
            faults += ", a held quest has no slot";
        if (count && *count != inSlots)
            faults += Acore::StringFormat(", expected {} in slots", *count);
        if (questId && !questSlot)
            faults += Acore::StringFormat(", quest {} in no slot", *questId);
        else if (questId)
        {
            uint32 slotCredit = 0;
            for (uint8 objective = 0; objective < QUEST_OBJECTIVES_COUNT; ++objective)
                slotCredit += bot->GetQuestSlotCounter(*questSlot, objective);
            text += Acore::StringFormat(", quest {} slot {} credit {} (held {})", *questId, *questSlot, slotCredit,
                                        statusCredit);
            if (minSlot && *questSlot < *minSlot)
                faults += Acore::StringFormat(", expected slot {} or later", *minSlot);
            if (credit && slotCredit < *credit)
                faults += Acore::StringFormat(", expected credit {} or more", *credit);
            if (slotCredit != statusCredit)
                faults += ", the slot's credit is not the held one";
        }
        if (!faults.empty())
        {
            handler->SendErrorMessage("ROUTE questlog {}: error, {}{}", target.GetName(), text, faults);
            return false;
        }
        handler->PSendSysMessage("ROUTE questlog {}: ok, {}", target.GetName(), text);
        return true;
    }

    // `playerbots route creditcost <bot> <creature> [<calls>]` (a reading, questing WQ40): the mean time of the core's
    // kill credit (Player::KilledMonsterCredit: its walk over the quest log) for a creature none of the bot's quests
    // asks for, so the calls credit nothing. Read with a short and a long log it tells what a longer log costs a kill
    static bool HandleRouteCreditCostCommand(ChatHandler* handler, PlayerIdentifier target, uint32 creature,
                                             Optional<uint32> calls)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        uint32 held = 0;
        for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
        {
            uint32 const questId = bot->GetQuestSlotQuestId(slot);
            Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
            if (!quest)
                continue;
            ++held;
            for (uint8 objective = 0; objective < QUEST_OBJECTIVES_COUNT; ++objective)
                if (quest->RequiredNpcOrGo[objective] == static_cast<int32>(creature))
                {
                    handler->SendErrorMessage("ROUTE creditcost {}: error, quest {} asks for creature {}",
                                              target.GetName(), questId, creature);
                    return false;
                }
        }
        uint32 const count = std::clamp<uint32>(calls.value_or(10000), 1, 1000000);
        auto const started = std::chrono::steady_clock::now();
        for (uint32 call = 0; call < count; ++call)
            bot->KilledMonsterCredit(creature);
        auto const spent = std::chrono::steady_clock::now() - started;
        int64 const ns = std::chrono::duration_cast<std::chrono::nanoseconds>(spent).count();
        handler->PSendSysMessage("ROUTE creditcost {}: ok, {} quests in {} slots, {} calls, {} ns a call",
                                 target.GetName(), held, bot->GetQuestLogSize(), count, ns / count);
        return true;
    }

    // `playerbots route stopfight <bot>` (a test's placement, `scnfix tele`): the bot drops its own target and goes
    // back to the non-combat engine
    static bool HandleRouteStopFightCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        TravelOrders::DropOwnTarget(*botAI->GetBot());
        handler->PSendSysMessage("ROUTE stopfight {}: ok", target.GetName());
        return true;
    }

    // `playerbots route clearevent <bot> <event>` (a test's fixture, upkeep WU35): deletes a random bot's manager
    // event, e.g. its randomize event, so its timer has run out
    static bool HandleRouteClearEventCommand(ChatHandler* handler, PlayerIdentifier target, std::string event)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        if (sRandomPlayerbotMgr.GetPlayerBot(bot->GetGUID()) != bot)
        {
            handler->SendErrorMessage("ROUTE clearevent: {} is not a random bot", bot->GetName());
            return false;
        }
        PLAYERBOT_CHECK_WORLD_THREAD("HandleRouteClearEventCommand");
        sRandomPlayerbotMgr.SetValue(bot->GetGUID().GetCounter(), event, 0);
        handler->PSendSysMessage("ROUTE clearevent: {} {} cleared", bot->GetName(), event);
        return true;
    }

    // `playerbots route release <bot> [planner|status|errand|hearth|noquest ...]`: the named choices stay off, the
    // other choice rows go; none named = every choice row goes. State rows stay as they are
    static bool HandleRouteReleaseCommand(ChatHandler* handler, PlayerIdentifier target, Tail choices)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        TestConstraints::Parsed const parsed = TestConstraints::Parse(std::string_view(choices));
        TestConstraints::Set const states = parsed.set & TestConstraints::STATES;
        if (!parsed.bad.empty() || states)
        {
            handler->SendErrorMessage("ROUTE release: unknown choice '{}' ({})",
                                      parsed.bad.empty() ? TestConstraints::Format(states) : parsed.bad,
                                      TestConstraints::Format(TestConstraints::CHOICES));
            return false;
        }
        PostConstraints(botAI, parsed.set, TestConstraints::HOLD & ~parsed.set);
        handler->PSendSysMessage("ROUTE release: {} ordered (kept off: {})", target.GetName(),
                                 TestConstraints::Format(parsed.set));
        return true;
    }

    // `playerbots route aboard <bot> <entry> [x y z]` (tests): stands the bot on the deck of that docked ship or
    // zeppelin on its map, as its passenger; x y z: at that offset on the deck (a rider's logged place, PA76), refused
    // more than the passenger check's half yard off the vessel's mesh; the outcome is the world-log row Aboard
    // placed|failed|refused:<why>
    static bool HandleRouteAboardCommand(ChatHandler* handler, PlayerIdentifier target, uint32 entry, Optional<float> x,
                                         Optional<float> y, Optional<float> z)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        if (!entry || x.has_value() != y.has_value() || y.has_value() != z.has_value())
        {
            handler->SendErrorMessage("Usage: .playerbots route aboard <bot> <transport entry> [x y z]");
            return false;
        }
        TravelOrder order;
        order.aboard = entry;
        if (x)
            order.aboardAt = TravelCrossing::Spot{*x, *y, *z};
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE aboard: {} on {} ordered", target.GetName(), entry);
        return true;
    }

    // `playerbots route quest <bot> <id>` (tests): starts the executor's DoQuest for a quest in the bot's log, as
    // the chat command does; the world-log rows are Status order 5 0, then QuestReady when its objectives are met
    static bool HandleRouteQuestCommand(ChatHandler* handler, PlayerIdentifier target, uint32 questId)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        if (!questId)
        {
            handler->SendErrorMessage("Usage: .playerbots route quest <bot> <quest id>");
            return false;
        }
        TravelOrder order;
        order.quest = questId;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE quest: {} on {} ordered", target.GetName(), questId);
        return true;
    }

    // `playerbots route field <bot> <x> <y> <z> [minutes] [allowance]` (tests, questing WQ19a; questing-2 QS25a: the
    // height): a field order at the node nearest that point of the bot's map that holds an open need of the log (none:
    // at the point), the stay `minutes` (default 15): the executor works the node's members
    // (NewRpgInternal::StartFieldOrder), and on the walk what the log needs within `allowance` yards of the way
    // (planner PN48; default 0: the place only); the world-log rows are Status order 5 0 and, at its end, one
    // QuestOrder row
    static bool HandleRouteFieldCommand(ChatHandler* handler, PlayerIdentifier target, float x, float y, float z,
                                        Optional<float> minutes, Optional<float> allowance)
    {
        constexpr float FIELD_ORDER_MINUTES = 15.0f;
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        float const stay = minutes.value_or(FIELD_ORDER_MINUTES);
        float const yards = allowance.value_or(0.0f);
        if (stay <= 0.0f || yards < 0.0f)
        {
            handler->SendErrorMessage(
                "Usage: .playerbots route field <bot> <x> <y> <z> [minutes > 0] [allowance >= 0]");
            return false;
        }
        TravelOrder order;
        order.field = true;
        order.dest = WorldPosition(0, x, y, z);  // the bot's map, taken where the order is applied
        order.minutes = stay;
        order.detour = yards;
        order.place = "field";
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE field: {} at {:.0f} {:.0f} {:.0f} for {:.0f} min, allowance {:.0f} yd, ordered",
                                 target.GetName(), x, y, z, stay, yards);
        return true;
    }

    // `playerbots route remember <bot> <node> dry|danger|unreached|empty` (tests, questing-3 QT25b): the bot's planner
    // remembers that travel-graph node as a failed route order's, with that cause, for `Planner.BlockMinutes` or until
    // its quest log changes, and writes the GoalStalled row that order's own end writes (Planner::RememberNode).
    // `empty` (QT30): as seen empty now, which keeps the bot from nothing and writes no row: its route prices the node
    // by what has respawned since. A
    // release forgets every memory: post it after `route release` (posted before the bot's update, both are one order
    // and the memory is applied after the release). The log line is [Route] <bot> remember node <node> <cause>: applied
    static bool HandleRouteRememberCommand(ChatHandler* handler, PlayerIdentifier target, uint32 node,
                                           std::string cause)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        if (!node || !Planner::IsRememberCause(cause))
        {
            handler->SendErrorMessage("Usage: .playerbots route remember <bot> <node > 0> dry|danger|unreached|empty");
            return false;
        }
        TravelOrder order;
        order.rememberNode = node;
        order.remember = cause;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE remember: {} node {} {} ordered", target.GetName(), node, cause);
        return true;
    }

    // `playerbots route way <bot> <x> <y> <z> [allowance]` (tests, questing WQ20): a way to that point of the bot's
    // map; on the walk the executor works what the log needs within `allowance` yards of the way (default the user's
    // median detour, as Planner::Route::ALLOWANCE_YARDS; 0: the place only), the end the arrival
    // (NewRpgInternal::StartWayOrder); the world-log rows are Status order 5 0 and, at its end, QuestOrder way:<end>.
    // It rides on the field order's fields: place "way", minutes the allowance
    static bool HandleRouteWayCommand(ChatHandler* handler, PlayerIdentifier target, float x, float y, float z,
                                      Optional<float> allowance)
    {
        // A copy of QuestRoute.h's ALLOWANCE_YARDS (Planner::Route): the planner's header is not included here
        constexpr float WAY_ALLOWANCE_YARDS = 184.0f;
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        float const yards = allowance.value_or(WAY_ALLOWANCE_YARDS);
        if (yards < 0.0f)
        {
            handler->SendErrorMessage("Usage: .playerbots route way <bot> <x> <y> <z> [allowance >= 0]");
            return false;
        }
        TravelOrder order;
        order.field = true;
        order.dest = WorldPosition(0, x, y, z);  // the bot's map, taken where the order is applied
        order.minutes = yards;
        order.place = "way";
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE way: {} to {:.0f} {:.0f} {:.0f}, allowance {:.0f} yd, ordered",
                                 target.GetName(), x, y, z, yards);
        return true;
    }

    // `playerbots route start <bot> <status> <entry> <place>` (tests, WT64e): starts a status at a place with what its
    // own pick would give it (TestOrders.cpp, OrderedStatus); entry: the quest, creature entry or spawn id the status
    // needs, else 0. The world-log row is Status order <status> 0, or a [Route] ... refused line
    static bool HandleRouteStartCommand(ChatHandler* handler, PlayerIdentifier target, std::string status, uint32 entry,
                                        Tail place)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        std::string const text(place);
        std::optional<TravelRoute::Point> const dest = text.empty() ? std::nullopt : TravelPlaces::Resolve(text);
        if (!TravelOrders::KnownStatus(status) || !dest)
        {
            handler->SendErrorMessage("Usage: .playerbots route start <bot> <{}> <entry or 0> <place>|<x,y,z,map>",
                                      TravelOrders::StatusWords());
            return false;
        }
        TravelOrder order;
        order.dest = WorldPosition(dest->mapId, dest->x, dest->y, dest->z);
        order.place = text;
        order.status = status;
        order.entry = entry;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE start: {} {} at {} ordered", target.GetName(), status, text);
        return true;
    }

    // `playerbots route flush <bot>` (tests, WT64e): the bot's MeshMiss rows written at its next update instead of at
    // the travel block's flush (MeshMove::MISS_INTERVAL_MS), so a case reads the misses of its own walk
    static bool HandleRouteFlushCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        TravelOrder order;
        order.flush = true;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE flush: {} ordered", target.GetName());
        return true;
    }

    // `playerbots route sight <bot> npc|go <entry>` (tests, pathing PA206): the sighted floor of the nearest loaded
    // creature or object of that entry round the bot, built on its map thread at grid offset 0 (SightFloor::Probe):
    // its points as `[Probe]` lines and one `[Route] <bot> sight done: ...` line; nothing on the bot changes
    static bool HandleRouteSightCommand(ChatHandler* handler, PlayerIdentifier target, std::string kind, uint32 entry)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        if ((kind != "npc" && kind != "go") || !entry)
        {
            handler->SendErrorMessage("Usage: .playerbots route sight <bot> npc|go <entry>");
            return false;
        }
        TravelOrder order;
        order.sight = entry;
        order.sightObject = kind == "go";
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE sight: {} {} {} ordered", target.GetName(), kind, entry);
        return true;
    }

    // `playerbots route links transport|flight|staticportal|portal|air`: the loaded travel graph's links of that kind,
    // a line each (the test runner's case generators read them). World thread: the graph is immutable once ready
    static bool HandleRouteLinksCommand(ChatHandler* handler, Tail kind)
    {
        std::string_view const type(kind);
        bool const flights = type == "flight";
        bool const portals = type == "staticportal";
        bool const triggers = type == "portal";
        bool const air = type == "air";
        if (!flights && !portals && !triggers && !air && type != "transport")
        {
            handler->SendErrorMessage("Usage: .playerbots route links transport|flight|staticportal|portal|air");
            return false;
        }
        TravelGraph const& graph = TravelGraph::Instance();
        if (!graph.IsReady())
        {
            handler->SendErrorMessage("ROUTE links: the travel graph is not ready");
            return false;
        }
        TravelLinkType const wanted = flights    ? TravelLinkType::Flight
                                      : portals  ? TravelLinkType::StaticPortal
                                      : triggers ? TravelLinkType::Portal
                                      : air      ? TravelLinkType::Air
                                                 : TravelLinkType::Transport;
        uint32 count = 0;
        for (std::uint32_t i = 0; i < graph.LinkCount(); ++i)
        {
            TravelGraphLink const& link = graph.GetLink(i);
            if (link.type != wanted)
                continue;
            TravelGraphNode const& from = graph.GetNode(link.from);
            TravelGraphNode const& to = graph.GetNode(link.to);
            if (flights)
            {
                TravelTaxiPath const* path = graph.TaxiPathOf(link);
                if (!path)
                    continue;
                bool const alliance = path->teams & TravelGraph::TAXI_ALLIANCE;
                bool const horde = path->teams & TravelGraph::TAXI_HORDE;
                char const* side = alliance && horde ? "N" : alliance ? "A" : horde ? "H" : "-";
                handler->PSendSysMessage(
                    "ROUTE link flight {} {} {} {} {} {} {:.1f} {:.1f} {:.1f} {} {} {:.1f} {:.1f} {:.1f}", link.object,
                    path->from, path->to, side, from.id, from.mapId, from.x, from.y, from.z, to.id, to.mapId, to.x,
                    to.y, to.z);
            }
            else if (air)
                handler->PSendSysMessage("ROUTE link air {} {} {:.1f} {:.1f} {:.1f} {} {} {:.1f} {:.1f} {:.1f} {:.1f}",
                                         from.id, from.mapId, from.x, from.y, from.z, to.id, to.mapId, to.x, to.y, to.z,
                                         link.distance);
            else if (portals || triggers)
            {
                // A portal link's use as the loader's gate reads it (TravelGraph::ReadPortalFacts, PortalGate)
                TravelPortalFacts const facts = TravelGraph::ReadPortalFacts(link.type, link.object);
                TravelPortalGate const gate =
                    PortalGate(facts, from.mapId, to.mapId, to.x, to.y, TravelLegs::PORTAL_EXIT_YARDS);
                if (portals)
                {
                    // The side that may use the portal: the object's faction; the level: its spell's condition
                    bool const alliance = facts.teams & TravelGraph::TAXI_ALLIANCE;
                    bool const horde = facts.teams & TravelGraph::TAXI_HORDE;
                    char const* side = alliance && horde ? "N" : alliance ? "A" : horde ? "H" : "-";
                    handler->PSendSysMessage(
                        "ROUTE link staticportal {} {} {} {} {:.1f} {:.1f} {:.1f} {} {} {:.1f} {:.1f} {:.1f} {}",
                        link.object, side, from.id, from.mapId, from.x, from.y, from.z, to.id, to.mapId, to.x, to.y,
                        to.z, facts.minLevel);
                }
                else
                {
                    // An area trigger portal (PA38b): `row` 1 when a player's use is not refused at once (a known
                    // trigger on the from node's map with an areatrigger_teleport row that no SmartTrigger binding
                    // takes first), `gate` the target map's entry condition (raid: a raid group; key: an item, quest
                    // or achievement; -: none), `hit` 1 when the row's target is where the leg ends, `level` the
                    // target map's minimum level. No side: a trigger has none. The loader leaves out every link whose
                    // row or hit is 0 (PA38c), so a loaded graph lists 1 1
                    bool const row = gate.use != TravelPortalUse::NoTrigger && gate.use != TravelPortalUse::OtherMap &&
                                     gate.use != TravelPortalUse::NoRow && gate.use != TravelPortalUse::Scripted;
                    char const* words = facts.raid ? "raid" : facts.keyed ? "key" : "-";
                    handler->PSendSysMessage(
                        "ROUTE link portal {} N {} {} {} {} {} {} {:.1f} {:.1f} {:.1f} {} {} {:.1f} {:.1f} {:.1f}",
                        link.object, facts.minLevel, row ? 1 : 0, words, gate.use == TravelPortalUse::Usable ? 1 : 0,
                        from.id, from.mapId, from.x, from.y, from.z, to.id, to.mapId, to.x, to.y, to.z);
                }
            }
            else
            {
                TransportTemplate const* motion = sTransportMgr->GetTransportTemplate(link.object);
                uint32 const periodSeconds = motion ? motion->pathTime / IN_MILLISECONDS : 0;  // 0: an elevator
                handler->PSendSysMessage(
                    "ROUTE link transport {} {} {} {} {:.1f} {:.1f} {:.1f} {} {} {:.1f} {:.1f} {:.1f}", link.object,
                    periodSeconds, from.id, from.mapId, from.x, from.y, from.z, to.id, to.mapId, to.x, to.y, to.z);
            }
            ++count;
        }
        handler->PSendSysMessage("ROUTE links: {} {}", count, std::string(type));
        return true;
    }

    static bool HandleInspectCommand(ChatHandler* handler, PlayerIdentifier target, Tail command)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        if (command.empty())
        {
            handler->SendErrorMessage(
                "Usage: .playerbots inspect <bot> <query> (state, position, tpos, "
                "movement, target, hp, strategy, action, values, travel, budget, "
                "constraints, hold, walkstate [x,y,z[,map]])");
            return false;
        }

        std::string const result = botAI->HandleRemoteCommand(std::string(command));
        handler->PSendSysMessage("{}: {}", target.GetName(), result.empty() ? "<empty>" : result);
        return true;
    }

    // Professions WR18: one topic's entries of `bridge state <bot> <topic> [argument]` (the selftests word them; this
    // shows them live)
    static bool PrintBridgeTopic(ChatHandler* handler, PlayerIdentifier const& target, std::string_view text)
    {
        std::size_t const space = text.find(' ');
        std::string_view const name = text.substr(0, space);
        std::string const argument(space == std::string_view::npos ? std::string_view() : text.substr(space + 1));
        PlayerbotBridge::TopicRow const* row = PlayerbotBridge::FindTopic(name);
        if (!row)
        {
            handler->SendErrorMessage("{}: no topic {}", target.GetName(), name);
            return false;
        }

        std::vector<PlayerbotBridge::BotStateItem> items;
        if (!PlayerbotBridge::ReadBotStateTopic(target.GetGUID(), row->Topic, argument, items))
        {
            handler->SendErrorMessage("{}: no state (only the console reads it, for a bot in the world)",
                                      target.GetName());
            return false;
        }

        handler->PSendSysMessage("Bridge topic {} of {}: {} entries", row->Name, target.GetName(), items.size());
        for (std::size_t index = 0; index < items.size(); ++index)
        {
            PlayerbotBridge::BotStateItem const& item = items[index];
            handler->PSendSysMessage("TOPIC {} {} code {} word {} name {} value {} extra {} text {}", target.GetName(),
                                     index + 1, static_cast<uint32>(item.code), item.word, item.name, item.value,
                                     item.extra, item.text);
        }
        return true;
    }

    // LC8: the bot's state facts as the conversation bridge reads them (lab tests; the wire carries `around` from
    // LC10): "AROUND <bot> <n> <kind> <detail> x<count> <name>" per entry ("AROUNDKEY <bot> <n> <key> <value>" per
    // open text key, LC18d), then "SERVANT <bot> <name|none>" and
    // "MOUNT <bot> <name|none>", then "DEED <bot> <sentence>" per recent deed (LC7), then "STATEKEY <bot> <key>
    // <value>" per open state key (groups-2 GR20: purpose, aim, wish, wish_state). Console: ReadBotState reads only on
    // the world thread, which a game client's command is not on. With a topic word (the ability table's name, then its
    // argument if it takes one; professions WR18): that topic's entries as the wire gets them, "TOPIC <bot> <n> code
    // <code> word <word> name <name> value <value> extra <extra> text <text>" per entry.
    static bool HandleBridgeStateCommand(ChatHandler* handler, PlayerIdentifier target, Tail topic)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        if (!topic.empty())
            return PrintBridgeTopic(handler, target, topic);

        PlayerbotBridge::BotStateFacts facts;
        if (!PlayerbotBridge::ReadBotState(target.GetGUID(), ObjectGuid::Empty, facts))
        {
            handler->SendErrorMessage("{}: no state (only the console reads it, for a bot in the world)",
                                      target.GetName());
            return false;
        }

        handler->PSendSysMessage("Bridge state of {}: {} around", target.GetName(), facts.around.size());
        for (std::size_t index = 0; index < facts.around.size(); ++index)
        {
            PlayerbotBridge::AroundEntry const& entry = facts.around[index];
            handler->PSendSysMessage("AROUND {} {} {} {} x{} {}", target.GetName(), index + 1,
                                     PlayerbotBridge::AroundKindWord(entry.Kind), entry.Detail, entry.Count,
                                     entry.Name);
            for (PlayerbotBridge::StateKey const& key : entry.open)
                if (std::string const* word = std::get_if<std::string>(&key.value))
                    handler->PSendSysMessage("AROUNDKEY {} {} {} {}", target.GetName(), index + 1, key.key, *word);
        }
        handler->PSendSysMessage("SERVANT {} {}", target.GetName(),
                                 facts.servantName.empty() ? "none" : facts.servantName);
        handler->PSendSysMessage("MOUNT {} {}", target.GetName(), facts.mountName.empty() ? "none" : facts.mountName);
        for (std::string const& deed : facts.deeds)
            handler->PSendSysMessage("DEED {} {}", target.GetName(), deed);
        for (PlayerbotBridge::StateKey const& key : facts.open)
            handler->PSendSysMessage("STATEKEY {} {} {}", target.GetName(), key.key, StateKeyText(key));
        return true;
    }

    static std::string StateKeyText(PlayerbotBridge::StateKey const& key)
    {
        if (bool const* flag = std::get_if<bool>(&key.value))
            return *flag ? "true" : "false";
        if (int64_t const* number = std::get_if<int64_t>(&key.value))
            return std::to_string(*number);
        return std::get<std::string>(key.value);
    }

    // A check term's words: underscores read as spaces
    static std::string CheckSpaced(std::string_view word)
    {
        std::string out(word);
        std::replace(out.begin(), out.end(), '_', ' ');
        return out;
    }

    // Groups-2 GR20: a test's check of what the bridge reads of a bot, in the fixture check form ("FIXTURE check <bot>:
    // ok|gap, ...", a row of the scenario runner). Terms: <key>=<value> an open state key (ReadBotState's open; none:
    // absent, *: present), <topic>.<row>=<name>[/<word>...] an entry of the topic (name * any) whose text holds each
    // word, <topic>.<row>#<value> an entry with that value; underscores read as spaces. Console only, like `bridge
    // state`
    static bool HandleBridgeCheckCommand(ChatHandler* handler, PlayerIdentifier target, Tail terms)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PlayerbotBridge::BotStateFacts facts;
        if (!PlayerbotBridge::ReadBotState(target.GetGUID(), ObjectGuid::Empty, facts))
        {
            handler->PSendSysMessage("FIXTURE check {}: error, no state", target.GetName());
            return true;
        }

        std::string keys;
        for (PlayerbotBridge::StateKey const& key : facts.open)
            keys += (keys.empty() ? "" : " ") + key.key + "=" + StateKeyText(key);
        std::map<std::string, std::vector<PlayerbotBridge::BotStateItem>> topics;
        std::string gaps;
        std::istringstream in{std::string(terms)};
        for (std::string term; in >> term;)
        {
            std::size_t const dot = term.find('.');
            std::size_t const mark = term.find_first_of("=#");
            if (mark == std::string::npos || mark == 0)
            {
                handler->PSendSysMessage("FIXTURE check {}: error, bad term {}", target.GetName(), term);
                return true;
            }

            std::string const want = term.substr(mark + 1);
            bool met = false;
            if (dot == std::string::npos || dot > mark)
            {
                auto const found = std::find_if(facts.open.begin(), facts.open.end(),
                                                [&term, mark](PlayerbotBridge::StateKey const& key)
                                                { return key.key == std::string_view(term).substr(0, mark); });
                met = want == "none" ? found == facts.open.end()
                      : want == "*"  ? found != facts.open.end()
                                     : found != facts.open.end() && StateKeyText(*found) == CheckSpaced(want);
            }
            else
            {
                std::string const topic = term.substr(0, dot);
                std::string const row = term.substr(dot + 1, mark - dot - 1);
                PlayerbotBridge::TopicRow const* topicRow = PlayerbotBridge::FindTopic(topic);
                if (!topicRow)
                {
                    handler->PSendSysMessage("FIXTURE check {}: error, no topic {}", target.GetName(), topic);
                    return true;
                }

                auto [entry, fresh] = topics.try_emplace(topic);
                if (fresh)
                    PlayerbotBridge::ReadBotStateTopic(target.GetGUID(), topicRow->Topic, "", entry->second);
                std::vector<std::string> words;
                std::istringstream parts(want);
                for (std::string part; std::getline(parts, part, '/');)
                    words.push_back(CheckSpaced(part));
                for (PlayerbotBridge::BotStateItem const& item : entry->second)
                {
                    if (item.word != row)
                        continue;
                    if (term[mark] == '#')
                        met = met || std::to_string(item.value) == want;
                    else if (!words.empty() && (words[0] == "*" || item.name == words[0]))
                        met = met || std::all_of(words.begin() + 1, words.end(), [&item](std::string const& word)
                                                 { return item.text.find(word) != std::string::npos; });
                }
            }
            if (!met)
                gaps += " " + term;
        }

        std::string seen;
        for (auto const& [topic, items] : topics)
            for (PlayerbotBridge::BotStateItem const& item : items)
                seen += Acore::StringFormat(" {}.{}={}#{}", topic, item.word, item.name, item.value);
        handler->PSendSysMessage("FIXTURE check {}: {}, keys [{}] topics [{}]{}", target.GetName(),
                                 gaps.empty() ? "ok" : "gap", keys, seen.empty() ? "" : seen.substr(1),
                                 gaps.empty() ? "" : " wants" + gaps);
        return true;
    }

    // LC9: the bot's lasting facts as the conversation bridge reads them (lab tests; the wire carries them from LC10):
    // "FACT <bot> phrase <text>", "FACT <bot> craft <name> <rank word>", "FACT <bot> makes <craft>: <item>, ...",
    // "FACT <bot> servant <name>", "FACT <bot> standing <faction> <word>", "FACT <bot> guild <name|none>", "FACT <bot>
    // relatives none", "FACT <bot> before <n> <text>" (LC20a, in order from 1), "FACT <bot> visit
    // <zone|dungeon|continent> <seconds ago> <name>[ (<land>)]". Console only, like `bridge state`.
    static bool HandleBridgeFactsCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PlayerbotBridge::BotFacts facts;
        if (!PlayerbotBridge::ReadBotFacts(target.GetGUID(), facts))
        {
            handler->SendErrorMessage("{}: no facts (only the console reads them, for a bot in the world)",
                                      target.GetName());
            return false;
        }

        std::string const& name = target.GetName();
        handler->PSendSysMessage("Bridge facts of {}", name);
        handler->PSendSysMessage("FACT {} phrase {}", name, facts.phrase);
        for (auto const& [craft, rank] : facts.crafts)
            handler->PSendSysMessage("FACT {} craft {} {}", name, craft, rank);
        for (PlayerbotBridge::BotMake const& make : facts.makes)
        {
            std::string items;
            for (std::string const& item : make.items)
                items += (items.empty() ? "" : ", ") + item;
            handler->PSendSysMessage("FACT {} makes {}: {}", name, make.craft, items);
        }
        for (std::string const& servant : facts.servants)
            handler->PSendSysMessage("FACT {} servant {}", name, servant);
        for (auto const& [faction, word] : facts.standing)
            handler->PSendSysMessage("FACT {} standing {} {}", name, faction, word);
        handler->PSendSysMessage("FACT {} guild {}", name, facts.guild.empty() ? "none" : facts.guild);
        handler->PSendSysMessage("FACT {} relatives {}", name, facts.relatives.empty() ? "none" : "some");
        for (std::size_t index = 0; index < facts.before.size(); ++index)
            handler->PSendSysMessage("FACT {} before {} {}", name, index + 1, facts.before[index]);
        for (PlayerbotBridge::BotVisit const& visit : facts.visits)
            handler->PSendSysMessage("FACT {} visit {} {} {}{}", name, visit.kind, visit.ago, visit.name,
                                     visit.land.empty() ? std::string() : " (" + visit.land + ")");
        return true;
    }

    // LC15c: what the bridge gets of a bot's nature, as ReadBotPersonality gives it: one "TRAIT <bot> <area> <word>"
    // per word in the module's order, then "INTEREST <bot> <name>" per interest. Console: any thread, cache read only.
    static bool HandleBridgeTraitsCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PlayerbotBridge::BotPersonality personality;
        if (!PlayerbotBridge::ReadBotPersonality(target.GetGUID(), personality))
        {
            handler->SendErrorMessage("{}: no traits", target.GetName());
            return false;
        }

        std::string const& name = target.GetName();
        handler->PSendSysMessage("Bridge traits of {}", name);
        for (std::size_t i = 0; i < personality.words.size(); ++i)
        {
            std::string const area = i < personality.areas.size() ? personality.areas[i] : "none";
            handler->PSendSysMessage("TRAIT {} {} {}", name, area, personality.words[i]);
        }
        for (std::string const& interest : personality.interests)
            handler->PSendSysMessage("INTEREST {} {}", name, interest);
        return true;
    }

    // LC6, a test fixture (only a test calls it): the bot learns the flight point of its nearest flight master within
    // FLIGHT_MASTER_YARDS through the engine's own path, WorldSession::SendLearnNewTaxiNode, which fires
    // OnPlayerLearnTaxiNode (the world log's TaxiNode row and the record's flight row). A point the bot knew is
    // forgotten first, so that it is learnt now. "FLIGHT <bot>: ok, node N at <flight master>, was known 0|1", else an
    // error. Console: the world thread, maps idle.
    static bool HandleBridgeLearnFlightCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;

        PLAYERBOT_CHECK_WORLD_THREAD("HandleBridgeLearnFlightCommand");
        constexpr float FLIGHT_MASTER_YARDS = 30.0f;
        Player* const bot = botAI->GetBot();
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck check(bot, FLIGHT_MASTER_YARDS);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(bot, units, check);
        Cell::VisitObjects(bot, searcher, FLIGHT_MASTER_YARDS);
        Creature* master = nullptr;
        for (Unit* const unit : units)
        {
            Creature* const creature = unit->ToCreature();
            if (!creature || !creature->IsAlive() || !(creature->GetNpcFlags() & UNIT_NPC_FLAG_FLIGHTMASTER))
                continue;
            if (!master || bot->GetDistance(creature) < bot->GetDistance(master))
                master = creature;
        }
        if (!master)
        {
            handler->SendErrorMessage("FLIGHT {}: error, no flight master within {} yd", bot->GetName(),
                                      static_cast<uint32>(FLIGHT_MASTER_YARDS));
            return false;
        }

        uint32 const node = sObjectMgr->GetNearestTaxiNode(*master, bot->GetTeamId(true));
        if (!node)
        {
            handler->SendErrorMessage("FLIGHT {}: error, {} has no flight point of the bot's side", bot->GetName(),
                                      master->GetName());
            return false;
        }

        bool const known = bot->m_taxi.IsTaximaskNodeKnown(node);
        if (known)
        {
            // The mask as the character saves it, one number per field, without this node's bit
            std::ostringstream saved;
            saved << bot->m_taxi;
            std::string const fields = saved.str();
            std::string mask;
            uint32 field = 0;
            for (std::string_view const token : Acore::Tokenize(fields, ' ', false))
            {
                uint32 value = Acore::StringTo<uint32>(token).value_or(0);
                if (field == (node - 1) / 32)
                    value &= ~(1u << ((node - 1) % 32));
                mask += Acore::StringFormat("{}{}", field ? " " : "", value);
                ++field;
            }
            bot->m_taxi.LoadTaxiMask(mask);
        }

        bot->GetSession()->SendLearnNewTaxiNode(master);
        if (!bot->m_taxi.IsTaximaskNodeKnown(node))
        {
            handler->SendErrorMessage("FLIGHT {}: error, node {} at {} not learnt", bot->GetName(), node,
                                      master->GetName());
            return false;
        }

        handler->PSendSysMessage("FLIGHT {}: ok, node {} at {}, was known {}", bot->GetName(), node, master->GetName(),
                                 known ? 1 : 0);
        return true;
    }

    static bool HandleRandomPlayerbotCommand(ChatHandler* handler, char const* args)
    {
        return RandomPlayerbotMgr::HandlePlayerbotConsoleCommand(handler, args);
    }

    // M17c.3 check of the in-place revive of a waiting bot: "kill [name]" kills the named random bot, or without a name
    // the first grouped bot that waits outside a battleground (queued first); "botstate <name>" shows its state.
    // Refused unless Playerbots.ArenaOnly.Enable is on (lab diagnostics only). Console, world thread.
    static bool HandleArenaOnlyKillCommand(ChatHandler* handler, char const* args)
    {
        if (!sPlayerbotAIConfig.ArenaOnly.Enable)
        {
            handler->PSendSysMessage("ARENAONLY kill: refused, Playerbots.ArenaOnly.Enable is off");
            return true;
        }

        std::string const name = args ? args : "";
        Player* target = nullptr;
        if (!name.empty())
        {
            target = ObjectAccessor::FindPlayerByName(name);
            if (target && !sRandomPlayerbotMgr.IsRandomBot(target))
                target = nullptr;
        }
        else
        {
            Player* fallback = nullptr;
            for (auto const& [guid, bot] : sRandomPlayerbotMgr.GetAllBots())
            {
                if (!bot || !bot->IsInWorld() || !bot->IsAlive() || !bot->GetGroup() || bot->InBattleground() ||
                    bot->IsBeingTeleported())
                    continue;

                if (bot->InBattlegroundQueue())
                {
                    target = bot;
                    break;
                }

                if (!fallback)
                    fallback = bot;
            }

            if (!target)
                target = fallback;
        }

        if (!target || !target->IsInWorld() || !target->IsAlive() || target->InBattleground())
        {
            handler->PSendSysMessage("ARENAONLY kill: no alive random bot outside a battleground found ({})", name);
            return true;
        }

        bool const queued = target->InBattlegroundQueue();
        bool const grouped = target->GetGroup() != nullptr;
        target->KillSelf(false);
        handler->PSendSysMessage("ARENAONLY kill: bot {} killed on map {}, grouped {}, queued {}, dead {}",
                                 target->GetName(), target->GetMapId(), grouped, queued, target->isDead());
        return true;
    }

    static bool HandleArenaOnlyBotStateCommand(ChatHandler* handler, char const* args)
    {
        std::string const name = args ? args : "";
        Player* bot = name.empty() ? nullptr : ObjectAccessor::FindPlayerByName(name, false);
        if (!bot)
        {
            handler->PSendSysMessage("ARENAONLY botstate: {} not online", name);
            return true;
        }

        handler->PSendSysMessage(
            "ARENAONLY botstate: bot {} {}, health {}, map {}, in bg {}, grouped {}, queued {}, teleporting {}",
            bot->GetName(), bot->isDead() ? (bot->GetCorpse() ? "ghost" : "dead") : "alive", bot->GetHealth(),
            bot->GetMapId(), bot->InBattleground(), bot->GetGroup() != nullptr, bot->InBattlegroundQueue(),
            bot->IsBeingTeleported());
        return true;
    }

    static bool HandleGuildTaskCommand(ChatHandler* handler, char const* args)
    {
        return GuildTaskMgr::HandleConsoleCommand(handler, args);
    }

    static bool HandlePerfMonCommand(ChatHandler* /*handler*/, char const* args)
    {
        if (!strcmp(args, "reset"))
        {
            sPerfMonitor.Reset();
            return true;
        }

        if (!strcmp(args, "tick"))
        {
            sPerfMonitor.PrintStats(true, false);
            sPerfMonitor.DumpJson(true);
            return true;
        }

        if (!strcmp(args, "stack"))
        {
            sPerfMonitor.PrintStats(false, true);
            sPerfMonitor.DumpJson(false);
            return true;
        }

        if (!strcmp(args, "toggle"))
        {
            sPlayerbotAIConfig.PerfMonEnabled = !sPlayerbotAIConfig.PerfMonEnabled;
            if (sPlayerbotAIConfig.PerfMonEnabled)
                LOG_INFO("playerbots", "Performance monitor enabled");
            else
                LOG_INFO("playerbots", "Performance monitor disabled");
            return true;
        }

        sPerfMonitor.PrintStats();
        sPerfMonitor.DumpJson(false);
        return true;
    }

    static bool HandleArenaResetRatingsCommand(ChatHandler* handler, char const* /*args*/)
    {
        uint32 resetMembers = 0;
        uint32 const resetTeams = RandomPlayerbotFactory::ResetBotArenaTeamRatings(resetMembers);
        handler->PSendSysMessage("Reset the ratings of {} bot arena teams ({} members) to the start values.",
                                 resetTeams, resetMembers);
        return true;
    }

    static bool HandleDebugBGCommand(ChatHandler* handler, char const* args)
    {
        return BGTactics::HandleConsoleCommand(handler, args);
    }

    static bool HandleSetSecurityKeyCommand(ChatHandler* handler, char const* args)
    {
        if (!args || !*args)
        {
            handler->PSendSysMessage("Usage: .playerbots account setKey <securityKey>");
            return false;
        }

        Player* player = handler->GetSession()->GetPlayer();
        std::string key = args;

        PlayerbotMgr* mgr = PlayerbotsMgr::instance().GetPlayerbotMgr(player);
        if (mgr)
        {
            mgr->HandleSetSecurityKeyCommand(player, key);
            return true;
        }
        else
        {
            handler->PSendSysMessage("PlayerbotMgr instance not found.");
            return false;
        }
    }

    static bool HandleLinkAccountCommand(ChatHandler* handler, char const* args)
    {
        if (!args || !*args)
            return false;

        char* accountName = strtok((char*)args, " ");
        char* key = strtok(nullptr, " ");

        if (!accountName || !key)
        {
            handler->PSendSysMessage("Usage: .playerbots account link <accountName> <securityKey>");
            return false;
        }

        Player* player = handler->GetSession()->GetPlayer();

        PlayerbotMgr* mgr = PlayerbotsMgr::instance().GetPlayerbotMgr(player);
        if (mgr)
        {
            mgr->HandleLinkAccountCommand(player, accountName, key);
            return true;
        }
        else
        {
            handler->PSendSysMessage("PlayerbotMgr instance not found.");
            return false;
        }
    }

    static bool HandleViewLinkedAccountsCommand(ChatHandler* handler, char const* /*args*/)
    {
        Player* player = handler->GetSession()->GetPlayer();

        PlayerbotMgr* mgr = PlayerbotsMgr::instance().GetPlayerbotMgr(player);
        if (mgr)
        {
            mgr->HandleViewLinkedAccountsCommand(player);
            return true;
        }
        else
        {
            handler->PSendSysMessage("PlayerbotMgr instance not found.");
            return false;
        }
    }

    static bool HandleUnlinkAccountCommand(ChatHandler* handler, char const* args)
    {
        if (!args || !*args)
            return false;

        char* accountName = strtok((char*)args, " ");
        if (!accountName)
        {
            handler->PSendSysMessage("Usage: .playerbots account unlink <accountName>");
            return false;
        }

        Player* player = handler->GetSession()->GetPlayer();

        PlayerbotMgr* mgr = PlayerbotsMgr::instance().GetPlayerbotMgr(player);
        if (mgr)
        {
            mgr->HandleUnlinkAccountCommand(player, accountName);
            return true;
        }
        else
        {
            handler->PSendSysMessage("PlayerbotMgr instance not found.");
            return false;
        }
    }
};

void AddPlayerbotsCommandscripts() { new playerbots_commandscript(); }
