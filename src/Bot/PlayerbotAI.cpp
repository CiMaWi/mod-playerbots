/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerbotAI.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

#include "AiFactory.h"
#include "AuctionHouseMgr.h"
#include "Awareness.h"
#include "AwarenessWalk.h"
#include "BankMailService.h"
#include "Battleground.h"
#include "BotEvents.h"
#include "BotRpgState.h"
#include "BotTactics.h"
#include "BotTacticsInternal.h"
#include "BotTravel.h"
#include "BotTravelInternal.h"
#include "BridgeQuiet.h"
#include "BudgetValues.h"
#include "CastPayRules.h"
#include "CcState.h"
#include "CellImpl.h"
#include "ChannelMgr.h"
#include "CharacterPackets.h"
#include "ChatHelper.h"
#include "ClassQuestCompletion.h"
#include "CombatNames.h"
#include "CastBreakRules.h"
#include "CombatRecord.h"
#include "CombatTrace.h"
#include "Common.h"
#include "CreatureData.h"
#include "DBCStores.h"
#include "EmoteAction.h"
#include "Engine.h"
#include "EventLog.h"
#include "EventProcessor.h"
#include "ExternalEventHelper.h"
#include "FightEnthusiasm.h"
#include "FleeRules.h"
#include "FocusState.h"
#include "GameObjectData.h"
#include "GameTime.h"
#include "GhostWait.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupPurposeMgr.h"
#include "GuildMgr.h"
#include "HeldTrip.h"
#include "ItemUsable.h"
#include "ItemUse.h"
#include "LFGMgr.h"
#include "LastMovementValue.h"
#include "LastSpellCastValue.h"
#include "LightweightPerf.h"
#include "Log.h"
#include "LogLevelAction.h"
#include "LoneKeys.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "MapMgr.h"
#include "MatchTrace.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NaturalPath.h"
#include "NaturalTrace.h"
#include "NaturalTurn.h"
#include "NewRpgAction.h"
#include "NewRpgDoFish.h"
#include "NewRpgHelpers.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgStrategy.h"
#include "ObjectAccessor.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PetCast.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotGuildMgr.h"
#include "PlayerbotMgr.h"
#include "PlayerbotOperations.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "PvpTestCounters.h"
#include "QuestStatEvents.h"
#include "RBAC.h"
#include "RaceMgr.h"
#include "RandomPlayerbotMgr.h"
#include "ReactionEngine.h"
#include "SayAction.h"
#include "ScriptMgr.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "SkillConfig.h"
#include "SocialMgr.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StallLog.h"
#include "TestConstraintStates.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "TestProbe.h"
#include "ThreadCheck.h"
#include "Transport.h"
#include "TravelLegRules.h"
#include "Unit.h"
#include "UpdateTime.h"
#include "UseBuffsStrategy.h"
#include "Vehicle.h"
#include "WalkState.h"
#include "WorkTally.h"
#include "WorldLog.h"
#include "WorldLogBotState.h"
#include "WorldLogStatus.h"
#include "WorldPvp.h"
#include "WsgRouteState.h"

namespace
{
constexpr uint32 SPELL_TITAN_GRIP = 49152;
constexpr uint32 SPELL_DK_FROST_PRESENCE = 48263;
constexpr uint32 SPELL_GRAVITY_LAPSE_TK = 39432;
constexpr uint32 SPELL_GRAVITY_LAPSE_MGT = 44226;
constexpr uint32 VEHICLE_FLAG_FIXED_POSITION = 0x00200000;
constexpr std::size_t AUCTION_RESULT_BYTES = 3 * sizeof(uint32);  // SMSG_AUCTION_COMMAND_RESULT: id, action, error

// PA17d: a near teleport of a bot that holds a trip (a walk order that a teleport undoes moves nothing, G202): the
// `trip near_teleport` row, reason walk_order (the trip's walk has an order) or no_order, value the jump's yards, alt1
// from_area, alt2 to_area, alt3 order_yd (where it lands from where the last order was given, -1 without one), ref
// the trip; and a route debug line with both points. World thread, before the ack; once per near teleport. Returns
// order_yd
float LogNearTeleport(Player* bot, HeldTrip const& travel)
{
    WorldLocation const& to = bot->GetTeleportDest();
    float const jump = bot->GetExactDist(to.GetPositionX(), to.GetPositionY(), to.GetPositionZ());
    uint32 const fromArea = bot->GetAreaId();
    uint32 const toArea =
        bot->GetMap()->GetAreaId(bot->GetPhaseMask(), to.GetPositionX(), to.GetPositionY(), to.GetPositionZ());
    bool const ordered = !(travel.walkOrderAt == WorldPosition());
    float const orderYards =
        ordered ? travel.walkOrderAt.GetExactDist(to.GetPositionX(), to.GetPositionY(), to.GetPositionZ()) : -1.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "near_teleport", ordered ? "walk_order" : "no_order",
                       jump,
                       {{"from_area", static_cast<float>(fromArea)},
                        {"to_area", static_cast<float>(toArea)},
                        {"order_yd", orderYards}},
                       travel.tripId);
    LOG_DEBUG("playerbots",
              "[Route] {} near teleport from ({:.1f}, {:.1f}, {:.1f}) area {} to ({:.1f}, {:.1f}, {:.1f}) area {}, "
              "{:.1f} yd; the walk's last order at ({:.1f}, {:.1f}, {:.1f}), {:.1f} yd from where it lands, {} still",
              bot->GetName(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), fromArea,
              to.GetPositionX(), to.GetPositionY(), to.GetPositionZ(), toArea, jump, travel.walkOrderAt.GetPositionX(),
              travel.walkOrderAt.GetPositionY(), travel.walkOrderAt.GetPositionZ(), orderYards, travel.walkStill);
    return orderYards;
}

// casttrace: combat_offengine's return row of an open fight (CFM13b; one relaxed load while nothing is traced)
inline void NoteReturn(PlayerbotAI* botAI, std::string_view word)
{
    if (CombatRecord::Any() && botAI->fightTally.IsOpen())
        CombatTrace::OffEngineReturn(botAI, word);
}
}  // namespace

std::vector<std::string> PlayerbotAI::dispel_whitelist = {
    "mutating injection",
    "frostbolt",
    "dreamless sleep",
    "greater dreamless sleep",
    "major dreamless sleep",
};

std::vector<std::string>& split(std::string const s, char delim, std::vector<std::string>& elems);
std::vector<std::string> split(std::string const s, char delim);
char* strstri(char const* str1, char const* str2);
std::string& trim(std::string& s);

std::set<std::string> PlayerbotAI::unsecuredCommands;

PlayerbotChatHandler::PlayerbotChatHandler(Player* pMasterPlayer) : ChatHandler(pMasterPlayer->GetSession()) {}

uint32 PlayerbotChatHandler::extractQuestId(std::string const str)
{
    char* source = (char*)str.c_str();
    char* cId = extractKeyFromLink(source, "Hquest");
    return cId ? atol(cId) : 0;
}

void PacketHandlingHelper::AddHandler(uint16 opcode, std::string const handler) { handlers[opcode] = handler; }

void PacketHandlingHelper::Handle(ExternalEventHelper& helper)
{
    while (!queue.empty())
    {
        WorldPacket packet = queue.top();
        queue.pop(); // remove first so handling can't modify the queue while we're using it

        helper.HandlePacket(handlers, packet);
    }
}

void PacketHandlingHelper::AddPacket(WorldPacket const& packet)
{
    if (packet.empty())
        return;
    // assert(handlers);
    // assert(packet);
    // assert(packet.GetOpcode());
    if (handlers.find(packet.GetOpcode()) != handlers.end())
        queue.push(WorldPacket(packet));
}

PlayerbotAI::PlayerbotAI()
    : PlayerbotAIBase(true),
      rpgState(std::make_unique<BotRpgState>()),
      rpgInfo(rpgState->rpgInfo),
      planner(rpgState->planner),
      bankMail(rpgState->bankMail),
      fightTally(rpgState->fightTally),
      castRefusal(rpgState->castRefusal),
      powerGate(rpgState->powerGate),
      rpgMemos(rpgState->rpgMemos),
      pursuitClocks(rpgState->pursuitClocks),
      bot(nullptr),
      master(nullptr),
      accountId(0),
      aiObjectContext(nullptr),
      currentEngine(nullptr),
      currentState(BOT_STATE_NON_COMBAT),
      chatHelper(this),
      chatFilter(this),
      security(nullptr),
      engineMemory(rpgState->engineMemory),
      engineDropMarks(rpgState->engineDropMarks),
      tactics(std::make_unique<BotTactics>(this, nullptr)),
      botTravel(std::make_unique<BotTravel>(this, nullptr))
{
    for (uint8 i = 0; i < BOT_STATE_MAX; i++)
        engines[i] = nullptr;
}

PlayerbotAI::PlayerbotAI(Player* bot)
    : PlayerbotAIBase(true),
      rpgState(std::make_unique<BotRpgState>()),
      rpgInfo(rpgState->rpgInfo),
      planner(rpgState->planner),
      bankMail(rpgState->bankMail),
      fightTally(rpgState->fightTally),
      castRefusal(rpgState->castRefusal),
      powerGate(rpgState->powerGate),
      rpgMemos(rpgState->rpgMemos),
      pursuitClocks(rpgState->pursuitClocks),
      forceRebuff(bot),
      bot(bot),
      master(nullptr),
      chatHelper(this),
      chatFilter(this),
      security(bot),  // reorder args - whipowill
      engineMemory(rpgState->engineMemory),
      engineDropMarks(rpgState->engineDropMarks),
      tactics(std::make_unique<BotTactics>(this, bot)),
      botTravel(std::make_unique<BotTravel>(this, bot))
{
    if (!bot->isTaxiCheater() && HasCheat((BotCheatMask::taxi)))
        bot->SetTaxiCheater(true);

    accountId = bot->GetSession()->GetAccountId();
    aiObjectContext = AiFactory::createAiObjectContext(bot, this);

    engines[BOT_STATE_COMBAT] = AiFactory::createCombatEngine(bot, this, aiObjectContext);
    engines[BOT_STATE_NON_COMBAT] = AiFactory::createNonCombatEngine(bot, this, aiObjectContext);
    engines[BOT_STATE_DEAD] = AiFactory::createDeadEngine(bot, this, aiObjectContext);
    engines[BOT_STATE_REACTION] = reactionEngine = AiFactory::createReactionEngine(bot, this, aiObjectContext);

    if (sPlayerbotAIConfig.ApplyInstanceStrategies)
        ApplyInstanceStrategies(bot->GetMapId());

    currentEngine = engines[BOT_STATE_NON_COMBAT];
    currentState = BOT_STATE_NON_COMBAT;

    // Combat foundation CF4: once per class, with the engines in place (action constructors read them)
    CombatNames::OnEnginesBuilding(bot, this);

    masterIncomingPacketHandlers.AddHandler(CMSG_GAMEOBJ_USE, "use game object");
    masterIncomingPacketHandlers.AddHandler(CMSG_AREATRIGGER, "area trigger");
    // masterIncomingPacketHandlers.AddHandler(CMSG_GAMEOBJ_USE, "use game object");
    // masterIncomingPacketHandlers.AddHandler(CMSG_LOOT_ROLL, "loot roll");
    masterIncomingPacketHandlers.AddHandler(CMSG_GOSSIP_HELLO, "gossip hello");
    masterIncomingPacketHandlers.AddHandler(CMSG_QUESTGIVER_HELLO, "gossip hello");
    masterIncomingPacketHandlers.AddHandler(CMSG_ACTIVATETAXI, "activate taxi");
    masterIncomingPacketHandlers.AddHandler(CMSG_ACTIVATETAXIEXPRESS, "activate taxi");
    masterIncomingPacketHandlers.AddHandler(CMSG_TAXICLEARALLNODES, "taxi done");
    masterIncomingPacketHandlers.AddHandler(CMSG_TAXICLEARNODE, "taxi done");
    masterIncomingPacketHandlers.AddHandler(CMSG_GROUP_UNINVITE, "uninvite");
    masterIncomingPacketHandlers.AddHandler(CMSG_GROUP_UNINVITE_GUID, "uninvite guid");
    masterIncomingPacketHandlers.AddHandler(CMSG_LFG_TELEPORT, "lfg teleport");
    masterIncomingPacketHandlers.AddHandler(CMSG_CAST_SPELL, "see spell");
    masterIncomingPacketHandlers.AddHandler(CMSG_REPOP_REQUEST, "release spirit");
    masterIncomingPacketHandlers.AddHandler(CMSG_RECLAIM_CORPSE, "revive from corpse");

    botOutgoingPacketHandlers.AddHandler(SMSG_PETITION_SHOW_SIGNATURES, "petition offer");
    botOutgoingPacketHandlers.AddHandler(SMSG_GROUP_INVITE, "group invite");
    botOutgoingPacketHandlers.AddHandler(SMSG_GUILD_INVITE, "guild invite");
    botOutgoingPacketHandlers.AddHandler(BUY_ERR_NOT_ENOUGHT_MONEY, "not enough money");
    botOutgoingPacketHandlers.AddHandler(BUY_ERR_REPUTATION_REQUIRE, "not enough reputation");
    botOutgoingPacketHandlers.AddHandler(SMSG_GROUP_SET_LEADER, "group set leader");
    botOutgoingPacketHandlers.AddHandler(SMSG_FORCE_RUN_SPEED_CHANGE, "check mount state");
    botOutgoingPacketHandlers.AddHandler(SMSG_RESURRECT_REQUEST, "resurrect request");
    botOutgoingPacketHandlers.AddHandler(SMSG_INVENTORY_CHANGE_FAILURE, "cannot equip");
    botOutgoingPacketHandlers.AddHandler(SMSG_TRADE_STATUS, "trade status");
    botOutgoingPacketHandlers.AddHandler(SMSG_TRADE_STATUS_EXTENDED, "trade status extended");
    botOutgoingPacketHandlers.AddHandler(SMSG_LOOT_RESPONSE, "loot response");
    botOutgoingPacketHandlers.AddHandler(SMSG_ITEM_PUSH_RESULT, "item push result");
    botOutgoingPacketHandlers.AddHandler(SMSG_LOOT_ROLL_WON, "loot roll won");
    botOutgoingPacketHandlers.AddHandler(SMSG_PARTY_COMMAND_RESULT, "party command");
    botOutgoingPacketHandlers.AddHandler(SMSG_LEVELUP_INFO, "levelup");
    botOutgoingPacketHandlers.AddHandler(SMSG_LOG_XPGAIN, "xpgain");
    botOutgoingPacketHandlers.AddHandler(SMSG_CAST_FAILED, "cast failed");
    botOutgoingPacketHandlers.AddHandler(SMSG_DUEL_REQUESTED, "duel requested");
    botOutgoingPacketHandlers.AddHandler(SMSG_INVENTORY_CHANGE_FAILURE, "inventory change failure");
    botOutgoingPacketHandlers.AddHandler(SMSG_BATTLEFIELD_STATUS, "bg status");
    botOutgoingPacketHandlers.AddHandler(SMSG_LFG_ROLE_CHECK_UPDATE, "lfg role check");
    botOutgoingPacketHandlers.AddHandler(SMSG_LFG_PROPOSAL_UPDATE, "lfg proposal");
    botOutgoingPacketHandlers.AddHandler(SMSG_TEXT_EMOTE, "receive text emote");
    botOutgoingPacketHandlers.AddHandler(SMSG_EMOTE, "receive emote");
    botOutgoingPacketHandlers.AddHandler(SMSG_ARENA_TEAM_INVITE, "arena team invite");
    botOutgoingPacketHandlers.AddHandler(SMSG_GROUP_DESTROYED, "group destroyed");
    botOutgoingPacketHandlers.AddHandler(SMSG_GROUP_LIST, "group list");

    masterOutgoingPacketHandlers.AddHandler(SMSG_PARTY_COMMAND_RESULT, "party command");
    masterOutgoingPacketHandlers.AddHandler(MSG_RAID_READY_CHECK, "ready check");
    masterOutgoingPacketHandlers.AddHandler(MSG_RAID_READY_CHECK_FINISHED, "ready check finished");
    masterOutgoingPacketHandlers.AddHandler(SMSG_QUESTGIVER_OFFER_REWARD, "questgiver quest details");

    // quest packet
    masterIncomingPacketHandlers.AddHandler(CMSG_QUESTGIVER_COMPLETE_QUEST, "complete quest");
    masterIncomingPacketHandlers.AddHandler(CMSG_QUESTGIVER_ACCEPT_QUEST, "accept quest");
    masterIncomingPacketHandlers.AddHandler(CMSG_QUEST_CONFIRM_ACCEPT, "confirm quest");
    masterIncomingPacketHandlers.AddHandler(CMSG_PUSHQUESTTOPARTY, "quest share");
    botOutgoingPacketHandlers.AddHandler(SMSG_QUESTUPDATE_COMPLETE, "quest update complete");
    botOutgoingPacketHandlers.AddHandler(SMSG_QUESTUPDATE_ADD_KILL, "quest update add kill");
    // SMSG_QUESTUPDATE_ADD_ITEM no longer used
    // botOutgoingPacketHandlers.AddHandler(SMSG_QUESTUPDATE_ADD_ITEM, "quest update add item");
    botOutgoingPacketHandlers.AddHandler(SMSG_QUEST_CONFIRM_ACCEPT, "confirm quest");
}

PlayerbotAI::~PlayerbotAI()
{
    for (uint8 i = 0; i < BOT_STATE_MAX; i++)
    {
        if (engines[i])
            delete engines[i];
    }

    if (aiObjectContext)
        delete aiObjectContext;

    // a timed item use still waiting ends with its row (logout)
    if (bot)
        ItemUse::EndPending(this, bot, ItemUse::UseEvent::LoggedOut);

    if (bot)
        PlayerbotsMgr::instance().RemovePlayerBotData(bot->GetGUID(), true);
}

// The miss switch (Playerbots.Test.MissLog; CS5 design 6.3): a registered pre-gate step whose old guard passes while
// its bit is clear would be skipped. The owners log their own bits; Order, JumpTest and Dismount keep no other state
void PlayerbotAI::LogPreGateMisses() const
{
    uint32 const word = WorkTally::Note(GetWork());
    if ((testConstraints & TestConstraints::STATES) && !(word & BotWork::Constraints))
        LOG_INFO("playerbots", "PreGate miss: Constraints {}", bot->GetName());

    if (BankMail::VisitRuns(bankMail) && !(word & BotWork::Visit))
        LOG_INFO("playerbots", "PreGate miss: Visit {}", bot->GetName());

    tactics->LogPreGateMisses(word);
    botTravel->LogPreGateMisses(word);
}

void PlayerbotAI::UpdateAI(uint32 elapsed, bool minimal)
{
    LightweightPerf::AiScope perf;
    // A stop of the bot's own cast in this update is its own (the trace's stopped row, CF11)
    CombatRecord::OwnUpdate const ownStops(bot);
    // Handle the AI check delay
    TickDelay(elapsed);

    // A test-constrained bot's probe (TestProbe.h, planning WT63c): counts and its 30 s line
    if (TestProbe::On(testConstraints))
        TestProbe::Update(this, nextAICheckDelay);

    // Early return if bot is in invalid state
    if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsBeingTeleported() ||
        bot->GetSession()->IsLoggingOut() || bot->IsDuringRemoveFromWorld())
    {
        botTravel->RequestRecheck();
        if (HasPendingDismount())
            EndWork(BotWork::Dismount);
        botTravel->ForgetMountTrace();
        NoteReturn(this, "invalid_state");
        return;
    }

    // A slow update names its longest timed part (StallLog.h): the parts before the engine have rows of their own
    StallScope const updateScope("PlayerbotAI::UpdateAI", nullptr, bot);

    // A class-quest completion asked before the quest index was ready (upkeep WU21a): one atomic load when none waits
    Planner::ClassQuestCompletion::Drain(bot);

    if (sPlayerbotAIConfig.Lone.TestMissLog)
        LogPreGateMisses();

    // The work mask's first load (CS5 design 6.2): zero skips the order, the constraints and the visit watch; each
    // step re-tests its bit on a fresh load (an applied order can start constraints, a visit or an aboard placement)
    uint32 const early = GetWork();
    if (early)
    {
        // A test's orders and item uses, one named part of a slow update (StallLog.h)
        {
            PerfMonitorScope const ordersScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "PlayerbotAI::UpdateAI orders"));
            // A test's order (TravelOrders) ahead of the reaction and the AI's delays, the engine then runs in this
            // update; so does it for a bot placed aboard until its placement is decided (below)
            if (((early & BotWork::Order) && TravelOrders::TakeAndApply(this, bot)) || (GetWork() & BotWork::Aboard))
                ResetActionDuration();

            // A timed item use is followed to its end (its row), before a new order may meet the bot busy
            if (GetWork() & BotWork::ItemTimed)
                ItemUse::Update(this, bot, getMSTime());

            // A test's item use order (playerbots item use): used on this map thread, the outcome is its ItemUse row
            if (GetWork() & BotWork::ItemOrder)
                ItemUse::TakeOrders(this, bot);

            // A test's usable print (playerbots item usable): the list, the situation and the offer, on this map thread
            if (GetWork() & BotWork::ItemUsable)
                ItemUse::TakeUsablePrints(this, bot);

            // A test's state constraints kept at every update, also on a pet summoned since: the engine passes below
            // can be a minute apart for an idle bot, time enough for a new pet to start a fight
            if (GetWork() & BotWork::Constraints)
                TravelOrders::KeepConstraints(bot, testConstraints);

            // A test's corner walk (`route corner`, pathing PA115a; ordered and followed in TakeAndApply above): the
            // engine's one point move is all the bot does until it ends
            if (TravelOrders::CornerWalking(this))
            {
                NoteReturn(this, "corner_walk");
                return;
            }

            // A test's walk away from a fight (`aw walk`, awareness AW16): posted with the order bit, which
            // TakeAndApply above clears when no order waits, so the walk keeps it; the walk is all the bot does until
            // it ends
            if ((early & BotWork::Order) && AwarenessWalk::Update(this, bot))
            {
                AddWork(BotWork::Order);
                NoteReturn(this, "aw_walk");
                return;
            }
        }

        // A bank, mail or craft visit ends at its deadline, at death or on another map even while the engine that steps
        // it does not run (in combat, dead); its bit goes when no visit runs
        if (GetWork() & BotWork::Visit)
        {
            PerfMonitorScope const visitsScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "PlayerbotAI::UpdateAI visits"));
            if (BankMail::VisitRuns(bankMail))
                BankMail::WatchVisits(this);

            if (!BankMail::VisitRuns(bankMail))
                EndWork(BotWork::Visit);
        }
    }

    // The world log's Flight rows: one compare while the flight state stays
    bool const flying = bot->IsInFlight();
    if (flying != WorldLog::InFlight(worldLog))
        WorldLog::NoteFlightEdge(bot, worldLog, flying);

    // The world log's recorder: a position a second (one compare between them)
    if (WorldLog::Active())
        WorldLog::NotePosition(bot, worldLog, static_cast<int32>(rpgInfo.GetStatus()));

    // World PvP (WP23, WP24, WP38b): the engaged edge and leave check while in PvP combat or engaged, then the fight
    // episode's end (one empty() check and two flags while neither)
    WorldPvp::NoteEpisode(this, bot, getMSTime());

    lastUpdateDiff = elapsed;
    // The work mask's second load: zero skips the timing row and the tactics' pre-gate hook, and travel's registered
    // steps read their bits on fresh loads; the meter counts the updates with work
    uint32 const late = GetWork();
    perf.Count(LightweightPerf::WorkMaskUpdates, (early | late) != 0);

    // The bot time in combat in a started match within the natural cadence's contexts (a PerfMon row only)
    if (late & BotWork::TimingRow)
    {
        if (PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalTiming::Time (combat)"))
            row->Record(static_cast<uint64_t>(elapsed) * 1000);
    }

    // G0e: the natural tracer's pre-gate point, on its own clock (one relaxed load while nothing is traced)
    if (NaturalTrace::Any())
        NaturalTrace::Sample(bot);

    // The fight tally's running part every 50 minutes, at the bot's update also while no combat-engine tick runs
    // (CF.32)
    if (fightTally.IsOpen())
        CombatTally::OnUpdate(this);

    // casttrace: the combat record's sample rows once a second of an open fight, also through a cast (one relaxed
    // load while nothing is traced)
    if (CombatRecord::Any() && combatRecord && fightTally.IsOpen())
        CombatRecord::OnUpdate(this, getMSTime());

    // G5e, G2a and G2g: the tactics' pre-gate hook (the natural stepper, the jump test) while either has work
    if ((late & (BotWork::PreGateStep | BotWork::JumpTest)) && tactics->PreGate(late))
    {
        botTravel->RequestRecheck();
        NoteReturn(this, "pregate");
        return;
    }

    uint32 const maintenanceMs = getMSTime();
    auto* const travel = botTravel->Trip();
    auto const traceTravel = TravelTraceFor(travel);
    botTravel->PreGate(maintenanceMs, travel, traceTravel);

    // Bots send no movement opcodes, so m_lastFallZ stays frozen and Player::IsFalling() (a Z test
    // against it) blocks LFG teleports. Unit::IsFalling() is the flag test, so real falls keep theirs.
    if (!bot->Unit::IsFalling())
        bot->SetFallInformation(0, bot->GetPositionZ());

    // A bot in the engine's fall does not act until it lands (pathing PA34, G236): an action's stop, move or turn
    // would end the fall's spline and leave the bot in the air
    if (Ground::InFall(bot->movespline->isFalling(), bot->movespline->Finalized()))
    {
        if (traceTravel)
            LogTravelGate(*bot, *traceTravel, maintenanceMs, "falling");
        NoteReturn(this, "falling");
        return;
    }

    // Handle cheat options (set bot health and power if cheats are enabled)
    if (bot->IsAlive() &&
        (static_cast<uint32>(GetCheat()) > 0 || static_cast<uint32>(sPlayerbotAIConfig.BotCheatMask) > 0))
    {
        if (HasCheat(BotCheatMask::health))
            bot->SetFullHealth();

        if (HasCheat(BotCheatMask::mana) && bot->getPowerType() == POWER_MANA)
            bot->SetPower(POWER_MANA, bot->GetMaxPower(POWER_MANA));

        if (HasCheat(BotCheatMask::power) && bot->getPowerType() != POWER_MANA)
            bot->SetPower(bot->getPowerType(), bot->GetMaxPower(bot->getPowerType()));
    }

    perf.MarkPregate();

    // The scheduler's events (BotEvents.h): what the server's hooks noted since the last update and the edges this
    // update sees wake the bot. A combat edge ends a wait an action asked for too (unless the bot casts)
    bool isCasting = bot->IsNonMeleeSpellCast(true);
    TakeEvents(isCasting);

    // The engine rule (EngineRules.h, CF9e): an attacked bot enters its combat engine, waits or leaves, before the
    // meal, the reaction, the action delay and the cast wait can hold it. Three loads while out of combat
    if (engineAskDue || inCombat || currentState == BOT_STATE_COMBAT)
        AskEngineRules();

    // A bot that eats or drinks stands up once what its meal restores is full (the user, 2026-11-28): the meal's wait
    // is its longest time. Standing up ends the meal's aura
    if (holdDelay && !inCombat && bot->IsSitState())
    {
        bool const eats = bot->HasAuraType(SPELL_AURA_MOD_REGEN) || bot->HasAuraType(SPELL_AURA_OBS_MOD_HEALTH);
        bool const drinks = bot->HasAuraType(SPELL_AURA_MOD_POWER_REGEN) || bot->HasAuraType(SPELL_AURA_OBS_MOD_POWER);
        if ((eats || drinks) && (!eats || bot->IsFullHealth()) &&
            (!drinks || bot->GetPower(POWER_MANA) >= bot->GetMaxPower(POWER_MANA)))
        {
            bot->SetStandState(UNIT_STAND_STATE_STAND);
            ResetActionDuration();
        }
    }

    bool doMinimalReaction = minimal || !AllowActivity(REACT_ACTIVITY);
    if (UpdateAIReaction(elapsed, doMinimalReaction, !bot->IsInFlight()))
    {
        if (traceTravel)
            LogTravelGate(*bot, *traceTravel, maintenanceMs,
                          doMinimalReaction ? "reaction_minimal" : "reaction_active");
        NoteReturn(this, "reaction");
        return;
    }

    if (!CanUpdateAI())
    {
        if (traceTravel)
            LogTravelGate(*bot, *traceTravel, maintenanceMs, "action_delay");
        NoteReturn(this, "action_delay");
        return;
    }

    if (traceTravel)
        LogTravelGate(*bot, *traceTravel, maintenanceMs, "pre_action");

    // The scheduler's record of this check: what brought it (the idle line, the counts by cause)
    lastCause = std::exchange(sleepCause, BotEvents::Cause::Fallback);
    lastWokenBy = std::exchange(wokenBy, 0);
    if (PerfMonitor::IsEnabled())
        PerfMonitor::CountCall(
            sPerfMonitor.acquire(PERF_MON_TOTAL, std::string("Scheduler check: ") + BotEvents::CauseName(lastCause)));

    // The check's one context probe: the timing refresh, the live test and UpdateAIInternal's store read it
    TacticContext const probed = ProbeTacticContext(bot);
    tactics->RefreshNaturalTiming(probed);

    // G0h3-b where the natural reaction runs (its contexts, combat in a started match, a skill): the opponent memory,
    // the busy bot and the queue-like follow-up
    uint32 const nowMs = getMSTime();
    bool const busyModel = tactics->BusyModel(pvpSkill);
    // The tactics' check hook: the opponent memory, the tracking ring and the interrupt, focus and defensive
    // followers, for a bot the live test admits (the meter's count of live AI checks)
    perf.Count(LightweightPerf::LiveAiChecks, tactics->OnCheck(nowMs, busyModel, probed));

    bool stoppedForKick = false;

    // The next check its draw after the end of the own cast or GCD when that comes before the regular check (the
    // bot's own timer, its stagger left out), else the regular check
    auto const yieldQueued = [this, nowMs](uint32 remainingMs)
    {
        uint32 const checkMs = GetReactDelay();
        uint64 const guid = bot->GetGUID().GetCounter();
        uint32 const regular = checkMs + CheckStaggerMs(guid, checkStaggerMs);
        uint32 const draw = QueueDrawMs(tactics->reactionTypes, SplitMix64((guid << 32) ^ (nowMs + remainingMs)));
        uint32 const delay = QueueCheckDelayMs(remainingMs, regular, draw);
        if (delay >= regular)
        {
            YieldThread(bot, checkMs);
            return;
        }

        nextAICheckDelay = delay;
        lastCheckDelay = delay;
        ++tactics->reactionBusy.QueuedChecks;
        if (PerfMonitor::IsEnabled())
            PerfMonitor::CountBlock(sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalReaction::QueuedCheck"));
    };

    // Handle a spell that is still in its preparing phase (including channeled spells).
    Spell* currentSpell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!currentSpell)
        currentSpell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);

    if (botTravel->LootInteractionExpired() && botTravel->ActiveLootInteraction()->OwnsCast(currentSpell))
    {
        bot->InterruptSpell(currentSpell->GetCurrentContainer());
        currentSpell = nullptr;
    }

    if (currentSpell)
    {
        if (currentSpell->getState() == SPELL_STATE_PREPARING)
        {
            // Allow external scripts to interrupt a cast in progress
            if (spellInterruptRequested)
            {
                spellInterruptRequested = false;
                bot->InterruptSpell(currentSpell->GetCurrentContainer());
                YieldThread(bot, GetReactDelay());
                NoteReturn(this, "cast_interrupt");
                return;
            }

            SpellInfo const* spellInfo = currentSpell->GetSpellInfo();
            if (spellInfo)
            {
                Unit* spellTarget = currentSpell->m_targets.GetUnitTarget();
                // Interrupt if target is dead or spell can't target dead units
                if (spellTarget && !spellTarget->IsAlive() && !spellInfo->IsAllowingDeadTarget())
                {
                    CombatRecord::StopOwnCast(bot, currentSpell, CastBreak::Reason::TargetDead);
                    YieldThread(bot, GetReactDelay());
                    NoteReturn(this, "cast_target_dead");
                    return;
                }

                GameObject* goSpellTarget = currentSpell->m_targets.GetGOTarget();

                if (goSpellTarget && !goSpellTarget->isSpawned())
                {
                    bot->InterruptSpell(currentSpell->GetCurrentContainer());
                    YieldThread(bot, GetReactDelay());
                    NoteReturn(this, "cast_go_gone");
                    return;
                }

                bool isHeal = false;
                bool isSingleTarget = true;

                for (uint8 i = 0; i < 3; ++i)
                {
                    if (!spellInfo->Effects[i].Effect)
                        continue;

                    // Check if spell is a heal
                    if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                        spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                        spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MECHANICAL)
                        isHeal = true;

                    // Check if spell is single-target
                    if ((spellInfo->Effects[i].TargetA.GetTarget() &&
                         spellInfo->Effects[i].TargetA.GetTarget() != TARGET_UNIT_TARGET_ALLY) ||
                        (spellInfo->Effects[i].TargetB.GetTarget() &&
                         spellInfo->Effects[i].TargetB.GetTarget() != TARGET_UNIT_TARGET_ALLY))
                    {
                        isSingleTarget = false;
                    }
                }

                // Interrupt if target ally has full health (heal by other member)
                if (isHeal && isSingleTarget && spellTarget && spellTarget->IsFullHealth())
                {
                    CombatRecord::StopOwnCast(bot, currentSpell, CastBreak::Reason::HealOnFull);
                    YieldThread(bot, GetReactDelay());
                    NoteReturn(this, "cast_full_health");
                    return;
                }

                // Ensure bot is facing target if necessary (G2a: the natural turn where it applies, else the snap)
                if (spellTarget && !bot->HasInArc(CAST_ANGLE_IN_FRONT, spellTarget) &&
                    (spellInfo->FacingCasterFlags & SPELL_FACING_FLAG_INFRONT))
                    FaceTarget(spellTarget, TurnSnapSite::CastUpdate);

                // The own cast as the bot sees it; stopped for a kick (user note 1) the engine runs in this check
                uint32 const ownLeft = static_cast<uint32>(std::max(0, currentSpell->GetCastTimeRemaining()));
                stoppedForKick = tactics->OnOwnCast(currentSpell, ownLeft, busyModel, nowMs);

                if (stoppedForKick)
                {
                    CombatRecord::StopOwnCast(bot, currentSpell, CastBreak::Reason::Interrupt);
                    tactics->reactionBusy.CastEndMs = nowMs;
                }
                else
                {
                    // Wait for spell cast: to its end (the scheduler's timer), an event looks at it before
                    if (busyModel)
                        yieldQueued(ownLeft);
                    else if (tactics->cadenceCombat)
                        YieldThread(bot, GetReactDelay());
                    else
                        SleepUntil(ownLeft);

                    // casttrace: the cast wait's row of an open fight (one relaxed load while nothing is traced)
                    if (CombatRecord::Any() && fightTally.IsOpen())
                        CombatTrace::OffEngineCastWait(this,
                                                       busyModel                ? "queued"
                                                       : tactics->cadenceCombat ? "yield"
                                                                                : "sleep",
                                                       spellInfo->Id, spellTarget, ownLeft);
                    return;
                }
            }
        }
        // Tame Beast's channel (upkeep WU21b-2): the beast fights the hunter through it while the bot stands and
        // channels; at low health the bot breaks it off and fights on this update (its errand stop tries again)
        else if (currentSpell->getState() == SPELL_STATE_CASTING)
        {
            if (NewRpgErrandsAction::HoldTameChannel(this) || NewRpgDoQuestAction::HoldUseChannel(this))
            {
                YieldThread(bot, GetReactDelay());
                NoteReturn(this, "channel_hold");
                return;
            }
            // A fishing trip's channel: the bobber watched at its own short tick (professions WR16b)
            if (NewRpgDoFishAction::HoldFishChannel(this))
            {
                YieldThread(bot, NewRpgDoFishAction::WATCH_TICK_MS);
                NoteReturn(this, "fish_hold");
                return;
            }
            currentSpell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
            if (!currentSpell)
                currentSpell = bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        }
    }
    else if (NewRpgErrandsAction::HoldTameChannel(this))
    {
        // Tame Beast cast again in the fight of the beast that broke its channel (its stun or knockback, WU21b-2)
        YieldThread(bot, GetReactDelay());
        NoteReturn(this, "tame_recast");
        return;
    }

    // An own cast gone before its predicted end (interrupted by the enemy, or for a full-health target) ended by this
    // check at the latest, so its overlap with a later event is not overstated
    if (busyModel && static_cast<int32>(tactics->reactionBusy.CastEndMs - nowMs) > 0 &&
        (!currentSpell || currentSpell->getState() != SPELL_STATE_PREPARING))
        tactics->reactionBusy.CastEndMs = nowMs;

    if (spellInterruptRequested)
    {
        // At this point the preparing-cast branch above did not consume the request.
        // Interrupt a current channel if one still exists; otherwise, clear the stale request.
        if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        {
            spellInterruptRequested = false;
            bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
            YieldThread(bot, GetReactDelay());
            NoteReturn(this, "channel_interrupt");
            return;
        }

        spellInterruptRequested = false;
    }

    // Update the bot's group status (moved to helper function)
    UpdateAIGroupMaster();

    // Update internal AI
    if (tactics->timingScope && PerfMonitor::IsEnabled())
    {
        // A stall scope, as every timer that holds other timers (StallLog.h): it keeps the row and names no stall
        StallScope const wrapperScope("NaturalTiming::UpdateAIInternal (scope)",
                                      sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalTiming::UpdateAIInternal (scope)"));
        UpdateAIInternal(elapsed, minimal);
    }
    else
        UpdateAIInternal(elapsed, minimal);

    RunWorkChain(minimal);

    // A stop the engine's kick did not follow (its trigger or target picked another action): no stop for a while
    if (stoppedForKick)
        tactics->NoteUnfollowedStop(nowMs);

    // The GCD of the spell the bot cast last (its end noted once, when it begins): the queue's follow-up
    if (busyModel && nextAICheckDelay == 0)
    {
        LastSpellCast const& last = aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get();
        SpellInfo const* const info = last.id ? sSpellMgr->GetSpellInfo(last.id) : nullptr;
        if (info && info->StartRecoveryCategory != 0 && bot->GetGlobalCooldownMgr().HasGlobalCooldown(info))
        {
            if (static_cast<int32>(tactics->reactionBusy.GcdEndMs - nowMs) <= 0)
                tactics->reactionBusy.GcdEndMs = nowMs + NaturalGcdMs(bot, info);

            yieldQueued(tactics->reactionBusy.GcdEndMs - nowMs);
            return;
        }
    }

    Sleep();
}

