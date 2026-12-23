/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WarTest.h"

#include <algorithm>
#include <array>
#include <random>
#include <utility>
#include <vector>

#include "AiFactory.h"
#include "BattlefieldMgr.h"
#include "BattlefieldWG.h"
#include "Chat.h"
#include "NaturalTrace.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Playerbots.h"
#include "PvpTestUtil.h"
#include "SidePlan.h"
#include "StringConvert.h"
#include "WintergraspSide.h"

using namespace PvpTestUtil;

namespace
{
constexpr char const* USAGE =
    "Usage: .playerbots pvptest war start <bots of each side> [defender=alliance|horde] [minutes=<n>] [seed=<n>] "
    "[planA=off|<rule>:<n>,..] [planB=..] (A: the Alliance)";
constexpr char const* TRACE = "war";

Battlefield* War() { return sBattlefieldMgr->GetBattlefieldByBattleId(BATTLEFIELD_BATTLEID_WG); }

std::string_view NameOf(TeamId team)
{
    return team == TEAM_ALLIANCE ? "alliance" : team == TEAM_HORDE ? "horde" : "nobody";
}

// How many of each side stand near which spot
std::string WhereTheyAre(Battlefield const& war)
{
    using BgSide::Point;
    struct Spot
    {
        std::string_view Name;
        Point At;
    };
    static constexpr std::array<Spot, 12> spots = {{{"ne", {4949, 2432}},
                                                    {"nw", {4949, 3342}},
                                                    {"se", {4398, 2356}},
                                                    {"sw", {4391, 3304}},
                                                    {"gate", {5118, 2841}},
                                                    {"court", {5220, 2841}},
                                                    {"inner", {5320, 2841}},
                                                    {"relic", {5440, 2841}},
                                                    {"keepshop", {5392, 2708}},
                                                    {"tower_w", {4557, 3624}},
                                                    {"tower_s", {4398, 2822}},
                                                    {"tower_e", {4459, 1944}}}};
    constexpr float nearby = 90.0f;
    std::array<std::array<uint32, PVP_TEAMS_COUNT>, spots.size() + 1> counts = {};
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        for (ObjectGuid const& guid : war.GetPlayersInWarSet(team))
        {
            Player const* const player = ObjectAccessor::FindPlayer(guid);
            if (!player || !player->IsAlive())
                continue;

            Point const at = {player->GetPositionX(), player->GetPositionY()};
            auto const nearest =
                std::ranges::min_element(spots, {}, [&](Spot const& spot) { return BgSide::Straight(spot.At, at); });
            size_t const index = BgSide::Straight(nearest->At, at) < nearby
                                     ? static_cast<size_t>(nearest - spots.begin())
                                     : spots.size();
            ++counts[index][team];
        }
    }

    std::string text;
    for (size_t index = 0; index < counts.size(); ++index)
        if (counts[index][TEAM_ALLIANCE] + counts[index][TEAM_HORDE])
            text += Acore::StringFormat(" {} {}:{}", index < spots.size() ? spots[index].Name : "way",
                                        counts[index][TEAM_ALLIANCE], counts[index][TEAM_HORDE]);

    return text;
}

// The health of the lines before the relic, in percent
std::string LinesOf(Battlefield const& war)
{
    constexpr float wholeField = 2500.0f;
    std::string text;
    for (ObjectGuid const& guid : war.GetPlayersInWarSet(war.GetAttackerTeam()))
    {
        Player const* const player = ObjectAccessor::FindPlayer(guid);
        if (!player)
            continue;

        for (uint32 const entry : BgSide::Wintergrasp::LINE_OBJECTS)
        {
            GameObject const* const building = player->FindNearestGameObject(entry, wholeField);
            auto const* const value = building ? building->GetGOValue() : nullptr;
            text += value && value->Building.MaxHealth
                        ? Acore::StringFormat(" {}%", value->Building.Health * 100 / value->Building.MaxHealth)
                        : " ?";
        }
        break;
    }

    return text;
}

