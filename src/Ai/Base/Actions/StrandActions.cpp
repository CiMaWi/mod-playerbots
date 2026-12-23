/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StrandActions.h"

#include "AiObjectContext.h"
#include "Player.h"
#include "Playerbots.h"
#include "PositionValue.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StrandSide.h"
#include "Transport.h"
#include "Vehicle.h"

namespace
{
using namespace BgSide;

constexpr uint32 OPENS = 21651;  // the cast every banner takes
constexpr uint32 GUN_SHOT = 49872;
constexpr uint32 BOMB = 39213;  // the item one carries
constexpr uint32 HURLS_BOULDER = 52338;
constexpr float GUN_YARDS = 70.0f;
constexpr float AT_SPOT = 12.0f;

Point At(WorldObject const& object) { return {object.GetPositionX(), object.GetPositionY()}; }

bool HasDriver(Creature const* engine)
{
    return engine && engine->IsAlive() && engine->GetVehicleKit() && engine->GetVehicleKit()->IsVehicleInUse();
}

// How near the straight line between two points of a way passes to a spot
float YardsFrom(Point const& spot, G3D::Vector3 const& from, G3D::Vector3 const& to)
{
    float const x = to.x - from.x;
    float const y = to.y - from.y;
    float const square = x * x + y * y;
    float const share =
        square > 0.0f ? std::clamp(((spot.X - from.x) * x + (spot.Y - from.y) * y) / square, 0.0f, 1.0f) : 0.0f;
    return Straight(spot, {from.x + share * x, from.y + share * y});
}

// The enemy engine with a driver nearest to a unit
Creature* EngineNear(BattlegroundSA& strand, Unit const& from, float yards)
{
    Creature* nearest = nullptr;
    for (uint32 number = BG_SA_DEMOLISHER_1; number <= BG_SA_DEMOLISHER_8; ++number)
    {
        Creature* const engine = strand.GetBgMap()->GetCreature(strand.BgCreatures[number]);
        if (!HasDriver(engine) || from.GetExactDist2d(engine) > yards)
            continue;

        yards = from.GetExactDist2d(engine);
        nearest = engine;
    }

    return nearest;
}
}  // namespace

bool StrandTaskAction::isUseful()
{
    Battleground* const bg = bot->GetBattleground();
    BattlegroundSA* const strand = bg ? bg->ToBattlegroundSA() : nullptr;
    if (!strand || bg->GetStatus() != STATUS_IN_PROGRESS || !strand->IsRoundRunning() || !bot->IsAlive())
        return false;

    // On foot a fight comes first; whoever opens the relic goes on with it
    return bot->GetVehicle() || !bot->IsInCombat() || strand->GetAttackers() == bot->GetBgTeamId();
}

bool StrandTaskAction::Execute(Event /*event*/)
{
    BattlegroundSA& strand = *bot->GetBattleground()->ToBattlegroundSA();
    if (LeaveShip(strand))
        return true;

    if (Spell const* const cast = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL); cast && cast->m_spellInfo->Id == OPENS)
        return true;

    std::optional<Task> const task = AI_VALUE(std::optional<Task>, "side task");
    if (bot->GetVehicle())
        return Drive(strand, task ? &*task : nullptr);

    if (!task)
        return false;

    int const place = task->Key.Place;
    bool const isFight = bot->IsInCombat() && place != Strand::RELIC;
    if (isFight)
        return false;

    switch (task->Key.Kind)
    {
        case TaskKind::Take:
        {
            uint32 const number =
                place == Strand::RELIC ? uint32(BG_SA_TITAN_RELIC) : Strand::FLAG_OBJECTS[place - Strand::GRAVEYARD];
            return Click(strand.GetBGObject(number)) || GoTo(strand, task->At, CONTACT_DISTANCE);
        }
        case TaskKind::Crew:
        {
            uint32 const first = BG_SA_DEMOLISHER_1 + (place - Strand::PARK) * Strand::ENGINES_A_PARK;
            return Man(strand, first, first + Strand::ENGINES_A_PARK - 1) || GoTo(strand, task->At, AT_SPOT);
        }
        case TaskKind::Gunner:
            return Man(strand, Strand::GUNS[place][0], Strand::GUNS[place][1]) || GoTo(strand, task->At, AT_SPOT);
        case TaskKind::CarryBomb:
            return CarryBomb(strand, *task);
        case TaskKind::HuntEngine:
            return Hunt(strand, *task);
        default:
            return GoTo(strand, task->At, AT_SPOT);
    }
}

