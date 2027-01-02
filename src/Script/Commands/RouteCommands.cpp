/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "AiObjectContext.h"
#include "AssemblyMgr.h"
#include "BotKind.h"
#include "BotMotion.h"
#include "Chat.h"
#include "ChatCommandTags.h"
#include "CommandShared.h"
#include "DBCStores.h"
#include "DisableMgr.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "JumpFlight.h"
#include "JumpProbe.h"
#include "LFGMgr.h"
#include "MapMgr.h"
#include "MovementActions.h"
#include "NearMoveProbe.h"
#include "NewRpgAction.h"
#include "ObjectMgr.h"
#include "ObjectiveBoard.h"
#include "Opcodes.h"
#include "PlannerService.h"
#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"
#include "RandomPlayerbotMgr.h"
#include "RouteArc.h"
#include "RouteCheck.h"
#include "RouteCheckOutdoor.h"
#include "RouteCheckStops.h"
#include "RouteCheckTargets.h"
#include "RouteCheckVessel.h"
#include "RouteCheckWater.h"
#include "RouteQuery.h"
#include "ScriptMgr.h"
#include "Tactics.h"
#include "TestConstraintStates.h"
#include "TestConstraints.h"
#include "TestOrderStatus.h"
#include "TestOrders.h"
#include "ThreadCheck.h"
#include "Transport.h"
#include "TransportMgr.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelPlaces.h"
#include "Tune.h"
#include "Without.h"
#include "WorldLogStatus.h"
#include "WorldPacket.h"
#include "WorldSession.h"

using namespace Acore::ChatCommands;