// The engines nobody drives, which still count among those a side may have
std::string LeftEnginesOf(Battlefield const& war)
{
    constexpr float wholeField = 2500.0f;
    Player* eye = nullptr;
    for (ObjectGuid const& guid : war.GetPlayersInWarSet(war.GetAttackerTeam()))
        if (eye = ObjectAccessor::FindPlayer(guid); eye)
            break;

    std::string text;
    if (!eye)
        return text;

    std::list<Creature*> engines;
    eye->GetCreatureListWithEntryInGrid(
        engines, {BgSide::Wintergrasp::ENGINES.begin(), BgSide::Wintergrasp::ENGINES.end()}, wholeField);
    for (Creature const* const engine : engines)
        if (!BgSide::Wintergrasp::DriverOf(engine))
            text += Acore::StringFormat(" left {} {:.0f},{:.0f},{:.0f} hp {:.0f}{};", engine->GetEntry(),
                                        engine->GetPositionX(), engine->GetPositionY(), engine->GetPositionZ(),
                                        engine->GetHealthPct(), engine->IsAlive() ? "" : " dead");

    return text;
}

// Each engine with a driver: whose, which, where, how high above the ground the walking map knows, its health and
// how it moves
std::string EnginesOf(Battlefield const& war)
{
    std::string text;
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        for (ObjectGuid const& guid : war.GetPlayersInWarSet(team))
        {
            Player const* const player = ObjectAccessor::FindPlayer(guid);
            Unit* const engine = player ? player->GetVehicleBase() : nullptr;
            if (!BgSide::Wintergrasp::IsEngine(engine) || BgSide::Wintergrasp::DriverOf(engine) != player)
                continue;

            float const floor =
                BgSide::Wintergrasp::FloorAt(*engine->GetMap(), {engine->GetPositionX(), engine->GetPositionY()});
            text += Acore::StringFormat(" {} {} {:.0f},{:.0f},{:.0f} {:.1f} hp {:.0f} {}{};",
                                        team == TEAM_ALLIANCE ? 'A' : 'H', engine->GetEntry(), engine->GetPositionX(),
                                        engine->GetPositionY(), engine->GetPositionZ(), engine->GetPositionZ() - floor,
                                        engine->GetHealthPct(), engine->isMoving() ? "moves" : "stands",
                                        engine->HasUnitState(UNIT_STATE_NOT_MOVE) ? " held" : "");
        }
    }

    return text;
}

// Two sides of the same classes and specs, as far as there are any: a seed draws other bots, so that the result does
// not hang on one team
std::array<std::vector<Player*>, PVP_TEAMS_COUNT> Fighters(size_t number, uint32 seed, uint32 zone)
{
    // Random bots of the level cap that do nothing else
    std::array<std::vector<Player*>, PVP_TEAMS_COUNT> idle;
    {
        std::shared_lock<std::shared_mutex> const lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
        {
            std::string error;
            if (player->IsInWorld() && player->IsAlive() && !player->InBattleground() && !player->IsBeingTeleported() &&
                CheckBot(player->GetGUID(), {}, error))
                idle[player->GetTeamId()].push_back(player);
        }
    }

    std::mt19937 dice(seed);
    auto const isThere = [&](Player const* player) { return player->GetZoneId() == zone; };
    for (std::vector<Player*>& side : idle)
    {
        std::ranges::sort(side, {}, [](Player const* player) { return player->GetGUID().GetCounter(); });
        std::ranges::shuffle(side, dice);
        // The war invites who is in its zone in any case
        std::ranges::stable_partition(side, isThere);
    }

    std::array<std::vector<Player*>, PVP_TEAMS_COUNT> fighters;
    auto const take = [&](TeamId team, std::vector<Player*>::iterator which)
    {
        fighters[team].push_back(*which);
        idle[team].erase(which);
    };
    auto const kindOf = [](Player* player)
    { return std::pair(player->getClass(), AiFactory::GetPlayerSpecTab(player)); };
    auto const pairUp = [&](TeamId team, bool onlyThere)
    {
        TeamId const other = team == TEAM_ALLIANCE ? TEAM_HORDE : TEAM_ALLIANCE;
        for (Player* const player : std::vector<Player*>(idle[team]))
        {
            if (fighters[team].size() >= number || (onlyThere && !isThere(player)))
                return;

            auto const like = std::ranges::find(idle[other], kindOf(player), kindOf);
            if (like == idle[other].end())
                continue;

            take(other, like);
            take(team, std::ranges::find(idle[team], player));
        }
    };
    pairUp(TEAM_ALLIANCE, true);
    pairUp(TEAM_HORDE, true);
    pairUp(TEAM_ALLIANCE, false);
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
        while (fighters[team].size() < number && !idle[team].empty())
            take(team, idle[team].begin());

    return fighters;
}
}  // namespace