// The attackers wait on two ships. Once theirs has reached the beach they jump off
bool StrandTaskAction::LeaveShip(BattlegroundSA& strand)
{
    if (strand.GetAttackers() != bot->GetBgTeamId())
        return false;

    constexpr float ashore = 90.0f;
    constexpr float atSea = 2000.0f;  // the whole land lies west of it
    static std::array<Position, 2> const beach = {{{1597.6f, -106.3f, 8.9f, 3.78f}, {1606.6f, 50.1f, 7.6f, 2.39f}}};
    Position const& nearer = bot->GetExactDist2d(beach[0]) < bot->GetExactDist2d(beach[1]) ? beach[0] : beach[1];
    // A bot has no client that boards: one its ship left behind goes where the core puts those who come late
    if (!bot->GetTransport())
        return bot->GetPositionX() > atSea &&
               bot->TeleportTo(bot->GetMapId(), nearer.GetPositionX(), nearer.GetPositionY(), nearer.GetPositionZ(),
                               nearer.GetOrientation());

    if (bot->GetExactDist2d(nearer) > ashore)
        return true;

    constexpr float forward = 15.0f;
    constexpr float up = 8.0f;
    bot->GetTransport()->RemovePassenger(bot, true);
    bot->GetMotionMaster()->MoveJump(nearer.GetPositionX(), nearer.GetPositionY(), nearer.GetPositionZ(), forward, up);
    return true;
}

bool StrandTaskAction::Drive(BattlegroundSA& strand, Task const* task)
{
    Unit* const base = bot->GetVehicleBase();
    if (base->GetEntry() == NPC_ANTI_PERSONNAL_CANNON)
    {
        auto const isOfGate = [&](uint32 gun) { return strand.BgCreatures[gun] == base->GetGUID(); };
        if (task && task->Key.Kind == TaskKind::Gunner && std::ranges::any_of(Strand::GUNS[task->Key.Place], isOfGate))
            return FireGun(strand);

        bot->ExitVehicle();
        return true;
    }

    if (!task || task->Key.Kind != TaskKind::Crew || !task->DriveTo || Strand::Burns(*base))
    {
        bot->ExitVehicle();
        return true;
    }

    PositionInfo& siege = context->GetValue<PositionMap&>("position")->Get()["bg siege"];
    constexpr float standsThere = 12.0f;
    if (Straight(At(*base), *task->DriveTo) > standsThere)
    {
        siege.Reset();
        return GoTo(strand, *task->DriveTo, standsThere / 2);
    }

    float least = std::numeric_limits<float>::max();
    GameObject const* gate = nullptr;
    for (int number = 0; number < Strand::GATES; ++number)
    {
        GameObject const* const object = strand.GetBGObject(Strand::GATE_OBJECTS[number]);
        if (!object || Strand::IsBroken(strand, number) || base->GetExactDist2d(object) >= least)
            continue;

        least = base->GetExactDist2d(object);
        gate = object;
    }

    if (!gate)
        return false;

    siege.Set(gate->GetPositionX(), gate->GetPositionY(), gate->GetPositionZ(), gate->GetMapId());
    return botAI->CanCastVehicleSpell(HURLS_BOULDER, nullptr) && botAI->CastVehicleSpell(HURLS_BOULDER, nullptr);
}

bool StrandTaskAction::FireGun(BattlegroundSA& strand)
{
    Unit* const gun = bot->GetVehicleBase();
    Unit* target = EngineNear(strand, *gun, GUN_YARDS);
    if (!target)
        target = AI_VALUE(Unit*, "enemy player target");

    return target && gun->GetExactDist2d(target) < GUN_YARDS && !gun->GetSpellHistory()->HasCooldown(GUN_SHOT) &&
           botAI->CastVehicleSpell(GUN_SHOT, target);
}

// Takes the driver's seat of the nearest empty one of these
bool StrandTaskAction::Man(BattlegroundSA& strand, uint32 first, uint32 last)
{
    Creature* nearest = nullptr;
    constexpr float samePark = 80.0f;
    float least = samePark;
    for (uint32 number = first; number <= last; ++number)
    {
        Creature* const engine = strand.GetBgMap()->GetCreature(strand.BgCreatures[number]);
        if (!engine || !engine->IsAlive() || !engine->IsFriendlyTo(bot) || HasDriver(engine) ||
            Strand::Burns(*engine) || engine->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE) ||
            bot->GetExactDist2d(engine) > least)
            continue;

        least = bot->GetExactDist2d(engine);
        nearest = engine;
    }

    if (!nearest)
        return false;

    if (!bot->IsWithinDistInMap(nearest, INTERACTION_DISTANCE))
        return MoveTo(nearest, INTERACTION_DISTANCE / 2);

    GetOff();
    // What an earlier engine shot at would turn this one away from its target
    context->GetValue<PositionMap&>("position")->Get()["bg siege"].Reset();
    nearest->HandleSpellClick(bot);
    return bot->GetVehicle() != nullptr;
}

bool StrandTaskAction::Hunt(BattlegroundSA& strand, Task const& task)
{
    Creature* const engine = EngineNear(strand, *bot, AT_PLACE);
    if (!engine || Straight(At(*engine), task.At) >= AT_PLACE)
        return GoTo(strand, task.At, AT_SPOT);

    // At it already: the class's own attacks go on
    return AI_VALUE(Unit*, "current target") != engine && Attack(engine);
}