namespace
{
namespace Arc = Acore::JumpArc;

// `route move`'s jump: this near to the point it was asked for, in yards
constexpr float ROUTE_MOVE_LANDING = 0.5f;

// Why no arc is asked for a unit that is in no state to fly one, or null
char const* ArcRefusal(Unit const* unit)
{
    if (!unit->IsAlive())
        return "dead";
    if (unit->IsInFlight())
        return "in flight";
    if (unit->GetTransport() || unit->GetVehicle())
        return "aboard";
    return nullptr;
}

std::string PointText(Arc::Point const& point)
{
    return Acore::StringFormat("{:.2f},{:.2f},{:.2f}", point.x, point.y, point.z);
}

// Tells the door what a test launched (BotMotion.h). A pet's moves pass no door
void NoteTest(Unit* unit, BotMotionRules::Order order)
{
    Player* const bot = unit->ToPlayer();
    PlayerbotAI* const botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
        return;

    order.owner = BotMotionRules::Owner::Test;
    BotMotion::NoteLaunch(botAI, *bot, order, "route move");
}

// Gives the bot one stop while it is in the air: now, or at the next look at it, up to `looks` of them. Runs on the
// bot's map thread
void StopInAir(Player* bot, uint32 looks)
{
    constexpr Milliseconds LOOK_EVERY = 50ms;
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;

    if (bot->GetMotionMaster()->IsArcInFlight())
    {
        bool const given = BotMotion::Stop(botAI, *bot);
        LOG_INFO("playerbots", "[Route] {} stop in the air {}", bot->GetName(), given ? "given" : "refused");
    }
    else if (looks)
        bot->m_Events.AddEventAtOffset([bot, looks]() { StopInAir(bot, looks - 1); }, LOOK_EVERY);
}

BotMotionRules::Order TestOrder(BotMotionRules::Word word, Arc::Point const& place)
{
    BotMotionRules::Order order;
    order.word = word;
    order.place = {place.x, place.y, place.z};
    return order;
}

// Orders the arc that lands at the point (jump), or the run off the edge that lies that way, at the unit's run speed.
// The reply tells the arc's own numbers, or why there is none: a block's name (Arc::BlockName), `no_arc` (no jump gets
// that high), `too_slow` (one does, but not at the unit's speed), `elsewhere` (it lands before the point). World thread
bool OrderArc(ChatHandler* handler, std::string const& who, Unit* unit, Arc::Takeoff how, Arc::Point const& to)
{
    auto const refuse = [&](std::string const& why)
    {
        handler->SendErrorMessage("ROUTE move: {} refused: {}", who, why);
        return false;
    };
    if (char const* refusal = ArcRefusal(unit))
        return refuse(refusal);

    Arc::Point const from{unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()};
    float const distance = std::hypot(to.x - from.x, to.y - from.y);
    float const runSpeed = unit->GetSpeed(MOVE_RUN);
    float speed = runSpeed;
    if (how == Arc::Takeoff::Jump)
    {
        std::optional<float> const airTime = Arc::AirTime(to.z - from.z, Arc::JUMP_VELOCITY);
        if (!airTime || *airTime <= 0.0f)
            return refuse(Acore::StringFormat("no_arc (rise {:.2f}, a jump gets {:.2f} high)", to.z - from.z,
                                              Arc::ApexHeight(Arc::JUMP_VELOCITY)));

        speed = distance / *airTime;
        if (speed > runSpeed)
            return refuse(Acore::StringFormat("too_slow (needs {:.2f} yd/s, has {:.2f})", speed, runSpeed));
    }

    float const anyDamage = std::numeric_limits<float>::infinity();
    Arc::Answer const answer =
        Arc::Ask(*unit, Arc::QuestionOf(*unit, from, unit->GetAngle(to.x, to.y), speed, how, anyDamage));
    Arc::Point const& land = answer.arc.landing;
    if (answer.block != Arc::Block::None)
        return refuse(Acore::StringFormat("{} (ends {} at {})", Arc::BlockName(answer.block),
                                          Arc::OutcomeName(answer.arc.outcome), PointText(land)));
    if (how == Arc::Takeoff::Jump &&
        std::hypot(std::hypot(land.x - to.x, land.y - to.y), land.z - to.z) > ROUTE_MOVE_LANDING)
        return refuse(Acore::StringFormat("elsewhere (lands on {} at {})", Arc::OutcomeName(answer.arc.outcome),
                                          PointText(land)));
    if (!unit->GetMotionMaster()->MoveArc(answer.arc))
        return refuse("not_now (rooted, stunned, or another move holds it)");

    NoteTest(unit, TestOrder(BotMotionRules::Word::Jump, land));
    uint32 const airMs = static_cast<uint32>(answer.airTime * 1000.0f + 0.5f);
    uint32 const damage = static_cast<uint32>(answer.damage * unit->GetMaxHealth());
    WorldLog::NoteArcTakeoff(unit, Arc::KindName(Arc::ChosenKind(answer.arc)), "command", airMs, damage);
    handler->PSendSysMessage(
        "ROUTE move: {} takeoff={} land={} on={} air={:.3f} damage={:.3f} points={} speed={:.2f} segments={}", who,
        PointText(answer.arc.takeoff), PointText(land), Arc::OutcomeName(answer.arc.outcome), answer.airTime,
        answer.damage, damage, speed, answer.arc.segments.size());
    return true;
}

// Orders the near move to the point. The reply tells its kind, and of a jump where it leaves the ground and lands
bool OrderNear(ChatHandler* handler, std::string const& who, Unit* unit, Arc::Point const& to)
{
    namespace Near = Acore::NearMove;

    Near::Answer const answer = Near::Ask(*unit, to, 0.0f, Near::PRICE_CALM);
    if (answer.kind == Near::Kind::Walk)
    {
        unit->GetMotionMaster()->MovePoint(0, to.x, to.y, to.z);
        NoteTest(unit, TestOrder(BotMotionRules::Word::Move, to));
    }
    else if (!unit->GetMotionMaster()->MoveNear(0, answer))
    {
        handler->SendErrorMessage("ROUTE move: {} refused: {} ({} arcs asked)", who,
                                  answer.kind == Near::Kind::Jump ? "not_now" : "no_way", answer.arcs);
        return false;
    }
    else
    {
        Arc::Point const& land = answer.arc.arc.landing;
        NoteTest(unit, BotMotionRules::NearMoveOrder(BotMotionRules::Owner::Test, {land.x, land.y, land.z}));
    }

    if (answer.kind == Near::Kind::Walk)
        handler->PSendSysMessage("ROUTE move: {} walks {:.1f} s", who, answer.seconds);
    else
        handler->PSendSysMessage("ROUTE move: {} {} takeoff={} land={} on={} air={:.3f} damage={:.3f} goal={} arcs={}",
                                 who, Arc::KindName(Arc::ChosenKind(answer.arc.arc)), PointText(answer.takeoff.from),
                                 PointText(answer.arc.arc.landing), Arc::OutcomeName(answer.arc.arc.outcome),
                                 answer.arc.airTime, answer.arc.damage, answer.reachesGoal ? "reached" : "not_reached",
                                 answer.arcs);

    return true;
}

// The bot's own move to a point, as each of its actions orders one (MovementAction::MoveTo)
class OrderedMoveAction : public MovementAction
{
public:
    explicit OrderedMoveAction(PlayerbotAI* botAI) : MovementAction(botAI, "route move") {}