bool PlayerbotAI::UpdateAIReaction(uint32 elapsed, bool minimal, bool canControlSelf)
{
    if (!reactionEngine)
        return false;

    bool reactionFound = false;
    bool const reactionInProgress = reactionEngine->Update(elapsed, minimal, canControlSelf, reactionFound);

    if (reactionFound)
    {
        Reaction const* reaction = reactionEngine->GetReaction();
        if (reaction)
        {
            if (reaction->ShouldInterruptCast())
                CombatRecord::StopOwnCasts(bot, reaction->BreakReason());

            if (reaction->ShouldInterruptMovement())
                bot->StopMoving();
        }
    }

    return reactionInProgress;
}

void PlayerbotAI::SetActionDuration(Action const* action)
{
    if (!action)
        return;

    if (action->IsReaction())
    {
        if (reactionEngine)
            reactionEngine->SetReactionDuration(action);
    }
    else
        PlayerbotAIBase::SetActionDuration(action->GetDuration());
}

// Helper function for UpdateAI to check group membership and handle removal if necessary
void PlayerbotAI::UpdateAIGroupMaster()
{
    if (!bot)
        return;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;

    Group* group = bot->GetGroup();

    // If bot is not in group verify that for is RandomBot before clearing  master and resetting.
    if (!group)
    {
        if (master && sRandomPlayerbotMgr.IsRandomBot(bot))
        {
            SetMaster(nullptr);
            Reset(true);
            ResetStrategies();
        }
        return;
    }

    // Bot in BG, but master no longer part of a group: release master
    // Exclude alt and addclass bots as they rely on current (real player) master, security-wise.
    if (bot->InBattleground() && sRandomPlayerbotMgr.IsRandomBot(bot) && master && !master->GetGroup())
        SetMaster(nullptr);

    PlayerbotAI* masterBotAI = nullptr;
    if (master)
        masterBotAI = GET_PLAYERBOT_AI(master);

    if (!master || (masterBotAI && !IsSelfBot(master)))
    {
        Player* newMaster = FindNewMaster();
        if (newMaster)
        {
            master = newMaster;
            botAI->SetMaster(newMaster);
            botAI->ResetStrategies();

            if (!bot->InBattleground())
            {
                botAI->ChangeStrategy("+follow", BOT_STATE_NON_COMBAT);

                if (botAI->GetMaster() == botAI->GetGroupLeader())
                    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "hello_follow", "Hello, I follow you!", {}));
                else
                    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "hello", "Hello!", {}));
            }
            else
            {
                // we're in a battleground, stay with the pack and focus on objective
                botAI->ChangeStrategy("-follow", BOT_STATE_NON_COMBAT);
            }
        }
        // A bot master in a group with a live purpose goes (groups and guilds WS1a): the member keeps its own engines
        // and planner
        else if (master && sRandomPlayerbotMgr.IsRandomBot(bot) && !bot->InBattleground() &&
                 GroupPurposeMgr::Instance().ServesPurpose(group))
        {
            SetMaster(nullptr);
            botAI->ResetStrategies();
        }
    }
}

void PlayerbotAI::UpdateAIInternal([[maybe_unused]] uint32 elapsed, bool minimal)
{
    if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsBeingTeleported() || bot->IsDuringRemoveFromWorld() ||
        !bot->GetMap())  // instances are created and destroyed on demand
    {
        NoteReturn(this, "no_map");
        return;
    }

    if (TestProbe::On(testConstraints))
        TestProbe::Internal(this);

    if (strategySnapshotRequested.load(std::memory_order_relaxed))
        TakeStrategySnapshot();
    if (combatTableSnapshotRequested.load(std::memory_order_relaxed))
        TakeCombatTableSnapshot();

    if (sPlayerbotAIConfig.Tactics.Enable)
    {
        tacticContext.store(static_cast<uint8>(tactics->GetCheckProbe()), std::memory_order_relaxed);
        // Harness matches keep the "fight enemies" snapshot of .playerbots tactics show current
        if (pvpTestCounting)
            aiObjectContext->GetValue<GuidVector>("fight enemies")->Get();
    }

    // Only build the metric name when the profiler is enabled; acquire() returns nullptr otherwise. A stall scope
    // keeps the row: a slow update names its longest part inside (StallLog.h)
    PerformanceData* internalRow = nullptr;
    if (sPerfMonitor.IsEnabled())
    {
        std::string const mapString = WorldPosition(bot).isOverworld() ? std::to_string(bot->GetMapId()) : "I";
        internalRow = sPerfMonitor.acquire(PERF_MON_TOTAL, "PlayerbotAI::UpdateAIInternal " + mapString);
    }

    StallScope const internalScope("PlayerbotAI::UpdateAIInternal", internalRow, bot);

    ExternalEventHelper helper(aiObjectContext);

    // chat replies, chat commands and packets: named parts of a slow update (StallLog.h). Their rows must not contain
    // "PlayerbotAI::UpdateAIInternal": the pmon report sums those rows as the bots' total time
    if (!chatReplies.empty())
    {
        PerfMonitorScope const repliesScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "PlayerbotAI::UpdateAI replies"));
        for (auto it = chatReplies.begin(); it != chatReplies.end();)
        {
            time_t checkTime = it->m_time;
            if (checkTime && time(0) < checkTime)
            {
                ++it;
                continue;
            }

            ChatReplyAction::ChatReplyDo(bot, it->m_type, it->m_guid1, it->m_msg, it->m_chanName, it->m_name);
            it = chatReplies.erase(it);
        }
    }

    if (!chatCommands.empty())
    {
        PerfMonitorScope const commandsScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "PlayerbotAI::UpdateAI commands"));
        HandleCommands();
    }

    // logout if logout timer is ready or if instant logout is possible
    if (bot->GetSession()->IsLoggingOut())
    {
        WorldSession* botWorldSessionPtr = bot->GetSession();
        bool logout = botWorldSessionPtr->ShouldLogOut(time(nullptr));

        if (!master || !master->IsInWorld() || !master->GetSession() || !master->GetSession()->GetPlayer())
            logout = true;

        if (bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING) || bot->HasUnitState(UNIT_STATE_IN_FLIGHT) ||
            botWorldSessionPtr->HasPermission(rbac::RBAC_PERM_INSTANT_LOGOUT))
        {
            logout = true;
        }

        if (master && master->IsInWorld() &&
            (master->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_RESTING) || master->HasUnitState(UNIT_STATE_IN_FLIGHT) ||
             (master->GetSession() &&
              master->GetSession()->HasPermission(rbac::RBAC_PERM_INSTANT_LOGOUT))))
        {
            logout = true;
        }

        if (logout)
        {
            // Map thread: the logout runs on the world thread (the operation picks the holder that holds the bot)
            PlayerbotWorldThreadProcessor::instance().QueueOperation(
                std::make_unique<BotLogoutOperation>(bot->GetGUID()));
            SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
            NoteReturn(this, "logout");
            return;
        }

        SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
        NoteReturn(this, "logout");
        return;
    }

    {
        PerfMonitorScope const packetsScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "PlayerbotAI::UpdateAI packets"));
        botOutgoingPacketHandlers.Handle(helper);
        masterIncomingPacketHandlers.Handle(helper);
        masterOutgoingPacketHandlers.Handle(helper);
    }

    // awareness AW5: a FightEnemy row for each unit that entered the open fight since the last update, before this
    // update's actions (an attack the bot makes on it now is no cause of its entry); here, not in the engine, so a
    // test's passive bot (no engine runs) records its joiners too; AW57: on awareness's own fight, with the log off too
    if (awareness && awareness->fightOpen)
        Awareness::OnFightTick(this);
    // awareness AW17 (§3.10 part 4): the flight's step at every update of a fleeing bot, before its engine; a dead bot
    // reaches it too (the dead engine has no retreat), and it is not tied to the fight's open (the tally closes the
    // fight before the reset is seen)
    if (awareness && awareness->fleeing)
        Awareness::OnFlightTick(this);
    // LT1b: the way the bot came, a flight's fallback point
    else if (awareness)
        Awareness::KeepTrail(this);

    DoNextAction(minimal);

    // G2c: after the action, the strafes between casts, the hops' cast clock and the end of a walked leg (only with
    // Natural.Path.Enable and a Strafe, Hops or Walk flag; NaturalPath.h)
    PathConfig const& naturalPath = sPlayerbotAIConfig.NaturalPath;
    if (!minimal && naturalPath.Enable &&
        (naturalPath.StrafeEnable || naturalPath.HopsEnable || naturalPath.WalkEnable))
        FollowNaturalPath(this, bot, getMSTime());
}

void PlayerbotAI::HandleCommands()
{
    ExternalEventHelper helper(aiObjectContext);

    for (auto it = chatCommands.begin(); it != chatCommands.end();)
    {
        time_t& checkTime = it->GetTime();
        if (checkTime && time(nullptr) < checkTime)
        {
            ++it;
            continue;
        }

        // The sender may have logged out or lost permission while the command waited; drop it silently.
        Player* owner = ObjectAccessor::FindPlayer(it->GetOwnerGuid());
        if (!owner || !GetSecurity()->CheckLevelFor(it->GetRequiredLevel(), true, owner))
        {
            it = chatCommands.erase(it);
            continue;
        }

        std::string const& command = it->GetCommand();
        if (command.empty())
        {
            it = chatCommands.erase(it);
            continue;
        }

        if (!helper.ParseChatCommand(command, owner) && it->GetType() == CHAT_MSG_WHISPER)
        {
            // ostringstream out; out << "Unknown command " << command;
            // TellPlayer(out);
            // helper.ParseChatCommand("help");
        }

        it = chatCommands.erase(it);
    }
}

std::map<std::string, ChatMsg> chatMap;
void PlayerbotAI::HandleCommand(uint32 type, std::string const& text, Player& fromPlayer, const uint32 lang)
{
    if (!bot)
        return;

    std::string filtered = text;

    if (!IsAllowedCommand(filtered) && !GetSecurity()->CheckLevelFor(PlayerbotSecurityLevel::PLAYERBOT_SECURITY_INVITE,
                                                                     type != CHAT_MSG_WHISPER, &fromPlayer))
        return;

    if (type == CHAT_MSG_ADDON)
        return;

    if (filtered.find("BOT\t") == 0)  // Mangosbot has BOT prefix so we remove that.
        filtered = filtered.substr(4);
    else if (lang == LANG_ADDON)  // Other addon messages should not command bots.
        return;

    if (type == CHAT_MSG_SYSTEM)
        return;

    if (filtered.find(sPlayerbotAIConfig.CommandSeparator) != std::string::npos)
    {
        std::vector<std::string> commands;
        split(commands, filtered, sPlayerbotAIConfig.CommandSeparator.c_str());
        for (std::vector<std::string>::iterator i = commands.begin(); i != commands.end(); ++i)
        {
            HandleCommand(type, *i, fromPlayer);
        }
        return;
    }

    if (!sPlayerbotAIConfig.CommandPrefix.empty())
    {
        if (filtered.find(sPlayerbotAIConfig.CommandPrefix) != 0)
            return;

        filtered = filtered.substr(sPlayerbotAIConfig.CommandPrefix.size());
    }

    if (chatMap.empty())
    {
        chatMap["#w "] = CHAT_MSG_WHISPER;
        chatMap["#p "] = CHAT_MSG_PARTY;
        chatMap["#r "] = CHAT_MSG_RAID;
        chatMap["#a "] = CHAT_MSG_ADDON;
        chatMap["#g "] = CHAT_MSG_GUILD;
    }
    currentChat = std::pair<ChatMsg, time_t>(CHAT_MSG_WHISPER, 0);
    for (std::map<std::string, ChatMsg>::iterator i = chatMap.begin(); i != chatMap.end(); ++i)
    {
        if (filtered.find(i->first) == 0)
        {
            filtered = filtered.substr(3);
            currentChat = std::pair<ChatMsg, time_t>(i->second, time(0) + 2);
            break;
        }
    }

    filtered = chatFilter.Filter(trim((std::string&)filtered));
    if (filtered.empty())
        return;

    // Security gate for all commands, including "debug" (same rule as the Player* overload).
    if (!IsAllowedCommand(filtered) &&
        !GetSecurity()->CheckLevelFor(PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL,
                                      type != CHAT_MSG_WHISPER, &fromPlayer))
        return;

    if (filtered.substr(0, 6) == "debug ")
    {
        std::string response = HandleRemoteCommand(filtered.substr(6));
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_ADDON, LANG_ADDON, bot->GetGUID(), {}, response, CHAT_TAG_NONE,
                                     bot->GetName());
        ServerFacade::instance().SendPacket(&fromPlayer, &data);
        return;
    }

    bool const allowedCommand = IsAllowedCommand(filtered);

    PlayerbotSecurityLevel const requiredLevel =
        allowedCommand ? PLAYERBOT_SECURITY_DENY_ALL : PLAYERBOT_SECURITY_ALLOW_ALL;

    if (type == CHAT_MSG_RAID_WARNING && filtered.find(bot->GetName()) != std::string::npos &&
        filtered.find("award") == std::string::npos)
    {
        chatCommands.push_back(ChatCommandHolder("warning", fromPlayer.GetGUID(), requiredLevel, type));
        return;
    }

    if ((filtered.size() > 2 && filtered.substr(0, 2) == "d ") ||
        (filtered.size() > 3 && filtered.substr(0, 3) == "do "))
    {
        Event event("do", "", &fromPlayer);
        std::string action = filtered.substr(filtered.find(" ") + 1);
        DoSpecificAction(action, event);
    }

    if (ChatHelper::parseValue("command", filtered).substr(0, 3) == "do ")
    {
        Event event("do", "", &fromPlayer);
        std::string action = ChatHelper::parseValue("command", filtered);
        action = action.substr(3);
        DoSpecificAction(action, event);
    }
    else if (type != CHAT_MSG_WHISPER && filtered.size() > 6 && filtered.substr(0, 6) == "queue ")
    {
        std::string remaining = filtered.substr(filtered.find(" ") + 1);
        int index = 1;
        Group* group = bot->GetGroup();
        if (group)
        {
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                if (ref->GetSource() == master)
                    continue;

                if (ref->GetSource() == bot)
                    break;

                index++;
            }
        }

        chatCommands.push_back(
            ChatCommandHolder(remaining, fromPlayer.GetGUID(), requiredLevel, type, time(0) + index));
    }
    else if (filtered == "reset")
    {
        Reset(true);
    }

    // TODO: missing implementation to port
    /*else if (filtered == "logout")
    {
        if (!(bot->IsStunnedByLogout() || bot->GetSession()->IsLoggingOut()))
        {
            if (type == CHAT_MSG_WHISPER)
                TellPlayer(&fromPlayer, BOT_TEXT("logout_start"));

            if (master && master->GetPlayerbotMgr())
                SetShouldLogOut(true);
        }
    }
    else if (filtered == "logout cancel")
    {
        if (bot->IsStunnedByLogout() || bot->GetSession()->IsLoggingOut())
        {
            if (type == CHAT_MSG_WHISPER)
                TellPlayer(&fromPlayer, BOT_TEXT("logout_cancel"));

            WorldPacket p;
            bot->GetSession()->HandleLogoutCancelOpcode(p);
            SetShouldLogOut(false);
        }
    }
    else if ((filtered.size() > 5) && (filtered.substr(0, 5) == "wait ") && (filtered.find("wait for attack") ==
    std::string::npos))
    {
        std::string remaining = filtered.substr(filtered.find(" ") + 1);
        uint32 delay = atof(remaining.c_str()) * IN_MILLISECONDS;
        if (delay > 20000)
        {
            bot->TellMaster(&fromPlayer, "Max wait time is 20 seconds!");
            return;
        }

        IncreaseAIInternalUpdateDelay(delay);
        isWaiting = true;
        TellPlayer(&fromPlayer, "Waiting for " + remaining + " seconds!");
        return;
    }*/

    else
    {
        chatCommands.push_back(ChatCommandHolder(filtered, fromPlayer.GetGUID(), requiredLevel, type));
    }
}

void PlayerbotAI::HandleTeleportAck()
{
    if (!bot || !bot->GetSession())
        return;

    // Skip acknowledgment for SelfBots. The player's client handles that.
    if (IsSelfBot(bot))
        return;

    /*
     * FAR TELEPORT (worldport / map change)
     * Player may NOT be in world or grid here.
     * Handle this FIRST.
     */
    if (bot->IsBeingTeleportedFar())
    {
        bot->GetSession()->HandleMoveWorldportAck();

        // after worldport ACK the player should be in a valid map
        if (!bot->GetMap())
        {
            LOG_ERROR("playerbot", "Bot {} has no map after worldport ACK", bot->GetGUID().ToString());
            return;
        }

        // apply instance-related strategies after map attach
        if (sPlayerbotAIConfig.ApplyInstanceStrategies)
            ApplyInstanceStrategies(bot->GetMapId(), true);

        if (sPlayerbotAIConfig.RestrictHealerDPS)
            EvaluateHealerDpsStrategy();

        // reset AI state after teleport; a trip in progress goes on (a portal or a cross-map flight leg ends here)
        Reset(true, true);

        // clear movement only AFTER teleport is finalized and bot is in world. Skip during a taxi map-transfer
        if (bot->IsInWorld() && bot->GetMotionMaster() && !bot->IsInFlight())
        {
            bot->GetMotionMaster()->Clear(true);
            bot->StopMoving();
        }

        // simulate far teleport latency (cmangos-style)
        SetNextCheckDelay(urand(2000, 5000));
        return;
    }

    /*
     * NEAR TELEPORT (same map / instance)
     * Player MUST be in world (and in grid).
     */
    if (bot->IsBeingTeleportedNear())
    {
        if (!bot->IsInWorld())
            return;

        Player* plMover = bot->m_mover ? bot->m_mover->ToPlayer() : nullptr;
        if (!plMover)
            return;

        // A running mailbox or bank visit ends with its row: its walk was planned from where the bot stood, the spot in
        // reach, and getting back from where it lands is the travel errand's job (WB.12)
        BankMail::EndVisits(this, BankMail::VisitEnd::Teleport);

        // PA17d: a near teleport during a trip says where from and where to (the bot still stands where it was)
        // A landing beyond a direct walk from the walk's last order ends the leg as a replan, with no order from where
        // it lands (pathing PA115e; NewRpgTravelAction::MoveFarTo reads it)
        if (HeldTrip* trip = botTravel->Trip())
            if (LogNearTeleport(bot, *trip) > TravelRoute::DIRECT_YARDS)
                trip->walkRefused = TravelLegs::FailReason::Moved;

        WorldPacket p(MSG_MOVE_TELEPORT_ACK, 20);
        p << plMover->GetPackGUID();
        p << uint32(0);  // flags
        p << uint32(0);  // time

        bot->GetSession()->HandleMoveTeleportAck(p);

        // clear movement after successful relocation
        if (bot->GetMotionMaster())
        {
            bot->GetMotionMaster()->Clear(true);
            bot->StopMoving();
        }

        // simulate near teleport latency
        SetNextCheckDelay(urand(1000, 2000));
        return;
    }
}

void PlayerbotAI::Reset(bool full, bool farTeleport)
{
    botTravel->CancelLootInteraction("reset");
    EndWork(BotWork::Dismount);
    botTravel->ForgetMountTrace();
    // The RPG state starts over; a bank or mail visit ends with its row and the knowledge survives the reset
    // (BankMail::AfterReset). Also on a far teleport during a flight (a taxi path crossing maps), which skips the rest
    auto const resetRpgState = [this, farTeleport]()
    {
        BankMail::EndVisits(this, farTeleport ? BankMail::VisitEnd::Teleport : BankMail::VisitEnd::Reset);
        RpgStatus::Reset(this, farTeleport);
        bankMail = BankMail::AfterReset(bankMail);  // the knowledge stays
    };
    if (bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
    {
        if (farTeleport)
            resetRpgState();
        return;
    }

    WorldSession* botWorldSessionPtr = bot->GetSession();
    bool logout = botWorldSessionPtr->ShouldLogOut(time(nullptr));

    // cancel logout
    if (!logout && bot->GetSession()->IsLoggingOut())
    {
        WorldPackets::Character::LogoutCancel data = WorldPacket(CMSG_LOGOUT_CANCEL);
        bot->GetSession()->HandleLogoutCancelOpcode(data);
        TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "logout_cancel", "Logout cancelled!", {}));
    }

    currentEngine = engines[BOT_STATE_NON_COMBAT];
    currentState = BOT_STATE_NON_COMBAT;
    ResetActionDuration();
    if (reactionEngine)
        reactionEngine->ResetReactions();
    whispers.clear();

    aiObjectContext->GetValue<Unit*>("old target")->Set(nullptr);
    aiObjectContext->GetValue<Unit*>("current target")->Set(nullptr);
    aiObjectContext->GetValue<GuidVector>("prioritized targets")->Reset();
    aiObjectContext->GetValue<ObjectGuid>("pull target")->Set(ObjectGuid::Empty);
    aiObjectContext->GetValue<ObjectGuid>("pull strategy target")->Set(ObjectGuid::Empty);
    aiObjectContext->GetValue<GuidPosition>("rpg target")->Set(GuidPosition());
    aiObjectContext->GetValue<LootObject>("loot target")->Set(LootObject());
    aiObjectContext->GetValue<uint32>("lfg proposal")->Set(0);
    bot->SetTarget();

    LastSpellCast& lastSpell = aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get();
    lastSpell.Reset();

    if (full)
    {
        aiObjectContext->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
        aiObjectContext->GetValue<LastMovement&>("last area trigger")->Get().Set(nullptr);
        aiObjectContext->GetValue<LastMovement&>("last taxi")->Get().Set(nullptr);
        aiObjectContext->GetValue<TravelTarget*>("travel target")
            ->Get()
            ->setTarget(TravelMgr::instance().nullTravelDestination, TravelMgr::instance().nullWorldPosition, true);
        aiObjectContext->GetValue<TravelTarget*>("travel target")->Get()->setStatus(TRAVEL_STATUS_EXPIRED);
        aiObjectContext->GetValue<TravelTarget*>("travel target")->Get()->setExpireIn(1000);
        resetRpgState();
    }

    aiObjectContext->GetValue<GuidSet&>("ignore rpg target")->Get().clear();

    bot->GetMotionMaster()->Clear();
    bot->CastStop();

    if (full)
    {
        for (uint8 i = 0; i < BOT_STATE_MAX; i++)
        {
            engines[i]->Init();
        }
    }
}

void PlayerbotAI::LeaveOrDisbandGroup(char const* cause)
{
    if (!bot || !bot->GetGroup() || IsSelfBot(bot))
        return;

    EventLog::Emit(bot, EventLog::EventType::GroupLeave, cause, bot->GetGroup()->GetGUID().GetCounter());
    WorldPacket* packet = new WorldPacket(CMSG_GROUP_DISBAND);
    bot->GetSession()->QueuePacket(packet);
}

bool PlayerbotAI::IsAllowedCommand(std::string const text)
{
    if (unsecuredCommands.empty())
    {
        unsecuredCommands.insert("who");
        unsecuredCommands.insert("wts");
        unsecuredCommands.insert("sendmail");
        unsecuredCommands.insert("invite");
        unsecuredCommands.insert("leave");
        unsecuredCommands.insert("lfg");
        unsecuredCommands.insert("pvp stats");
        unsecuredCommands.insert("rpg status");
    }

    for (std::set<std::string>::iterator i = unsecuredCommands.begin(); i != unsecuredCommands.end(); ++i)
    {
        if (text.find(*i) == 0)
        {
            return true;
        }
    }

    return false;
}

void PlayerbotAI::HandleCommand(uint32 type, std::string const text, Player* fromPlayer)
{
    if (!GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, type != CHAT_MSG_WHISPER, fromPlayer))
        return;

    if (type == CHAT_MSG_ADDON)
        return;

    if (type == CHAT_MSG_SYSTEM)
        return;

    if (text.find(sPlayerbotAIConfig.CommandSeparator) != std::string::npos)
    {
        std::vector<std::string> commands;
        split(commands, text, sPlayerbotAIConfig.CommandSeparator.c_str());
        for (std::vector<std::string>::iterator i = commands.begin(); i != commands.end(); ++i)
        {
            HandleCommand(type, *i, fromPlayer);
        }

        return;
    }

    std::string filtered = text;
    if (!sPlayerbotAIConfig.CommandPrefix.empty())
    {
        if (filtered.find(sPlayerbotAIConfig.CommandPrefix) != 0)
            return;

        filtered = filtered.substr(sPlayerbotAIConfig.CommandPrefix.size());
    }

    if (chatMap.empty())
    {
        chatMap["#w "] = CHAT_MSG_WHISPER;
        chatMap["#p "] = CHAT_MSG_PARTY;
        chatMap["#r "] = CHAT_MSG_RAID;
        chatMap["#a "] = CHAT_MSG_ADDON;
        chatMap["#g "] = CHAT_MSG_GUILD;
    }

    currentChat = std::pair<ChatMsg, time_t>(CHAT_MSG_WHISPER, 0);
    for (std::map<std::string, ChatMsg>::iterator i = chatMap.begin(); i != chatMap.end(); ++i)
    {
        if (filtered.find(i->first) == 0)
        {
            filtered = filtered.substr(3);
            currentChat = std::pair<ChatMsg, time_t>(i->second, time(nullptr) + 2);
            break;
        }
    }

    filtered = chatFilter.Filter(trim(filtered));
    if (filtered.empty())
        return;

    // Gate "debug" to prevent AI state leaking to INVITE-level players.
    if (!IsAllowedCommand(filtered) &&
        (!GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_ALLOW_ALL, type != CHAT_MSG_WHISPER, fromPlayer)))
        return;

    if (filtered.substr(0, 6) == "debug ")
    {
        std::string const response = HandleRemoteCommand(filtered.substr(6));
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, (ChatMsg)type, type == CHAT_MSG_ADDON ? LANG_ADDON : LANG_UNIVERSAL, bot,
                                     nullptr, response.c_str());
        fromPlayer->SendDirectMessage(&data);
        return;
    }
    bool const allowedCommand = IsAllowedCommand(filtered);

    PlayerbotSecurityLevel const requiredLevel =
        allowedCommand ? PLAYERBOT_SECURITY_INVITE : PLAYERBOT_SECURITY_ALLOW_ALL;

    if (type == CHAT_MSG_RAID_WARNING && filtered.find(bot->GetName()) != std::string::npos &&
        filtered.find("award") == std::string::npos)
    {
        chatCommands.push_back(ChatCommandHolder("warning", fromPlayer->GetGUID(), requiredLevel, type));
        return;
    }

    if ((filtered.size() > 2 && filtered.substr(0, 2) == "d ") ||
        (filtered.size() > 3 && filtered.substr(0, 3) == "do "))
    {
        std::string const action = filtered.substr(filtered.find(" ") + 1);
        DoSpecificAction(action);
    }
    else if (type != CHAT_MSG_WHISPER && filtered.size() > 6 && filtered.substr(0, 6) == "queue ")
    {
        std::string const remaining = filtered.substr(filtered.find(" ") + 1);
        uint32 index = 1;

        if (Group* group = bot->GetGroup())
        {
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            {
                if (ref->GetSource() == master)
                    continue;

                if (ref->GetSource() == bot)
                    break;

                ++index;
            }
        }

        chatCommands.push_back(
            ChatCommandHolder(remaining, fromPlayer->GetGUID(), requiredLevel, type, time(nullptr) + index));
    }
    else if (filtered == "reset")
    {
        Reset(true);
    }
    else if (filtered == "logout")
    {
        if (bot->GetSession()->IsLoggingOut())
            return;

        // Verify the command came from this bot's master. Also handles nullptr
        if (fromPlayer != master)
        {
            if (type == CHAT_MSG_WHISPER)
            {
                std::string message = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                    "bot_not_your_master", "You are not my master!", {});
                bot->Whisper(message, LANG_UNIVERSAL, fromPlayer);
            }
            return;
        }

        PlayerbotMgr* masterBotMgr = GET_PLAYERBOT_MGR(master);
        if (!masterBotMgr)
            return;

        // Only respond if this bot is in master's collection (alt/addclass)
        if (masterBotMgr->GetPlayerBot(bot->GetGUID()))
        {
            if (type == CHAT_MSG_WHISPER)
            {
                std::string message = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                    "logout_start", "I'm logging out!", {});
                TellMaster(message);
            }

            // Commands can arrive on a map thread (a bot's whisper, an action): the logout runs on the world thread
            PlayerbotWorldThreadProcessor::instance().QueueOperation(
                std::make_unique<BotLogoutOperation>(bot->GetGUID()));
        }
        else if (type == CHAT_MSG_WHISPER)
        {
            std::string message = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "bot_rndbot_no_logout", "You can't command me to logout!", {});
            TellMaster(message);
        }
    }
    else if (filtered == "logout cancel")
    {
        if (!bot->GetSession()->IsLoggingOut())
            return;

        if (type == CHAT_MSG_WHISPER)
        {
            std::string message = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "logout_cancel", "Logout cancelled!", {});
            TellMaster(message);
        }

        WorldPackets::Character::LogoutCancel data = WorldPacket(CMSG_LOGOUT_CANCEL);
        bot->GetSession()->HandleLogoutCancelOpcode(data);
    }
    else
    {
        chatCommands.push_back(ChatCommandHolder(filtered, fromPlayer->GetGUID(), requiredLevel, type));
    }
}

