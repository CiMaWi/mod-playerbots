/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <string>
#include <string_view>

#include "AcquaintanceMgr.h"
#include "AssemblyMgr.h"
#include "AuctionFixture.h"
#include "AuctionIndex.h"
#include "AuctionReference.h"
#include "AuctionVisit.h"
#include "Awareness.h"
#include "BankCommands.h"
#include "BattleGroundTactics.h"
#include "BotCircleMgr.h"
#include "BotPastMgr.h"
#include "BotProfessionMgr.h"
#include "BotProfileMgr.h"
#include "BotRecordMgr.h"
#include "BotTraitMgr.h"
#include "BotWatch.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CombatNames.h"
#include "CommandShared.h"
#include "ConfigTables.h"
#include "CraftCommands.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonRunMgr.h"
#include "EncounterBook.h"
#include "EncounterGateCheck.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "FightListValue.h"
#include "Fixture.h"
#include "FriendMgr.h"
#include "GearSweep.h"
#include "GroupPurposeMgr.h"
#include "GuildTaskMgr.h"
#include "ItemFightCommands.h"
#include "ItemUseCommands.h"
#include "LabCopies.h"
#include "LightweightPerf.h"
#include "Loadout.h"
#include "MailCommands.h"
#include "MatchLog.h"
#include "MatchTrace.h"
#include "Metric.h"
#include "MoveSplineInit.h"
#include "NaturalTrace.h"
#include "ObjectiveBoard.h"
#include "PerfMonitor.h"
#include "PictureCommand.h"
#include "PlannerCommands.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotMgr.h"
#include "Population.h"
#include "PvpFlag.h"
#include "PvpGearMgr.h"
#include "PvpThreat.h"
#include "QuestGroupBoard.h"
#include "RandomPlayerbotMgr.h"
#include "Scene.h"
#include "ScriptMgr.h"
#include "SpecTableStrategy.h"
#include "Stage.h"
#include "StepTrace.h"
#include "Tactics.h"
#include "TestCaster.h"
#include "TestPlayer.h"
#include "ThreadCheck.h"
#include "WorldLog.h"
#include "WorldPvp.h"
#include "WorldSession.h"

using namespace Acore::ChatCommands;

// Sends its own error so the core does not append its generic help text.
PlayerbotAI* GetOnlineBotAI(ChatHandler* handler, PlayerIdentifier const& target)
{
    Player* player = target.GetConnectedPlayer();
    PlayerbotAI* botAI = player ? PlayerbotsMgr::instance().GetPlayerbotAI(player) : nullptr;
    if (!botAI)
        handler->SendErrorMessage("{} is not an online bot", target.GetName());
    return botAI;
}