    bool Go(TravelRoute::Point const& to) { return MoveTo(to.mapId, to.x, to.y, to.z); }
    bool DiveBlocked() const { return refusal == Refusal::DiveBlocked; }
};
}  // namespace

class playerbots_route_commandscript : public CommandScript
{
public:
    playerbots_route_commandscript() : CommandScript("playerbots_route_commandscript") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable playerbotsRouteCheckCommandTable = {
            {"links", RouteCheck::HandleLinksCommand, SEC_PLAYER, Console::Yes},
            {"outdoor", RouteCheckOutdoor::HandleOutdoorCommand, SEC_GAMEMASTER, Console::Yes},
            {"pairs", RouteCheck::HandlePairsCommand, SEC_GAMEMASTER, Console::Yes},
            {"stops", RouteCheckStops::HandleStopsCommand, SEC_PLAYER, Console::Yes},
            {"targets", RouteCheckTargets::HandleTargetsCommand, SEC_GAMEMASTER, Console::Yes},
            {"vessel", RouteCheckVessel::HandleVesselCommand, SEC_PLAYER, Console::Yes},
            {"water", RouteCheckWater::HandleWaterCommand, SEC_GAMEMASTER, Console::Yes},
        };

        static ChatCommandTable playerbotsRouteCommandTable = {
            {"status", TravelGraph::HandleStatusCommand, SEC_GAMEMASTER, Console::Yes},
            {"go", HandleRouteGoCommand, SEC_GAMEMASTER, Console::Yes},
            {"corner", HandleRouteCornerCommand, SEC_GAMEMASTER, Console::Yes},
            {"move", HandleRouteMoveCommand, SEC_GAMEMASTER, Console::Yes},
            {"stop", HandleRouteStopCommand, SEC_GAMEMASTER, Console::Yes},
            {"transport", HandleRouteTransportCommand, SEC_GAMEMASTER, Console::Yes},
            {"hold", HandleRouteHoldCommand, SEC_GAMEMASTER, Console::Yes},
            {"relog", HandleRouteRelogCommand, SEC_GAMEMASTER, Console::Yes},
            {"probe", HandleRouteProbeCommand, SEC_GAMEMASTER, Console::Yes},
            {"newborn", HandleRouteNewbornCommand, SEC_GAMEMASTER, Console::Yes},
            {"release", HandleRouteReleaseCommand, SEC_GAMEMASTER, Console::Yes},
            {"constraint", HandleRouteConstraintCommand, SEC_GAMEMASTER, Console::Yes},
            {"crew", HandleRouteCrewCommand, SEC_GAMEMASTER, Console::Yes},
            {"constraints", HandleRouteConstraintsCommand, SEC_PLAYER, Console::Yes},
            {"aboard", HandleRouteAboardCommand, SEC_GAMEMASTER, Console::Yes},
            {"quest", HandleRouteQuestCommand, SEC_GAMEMASTER, Console::Yes},
            {"errand", HandleRouteErrandCommand, SEC_GAMEMASTER, Console::Yes},
            {"questlog", HandleRouteQuestLogCommand, SEC_GAMEMASTER, Console::Yes},
            {"stopfight", HandleRouteStopFightCommand, SEC_GAMEMASTER, Console::Yes},
            {"creditcost", HandleRouteCreditCostCommand, SEC_GAMEMASTER, Console::Yes},
            {"field", HandleRouteFieldCommand, SEC_GAMEMASTER, Console::Yes},
            {"remember", HandleRouteRememberCommand, SEC_GAMEMASTER, Console::Yes},
            {"forget", HandleRouteForgetCommand, SEC_GAMEMASTER, Console::Yes},
            {"way", HandleRouteWayCommand, SEC_GAMEMASTER, Console::Yes},
            {"start", HandleRouteStartCommand, SEC_GAMEMASTER, Console::Yes},
            {"flush", HandleRouteFlushCommand, SEC_GAMEMASTER, Console::Yes},
            {"sight", HandleRouteSightCommand, SEC_GAMEMASTER, Console::Yes},
            {"talkflight", HandleRouteTalkFlightCommand, SEC_GAMEMASTER, Console::Yes},
            {"links", HandleRouteLinksCommand, SEC_PLAYER, Console::Yes},
            {"query", RouteQuery::HandleCommand, SEC_PLAYER, Console::Yes},
            {"arc", RouteArc::HandleCommand, SEC_PLAYER, Console::Yes},
            {"near", RouteArc::HandleNearCommand, SEC_PLAYER, Console::Yes},
            {"check", playerbotsRouteCheckCommandTable},
        };