void PlayerbotAI::HandleBotOutgoingPacket(WorldPacket const& packet)
{
    if (packet.empty())
        return;

    if (!bot || !bot->IsInWorld() || bot->IsDuringRemoveFromWorld())
        return;

    // G2a: a cast the core refused for the facing arc (tactics.faceFails; the snap and the natural facing alike).
    // SMSG_CAST_FAILED: cast count (uint8), spell id (uint32), result (uint8).
    if (pvpTestCounting && packet.GetOpcode() == SMSG_CAST_FAILED && packet.size() > 5 &&
        packet.read<uint8>(5) == SPELL_FAILED_UNIT_NOT_INFRONT)
        CountTactic(TacticCounter::FaceFails);

    // The work chain (questing WQ55): the loot window the bot asked for is open, its next check takes the loot
    if (packet.GetOpcode() == SMSG_LOOT_RESPONSE)
        Notify(BotEvents::Packet);

    switch (packet.GetOpcode())
    {
        case SMSG_SPELL_FAILURE:
        {
            WorldPacket p(packet);
            p.rpos(0);
            ObjectGuid casterGuid;
            p >> casterGuid.ReadAsPacked();
            if (casterGuid != bot->GetGUID())
                return;
            uint8 count, result;
            uint32 spellId;
            p >> count >> spellId >> result;
            SpellInterrupted(spellId);
            return;
        }
        case SMSG_SPELL_DELAYED:
        {
            WorldPacket p(packet);
            p.rpos(0);
            ObjectGuid casterGuid;
            p >> casterGuid.ReadAsPacked();
            if (casterGuid != bot->GetGUID())
                return;

            uint32 delaytime;
            p >> delaytime;
            if (delaytime <= 1000)
                IncreaseNextCheckDelay(delaytime);
            return;
        }
        case SMSG_EMOTE:  // do not react to NPC emotes
        {
            WorldPacket p(packet);
            ObjectGuid source;
            uint32 emoteId;
            p.rpos(0);
            p >> emoteId >> source;
            if (source.IsPlayer())
                botOutgoingPacketHandlers.AddPacket(packet);

            return;
        }
        case SMSG_MESSAGECHAT:  // do not react to self or if not ready to reply
        {
            if (!sPlayerbotAIConfig.RandomBotTalk)
                return;

            if (!AllowActivity())
                return;

            WorldPacket p(packet);
            if (!p.empty() && (p.GetOpcode() == SMSG_MESSAGECHAT || p.GetOpcode() == SMSG_GM_MESSAGECHAT))
            {
                p.rpos(0);
                uint8 msgtype, chatTag;
                uint32 lang, textLen, unused;
                ObjectGuid guid1, guid2;
                std::string name = "";
                std::string chanName = "";
                std::string message = "";

                p >> msgtype >> lang;
                p >> guid1 >> unused;
                if (guid1.IsEmpty() || p.size() > p.DEFAULT_SIZE)
                    return;

                if (lang == LANG_ADDON)
                        return;

                if (p.GetOpcode() == SMSG_GM_MESSAGECHAT)
                {
                    p >> textLen;
                    p >> name;
                }

                switch (msgtype)
                {
                    case CHAT_MSG_CHANNEL:
                        p >> chanName;
                        [[fallthrough]];
                    case CHAT_MSG_SAY:
                    case CHAT_MSG_PARTY:
                    case CHAT_MSG_YELL:
                    case CHAT_MSG_WHISPER:
                    case CHAT_MSG_GUILD:
                        p >> guid2;
                        p >> textLen >> message >> chatTag;
                        break;
                    default:
                        return;
                }

                if (chanName == "World")
                    return;

                // do not reply to self but always try to reply to real player
                if (guid1 != bot->GetGUID())
                {
                    time_t lastChat = GetAiObjectContext()->GetValue<time_t>("last said", "chat")->Get();
                    bool isPaused = time(0) < lastChat;
                    bool isFromFreeBot = false;
                    sCharacterCache->GetCharacterNameByGuid(guid1, name);
                    uint32 accountId = sCharacterCache->GetCharacterAccountIdByGuid(guid1);
                    isFromFreeBot = sPlayerbotAIConfig.IsInRandomAccountList(accountId);
                    bool isMentioned = message.find(bot->GetName()) != std::string::npos;

                    // ChatChannelSource chatChannelSource = GetChatChannelSource(bot, msgtype, chanName);

                    // random bot speaks, chat CD
                    if (isFromFreeBot && isPaused)
                        return;

                    // BG: react only if mentioned or if not channel and real player spoke
                    if (bot->InBattleground() && !(isMentioned || (msgtype != CHAT_MSG_CHANNEL && !isFromFreeBot)))
                        return;

                    if (HasGameClientMaster() && guid1 != GetMaster()->GetGUID())
                        return;

                    auto itemIds = GetChatHelper()->ExtractAllItemIds(message);
                    if (message.starts_with(sPlayerbotAIConfig.ToxicLinksPrefix) &&
                        (itemIds.size() > 0 || GetChatHelper()->ExtractAllQuestIds(message).size() > 0) &&
                        sPlayerbotAIConfig.ToxicLinksRepliesChance)
                    {
                        if (urand(0, 50) > 0 || urand(1, 100) > sPlayerbotAIConfig.ToxicLinksRepliesChance)
                            return;
                    }
                    else if (itemIds.count(19019) && sPlayerbotAIConfig.ThunderfuryRepliesChance)
                    {
                        if (urand(0, 60) > 0 || urand(1, 100) > sPlayerbotAIConfig.ThunderfuryRepliesChance)
                            return;
                    }
                    else
                    {
                        if (isFromFreeBot && urand(0, 20))
                            return;

                        // if (msgtype == CHAT_MSG_GUILD && (!sPlayerbotAIConfig.GuildRepliesRate || urand(1, 100) >=
                        // sPlayerbotAIConfig.GuildRepliesRate)) return;

                        if (!isFromFreeBot)
                        {
                            if (!isMentioned && urand(0, 4))
                                return;
                        }
                        else
                        {
                            if (urand(0, 20 + 10 * isMentioned))
                                return;
                        }
                    }

                    QueueChatResponse(ChatQueuedReply{msgtype, guid1.GetCounter(), guid2.GetCounter(), message,
                                                      chanName, name,
                                                      time(nullptr) + urand(inCombat ? 10 : 5, inCombat ? 25 : 15)});
                    GetAiObjectContext()->GetValue<time_t>("last said", "chat")->Set(time(0) + urand(5, 25));
                    return;
                }
            }

            return;
        }
        case SMSG_FORCE_MOVE_ROOT:      // CMSG_FORCE_MOVE_ROOT_ACK
        case SMSG_FORCE_MOVE_UNROOT:    // CMSG_FORCE_MOVE_UNROOT_ACK
        {
            // Quick fix for CMSG_FORCE_MOVE_ROOT_ACK and CMSG_FORCE_MOVE_UNROOT_ACK:
            // this should resolve issues with MOVEMENTFLAG_ROOT being permanently set
            // when rooted during lost client control (charm + root effects)
            // @see https://github.com/azerothcore/azerothcore-wotlk/pull/23147
            bool forceRoot = (packet.GetOpcode() == SMSG_FORCE_MOVE_ROOT);
            if (forceRoot)
            {
                bot->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_MASK_MOVING_FLY);
                bot->m_movementInfo.AddMovementFlag(MOVEMENTFLAG_ROOT);
                bot->StopMoving();
            }
            else
                bot->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_ROOT);

            return;
        }
        case SMSG_MOVE_KNOCK_BACK:      // CMSG_MOVE_KNOCK_BACK_ACK
        {
            WorldPacket p(packet);
            p.rpos(0);

            ObjectGuid guid;
            uint32 counter;
            float vcos, vsin, horizontalSpeed, verticalSpeed = 0.f;

            p >> guid.ReadAsPacked() >> counter >> vcos >> vsin >> horizontalSpeed >> verticalSpeed;
            if (horizontalSpeed <= 0.1f)
                horizontalSpeed = 0.11f;
            verticalSpeed = -verticalSpeed;

            bot->CastStop();
            bot->StopMoving();
            bot->GetMotionMaster()->Clear();

            // Unit* currentTarget = GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
            // Bots are client-controlled players, so opt past the guard that protects real clients.
            bot->GetMotionMaster()->MoveKnockbackFrom(bot->GetPositionX() - vcos, bot->GetPositionY() - vsin,
                                                      horizontalSpeed, verticalSpeed, true);

            // bot->AddUnitMovementFlag(MOVEMENTFLAG_FALLING);
            // bot->AddUnitMovementFlag(MOVEMENTFLAG_FORWARD);
            // bot->m_movementInfo.AddMovementFlag(MOVEMENTFLAG_PENDING_STOP);
            // if (bot->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_SPLINE_ELEVATION))
            //     bot->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_SPLINE_ELEVATION);
            // bot->GetMotionMaster()->MoveIdle();
            // Position dest = bot->GetPosition();
            // float moveTimeHalf = verticalSpeed / Movement::gravity;
            // float dist = 2 * moveTimeHalf * horizontalSpeed;
            // float max_height = -Movement::computeFallElevation(moveTimeHalf, false, -verticalSpeed);

            // Use a mmap raycast to get a valid destination.
            // bot->GetMotionMaster()->MoveKnockbackFrom(fx, fy, horizontalSpeed, verticalSpeed);

            // // set delay based on actual distance
            // float newdis = sqrt(ServerFacade::instance().GetDistance2d(bot, fx, fy));
            // SetNextCheckDelay((uint32)((newdis / dis) * moveTimeHalf * 4 * IN_MILLISECONDS));

            // // add moveflags

            // // copy MovementInfo
            // MovementInfo movementInfo = bot->m_movementInfo;

            // // send ack
            // WorldPacket ack(CMSG_MOVE_KNOCK_BACK_ACK);
            // // movementInfo.jump.cosAngle = vcos;
            // // movementInfo.jump.sinAngle = vsin;
            // // movementInfo.jump.zspeed = -verticalSpeed;
            // // movementInfo.jump.xyspeed = horizontalSpeed;
            // ack << bot->GetGUID().WriteAsPacked();
            // // bot->m_mover->BuildMovementPacket(&ack);
            // ack << (uint32)0;
            // bot->BuildMovementPacket(&ack);
            // // ack << movementInfo.jump.sinAngle;
            // // ack << movementInfo.jump.cosAngle;
            // // ack << movementInfo.jump.xyspeed;
            // // ack << movementInfo.jump.zspeed;
            // bot->GetSession()->HandleMoveKnockBackAck(ack);

            // // // set jump destination for MSG_LAND packet
            // SetJumpDestination(Position(x, y, z, bot->GetOrientation()));

            // bot->Heart();

            // */
            return;
        }
        case SMSG_DISMOUNT:
        {
            WorldPacket p(packet);
            p.rpos(0);
            ObjectGuid guid;
            p >> guid.ReadAsPacked();
            if (guid != bot->GetGUID())
                return;
            AddWork(BotWork::Dismount);
            return;
        }
        case SMSG_AUCTION_COMMAND_RESULT:
        {
            // The auction visit's awaited bid or buyout (AH19): an error carries auction id 0, so it is the one awaited
            BankMail::AuctionVisitData& visit = bankMail.auctionData;
            if (!visit.awaitAuction || packet.size() < AUCTION_RESULT_BYTES)
                return;
            WorldPacket p(packet);
            p.rpos(0);
            uint32 auctionId = 0;
            uint32 action = 0;
            uint32 error = 0;
            p >> auctionId >> action >> error;
            if (action == AUCTION_PLACE_BID && error != ERR_AUCTION_OK)
                visit.bidError = error;
            return;
        }
        default:
            botOutgoingPacketHandlers.AddPacket(packet);
    }
}

void PlayerbotAI::SpellInterrupted(uint32 spellid)
{
    if (NaturalTrace::Any())
        NaturalTrace::OnInterrupted(bot, spellid);

    for (uint8 type = CURRENT_MELEE_SPELL; type <= CURRENT_CHANNELED_SPELL; type++)
    {
        Spell* spell = bot->GetCurrentSpell((CurrentSpellTypes)type);
        if (!spell)
            continue;

        SpellInfo const* spellInfo = spell->GetSpellInfo();
        if (!spellInfo)
            continue;

        if (spellInfo->Id == spellid)
            bot->InterruptSpell((CurrentSpellTypes)type);
    }
    // LastSpellCast& lastSpell = aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get();
    // lastSpell.id = 0;
}

int32 PlayerbotAI::CalculateGlobalCooldown(uint32 spellid)
{
    if (!spellid)
        return 0;

    if (bot->HasSpellCooldown(spellid))
        return sPlayerbotAIConfig.GlobalCoolDown;

    return sPlayerbotAIConfig.ReactDelay;
}

void PlayerbotAI::HandleMasterIncomingPacket(WorldPacket const& packet)
{
    masterIncomingPacketHandlers.AddPacket(packet);
}

void PlayerbotAI::HandleMasterOutgoingPacket(WorldPacket const& packet)
{
    masterOutgoingPacketHandlers.AddPacket(packet);
}

void PlayerbotAI::ChangeEngine(BotState type)
{
    Engine* engine = engines[type];

    if (currentEngine != engine)
    {
        currentEngine = engine;
        currentState = type;
        ReInitCurrentEngine();
        // A travelling bot's combat stretches (WT.23): its route follower runs in neither engine. Deaths count at
        // the death itself (WorldLogWriter's death hooks): a quick second death never leaves the dead engine
        if (auto* travel = botTravel->Trip())
            TravelLegs::NoteLife(travel->trip,
                                 type == BOT_STATE_COMBAT ? TravelLegs::Life::Combat : TravelLegs::Life::Calm,
                                 getMSTime());

        switch (type)
        {
            case BOT_STATE_COMBAT:
                ChangeEngineOnCombat();
                break;
            case BOT_STATE_NON_COMBAT:
                ChangeEngineOnNonCombat();
                break;
            case BOT_STATE_DEAD:
                // LOG_DEBUG("playerbots",  "=== {} DEAD ===", bot->GetName().c_str());
                break;
            default:
                break;
        }
    }
}

void PlayerbotAI::ChangeEngineOnCombat()
{
    // A fishing trip ends in a fight, its weapon back in hand (professions WR16b)
    NewRpgDoFishAction::OnCombat(this);

    if (HasStrategy("wait for attack", BOT_STATE_COMBAT))
        aiObjectContext->GetValue<time_t>("combat start time")->Set(time(nullptr));

    if (HasStrategy("stay", BOT_STATE_COMBAT))
    {
        aiObjectContext->GetValue<PositionInfo>("pos", "stay")
            ->Set(PositionInfo(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId()));
    }
}

void PlayerbotAI::ChangeEngineOnNonCombat()
{
    if (HasStrategy("wait for attack", BOT_STATE_COMBAT))
        aiObjectContext->GetValue<time_t>("combat start time")->Set(0);

    if (HasStrategy("stay", BOT_STATE_NON_COMBAT))
    {
        aiObjectContext->GetValue<PositionInfo>("pos", "stay")->Reset();
    }
}

void PlayerbotAI::DoNextAction(bool min)
{
    if (!bot->IsInWorld() || bot->IsBeingTeleported() || (GetMaster() && GetMaster()->IsBeingTeleported()))
    {
        SetNextCheckDelay(sPlayerbotAIConfig.GlobalCoolDown);
        NoteReturn(this, "do_teleport");
        return;
    }

    // Change engine if just died
    bool isBotAlive = bot->IsAlive();
    if (currentEngine != engines[BOT_STATE_DEAD] && !isBotAlive)
    {
        // Death Count to prevent skeleton piles
        // Player* master = GetMaster();  // warning here - whipowill
        if (!IsRealPlayer(master) && !bot->InBattleground())
        {
            uint32 dCount = aiObjectContext->GetValue<uint32>("death count")->Get();
            aiObjectContext->GetValue<uint32>("death count")->Set(++dCount);
        }

        aiObjectContext->GetValue<Unit*>("current target")->Set(nullptr);
        aiObjectContext->GetValue<Unit*>("enemy player target")->Set(nullptr);
        aiObjectContext->GetValue<ObjectGuid>("pull target")->Set(ObjectGuid::Empty);
        aiObjectContext->GetValue<ObjectGuid>("pull strategy target")->Set(ObjectGuid::Empty);
        aiObjectContext->GetValue<LootObject>("loot target")->Set(LootObject());
        // A dead bot's flight from enemy players is over, one under way too; it may flee again in its next PvP combat
        aiObjectContext->GetValue<FleeRules::Flight&>("flee flight")->Get() = FleeRules::Flight();

        // The dead engine has no battleground strategy, so its "dead" trigger cannot reset this route.
        if (Battleground* bg = bot->GetBattleground())
            if (bg->GetBgTypeID(true) == BATTLEGROUND_WS)
                aiObjectContext->GetValue<WsgRouteState>("wsg route")->Reset();

        ChangeEngine(BOT_STATE_DEAD);
        NoteReturn(this, "to_dead");
        return;
    }

    // Change engine if just ressed (no movement update when rooted)
    if (currentEngine == engines[BOT_STATE_DEAD] && isBotAlive && !bot->IsRooted())
    {
        bot->SendMovementFlagUpdate();

        ChangeEngine(BOT_STATE_NON_COMBAT);
        NoteReturn(this, "to_alive");
        return;
    }

    // Playerbots.ArenaOnly.Enable: a bot that went into or out of a battleground without a reset gets the other
    // strategy set (O(1): two flags); the time from leaving one (back in the world) to the next queue is its idle cycle
    // (arenaOnlyLeftAt: UINT32_MAX while in a battleground; the leave path may reset the strategies itself). "In" =
    // on the battleground's own map (M17d-b): a bot with an accepted invite that is still elsewhere keeps waiting, and
    // a waiting bot and its pet drop any target they have (nothing fights at the home spot)
    if (arenaOnlyState != ArenaOnlyState::Off && !bot->IsBeingTeleported())
    {
        bool const onMatchMap = RandomPlayerbotMgr::ArenaOnlyOnMatchMap(bot);
        if (!onMatchMap)
        {
            if (bot->GetVictim())
                bot->AttackStop();

            if (Pet* pet = bot->GetPet(); pet && pet->GetVictim())
                pet->AttackStop();
        }

        if (onMatchMap)
            arenaOnlyLeftAt = std::numeric_limits<uint32>::max();
        else if (arenaOnlyLeftAt == std::numeric_limits<uint32>::max())
            arenaOnlyLeftAt = std::clamp<uint32>(getMSTime(), 1, std::numeric_limits<uint32>::max() - 1);
        else if (arenaOnlyLeftAt && bot->InBattlegroundQueue())
        {
            RandomPlayerbotMgr::NoteArenaOnlyIdle(getMSTimeDiff(arenaOnlyLeftAt, getMSTime()));
            arenaOnlyLeftAt = 0;
        }

        if ((arenaOnlyState == ArenaOnlyState::Waiting) == onMatchMap)
        {
            ResetStrategies();
            NoteReturn(this, "arena_reset");
            return;
        }
    }

    // Clear targets if in combat but sticking with old data
    if (currentEngine == engines[BOT_STATE_NON_COMBAT] && bot->IsInCombat())
    {
        Unit* currentTarget = aiObjectContext->GetValue<Unit*>("current target")->Get();
        if (currentTarget != nullptr)
        {
            aiObjectContext->GetValue<Unit*>("current target")->Set(nullptr);
        }
    }

    bool minimal = !this->AllowActivity();
    if (botTravel->LootInteractionExpired() && !minimal && !min && currentState == BOT_STATE_NON_COMBAT &&
        !HasStrategy("new rpg", BOT_STATE_NON_COMBAT) && botTravel->ConsumeLootExpiry())
    {
        NoteReturn(this, "loot_expiry");
        return;
    }

    if (auto const trace = TravelTraceFor(botTravel->Trip()))
        LogTravelGate(*bot, *trace, getMSTime(), minimal || min ? "action_minimal" : "action_full");

    // A test's passive bot (a patient, a puller) runs no action of any engine; packet handlers, orders and the combat
    // record's samples still run
    if (!TestConstraints::ActsOnItsOwn(testConstraints))
    {
        SetNextCheckDelay(sPlayerbotAIConfig.GlobalCoolDown);
        NoteReturn(this, "passive");
        return;
    }

    currentEngine->DoNextAction(nullptr, 0, (minimal || min));

    if (minimal)
    {
        if (!bot->isAFK() && !bot->InBattleground() && !HasGameClientMaster())
            bot->ToggleAFK();

        SetNextCheckDelay(sPlayerbotAIConfig.PassiveDelay);
        return;
    }
    else if (bot->isAFK() && !IsSelfBot(bot))
        bot->ToggleAFK();

    if (master && master->IsInWorld())
    {
        float distance = ServerFacade::instance().GetDistance2d(bot, master);

        if (master->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_WALKING) && distance < 20.0f)
            bot->m_movementInfo.AddMovementFlag(MOVEMENTFLAG_WALKING);
        else
            bot->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_WALKING);

        if (master->IsSitState() && nextAICheckDelay < 1000)
        {
            if (!bot->isMoving() && distance < 10.0f)
                bot->SetStandState(UNIT_STAND_STATE_SIT);
        }
        else if (nextAICheckDelay < 1000)
            bot->SetStandState(UNIT_STAND_STATE_STAND);
    }
    else if (bot->m_movementInfo.HasMovementFlag(MOVEMENTFLAG_WALKING))
        bot->m_movementInfo.RemoveMovementFlag(MOVEMENTFLAG_WALKING);
    else if ((nextAICheckDelay < 1000) && bot->IsSitState() && !NewRpgHelpers::SitsInOrderWait(this))
        bot->SetStandState(UNIT_STAND_STATE_STAND);

    bool hasMountAura = bot->HasAuraType(SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED) ||
                        bot->HasAuraType(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);
    if (hasMountAura && !bot->IsMounted())
    {
        bot->RemoveAurasByType(SPELL_AURA_MOD_INCREASE_MOUNTED_SPEED);
        bot->RemoveAurasByType(SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED);
    }
}

void PlayerbotAI::ReInitCurrentEngine()
{
    currentEngine->Init();
}

void PlayerbotAI::ChangeStrategy(std::string const names, BotState type)
{
    Engine* e = engines[type];
    if (!e)
        return;

    e->ChangeStrategy(names);
}

void PlayerbotAI::ClearStrategies(BotState type)
{
    Engine* e = engines[type];
    if (!e)
        return;

    e->removeAllStrategies();
}

// Resets only the combat or non-combat engine: wipe strategies, repopulate with class/spec defaults,
// re-apply current map's instance strategy (if any), and call Init() to rebuild trigger/action lists.
void PlayerbotAI::SelectiveResetStrategies(BotState type)
{
    Engine* e = engines[type];
    if (!e)
        return;

    e->removeAllStrategies();

    if (type == BOT_STATE_COMBAT)
        AiFactory::AddDefaultCombatStrategies(bot, this, e);
    else if (type == BOT_STATE_NON_COMBAT)
        AiFactory::AddDefaultNonCombatStrategies(bot, this, e);

    if (sPlayerbotAIConfig.ApplyInstanceStrategies)
        ApplyInstanceStrategies(bot->GetMapId());

    e->Init();
}

std::vector<std::string> PlayerbotAI::GetStrategies(BotState type)
{
    Engine* e = engines[type];
    if (!e)
        return std::vector<std::string>();

    return e->GetStrategies();
}

void PlayerbotAI::ApplyInstanceStrategies(uint32 mapId, bool tellMaster)
{
    static const std::vector<std::string> allInstanceStrategies =
    {
        "aq20", "aq40", "blacktemple", "bwl", "gruulslair", "hyjal", "icc", "karazhan", "magtheridon",
        "moltencore", "naxx", "onyxia", "rs", "ssc", "tbc-ac", "tbc-mech", "tbc-mgt", "tbc-ramp",
        "tbc-seth", "tbc-ub", "tempestkeep", "ulduar", "voa", "wotlk-an", "wotlk-cos", "wotlk-dtk",
        "wotlk-eoe", "wotlk-fos", "wotlk-gd", "wotlk-hol", "wotlk-hos", "wotlk-nex", "wotlk-occ",
        "wotlk-ok", "wotlk-os", "wotlk-pos", "wotlk-toc", "wotlk-uk", "wotlk-up", "wotlk-vh",
        "zulaman", "zulgurub"
    };

    for (std::string const& strat : allInstanceStrategies)
    {
        engines[BOT_STATE_COMBAT]->removeStrategy(strat);
        engines[BOT_STATE_NON_COMBAT]->removeStrategy(strat);
    }

    std::string strategyName;
    switch (mapId)
    {
        case 249:
            strategyName = "onyxia";  // Onyxia's Lair
            break;
        case 309:
            strategyName = "zulgurub";  // Zul'Gurub
            break;
        case 409:
            strategyName = "moltencore";  // Molten Core
            break;
        case 469:
            strategyName = "bwl";  // Blackwing Lair
            break;
        case 509:
            strategyName = "aq20";  // Ruins of Ahn'Qiraj
            break;
        case 531:
            strategyName = "aq40";  // Temple of Ahn'Qiraj
            break;
        case 532:
            strategyName = "karazhan";  // Karazhan
            break;
        case 533:
            strategyName = "naxx";  // Naxxramas
            break;
        case 534:
            strategyName = "hyjal";  // The Battle for Mount Hyjal (Hyjal Summit)
            break;
        case 543:
            strategyName = "tbc-ramp";  // Hellfire Citadel: Hellfire Ramparts
            break;
        case 544:
            strategyName = "magtheridon";  // Magtheridon's Lair
            break;
        case 546:
            strategyName = "tbc-ub";  // Coilfang Reservoir: The Underbog
            break;
        case 548:
            strategyName = "ssc";  // Serpentshrine Cavern
            break;
        case 550:
            strategyName = "tempestkeep";  // Tempest Keep: The Eye
            break;
        case 556:
            strategyName = "tbc-seth";  // Auchindoun: Sethekk Halls
            break;
        case 554:
            strategyName = "tbc-mech";  // Tempest Keep: The Mechanar
            break;
        case 558:
            strategyName = "tbc-ac";  // Auchindoun: Auchenai Crypts
            break;
        case 564:
            strategyName = "blacktemple";  // Black Temple
            break;
        case 565:
            strategyName = "gruulslair";  // Gruul's Lair
            break;
        case 568:
            strategyName = "zulaman";  // Zul'Aman
            break;
        case 574:
            strategyName = "wotlk-uk";  // Utgarde Keep
            break;
        case 575:
            strategyName = "wotlk-up";  // Utgarde Pinnacle
            break;
        case 576:
            strategyName = "wotlk-nex";  // The Nexus
            break;
        case 578:
            strategyName = "wotlk-occ";  // The Oculus
            break;
        case 585:
            strategyName = "tbc-mgt";  // Magisters' Terrace
            break;
        case 595:
            strategyName = "wotlk-cos";  // The Culling of Stratholme
            break;
        case 599:
            strategyName = "wotlk-hos";  // Halls of Stone
            break;
        case 600:
            strategyName = "wotlk-dtk";  // Drak'Tharon Keep
            break;
        case 601:
            strategyName = "wotlk-an";  // Azjol-Nerub
            break;
        case 602:
            strategyName = "wotlk-hol";  // Halls of Lightning
            break;
        case 603:
            strategyName = "ulduar";  // Ulduar
            break;
        case 604:
            strategyName = "wotlk-gd";  // Gundrak
            break;
        case 608:
            strategyName = "wotlk-vh";  // Violet Hold
            break;
        case 615:
            strategyName = "wotlk-os";  // Obsidian Sanctum
            break;
        case 616:
            strategyName = "wotlk-eoe";  // Eye Of Eternity
            break;
        case 619:
            strategyName = "wotlk-ok";  // Ahn'kahet: The Old Kingdom
            break;
        case 624:
            strategyName = "voa";  // Vault of Archavon
            break;
        case 631:
            strategyName = "icc";  // Icecrown Citadel
            break;
        case 632:
            strategyName = "wotlk-fos";  // The Forge of Souls
            break;
        case 650:
            strategyName = "wotlk-toc";  // Trial of the Champion
            break;
        case 658:
            strategyName = "wotlk-pos";  // Pit of Saron
            break;
        case 724:
            strategyName = "rs";  // Ruby Sanctum
            break;
        default:
            break;
    }

    if (strategyName.empty())
        return;

    engines[BOT_STATE_COMBAT]->addStrategy(strategyName);
    engines[BOT_STATE_NON_COMBAT]->addStrategy(strategyName);

    if (tellMaster && !strategyName.empty())
    {
        std::ostringstream out;
        out << "Added " << strategyName << " instance strategy";
        TellMasterNoFacing(out.str());
    }
}

bool PlayerbotAI::IsInNonRaidDungeon() const
{
    MapEntry const* mapEntry = sMapStore.LookupEntry(bot->GetMapId());
    return mapEntry && mapEntry->IsNonRaidDungeon();
}

bool PlayerbotAI::HasTargetExclusions() const
{
    return engines[BOT_STATE_COMBAT] && engines[BOT_STATE_COMBAT]->HasTargetExclusions();
}

bool PlayerbotAI::DoSpecificAction(std::string const name, Event event, bool silent, std::string const qualifier)
{
    std::ostringstream out;

    for (uint8 i = 0; i < BOT_STATE_MAX; i++)
    {
        ActionResult res = engines[i]->ExecuteAction(name, event, qualifier);
        switch (res)
        {
            case ACTION_RESULT_UNKNOWN:
                continue;
            case ACTION_RESULT_OK:
                if (!silent)
                {
                    PlaySound(TEXT_EMOTE_NOD);
                }
                return true;
            case ACTION_RESULT_IMPOSSIBLE:
                out << name << ": impossible";
                if (!silent)
                {
                    TellError(out.str());
                    PlaySound(TEXT_EMOTE_NO);
                }
                return false;
            case ACTION_RESULT_USELESS:
                out << name << ": useless";
                if (!silent)
                {
                    TellError(out.str());
                    PlaySound(TEXT_EMOTE_NO);
                }
                return false;
            case ACTION_RESULT_FAILED:
                if (!silent)
                {
                    out << name << ": failed";
                    TellError(out.str());
                }
                return false;
        }
    }

    if (!silent)
    {
        out << name << ": unknown action";
        TellError(out.str());
    }

    return false;
}

