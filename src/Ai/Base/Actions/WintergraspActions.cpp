/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WintergraspActions.h"

#include "BattlefieldMgr.h"
#include "BotMotion.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "MoveSplineInit.h"
#include "PathGenerator.h"
#include "Player.h"
#include "Playerbots.h"
#include "ScriptedGossip.h"
#include "SidePlan.h"
#include "WintergraspSide.h"

namespace
{
using namespace BgSide;

constexpr uint32 GUN_SHOT = 51421;
constexpr float GUN_YARDS = 70.0f;
constexpr float AT_SPOT = 12.0f;
constexpr float WHOLE_FORTRESS = 400.0f;
constexpr float BURNS = 10.0f;  // percent of an engine's health
constexpr uint32 OPENS = 6247;  // the relic's lock
constexpr uint32 GNOMISH_ENGINEER = 30499;
constexpr uint32 GOBLIN_MECHANIC = 30400;

Point At(WorldObject const& object) { return {object.GetPositionX(), object.GetPositionY()}; }

// Each engine's shot that breaks walls, and from how near
struct Shot
{
    uint32 Engine;
    uint32 Spell;
    float Yards;
};
constexpr std::array<Shot, 4> SHOTS = {{{NPC_WINTERGRASP_CATAPULT, 57606, 62.0f},
                                        {NPC_WINTERGRASP_DEMOLISHER, 50896, 62.0f},
                                        {NPC_WINTERGRASP_SIEGE_ENGINE_ALLIANCE, 54109, 12.0f},
                                        {NPC_WINTERGRASP_SIEGE_ENGINE_HORDE, 54109, 12.0f}}};

// The enemy engine with a driver nearest to a unit
Creature* EngineNear(Player const& bot, Unit const& from, float yards)
{
    Creature* nearest = nullptr;
    std::list<Creature*> engines;
    from.GetCreatureListWithEntryInGrid(engines, {Wintergrasp::ENGINES.begin(), Wintergrasp::ENGINES.end()}, yards);
    for (Creature* const engine : engines)
    {
        Player const* const driver = Wintergrasp::DriverOf(engine);
        if (!driver || driver->GetTeamId() == bot.GetTeamId() || from.GetExactDist2d(engine) > yards)
            continue;

        yards = from.GetExactDist2d(engine);
        nearest = engine;
    }

    return nearest;
}

bool Defends(Player const& bot)
{
    Battlefield const* const war = sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG);
    return war && war->GetDefenderTeam() == bot.GetTeamId();
}

// The nearest standing gate or tower that the plan sends engines to: nobody harms a building of their own
GameObject* BuildingNear(Unit const& from, bool defends)
{
    constexpr float reach = 100.0f;
    GameObject* nearest = nullptr;
    auto const look = [&](uint32 entry)
    {
        GameObject* const building = from.FindNearestGameObject(entry, reach);
        if (building && building->GetDestructibleState() != GO_DESTRUCTIBLE_DESTROYED &&
            (!nearest || from.GetExactDist2d(building) < from.GetExactDist2d(nearest)))
            nearest = building;
    };
    if (defends)
        std::ranges::for_each(Wintergrasp::TOWER_OBJECTS, look);
    else
        std::ranges::for_each(Wintergrasp::LINE_OBJECTS, look);

    return nearest;
}
}  // namespace

bool WarTaskAction::isUseful()
{
    // On foot a fight comes first
    return bot->IsAlive() && !bot->InBattleground() && SidePlans::InMatch(bot) &&
           (bot->GetVehicle() || !bot->IsInCombat() || AI_VALUE(std::optional<Task>, "side task"));
}

bool WarTaskAction::Execute(Event /*event*/)
{
    std::optional<Task> const task = AI_VALUE(std::optional<Task>, "side task");
    // Who follows a person has no task, and sits where its person put it
    if (Player* const master = botAI->GetMaster(); !task && master && IsPersonPlayer(master))
        return false;

    if (bot->GetVehicle())
        return Drive(task ? &*task : nullptr);

    if (!task || bot->IsNonMeleeSpellCast(false, false, true))
        return false;

    // One click ends the war
    if (task->Key.Kind == TaskKind::Take && task->Key.Place == Wintergrasp::RELIC)
        return Click(bot->FindNearestGameObject(GO_WINTERGRASP_TITAN_S_RELIC, AT_SPOT), OPENS) ||
               GoTo(task->At, CONTACT_DISTANCE);

    // The core may call a bot fighting that has nobody left to fight
    if (bot->IsInCombat() && AI_VALUE(Unit*, "current target"))
        return false;

    // A crew without its engine has one built first
    if (task->WaitsAt && task->Key.Kind != TaskKind::Crew)
        return GoTo(*task->WaitsAt, AT_SPOT);

    switch (task->Key.Kind)
    {
        case TaskKind::Crew:
            return (!Wintergrasp::HillUnder(*bot) && BoardLeft()) || GoTo(task->At, INTERACTION_DISTANCE) || Build();
        case TaskKind::Gunner:
            return Man(task->At) || GoTo(task->At, AT_SPOT);
        case TaskKind::HuntEngine:
            return Hunt(*task);
        default:
            return GoTo(task->At, AT_SPOT);
    }
}

