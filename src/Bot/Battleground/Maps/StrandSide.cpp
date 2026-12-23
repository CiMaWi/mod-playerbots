/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "StrandSide.h"

#include <limits>

#include "MapSide.h"
#include "Vehicle.h"

namespace
{
using namespace BgSide;

constexpr Point DEFENDERS = {1209.7f, -65.16f};
constexpr Point BEACH = {1600.4f, -106.3f};
// An Alliance banner's entry is the one of the core's list, the Horde's is one less
constexpr uint32 HORDE_BANNER = 1;

// A gate faces those who attack it
Strand::Gate GateOf(Battleground& bg, int number)
{
    constexpr float enginesStand = 45.0f;
    constexpr float attackersGather = 105.0f;
    constexpr float defendersWait = 25.0f;
    uint32 const object = Strand::GATE_OBJECTS[number];
    float const faces = BG_SA_ObjSpawnlocs[object][3];
    auto const from = [&](float yards)
    {
        Point const at = Strand::ObjectAt(object);
        return Point{at.X + yards * std::cos(faces), at.Y + yards * std::sin(faces)};
    };
    Strand::Gate gate;
    gate.At = Strand::ObjectAt(object);
    gate.Outside = from(attackersGather);
    gate.Before = from(enginesStand);
    gate.Behind = from(-defendersWait);
    if (number < static_cast<int>(Strand::GUNS.size()))
    {
        for (uint32 const gun : Strand::GUNS[number])
        {
            Creature const* const cannon = bg.GetBgMap()->GetCreature(bg.BgCreatures[gun]);
            if (!cannon || !cannon->IsAlive())
                continue;

            gate.Guns = Strand::CreatureAt(gun);
            ++gate.GunsLeft;
        }
    }

    if (Strand::IsBroken(bg, number))
        gate.State = Strand::GateState::Broken;
    else if (bg.GetBGObject(object)->GetDestructibleState() == GO_DESTRUCTIBLE_DAMAGED)
        gate.State = Strand::GateState::Damaged;

    return gate;
}

class StrandSide : public BattlegroundSide
{
public:
    StrandSide() : BattlegroundSide(MapRules()) {}

    bool Watch(Battleground const& bg, uint32 nowMs) override
    {
        BattlegroundSA const& match = *bg.ToBattlegroundSA();
        bool const isNew = _attackers != match.GetAttackers() || _runs != match.IsRoundRunning();
        _attackers = match.GetAttackers();
        _runs = match.IsRoundRunning();
        if (isNew)
        {
            _gatherings = {};
            _sinceMs = nowMs;
        }

        return isNew;
    }

    Aim Read(Battleground& bg, TeamId team, SideState& state) const override
    {
        BattlegroundSA const& match = *bg.ToBattlegroundSA();
        Strand::Field field;
        field.Attack = match.GetAttackers() == team;
        field.Runs = match.IsRoundRunning();
        field.SecondsLeft = static_cast<float>(match.GetRoundTimeLeft().count()) / SECOND_MS;
        state.Home = field.Attack ? BEACH : DEFENDERS;
        for (int number = 0; number < Strand::GATES; ++number)
            field.Gates[number] = GateOf(bg, number);

        for (int number = 0; number < Strand::GRAVEYARDS; ++number)
        {
            uint32 const flag = Strand::FLAG_OBJECTS[number];
            GameObject const* const banner = bg.GetBGObject(flag);
            bool const isHorde = banner && banner->GetEntry() + HORDE_BANNER == BG_SA_ObjEntries[flag];
            field.Graveyards[number] = {Strand::ObjectAt(flag), banner && isHorde == (team == TEAM_HORDE)};
        }

        for (int number = 0; number < Strand::PARKS; ++number)
        {
            uint32 const first = BG_SA_DEMOLISHER_1 + number * Strand::ENGINES_A_PARK;
            field.Parks[number].At = Strand::CreatureAt(first);
            for (uint32 engine = first; engine < first + Strand::ENGINES_A_PARK; ++engine)
                Count(bg, engine, field.Attack, field.Parks[number], field.TheirEngines);
        }

        // A hard start for a test: as if the first engines were lost at once
        uint8 const variant = _rules[team].Variant;
        constexpr uint32 enginesBackMs = 75000;
        if (variant >= HARD_START && state.NowMs - _sinceMs < enginesBackMs)
        {
            for (Strand::Park& park : field.Parks)
                park.Waiting = 0;
        }

        field.Relic = Strand::ObjectAt(BG_SA_TITAN_RELIC);
        state.Named.push_back({Strand::RELIC, field.Relic, field.Attack ? Side::Them : Side::Us});
        // The defenders are let out before the attackers land
        if (field.Runs || !field.Attack)
            state.Extra = Strand::Tasks(state, field, NumbersOf(variant % HARD_START), _gatherings[team]);

        return {};
    }

