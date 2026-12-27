/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StrandActions.h"

#include "AiObjectContext.h"
#include "BotMotion.h"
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

constexpr uint32 OPENS = 21651;       // the cast every banner takes
constexpr uint32 OPENS_RELIC = 6247;  // its lock is of another kind: opened at a touch
constexpr uint32 GUN_SHOT = 49872;
constexpr uint32 BOMB = 39213;  // the item one carries
constexpr uint32 LAID_BOMB = 190752;
constexpr uint32 TAKES_FUSE_OUT = 1843;  // what a click on a laid one casts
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
    if (!strand || !bot->IsAlive())
        return false;

    // The defenders take up their places while the attackers are still at sea
    bool const isAttacker = strand->GetAttackers() == bot->GetBgTeamId();
    bool const isRunning = bg->GetStatus() == STATUS_IN_PROGRESS && strand->IsRoundRunning();
    if (!isRunning && (isAttacker || bg->GetStatus() == STATUS_WAIT_LEAVE))
        return false;

    // Reading the task is also how the bot's side hears whom it sees, in a fight above all
    AI_VALUE(std::optional<Task>, "side task");

    // On foot a fight comes first; whoever opens the relic goes on with it, and a laid charge does not wait
    return bot->GetVehicle() || !bot->IsInCombat() || isAttacker || LaidCharge(*strand);
}

bool StrandTaskAction::Execute(Event /*event*/)
{
    BattlegroundSA& strand = *bot->GetBattleground()->ToBattlegroundSA();
    if (LeaveShip(strand))
        return true;

    if (Spell const* const cast = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        cast && (cast->m_spellInfo->Id == OPENS || cast->m_spellInfo->Id == TAKES_FUSE_OUT))
        return true;

    std::optional<Task> const task = AI_VALUE(std::optional<Task>, "side task");
    if (bot->GetVehicle())
        return Drive(strand, task ? &*task : nullptr);

    if (GameObject* const charge = LaidCharge(strand))
        return Click(charge, TAKES_FUSE_OUT) || GoTo(strand, At(*charge), CONTACT_DISTANCE);

    if (!task)
        return false;

    int const place = task->Key.Place;
    bool const isFight = bot->IsInCombat() && place != Strand::RELIC;
    if (isFight)
        return false;

    if (task->WaitsAt)
        return GoTo(strand, *task->WaitsAt, AT_SPOT);

    switch (task->Key.Kind)
    {
        case TaskKind::Take:
        {
            // A person may name any spot
            bool const isBanner = place >= Strand::GRAVEYARD && place < Strand::PARK;
            if (!isBanner && place != Strand::RELIC)
                return GoTo(strand, task->At, AT_SPOT);

            uint32 const number =
                isBanner ? Strand::FLAG_OBJECTS[place - Strand::GRAVEYARD] : uint32(BG_SA_TITAN_RELIC);
            return Click(strand.GetBGObject(number), isBanner ? OPENS : OPENS_RELIC) ||
                   GoTo(strand, task->At, CONTACT_DISTANCE);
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
    BotMotionRules::Order order;
    order.owner = BotMotionRules::Owner::Action;
    order.word = BotMotionRules::Word::Jump;
    order.place = {nearer.GetPositionX(), nearer.GetPositionY(), nearer.GetPositionZ()};
    BotMotion::NoteLaunch(botAI, *bot, order, getName());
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

    // It is driven to its end: the driver gets out of it alive, and a new one comes only for one that is destroyed
    if (!task || task->Key.Kind != TaskKind::Crew || !task->DriveTo)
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

    return Shoot(*gate, HURLS_BOULDER);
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
        if (!IsEmpty(engine) || bot->GetExactDist2d(engine) > least)
            continue;

        least = bot->GetExactDist2d(engine);
        nearest = engine;
    }

    if (!nearest)
        return false;

    return Board(nearest);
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

    return Use(*nearest);
}

// One laid by the attackers that this bot should make harmless. A blow breaks off the cast, so who is attacked fights
GameObject* StrandTaskAction::LaidCharge(BattlegroundSA& strand)
{
    if (strand.GetAttackers() == bot->GetBgTeamId() || !strand.IsRoundRunning() || bot->GetVehicle())
        return nullptr;

    constexpr float sees = 45.0f;
    constexpr uint32 looksEveryMs = 500;
    uint32 const now = getMSTime();
    GameObject* charge = _charge ? bot->GetMap()->GetGameObject(_charge) : nullptr;
    if (!charge && getMSTimeDiff(_lookedMs, now) >= looksEveryMs)
    {
        _lookedMs = now;
        charge = bot->FindNearestGameObject(LAID_BOMB, sees);
        if (charge && !bot->IsWithinLOSInMap(charge))
            charge = nullptr;

        _chargeSinceMs = now;
    }

    _charge = charge ? charge->GetGUID() : ObjectGuid::Empty;
    if (!charge || charge->getLootState() == GO_JUST_DEACTIVATED || !bot->getAttackers().empty())
        return nullptr;

    float const yards = bot->GetExactDist2d(charge);
    auto const isNearer = [&](auto const& entry)
    {
        Player const* const mate = entry.second;
        return mate != bot && mate->GetBgTeamId() == bot->GetBgTeamId() && mate->IsAlive() && !mate->GetVehicle() &&
               mate->getAttackers().empty() && mate->GetExactDist2d(charge) < yards;
    };
    int const nearer = static_cast<int>(std::ranges::count_if(strand.GetPlayers(), isNearer));
    float const seenSeconds = static_cast<float>(getMSTimeDiff(_chargeSinceMs, now)) / IN_MILLISECONDS;
    return Strand::TakesFuse(yards, seenSeconds, nearer) ? charge : nullptr;
}

// Nothing stops a bot at a closed gate: its way leads through a broken one of each line that lies between
bool StrandTaskAction::GoTo(BattlegroundSA& strand, Point const& at, float within)
{
    Unit const* const mover = bot->GetVehicleBase() ? bot->GetVehicleBase() : bot;
    if (Straight(At(*mover), at) <= within)
        return false;

    constexpr uint32 holdsMs = 1000;
    uint32 const now = getMSTime();
    if (_wayMadeMs == 0 || getMSTimeDiff(_wayMadeMs, now) >= holdsMs || Straight(_wayTo, at) > 0.0f)
    {
        _wayTo = at;
        _wayBy = ThroughGates(strand, *mover, at);
        _wayMadeMs = now;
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