// An engine without a driver keeps its place among those a side may have, so it is taken before another is built
bool WarTaskAction::BoardLeft()
{
    constexpr float reach = 40.0f;
    std::list<Creature*> engines;
    bot->GetCreatureListWithEntryInGrid(engines, {Wintergrasp::ENGINES.begin(), Wintergrasp::ENGINES.end()}, reach);
    auto const left =
        std::ranges::find_if(engines,
                             [&](Creature const* engine)
                             {
                                 return IsEmpty(engine) && engine->GetHealthPct() >= BURNS &&
                                        Wintergrasp::IsInside(At(*engine)) == Wintergrasp::IsInside(At(*bot));
                             });
    return left != engines.end() && Board(*left);
}

// The engineer builds what the rank allows and seats the one who asked
bool WarTaskAction::Build()
{
    constexpr float beside = 25.0f;
    Creature* const builder =
        bot->FindNearestCreature(bot->GetTeamId() == TEAM_ALLIANCE ? GNOMISH_ENGINEER : GOBLIN_MECHANIC, beside);
    if (!builder)
        return false;

    if (!bot->IsWithinDistInMap(builder, INTERACTION_DISTANCE))
        return MoveTo(builder, INTERACTION_DISTANCE / 2);

    GetOff();
    BotMotion::ForceStop(botAI, *bot);
    WorldPacket hello(CMSG_GOSSIP_HELLO);
    hello << builder->GetGUID();
    bot->GetSession()->HandleGossipHelloOpcode(hello);

    // The demolisher breaks walls from afar and stands more than the catapult, the only one a corporal gets
    uint32 const wish = GOSSIP_ACTION_INFO_DEF + (bot->HasAura(SPELL_LIEUTENANT) ? 1 : 0);
    GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
    for (auto const& [index, item] : menu.GetMenuItems())
    {
        if (item.OptionType != wish)
            continue;

        WorldPacket select(CMSG_GOSSIP_SELECT_OPTION);
        select << builder->GetGUID() << menu.GetMenuId() << index;
        bot->GetSession()->HandleGossipSelectOptionOpcode(select);
        return true;
    }

    return false;
}

bool WarTaskAction::Drive(Task const* task)
{
    Unit* const base = bot->GetVehicleBase();
    if (base->GetEntry() == NPC_WINTERGRASP_TOWER_CANNON)
        return FireGun(task);

    auto const shot = std::ranges::find(SHOTS, base->GetEntry(), &Shot::Engine);
    if (!task || task->Key.Kind != TaskKind::Crew || !task->DriveTo || shot == SHOTS.end())
    {
        bot->ExitVehicle();
        return true;
    }

    // One that burns is left, before it takes its driver with it, and burns down: a wreck keeps the place of a new one
    if (base->GetHealthPct() < BURNS)
    {
        bot->ExitVehicle();
        base->KillSelf();
        return true;
    }

    if (LeavesPlatform(*base))
        return true;

    // Those that are past the muster go on
    if (task->WaitsAt && !Wintergrasp::Detail::IsPast(At(*base), *task->WaitsAt, *task->DriveTo))
    {
        constexpr float stands = 25.0f;
        GoTo(*task->WaitsAt, stands);
        return true;
    }

    GameObject const* const building = BuildingNear(*base, Defends(*bot));
    if (building && base->GetExactDist2d(building) <= shot->Yards + AT_SPOT / 2)
    {
        if (base->isMoving())
            base->StopMoving();

        // Friend and foe crowd before a gate
        constexpr float lob = 1.0f;
        return Shoot(*building, shot->Spell, lob);
    }

    if (building && Straight(At(*base), *task->DriveTo) <= shot->Yards)
        return GoTo(At(*building), shot->Yards);

    return GoTo(*task->DriveTo, AT_SPOT / 2);
}