// From the nearest heap that no closed line hides to the foot of the gate
bool StrandTaskAction::CarryBomb(BattlegroundSA& strand, Task const& task)
{
    constexpr float atGate = 8.0f;
    Point const gate = Strand::ObjectAt(Strand::GATE_OBJECTS[task.Key.Place]);
    if (Item* const bomb = bot->GetItemByEntry(BOMB))
    {
        if (GoTo(strand, gate, atGate))
            return true;

        if (Straight(At(*bot), gate) > atGate + CONTACT_DISTANCE || !bot->IsStopped())
            return false;

        GetOff();
        SpellCastTargets targets;
        targets.SetUnitTarget(bot);
        bot->CastItemUseSpell(bomb, targets, 1, 0);
        return true;
    }

    // West of a line of gates lies what it hides
    size_t line = 0;
    while (line < Strand::LINES.size() && (Strand::IsBroken(strand, Strand::LINES[line].first) ||
                                           Strand::IsBroken(strand, Strand::LINES[line].second)))
        ++line;

    constexpr std::array<float, 4> hides = {1450.0f, 1250.0f, 1060.0f, 890.0f};
    GameObject* nearest = nullptr;
    float least = std::numeric_limits<float>::max();
    for (uint32 number = BG_SA_BOMB; number < BG_SA_MAXOBJ; ++number)
    {
        GameObject* const heap = bot->GetMap()->GetGameObject(strand.BgObjects[number]);
        if (!heap || !heap->isSpawned() || (line < hides.size() && heap->GetPositionX() < hides[line]) ||
            bot->GetExactDist2d(heap) + heap->GetExactDist2d(gate.X, gate.Y) >= least)
            continue;

        least = bot->GetExactDist2d(heap) + heap->GetExactDist2d(gate.X, gate.Y);
        nearest = heap;
    }

    if (!nearest)
        return GoTo(strand, task.At, atGate);

    if (!bot->IsWithinDistInMap(nearest, INTERACTION_DISTANCE))
        return GoTo(strand, At(*nearest), CONTACT_DISTANCE);

    GetOff();
    WorldPacket packet(CMSG_GAMEOBJ_USE);
    packet << nearest->GetGUID();
    bot->GetSession()->HandleGameObjectUseOpcode(packet);
    return true;
}

void StrandTaskAction::GetOff()
{
    if (bot->IsMounted())
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);

    if (bot->IsInDisallowedMountForm())
        bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
}

// The relic hangs high above the floor, so its own box says who reaches it
bool StrandTaskAction::Click(GameObject* object)
{
    if (!object || !object->isSpawned() || object->HasGameObjectFlag(GO_FLAG_NOT_SELECTABLE) ||
        !object->IsWithinDistInMap(bot))
        return false;

    GetOff();
    bot->StopMoving();
    Spell* const spell = new Spell(bot, sSpellMgr->GetSpellInfo(OPENS), TRIGGERED_NONE);
    spell->m_targets.SetGOTarget(object);
    if (spell->prepare(&spell->m_targets) != SPELL_CAST_OK)
        return false;

    botAI->WaitForSpellCast(spell);
    return true;
}

// Nothing stops a bot at a closed gate: its way leads through a broken one of each line that lies between
bool StrandTaskAction::GoTo(BattlegroundSA& strand, Point const& at, float near)
{
    Unit const* const mover = bot->GetVehicleBase() ? bot->GetVehicleBase() : bot;
    if (Straight(At(*mover), at) <= near)
        return false;

    constexpr uint32 holdsMs = 1000;
    uint32 const now = getMSTime();
    if (now >= _wayUntilMs || Straight(_wayTo, at) > 0.0f)
    {
        _wayTo = at;
        _wayBy = ThroughGates(strand, *mover, at);
        _wayUntilMs = now + holdsMs;
    }

    return MoveTo(bot->GetMapId(), _wayBy.X, _wayBy.Y, Strand::FloorAt(*bot->GetMap(), _wayBy));
}

Point StrandTaskAction::ThroughGates(BattlegroundSA& strand, Unit const& mover, Point const& at)
{
    auto const isHalfOpen = [&](std::pair<int, int> const& line)
    { return Strand::IsBroken(strand, line.first) != Strand::IsBroken(strand, line.second); };
    if (std::ranges::none_of(Strand::LINES, isHalfOpen))
        return at;

    PathGenerator path(&mover);
    path.CalculatePath(at.X, at.Y, Strand::FloorAt(*bot->GetMap(), at));
    constexpr float through = 12.0f;
    for (auto const& [first, second] : Strand::LINES)
    {
        if (first == second || Strand::IsBroken(strand, first) == Strand::IsBroken(strand, second))
            continue;

        int const whole = Strand::IsBroken(strand, first) ? second : first;
        Point const closed = Strand::ObjectAt(Strand::GATE_OBJECTS[whole]);
        Movement::PointsArray const& points = path.GetPath();
        bool isInTheWay = false;
        for (size_t step = 1; step < points.size(); ++step)
            isInTheWay |= YardsFrom(closed, points[step - 1], points[step]) < through;

        Point const open = Strand::ObjectAt(Strand::GATE_OBJECTS[whole == first ? second : first]);
        if (isInTheWay && Straight(At(mover), open) > through)
            return open;
    }

    return at;
}