        static ChatCommandTable playerbotsCommandTable = {
            {"route", playerbotsRouteCommandTable},
        };

        static ChatCommandTable commandTable = {
            {"playerbots", playerbotsCommandTable},
        };

        return commandTable;
    }

    // Why `route go` and `route transport` refuse a bot (the same six checks, in this order), or null
    static char const* RouteRefusal(PlayerbotAI* botAI, Player* bot, bool ghost = false)
    {
        if (!TravelGraph::Instance().IsReady())
            return "the travel graph is not ready";
        if (!BotKind::KeepsPossessions(bot))
            return "not a persistent bot (honest travel, random bot, no real master)";
        if (!botAI->HasStrategy("new rpg", BOT_STATE_NON_COMBAT))
            return "the bot does not run the new rpg strategy";
        if (ghost && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            return "no ghost";
        if (!ghost && !bot->IsAlive())
            return "dead";
        if (bot->IsInFlight())
            return "in flight";
        if (bot->GetMap()->Instanceable())
            return "in an instance";
        return nullptr;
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
        // `ghost` names a dead bot's trip: a plain order to a dead bot stays refused, so a test sees the death
        std::string text(place);
        bool const ghost = text.starts_with("ghost ");
        if (ghost)
            text.erase(0, text.find(' ') + 1);
        std::optional<TravelRoute::Point> const dest = TravelPlaces::Resolve(text);
        if (!dest)
        {
            handler->SendErrorMessage("Usage: .playerbots route go <bot> [ghost ]<place>|<x,y,z,map>; places: {}",
                                      TravelPlaces::Names());
            return false;
        }

        char const* refusal = RouteRefusal(botAI, bot, ghost);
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
        order.ghost = ghost;
        order.postedMs = getMSTime();
        handler->PSendSysMessage("ROUTE go: {} -> {} ({}, {:.0f}, {:.0f}, {:.0f}) ordered; see [Route] {} travel to {}",
                                 target.GetName(), order.place, dest->mapId, dest->x, dest->y, dest->z,
                                 target.GetName(), order.place);
        TravelOrders::Post(botAI, std::move(order));
        return true;
    }

    // `playerbots route move <bot> walk|jump|run|near|order <x,y,z,map> [pet]` (tests): a player-like master's own
    // move (the test row asplayer) with no trip and no route, or its pet's: walk, the engine's point move with a path;
    // jump, the arc that lands at the point; run, off the edge that lies toward the point, at most 2 yd away
    // (OrderArc); near, the core's near move there at a calm price, a jump or the walk (OrderNear); order, one
    // MovementAction::MoveTo of the bot, never of a pet, so it passes all that the moves of its actions pass. A point
    // on the bot's map only.
    // `playerbots route move <bot> stop` (tests): one stop of the bot's own (BotMotion::Stop) while it is in the air,
    // at the next take-off within 20 s
    static bool HandleRouteMoveCommand(ChatHandler* handler, PlayerIdentifier target, Tail args)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* const bot = botAI->GetBot();
        std::string text(args);
        if (text == "stop")
        {
            constexpr uint32 LOOKS = 400;
            StopInAir(bot, LOOKS);
            handler->PSendSysMessage("ROUTE move: {} stop in the air", target.GetName());
            return true;
        }
        bool const pet = text.ends_with(" pet");
        if (pet)
            text.resize(text.rfind(' '));
        std::size_t const space = text.find(' ');
        std::string const kind = text.substr(0, space);
        std::optional<TravelRoute::Point> const dest =
            space == std::string::npos ? std::nullopt : TravelPlaces::Resolve(text.substr(space + 1));
        if ((kind != "walk" && kind != "jump" && kind != "run" && kind != "near" && kind != "order") || !dest ||
            dest->mapId != bot->GetMapId() || (pet && kind == "order"))
        {
            handler->SendErrorMessage(
                "Usage: .playerbots route move <bot> walk|jump|run|near|order <x,y,z,map> [pet] or stop; a point on "
                "the bot's map, order without pet");
            return false;
        }
        Unit* unit = bot;
        if (pet)
            unit = bot->GetPet();
        if (!unit || !unit->IsInWorld() || unit->GetMapId() != dest->mapId)
        {
            handler->SendErrorMessage("ROUTE move: {} has no pet here", target.GetName());
            return false;
        }

        std::string const who = Acore::StringFormat("{}{} {}", target.GetName(), pet ? "'s pet" : "", kind);
        if (kind == "order")
        {
            constexpr uint32 LONGEST_ORDER_MS = 10 * IN_MILLISECONDS;
            uint32 const before = getMSTime();
            OrderedMoveAction action(botAI);
            bool const given = action.Go(*dest);
            NearMoveRules::Asked const& asked = BotMotion::StoreOf(*botAI).nearAsked;
            bool const now = asked.goal && asked.atMs - before < LONGEST_ORDER_MS;
            handler->PSendSysMessage("ROUTE move: {} {}, near move {}", who,
                                     given                  ? "given"
                                     : action.DiveBlocked() ? "not given (dive_blocked)"
                                                            : "not given",
                                     !now          ? "not asked"
                                     : asked.order ? "jumps"
                                                   : "stays on the way");
            return true;
        }
        if (kind == "near")
            return OrderNear(handler, who, unit, {dest->x, dest->y, dest->z});
        if (kind != "walk")
            return OrderArc(handler, who, unit, kind == "jump" ? Arc::Takeoff::Jump : Arc::Takeoff::RunOff,
                            {dest->x, dest->y, dest->z});

        unit->GetMotionMaster()->MovePoint(0, dest->x, dest->y, dest->z);
        NoteTest(unit, TestOrder(BotMotionRules::Word::Move, {dest->x, dest->y, dest->z}));
        handler->PSendSysMessage("ROUTE move: {} to ({:.1f}, {:.1f}, {:.1f})", who, dest->x, dest->y, dest->z);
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
                                uint32 tactics = 0, std::shared_ptr<Tune::TuneSet const> tune = nullptr,
                                std::shared_ptr<Without::Set const> without = nullptr)
    {
        TravelOrder order;
        order.on = on;
        order.off = off;
        order.tactics = tactics;
        order.tune = std::move(tune);
        order.without = std::move(without);
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
    }

    // `playerbots route constraint <bot> <name>[,<name>..] on|off`: sets or clears any row of `route constraints`; the
    // row tactics carries its set when turned on: `tactics=<name>+<name>` (CF.335), and settings for the bot:
    // `tune=<key>:<value>+..` (Tune.h), and what it plays without: `without=<action>+kind:<kind>` (Without.h). Each
    // `on` of the row replaces all three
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
        std::shared_ptr<Tune::TuneSet const> tune;
        bool tuneGiven = false;
        constexpr std::string_view TUNE_KEY = "tune=";
        if (size_t const at = list.find(TUNE_KEY); at != std::string::npos)
        {
            size_t const end = list.find_first_of(", ", at);
            size_t const length = (end == std::string::npos ? list.size() : end) - at;
            Tune::TuneSet values;
            std::string error;
            if (!Tune::Parse(std::string_view(list).substr(at + TUNE_KEY.size(), length - TUNE_KEY.size()), values,
                             error))
            {
                handler->SendErrorMessage("ROUTE constraint: {}", error);
                return false;
            }
            if (!values.Empty())
                tune = std::make_shared<Tune::TuneSet const>(values);
            tuneGiven = true;
            list.erase(at, length);
        }
        std::shared_ptr<Without::Set const> without;
        bool withoutGiven = false;
        constexpr std::string_view WITHOUT_KEY = "without=";
        if (size_t const at = list.find(WITHOUT_KEY); at != std::string::npos)
        {
            size_t const end = list.find_first_of(", ", at);
            size_t const length = (end == std::string::npos ? list.size() : end) - at;
            Without::Set values;
            std::string error;
            if (!AiObjectContext::ParseWithout(
                    std::string_view(list).substr(at + WITHOUT_KEY.size(), length - WITHOUT_KEY.size()), values, error))
            {
                handler->SendErrorMessage("ROUTE constraint: {}", error);
                return false;
            }
            if (!values.Empty())
                without = std::make_shared<Without::Set const>(std::move(values));
            withoutGiven = true;
            list.erase(at, length);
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
        if (tuneGiven && (!on || !(parsed.set & TestConstraints::TACTICS)))
        {
            handler->SendErrorMessage("ROUTE constraint: tune= goes with the row tactics and on");
            return false;
        }
        if (withoutGiven && (!on || !(parsed.set & TestConstraints::TACTICS)))
        {
            handler->SendErrorMessage("ROUTE constraint: without= goes with the row tactics and on");
            return false;
        }
        if (on && (parsed.set & TestConstraints::TACTICS) && !tacticSet && !tune && !without)
        {
            handler->SendErrorMessage(
                "ROUTE constraint: tactics needs its set: tactics=<name>+<name> ({}), or "
                "settings: tune=<key>:<value>, or without=<action>+kind:<kind>",
                TacticNameList());
            return false;
        }
        std::string const settings = (tune ? " tune " + Tune::Format(*tune) : std::string()) +
                                     (without ? " without " + without->text : std::string());
        PostConstraints(botAI, on ? parsed.set : 0, on ? 0 : parsed.set, on ? tacticSet : 0, std::move(tune),
                        std::move(without));
        handler->PSendSysMessage("ROUTE constraint: {} {}{} {} ordered", target.GetName(),
                                 TestConstraints::Format(parsed.set), settings, std::string(state));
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
            bot->SetSummonPoint(id, 0, *x, *y, *z);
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

    // `playerbots route newborn <bot>` (a test's fixture): the persistent bot is marked as_player and not created, as
    // the level-1 stream saves its characters, and goes on the manager's list as at its login
    static bool HandleRouteNewbornCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        Player* bot = botAI->GetBot();
        if (sRandomPlayerbotMgr.GetPlayerBot(bot->GetGUID()) != bot || !botAI->IsPersistentBot())
        {
            handler->SendErrorMessage("ROUTE newborn: {} is not a persistent bot", bot->GetName());
            return false;
        }
        sRandomPlayerbotMgr.MarkNewborn(bot);
        handler->PSendSysMessage("ROUTE newborn: {} waits for its creation", bot->GetName());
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

    // `playerbots route quest <bot> <id>` (tests): the bot does this quest of its log alone, as the chat command
    // `rpg do quest` orders it, a held planner too, and also a quest listed as impossible (CN.79: the way a case shows
    // that a quest may leave the list); its first order comes with the plan asked here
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

    // `playerbots route errand <bot> [<purpose>]` (tests): one errand trip for the purpose, or for what is due, by the
    // entry real bots use, a held planner too. A bag and the two hearthstone errands need a goal of the planner
    static bool HandleRouteErrandCommand(ChatHandler* handler, PlayerIdentifier target, Optional<std::string> purpose)
    {
        using Planner::Goals::ErrandPurpose;
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        ErrandPurpose errand = ErrandPurpose::None;
        if (purpose)
        {
            for (uint8 i = 1; i < static_cast<uint8>(ErrandPurpose::Count); ++i)
                if (*purpose == Planner::Goals::PurposeWord(static_cast<ErrandPurpose>(i)))
                    errand = static_cast<ErrandPurpose>(i);
            if (errand == ErrandPurpose::None || errand == ErrandPurpose::Bag || Planner::Goals::HearthErrand(errand))
            {
                handler->SendErrorMessage("ROUTE errand: no purpose a command can order: {}", *purpose);
                return false;
            }
        }
        TravelOrder order;
        order.errand = errand;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE errand: {} {} ordered", target.GetName(), purpose ? *purpose : "due");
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
    // remembers that travel-graph node as a failed route order's, with that cause, in the book of failures
    // (FailureBook.h), and writes the GoalStalled row that order's own end writes (Planner::RememberNode).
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

    // `playerbots route forget <bot>` (tests): the bot forgets what failed, the planner's book and travel's record
    // (Planner::ForgetFailures); a typed reset keeps both. The log line is [Route] <bot> forget: applied
    static bool HandleRouteForgetCommand(ChatHandler* handler, PlayerIdentifier target)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        TravelOrder order;
        order.forget = true;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE forget: {} ordered", target.GetName());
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

    // `playerbots route talkflight <bot> <creature entry>` (tests, pathing-4 PF9a): the bot picks the first option of
    // the talk of that creature beside it, which starts a flight (NewRpgInternal::TalkFlightHere: its rows)
    static bool HandleRouteTalkFlightCommand(ChatHandler* handler, PlayerIdentifier target, uint32 entry)
    {
        PlayerbotAI* botAI = GetOnlineBotAI(handler, target);
        if (!botAI)
            return false;
        TravelOrder order;
        order.talkFlight = entry;
        order.postedMs = getMSTime();
        TravelOrders::Post(botAI, std::move(order));
        handler->PSendSysMessage("ROUTE talkflight: {} at {} ordered", target.GetName(), entry);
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
};

void AddPlayerbotsRouteCommandscript() { new playerbots_route_commandscript(); }