// An engine is built on a floor of the workshop's own, above the ground the walking map knows, and faces the way out
bool WarTaskAction::LeavesPlatform(Unit& engine)
{
    constexpr float raised = 2.0f;
    constexpr float highest = 14.0f;
    constexpr float wayOut = 25.0f;
    Map const& map = *bot->GetMap();
    float const height = engine.GetPositionZ() - Wintergrasp::FloorAt(map, At(engine));
    // In the river it is the bottom that is far below
    if (height < raised || height > highest || engine.IsInWater())
        return false;

    if (engine.isMoving())
        return true;

    Point const out = {engine.GetPositionX() + wayOut * std::cos(engine.GetOrientation()),
                       engine.GetPositionY() + wayOut * std::sin(engine.GetOrientation())};
    // Up there every search for a way ends without one, and then nothing would move
    Movement::MoveSplineInit roll(&engine);
    roll.MoveTo(out.X, out.Y, Wintergrasp::FloorAt(map, out), false);
    roll.Launch();
    return true;
}

bool WarTaskAction::FireGun(Task const* task)
{
    Unit* const gun = bot->GetVehicleBase();
    if (!task || task->Key.Kind != TaskKind::Gunner)
    {
        bot->ExitVehicle();
        return true;
    }

    Unit* target = EngineNear(*bot, *gun, GUN_YARDS);
    if (!target)
        target = AI_VALUE(Unit*, "enemy player target");

    return target && gun->GetExactDist2d(target) < GUN_YARDS && !gun->GetSpellHistory()->HasCooldown(GUN_SHOT) &&
           botAI->CastVehicleSpell(GUN_SHOT, target);
}

bool WarTaskAction::Man(Point const& guns)
{
    constexpr float sameWall = 60.0f;
    if (Straight(At(*bot), guns) > sameWall)
        return false;

    std::list<Creature*> cannons;
    bot->GetCreatureListWithEntryInGrid(cannons, NPC_WINTERGRASP_TOWER_CANNON, sameWall);
    std::erase_if(cannons, [&](Creature const* cannon) { return !IsEmpty(cannon); });
    if (cannons.empty())
        return false;

    return Board(
        *std::ranges::min_element(cannons, {}, [&](Creature const* cannon) { return bot->GetDistance(cannon); }));
}

bool WarTaskAction::Hunt(Task const& task)
{
    Creature* const engine = EngineNear(*bot, *bot, AT_PLACE);
    if (!engine)
        return GoTo(task.At, AT_SPOT);

    // At it already: the class's own attacks go on
    return AI_VALUE(Unit*, "current target") != engine && Attack(engine);
}

bool WarTaskAction::GoTo(Point const& at, float within)
{
    Unit const* const mover = bot->GetVehicleBase() ? bot->GetVehicleBase() : bot;
    if (Straight(At(*mover), at) <= within)
        return false;

    if (Wintergrasp::Hill const* const hill = bot->GetVehicle() ? nullptr : Wintergrasp::HillUnder(*bot))
        return Hop(hill->Edge, hill->Foot);

    if (std::optional<bool> const passes = PassWall(*mover, at))
        return *passes;

    // A search that ends at its limit costs as much the next time
    constexpr uint32 pause = 3 * IN_MILLISECONDS;
    uint32 const now = getMSTime();
    if (_searchFailedMs && getMSTimeDiff(_searchFailedMs, now) < pause)
        return false;

    std::optional<Wintergrasp::Stop> const stop = _farWalk.Next(At(*mover), at, bot->GetVehicle());
    Point const& to = stop ? stop->At : at;
    bool goes = MoveTo(bot->GetMapId(), to.X, to.Y, stop ? stop->Z : Wintergrasp::FloorAt(*bot->GetMap(), at));
    // In the river MoveTo looks for a way along the bottom, where there is none; the stop's own height is the surface
    if (!goes && stop && refusal == Refusal::NoHeight)
        goes = SwimTo(*stop);

    bool const isLost = !goes && (lastSearch.nodeLimit || (stop && refusal == Refusal::NoHeight));
    _searchFailedMs = isLost ? now : 0;
    if (isLost)
        _farWalk.Lose();

    return goes;
}