bool WarTest::HandleStartCommand(ChatHandler* handler, char const* args)
{
    Battlefield* const war = War();
    if (!CheckEnabled(handler))
        return false;

    if (!war || !war->IsEnabled())
        return CommandFail(handler, "Wintergrasp is off (Wintergrasp.Enable)");

    if (war->IsWarTime())
        return CommandFail(handler, "The war runs (.playerbots pvptest war status | stop)");

    std::vector<std::string> const tokens = Tokenize(args ? args : "");
    std::optional<uint32> const number = tokens.empty() ? std::nullopt : Acore::StringTo<uint32>(tokens.front());
    if (!number || !*number)
        return CommandFail(handler, USAGE);

    std::array<std::string, PVP_TEAMS_COUNT> plans;
    uint32 minutes = 0;
    uint32 seed = 1;
    TeamId defender = war->GetDefenderTeam();
    for (size_t index = 1; index < tokens.size(); ++index)
    {
        size_t const equals = tokens[index].find('=');
        std::string const key = ToLower(tokens[index].substr(0, equals));
        std::string const value = equals == std::string::npos ? "" : ToLower(tokens[index].substr(equals + 1));
        if (key == "defender" && (value == "alliance" || value == "horde"))
            defender = value == "alliance" ? TEAM_ALLIANCE : TEAM_HORDE;
        else if (key == "minutes" && Acore::StringTo<uint32>(value))
            minutes = *Acore::StringTo<uint32>(value);
        else if (key == "seed" && Acore::StringTo<uint32>(value))
            seed = *Acore::StringTo<uint32>(value);
        else if ((key == "plana" || key == "planb") && SidePlans::IsOrder(value))
            plans[key == "plana" ? TEAM_ALLIANCE : TEAM_HORDE] = value;
        else
            return CommandFail(handler, USAGE);
    }

    // Only a lost war gives the fortress with all that belongs to it to the other side
    if (defender != war->GetDefenderTeam())
    {
        war->StartBattle();
        war->EndBattle(false);
    }

    NaturalTrace::EndMatch(TRACE);
    war->StartBattle();
    if (minutes)
        war->SetTimer(minutes * MINUTE * IN_MILLISECONDS);

    std::array<std::vector<Player*>, PVP_TEAMS_COUNT> const fighters = Fighters(*number, seed, AREA_WINTERGRASP);
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        if (!plans[team].empty())
            SidePlans::Order(*war, team, plans[team]);

        for (Player* const player : fighters[team])
        {
            war->InvitePlayerToWar(player);
            war->PlayerAcceptInviteToWar(player);
            // Written only where the server allows traces
            NaturalTrace::Begin(player, TRACE, team == TEAM_ALLIANCE ? 'A' : 'B', "harness");
        }

        handler->PSendSysMessage("PVPTEST war: {} {} bots sent, defender {}", fighters[team].size(), NameOf(team),
                                 NameOf(war->GetDefenderTeam()));
    }

    return true;
}

bool WarTest::HandleBreakCommand(ChatHandler* handler, char const* args)
{
    using namespace BgSide;
    Battlefield* const war = War();
    if (!CheckEnabled(handler))
        return false;

    std::optional<uint32> const lines = Acore::StringTo<uint32>(args ? args : "");
    if (!war || !war->IsWarTime() || !lines || *lines > Wintergrasp::LINES)
        return CommandFail(handler, "Usage, while the war runs: .playerbots pvptest war break <0 to 3 lines>");

    Player* attacker = nullptr;
    std::vector<Player*> fighters;
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        for (ObjectGuid const& guid : war->GetPlayersInWarSet(team))
        {
            Player* const player = ObjectAccessor::FindPlayer(guid);
            if (!player || !player->IsAlive())
                continue;

            player->RemoveAurasDueToSpell(SPELL_RECRUIT);
            player->RemoveAurasDueToSpell(SPELL_CORPORAL);
            player->CastSpell(player, SPELL_LIEUTENANT, true);
            attacker = team == war->GetAttackerTeam() ? player : attacker;
            fighters.push_back(player);
        }
    }

    constexpr float wholeField = 2500.0f;
    constexpr int32 all = -100000000;
    uint32 broken = 0;
    for (uint32 line = 0; attacker && line < *lines; ++line)
    {
        // Not everyone stands where the building is known
        GameObject* building = nullptr;
        for (Player const* const player : fighters)
            if (building = player->FindNearestGameObject(Wintergrasp::LINE_OBJECTS[line], wholeField); building)
                break;

        if (!building)
            continue;

        building->ModifyHealth(all, attacker);
        ++broken;
    }

    handler->PSendSysMessage("PVPTEST war: {} lines broken, all ranked", broken);
    return broken == *lines;
}