bool PlayerbotAI::PlaySound(uint32 emote)
{
    if (EmotesTextSoundEntry const* soundEntry = FindTextSoundEmoteFor(emote, bot->getRace(), bot->getGender()))
    {
        bot->PlayDistanceSound(soundEntry->SoundId);
        return true;
    }

    return false;
}

bool PlayerbotAI::PlayEmote(uint32 emote)
{
    WorldPacket data(SMSG_TEXT_EMOTE);
    data << (TextEmotes)emote;
    data << EmoteAction::GetNumberOfEmoteVariants((TextEmotes)emote, bot->getRace(), bot->getGender());
    data << ((master && (ServerFacade::instance().GetDistance2d(bot, master) < 30.0f) && urand(0, 1)) ? master->GetGUID()
             : (bot->GetTarget() && urand(0, 1))                                            ? bot->GetTarget()
                                                                                            : ObjectGuid::Empty);
    bot->GetSession()->HandleTextEmoteOpcode(data);

    return false;
}

bool PlayerbotAI::ContainsStrategy(StrategyType type)
{
    for (uint8 i = 0; i < BOT_STATE_MAX; i++)
    {
        if (engines[i]->HasStrategyType(type))
            return true;
    }

    return false;
}

bool PlayerbotAI::HasStrategy(std::string const name, BotState type) { return engines[type]->HasStrategy(name); }

Strategy* PlayerbotAI::GetStrategy(std::string const name, BotState type)
{
    return engines[type] ? engines[type]->GetStrategy(name) : nullptr;
}

void PlayerbotAI::ResetStrategies(bool /*load*/)
{
    for (uint8 i = 0; i < BOT_STATE_MAX; i++)
        engines[i]->removeAllStrategies();

    AiFactory::AddDefaultCombatStrategies(bot, this, engines[BOT_STATE_COMBAT]);
    AiFactory::AddDefaultNonCombatStrategies(bot, this, engines[BOT_STATE_NON_COMBAT]);
    AiFactory::AddDefaultDeadStrategies(bot, this, engines[BOT_STATE_DEAD]);
    AiFactory::AddDefaultReactionStrategies(bot, this, reactionEngine);
    if (sPlayerbotAIConfig.ApplyInstanceStrategies)
        ApplyInstanceStrategies(bot->GetMapId());

    for (uint8 i = 0; i < BOT_STATE_MAX; i++)
        engines[i]->Init();

    // if (load)
    //     PlayerbotRepository::instance().Load(this);
}

bool PlayerbotAI::IsRanged(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_RANGED);

    int tab = AiFactory::GetPlayerSpecTab(player);
    switch (player->getClass())
    {
        case CLASS_DEATH_KNIGHT:
        case CLASS_WARRIOR:
        case CLASS_ROGUE:
            return false;
            break;
        case CLASS_DRUID:
            if (tab == 1)
            {
                return false;
            }
            break;
        case CLASS_PALADIN:
            if (tab != 0)
            {
                return false;
            }
            break;
        case CLASS_SHAMAN:
            if (tab == 1)
            {
                return false;
            }
            break;
    }

    return true;
}

bool PlayerbotAI::IsMelee(Player* player, bool bySpec) { return !IsRanged(player, bySpec); }

bool PlayerbotAI::IsCaster(Player* player, bool bySpec)
{
    return IsRanged(player, bySpec) && player->getClass() != CLASS_HUNTER;
}

bool PlayerbotAI::IsCombo(Player* player)
{
    // int tab = AiFactory::GetPlayerSpecTab(player);
    return player->getClass() == CLASS_ROGUE ||
           (player->getClass() == CLASS_DRUID && player->HasAura(768));  // cat druid
}

bool PlayerbotAI::IsRangedDps(Player* player, bool bySpec)
{
    return IsRanged(player, bySpec) && IsDps(player, bySpec);
}

// If true, indexLivingOnly excludes dead group members from the index, meaning living members shift
// up to fill the gap. Example: if assist heal 0 dies, then assist heal 1 becomes assist heal 0.
// By default, it is false, meaning roles remain stable across deaths.
bool PlayerbotAI::IsAssistHealOfIndex(Player* player, uint8 index, bool indexLivingOnly)
{
    if (!IsHeal(player))
        return false;

    if (indexLivingOnly && !player->IsAlive())
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    uint8 totalAssistants = 0;
    uint8 assistantsBeforePlayer = 0;
    uint8 nonAssistantsBeforePlayer = 0;
    bool playerFound = false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || (indexLivingOnly && !member->IsAlive()) || !IsHeal(member))
            continue;

        bool isAssistant = group->IsAssistant(member->GetGUID());

        if (isAssistant)
            totalAssistants++;

        if (member == player)
            playerFound = true;
        else if (!playerFound)
        {
            if (isAssistant)
                assistantsBeforePlayer++;
            else
                nonAssistantsBeforePlayer++;
        }
    }

    if (!playerFound)
        return false;

    // If the player is an assistant, their index is just the number of assistants before them.
    // If they are a non-assistant, their index is shifted by the total number of assistants.
    uint8 playerIndex = group->IsAssistant(player->GetGUID())
        ? assistantsBeforePlayer : (totalAssistants + nonAssistantsBeforePlayer);

    return playerIndex == index;
}

// If true, indexLivingOnly excludes dead group members from the index, meaning living members shift
// up to fill the gap. Example: if assist ranged dps 0 dies, then assist ranged dps 1 becomes assist
// ranged dps 0. By default, it is false, meaning roles remain stable across deaths.
bool PlayerbotAI::IsAssistRangedDpsOfIndex(Player* player, uint8 index, bool indexLivingOnly)
{
    if (!IsRangedDps(player))
        return false;

    if (indexLivingOnly && !player->IsAlive())
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    uint8 totalAssistants = 0;
    uint8 assistantsBeforePlayer = 0;
    uint8 nonAssistantsBeforePlayer = 0;
    bool playerFound = false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || (indexLivingOnly && !member->IsAlive()) || !IsRangedDps(member))
            continue;

        bool isAssistant = group->IsAssistant(member->GetGUID());

        if (isAssistant)
            totalAssistants++;

        if (member == player)
            playerFound = true;
        else if (!playerFound)
        {
            if (isAssistant)
                assistantsBeforePlayer++;
            else
                nonAssistantsBeforePlayer++;
        }
    }

    if (!playerFound)
        return false;

    // If the player is an assistant, their index is just the number of assistants before them.
    // If they are a non-assistant, their index is shifted by the total number of assistants.
    uint8 playerIndex = group->IsAssistant(player->GetGUID())
        ? assistantsBeforePlayer : (totalAssistants + nonAssistantsBeforePlayer);

    return playerIndex == index;
}

bool PlayerbotAI::HasAggro(Unit* unit)
{
    if (!IsValidUnit(unit))
        return false;

    bool isMT = IsExplicitMainTank(bot);
    Unit* victim = unit->GetVictim();
    if (victim && (victim->GetGUID() == bot->GetGUID() || (!isMT && victim->ToPlayer() && IsTank(victim->ToPlayer()))))
    {
        return true;
    }
    return false;
}

bool PlayerbotAI::IsMovementImpaired(Unit* unit)
{
    return unit && (unit->HasAuraType(SPELL_AURA_MOD_ROOT) || unit->IsRooted() || unit->GetSpeedRate(MOVE_RUN) < 1.0f);
}

int32 PlayerbotAI::GetAssistTankIndex(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
    {
        return -1;
    }

    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member)
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }

        if (IsTank(member, true) && group->IsAssistant(member->GetGUID()))
        {
            counter++;
        }
    }

    return 0;
}

int32 PlayerbotAI::GetGroupSlotIndex(Player* player)
{
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        counter++;
    }
    return 0;
}

int32 PlayerbotAI::GetRangedIndex(Player* player)
{
    if (!IsRanged(player))
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (IsRanged(member))
        {
            counter++;
        }
    }
    return 0;
}

int32 PlayerbotAI::GetClassIndex(Player* player, uint8 cls)
{
    if (player->getClass() != cls)
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (member->getClass() == cls)
        {
            counter++;
        }
    }
    return 0;
}
int32 PlayerbotAI::GetRangedDpsIndex(Player* player)
{
    if (!IsRangedDps(player))
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (IsRangedDps(member))
        {
            counter++;
        }
    }
    return 0;
}

int32 PlayerbotAI::GetMeleeIndex(Player* player)
{
    if (IsRanged(player))
    {
        return -1;
    }
    Group* group = bot->GetGroup();
    if (!group)
    {
        return -1;
    }
    int counter = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        if (player == member)
        {
            return counter;
        }
        if (!IsRanged(member))
        {
            counter++;
        }
    }
    return 0;
}

bool PlayerbotAI::IsTank(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_TANK);

    int tab = AiFactory::GetPlayerSpecTab(player);
    switch (player->getClass())
    {
        case CLASS_DEATH_KNIGHT:
            if (tab == DEATH_KNIGHT_TAB_BLOOD || player->HasAura(SPELL_DK_FROST_PRESENCE))
            {
                return true;
            }
            break;
        case CLASS_PALADIN:
            if (tab == PALADIN_TAB_PROTECTION)
            {
                return true;
            }
            break;
        case CLASS_WARRIOR:
            if (tab == WARRIOR_TAB_PROTECTION)
            {
                return true;
            }
            break;
        case CLASS_DRUID:
            if (tab == DRUID_TAB_FERAL && (player->GetShapeshiftForm() == FORM_BEAR ||
                                           player->GetShapeshiftForm() == FORM_DIREBEAR || player->HasAura(16931)))
            {
                return true;
            }
            break;
    }
    return false;
}

bool PlayerbotAI::IsHeal(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_HEAL);

    int tab = AiFactory::GetPlayerSpecTab(player);
    switch (player->getClass())
    {
        case CLASS_PRIEST:
            if (tab == PRIEST_TAB_DISCIPLINE || tab == PRIEST_TAB_HOLY)
            {
                return true;
            }
            break;
        case CLASS_DRUID:
            if (tab == DRUID_TAB_RESTORATION)
            {
                return true;
            }
            break;
        case CLASS_SHAMAN:
            if (tab == SHAMAN_TAB_RESTORATION)
            {
                return true;
            }
            break;
        case CLASS_PALADIN:
            if (tab == PALADIN_TAB_HOLY)
            {
                return true;
            }
            break;
    }
    return false;
}

bool PlayerbotAI::IsDps(Player* player, bool bySpec)
{
    PlayerbotAI* botAi = GET_PLAYERBOT_AI(player);
    if (!bySpec && botAi)
        return botAi->ContainsStrategy(STRATEGY_TYPE_DPS);

    int tab = AiFactory::GetPlayerSpecTab(player);
    switch (player->getClass())
    {
        case CLASS_MAGE:
        case CLASS_WARLOCK:
        case CLASS_HUNTER:
        case CLASS_ROGUE:
            return true;
        case CLASS_PRIEST:
            if (tab == PRIEST_TAB_SHADOW)
            {
                return true;
            }
            break;
        case CLASS_DRUID:
            if (tab == DRUID_TAB_BALANCE)
            {
                return true;
            }
            if (tab == DRUID_TAB_FERAL && !IsTank(player, bySpec))
            {
                return true;
            }
            break;
        case CLASS_SHAMAN:
            if (tab != SHAMAN_TAB_RESTORATION)
            {
                return true;
            }
            break;
        case CLASS_PALADIN:
            if (tab == PALADIN_TAB_RETRIBUTION)
            {
                return true;
            }
            break;
        case CLASS_DEATH_KNIGHT:
            if (tab != DEATH_KNIGHT_TAB_BLOOD)
            {
                return true;
            }
            break;
        case CLASS_WARRIOR:
            if (tab != WARRIOR_TAB_PROTECTION)
            {
                return true;
            }
            break;
    }
    return false;
}

ObjectGuid PlayerbotAI::GetMainTankGuid(Group* group)
{
    if (!group)
        return ObjectGuid::Empty;

    Group::MemberSlotList const& slots = group->GetMemberSlots();
    for (Group::member_citerator itr = slots.begin(); itr != slots.end(); ++itr)
    {
        if (itr->flags & MEMBER_FLAG_MAINTANK)
            return itr->guid;
    }

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (member && IsTank(member) && member->IsAlive())
            return member->GetGUID();
    }

    return ObjectGuid::Empty;
}

bool PlayerbotAI::IsMainTank(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
        return IsTank(player);

    ObjectGuid const mainTankGuid = GetMainTankGuid(group);
    return !mainTankGuid.IsEmpty() && player->GetGUID() == mainTankGuid;
}

bool PlayerbotAI::IsExplicitMainTank(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
        return false;

    for (Group::member_citerator itr = group->GetMemberSlots().begin(); itr != group->GetMemberSlots().end(); ++itr)
    {
        if (itr->flags & MEMBER_FLAG_MAINTANK)
            return player->GetGUID() == itr->guid;
    }
    return false;
}

bool PlayerbotAI::IsBotMainTank(Player* player)
{
    if (!player || !player->IsInWorld() || player->IsDuringRemoveFromWorld())
        return false;

    WorldSession* session = player->GetSession();
    if (!session || !session->IsHeadless())
        return false;

    if (!IsTank(player))
        return false;

    if (IsMainTank(player))
        return true;

    Group* group = player->GetGroup();
    if (!group)
        return true;

    int32 botAssistTankIndex = GetAssistTankIndex(player);
    if (botAssistTankIndex == -1)
        return false;

    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* member = gref->GetSource();
        if (!member)
            continue;

        int32 memberAssistTankIndex = GetAssistTankIndex(member);
        if (memberAssistTankIndex == -1)
            continue;

        if (memberAssistTankIndex == botAssistTankIndex && player == member)
            return true;

        if (memberAssistTankIndex < botAssistTankIndex && member->GetSession()->IsHeadless())
            return false;
    }

    return false;
}

uint32 PlayerbotAI::GetGroupTankNum(Player* player)
{
    Group* group = player->GetGroup();
    if (!group)
        return 0;

    uint32 result = 0;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
            continue;

        if (IsTank(member) && member->IsAlive())
            result++;
    }

    return result;
}

bool PlayerbotAI::IsAssistTank(Player* player)
{
    if (!IsTank(player))
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    return player->GetGUID() != GetMainTankGuid(group);
}

// If true, indexLivingOnly excludes dead group members from the index, meaning living members shift
// up to fill the gap. Example: if assist tank 0 dies, then assist tank 1 becomes assist tank 0.
// By default, it is false, meaning roles remain stable across deaths.
bool PlayerbotAI::IsAssistTankOfIndex(Player* player, uint8 index, bool indexLivingOnly)
{
    if (!IsTank(player))
        return false;

    Group* group = player->GetGroup();
    if (!group)
        return false;

    ObjectGuid const mainTankGuid = GetMainTankGuid(group);

    if (player->GetGUID() == mainTankGuid)
        return false;

    if (indexLivingOnly && !player->IsAlive())
        return false;

    uint8 totalAssistants = 0;
    uint8 assistantsBeforePlayer = 0;
    uint8 nonAssistantsBeforePlayer = 0;
    bool playerFound = false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || (indexLivingOnly && !member->IsAlive()) || !IsTank(member) ||
            member->GetGUID() == mainTankGuid)
        {
            continue;
        }

        bool isAssistant = group->IsAssistant(member->GetGUID());

        if (isAssistant)
            totalAssistants++;

        if (member == player)
            playerFound = true;
        else if (!playerFound)
        {
            if (isAssistant)
                assistantsBeforePlayer++;
            else
                nonAssistantsBeforePlayer++;
        }
    }

    if (!playerFound)
        return false;

    // If the player is an assistant, their index is just the number of assistants before them.
    // If they are a non-assistant, their index is shifted by the total number of assistants.
    uint8 playerIndex = group->IsAssistant(player->GetGUID())
        ? assistantsBeforePlayer : (totalAssistants + nonAssistantsBeforePlayer);

    return playerIndex == index;
}

namespace acore
{
class UnitByGuidInRangeCheck
{
public:
    UnitByGuidInRangeCheck(WorldObject const* obj, ObjectGuid guid, float range)
        : i_obj(obj), i_range(range), i_guid(guid)
    {
    }
    WorldObject const& GetFocusObject() const { return *i_obj; }
    bool operator()(Unit* u) { return u->GetGUID() == i_guid && i_obj->IsWithinDistInMap(u, i_range); }

private:
    WorldObject const* i_obj;
    float i_range;
    ObjectGuid i_guid;
};

class GameObjectByGuidInRangeCheck
{
public:
    GameObjectByGuidInRangeCheck(WorldObject const* obj, ObjectGuid guid, float range)
        : i_obj(obj), i_range(range), i_guid(guid)
    {
    }
    WorldObject const& GetFocusObject() const { return *i_obj; }
    bool operator()(GameObject* u)
    {
        if (u && i_obj->IsWithinDistInMap(u, i_range) && u->isSpawned() && u->GetGOInfo() && u->GetGUID() == i_guid)
            return true;

        return false;
    }

private:
    WorldObject const* i_obj;
    float i_range;
    ObjectGuid i_guid;
};
};  // namespace acore

Unit* PlayerbotAI::GetUnit(ObjectGuid guid)
{
    if (!guid)
        return nullptr;

    return ObjectAccessor::GetUnit(*bot, guid);
}

Player* PlayerbotAI::GetPlayer(ObjectGuid guid)
{
    Unit* unit = GetUnit(guid);
    return unit ? unit->ToPlayer() : nullptr;
}

uint32 GetCreatureIdForCreatureTemplateId(uint32 creatureTemplateId)
{
    // Map-thread safe: resolve from memory, never the world DB.
    for (auto const& [spawnId, creatureData] : sObjectMgr->GetAllCreatureData())
    {
        if (creatureData.id == creatureTemplateId)
            return spawnId;
    }

    return 0;
}

Unit* PlayerbotAI::GetUnit(CreatureData const* creatureData)
{
    if (!creatureData)
        return nullptr;

    Map* map = sMapMgr->FindMap(creatureData->mapid, 0);
    if (!map)
        return nullptr;

    uint32 spawnId = creatureData->spawnId;
    if (!spawnId)  // workaround for CreatureData with missing spawnId (this just uses first matching creatureId in DB,
                   // but thats ok this method is only used for battlemasters and theres only 1 of each type)
        spawnId = GetCreatureIdForCreatureTemplateId(creatureData->id);
    auto creatureBounds = map->GetCreatureBySpawnIdStore().equal_range(spawnId);
    if (creatureBounds.first == creatureBounds.second)
        return nullptr;

    return creatureBounds.first->second;
}

Creature* PlayerbotAI::GetCreature(ObjectGuid guid)
{
    if (!guid)
        return nullptr;

    return ObjectAccessor::GetCreature(*bot, guid);
}

GameObject* PlayerbotAI::GetGameObject(ObjectGuid guid)
{
    if (!guid)
        return nullptr;

    return ObjectAccessor::GetGameObject(*bot, guid);
}

// GameObject* PlayerbotAI::GetGameObject(GameObjectData const* gameObjectData)
// {
//     if (!gameObjectData)
//         return nullptr;

//     Map* map = sMapMgr->FindMap(gameObjectData->mapid, 0);
//     if (!map)
//         return nullptr;

//     auto gameobjectBounds = map->GetGameObjectBySpawnIdStore().equal_range(gameObjectData->spawnId);
//     if (gameobjectBounds.first == gameobjectBounds.second)
//         return nullptr;

//     return gameobjectBounds.first->second;
// }

WorldObject* PlayerbotAI::GetWorldObject(ObjectGuid guid)
{
    if (!guid)
        return nullptr;

    return ObjectAccessor::GetWorldObject(*bot, guid);
}

AreaTableEntry const* PlayerbotAI::GetCurrentArea()
{
    return sAreaTableStore.LookupEntry(
        bot->GetMap()->GetAreaId(bot->GetPhaseMask(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()));
}

AreaTableEntry const* PlayerbotAI::GetCurrentZone()
{
    return sAreaTableStore.LookupEntry(
        bot->GetMap()->GetZoneId(bot->GetPhaseMask(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()));
}

std::string PlayerbotAI::GetLocalizedAreaName(AreaTableEntry const* entry)
{
    std::string name;
    if (entry)
    {
        name = entry->area_name[sWorld->GetDefaultDbcLocale()];
        if (name.empty())
            name = entry->area_name[LOCALE_enUS];
    }

    return name;
}

std::string PlayerbotAI::GetLocalizedCreatureName(uint32 entry)
{
    std::string name;
    CreatureLocale const* cl = sObjectMgr->GetCreatureLocale(entry);
    if (cl)
        ObjectMgr::GetLocaleString(cl->Name, sWorld->GetDefaultDbcLocale(), name);
    if (name.empty())
    {
        CreatureTemplate const* ct = sObjectMgr->GetCreatureTemplate(entry);
        if (ct)
            name = ct->Name;
    }
    return name;
}

std::string PlayerbotAI::GetLocalizedGameObjectName(uint32 entry)
{
    std::string name;
    GameObjectLocale const* gl = sObjectMgr->GetGameObjectLocale(entry);
    if (gl)
        ObjectMgr::GetLocaleString(gl->Name, sWorld->GetDefaultDbcLocale(), name);
    if (name.empty())
    {
        GameObjectTemplate const* gt = sObjectMgr->GetGameObjectTemplate(entry);
        if (gt)
            name = gt->name;
    }
    return name;
}

std::vector<Player*> PlayerbotAI::GetRealPlayersInGroup()
{
    std::vector<Player*> members;

    Group* group = bot->GetGroup();

    if (!group)
        return members;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        if (GET_PLAYERBOT_AI(member) && !IsSelfBot(member))
            continue;

        members.push_back(ref->GetSource());
    }

    return members;
}

std::vector<Player*> PlayerbotAI::GetAllPlayersInGroup()
{
    std::vector<Player*> members;

    Group* group = bot->GetGroup();

    if (!group)
        return members;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();

        if (!member)
        {
            continue;
        }

        members.push_back(ref->GetSource());
    }

    return members;
}

bool PlayerbotAI::SayToGuild(std::string const& msg)
{
    if (msg.empty())
    {
        return false;
    }

    if (bot->GetGuildId())
    {
        if (Guild* guild = sGuildMgr->GetGuildById(bot->GetGuildId()))
        {
            if (!guild->HasRankRight(bot, GR_RIGHT_GCHATSPEAK))
            {
                return false;
            }
            guild->BroadcastToGuild(bot->GetSession(), false, msg.c_str(), LANG_UNIVERSAL);
            return true;
        }
    }

    return false;
}

bool PlayerbotAI::SayToWorld(std::string const& msg)
{
    if (msg.empty())
    {
        return false;
    }

    ChannelMgr* cMgr = ChannelMgr::forTeam(bot->GetTeamId());
    if (!cMgr)
        return false;

    // no zone
    if (Channel* worldChannel = cMgr->GetChannel("World", bot))
    {
        worldChannel->Say(bot->GetGUID(), msg.c_str(), LANG_UNIVERSAL);
        return true;
    }

    return false;
}

bool PlayerbotAI::SayToChannel(std::string const& msg, ChatChannelId const& chanId)
{
    // Checks whether the message or ChannelMgr is valid
    if (msg.empty())
        return false;

    ChannelMgr* cMgr = ChannelMgr::forTeam(bot->GetTeamId());
    if (!cMgr)
        return false;

    AreaTableEntry const* current_zone = GetCurrentZone();
    if (!current_zone)
        return false;

    const auto current_str_zone = GetLocalizedAreaName(current_zone);

    std::mutex socialMutex;
    std::lock_guard<std::mutex> lock(socialMutex);  // Blocking for thread safety when accessing SocialMgr

    for (auto const& [key, channel] : cMgr->GetChannels())
    {
        // Checks if the channel pointer is valid
        if (!channel)
            continue;

        // Checks if the channel matches the specified ChatChannelId
        if (channel->GetChannelId() == chanId)
        {
            // If the channel name is empty, skip it to avoid access problems
            if (channel->GetName().empty())
                continue;

            // Checks if the channel name contains the current zone
            const auto does_contains = channel->GetName().find(current_str_zone) != std::string::npos;
            if (chanId != ChatChannelId::LOOKING_FOR_GROUP && chanId != ChatChannelId::WORLD_DEFENSE && !does_contains)
            {
                continue;
            }
            else if (chanId == ChatChannelId::LOOKING_FOR_GROUP || chanId == ChatChannelId::WORLD_DEFENSE)
            {
                // Here you can add the capital check if necessary
            }

            // Final check to ensure the channel is correct before trying to say something
            if (channel)
            {
                channel->Say(bot->GetGUID(), msg.c_str(), LANG_UNIVERSAL);
                return true;
            }
        }
    }

    return false;
}

bool PlayerbotAI::SayToParty(std::string const& msg)
{
    if (!bot->GetGroup())
        return false;

    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_PARTY, LANG_UNIVERSAL, bot->GetGUID(), {}, msg, CHAT_TAG_NONE,
                                 bot->GetName());

    for (auto receiver : GetRealPlayersInGroup())
    {
        ServerFacade::instance().SendPacket(receiver, &data);
    }

    return true;
}

bool PlayerbotAI::SayToRaid(std::string const& msg)
{
    if (!bot->GetGroup() || !bot->GetGroup()->isRaidGroup())
        return false;

    WorldPacket data;
    ChatHandler::BuildChatPacket(data, CHAT_MSG_RAID, LANG_UNIVERSAL, bot->GetGUID(), {}, msg, CHAT_TAG_NONE,
                                 bot->GetName());

    for (auto receiver : GetRealPlayersInGroup())
    {
        ServerFacade::instance().SendPacket(receiver, &data);
    }

    return true;
}

bool PlayerbotAI::Yell(std::string const& msg)
{
    if (bot->GetTeamId() == TeamId::TEAM_ALLIANCE)
    {
        bot->Yell(msg, LANG_COMMON);
    }
    else
    {
        bot->Yell(msg, LANG_ORCISH);
    }

    return true;
}

bool PlayerbotAI::Say(std::string const& msg)
{
    if (bot->GetTeamId() == TeamId::TEAM_ALLIANCE)
    {
        bot->Say(msg, LANG_COMMON);
    }
    else
    {
        bot->Say(msg, LANG_ORCISH);
    }

    return true;
}

bool PlayerbotAI::Whisper(std::string const& msg, std::string const& receiverName)
{
    const auto receiver = ObjectAccessor::FindPlayerByName(receiverName);
    if (!receiver)
    {
        return false;
    }

    if (bot->GetTeamId() == TeamId::TEAM_ALLIANCE)
    {
        bot->Whisper(msg, LANG_COMMON, receiver);
    }
    else
    {
        bot->Whisper(msg, LANG_ORCISH, receiver);
    }

    return true;
}

bool PlayerbotAI::TellMasterNoFacing(std::ostringstream& stream, PlayerbotSecurityLevel securityLevel)
{
    return TellMasterNoFacing(stream.str(), securityLevel);
}

bool PlayerbotAI::TellMasterNoFacing(std::string const text, PlayerbotSecurityLevel securityLevel)
{
    if (PlayerbotBridge::HoldsTell(bot))
        return false;

    Player* master = GetMaster();
    PlayerbotAI* masterBotAI = nullptr;
    if (master)
        masterBotAI = GET_PLAYERBOT_AI(master);

    if ((!master || (masterBotAI && !IsSelfBot(master))) &&
        (sPlayerbotAIConfig.RandomBotSayWithoutMaster || HasStrategy("debug", BOT_STATE_NON_COMBAT)))
    {
        bot->Say(text, (bot->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH));
        PlayerbotBridge::NoteCannedTell(bot);
        return true;
    }

    if (!IsTellAllowed(securityLevel))
        return false;

    time_t lastSaid = whispers[text];

    if (!lastSaid || (time(nullptr) - lastSaid) >= sPlayerbotAIConfig.RepeatDelay / 1000)
    {
        whispers[text] = time(nullptr);

        ChatMsg type = CHAT_MSG_WHISPER;
        if (currentChat.second - time(nullptr) >= 1)
            type = currentChat.first;

        WorldPacket data;
        ChatHandler::BuildChatPacket(data, type == CHAT_MSG_ADDON ? CHAT_MSG_PARTY : type,
                                     type == CHAT_MSG_ADDON ? LANG_ADDON : LANG_UNIVERSAL, bot, nullptr, text.c_str());
        master->SendDirectMessage(&data);
    }

    return true;
}

bool PlayerbotAI::TellError(std::string const text, PlayerbotSecurityLevel securityLevel)
{
    if (PlayerbotBridge::HoldsTell(bot))
        return false;

    Player* master = GetMaster();
    if (!IsTellAllowed(securityLevel) || !master || GET_PLAYERBOT_AI(master))
        return false;

    if (PlayerbotMgr* mgr = GET_PLAYERBOT_MGR(master))
        mgr->TellError(bot->GetName(), text);

    return false;
}

bool PlayerbotAI::IsTellAllowed(PlayerbotSecurityLevel securityLevel)
{
    Player* master = GetMaster();
    if (!master || master->IsBeingTeleported())
        return false;

    if (!GetSecurity()->CheckLevelFor(securityLevel, true, master))
        return false;

    if (sPlayerbotAIConfig.WhisperDistance && !bot->GetGroup() && sRandomPlayerbotMgr.IsRandomBot(bot) &&
        !master->CanBeGameMaster() &&
        (bot->GetMapId() != master->GetMapId() ||
         ServerFacade::instance().GetDistance2d(bot, master) > sPlayerbotAIConfig.WhisperDistance))
        return false;

    return true;
}

bool PlayerbotAI::TellMaster(std::ostringstream& stream, PlayerbotSecurityLevel securityLevel)
{
    return TellMaster(stream.str(), securityLevel);
}

bool PlayerbotAI::TellMaster(std::string const text, PlayerbotSecurityLevel securityLevel)
{
    if (PlayerbotBridge::HoldsTell(bot))
        return false;

    if (!master)
    {
        if (sPlayerbotAIConfig.RandomBotSayWithoutMaster)
            return TellMasterNoFacing(text, securityLevel);

        return false;
    }
    if (!TellMasterNoFacing(text, securityLevel))
        return false;

    if (!bot->isMoving() && !bot->IsInCombat() && bot->GetMapId() == master->GetMapId() &&
        !bot->HasUnitState(UNIT_STATE_IN_FLIGHT) && !bot->IsFlying())
    {
        if (!bot->HasInArc(EMOTE_ANGLE_IN_FRONT, master, sPlayerbotAIConfig.SightDistance))
            bot->SetFacingToObject(master);

        bot->HandleEmoteCommand(EMOTE_ONESHOT_TALK);
    }

    return true;
}

bool IsRealAura(Player* bot, AuraEffect const* aurEff, Unit const* unit)
{
    if (!unit || !unit->IsInWorld() || unit->IsDuringRemoveFromWorld())
        return false;

    if (!aurEff)
        return false;

    if (!unit->IsHostileTo(bot))
        return true;

    SpellInfo const* spellInfo = aurEff->GetSpellInfo();
    if (!spellInfo)
        return false;

    uint32 stacks = aurEff->GetBase()->GetStackAmount();
    if (stacks >= spellInfo->StackAmount)
        return true;

    if (aurEff->GetCaster() == bot || spellInfo->IsPositive() ||
        spellInfo->Effects[aurEff->GetEffIndex()].IsAreaAuraEffect())
        return true;

    return false;
}

bool PlayerbotAI::HasAura(std::string const name, Unit* unit, bool maxStack, bool checkIsOwner, int maxAuraAmount,
                          bool checkDuration)
{
    if (!IsValidUnit(unit))
        return false;

    std::wstring wnamepart;
    if (!Utf8toWStr(name, wnamepart))
        return false;

    wstrToLower(wnamepart);

    int auraAmount = 0;

    // Iterate through all aura types
    for (uint32 auraType = SPELL_AURA_BIND_SIGHT; auraType < TOTAL_AURAS; auraType++)
    {
        Unit::AuraEffectList const& auras = unit->GetAuraEffectsByType((AuraType)auraType);
        if (auras.empty())
            continue;

        // Iterate through each aura effect
        for (AuraEffect const* aurEff : auras)
        {
            if (!aurEff)
                continue;

            SpellInfo const* spellInfo = aurEff->GetSpellInfo();
            if (!spellInfo)
                continue;

            // Check if the aura name matches
            std::string_view const auraName = spellInfo->SpellName[0];
            if (auraName.empty() || auraName.length() != wnamepart.length() || !Utf8FitTo(auraName, wnamepart))
                continue;

            // Check if this is a valid aura for the bot
            if (IsRealAura(bot, aurEff, unit))
            {
                // Check caster if necessary
                if (checkIsOwner && aurEff->GetCasterGUID() != bot->GetGUID())
                    continue;

                // Check aura duration if necessary
                if (checkDuration && aurEff->GetBase()->GetDuration() == -1)
                    continue;

                // Count stacks and charges
                uint32 maxStackAmount = spellInfo->StackAmount;
                uint32 maxProcCharges = spellInfo->ProcCharges;

                // Count the aura based on max stack and proc charges
                if (maxStack)
                {
                    if (maxStackAmount && aurEff->GetBase()->GetStackAmount() >= maxStackAmount)
                        auraAmount++;

                    if (maxProcCharges && aurEff->GetBase()->GetCharges() >= maxProcCharges)
                        auraAmount++;
                }
                else
                {
                    auraAmount++;
                }

                // Early exit if maxAuraAmount is reached
                if (maxAuraAmount < 0 && auraAmount > 0)
                    return true;
            }
        }
    }

    // Return based on the maximum aura amount conditions
    if (maxAuraAmount >= 0)
    {
        return auraAmount == maxAuraAmount || (auraAmount > 0 && auraAmount <= maxAuraAmount);
    }

    return false;
}