    std::vector<Landmark> Landmarks(TeamId /*team*/) const override
    {
        return {{"bg_place_green_gate", "green gate", Strand::ObjectAt(BG_SA_GREEN_GATE)},
                {"bg_place_blue_gate", "blue gate", Strand::ObjectAt(BG_SA_BLUE_GATE)},
                {"bg_place_purple_gate", "purple gate", Strand::ObjectAt(BG_SA_PURPLE_GATE)},
                {"bg_place_red_gate", "red gate", Strand::ObjectAt(BG_SA_RED_GATE)},
                {"bg_place_yellow_gate", "yellow gate", Strand::ObjectAt(BG_SA_YELLOW_GATE)},
                {"bg_place_relic", "relic", Strand::ObjectAt(BG_SA_TITAN_RELIC)}};
    }

private:
    static constexpr uint8 HARD_START = 100;

    // The last digit changes the defence, the one before it the attack
    static Strand::Rules NumbersOf(uint8 variant)
    {
        Strand::Rules rules;
        int const defence = variant % 10;
        int const attack = variant / 10;
        // As it was before: whoever is no hunter waits behind the gate, and nobody for the others
        if (defence == 1)
        {
            rules.SalliesOut = false;
            rules.SallyHands = 0;
        }
        else if (defence == 2 || defence == 3)
            rules.HunterShare = defence - 1;
        else if (defence == 4 || defence == 5)
            rules.Gunners = 5 - defence;
        else if (defence == 6 || defence == 7)
            rules.SallyHands = defence == 6 ? 6 : 12;
        else if (defence == 8)
            rules.SallyWaitsMs = std::numeric_limits<uint32_t>::max();

        if (attack == 1 || attack == 2)
            rules.GraveyardHands = (attack - 1) * 2;
        else if (attack == 3)
            rules.SecondLaneHands = 0;
        else if (attack == 4)
            rules.CompanyHands = 10;
        // As it was before: each goes at once, and all on one lane
        else if (attack == 5)
        {
            rules.CompanyHands = 0;
            rules.SecondLaneHands = 0;
        }
        // Bombs alone
        else if (attack == 6)
            rules.CrewHands = 0;
        else if (attack == 7)
            rules.EngineWaitsMs = 75000;

        return rules;
    }

    static void Count(Battleground& bg, uint32 number, bool isOurs, Strand::Park& park, std::vector<Point>& theirs)
    {
        // GetBGCreature reports every engine that is not built yet as an error
        Creature const* const engine = bg.GetBgMap()->GetCreature(bg.BgCreatures[number]);
        if (!engine || !engine->IsAlive() || !engine->GetVehicleKit() || engine->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
            return;

        Point const at = {engine->GetPositionX(), engine->GetPositionY()};
        constexpr float stillThere = 60.0f;
        bool const isDriven = engine->GetVehicleKit()->IsVehicleInUse();
        if (isOurs)
            park.Waiting += !isDriven && !Strand::Burns(*engine) && Straight(at, park.At) < stillThere;
        else if (isDriven)
            theirs.push_back(at);
    }

    TeamId _attackers = TEAM_NEUTRAL;
    bool _runs = false;
    uint32 _sinceMs = 0;  // the round runs, or waits for its start
    mutable std::array<Strand::Gatherings, PVP_TEAMS_COUNT> _gatherings;
};
}  // namespace

std::unique_ptr<MapSide> MakeStrandSide() { return std::make_unique<StrandSide>(); }