class playerbots_commandscript : public CommandScript
{
public:
    playerbots_commandscript() : CommandScript("playerbots_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable playerbotsDebugCommandTable = {
            {"bg", HandleDebugBGCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsTestPlayerCommandTable = {
            {"login", TestPlayerMgr::HandleLoginCommand, SEC_GAMEMASTER, Console::Yes},
            {"route", TestPlayerMgr::HandleRouteCommand, SEC_GAMEMASTER, Console::Yes},
            {"walk", TestPlayerMgr::HandleWalkCommand, SEC_GAMEMASTER, Console::Yes},
            {"logout", TestPlayerMgr::HandleLogoutCommand, SEC_GAMEMASTER, Console::Yes},
            {"status", TestPlayerMgr::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"whisper", TestPlayerMgr::HandleWhisperCommand, SEC_GAMEMASTER, Console::Yes},
            {"party", TestPlayerMgr::HandlePartyCommand, SEC_GAMEMASTER, Console::Yes},
            {"guild", TestPlayerMgr::HandleGuildChatCommand, SEC_GAMEMASTER, Console::Yes},
            {"channel", TestPlayerMgr::HandleChannelCommand, SEC_GAMEMASTER, Console::Yes},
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
            {"share", TestPlayerMgr::HandleShareCommand, SEC_GAMEMASTER, Console::Yes},
            {"trade", TestPlayerMgr::HandleTradeCommand, SEC_GAMEMASTER, Console::Yes},
            {"readycheck", TestPlayerMgr::HandleReadyCheckCommand, SEC_GAMEMASTER, Console::Yes},
            {"readyanswer", TestPlayerMgr::HandleReadyAnswerCommand, SEC_GAMEMASTER, Console::Yes},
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

        static ChatCommandTable playerbotsAttributesCommandTable = {
            {"pin", LabCopyMgr::HandlePinCommand, SEC_GAMEMASTER, Console::Yes},
            {"unpin", LabCopyMgr::HandleUnpinCommand, SEC_GAMEMASTER, Console::Yes},
            {"show", LabCopyMgr::HandleShowCommand, SEC_GAMEMASTER, Console::Yes},
            {"reapply", LabCopyMgr::HandleReapplyCommand, SEC_GAMEMASTER, Console::Yes},
            {"logout", LabCopyMgr::HandleLogoutCommand, SEC_GAMEMASTER, Console::Yes},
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

        static ChatCommandTable playerbotsPlannerCommandTable = {
            {"status", Planner::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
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

        // Combat foundation CF4: the names no strategy, trigger or action resolves, per class (read-only)
        static ChatCommandTable playerbotsCombatCommandTable = {
            {"names", CombatNames::HandleNamesCommand, SEC_PLAYER, Console::Yes},
            {"table", SpecTableView::HandleTableCommand, SEC_PLAYER, Console::Yes},
            {"mark", HandleCombatMarkCommand, SEC_PLAYER, Console::Yes},
            {"step", HandleCombatStepCommand, SEC_GAMEMASTER, Console::Yes},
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

        // PvE development WPE21: the encounters a person cleared; list prints the opened ones only
        static ChatCommandTable playerbotsEncounterCommandTable = {
            {"list", EncounterBook::HandleListCommand, SEC_PLAYER, Console::Yes},
            {"learn", EncounterBook::HandleLearnCommand, SEC_GAMEMASTER, Console::Yes},
            {"forget", EncounterBook::HandleForgetCommand, SEC_GAMEMASTER, Console::Yes},
            // WPE22: read only, but they read bots' engines, which only the world thread's console may
            {"check", EncounterGateCheck::HandleCheckCommand, SEC_CONSOLE, Console::Yes},
            {"bot", EncounterGateCheck::HandleBotCommand, SEC_CONSOLE, Console::Yes},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"bot", HandlePlayerbotCommand, SEC_PLAYER, Console::No},
            {"exec", HandleExecCommand, SEC_GAMEMASTER, Console::Yes},
            {"do", HandleDoCommand, SEC_CONSOLE, Console::Yes},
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
            {"past", BotPastMgr::HandlePastCommand, SEC_GAMEMASTER, Console::Yes},
            // Shows are read-only; set and clear check for a game master themselves
            {"circle", BotCircleMgr::HandleCircleCommand, SEC_PLAYER, Console::Yes},
            {"acquaintances", AcquaintanceMgr::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"friends", playerbotsFriendsCommandTable},
            {"debug", playerbotsDebugCommandTable},
            {"testplayer", playerbotsTestPlayerCommandTable},
            {"gear", playerbotsGearCommandTable},
            {"pvpgear", playerbotsPvpGearCommandTable},
            {"matchlog", playerbotsMatchLogCommandTable},
            {"attributes", playerbotsAttributesCommandTable},
            {"natural", playerbotsNaturalCommandTable},
            {"population", playerbotsPopulationCommandTable},
            {"planner", playerbotsPlannerCommandTable},
            {"fields", playerbotsFieldsCommandTable},
            {"mail", playerbotsMailCommandTable},
            {"bank", playerbotsBankCommandTable},
            {"craft", playerbotsCraftCommandTable},
            {"worldlog", playerbotsWorldLogCommandTable},
            {"fight", playerbotsFightCommandTable},
            {"combat", playerbotsCombatCommandTable},
            {"fixture", Fixture::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            // Loadouts WLO1b: a bot's talent groups (read only)
            {"loadout", Loadout::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            {"watch", playerbotsWatchCommandTable},
            // Awareness-3 AT3b: a player's own scene recording (only reads the player and the world)
            {"scene", Scene::HandleCommand, SEC_PLAYER, Console::Yes},
            // Awareness-4 AU41: a player put into a recorded scene's moment (it changes the player: a cheat)
            {"stage", Stage::HandleCommand, SEC_GAMEMASTER, Console::Yes},
            // Tests: a bot or a creature casts on order, a bot is hurt (they change the world: cheats)
            {"testcast", TestCaster::HandleCastCommand, SEC_GAMEMASTER, Console::Yes},
            {"testhurt", TestCaster::HandleHurtCommand, SEC_GAMEMASTER, Console::Yes},
            // Class matchups VM4: what a bot saw of an enemy player (read only)
            {"picture", PictureCommand::HandleCommand, SEC_PLAYER, Console::Yes},
            {"item", playerbotsItemCommandTable},
            {"auction", playerbotsAuctionCommandTable},
            {"group", playerbotsGroupCommandTable},
            {"assembly", playerbotsAssemblyCommandTable},
            {"dungeon", playerbotsDungeonCommandTable},
            {"encounter", playerbotsEncounterCommandTable},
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

    static bool HandleRandomPlayerbotCommand(ChatHandler* handler, char const* args)
    {
        return RandomPlayerbotMgr::HandlePlayerbotConsoleCommand(handler, args);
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

    static bool HandleDebugBGCommand(ChatHandler* handler, char const* args)
    {
        return BGTactics::HandleConsoleCommand(handler, args);
    }
};

void AddPlayerbotsCommandscripts()
{
    new playerbots_commandscript();
    AddPlayerbotsAccountCommandscript();
    AddPlayerbotsAwCommandscript();
    AddPlayerbotsBridgeCommandscript();
    AddPlayerbotsLabCommandscript();
    AddPlayerbotsRouteCommandscript();
}