bool WarTaskAction::SwimTo(Wintergrasp::Stop const& stop)
{
    PathGenerator path(bot);
    path.CalculatePath(stop.At.X, stop.At.Y, stop.Z);
    // Part of the way will do, as long as it leads nearer
    constexpr float gain = 20.0f;
    G3D::Vector3 const& end = path.GetActualEndPosition();
    if (!(path.GetPathType() & (PATHFIND_NORMAL | PATHFIND_INCOMPLETE)) ||
        Straight({end.x, end.y}, stop.At) > std::max(Straight(At(*bot), stop.At) - gain, 0.0f))
        return false;

    return MoveCounted(bot->GetMapId(), stop.At.X, stop.At.Y, stop.Z, MeshMove::Kind::Other, path);
}

// The walls stop no bot, so it is told: the owners' portals lead in, a jump from the wall leads out, and their engines
// have portals of their own. The others wait for a gate to break
std::optional<bool> WarTaskAction::PassWall(Unit const& mover, Point const& at)
{
    bool const isInside = Wintergrasp::IsInside(At(mover)) || Wintergrasp::IsOnFrontWall(mover);
    // Their engines' portals lead beside the front court, and the walking map knows a way from there through its walls
    Position const* const slope = bot->GetVehicle() && Defends(*bot) ? Wintergrasp::SlopeBeside(At(mover)) : nullptr;
    if (slope && IsGateWhole(mover))
        return MoveTo(bot->GetMapId(), slope->GetPositionX(), slope->GetPositionY(), slope->GetPositionZ());

    if (isInside == (Wintergrasp::IsInside(at) || Wintergrasp::IsAtFrontGuns(at)))
        return {};

    if (!IsGateWhole(mover))
        return {};

    if (!Defends(*bot))
        return isInside ? std::nullopt : std::optional(false);

    if (bot->GetVehicle())
    {
        if (!isInside)
            return {};

        GameObject const* const portal = mover.FindNearestGameObject(Wintergrasp::ENGINE_PORTAL, WHOLE_FORTRESS);
        return portal &&
               MoveTo(bot->GetMapId(), portal->GetPositionX(), portal->GetPositionY(), portal->GetPositionZ());
    }

    if (!isInside)
    {
        GameObject const* const portal = mover.FindNearestGameObject(Wintergrasp::PORTAL, WHOLE_FORTRESS);
        if (!portal)
            return {};

        constexpr float touch = 4.0f;
        if (mover.GetExactDist(portal) > touch)
            return MoveTo(bot->GetMapId(), portal->GetPositionX(), portal->GetPositionY(), portal->GetPositionZ());

        BotMotion::ForceStop(botAI, *bot);
        return Use(*portal);
    }

    // Onto the wall beside the gate and down on its other side
    static Position const top(5152.5f, 2827.0f, 421.9f);
    constexpr float ahead = 22.0f;
    Point const down = {top.GetPositionX() - ahead, top.GetPositionY()};
    return Hop(top, {down.X, down.Y, Wintergrasp::FloorAt(*bot->GetMap(), down)});
}

// The search is wide, and the gate does not change from one step to the next
bool WarTaskAction::IsGateWhole(Unit const& mover)
{
    constexpr uint32 keeps = 2 * IN_MILLISECONDS;
    if (uint32 const now = getMSTime(); !_gateSeenMs || getMSTimeDiff(_gateSeenMs, now) > keeps)
    {
        GameObject const* const gate = mover.FindNearestGameObject(Wintergrasp::LINE_OBJECTS[0], WHOLE_FORTRESS);
        _isGateWhole = gate && gate->GetDestructibleState() != GO_DESTRUCTIBLE_DESTROYED;
        _gateSeenMs = now;
    }

    return _isGateWhole;
}

bool WarTaskAction::Hop(Position const& edge, Position const& down)
{
    constexpr float atEdge = 5.0f;
    constexpr float forward = 10.0f;
    constexpr float up = 5.0f;
    if (bot->GetExactDist(edge) > atEdge)
        return MoveTo(bot->GetMapId(), edge.GetPositionX(), edge.GetPositionY(), edge.GetPositionZ());

    if (!botAI->CanMove())
        return false;

    GetOff();
    bot->GetMotionMaster()->MoveJump(down.GetPositionX(), down.GetPositionY(), down.GetPositionZ(), forward, up);
    BotMotionRules::Order order;
    order.owner = BotMotionRules::Owner::Action;
    order.word = BotMotionRules::Word::Jump;
    order.place = {down.GetPositionX(), down.GetPositionY(), down.GetPositionZ()};
    BotMotion::NoteLaunch(botAI, *bot, order, getName());
    return true;
}