bool PlayerbotAI::HasSpell(std::string const spellName) const
{
    uint32 const spellId = aiObjectContext->GetValue<uint32>("spell id", spellName)->Get();
    return spellId && bot->HasSpell(spellId);
}

Aura* PlayerbotAI::GetAura(std::string const name, Unit* unit, bool checkIsOwner, bool checkDuration, int checkStack)
{
    if (!IsValidUnit(unit))
        return nullptr;

    std::wstring wnamepart;
    if (!Utf8toWStr(name, wnamepart))
        return nullptr;

    wstrToLower(wnamepart);

    for (uint32 auraType = SPELL_AURA_BIND_SIGHT; auraType < TOTAL_AURAS; ++auraType)
    {
        Unit::AuraEffectList const& auras = unit->GetAuraEffectsByType((AuraType)auraType);
        if (auras.empty())
            continue;

        for (AuraEffect const* aurEff : auras)
        {
            SpellInfo const* spellInfo = aurEff->GetSpellInfo();
            if (!spellInfo)
                continue;

            std::string const& auraName = spellInfo->SpellName[0];

            // Directly skip if name mismatch (both length and content)
            if (auraName.empty() || auraName.length() != wnamepart.length() || !Utf8FitTo(auraName, wnamepart))
                continue;

            if (!IsRealAura(bot, aurEff, unit))
                continue;

            // Check owner if necessary
            if (checkIsOwner && aurEff->GetCasterGUID() != bot->GetGUID())
                continue;

            // Check duration if necessary
            if (checkDuration && aurEff->GetBase()->GetDuration() == -1)
                continue;

            // Check stack if necessary
            if (checkStack != -1 && aurEff->GetBase()->GetStackAmount() < checkStack)
                continue;

            return aurEff->GetBase();
        }
    }

    return nullptr;
}

bool PlayerbotAI::HasAnyAuraOf(Unit* player, ...)
{
    if (!player)
        return false;

    va_list vl;
    va_start(vl, player);

    char const* cur;
    while ((cur = va_arg(vl, char const*)) != nullptr)
    {
        if (HasAura(cur, player))
        {
            va_end(vl);
            return true;
        }
    }

    va_end(vl);
    return false;
}

// The cast check's failure as a combat_reject reason (combat-foundation MEASURES §2.3)
static CombatTally::CastRefusal CastRefusalOf(SpellCastResult result)
{
    switch (result)
    {
        case SPELL_FAILED_LINE_OF_SIGHT:
            return CombatTally::CastRefusal::Sight;
        case SPELL_FAILED_NOT_READY:
            return CombatTally::CastRefusal::Cooldown;
        case SPELL_FAILED_TOO_CLOSE:
            return CombatTally::CastRefusal::Range;
        case SPELL_FAILED_NOT_KNOWN:
        case SPELL_FAILED_SPELL_UNAVAILABLE:
            return CombatTally::CastRefusal::NotKnown;
        case SPELL_FAILED_BAD_TARGETS:
        case SPELL_FAILED_BAD_IMPLICIT_TARGETS:
        case SPELL_FAILED_TARGETS_DEAD:
        case SPELL_FAILED_TARGET_ENEMY:
        case SPELL_FAILED_TARGET_FRIENDLY:
            return CombatTally::CastRefusal::Target;
        default:
            return CombatTally::CastRefusal::Impossible;
    }
}

bool PetCasts(Player const* bot, uint32 spellId)
{
    Pet* const pet = bot ? bot->GetPet() : nullptr;
    return spellId && pet && pet->HasSpell(spellId);
}

// The ranks of the pet spells the tables name (Spell Lock, Devour Magic): the bot presses them on the pet bar (CF.90).
// The other pet spells reach CastSpell as an autocast toggle
static bool PetBarSpell(uint32 spellId)
{
    switch (spellId)
    {
        case 19244:  // Spell Lock rank 1
        case 19647:  // Spell Lock rank 2
        case 19505:  // Devour Magic rank 1
        case 19731:  // Devour Magic rank 2
        case 19734:  // Devour Magic rank 3
        case 19736:  // Devour Magic rank 4
        case 27276:  // Devour Magic rank 5
        case 27277:  // Devour Magic rank 6
        case 48011:  // Devour Magic rank 7
            return true;
        default:
            return false;
    }
}

// The pet's check as the core's pet action asks it (WorldSession::HandlePetActionHelper): the pet not casting, its
// owner alive, the pet's cooldown and global cooldown, then the cast from the pet (range, sight, silence)
static SpellCastResult PetCastCheck(Pet* pet, SpellInfo const* spellInfo, Unit* target)
{
    Spell* const spell = new Spell(pet, spellInfo, TRIGGERED_NONE);
    spell->LoadScripts();
    SpellCastResult const result = spell->CheckPetCast(target);
    delete spell;
    return result;
}

// Castable where the core's pet action casts: on OK and on "not in front", for the action turns the pet
static bool PetCastable(SpellCastResult result)
{
    return result == SPELL_CAST_OK || result == SPELL_FAILED_UNIT_NOT_INFRONT;
}

static_assert(MAX_RUNES == CastPay::RUNE_SLOTS && RUNE_DEATH == CastPay::DEATH_RUNE);

// The weapon damage of a ranged weapon spell needs ammunition (Spell's attack type and CheckItems' branch)
static bool NeedsAmmo(SpellInfo const* spellInfo)
{
    bool const ranged =
        spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED
            ? spellInfo->IsRangedWeaponSpell()
            : spellInfo->DmgClass != SPELL_DAMAGE_CLASS_MELEE && spellInfo->HasAttribute(SPELL_ATTR2_AUTO_REPEAT);
    if (!ranged)
        return false;

    for (SpellEffectInfo const& effect : spellInfo->Effects)
        if (effect.Effect == SPELL_EFFECT_WEAPON_DAMAGE || effect.Effect == SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL)
            return true;
    return false;
}

// CheckItems' ammunition test for the ranged weapon; a missing or broken weapon is the test cast's to refuse
static bool HasAmmo(Player* bot)
{
    Item* weapon = bot->GetWeaponForAttack(RANGED_ATTACK);
    if (!weapon || weapon->IsBroken())
        return true;

    uint32 const subClass = weapon->GetTemplate()->SubClass;
    switch (subClass)
    {
        case ITEM_SUBCLASS_WEAPON_THROWN:
            return bot->HasItemCount(weapon->GetEntry());
        case ITEM_SUBCLASS_WEAPON_GUN:
        case ITEM_SUBCLASS_WEAPON_BOW:
        case ITEM_SUBCLASS_WEAPON_CROSSBOW:
        {
            uint32 const ammo = bot->GetUInt32Value(PLAYER_AMMO_ID);
            if (!ammo)
                return bot->HasAura(46699);  // Requires No Ammo

            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(ammo);
            if (!proto || proto->Class != ITEM_CLASS_PROJECTILE)
                return false;

            uint32 const fits = subClass == ITEM_SUBCLASS_WEAPON_GUN ? ITEM_SUBCLASS_BULLET : ITEM_SUBCLASS_ARROW;
            return proto->SubClass == fits && bot->HasItemCount(ammo);
        }
        default:
            return true;
    }
}

// The cast gate's reading of the bot (CF.77; CastPayRules.h): what Spell::CheckItems, CheckPower and CheckRuneCost
// would ask at the cast, without a spell object (a modifier applies, no charge is used)
static CastPay::Cost CastCostOf(Player* bot, SpellInfo const* spellInfo, Item* castItem)
{
    CastPay::Cost cost;
    cost.cheatPower = bot->GetCommandStatus(CHEAT_POWER);
    cost.itemCast = castItem != nullptr;
    if (!cost.cheatPower && !cost.itemCast)
    {
        if (spellInfo->PowerType == POWER_HEALTH)
        {
            cost.power = CastPay::Resource::Health;
            cost.cost = spellInfo->CalcPowerCost(bot, spellInfo->GetSchoolMask());
            cost.current = bot->GetHealth();
        }
        else if (spellInfo->PowerType < MAX_POWERS)
        {
            Powers const power = Powers(spellInfo->PowerType);
            cost.power = static_cast<CastPay::Resource>(power);
            cost.cost = spellInfo->CalcPowerCost(bot, spellInfo->GetSchoolMask());
            cost.current = bot->GetPower(power);
        }

        SpellRuneCostEntry const* runes = spellInfo->PowerType == POWER_RUNE && spellInfo->RuneCostID &&
                                                  bot->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_ABILITY)
                                              ? sSpellRuneCostStore.LookupEntry(spellInfo->RuneCostID)
                                              : nullptr;
        if (runes && !runes->NoRuneCost())
        {
            cost.runeCost = true;
            for (uint32 i = 0; i < CastPay::RUNE_KINDS; ++i)
            {
                int32 count = runes->RuneCost[i];
                bot->ApplySpellMod(spellInfo->Id, SPELLMOD_COST, count);
                cost.runes[i] = count;
            }
            for (uint8 i = 0; i < MAX_RUNES; ++i)
                cost.slots[i] = {static_cast<uint8>(bot->GetCurrentRune(i)), bot->GetRuneCooldown(i) == 0};
        }
    }

    cost.reagentFree =
        (castItem && castItem->GetTemplate()->HasFlag(ITEM_FLAG_NO_REAGENT_COST)) || bot->CanNoReagentCast(spellInfo);
    for (uint32 i = 0; !cost.reagentFree && cost.reagentsHeld && i < MAX_SPELL_REAGENTS; ++i)
    {
        if (spellInfo->Reagent[i] <= 0)
            continue;
        uint32 const item = spellInfo->Reagent[i];
        // a cast item that is its own reagent: CheckItems counts its charges
        if (castItem && castItem->GetEntry() == item)
            continue;
        cost.reagentsHeld = bot->HasItemCount(item, spellInfo->ReagentCount[i]);
    }

    cost.needsAmmo = NeedsAmmo(spellInfo);
    if (cost.needsAmmo)
        cost.hasAmmo = HasAmmo(bot);
    return cost;
}

// The cast gate (CF.77, INTERFACE §3.1), before every test cast of the bot's own spells: false when the bot cannot pay
// for the spell now, the refusal set (power_gate or reagents) and noted with its resource; a power or rune lack is
// also the fight tally's evidence of waiting (the power gate's note, in its points)
static bool CanPayFor(Player* bot, SpellInfo const* spellInfo, Item* castItem, CombatTally::CastRefusal& refusal,
                      CombatTally::PowerGate& gate)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_TOTAL, "Cast gate", nullptr) : nullptr;
    CastPay::Cost const cost = CastCostOf(bot, spellInfo, castItem);
    std::optional<CastPay::Resource> const lack = CastPay::FirstLack(cost);
    if (lack)
    {
        uint32 const now = getMSTime();
        refusal = CastPay::RefusalOf(*lack);
        gate.Refused(*lack, now);
        if (refusal == CombatTally::CastRefusal::PowerGate)
        {
            uint32 max = 0;
            if (*lack == CastPay::Resource::Health)
                max = bot->GetMaxHealth();
            else if (static_cast<uint32>(*lack) < MAX_POWERS)
                max = bot->GetMaxPower(static_cast<Powers>(*lack));
            gate.Note(*lack, CastPay::NotePoints(*lack, static_cast<uint32>(std::max(cost.cost, 0)), max), now);
        }
    }

    if (pmo)
        pmo->finish();
    return !lack;
}

bool PlayerbotAI::CanCastSpell(std::string const name, Unit* target, Item* itemTarget)
{
    return CanCastSpell(aiObjectContext->GetValue<uint32>("spell id", name)->Get(), target, true, itemTarget);
}

bool PlayerbotAI::CanCastSpell(uint32 spellid, Unit* target, bool checkHasSpell, Item* itemTarget, Item* castItem)
{
    if (!spellid)
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. No spellid. - spellid: {}, bot name: {}", spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::NotKnown;
        return false;
    }

    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Unit state lost control. - spellid: {}, bot name: {}", spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    if (!target)
        target = bot;

    if (!IsValidUnit(target))
    {
        castRefusal = CombatTally::CastRefusal::Target;
        return false;
    }

    // A spell the pet has is the pet's cast (CF.90): one the bot presses on the pet bar is asked as the core's pet
    // action asks it, from where the pet stands (a table row sends it nowhere); the others are an autocast toggle
    if (PetCasts(bot, spellid))
    {
        SpellInfo const* const petSpell = PetBarSpell(spellid) ? sSpellMgr->GetSpellInfo(spellid) : nullptr;
        if (!petSpell)
            return true;
        SpellCastResult const result = PetCastCheck(bot->GetPet(), petSpell, target);
        if (PetCastable(result))
            return true;
        switch (result)
        {
            case SPELL_FAILED_NOT_READY:
                castRefusal = CombatTally::CastRefusal::Cooldown;
                break;
            case SPELL_FAILED_OUT_OF_RANGE:
            case SPELL_FAILED_LINE_OF_SIGHT:
                castRefusal = CombatTally::CastRefusal::Range;
                break;
            default:
                castRefusal = CombatTally::CastRefusal::Impossible;
                break;
        }
        return false;
    }

    if (checkHasSpell && !bot->HasSpell(spellid))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Bot not has spell. - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::NotKnown;
        return false;
    }

    // A reaction that breaks the own cast passes the channel: the channel stops before it is cast (CF.81)
    bool const breakAsk = reactionEngine && reactionEngine->AsksToBreak();
    if (!breakAsk && bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "CanCastSpell() target name: {}, spellid: {}, bot name: {}, failed because has current channeled spell",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    if (bot->HasSpellCooldown(spellid))
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. Spell not has cooldown. - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Cooldown;
        return false;
    }

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. No spellInfo. - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::NotKnown;
        return false;
    }

    if ((bot->GetShapeshiftForm() == FORM_FLIGHT || bot->GetShapeshiftForm() == FORM_FLIGHT_EPIC) && !bot->IsInCombat())
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Can cast spell failed. In flight form (not in combat). - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    uint32 CastingTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    // bool interruptOnMove = spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT;
    if ((CastingTime || spellInfo->IsAutoRepeatRangedSpell()) && bot->isMoving())
    {
        if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            LOG_DEBUG("playerbots", "Casting time and bot is moving - target name: {}, spellid: {}, bot name: {}",
                target->GetName(), spellid, bot->GetName());

        castRefusal = CombatTally::CastRefusal::Impossible;
        return false;
    }

    if (!itemTarget)
    {
        // Exception for Deep Freeze (44572) - allow cast for damage on immune targets (e.g., bosses)
        // G4c-d: and the team cc chain onto the team's own cyclone, timed to land after its end (CcLandsInImmunity),
        // unless an immunity besides the cyclone's blocks it (the state is read only here, never made)
        if (target->IsImmunedToSpell(spellInfo))
        {
            bool const chainThroughCyclone = tactics->ccState && tactics->ccState->ChainImmuneEndMs &&
                                             tactics->ccState->PickRow != CC_NO_ROW &&
                                             tactics->ccState->PickTarget == target->GetGUID() &&
                                             tactics->ccState->KnownSpell[tactics->ccState->PickRow] == spellid &&
                                             !CcImmuneBesidesCyclone(target, spellInfo);
            // Deep Freeze; Shattering Throw (64382), which removes the immunity
            if (spellid != 44572 && spellid != 64382 && !chainThroughCyclone)
            {
                if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
                    LOG_DEBUG("playerbots", "target is immuned to spell - target name: {}, spellid: {}, bot name: {}",
                        target->GetName(), spellid, bot->GetName());

                castRefusal = CombatTally::CastRefusal::Target;
                return false;
            }
            // Otherwise, allow Deep Freeze even if immune
        }

        if (bot != target && ServerFacade::instance().GetDistance2d(bot, target) > sPlayerbotAIConfig.SightDistance)
        {
            if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
                LOG_DEBUG("playerbots", "target is out of sight distance - target name: {}, spellid: {}, bot name: {}",
                    target->GetName(), spellid, bot->GetName());

            castRefusal = CombatTally::CastRefusal::Range;
            return false;
        }
    }

    if (!CanPayFor(bot, spellInfo, castItem, castRefusal, powerGate))
        return false;

    Unit* oldSel = bot->GetSelectedUnit();
    // A break while the own cast prepares ends that cast's GCD (Spell::cancel): a reaction's test skips it (CF.81)
    Spell const* const preparing = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    bool const gcdEnds =
        breakAsk && preparing && preparing->getState() == SPELL_STATE_PREPARING && CastBreak::BreakEndsGcd(false);
    // TRIGGERED_IGNORE_POWER_AND_REAGENT_COST: the test cast does not call CheckPower, whose spell mods would use a
    // buff's charge (e.g. dk freezing fog for howling blast); the cast gate above asks the cost without a spell object
    Spell* spell = new Spell(bot, spellInfo,
                             gcdEnds ? TriggerCastFlags(TRIGGERED_IGNORE_POWER_AND_REAGENT_COST | TRIGGERED_IGNORE_GCD)
                                     : TRIGGERED_IGNORE_POWER_AND_REAGENT_COST);

    spell->m_targets.SetUnitTarget(target);
    spell->m_CastItem = castItem;
    if (itemTarget == nullptr)
        itemTarget = aiObjectContext->GetValue<Item*>("item for spell", spellid)->Get();

    spell->m_targets.SetItemTarget(itemTarget);
    SpellCastResult result = spell->CheckCast(true);
    delete spell;

    // if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
    // {
    //     if (result != SPELL_FAILED_NOT_READY && result != SPELL_CAST_OK)
    //         LOG_DEBUG("playerbots", "CanCastSpell - target name: {}, spellid: {}, bot name: {}, result: {}",
    //             target->GetName(), spellid, bot->GetName(), result);
    // }

    if (oldSel)
        bot->SetSelection(oldSel->GetGUID());

    switch (result)
    {
        case SPELL_FAILED_OUT_OF_RANGE:
            // A reaction that breaks the own cast is cast the moment the cast stops and cannot walk into range first:
            // out of range it would break the cast for nothing, again on every tick (CF11 review)
            if (!breakAsk)
                return true;
            castRefusal = CombatTally::CastRefusal::Range;
            return false;
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
        case SPELL_FAILED_NOT_SHAPESHIFT:
            return true;
        default:
            if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
                LOG_DEBUG("playerbots", "CanCastSpell Check Failed. - target name: {}, spellid: {}, bot name: {}, result: {}",
                    target->GetName(), spellid, bot->GetName(), result);

            castRefusal = CastRefusalOf(result);
            return false;
    }
}

bool PlayerbotAI::CanCastSpell(uint32 spellid, GameObject* goTarget, bool checkHasSpell, Item* castItem)
{
    if (!spellid)
        return false;

    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return false;

    Pet* pet = bot->GetPet();
    if (pet && pet->HasSpell(spellid))
        return true;

    if (checkHasSpell && !bot->HasSpell(spellid))
        return false;

    if (bot->HasSpellCooldown(spellid))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
        return false;

    int32 CastingTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(bot) : spellInfo->GetDuration();
    if (CastingTime > 0 && bot->isMoving())
        return false;

    if (ServerFacade::instance().GetDistance2d(bot, goTarget) > sPlayerbotAIConfig.SightDistance)
        return false;

    if (!CanPayFor(bot, spellInfo, castItem, castRefusal, powerGate))
        return false;

    // ObjectGuid oldSel = bot->GetTarget();
    // bot->SetTarget(goTarget->GetGUID());
    Spell* spell = new Spell(bot, spellInfo, TRIGGERED_NONE);

    spell->m_CastItem = castItem;
    spell->m_targets.SetGOTarget(goTarget);
    Item* item = aiObjectContext->GetValue<Item*>("item for spell", spellid)->Get();
    spell->m_targets.SetItemTarget(item);

    SpellCastResult result = spell->CheckCast(true);
    delete spell;
    // if (oldSel)
    //     bot->SetTarget(oldSel);

    switch (result)
    {
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
            return true;
        default:
            break;
    }

    return false;
}

bool PlayerbotAI::CanCastSpell(uint32 spellid, float x, float y, float z, bool checkHasSpell, Item* itemTarget)
{
    if (!spellid)
        return false;

    Pet* pet = bot->GetPet();
    if (pet && pet->HasSpell(spellid))
        return true;

    if (checkHasSpell && !bot->HasSpell(spellid))
        return false;

    if (bot->HasSpellCooldown(spellid))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
        return false;

    if (!itemTarget)
    {
        if (bot->GetDistance(x, y, z) > sPlayerbotAIConfig.SightDistance)
            return false;
    }

    if (!CanPayFor(bot, spellInfo, nullptr, castRefusal, powerGate))
        return false;

    Spell* spell = new Spell(bot, spellInfo, TRIGGERED_NONE);

    spell->m_targets.SetDst(x, y, z, 0.f);

    Item* item = itemTarget ? itemTarget : aiObjectContext->GetValue<Item*>("item for spell", spellid)->Get();
    spell->m_targets.SetItemTarget(item);

    SpellCastResult result = spell->CheckCast(true);
    delete spell;

    switch (result)
    {
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
            return true;
        default:
            return false;
    }
}

bool PlayerbotAI::CastSpell(std::string const name, Unit* target, Item* itemTarget)
{
    if (!IsValidUnit(target))
        return false;

    bool result = CastSpell(aiObjectContext->GetValue<uint32>("spell id", name)->Get(), target, itemTarget);
    if (result)
    {
        aiObjectContext->GetValue<time_t>("last spell cast time", name)->Set(time(nullptr));
    }

    return result;
}

bool PlayerbotAI::CastSpell(uint32 spellId, Unit* target, Item* itemTarget)
{
    lastPrepareResult = -1;
    // A test's nocast bot starts no spell of its own (TestConstraints::CastsOnItsOwn)
    if (!TestConstraints::CastsOnItsOwn(testConstraints))
        return false;
    if (!spellId)
        return false;

    if (!target)
        target = bot;

    if (!IsValidUnit(target))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return false;

    // A spell the pet has is the pet's cast (CF.90). The ones the tables name (Spell Lock, Devour Magic) are the press
    // on the pet bar, through the core's pet action after the pet's check: the pet casts from its place on its own
    // cooldown and global cooldown, and nothing of the bot's own cast runs (selection, facing, standing up, the global
    // cooldown, the next check's delay, the cast rows). The other pet spells toggle their autocast
    if (PetCasts(bot, spellId))
    {
        Pet* const pet = bot->GetPet();
        if (PetBarSpell(spellId))
        {
            if (!PetCastable(PetCastCheck(pet, spellInfo, target)))
                return false;
            bot->GetSession()->HandlePetActionHelper(pet, pet->GetGUID(), spellId, ACT_ENABLED, target->GetGUID());
            // the action set the pet's cooldown when it cast (the check above left none)
            return pet->HasSpellCooldown(spellId);
        }

        bool autocast = false;
        for (unsigned int& m_autospell : pet->m_autospells)
        {
            if (m_autospell == spellId)
            {
                autocast = true;
                break;
            }
        }

        pet->ToggleAutocast(spellInfo, !autocast);
        std::ostringstream out;
        out << (autocast ? "|cffff0000|Disabling" : "|cFF00ff00|Enabling") << " pet auto-cast for ";
        out << chatHelper.FormatSpell(spellInfo);
        TellMaster(out);
        return true;
    }

    // aiObjectContext->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
    // aiObjectContext->GetValue<time_t>("stay time")->Set(0);

    if ((bot->IsFlying() && !bot->HasAura(SPELL_GRAVITY_LAPSE_TK) && !bot->HasAura(SPELL_GRAVITY_LAPSE_MGT)) ||
        bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
    {
        return false;
    }

    // bot->ClearUnitState(UNIT_STATE_CHASE);
    // bot->ClearUnitState(UNIT_STATE_FOLLOW);

    bool failWithDelay = false;
    if (!bot->IsStandState())
    {
        bot->SetStandState(UNIT_STAND_STATE_STAND);
        failWithDelay = true;
    }

    ObjectGuid oldSel = bot->GetSelectedUnit() ? bot->GetSelectedUnit()->GetGUID() : ObjectGuid();
    // G4e: the own target before the cast (the focus act line, while the harness counts or the tactic is on here),
    // and an action on the focus target (never the own target), which gives the selection back after the cast, a
    // failed one too (FocusSelectionAfterCast)
    bool const notesFocus = target != bot && (pvpTestCounting || TacticEnabledHere(TacticId::FocusTarget));
    bool const onFocus = tactics->focusState && tactics->focusState->Target.Is(target->GetGUID());
    ObjectGuid ownBefore;
    if (notesFocus || onFocus)
    {
        Unit* const current = aiObjectContext->GetValue<Unit*>("current target")->Get();
        ownBefore = current ? current->GetGUID() : ObjectGuid::Empty;
    }

    bool const focusAct = onFocus && ClassifyFocusAct(target->GetGUID().GetRawValue(), ownBefore.GetRawValue(),
                                                      tactics->focusState->Target.Pick.Guid) == FocusAct::Focus;
    auto const restoreFocusSelection = [this, &oldSel, target, focusAct]()
    {
        if (focusAct)
            bot->SetSelection(
                ObjectGuid(FocusSelectionAfterCast(oldSel.GetRawValue(), target->GetGUID().GetRawValue(), true)));
    };

    bot->SetSelection(target->GetGUID());
    WorldObject* faceTo = target;
    if (!bot->HasInArc(CAST_ANGLE_IN_FRONT, faceTo) && (spellInfo->FacingCasterFlags & SPELL_FACING_FLAG_INFRONT))
    {
        // G2a: under the natural facing the bot turns, and the cast waits while the target is outside the core's
        // 180-degree arc (the engine tries again after CastRetryMs); else the snap, as before
        if (!FaceTarget(faceTo, TurnSnapSite::CastSpell))
        {
            tactics->GetTurnState().NoteCastWait(target->GetGUID().GetRawValue(), getMSTime());

            SetNextCheckDelay(sPlayerbotAIConfig.NaturalFacing.CastRetryMs);
            restoreFocusSelection();
            return false;
        }
        // failWithDelay = true;
    }

    tactics->BeforeCast(target, spellInfo);

    if (failWithDelay)
    {
        SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
        restoreFocusSelection();
        return false;
    }

    Spell* spell = new Spell(bot, spellInfo, TRIGGERED_NONE);

    bool const isOpeningSpell =
        spellInfo->HasEffect(SPELL_EFFECT_OPEN_LOCK) || spellInfo->HasEffect(SPELL_EFFECT_SKINNING);
    SpellCastTargets targets;
    if (!isOpeningSpell && (spellInfo->Targets & TARGET_FLAG_ITEM || spellInfo->Targets & TARGET_FLAG_GAMEOBJECT_ITEM))
    {
        Item* item = itemTarget ? itemTarget : aiObjectContext->GetValue<Item*>("item for spell", spellId)->Get();
        targets.SetItemTarget(item);

        if (bot->GetTradeData())
        {
            bot->GetTradeData()->SetSpell(spellId);
            delete spell;
            // if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
            //     LOG_DEBUG("playerbots", "Spell cast no item - target name: {}, spellid: {}, bot name: {}",
            //         target->GetName(), spellId, bot->GetName());

            return true;
        }
    }
    else if (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION)
    {
        // WorldLocation aoe = aiObjectContext->GetValue<WorldLocation>("aoe position")->Get();
        // targets.SetDst(aoe);
        targets.SetDst(*target);
    }
    else if (spellInfo->Targets & TARGET_FLAG_SOURCE_LOCATION)
    {
        targets.SetDst(*bot);
    }
    else
    {
        targets.SetUnitTarget(target);
    }

    if (isOpeningSpell)
    {
        LootObject loot = *aiObjectContext->GetValue<LootObject>("loot target");
        GameObject* go = GetGameObject(loot.guid);
        // Use the loot-target object if it exists and is spawned, and either no item was given or the item is its key.
        if (go && go->isSpawned() && (!itemTarget || itemTarget->GetEntry() == loot.reqItem))
        {
            switch (go->GetGoType())
            {
                case GAMEOBJECT_TYPE_DOOR:
                case GAMEOBJECT_TYPE_BUTTON:
                case GAMEOBJECT_TYPE_QUESTGIVER:
                case GAMEOBJECT_TYPE_CHEST:
                case GAMEOBJECT_TYPE_GENERIC:
                case GAMEOBJECT_TYPE_SPELL_FOCUS:
                case GAMEOBJECT_TYPE_GOOBER:
                case GAMEOBJECT_TYPE_FLAGSTAND:
                    break;
                default:
                {
                    WorldPacket packetgouse(CMSG_GAMEOBJ_USE, 8);
                    packetgouse << loot.guid;
                    bot->GetSession()->HandleGameObjectUseOpcode(packetgouse);
                    break;
                }
            }

            targets.SetGOTarget(go);
            faceTo = go;
            ServerFacade::instance().SetFacingTo(bot, go);
            if (itemTarget && spellInfo->HasEffect(SPELL_EFFECT_OPEN_LOCK) && itemTarget->GetEntry() == loot.reqItem)
                spell->m_CastItem = itemTarget;
        }
        else if (itemTarget)
        {
            Player* trader = bot->GetTrader();
            if (trader)
            {
                targets.SetTradeItemTarget(bot);
                targets.SetUnitTarget(bot);
                faceTo = trader;
            }
            else
            {
                targets.SetItemTarget(itemTarget);
            }
        }
        else
        {
            if (Unit* creature = GetUnit(loot.guid))
            {
                targets.SetUnitTarget(creature);
                faceTo = creature;
            }
        }
    }

    // Before prepare(): afterwards the event owns it and GetCastTime() becomes valid; a
    // CanPrepare veto returns before the event exists, so the spell would leak instead.
    if (bot->isMoving() && (spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT) &&
        spellInfo->CalcCastTime(bot) > 0)
    {
        // bot->StopMoving();
        SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
        delete spell;
        restoreFocusSelection();
        return false;
    }

    // spell->m_targets.SetUnitTarget(target);
    // SpellCastResult spellSuccess = spell->CheckCast(true);
    // if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
    //     LOG_DEBUG("playerbots", "Spell cast result - target name: {}, spellid: {}, bot name: {}, result: {}",
    //         target->GetName(), spellId, bot->GetName(), spellSuccess);

    // if (spellSuccess != SPELL_CAST_OK)
    //     return false;

    // Harness counting reads the target's DR state before the cast, as the cast itself changes it. A partner's CC
    // landing in the same moment can race with this read; accepted.
    bool const counting = pvpTestCounting;
    uint32 drGroup = 0;
    bool atImmune = false;
    InterruptHit interruptHit;
    // G5c-c: the kick's cooldown and a heal it stops, while the Interrupt tactic follows the kick
    bool const followsKick =
        target != bot && InterruptFollows(sPlayerbotAIConfig.TacticInterrupt) && TacticEnabledHere(TacticId::Interrupt);
    if (counting || followsKick)
        interruptHit = ReadInterruptHit(bot, spellInfo, target);

    if (counting)
    {
        drGroup = GetPvpTestCastGroup(spellInfo);
        atImmune = IsPvpTestCcGroup(drGroup) && target != bot && target->IsPlayer() &&
                   target->GetDiminishing(static_cast<DiminishingGroup>(drGroup)) == DIMINISHING_LEVEL_IMMUNE;
    }

    SpellCastResult result = spell->prepare(&targets);

    if (result != SPELL_CAST_OK)
    {
        lastPrepareResult = static_cast<int32>(result);
        // if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
        //     LOG_DEBUG("playerbots", "Spell cast failed. - target name: {}, spellid: {}, bot name: {}, result: {}",
        //         target->GetName(), spellId, bot->GetName(), result);

        if (HasStrategy("debug spell", BOT_STATE_NON_COMBAT))
        {
            std::ostringstream out;
            out << "Spell cast failed - ";
            out << "Spell ID: " << spellId << " (" << ChatHelper::FormatSpell(spellInfo) << "), ";
            out << "Error Code: " << static_cast<int>(result) << " (0x" << std::hex << static_cast<int>(result)
                << std::dec << "), ";
            out << "Bot: " << bot->GetName() << ", ";

            // Check spell target type
            if (targets.GetUnitTarget())
            {
                out << "Target: Unit (" << targets.GetUnitTarget()->GetName()
                    << ", Low GUID: " << targets.GetUnitTarget()->GetGUID().GetCounter()
                    << ", High GUID: " << static_cast<uint32>(targets.GetUnitTarget()->GetGUID().GetHigh()) << "), ";
            }

            if (targets.GetGOTarget())
            {
                out << "Target: GameObject (Low GUID: " << targets.GetGOTarget()->GetGUID().GetCounter()
                    << ", High GUID: " << static_cast<uint32>(targets.GetGOTarget()->GetGUID().GetHigh()) << "), ";
            }

            if (targets.GetItemTarget())
            {
                out << "Target: Item (Low GUID: " << targets.GetItemTarget()->GetGUID().GetCounter()
                    << ", High GUID: " << static_cast<uint32>(targets.GetItemTarget()->GetGUID().GetHigh()) << "), ";
            }

            // Check if bot is in trade mode
            if (bot->GetTradeData())
            {
                out << "Trade Mode: Active, ";
                Item* tradeItem = bot->GetTradeData()->GetTraderData()->GetItem(TRADE_SLOT_NONTRADED);
                if (tradeItem)
                {
                    out << "Trade Item: " << tradeItem->GetEntry()
                        << " (Low GUID: " << tradeItem->GetGUID().GetCounter()
                        << ", High GUID: " << static_cast<uint32>(tradeItem->GetGUID().GetHigh()) << "), ";
                }
                else
                {
                    out << "Trade Item: None, ";
                }
            }
            else
            {
                out << "Trade Mode: Inactive, ";
            }

            TellMasterNoFacing(out);
        }

        restoreFocusSelection();
        return false;
    }
    // if (spellInfo->Effects[0].Effect == SPELL_EFFECT_OPEN_LOCK || spellInfo->Effects[0].Effect ==
    // SPELL_EFFECT_SKINNING)
    // {
    //     LootObject loot = *aiObjectContext->GetValue<LootObject>("loot target");
    //     if (!loot.IsLootPossible(bot))
    //     {
    //         spell->cancel();
    //         delete spell;
    //         if (!sPlayerbotAIConfig.LogInGroupOnly || (bot->GetGroup() && HasGameClientMaster()))
    //             LOG_DEBUG("playerbots", "Spell cast loot - target name: {}, spellid: {}, bot name: {}",
    //                 target->GetName(), spellId, bot->GetName());

    //         return false;
    //     }
    // }

    // WaitForSpellCast(spell);

    aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get().Set(spellId, target->GetGUID(), time(nullptr));

    aiObjectContext->GetValue<PositionMap&>("position")->Get()["random"].Reset();

    if (oldSel || focusAct)
        bot->SetSelection(
            ObjectGuid(FocusSelectionAfterCast(oldSel.GetRawValue(), target->GetGUID().GetRawValue(), focusAct)));

    if (HasStrategy("debug spell", BOT_STATE_NON_COMBAT))
    {
        std::ostringstream out;
        out << "Casting " << ChatHelper::FormatSpell(spellInfo);
        TellMasterNoFacing(out);
    }

    forceRebuff.NoteCast(spellInfo);

    tactics->AfterCast(spellId, spellInfo, spell, target,
                       {.oldSel = oldSel,
                        .ownBefore = ownBefore,
                        .interruptHit = interruptHit,
                        .drGroup = drGroup,
                        .counting = counting,
                        .followsKick = followsKick,
                        .atImmune = atImmune,
                        .notesFocus = notesFocus});

    return true;
}

bool PlayerbotAI::CastSpell(uint32 spellId, float x, float y, float z, Item* itemTarget)
{
    if (!TestConstraints::CastsOnItsOwn(testConstraints))
        return false;

    if (!spellId)
        return false;

    Pet* pet = bot->GetPet();
    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (pet && pet->HasSpell(spellId))
    {
        bool autocast = false;
        for (unsigned int& m_autospell : pet->m_autospells)
        {
            if (m_autospell == spellId)
            {
                autocast = true;
                break;
            }
        }

        pet->ToggleAutocast(spellInfo, !autocast);
        std::ostringstream out;
        out << (autocast ? "|cffff0000|Disabling" : "|cFF00ff00|Enabling") << " pet auto-cast for ";
        out << chatHelper.FormatSpell(spellInfo);
        TellMaster(out);
        return true;
    }

    // aiObjectContext->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
    // aiObjectContext->GetValue<time_t>("stay time")->Set(0);

    // MotionMaster& mm = *bot->GetMotionMaster();

    if ((bot->IsFlying() && !bot->HasAura(SPELL_GRAVITY_LAPSE_TK) && !bot->HasAura(SPELL_GRAVITY_LAPSE_MGT)) ||
        bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
    {
        return false;
    }

    // bot->ClearUnitState(UNIT_STATE_CHASE);
    // bot->ClearUnitState(UNIT_STATE_FOLLOW);

    bool failWithDelay = false;
    if (!bot->IsStandState())
    {
        bot->SetStandState(UNIT_STAND_STATE_STAND);
        failWithDelay = true;
    }

    ObjectGuid oldSel = bot->GetSelectedUnit() ? bot->GetSelectedUnit()->GetGUID() : ObjectGuid();

    // G2a: a ground-targeted cast needs no facing (the core checks the arc for a unit target only); where the bot
    // turns naturally it does not snap to the point (a player drops the circle without turning), else as before
    if (!bot->isMoving() && !NaturalFacingHere(this, getMSTime()))
        bot->SetFacingTo(bot->GetAngle(x, y));

    if (failWithDelay)
    {
        SetNextCheckDelay(sPlayerbotAIConfig.GlobalCoolDown);
        return false;
    }

    Spell* spell = new Spell(bot, spellInfo, TRIGGERED_NONE);

    SpellCastTargets targets;
    if (spellInfo->Targets & TARGET_FLAG_ITEM || spellInfo->Targets & TARGET_FLAG_GAMEOBJECT_ITEM)
    {
        Item* item = itemTarget ? itemTarget : aiObjectContext->GetValue<Item*>("item for spell", spellId)->Get();
        targets.SetItemTarget(item);

        if (bot->GetTradeData())
        {
            bot->GetTradeData()->SetSpell(spellId);
            delete spell;
            return true;
        }
    }
    else if (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION)
    {
        // WorldLocation aoe = aiObjectContext->GetValue<WorldLocation>("aoe position")->Get();
        targets.SetDst(x, y, z, 0.f);
    }
    else if (spellInfo->Targets & TARGET_FLAG_SOURCE_LOCATION)
    {
        targets.SetDst(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), 0.f);
    }
    else
    {
        delete spell;
        return false;
    }

    bool const isOpeningSpell =
        spellInfo->HasEffect(SPELL_EFFECT_OPEN_LOCK) || spellInfo->HasEffect(SPELL_EFFECT_SKINNING);
    if (isOpeningSpell)
    {
        delete spell;
        return false;
    }

    // Before prepare(): afterwards the event owns and deletes the spell (no double free).
    // A CanPrepare veto returns before the event exists, so the spell would leak instead.
    if (bot->isMoving() && (spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_MOVEMENT) &&
        spellInfo->CalcCastTime(bot) > 0)
    {
        // bot->StopMoving();
        SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
        delete spell;
        return false;
    }

    SpellCastResult result = spell->prepare(&targets);
    if (result != SPELL_CAST_OK)
        return false;

    // WaitForSpellCast(spell);
    aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get().Set(spellId, bot->GetGUID(), time(nullptr));
    aiObjectContext->GetValue<PositionMap&>("position")->Get()["random"].Reset();

    if (oldSel)
        bot->SetSelection(oldSel);

    if (HasStrategy("debug spell", BOT_STATE_NON_COMBAT))
    {
        std::ostringstream out;
        out << "Casting " << ChatHelper::FormatSpell(spellInfo);
        TellMasterNoFacing(out);
    }

    return true;
}

// Implemented for IoC (extend for SotA if needed): building-damaging missile at the siege position, or Ram at the gate
static bool IsSiegeShot(Player* bot, AiObjectContext* context, uint32 spellId)
{
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
    PositionInfo siege = context->GetValue<PositionMap&>("position")->Get()["bg siege"];
    if (!bot->GetVehicle() || !info || !siege.isSet())
        return false;
    if (info->Targets & TARGET_FLAG_DEST_LOCATION)
    {
        // a gate shot launches a missile that damages buildings (Boulder, Glaive, Cannon; not Napalm or rockets)
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.Effect == SPELL_EFFECT_TRIGGER_MISSILE)
                if (SpellInfo const* missile = sSpellMgr->GetSpellInfo(effect.TriggerSpell))
                    if (missile->HasEffect(SPELL_EFFECT_GAMEOBJECT_DAMAGE))
                        return true;
        return false;
    }
    Unit* base = bot->GetVehicleBase();
    return !info->Targets && info->HasEffect(SPELL_EFFECT_GAMEOBJECT_DAMAGE) && base &&
           base->GetExactDist2d(siege.x, siege.y) < 15.0f;
}