bool WarTest::HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    using namespace BgSide;
    BattlefieldWG* const war = dynamic_cast<BattlefieldWG*>(War());
    if (!war)
        return CommandFail(handler, "Wintergrasp is off (Wintergrasp.Enable)");

    if (!war->IsWarTime())
        NaturalTrace::EndMatch(TRACE);

    WorldPackets::WorldState::InitWorldStates signs;
    war->FillInitialWorldStates(signs);
    auto const sign = [&](uint32 state)
    {
        auto const it = std::ranges::find(signs.Worldstates, static_cast<int32>(state),
                                          &WorldPackets::WorldState::InitWorldStates::WorldStateInfo::VariableID);
        return it == signs.Worldstates.end() ? 0 : it->Value;
    };
    auto const buildings = [&](auto const& entries)
    {
        std::string text;
        for (uint32 const entry : entries)
            text +=
                std::to_string(sign(
                    std::ranges::find(WGGameObjectBuilding, entry, &WintergraspBuildingSpawnData::entry)->WorldState)) +
                " ";

        return text;
    };
    std::string workshops;
    for (uint32 const state : {WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_NE, WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_NW,
                               WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_SE, WORLD_STATE_BATTLEFIELD_WG_WORKSHOP_SW})
        workshops += std::to_string(sign(state)) + " ";

    std::array<uint32, PVP_TEAMS_COUNT> dead = {};
    std::array<uint32, PVP_TEAMS_COUNT> ranked = {};
    for (TeamId const team : {TEAM_ALLIANCE, TEAM_HORDE})
    {
        for (ObjectGuid const& guid : war->GetPlayersInWarSet(team))
        {
            Player const* const player = ObjectAccessor::FindPlayer(guid);
            dead[team] += player && !player->IsAlive();
            ranked[team] += player && (player->HasAura(SPELL_CORPORAL) || player->HasAura(SPELL_LIEUTENANT));
        }
    }

    // 1 to 3 nobody's, 4 to 6 the Horde's, 7 to 9 the Alliance's: whole, damaged, destroyed
    handler->PSendSysMessage(
        "PVPTEST war: {} defender {} left {} s; bots {}:{} dead {}:{} ranked {}:{} engines {}:{} of {}:{}; workshops "
        "ne nw se sw {}lines {}towers {};{}; lines{}",
        war->IsWarTime() ? "runs" : "over", NameOf(war->GetDefenderTeam()), war->GetTimer() / IN_MILLISECONDS,
        war->GetPlayersInWarSet(TEAM_ALLIANCE).size(), war->GetPlayersInWarSet(TEAM_HORDE).size(), dead[TEAM_ALLIANCE],
        dead[TEAM_HORDE], ranked[TEAM_ALLIANCE], ranked[TEAM_HORDE], sign(VehNumWorldState[TEAM_ALLIANCE]),
        sign(VehNumWorldState[TEAM_HORDE]), sign(MaxVehNumWorldState[TEAM_ALLIANCE]),
        sign(MaxVehNumWorldState[TEAM_HORDE]), workshops, buildings(Wintergrasp::LINE_OBJECTS),
        buildings(Wintergrasp::TOWER_OBJECTS), WhereTheyAre(*war), LinesOf(*war));
    if (std::string const engines = EnginesOf(*war) + LeftEnginesOf(*war); !engines.empty())
        handler->PSendSysMessage("PVPTEST engines:{}", engines);

    return true;
}

bool WarTest::HandleStopCommand(ChatHandler* handler, char const* /*args*/)
{
    Battlefield* const war = War();
    if (!war || !war->IsWarTime())
        return CommandFail(handler, "No war runs");

    war->EndBattle(true);
    handler->SendSysMessage("PVPTEST war: stopped");
    return true;
}