bool PlayerbotAI::CanCastVehicleSpell(uint32 spellId, Unit* target)
{
    if (!spellId)
        return false;

    if (IsSiegeShot(bot, aiObjectContext, spellId))
        target = nullptr;  // the gate at the siege position, not the current target
    else if (!IsValidUnit(target))
        return false;

    Vehicle* vehicle = bot->GetVehicle();
    if (!vehicle)
        return false;

    // do not allow if no spells
    VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
    if (!seat || !(seat->m_flags & VEHICLE_SEAT_FLAG_CAN_CAST))
        return false;

    Unit* vehicleBase = vehicle->GetBase();
    Unit* spellTarget = target;

    if (!spellTarget)
        spellTarget = vehicleBase;

    if (!IsValidUnit(spellTarget))
        return false;

    if (vehicleBase->HasSpellCooldown(spellId))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return false;

    // check BG siege position set in BG Tactics
    PositionInfo siegePos = GetAiObjectContext()->GetValue<PositionMap&>("position")->Get()["bg siege"];

    // do not cast spell on self if spell is location based
    if (!(siegePos.isSet() || spellTarget != vehicleBase) && spellInfo->Targets & TARGET_FLAG_DEST_LOCATION)
        return false;

    uint32 CastingTime = !spellInfo->IsChanneled() ? spellInfo->CalcCastTime(vehicleBase) : spellInfo->GetDuration();
    if (CastingTime && vehicleBase->isMoving())
        return false;

    if (vehicleBase != spellTarget && ServerFacade::instance().GetDistance2d(vehicleBase, spellTarget) > 120.0f)
        return false;

    if (!target && siegePos.isSet())
    {
        if (ServerFacade::instance().GetDistance2d(vehicleBase, siegePos.x, siegePos.y) > 120.0f)
            return false;
    }

    Spell* spell = new Spell(vehicleBase, spellInfo, TRIGGERED_NONE);

    WorldLocation dest;
    if (siegePos.isSet())
        dest = WorldLocation(bot->GetMapId(), siegePos.x, siegePos.y, siegePos.z, 0);
    else if (spellTarget != vehicleBase)
        dest = WorldLocation(spellTarget->GetMapId(), spellTarget->GetPosition());

    if (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION)
        spell->m_targets.SetDst(dest);
    else if (spellTarget != vehicleBase)
        spell->m_targets.SetUnitTarget(spellTarget);

    SpellCastResult result = spell->CheckCast(true);
    delete spell;

    switch (result)
    {
        case SPELL_FAILED_NOT_INFRONT:
        case SPELL_FAILED_NOT_STANDING:
        case SPELL_FAILED_UNIT_NOT_INFRONT:
        case SPELL_FAILED_MOVING:
        case SPELL_FAILED_TRY_AGAIN:
        case SPELL_CAST_OK:
            return true;
        default:
            return false;
    }

    return false;
}

bool PlayerbotAI::CastVehicleSpell(uint32 spellId, Unit* target)
{
    if (!spellId)
        return false;

    if (IsSiegeShot(bot, aiObjectContext, spellId))
        target = nullptr;  // the gate at the siege position, not the current target
    else if (!IsValidUnit(target))
        return false;

    Vehicle* vehicle = bot->GetVehicle();
    if (!vehicle)
        return false;

    // do not allow if no spells
    VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
    if (!seat || !(seat->m_flags & VEHICLE_SEAT_FLAG_CAN_CAST))
        return false;

    Unit* vehicleBase = vehicle->GetBase();
    Unit* spellTarget = target;

    if (!spellTarget)
        spellTarget = vehicleBase;

    if (!IsValidUnit(spellTarget))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
    if (!spellInfo)
        return false;

    // check BG siege position set in BG Tactics
    PositionInfo siegePos = GetAiObjectContext()->GetValue<PositionMap&>("position")->Get()["bg siege"];
    if (!target && siegePos.isSet())
    {
        if (ServerFacade::instance().GetDistance2d(vehicleBase, siegePos.x, siegePos.y) > 120.0f)
            return false;
    }

    // do not cast spell on self if spell is location based
    if (!(siegePos.isSet() || spellTarget != vehicleBase) && (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION) != 0)
        return false;

    if (seat->CanControl())
    {
        // aiObjectContext->GetValue<LastMovement&>("last movement")->Get().Set(nullptr);
        // aiObjectContext->GetValue<time_t>("stay time")->Set(0);
    }

    // bot->clearUnitState(UNIT_STAT_CHASE);
    // bot->clearUnitState(UNIT_STAT_FOLLOW);

    // ObjectGuid oldSel = bot->GetSelectionGuid();
    // bot->SetSelectionGuid(target->GetGUID());

    // turn vehicle if target is not in front
    bool failWithDelay = false;
    if (spellTarget != vehicleBase && (seat->CanControl() || (seat->m_flags & VEHICLE_SEAT_FLAG_ALLOW_TURNING)))
    {
        if (!vehicleBase->HasInArc(CAST_ANGLE_IN_FRONT, spellTarget, 100.0f))
        {
            vehicleBase->SetFacingToObject(spellTarget);
            failWithDelay = true;
        }
    }

    if (siegePos.isSet() && (seat->CanControl() || (seat->m_flags & VEHICLE_SEAT_FLAG_ALLOW_TURNING)))
    {
        vehicleBase->SetFacingTo(vehicleBase->GetAngle(siegePos.x, siegePos.y));
    }

    if (failWithDelay)
    {
        SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
        return false;
    }

    Spell* spell = new Spell(vehicleBase, spellInfo, TRIGGERED_NONE);

    SpellCastTargets targets;
    if ((spellTarget != vehicleBase || siegePos.isSet()) && (spellInfo->Targets & TARGET_FLAG_DEST_LOCATION))
    {
        WorldLocation dest;
        if (spellTarget != vehicleBase)
            dest = WorldLocation(spellTarget->GetMapId(), spellTarget->GetPosition());
        else if (siegePos.isSet())
            dest = WorldLocation(bot->GetMapId(), siegePos.x + frand(-2.0f, 2.0f), siegePos.y + frand(-2.0f, 2.0f),
                                 siegePos.z, 0.0f);
        else
            return false;

        targets.SetDst(dest);
        targets.SetSpeed(30.0f);
        float dist = vehicleBase->GetPosition().GetExactDist(dest);
        // very much an approximation of the real projectile arc
        float elev = dist >= 110.0f ? 1.0f : pow(((dist + 10.0f) / 120.0f), 2.0f);
        targets.SetElevation(elev);
    }

    if (spellInfo->Targets & TARGET_FLAG_SOURCE_LOCATION)
    {
        targets.SetSrc(vehicleBase->GetPositionX(), vehicleBase->GetPositionY(), vehicleBase->GetPositionZ());
    }

    if (target && !(spellInfo->Targets & TARGET_FLAG_DEST_LOCATION))
    {
        targets.SetUnitTarget(spellTarget);
    }

    spell->prepare(&targets);

    if (seat->CanControl() && vehicleBase->isMoving() && spell->GetCastTime())
    {
        vehicleBase->StopMoving();
        SetNextCheckDelay(sPlayerbotAIConfig.GlobalCoolDown);
        spell->cancel();
        // delete spell;
        return false;
    }

    // WaitForSpellCast(spell);

    // aiObjectContext->GetValue<LastSpellCast&>("last spell cast")->Get().Set(spellId, target->GetGUID(), time(0));
    // aiObjectContext->GetValue<botAI::PositionMap&>("position")->Get()["random"].Reset();

    if (HasStrategy("debug spell", BOT_STATE_NON_COMBAT))
    {
        std::ostringstream out;
        out << "Casting Vehicle Spell" << ChatHelper::FormatSpell(spellInfo);
        TellMasterNoFacing(out);
    }

    return true;
}

bool PlayerbotAI::IsInVehicle(bool canControl, bool canCast, bool canAttack, bool canTurn, bool fixed)
{
    Vehicle* vehicle = bot->GetVehicle();
    if (!vehicle)
        return false;

    // get vehicle
    Unit* vehicleBase = vehicle->GetBase();
    if (!vehicleBase || !vehicleBase->IsAlive())
        return false;

    if (!vehicle->GetVehicleInfo())
        return false;

    // get seat
    VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
    if (!seat)
        return false;

    if (!(canControl || canCast || canAttack || canTurn || fixed))
        return true;

    if (canControl)
        return seat->CanControl() && !(vehicle->GetVehicleInfo()->m_flags & VEHICLE_FLAG_FIXED_POSITION);

    if (canCast)
        return (seat->m_flags & VEHICLE_SEAT_FLAG_CAN_CAST) != 0;

    if (canAttack)
        return (seat->m_flags & VEHICLE_SEAT_FLAG_CAN_ATTACK) != 0;

    if (canTurn)
        return (seat->m_flags & VEHICLE_SEAT_FLAG_ALLOW_TURNING) != 0;

    if (fixed)
        return (vehicle->GetVehicleInfo()->m_flags & VEHICLE_FLAG_FIXED_POSITION) != 0;

    return false;
}

void PlayerbotAI::WaitForSpellCast(Spell* spell)
{
    if (!spell)
        return;

    SpellInfo const* spellInfo = spell->GetSpellInfo();
    uint32 castTime = spell->GetCastTime();

    if (spellInfo && spellInfo->IsChanneled())
    {
        int32 duration = spellInfo->GetDuration();
        bot->ApplySpellMod(spellInfo->Id, SPELLMOD_DURATION, duration);
        if (duration > 0)
            castTime += duration;
    }

    SetNextCheckDelay(castTime + sPlayerbotAIConfig.ReactDelay);
}

void PlayerbotAI::RemoveAura(std::string const name)
{
    uint32 spellid = aiObjectContext->GetValue<uint32>("spell id", name)->Get();
    if (spellid && bot->HasAura(spellid))
        bot->RemoveAurasDueToSpell(spellid);
}

void PlayerbotAI::RequestSpellInterrupt()
{
    Spell* currentSpell = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (currentSpell && currentSpell->getState() == SPELL_STATE_PREPARING)
    {
        spellInterruptRequested = true;
        return;
    }

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL))
        spellInterruptRequested = true;
}

bool PlayerbotAI::IsInterruptableSpellCasting(Unit* target, std::string const spell)
{
    if (!IsValidUnit(target))
        return false;

    uint32 spellid = aiObjectContext->GetValue<uint32>("spell id", spell)->Get();
    if (!spellid || !target->IsNonMeleeSpellCast(true))
        return false;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
        return false;

    for (uint8 i = EFFECT_0; i <= EFFECT_2; i++)
    {
        if ((spellInfo->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT) &&
            spellInfo->PreventionType == SPELL_PREVENTION_TYPE_SILENCE)
            return true;

        if (spellInfo->Effects[i].Effect == SPELL_EFFECT_INTERRUPT_CAST &&
            !target->IsImmunedToSpellEffect(spellInfo, i))
            return true;

        if ((spellInfo->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA) &&
            spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_MOD_SILENCE)
            return true;
    }

    return false;
}

bool PlayerbotAI::HasAuraToDispel(Unit* target, uint32 dispelType)
{
    if (!IsValidUnit(target) || !target->IsAlive())
        return false;

    if (!IsValidPlayer(bot))
        return false;

    bool isFriend = bot->IsFriendlyTo(target);

    Unit::VisibleAuraMap const* visibleAuras = target->GetVisibleAuras();
    if (!visibleAuras)
        return false;

    for (Unit::VisibleAuraMap::const_iterator itr = visibleAuras->begin(); itr != visibleAuras->end(); ++itr)
    {
        if (!itr->second)
            continue;

        Aura* aura = itr->second->GetBase();
        if (!aura || aura->IsPassive() || aura->IsRemoved())
            continue;

        if (sPlayerbotAIConfig.DispelAuraDuration && aura->GetDuration() &&
            aura->GetDuration() < (int32)sPlayerbotAIConfig.DispelAuraDuration)
            continue;

        SpellInfo const* spellInfo = aura->GetSpellInfo();
        if (!spellInfo)
            continue;

        bool isPositiveSpell = spellInfo->IsPositive();
        if (isPositiveSpell && isFriend)
            continue;

        if (!isPositiveSpell && !isFriend)
            continue;

        if (canDispel(spellInfo, dispelType))
            return true;
    }

    return false;
}

#ifndef WIN32
inline int strcmpi(char const* s1, char const* s2)
{
    for (; *s1 && *s2 && (toupper(*s1) == toupper(*s2)); ++s1, ++s2)
    {
    }
    return *s1 - *s2;
}
#endif

bool PlayerbotAI::canDispel(SpellInfo const* spellInfo, uint32 dispelType)
{
    if (spellInfo->Dispel != dispelType)
        return false;

    if (!spellInfo->SpellName[0])
    {
        return true;
    }

    for (std::string& wl : dispel_whitelist)
    {
        if (strcmpi((char const*)spellInfo->SpellName[0], wl.c_str()) == 0)
        {
            return false;
        }
    }

    return !spellInfo->SpellName[0] || (strcmpi((char const*)spellInfo->SpellName[0], "demon skin") &&
                                        strcmpi((char const*)spellInfo->SpellName[0], "mage armor") &&
                                        strcmpi((char const*)spellInfo->SpellName[0], "frost armor") &&
                                        strcmpi((char const*)spellInfo->SpellName[0], "wavering will") &&
                                        strcmpi((char const*)spellInfo->SpellName[0], "chilled") &&
                                        strcmpi((char const*)spellInfo->SpellName[0], "ice armor"));
}

bool IsRealPlayer(Player* player)
{
    // No PlayerbotAI attached means this is not a bot of any kind, including SelfBots. This is an actual person
    // controlling their character manually through the client.
    // "player" check needed, otherwise GET_PLAYERBOT_AI(nullptr) reads as a "real player".
    return player && !GET_PLAYERBOT_AI(player);
}

bool IsPersonPlayer(Player* player)
{
    // A client's player, or the headless test player (no PlayerbotAI); never a bot
    WorldSession const* session = player ? player->GetSession() : nullptr;
    PlayerbotAI* ai = session ? GET_PLAYERBOT_AI(player) : nullptr;
    return session && !(ai && ai->IsBotAI());
}

bool IsSelfBot(Player* player)
{
    // SelfBot: "player" has PlayerbotAI attached, and it has a master who is itself (player).
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    return botAI && botAI->GetMaster() == player;
}

// Same source as GetTeamId(true); TeamIdForRace() logs an error for non-playable races.
bool IsAlliance(uint8 race)
{
    if (!race || race > 32 || !(sRaceMgr->GetPlayableRaceMask() & (1u << (race - 1))))
        return false;

    return Player::TeamIdForRace(race) == TEAM_ALLIANCE;
}

Player* PlayerbotAI::FindNewMaster()
{
    // Ideally we want to have the leader as master.
    Group* group = bot->GetGroup();
    // Only allow real players as masters unless in battleground.
    if (!group)
        return nullptr;

    Player* groupLeader = GetGroupLeader();
    PlayerbotAI* leaderBotAI = GET_PLAYERBOT_AI(groupLeader);
    if (!leaderBotAI || IsSelfBot(groupLeader))
        return groupLeader;

    // Find the real player in group
    for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
    {
        Player* member = gref->GetSource();
        if (!member || member == bot || !member->IsInWorld() || !member->IsInSameRaidWith(bot))
            continue;

        PlayerbotAI* memberBotAI = GET_PLAYERBOT_AI(member);
        if ((!memberBotAI || IsSelfBot(member)) && !bot->InBattleground())
            return member;

        if (bot->InBattleground() && bot->GetBattleground() &&
            bot->GetBattleground()->GetBgTypeID(true) == BATTLEGROUND_AV && !GET_PLAYERBOT_AI(member) &&
            member->InBattleground() && bot->GetMapId() == member->GetMapId())
        {
            // Skip if same BG but same subgroup or lower level
            if (!group->SameSubGroup(bot, member) || member->GetLevel() < bot->GetLevel())
                continue;

            // Follow real player only if higher honor points
            uint32 honorpts = member->GetHonorPoints();
            if (bot->GetHonorPoints() && honorpts < bot->GetHonorPoints())
                continue;

            return member;
        }
    }
    return nullptr;
}

// An altbot is a bot whose master is client-based (a regular player or a SelfBot), and is not a randombot, and is not a SelfBot.
// For the purpose of this bool, all addclassbots return true for IsAltBot, but not all altbots return true for IsAddClassBot, since
// IsAddClassBot requires the bot to come from a type 2 account in playerbots_account_type.
bool PlayerbotAI::IsAltBot() { return HasGameClientMaster() && !sRandomPlayerbotMgr.IsRandomBot(bot) && !IsSelfBot(bot); }

// True when the bot's master is driven by a player with a game client: a regular player (no bot AI) or a SelfBot player.
bool PlayerbotAI::HasGameClientMaster() { return IsRealPlayer(master) || IsSelfBot(master); }

bool PlayerbotAI::IsSkillExempt() { return sPlayerbotAIConfig.Skill.ExemptRealMasterBots && HasGameClientMaster(); }

Player* PlayerbotAI::GetGroupLeader()
{
    if (!bot->InBattleground())
        if (Group* group = bot->GetGroup())
            if (Player* player = ObjectAccessor::FindPlayer(group->GetLeaderGUID()))
                return player;

    return master;
}

uint32 PlayerbotAI::GetFixedBotNumber(uint32 maxNum)
{
    // Length of one grouper/guilder type time slot; the retired DurationSeconds key default
    constexpr uint32 GroupTypeSlotSeconds = 30;

    if (maxNum == 0)
        return 0;

    // Deterministic pseudo-random hash based on the bot GUID evenly distributed across active slots
    uint32 id = bot->GetGUID().GetCounter();
    uint32 h = id;
    h ^= h >> 16;
    h *= 0x7feb352d;
    h ^= h >> 15;
    h *= 0x846ca68b;
    h ^= h >> 16;

    // Current time slot
    uint32 timeSlot = (getMSTime() / 1000) / GroupTypeSlotSeconds;

    // Mix timeSlot into the hash to reshuffle every rotation window
    uint32 mixed = h ^ (timeSlot * 0x9e3779b9);  // with multiplicative constant

    return mixed % maxNum;
}

/*
enum GrouperType
{
    SOLO = 0,
    MEMBER = 1,
    LEADER_2 = 2,
    LEADER_3 = 3,
    LEADER_4 = 4,
    LEADER_5 = 5
};
*/

GrouperType PlayerbotAI::GetGrouperType()
{
    uint32 grouperNumber = GetFixedBotNumber(100);

    if (grouperNumber < 20 && !HasGameClientMaster())
        return GrouperType::SOLO;

    if (grouperNumber < 80)
        return GrouperType::MEMBER;

    if (grouperNumber < 85)
        return GrouperType::LEADER_2;

    if (grouperNumber < 90)
        return GrouperType::LEADER_3;

    if (grouperNumber < 95)
        return GrouperType::LEADER_4;

    return GrouperType::LEADER_5;
}

GuilderType PlayerbotAI::GetGuilderType()
{
    uint32 grouperNumber = GetFixedBotNumber(100);

    if (grouperNumber < 20 && !HasGameClientMaster())
        return GuilderType::SOLO;

    if (grouperNumber < 30)
        return GuilderType::TINY;

    if (grouperNumber < 40)
        return GuilderType::SMALL;

    if (grouperNumber < 60)
        return GuilderType::MEDIUM;

    if (grouperNumber < 80)
        return GuilderType::LARGE;

    return GuilderType::VERY_LARGE;
}

bool PlayerbotAI::HasPlayerNearby(WorldPosition* pos, float range)
{
    float sqRange = range * range;
    for (auto& player : sRandomPlayerbotMgr.GetPlayers())
    {
        if (!player->IsGameMaster() || player->isGMVisible())
        {
            if (player->GetMapId() != bot->GetMapId())
                continue;

            if (pos->sqDistance(WorldPosition(player)) < sqRange)
                return true;

            WorldObject* viewObj = player->GetViewpoint();
            if (viewObj && viewObj != player)
            {
                if (pos->sqDistance(WorldPosition(viewObj)) < sqRange)
                    return true;
            }
        }
    }

    return false;
}

bool PlayerbotAI::HasPlayerNearby(float range)
{
    WorldPosition botPos(bot);
    return HasPlayerNearby(&botPos, range);
};

bool PlayerbotAI::AllowActive(ActivityType activityType)
{
    // bot is in an invalid state, not safe to process
    if (!bot || !bot->GetSession() || !bot->IsInWorld() || bot->IsBeingTeleported() ||
        bot->GetSession()->IsLoggingOut() || bot->IsDuringRemoveFromWorld())
        return false;

    // always allow packet handling (e.g. group invites, trade, loot, friend requests etc)
    if (activityType == PACKET_ACTIVITY)
        return true;

    // Every bot is always active (DP.11)
    return true;
}

bool PlayerbotAI::AllowActivity(ActivityType activityType, [[maybe_unused]] bool checkNow)
{
    return AllowActive(activityType);
}

void PlayerbotAI::RefreshLfgState()
{
    PLAYERBOT_CHECK_WORLD_THREAD("PlayerbotAI LFG state refresh");

    // Out of the world (login, map change, logout) the bot keeps its last state
    if (!bot || !bot->IsInWorld())
        return;

    lfgBotState = sLFGMgr->GetState(bot->GetGUID());

    Group* group = bot->GetGroup();
    lfgGroupState = group ? sLFGMgr->GetState(group->GetGUID()) : lfg::LFG_STATE_NONE;
}

bool PlayerbotAI::IsOpposing(Player* player) { return IsOpposing(player->getRace(), bot->getRace()); }

bool PlayerbotAI::IsOpposing(uint8 race1, uint8 race2)
{
    return (IsAlliance(race1) && !IsAlliance(race2)) || (!IsAlliance(race1) && IsAlliance(race2));
}

void PlayerbotAI::RemoveShapeshift()
{
    RemoveAura("bear form");
    RemoveAura("dire bear form");
    RemoveAura("moonkin form");
    RemoveAura("travel form");
    RemoveAura("cat form");
    RemoveAura("flight form");
    bot->RemoveAura(33943);  // The latter added for now as RemoveAura("flight form") currently does not work.
    RemoveAura("swift flight form");
    RemoveAura("aquatic form");
    RemoveAura("ghost wolf");
    // RemoveAura("tree of life");
}

// Mirrors Blizzard’s GetAverageItemLevel rules :
// https://wowpedia.fandom.com/wiki/API_GetAverageItemLevel
uint32 PlayerbotAI::GetEquipGearScore(Player* player)
{
    constexpr uint8 TOTAL_SLOTS = 17;  // every slot except Body & Tabard
    uint32 sumLevel = 0;

    /* ---------- 0.  Detect “ignore off-hand” situations --------- */
    Item* main = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    Item* off = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);

    bool ignoreOffhand = false;  // true → divisor = 16
    if (main)
    {
        bool twoHand = (main->GetTemplate()->InventoryType == INVTYPE_2HWEAPON);
        if (twoHand && !player->HasAura(SPELL_TITAN_GRIP))
            ignoreOffhand = true;  // classic 2-hander
    }
    else if (!off)  // both hands empty
        ignoreOffhand = true;

    /* ---------- 1.  Sum up item-levels -------------------------- */
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (slot == EQUIPMENT_SLOT_BODY || slot == EQUIPMENT_SLOT_TABARD)
            continue;  // Blizzard never counts these

        if (ignoreOffhand && slot == EQUIPMENT_SLOT_OFFHAND)
            continue;  // skip off-hand in 2-H case

        if (Item* it = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            sumLevel += it->GetTemplate()->ItemLevel;  // missing items add 0
    }

    /* ---------- 2.  Divide by 17 or 16 -------------------------- */
    const uint8 divisor = ignoreOffhand ? TOTAL_SLOTS - 1 : TOTAL_SLOTS;  // 16 or 17
    return sumLevel / divisor;
}

// NOTE : function rewritten as flags "withBags" and "withBank" not used, and _fillGearScoreData sometimes attribute
// one-hand/2H Weapon in wrong slots
/*uint32 PlayerbotAI::GetEquipGearScore(Player* player)
{
    // This function aims to calculate the equipped gear score

    uint32 sum = 0;
    uint8 count = EQUIPMENT_SLOT_END - 2;  // ignore body and tabard slots
    uint8 mh_type = 0;

    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        Item* item =player->GetItemByPos(INVENTORY_SLOT_BAG_0, i);
        if (item && i != EQUIPMENT_SLOT_BODY && i != EQUIPMENT_SLOT_TABARD)
        {
            ItemTemplate const* proto = item->GetTemplate();
            sum += proto->ItemLevel;

            // If character is not warfury and have 2 hand weapon equipped, main hand will be counted twice
            if (i == SLOT_MAIN_HAND)
                mh_type = item->GetTemplate()->InventoryType;
            if (!player->HasAura(SPELL_TITAN_GRIP) && mh_type == INVTYPE_2HWEAPON && i == SLOT_MAIN_HAND)
                sum += item->GetTemplate()->ItemLevel;
        }
    }

    uint32 gs = uint32(sum / count);
    return gs;
}*/

/*uint32 PlayerbotAI::GetEquipGearScore(Player* player, bool withBags, bool withBank)
{
    std::vector<uint32> gearScore(EQUIPMENT_SLOT_END);
    uint32 twoHandScore = 0;

    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            _fillGearScoreData(player, item, &gearScore, twoHandScore);
    }

    if (withBags)
    {
        // check inventory
        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                _fillGearScoreData(player, item, &gearScore, twoHandScore);
        }

        // check bags
        for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        {
            if (Bag* pBag = (Bag*)player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
                {
                    if (Item* item2 = pBag->GetItemByPos(j))
                        _fillGearScoreData(player, item2, &gearScore, twoHandScore);
                }
            }
        }
    }

    if (withBank)
    {
        for (uint8 i = BANK_SLOT_ITEM_START; i < BANK_SLOT_ITEM_END; ++i)
        {
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                _fillGearScoreData(player, item, &gearScore, twoHandScore);
        }

        for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; ++i)
        {
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                if (item->IsBag())
                {
                    Bag* bag = (Bag*)item;
                    for (uint8 j = 0; j < bag->GetBagSize(); ++j)
                    {
                        if (Item* item2 = bag->GetItemByPos(j))
                            _fillGearScoreData(player, item2, &gearScore, twoHandScore);
                    }
                }
            }
        }
    }

    uint8 count = EQUIPMENT_SLOT_END - 2;  // ignore body and tabard slots
    uint32 sum = 0;

    // check if 2h hand is higher level than main hand + off hand
    if (gearScore[EQUIPMENT_SLOT_MAINHAND] + gearScore[EQUIPMENT_SLOT_OFFHAND] < twoHandScore * 2)
    {
        gearScore[EQUIPMENT_SLOT_OFFHAND] = 0;  // off hand is ignored in calculations if 2h weapon has higher score
        --count;
        gearScore[EQUIPMENT_SLOT_MAINHAND] = twoHandScore;
    }

    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        sum += gearScore[i];
    }

    if (count)
    {
        uint32 res = uint32(sum / count);
        return res;
    }

    return 0;
}*/
uint32 PlayerbotAI::GetMixedGearScore(Player* player, bool withBags, bool withBank, uint32 topN)
{
    std::vector<uint32> gearScore(EQUIPMENT_SLOT_END);
    uint32 twoHandScore = 0;

    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            _fillGearScoreData(player, item, &gearScore, twoHandScore, true);
    }

    if (withBags)
    {
        // check inventory
        for (uint8 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        {
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                _fillGearScoreData(player, item, &gearScore, twoHandScore, true);
        }

        // check bags
        for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        {
            if (Bag* pBag = (Bag*)player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
                {
                    if (Item* item2 = pBag->GetItemByPos(j))
                        _fillGearScoreData(player, item2, &gearScore, twoHandScore, true);
                }
            }
        }
    }

    if (withBank)
    {
        for (uint8 i = BANK_SLOT_ITEM_START; i < BANK_SLOT_ITEM_END; ++i)
        {
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                _fillGearScoreData(player, item, &gearScore, twoHandScore, true);
        }

        for (uint8 i = BANK_SLOT_BAG_START; i < BANK_SLOT_BAG_END; ++i)
        {
            if (Item* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
            {
                if (item->IsBag())
                {
                    Bag* bag = (Bag*)item;
                    for (uint8 j = 0; j < bag->GetBagSize(); ++j)
                    {
                        if (Item* item2 = bag->GetItemByPos(j))
                            _fillGearScoreData(player, item2, &gearScore, twoHandScore, true);
                    }
                }
            }
        }
    }
    if (!topN)
    {
        uint8 count = EQUIPMENT_SLOT_END - 2;  // ignore body and tabard slots
        uint32 sum = 0;

        // check if 2h hand is higher level than main hand + off hand
        if (gearScore[EQUIPMENT_SLOT_MAINHAND] + gearScore[EQUIPMENT_SLOT_OFFHAND] < twoHandScore * 2)
        {
            gearScore[EQUIPMENT_SLOT_OFFHAND] = 0;  // off hand is ignored in calculations if 2h weapon has higher score
            --count;
            gearScore[EQUIPMENT_SLOT_MAINHAND] = twoHandScore;
        }

        for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
        {
            sum += gearScore[i];
        }

        if (count)
        {
            uint32 res = uint32(sum / count);
            return res;
        }

        return 0;
    }
    // topN != 0
    if (gearScore[EQUIPMENT_SLOT_MAINHAND] + gearScore[EQUIPMENT_SLOT_OFFHAND] < twoHandScore * 2)
    {
        gearScore[EQUIPMENT_SLOT_OFFHAND] = twoHandScore;
        gearScore[EQUIPMENT_SLOT_MAINHAND] = twoHandScore;
    }
    std::vector<uint32> topGearScore;
    for (uint8 i = EQUIPMENT_SLOT_START; i < EQUIPMENT_SLOT_END; ++i)
    {
        topGearScore.push_back(gearScore[i]);
    }
    std::sort(topGearScore.begin(), topGearScore.end(), [&](const uint32 lhs, const uint32 rhs) { return lhs > rhs; });
    uint32 sum = 0;
    for (uint32 i = 0; i < std::min((uint32)topGearScore.size(), topN); i++)
    {
        sum += topGearScore[i];
    }
    return sum / topN;
}

void PlayerbotAI::_fillGearScoreData(Player* player, Item* item, std::vector<uint32>* gearScore, uint32& twoHandScore,
                                     bool mixed)
{
    if (!item)
        return;

    ItemTemplate const* proto = item->GetTemplate();
    if (player->CanUseItem(proto) != EQUIP_ERR_OK)
        return;

    uint8 type = proto->InventoryType;
    uint32 level = mixed ? proto->ItemLevel * PlayerbotAI::GetItemScoreMultiplier(ItemQualities(proto->Quality))
                         : proto->ItemLevel;

    switch (type)
    {
        case INVTYPE_2HWEAPON:
            twoHandScore = std::max(twoHandScore, level);
            break;
        case INVTYPE_WEAPON:
        case INVTYPE_WEAPONMAINHAND:
            (*gearScore)[SLOT_MAIN_HAND] = std::max((*gearScore)[SLOT_MAIN_HAND], level);
            break;
        case INVTYPE_SHIELD:
        case INVTYPE_WEAPONOFFHAND:
            (*gearScore)[EQUIPMENT_SLOT_OFFHAND] = std::max((*gearScore)[EQUIPMENT_SLOT_OFFHAND], level);
            break;
        case INVTYPE_THROWN:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_RANGED:
        case INVTYPE_QUIVER:
        case INVTYPE_RELIC:
            (*gearScore)[EQUIPMENT_SLOT_RANGED] = std::max((*gearScore)[EQUIPMENT_SLOT_RANGED], level);
            break;
        case INVTYPE_HEAD:
            (*gearScore)[EQUIPMENT_SLOT_HEAD] = std::max((*gearScore)[EQUIPMENT_SLOT_HEAD], level);
            break;
        case INVTYPE_NECK:
            (*gearScore)[EQUIPMENT_SLOT_NECK] = std::max((*gearScore)[EQUIPMENT_SLOT_NECK], level);
            break;
        case INVTYPE_SHOULDERS:
            (*gearScore)[EQUIPMENT_SLOT_SHOULDERS] = std::max((*gearScore)[EQUIPMENT_SLOT_SHOULDERS], level);
            break;
        case INVTYPE_BODY:  // Shouldn't be considered when calculating average ilevel
            (*gearScore)[EQUIPMENT_SLOT_BODY] = std::max((*gearScore)[EQUIPMENT_SLOT_BODY], level);
            break;
        case INVTYPE_CHEST:
            (*gearScore)[EQUIPMENT_SLOT_CHEST] = std::max((*gearScore)[EQUIPMENT_SLOT_CHEST], level);
            break;
        case INVTYPE_WAIST:
            (*gearScore)[EQUIPMENT_SLOT_WAIST] = std::max((*gearScore)[EQUIPMENT_SLOT_WAIST], level);
            break;
        case INVTYPE_LEGS:
            (*gearScore)[EQUIPMENT_SLOT_LEGS] = std::max((*gearScore)[EQUIPMENT_SLOT_LEGS], level);
            break;
        case INVTYPE_FEET:
            (*gearScore)[EQUIPMENT_SLOT_FEET] = std::max((*gearScore)[EQUIPMENT_SLOT_FEET], level);
            break;
        case INVTYPE_WRISTS:
            (*gearScore)[EQUIPMENT_SLOT_WRISTS] = std::max((*gearScore)[EQUIPMENT_SLOT_WRISTS], level);
            break;
        case INVTYPE_HANDS:
            (*gearScore)[EQUIPMENT_SLOT_HANDS] = std::max((*gearScore)[EQUIPMENT_SLOT_HANDS], level);
            break;
        // equipped gear score check uses both rings and trinkets for calculation, assume that for bags/banks it is the
        // same with keeping second highest score at second slot
        case INVTYPE_FINGER:
        {
            if ((*gearScore)[EQUIPMENT_SLOT_FINGER1] < level)
            {
                (*gearScore)[EQUIPMENT_SLOT_FINGER2] = (*gearScore)[EQUIPMENT_SLOT_FINGER1];
                (*gearScore)[EQUIPMENT_SLOT_FINGER1] = level;
            }
            else if ((*gearScore)[EQUIPMENT_SLOT_FINGER2] < level)
                (*gearScore)[EQUIPMENT_SLOT_FINGER2] = level;
            break;
        }
        case INVTYPE_TRINKET:
        {
            if ((*gearScore)[EQUIPMENT_SLOT_TRINKET1] < level)
            {
                (*gearScore)[EQUIPMENT_SLOT_TRINKET2] = (*gearScore)[EQUIPMENT_SLOT_TRINKET1];
                (*gearScore)[EQUIPMENT_SLOT_TRINKET1] = level;
            }
            else if ((*gearScore)[EQUIPMENT_SLOT_TRINKET2] < level)
                (*gearScore)[EQUIPMENT_SLOT_TRINKET2] = level;
            break;
        }
        case INVTYPE_CLOAK:
            (*gearScore)[EQUIPMENT_SLOT_BACK] = std::max((*gearScore)[EQUIPMENT_SLOT_BACK], level);
            break;
        default:
            break;
    }
}

std::string const PlayerbotAI::HandleRemoteCommand(std::string const command)
{
    if (command == "state")
    {
        switch (currentState)
        {
            case BOT_STATE_COMBAT:
                return "combat";
            case BOT_STATE_DEAD:
                return "dead";
            case BOT_STATE_NON_COMBAT:
                return "non-combat";
            default:
                return "unknown";
        }
    }
    else if (command == "position")
    {
        std::ostringstream out;
        out << bot->GetPositionX() << " " << bot->GetPositionY() << " " << bot->GetPositionZ() << " " << bot->GetMapId()
            << " " << bot->GetOrientation();

        if (AreaTableEntry const* zoneEntry = sAreaTableStore.LookupEntry(bot->GetZoneId()))
            out << " |" << zoneEntry->area_name[0] << "|";

        return out.str();
    }
    else if (command == "tpos")
    {
        Unit* target = *GetAiObjectContext()->GetValue<Unit*>("current target");
        if (!target)
        {
            return "";
        }

        std::ostringstream out;
        out << target->GetPositionX() << " " << target->GetPositionY() << " " << target->GetPositionZ() << " "
            << target->GetMapId() << " " << target->GetOrientation();
        return out.str();
    }
    else if (command == "movement")
    {
        LastMovement& data = *GetAiObjectContext()->GetValue<LastMovement&>("last movement");
        std::ostringstream out;
        out << data.lastMoveShort.GetPositionX() << " " << data.lastMoveShort.GetPositionY() << " "
            << data.lastMoveShort.GetPositionZ() << " " << data.lastMoveShort.GetMapId() << " "
            << data.lastMoveShort.GetOrientation();
        return out.str();
    }
    else if (command.rfind("walkstate", 0) == 0)
    {
        LastMovement& last = *GetAiObjectContext()->GetValue<LastMovement&>("last movement");
        return WalkStateText(bot, *botTravel, last, currentEngine ? currentEngine->GetLastAction() : std::string(),
                             command.substr(9));
    }
    else if (command == "target")
    {
        Unit* target = *GetAiObjectContext()->GetValue<Unit*>("current target");
        if (!target)
        {
            return "";
        }

        return target->GetName();
    }
    else if (command == "hp")
    {
        uint32 pct = static_cast<uint32>(bot->GetHealthPct());
        std::ostringstream out;
        out << pct << "%";

        Unit* target = *GetAiObjectContext()->GetValue<Unit*>("current target");
        if (!target)
        {
            return out.str();
        }

        pct = static_cast<uint32>(target->GetHealthPct());
        out << " / " << pct << "%";
        return out.str();
    }
    else if (command == "strategy")
    {
        return currentEngine->ListStrategies();
    }
    else if (command == "action")
    {
        return currentEngine->GetLastAction();
    }
    else if (command == "values")
    {
        return GetAiObjectContext()->FormatValues();
    }
    else if (command == "constraints")
        return "constraints " + TestConstraints::Format(testConstraints);
    else if (command == "hold")
        return "hold " + TestConstraints::Format(testConstraints & TestConstraints::HOLD);
    else if (command == "travel")
    {
        std::ostringstream out;

        TravelTarget* target = GetAiObjectContext()->GetValue<TravelTarget*>("travel target")->Get();
        if (target->getDestination())
        {
            out << "Destination = " << target->getDestination()->getName();

            out << ": " << target->getDestination()->getTitle();

            out << " v: " << target->getDestination()->getVisitors();

            if (!(*target->getPosition() == WorldPosition()))
            {
                out << "(" << target->getPosition()->getAreaName() << ")";
                out << " distance: " << target->getPosition()->distance(bot) << "y";
                out << " v: " << target->getPosition()->getVisitors();
            }
        }

        out << " Status = ";

        if (target->getStatus() == TRAVEL_STATUS_NONE)
            out << " none";
        else if (target->getStatus() == TRAVEL_STATUS_PREPARE)
            out << " prepare";
        else if (target->getStatus() == TRAVEL_STATUS_TRAVEL)
            out << " travel";
        else if (target->getStatus() == TRAVEL_STATUS_WORK)
            out << " work";
        else if (target->getStatus() == TRAVEL_STATUS_COOLDOWN)
            out << " cooldown";
        else if (target->getStatus() == TRAVEL_STATUS_EXPIRED)
            out << " expired";

        if (target->getStatus() != TRAVEL_STATUS_EXPIRED)
            out << " Expire in " << (target->getTimeLeft() / 1000) << "s";

        out << " Retry " << target->getRetryCount(true) << "/" << target->getRetryCount(false);

        return out.str();
    }
    else if (command == "budget")
    {
        std::ostringstream out;

        AiObjectContext* context = GetAiObjectContext();

        out << "Current money: " << ChatHelper::formatMoney(bot->GetMoney()) << " free to use:"
            << ChatHelper::formatMoney(AI_VALUE2(uint32, "free money for", (uint32)NeedMoneyFor::anything)) << "\n";
        out << "Purpose | Available / Needed \n";

        for (uint32 i = 1; i < (uint32)NeedMoneyFor::anything; i++)
        {
            NeedMoneyFor needMoneyFor = NeedMoneyFor(i);

            switch (needMoneyFor)
            {
                case NeedMoneyFor::none:
                    out << "nothing";
                    break;
                case NeedMoneyFor::repair:
                    out << "repair";
                    break;
                case NeedMoneyFor::ammo:
                    out << "ammo";
                    break;
                case NeedMoneyFor::spells:
                    out << "spells";
                    break;
                case NeedMoneyFor::travel:
                    out << "travel";
                    break;
                case NeedMoneyFor::consumables:
                    out << "consumables";
                    break;
                case NeedMoneyFor::gear:
                    out << "gear";
                    break;
                case NeedMoneyFor::guild:
                    out << "guild";
                    break;
                default:
                    break;
            }

            out << " | " << ChatHelper::formatMoney(AI_VALUE2(uint32, "free money for", i)) << " / "
                << ChatHelper::formatMoney(AI_VALUE2(uint32, "money needed for", i)) << "\n";
        }

        return out.str();
    }

    std::ostringstream out;
    out << "invalid command: " << command;
    return out.str();
}

bool PlayerbotAI::HasSkill(SkillType skill) { return bot->HasSkill(skill) && bot->GetSkillValue(skill) > 0; }

float PlayerbotAI::GetRange(std::string const type)
{
    float val = 0;
    if (aiObjectContext)
        val = aiObjectContext->GetValue<float>("range", type)->Get();

    if (abs(val) >= 0.1f)
        return val;

    if (type == "spell")
        return sPlayerbotAIConfig.SpellDistance;

    if (type == "shoot")
        return sPlayerbotAIConfig.ShootDistance;

    if (type == "flee")
        return sPlayerbotAIConfig.FleeDistance;

    if (type == "heal")
        return sPlayerbotAIConfig.HealDistance;

    if (type == "melee")
        return sPlayerbotAIConfig.MeleeDistance;

    return 0;
}

void PlayerbotAI::Ping(float x, float y)
{
    WorldPacket data(MSG_MINIMAP_PING, (8 + 4 + 4));
    data << bot->GetGUID();
    data << x;
    data << y;

    if (bot->GetGroup())
    {
        bot->GetGroup()->BroadcastPacket(&data, true, -1, bot->GetGUID());
    }
    else
    {
        bot->GetSession()->SendPacket(&data);
    }
}

// Helper function to iterate through items in the inventory and bags
Item* PlayerbotAI::FindItemInInventory(std::function<bool(ItemTemplate const*)> checkItem) const
{
    // List out items in the main backpack
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
    {
        if (Item* const pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
        {
            ItemTemplate const* pItemProto = pItem->GetTemplate();
            if (pItemProto && bot->CanUseItem(pItemProto) == EQUIP_ERR_OK && checkItem(pItemProto))
                return pItem;
        }
    }

    // List out items in other removable backpacks
    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        if (Bag const* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag))
        {
            for (uint8 slot = 0; slot < pBag->GetBagSize(); ++slot)
            {
                if (Item* const pItem = bot->GetItemByPos(bag, slot))
                {
                    ItemTemplate const* pItemProto = pItem->GetTemplate();
                    if (pItemProto && bot->CanUseItem(pItemProto) == EQUIP_ERR_OK && checkItem(pItemProto))
                        return pItem;
                }
            }
        }
    }

    return nullptr;
}

// Find Poison
Item* PlayerbotAI::FindPoison() const
{
    return FindItemInInventory([](ItemTemplate const* pItemProto) -> bool
                               { return pItemProto->Class == ITEM_CLASS_CONSUMABLE && pItemProto->SubClass == 6; });
}

// Find Ammo
Item* PlayerbotAI::FindAmmo() const
{
    // Get equipped ranged weapon
    if (Item* rangedWeapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
    {
        uint32 weaponSubClass = rangedWeapon->GetTemplate()->SubClass;
        uint32 requiredAmmoType = 0;

        // Determine the correct ammo type based on the weapon
        switch (weaponSubClass)
        {
            case ITEM_SUBCLASS_WEAPON_GUN:
                requiredAmmoType = ITEM_SUBCLASS_BULLET;
                break;
            case ITEM_SUBCLASS_WEAPON_BOW:
            case ITEM_SUBCLASS_WEAPON_CROSSBOW:
                requiredAmmoType = ITEM_SUBCLASS_ARROW;
                break;
            default:
                return nullptr;  // Not a ranged weapon that requires ammo
        }

        // Search inventory for the correct ammo type
        return FindItemInInventory(
            [requiredAmmoType](ItemTemplate const* pItemProto) -> bool
            { return pItemProto->Class == ITEM_CLASS_PROJECTILE && pItemProto->SubClass == requiredAmmoType; });
    }

    return nullptr;  // No ranged weapon equipped
}

// Find Consumable
Item* PlayerbotAI::FindConsumable(uint32 itemId) const
{
    return FindItemInInventory(
        [itemId](ItemTemplate const* pItemProto) -> bool
        {
            return (pItemProto->Class == ITEM_CLASS_CONSUMABLE || pItemProto->Class == ITEM_CLASS_TRADE_GOODS) &&
                   pItemProto->ItemId == itemId;
        });
}

// Find Bandage
Item* PlayerbotAI::FindBandage() const
{
    return FindItemInInventory(
        [](ItemTemplate const* pItemProto) -> bool
        { return pItemProto->Class == ITEM_CLASS_CONSUMABLE && pItemProto->SubClass == ITEM_SUBCLASS_BANDAGE; });
}

Item* PlayerbotAI::FindOpenableItem() const
{
    return FindItemInInventory(
        [this](ItemTemplate const* itemTemplate) -> bool
        {
            return itemTemplate->HasFlag(ITEM_FLAG_HAS_LOOT) &&
                   (itemTemplate->LockID == 0 || !this->bot->GetItemByEntry(itemTemplate->ItemId)->IsLocked());
        });
}

Item* PlayerbotAI::FindLockedItem() const
{
    return FindItemInInventory(
        [this](ItemTemplate const* itemTemplate) -> bool
        {
            if (!this->bot->HasSkill(SKILL_LOCKPICKING))  // Ensure bot has Lockpicking skill
                return false;

            if (itemTemplate->LockID == 0)  // Ensure the item is actually locked
                return false;

            Item* item = this->bot->GetItemByEntry(itemTemplate->ItemId);
            if (!item || !item->IsLocked())  // Ensure item instance is locked
                return false;

            // Check if bot has enough Lockpicking skill
            LockEntry const* lockInfo = sLockStore.LookupEntry(itemTemplate->LockID);
            if (!lockInfo)
                return false;

            for (uint8 j = 0; j < 8; ++j)
            {
                if (lockInfo->Type[j] == LOCK_KEY_SKILL)
                {
                    uint32 skillId = SkillByLockType(LockType(lockInfo->Index[j]));
                    if (skillId == SKILL_LOCKPICKING)
                    {
                        uint32 requiredSkill = lockInfo->Skill[j];
                        uint32 botSkill = this->bot->GetSkillValue(SKILL_LOCKPICKING);
                        return botSkill >= requiredSkill;
                    }
                }
            }

            return false;
        });
}

Item* PlayerbotAI::FindStoneFor(Item* weapon)
{
    if (!weapon || !weapon->IsEquipped())
        return nullptr;

    std::array<std::uint32_t, 2> const picks = ItemUse::CoatingPicksOf(this);
    std::uint32_t const entry = picks[weapon->GetSlot() == EQUIPMENT_SLOT_OFFHAND ? 1 : 0];
    return entry ? bot->GetItemByEntry(entry) : nullptr;
}

Item* PlayerbotAI::FindOilFor(Item* weapon) { return FindStoneFor(weapon); }

void PlayerbotAI::ImbueItem(Item* item, Unit* target)
{
    if (!item || (target && !IsValidUnit(target)) || !ItemUse::Allowed(bot, ItemUse::Caller::Script))
        return;

    ItemUse::Use(bot, target ? ItemUse::OnUnit(item, target, ItemUse::Caller::Script)
                             : ItemUse::OnSelf(item, ItemUse::Caller::Script));
}

std::vector<Item*> PlayerbotAI::GetInventoryAndEquippedItems()
{
    std::vector<Item*> items;

    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (Bag* pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
            {
                if (Item* pItem = pBag->GetItemByPos(j))
                {
                    items.push_back(pItem);
                }
            }
        }
    }

    for (int i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            items.push_back(pItem);
        }
    }

    for (int i = KEYRING_SLOT_START; i < KEYRING_SLOT_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            items.push_back(pItem);
        }
    }

    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; slot++)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
        {
            items.push_back(pItem);
        }
    }

    return items;
}

std::vector<Item*> PlayerbotAI::GetInventoryItems()
{
    std::vector<Item*> items;

    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (Bag* pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
            {
                if (Item* pItem = pBag->GetItemByPos(j))
                {
                    items.push_back(pItem);
                }
            }
        }
    }

    for (int i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            items.push_back(pItem);
        }
    }

    for (int i = KEYRING_SLOT_START; i < KEYRING_SLOT_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            items.push_back(pItem);
        }
    }

    return items;
}

uint32 PlayerbotAI::GetInventoryItemsCountWithId(uint32 itemId)
{
    uint32 count = 0;

    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (Bag* pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
            {
                if (Item* pItem = pBag->GetItemByPos(j))
                {
                    if (pItem->GetTemplate()->ItemId == itemId)
                    {
                        count += pItem->GetCount();
                    }
                }
            }
        }
    }

    for (int i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (pItem->GetTemplate()->ItemId == itemId)
            {
                count += pItem->GetCount();
            }
        }
    }

    for (int i = KEYRING_SLOT_START; i < KEYRING_SLOT_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (pItem->GetTemplate()->ItemId == itemId)
            {
                count += pItem->GetCount();
            }
        }
    }

    return count;
}

void PlayerbotAI::ConsolidateItems()
{
    if (!bot || !bot->IsAlive())
        return;

    // Only entries with two or more stacks in the bags can be consolidated.
    std::map<uint32, uint32> entryCounts;
    for (Item* item : GetInventoryItems())
        if (item && item->GetCount() > 0)
            ++entryCounts[item->GetEntry()];

    for (auto const& [entry, stackCount] : entryCounts)
    {
        if (stackCount < 2)
            continue;

        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        if (!proto || proto->GetMaxStackSize() <= 1)
            continue;

        // Merge into the fullest partial stack through the core's drag-to-stack path, one move
        // per pass. Each successful move removes one partial stack (a target fills or a source
        // empties), so the initial stack count bounds the passes.
        for (uint32 pass = 0; pass < stackCount; ++pass)
        {
            std::vector<Item*> stacks;
            for (Item* item : GetInventoryItems())
                if (item && item->GetEntry() == entry && item->GetCount() > 0)
                    stacks.push_back(item);

            if (stacks.size() < 2)
                break;

            // Target: the fullest stack that still has space.
            Item* target = nullptr;
            for (Item* item : stacks)
                if (item->GetCount() < proto->GetMaxStackSize() && (!target || item->GetCount() > target->GetCount()))
                    target = item;
            if (!target)
                break;  // all stacks are full

            // Source: the largest other partial stack. A full stack must never be a source.
            Item* source = nullptr;
            for (Item* item : stacks)
                if (item != target && item->GetCount() < proto->GetMaxStackSize() &&
                    (!source || item->GetCount() > source->GetCount()))
                    source = item;
            if (!source)
                break;

            std::vector<uint32> before;
            before.reserve(stacks.size());
            for (Item* item : stacks)
                before.push_back(item->GetCount());
            std::sort(before.begin(), before.end());

            // The core merges as much as fits and leaves any remainder in the source slot.
            bot->SwapItem(source->GetPos(), target->GetPos());

            // SwapItem can refuse (dead, busy) or move without merging; stop instead of retrying
            // the same pair for the rest of the pass budget.
            std::vector<uint32> after;
            for (Item* item : GetInventoryItems())
                if (item && item->GetEntry() == entry && item->GetCount() > 0)
                    after.push_back(item->GetCount());
            std::sort(after.begin(), after.end());
            if (after == before)
                break;
        }
    }
}

bool PlayerbotAI::HasItemInInventory(uint32 itemId)
{
    for (int i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
    {
        if (Bag* pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            for (uint32 j = 0; j < pBag->GetBagSize(); ++j)
            {
                if (Item* pItem = pBag->GetItemByPos(j))
                {
                    if (pItem->GetTemplate()->ItemId == itemId)
                    {
                        return true;
                    }
                }
            }
        }
    }

    for (int i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (pItem->GetTemplate()->ItemId == itemId)
            {
                return true;
            }
        }
    }

    for (int i = KEYRING_SLOT_START; i < KEYRING_SLOT_END; ++i)
    {
        if (Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
        {
            if (pItem->GetTemplate()->ItemId == itemId)
            {
                return true;
            }
        }
    }

    return false;
}

std::vector<std::pair<Quest const*, uint32>> PlayerbotAI::GetCurrentQuestsRequiringItemId(uint32 itemId)
{
    std::vector<std::pair<Quest const*, uint32>> result;

    if (!itemId)
    {
        return result;
    }

    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
            continue;

        // QuestStatus status = bot->GetQuestStatus(questId);
        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        for (uint8 i = 0; i < std::size(quest->RequiredItemId); ++i)
        {
            if (quest->RequiredItemId[i] == itemId)
            {
                result.push_back(std::pair(quest, quest->RequiredItemId[i]));
                break;
            }
        }
    }

    return result;
}

void PlayerbotAI::EnchantItemT(uint32 spellid, uint8 slot)
{
    Item* pItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    if (!pItem || !pItem->IsInWorld() || !pItem->GetOwner() || !pItem->GetOwner()->IsInWorld() ||
        !pItem->GetOwner()->GetSession())
        return;

    SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellid);
    if (!spellInfo)
        return;

    uint32 enchantid = spellInfo->Effects[0].MiscValue;
    if (!enchantid)
    {
        // LOG_ERROR("playerbots", "{}: Invalid enchantid ", enchantid, " report to devs", bot->GetName().c_str());
        return;
    }

    if (!((1 << pItem->GetTemplate()->SubClass) & spellInfo->EquippedItemSubClassMask) &&
        !((1 << pItem->GetTemplate()->InventoryType) & spellInfo->EquippedItemInventoryTypeMask))
    {
        // LOG_ERROR("playerbots", "{}: items could not be enchanted, wrong item type equipped",
        // bot->GetName().c_str());
        return;
    }

    bot->ApplyEnchantment(pItem, PERM_ENCHANTMENT_SLOT, false);
    pItem->SetEnchantment(PERM_ENCHANTMENT_SLOT, enchantid, 0, 0);
    bot->ApplyEnchantment(pItem, PERM_ENCHANTMENT_SLOT, true);

    LOG_INFO("playerbots", "{}: items was enchanted successfully!", bot->GetName().c_str());
}

int32 PlayerbotAI::GetNearGroupMemberCount(float dis)
{
    int count = 1;  // yourself
    if (Group* group = bot->GetGroup())
    {
        for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
        {
            Player* member = gref->GetSource();
            if (member == bot)  // calculated
                continue;

            if (!member || !member->IsInWorld())
                continue;

            if (member->GetMapId() != bot->GetMapId())
                continue;

            if (member->GetExactDist(bot) > dis)
                continue;

            count++;
        }
    }
    return count;
}

bool PlayerbotAI::CanMove()
{
    // Most common checks: confused, stunned, fleeing, jumping, charging. All these
    // states are set when handling certain aura effects. We don't check against
    // UNIT_STATE_ROOT here, because this state is used by vehicles.
    if (bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return false;

    // Death state (w/o spirit release) and Spirit of Redemption aura (priest)
    if ((bot->isDead() && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST)) || bot->HasSpiritOfRedemptionAura())
        return false;

    // Common CC effects, ordered by frequency: rooted > charmed > frozen > polymorphed.
    // NOTE: Can't find proper way to check if bot is rooted or charmed w/o additional
    // vehicle check -- when a passenger is added, they become rooted and charmed.
    if (!bot->GetVehicle() && (bot->IsRooted() || bot->IsCharmed()))
        return false;
    if (bot->isFrozen() || bot->IsPolymorphed())
        return false;

    // Check for the MM controlled slot types: feared, confused, fleeing, etc.
    if (bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE)
        return false;

    // Traveling state: taxi flight and being teleported (relatively rare)
    if (bot->IsInFlight() || bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE ||
        bot->IsBeingTeleported())
        return false;

    // Vehicle state: is in the vehicle and can control it (rare, content-specific)
    if ((bot->GetVehicle() && !IsInVehicle(true)))
        return false;

    return true;
}

bool PlayerbotAI::IsInRealGuild()
{
    if (!bot->GetGuildId())
        return false;

    return PlayerbotGuildMgr::instance().IsRealGuild(bot->GetGuildId());
}

void PlayerbotAI::QueueChatResponse(const ChatQueuedReply chatReply) { chatReplies.push_back(std::move(chatReply)); }

bool PlayerbotAI::EqualLowercaseName(std::string s1, std::string s2)
{
    if (s1.length() != s2.length())
    {
        return false;
    }
    for (std::string::size_type i = 0; i < s1.length(); i++)
    {
        if (tolower(s1[i]) != tolower(s2[i]))
        {
            return false;
        }
    }
    return true;
}

// A custom CanEquipItem (remove AutoUnequipOffhand in FindEquipSlot to prevent unequip on `item usage` calculation)
InventoryResult PlayerbotAI::CanEquipItem(uint8 slot, uint16& dest, Item* pItem, bool swap, bool not_loading) const
{
    dest = 0;
    if (pItem)
    {
        LOG_DEBUG("entities.player.items", "STORAGE: CanEquipItem slot = {}, item = {}, count = {}", slot,
                  pItem->GetEntry(), pItem->GetCount());
        ItemTemplate const* pProto = pItem->GetTemplate();
        if (pProto)
        {
            if (!sScriptMgr->OnPlayerCanEquipItem(bot, slot, dest, pItem, swap, not_loading))
                return EQUIP_ERR_CANT_DO_RIGHT_NOW;

            // item used
            if (pItem->m_lootGenerated)
                return EQUIP_ERR_ALREADY_LOOTED;

            if (pItem->IsBindedNotWith(bot))
                return EQUIP_ERR_DONT_OWN_THAT_ITEM;

            InventoryResult res = bot->CanTakeMoreSimilarItems(pItem);
            if (res != EQUIP_ERR_OK)
                return res;

            ScalingStatDistributionEntry const* ssd =
                pProto->ScalingStatDistribution
                    ? sScalingStatDistributionStore.LookupEntry(pProto->ScalingStatDistribution)
                    : 0;
            // check allowed level (extend range to upper values if MaxLevel more or equal max player level, this let GM
            // set high level with 1...max range items)
            if (ssd && ssd->MaxLevel < DEFAULT_MAX_LEVEL && ssd->MaxLevel < bot->GetLevel())
                return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;

            uint8 eslot = FindEquipSlot(pProto, slot, swap);
            if (eslot == NULL_SLOT)
                return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;

            // Xinef: dont allow to equip items on disarmed slot
            if (!bot->CanUseAttackType(bot->GetAttackBySlot(eslot)))
                return EQUIP_ERR_NOT_WHILE_DISARMED;

            res = bot->CanUseItem(pItem, not_loading);
            if (res != EQUIP_ERR_OK)
                return res;

            if (!swap && bot->GetItemByPos(INVENTORY_SLOT_BAG_0, eslot))
                return EQUIP_ERR_NO_EQUIPMENT_SLOT_AVAILABLE;

            // if we are swapping 2 equiped items, CanEquipUniqueItem check
            // should ignore the item we are trying to swap, and not the
            // destination item. CanEquipUniqueItem should ignore destination
            // item only when we are swapping weapon from bag
            uint8 ignore = uint8(NULL_SLOT);
            switch (eslot)
            {
                case EQUIPMENT_SLOT_MAINHAND:
                    ignore = EQUIPMENT_SLOT_OFFHAND;
                    break;
                case EQUIPMENT_SLOT_OFFHAND:
                    ignore = EQUIPMENT_SLOT_MAINHAND;
                    break;
                case EQUIPMENT_SLOT_FINGER1:
                    ignore = EQUIPMENT_SLOT_FINGER2;
                    break;
                case EQUIPMENT_SLOT_FINGER2:
                    ignore = EQUIPMENT_SLOT_FINGER1;
                    break;
                case EQUIPMENT_SLOT_TRINKET1:
                    ignore = EQUIPMENT_SLOT_TRINKET2;
                    break;
                case EQUIPMENT_SLOT_TRINKET2:
                    ignore = EQUIPMENT_SLOT_TRINKET1;
                    break;
            }

            if (ignore == uint8(NULL_SLOT) || pItem != bot->GetItemByPos(INVENTORY_SLOT_BAG_0, ignore))
                ignore = eslot;

            InventoryResult res2 = bot->CanEquipUniqueItem(pItem, swap ? ignore : uint8(NULL_SLOT));
            if (res2 != EQUIP_ERR_OK)
                return res2;

            // check unique-equipped special item classes
            if (pProto->Class == ITEM_CLASS_QUIVER)
                for (uint8 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
                    if (Item* pBag = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i))
                        if (pBag != pItem)
                            if (ItemTemplate const* pBagProto = pBag->GetTemplate())
                                if (pBagProto->Class == pProto->Class && (!swap || pBag->GetSlot() != eslot))
                                    return (pBagProto->SubClass == ITEM_SUBCLASS_AMMO_POUCH)
                                               ? EQUIP_ERR_CAN_EQUIP_ONLY1_AMMOPOUCH
                                               : EQUIP_ERR_CAN_EQUIP_ONLY1_QUIVER;

            uint32 type = pProto->InventoryType;

            if (eslot == EQUIPMENT_SLOT_OFFHAND)
            {
                // Do not allow polearm to be equipped in the offhand (rare case for the only 1h polearm 41750)
                // xinef: same for fishing poles
                if (type == INVTYPE_WEAPON && (pProto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM ||
                                               pProto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE))
                    return EQUIP_ERR_ITEM_DOESNT_GO_TO_SLOT;

                else if (type == INVTYPE_WEAPON || type == INVTYPE_WEAPONOFFHAND)
                {
                    if (!bot->CanDualWield())
                        return EQUIP_ERR_CANT_DUAL_WIELD;
                }
                else if (type == INVTYPE_2HWEAPON)
                {
                    if (!bot->CanDualWield() || !bot->CanTitanGrip())
                        return EQUIP_ERR_CANT_DUAL_WIELD;
                }

                if (bot->IsTwoHandUsed())
                    return EQUIP_ERR_CANT_EQUIP_WITH_TWOHANDED;
            }

            // equip two-hand weapon case (with possible unequip 2 items)
            if (type == INVTYPE_2HWEAPON)
            {
                if (eslot == EQUIPMENT_SLOT_OFFHAND)
                {
                    if (!bot->CanTitanGrip())
                        return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;
                }
                else if (eslot != EQUIPMENT_SLOT_MAINHAND)
                    return EQUIP_ERR_ITEM_CANT_BE_EQUIPPED;

                if (!bot->CanTitanGrip())
                {
                    // offhand item must can be stored in inventory for offhand item and it also must be unequipped
                    Item* offItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);
                    ItemPosCountVec off_dest;
                    if (offItem && (!not_loading ||
                                    bot->CanUnequipItem(uint16(INVENTORY_SLOT_BAG_0) << 8 | EQUIPMENT_SLOT_OFFHAND,
                                                        false) != EQUIP_ERR_OK ||
                                    bot->CanStoreItem(NULL_BAG, NULL_SLOT, off_dest, offItem, false) != EQUIP_ERR_OK))
                        return swap ? EQUIP_ERR_ITEMS_CANT_BE_SWAPPED : EQUIP_ERR_INVENTORY_FULL;
                }
            }
            dest = ((INVENTORY_SLOT_BAG_0 << 8) | eslot);
            return EQUIP_ERR_OK;
        }
    }

    return !swap ? EQUIP_ERR_ITEM_NOT_FOUND : EQUIP_ERR_ITEMS_CANT_BE_SWAPPED;
}

uint8 PlayerbotAI::FindEquipSlot(ItemTemplate const* proto, uint32 slot, bool swap) const
{
    uint8 slots[4];
    slots[0] = NULL_SLOT;
    slots[1] = NULL_SLOT;
    slots[2] = NULL_SLOT;
    slots[3] = NULL_SLOT;
    switch (proto->InventoryType)
    {
        case INVTYPE_HEAD:
            slots[0] = EQUIPMENT_SLOT_HEAD;
            break;
        case INVTYPE_NECK:
            slots[0] = EQUIPMENT_SLOT_NECK;
            break;
        case INVTYPE_SHOULDERS:
            slots[0] = EQUIPMENT_SLOT_SHOULDERS;
            break;
        case INVTYPE_BODY:
            slots[0] = EQUIPMENT_SLOT_BODY;
            break;
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:
            slots[0] = EQUIPMENT_SLOT_CHEST;
            break;
        case INVTYPE_WAIST:
            slots[0] = EQUIPMENT_SLOT_WAIST;
            break;
        case INVTYPE_LEGS:
            slots[0] = EQUIPMENT_SLOT_LEGS;
            break;
        case INVTYPE_FEET:
            slots[0] = EQUIPMENT_SLOT_FEET;
            break;
        case INVTYPE_WRISTS:
            slots[0] = EQUIPMENT_SLOT_WRISTS;
            break;
        case INVTYPE_HANDS:
            slots[0] = EQUIPMENT_SLOT_HANDS;
            break;
        case INVTYPE_FINGER:
            slots[0] = EQUIPMENT_SLOT_FINGER1;
            slots[1] = EQUIPMENT_SLOT_FINGER2;
            break;
        case INVTYPE_TRINKET:
            slots[0] = EQUIPMENT_SLOT_TRINKET1;
            slots[1] = EQUIPMENT_SLOT_TRINKET2;
            break;
        case INVTYPE_CLOAK:
            slots[0] = EQUIPMENT_SLOT_BACK;
            break;
        case INVTYPE_WEAPON:
        {
            slots[0] = EQUIPMENT_SLOT_MAINHAND;

            // suggest offhand slot only if know dual wielding
            // (this will be replace mainhand weapon at auto equip instead unwonted "you don't known dual wielding" ...
            if (bot->CanDualWield())
                slots[1] = EQUIPMENT_SLOT_OFFHAND;
            break;
        }
        case INVTYPE_SHIELD:
        case INVTYPE_WEAPONOFFHAND:
        case INVTYPE_HOLDABLE:
            slots[0] = EQUIPMENT_SLOT_OFFHAND;
            break;
        case INVTYPE_RANGED:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_THROWN:
            slots[0] = EQUIPMENT_SLOT_RANGED;
            break;
        case INVTYPE_2HWEAPON:
            slots[0] = EQUIPMENT_SLOT_MAINHAND;
            if (Item* mhWeapon = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND))
            {
                if (ItemTemplate const* mhWeaponProto = mhWeapon->GetTemplate())
                {
                    if (mhWeaponProto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM ||
                        mhWeaponProto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF)
                    {
                        bot->AutoUnequipOffhandIfNeed(true);
                        break;
                    }
                }
            }

            if (bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND))
            {
                if (proto->SubClass == ITEM_SUBCLASS_WEAPON_POLEARM || proto->SubClass == ITEM_SUBCLASS_WEAPON_STAFF)
                {
                    break;
                }
            }
            if (bot->CanDualWield() && bot->CanTitanGrip() && proto->SubClass != ITEM_SUBCLASS_WEAPON_POLEARM &&
                proto->SubClass != ITEM_SUBCLASS_WEAPON_STAFF && proto->SubClass != ITEM_SUBCLASS_WEAPON_FISHING_POLE)
                slots[1] = EQUIPMENT_SLOT_OFFHAND;
            break;
        case INVTYPE_TABARD:
            slots[0] = EQUIPMENT_SLOT_TABARD;
            break;
        case INVTYPE_WEAPONMAINHAND:
            slots[0] = EQUIPMENT_SLOT_MAINHAND;
            break;
        case INVTYPE_BAG:
            slots[0] = INVENTORY_SLOT_BAG_START + 0;
            slots[1] = INVENTORY_SLOT_BAG_START + 1;
            slots[2] = INVENTORY_SLOT_BAG_START + 2;
            slots[3] = INVENTORY_SLOT_BAG_START + 3;
            break;
        case INVTYPE_RELIC:
        {
            switch (proto->SubClass)
            {
                case ITEM_SUBCLASS_ARMOR_LIBRAM:
                    if (bot->IsClass(CLASS_PALADIN, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_IDOL:
                    if (bot->IsClass(CLASS_DRUID, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_TOTEM:
                    if (bot->IsClass(CLASS_SHAMAN, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_MISC:
                    if (bot->IsClass(CLASS_WARLOCK, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
                case ITEM_SUBCLASS_ARMOR_SIGIL:
                    if (bot->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_EQUIP_RELIC))
                        slots[0] = EQUIPMENT_SLOT_RANGED;
                    break;
            }
            break;
        }
        default:
            return NULL_SLOT;
    }

    if (slot != NULL_SLOT)
    {
        if (swap || !bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            for (uint8 i = 0; i < 4; ++i)
                if (slots[i] == slot)
                    return slot;
    }
    else
    {
        // search free slot at first
        for (uint8 i = 0; i < 4; ++i)
            if (slots[i] != NULL_SLOT && !bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slots[i]))
                // in case 2hand equipped weapon (without titan grip) offhand slot empty but not free
                if (slots[i] != EQUIPMENT_SLOT_OFFHAND || !bot->IsTwoHandUsed())
                    return slots[i];

        // if not found free and can swap return first appropriate from used
        for (uint8 i = 0; i < 4; ++i)
            if (slots[i] != NULL_SLOT && swap)
                return slots[i];
    }

    // no free position
    return NULL_SLOT;
}

bool PlayerbotAI::IsSafe(Player* player)
{
    return player && player->GetMapId() == bot->GetMapId() && player->GetInstanceId() == bot->GetInstanceId() &&
           !player->IsBeingTeleported();
}
bool PlayerbotAI::IsSafe(WorldObject* obj)
{
    return obj && obj->GetMapId() == bot->GetMapId() && obj->GetInstanceId() == bot->GetInstanceId() &&
           (!obj->IsPlayer() || !((Player*)obj)->IsBeingTeleported());
}
ChatChannelSource PlayerbotAI::GetChatChannelSource(Player* bot, uint32 type, std::string channelName)
{
    if (type == CHAT_MSG_CHANNEL)
    {
        if (channelName == "World")
            return ChatChannelSource::SRC_WORLD;
        else
        {
            ChannelMgr* cMgr = ChannelMgr::forTeam(bot->GetTeamId());
            if (!cMgr)
            {
                return ChatChannelSource::SRC_UNDEFINED;
            }

            Channel const* channel = cMgr->GetChannel(channelName, bot);
            if (channel)
            {
                switch (channel->GetChannelId())
                {
                    case ChatChannelId::GENERAL:
                    {
                        return ChatChannelSource::SRC_GENERAL;
                    }
                    case ChatChannelId::TRADE:
                    {
                        return ChatChannelSource::SRC_TRADE;
                    }
                    case ChatChannelId::LOCAL_DEFENSE:
                    {
                        return ChatChannelSource::SRC_LOCAL_DEFENSE;
                    }
                    case ChatChannelId::WORLD_DEFENSE:
                    {
                        return ChatChannelSource::SRC_WORLD_DEFENSE;
                    }
                    case ChatChannelId::LOOKING_FOR_GROUP:
                    {
                        return ChatChannelSource::SRC_LOOKING_FOR_GROUP;
                    }
                    case ChatChannelId::GUILD_RECRUITMENT:
                    {
                        return ChatChannelSource::SRC_GUILD_RECRUITMENT;
                    }
                    default:
                    {
                        return ChatChannelSource::SRC_UNDEFINED;
                    }
                }
            }
        }
    }
    else
    {
        switch (type)
        {
            case CHAT_MSG_WHISPER:
            {
                return ChatChannelSource::SRC_WHISPER;
            }
            case CHAT_MSG_SAY:
            {
                return ChatChannelSource::SRC_SAY;
            }
            case CHAT_MSG_YELL:
            {
                return ChatChannelSource::SRC_YELL;
            }
            case CHAT_MSG_GUILD:
            {
                return ChatChannelSource::SRC_GUILD;
            }
            case CHAT_MSG_PARTY:
            {
                return ChatChannelSource::SRC_PARTY;
            }
            case CHAT_MSG_RAID:
            {
                return ChatChannelSource::SRC_RAID;
            }
            case CHAT_MSG_EMOTE:
            {
                return ChatChannelSource::SRC_EMOTE;
            }
            case CHAT_MSG_TEXT_EMOTE:
            {
                return ChatChannelSource::SRC_TEXT_EMOTE;
            }
            default:
            {
                return ChatChannelSource::SRC_UNDEFINED;
            }
        }
    }
    return ChatChannelSource::SRC_UNDEFINED;
}

bool PlayerbotAI::StarterLevelDistanceCheck(Player* player, WorldLocation const& loc, bool fromStartUp)
{
    if (player->GetLevel() > 16)
        return true;

    float dis = 0.0f;
    if (fromStartUp)
    {
        PlayerInfo const* pInfo = sObjectMgr->GetPlayerInfo(player->getRace(true), player->getClass());
        if (loc.GetMapId() != pInfo->mapId)
            return false;
        dis = loc.GetExactDist(pInfo->positionX, pInfo->positionY, pInfo->positionZ);
    }
    else
    {
        if (loc.GetMapId() != player->GetMapId())
            return false;
        dis = loc.GetExactDist(player);
    }

    float bound = 10000.0f;
    if (player->GetLevel() <= 4)
        bound = 500.0f;
    else if (player->GetLevel() <= 10)
        bound = 2500.0f;

    return dis <= bound;
}

std::vector<Quest const*> PlayerbotAI::GetAllCurrentQuests()
{
    std::vector<Quest const*> result;

    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
        {
            continue;
        }

        result.push_back(sObjectMgr->GetQuestTemplate(questId));
    }

    return result;
}

std::vector<Quest const*> PlayerbotAI::GetCurrentIncompleteQuests()
{
    std::vector<Quest const*> result;

    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
        {
            continue;
        }

        QuestStatus status = bot->GetQuestStatus(questId);
        if (status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_NONE)
        {
            result.push_back(sObjectMgr->GetQuestTemplate(questId));
        }
    }

    return result;
}

std::set<uint32> PlayerbotAI::GetAllCurrentQuestIds()
{
    std::set<uint32> result;

    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
        {
            continue;
        }

        result.insert(questId);
    }

    return result;
}

std::set<uint32> PlayerbotAI::GetCurrentIncompleteQuestIds()
{
    std::set<uint32> result;

    for (uint16 slot = 0; slot < bot->GetQuestLogSize(); ++slot)
    {
        uint32 questId = bot->GetQuestSlotQuestId(slot);
        if (!questId)
        {
            continue;
        }

        QuestStatus status = bot->GetQuestStatus(questId);
        if (status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_NONE)
        {
            result.insert(questId);
        }
    }

    return result;
}

// G2g: BotTactics::StepJumpTest (the jump test's step) is in ArenaJump.cpp, beside the commands that arm it

void PlayerbotAI::SetTacticMask(uint32 mask, bool forced)
{
    if (mask & TacticBit(TacticId::Fake))
        fakeTacticSeen.store(true, std::memory_order_relaxed);

    tacticMask.store(mask & TACTIC_ALL_MASK, std::memory_order_relaxed);
    tacticMaskForced.store(forced, std::memory_order_relaxed);
}

TacticContext PlayerbotAI::ProbeTacticContext(Player* player)
{
    return ClassifyTacticContext(player->InArena(), player->InBattleground(), IsPlayerInPvpFight(player));
}

void PlayerbotAI::TakeStrategySnapshot()
{
    strategySnapshotRequested.store(false, std::memory_order_relaxed);
    std::string text;
    for (BotState const state : {BOT_STATE_COMBAT, BOT_STATE_NON_COMBAT})
    {
        text += state == BOT_STATE_COMBAT ? "combat:" : "; non-combat:";
        for (std::string const& strategy : GetStrategies(state))
            text += " " + strategy;
    }

    std::lock_guard<std::mutex> guard(strategySnapshotLock);
    strategySnapshot = std::move(text);
    strategySnapshotMs = getMSTime();
}

void PlayerbotAI::TakeCombatTableSnapshot()
{
    combatTableSnapshotRequested.store(false, std::memory_order_relaxed);
    std::string text = SpecTableView::Describe(this);

    std::lock_guard<std::mutex> guard(combatTableSnapshotLock);
    combatTableSnapshot = std::move(text);
    combatTableSnapshotMs = getMSTime();
}

uint32 PlayerbotAI::GetCombatEngineBuild() const
{
    return engines[BOT_STATE_COMBAT] ? engines[BOT_STATE_COMBAT]->GetBuildCount() : 0;
}

bool PlayerbotAI::CombatAgainQueued() const
{
    return engines[BOT_STATE_COMBAT] && engines[BOT_STATE_COMBAT]->HasAgainQueued();
}

bool PlayerbotAI::GetCombatTableSnapshot(std::string& text, uint32& takenMs) const
{
    std::lock_guard<std::mutex> guard(combatTableSnapshotLock);
    if (!combatTableSnapshotMs)
        return false;

    text = combatTableSnapshot;
    takenMs = combatTableSnapshotMs;
    return true;
}

bool PlayerbotAI::GetStrategySnapshot(std::string& text, uint32& takenMs) const
{
    std::lock_guard<std::mutex> guard(strategySnapshotLock);
    if (!strategySnapshotMs)
        return false;

    text = strategySnapshot;
    takenMs = strategySnapshotMs;
    return true;
}

bool PlayerbotAI::IsPvpFight() const { return IsPlayerInPvpFight(bot); }

bool PlayerbotAI::IsPlayerInPvpFight(Player* player)
{
    return player->InBattleground() || player->InArena() || player->duel != nullptr ||
           player->GetCombatManager().HasPvPCombat();
}

void PlayerbotAI::RecordQuestAccepted(uint32 questId)
{
    ++rpgStatistic.questAccepted;
    if (sPlayerbotAIConfig.CollectDetailedQuestStats)
        ++rpgStatistic.byQuest[questId].accepted;
    Planner::QuestStatAccepted(bot, questId);
}

void PlayerbotAI::RecordQuestCompleted(uint32 questId)
{
    // Each completion counts once per bot and quest, until the quest is rewarded or dropped.
    if (!countedQuestCompletions.insert(questId).second)
        return;

    ++rpgStatistic.questCompleted;
    if (sPlayerbotAIConfig.CollectDetailedQuestStats)
        ++rpgStatistic.byQuest[questId].completed;
}

void PlayerbotAI::RecordQuestRewarded(uint32 questId)
{
    RecordQuestCompleted(questId);
    countedQuestCompletions.erase(questId);
    ++rpgStatistic.questRewarded;
    if (sPlayerbotAIConfig.CollectDetailedQuestStats)
        ++rpgStatistic.byQuest[questId].rewarded;
    Planner::QuestStatRewarded(bot, questId);
}

void PlayerbotAI::RecordQuestDropped(uint32 questId, QuestDropReason reason)
{
    countedQuestCompletions.erase(questId);
    ++rpgStatistic.questDropped;
    if (sPlayerbotAIConfig.CollectDetailedQuestStats)
        ++rpgStatistic.byQuest[questId].dropped[static_cast<size_t>(reason)];
    Planner::QuestStatDropped(bot, questId);  // after a give-up the stats book counts the leave once (QuestStats.h)
}

void PlayerbotAI::RecordQuestAbandoned(uint32 questId, QuestAbandonReason reason)
{
    ++rpgStatistic.questAbandoned;
    if (sPlayerbotAIConfig.CollectDetailedQuestStats)
        ++rpgStatistic.byQuest[questId].abandoned[static_cast<size_t>(reason)];
    Planner::QuestStatAbandoned(bot, questId);
}

uint32 PlayerbotAI::GetReactDelay()
{
    // Out of combat travel sets its own pace (BotTravel::PaceMs: a transport leg's scan, the loot's pace)
    if (std::optional<uint32> const paceMs = bot->IsInCombat() ? std::nullopt : botTravel->PaceMs())
        return *paceMs;
    // A standing bot with work looks again soon (questing WQ55): the regular check's seconds are for a bot on its
    // way, which the end of its move wakes, and for one without work. Work is a quest, an errand trip, or a plan
    // asked for by a bot without a status. A wait an action asked for is longer and stays (YieldThread only raises)
    NewRpgStatus const status = rpgInfo.GetStatus();
    if (bot->IsAlive() && !bot->IsInCombat() && !bot->isMoving() && !bot->IsNonMeleeSpellCast(false) &&
        (status == RPG_DO_QUEST || status == RPG_ERRANDS || (planner.pending && status == RPG_IDLE)))
        return BotEvents::STEP_CHECK_MS;
    // In combat the regular check is the scheduler's fallback (BotEvents.h): events and timers wake the bot before
    // it. Not where the natural cadence sets the check, in a battleground, or for a real player's bot
    uint32 delayMs = ComputeReactDelay();
    if (bot->IsInCombat() && !tactics->cadenceCombat && !bot->InBattleground() && !HasGameClientMaster())
        delayMs = std::max(delayMs, BotEvents::FALLBACK_COMBAT_MS);
    // The natural cadence's faster check in combat in a started match, never slower than before, then the skill's
    // stretch (with Natural.Cadence.SkillStretch also of the cadence's interval). The reaction engine's reset delay
    // (ReactionEngine.cpp) has always scaled every bot, exempt or not
    float const factor = IsSkillExempt() ? 1.0f : tactics->GetEffectiveSkillReactFactor();
    return StretchedReactDelayMs(delayMs, tactics->cadenceCombat, sPlayerbotAIConfig.NaturalCadence.CheckMs, factor);
}

uint32 PlayerbotAI::ComputeReactDelay()
{
    uint32 base = sPlayerbotAIConfig.ReactDelay;  // Default 100(ms)

    // If dynamic react delay is disabled, use a static calculation
    if (!sPlayerbotAIConfig.DynamicReactDelay)
    {
        if (HasGameClientMaster())
            return base;

        bool inBG = bot->InBattleground() || bot->InArena();

        if (sPlayerbotAIConfig.FastReactInBG && inBG)
            return base;

        bool inCombat = bot->IsInCombat();

        if (!inCombat)
            return base * 10;

        else if (inCombat)
            return static_cast<uint32>(base * 2.5f);

        return base;
    }

    // Dynamic react delay calculation:

    if (HasGameClientMaster())
        return base;

    bool inBG = bot->InBattleground() || bot->InArena();

    if (inBG)
    {
        if (bot->IsInCombat() || currentState == BOT_STATE_COMBAT)
        {
            return static_cast<uint32>(base * (sPlayerbotAIConfig.FastReactInBG ? 2.5f : 5.0f));
        }
        else
        {
            return static_cast<uint32>(base * (sPlayerbotAIConfig.FastReactInBG ? 1.0f : 10.0f));
        }
    }

    // When in combat, return 5 times the base
    if (bot->IsInCombat() || currentState == BOT_STATE_COMBAT)
        return base * 5;

    // Out of combat and outside a match, every bot checks every 1 to 3 s, resting or not
    return base * urand(10, 30);
}

void PlayerbotAI::PetFollow()
{
    Pet* pet = bot->GetPet();
    if (!pet)
        return;
    pet->AttackStop();
    pet->CastStop();
    pet->ClearInPetCombat();
    pet->GetMotionMaster()->MoveFollow(bot, PET_FOLLOW_DIST, pet->GetFollowAngle());
    if (pet->ToPet())
        pet->ToPet()->ClearCastWhenWillAvailable();
    CharmInfo* charmInfo = pet->GetCharmInfo();
    if (!charmInfo)
        return;
    charmInfo->SetCommandState(COMMAND_FOLLOW);

    charmInfo->SetIsCommandAttack(false);
    charmInfo->SetIsAtStay(false);
    charmInfo->SetIsReturning(true);
    charmInfo->SetIsCommandFollow(true);
    charmInfo->SetIsFollowing(false);
    charmInfo->RemoveStayPosition();
    charmInfo->SetForcedSpell(0);
    charmInfo->SetForcedTargetGUID();
}

float PlayerbotAI::GetItemScoreMultiplier(ItemQualities quality)
{
    switch (quality)
    {
        // each quality increase 1.1x
        case ITEM_QUALITY_POOR:
            return 1.0f;
            break;
        case ITEM_QUALITY_NORMAL:
            return 1.1f;
            break;
        case ITEM_QUALITY_UNCOMMON:
            return 1.21f;
            break;
        case ITEM_QUALITY_RARE:
            return 1.331f;
            break;
        case ITEM_QUALITY_EPIC:
            return 1.4641f;
            break;
        case ITEM_QUALITY_LEGENDARY:
            return 1.61051f;
            break;
        default:
            break;
    }
    return 1.0f;
}

bool PlayerbotAI::IsHealingSpell(uint32 spellFamilyName, flag96 spellFamilyFlags)
{
    if (!spellFamilyName)
        return false;
    flag96 healingFlags;
    switch (spellFamilyName)
    {
        case SPELLFAMILY_DRUID:
        {
            uint32 healingFlagsA = 0x10 | 0x40 | 0x20 | 0x80;  // rejuvenation | regrowth | healing touch | tranquility
            uint32 healingFlagsB = 0x4000000 | 0x2000000 | 0x2 | 0x10;  // wild growth | nourish | swiftmend | lifebloom
            uint32 healingFlagsC = 0x0;
            healingFlags = {healingFlagsA, healingFlagsB, healingFlagsC};
            break;
        }
        case SPELLFAMILY_PALADIN:
        {
            uint32 healingFlagsA = 0x80000000 | 0x40000000 | 0x8000 |
                                   0x80000;  // holy light | flash of light | lay on hands | judgement of light
            uint32 healingFlagsB = 0x10000;  // holy shock
            uint32 healingFlagsC = 0x0;
            healingFlags = {healingFlagsA, healingFlagsB, healingFlagsC};
            break;
        }
        case SPELLFAMILY_SHAMAN:
        {
            uint32 healingFlagsA = 0x80 | 0x40 | 0x100;  // lesser healing wave | healing wave | chain heal
            uint32 healingFlagsB = 0x400;                // earth shield
            uint32 healingFlagsC = 0x10;                 // riptide
            healingFlags = {healingFlagsA, healingFlagsB, healingFlagsC};
            break;
        }
        case SPELLFAMILY_PRIEST:
        {
            uint32 healingFlagsA = 0x40 | 0x200 | 0x40000 | 0x1000 | 0x800 | 0x400 |
                                   0x10000000;  // renew | prayer of healing | lesser heal | greater heal | flash heal |
                                                // heal | circle of healing
            uint32 healingFlagsB = 0x800000 | 0x20 | 0x4;  // penance | prayer of mending | binding heal
            uint32 healingFlagsC = 0x0;
            healingFlags = {healingFlagsA, healingFlagsB, healingFlagsC};
            break;
        }
        default:
            break;
    }
    return spellFamilyFlags & healingFlags;
}

SpellFamilyNames PlayerbotAI::Class2SpellFamilyName(uint8 cls)
{
    switch (cls)
    {
        case CLASS_WARRIOR:
            return SPELLFAMILY_WARRIOR;
        case CLASS_PALADIN:
            return SPELLFAMILY_PALADIN;
        case CLASS_HUNTER:
            return SPELLFAMILY_HUNTER;
        case CLASS_ROGUE:
            return SPELLFAMILY_ROGUE;
        case CLASS_PRIEST:
            return SPELLFAMILY_PRIEST;
        case CLASS_DEATH_KNIGHT:
            return SPELLFAMILY_DEATHKNIGHT;
        case CLASS_SHAMAN:
            return SPELLFAMILY_SHAMAN;
        case CLASS_MAGE:
            return SPELLFAMILY_MAGE;
        case CLASS_WARLOCK:
            return SPELLFAMILY_WARLOCK;
        case CLASS_DRUID:
            return SPELLFAMILY_DRUID;
        default:
            break;
    }
    return SPELLFAMILY_GENERIC;
}

void PlayerbotAI::AddTimedEvent(std::function<void()> callback, uint32 delayMs)
{
    class LambdaEvent final : public BasicEvent
    {
        std::function<void()> _cb;

    public:
        explicit LambdaEvent(std::function<void()> cb) : _cb(std::move(cb)) {}
        bool Execute(uint64 /*execTime*/, uint32 /*diff*/) override
        {
            _cb();
            return true;  // remove after execution
        }
    };

    // Every Player already owns an EventMap called m_Events
    bot->m_Events.AddEvent(new LambdaEvent(std::move(callback)), bot->m_Events.CalculateTime(delayMs));
}

void PlayerbotAI::EvaluateHealerDpsStrategy()
{
    if (!IsHeal(bot, true))
        return;

    if (sPlayerbotAIConfig.IsRestrictedHealerDPSMap(bot->GetMapId()))
        ChangeStrategy("-healer dps", BOT_STATE_COMBAT);
    else
        ChangeStrategy("+healer dps", BOT_STATE_COMBAT);
}
