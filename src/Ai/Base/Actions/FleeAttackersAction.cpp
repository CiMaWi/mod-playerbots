/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FleeAttackersAction.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AiObjectContext.h"
#include "Event.h"
#include "EventLog.h"
#include "FleeConfig.h"
#include "FleeEntries.h"
#include "FleeWay.h"
#include "FlightTools.h"
#include "HinderPress.h"
#include "HinderRules.h"
#include "ItemUsable.h"
#include "Log.h"
#include "Map.h"
#include "MapCollisionData.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PvpFlag.h"
#include "PvpThreat.h"
#include "PvpValues.h"
#include "Steering.h"
#include "StringFormat.h"
#include "Timer.h"
#include "TravelWalkTypes.h"
#include "WorldLog.h"
#include "WorldPvp.h"

namespace
{
// The entries' life without another check of the AI, the layer's most. A check of a bot that runs comes about every
// second, one after a hold much later (awareness found most of its flights' checks more than 2 s apart), and the
// entries follow the attackers meanwhile
constexpr uint32 ENTRIES_LAPSE_MS = SteeringRules::LAPSE_CAP_MS;

// Rooted, out of control or much slowed: such an attacker can be passed close by
constexpr float SLOWED_RATE = 0.8f;

bool Held(Unit const* unit)
{
    return unit->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT) || unit->GetSpeedRate(MOVE_RUN) < SLOWED_RATE;
}
}  // namespace

bool FleeAttackersAction::Due(PlayerbotAI* botAI, FleeRules::Flight const& flight, bool wants)
{
    return FleeRules::Due(flight, wants, botAI->GetBot()->GetCombatManager().HasPvPCombat());
}

bool FleeAttackersAction::isUseful() { return bot->IsAlive(); }

bool FleeAttackersAction::Execute(Event /*event*/)
{
    FleeRules::Flight& flight = context->GetValue<FleeRules::Flight&>("flee flight")->Get();
    uint32 const nowMs = getMSTime();
    // A flight does not follow the bot to another map (a teleport): it is dropped
    if (flight.active && flight.mapId != bot->GetMapId())
    {
        flight = FleeRules::Flight();
        Steering::Clear(botAI, Steering::Source::PvpFlight);
    }

    std::vector<Unit*> const pursuers = Pursuers();
    uint32 const foes = pursuers.size();
    float const nearestYards = foes ? bot->GetExactDist2d(pursuers.front()) : 0.0f;
    FleeRules::Limits const limits{static_cast<float>(sPlayerbotAIConfig.Flee.EscapeYards),
                                   sPlayerbotAIConfig.Flee.CorneredSeconds * IN_MILLISECONDS,
                                   sPlayerbotAIConfig.Flee.BoundSeconds * IN_MILLISECONDS};
    if (!flight.active)
    {
        if (!FleeRules::Begins(flight, foes, nearestYards, limits))
            return false;
        FleeRules::Begin(flight, nearestYards, nowMs);
        ItemUse::MarkUsableDirty(botAI);  // item use WI16: the next fight offer sees the flight (speed, protection)
        flight.mapId = bot->GetMapId();
        flight.startX = bot->GetPositionX();
        flight.startY = bot->GetPositionY();
        flight.stayX = flight.startX;
        flight.stayY = flight.startY;
        LOG_DEBUG("playerbots", "[Flee] {} begins at ({:.1f}, {:.1f}, {:.1f}): {} foes, the nearest {:.1f} yd off",
                  bot->GetName(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), foes, nearestYards);
    }

    bool const canMove = IsMovingAllowed();
    SteeringRules::Report const* const step = Steering::FleesPlayers(botAI) ? Steering::Read(botAI) : nullptr;
    bool const noWay = step && FleeRules::NowhereToGo(step->state);
    bool const staysPut = FleeRules::StaysPut(flight, bot->GetPositionX(), bot->GetPositionY(), canMove, nowMs, limits);
    FleeRules::Outcome outcome = FleeRules::Judge(flight, foes, nearestYards, canMove, noWay, nowMs, limits);
    if (outcome == FleeRules::Outcome::None && staysPut)
        outcome = FleeRules::Outcome::Cornered;
    if (outcome != FleeRules::Outcome::None)
    {
        End(flight, outcome, foes, nearestYards, nowMs);
        return false;
    }
    PressFlightTool(flight, pursuers, nowMs);
    // The tool first: a bot that stands turns to its pursuer for it, and the entries would send it off meanwhile. One
    // that hid would show itself again by it
    if (!bot->HasStealthAura() && HinderPursuer(flight, pursuers, nearestYards, nowMs))
        return true;
    return Run(flight, pursuers, canMove, nowMs);
}

std::vector<Unit*> FleeAttackersAction::Pursuers() const
{
    std::vector<Unit*> pursuers;
    // The PvP combat references hold whoever attacks the bot or it attacked. (getAttackers() holds only the units
    // whose melee victim the bot is: no caster.) The references outlive a vanish: a hidden attacker does not count
    for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* other = ref ? ref->GetOther(bot) : nullptr;
        if (!other || other->IsTotem())
            continue;
        // A pet stands for its owner: it is as fast as the bot and cannot be shaken, but it turns back when he falls
        // behind, and the way out leads away from him
        if (Player* const owner = other->GetCharmerOrOwnerPlayerOrPlayerItself();
            owner && owner->IsInWorld() && owner->GetMap() == bot->GetMap() && owner->IsAlive())
            other = owner;
        if (other->IsInWorld() && other->GetMapId() == bot->GetMapId() && other->IsAlive() &&
            !IsHiddenEnemyPlayer(bot, other) && std::find(pursuers.begin(), pursuers.end(), other) == pursuers.end())
            pursuers.push_back(other);
    }
    std::sort(pursuers.begin(), pursuers.end(),
              [this](Unit const* a, Unit const* b) { return bot->GetExactDist2dSq(a) < bot->GetExactDist2dSq(b); });
    return pursuers;
}

void FleeAttackersAction::PressFlightTool(FleeRules::Flight const& flight, std::vector<Unit*> const& pursuers,
                                          uint32 nowMs)
{
    auto const note = [&](FlightTools::Pressed const& pressed)
    {
        if (!pressed.spellId || !WorldLog::Active())
            return;
        WorldLogFormat::Alternatives alternatives{WorldLogFormat::Alternative{"health", bot->GetHealthPct()}};
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, pressed.choice, pressed.reason,
                           static_cast<float>(nowMs - flight.startMs), alternatives, pressed.spellId);
    };
    Unit* const nearest = pursuers.empty() ? nullptr : pursuers.front();
    note(FlightTools::Guard(botAI));
    if (WorldPvp::Enabled())
        note(FlightTools::Away(botAI, nearest));
}

bool FleeAttackersAction::HinderPursuer(FleeRules::Flight& flight, std::vector<Unit*> const& pursuers,
                                        float nearestYards, uint32 nowMs)
{
    uint32 const sinceMs = nowMs - flight.startMs;
    bool const over = !flight.hinderNoted && sinceMs >= HinderRules::PRESS_MS;
    bool const asks = HinderRules::Asks(sinceMs, flight.hinders, nowMs - flight.hinderMs, nearestYards);
    if (!over && !asks)
        return false;

    auto const note = [&](char const* choice, char const* reason, Player const* foe)
    {
        flight.hinderNoted = true;
        if (!WorldLog::Active())
            return;
        WorldLogFormat::Alternatives alternatives;
        if (foe)
        {
            alternatives.Add({"class", static_cast<float>(foe->getClass())});
            alternatives.Add({"levels", static_cast<float>(foe->GetLevel()) - static_cast<float>(bot->GetLevel())});
        }
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, choice, reason, static_cast<float>(sinceMs),
                           alternatives, foe ? foe->GetGUID().GetCounter() : 0);
    };

    // The nearest first; one who is held already needs no tool, and nobody presses one at a player he does not see
    std::vector<Player*> foes;
    bool held = false;
    for (Unit* const other : pursuers)
    {
        Player* const foe = other->ToPlayer();
        if (!foe || !bot->CanSeeOrDetect(foe))
            continue;
        if (foe->HasUnitState(UNIT_STATE_CONTROLLED))
            held = true;
        else
            foes.push_back(foe);
    }
    std::sort(foes.begin(), foes.end(),
              [this](Player const* a, Player const* b) { return bot->GetExactDistSq(a) < bot->GetExactDistSq(b); });

    ObjectGuid const selected = bot->GetTarget();
    for (Player* const foe : foes)
    {
        HinderRules::Hold hold;
        // In the first moment it waits for a turn towards the pursuer; later on it takes another tool or runs on
        switch (Hinder::PressAt(botAI, foe, asks, sinceMs < HinderRules::PRESS_MS, hold))
        {
            case Hinder::Press::Pressed:
                // A cast keeps its target selected where nothing was, and whoever has a player selected counts as his
                // attacker (Threatens): the bot would seem to fight on until its flight is over
                bot->SetSelection(selected);
                ++flight.hinders;
                flight.hinderMs = nowMs;
                note("hinder", HinderRules::Word(hold), foe);
                WorldPvp::NoteAnswered(botAI);
                WorldPvp::NoteHeldOff(botAI, nowMs);
                return true;
            case Hinder::Press::Turns:
                return true;
            case Hinder::Press::NotReady:
                flight.hinderKnown = true;
                break;
            case Hinder::Press::None:
                break;
        }
    }
    if (over)
        note("none",
             flight.hinderKnown     ? "late"
             : foes.empty() && held ? "held"
                                    : "no_tool",
             foes.empty() ? nullptr : foes.front());
    return false;
}

void FleeAttackersAction::End(FleeRules::Flight& flight, FleeRules::Outcome outcome, uint32 foes, float nearestYards,
                              uint32 nowMs)
{
    float const yards = bot->GetExactDist2d(flight.startX, flight.startY);
    LOG_DEBUG("playerbots",
              "[Flee] {} at ({:.1f}, {:.1f}, {:.1f}) ends {} after {:.1f} s: {:.1f} yd from its start, {} foes, the "
              "nearest {:.1f} yd off",
              bot->GetName(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), FleeRules::Word(outcome),
              (nowMs - flight.startMs) / 1000.0f, yards, foes, nearestYards);
    // The row's id: the nearest attacker's yards at the end (at least 1), 0 when none is left
    if (WorldLog::Active())
        EventLog::Emit(bot, EventLog::EventType::Flee, FleeRules::Word(outcome),
                       foes ? std::max<uint32>(1, static_cast<uint32>(std::lround(nearestYards))) : 0,
                       static_cast<int64>(std::lround(yards)));
    FleeRules::End(flight, outcome);
    Steering::Clear(botAI, Steering::Source::PvpFlight);
}

void FleeAttackersAction::WayRound(FleeRules::Foe const* foes, std::size_t count, Steering::FlightWay& way) const
{
    // Aboard a ship or a lift the bot stands on none of the map's floor
    dtNavMeshQuery const* const query = bot->GetMap()->GetMapCollisionData().GetMMapData().GetNavMeshQuery();
    if (!query || bot->GetTransport())
        return;
    dtQueryFilter floor;
    floor.setIncludeFlags(NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER);
    floor.setExcludeFlags(TravelWalk::BOT_EXCLUDE_FLAGS);
    bool const found = FleeRules::FindWay(
        *query, floor, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, foes, count, way);
    if (!sLog->ShouldLog("playerbots", LogLevel::LOG_LEVEL_DEBUG))
        return;
    LOG_DEBUG(
        "playerbots", "[Flee] {} at ({:.1f}, {:.1f}, {:.1f}) {}: {} points{}", bot->GetName(), bot->GetPositionX(),
        bot->GetPositionY(), bot->GetPositionZ(),
        !found     ? "finds no way round"
        : way.open ? "finds a way out"
                   : "finds a way to the bay's end",
        way.count,
        found ? Acore::StringFormat(", to ({:.1f}, {:.1f})", way.points[way.count - 1].x, way.points[way.count - 1].y)
              : "");
}

bool FleeAttackersAction::Run(FleeRules::Flight& flight, std::vector<Unit*> const& pursuers, bool canMove, uint32 nowMs)
{
    std::array<FleeRules::Foe, FleeRules::FOES_MAX> foes{};
    std::size_t const foeCount = std::min(pursuers.size(), foes.size());
    for (std::size_t i = 0; i < foeCount; ++i)
        foes[i] = {pursuers[i]->GetGUID().GetRawValue(),
                   {pursuers[i]->GetPositionX(), pursuers[i]->GetPositionY()},
                   Held(pursuers[i])};

    // The other enemy players it keeps away from: a bot that left its fight looks for them again
    WorldPvp::NearThreats const around = WorldPvp::LookForThreats(botAI);
    float const reachYards = WorldPvp::ThreatReachYards(around.threat);
    std::array<FleeRules::Threat, FleeRules::THREATS_MAX> threats{};
    std::size_t threatCount = 0;
    for (std::size_t i = 0; i < around.count && threatCount < threats.size(); ++i)
        if (std::find(pursuers.begin(), pursuers.end(), around.each[i].player) == pursuers.end())
            threats[threatCount++] = {around.each[i].player->GetGUID().GetRawValue(), reachYards};

    SteeringRules::Point const at{bot->GetPositionX(), bot->GetPositionY()};
    // A way round under way is run to its end (Steering::SetFlightWay); else the bot looks for its way anew
    if (!flight.way || (!Steering::RunsFlightWay(botAI) && nowMs - flight.lookMs >= FleeRules::LOOK_AGAIN_MS))
    {
        PerfMonitorScope const scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Flee attackers")
                                                              : nullptr);
        flight.lookMs = nowMs;
        FleeRules::Look const look = FleeRules::LookOut(
            {at.x, at.y, bot->GetPositionZ()}, FleeRules::AwayAngle(at, bot->GetOrientation(), foes.data(), foeCount),
            flight.way, [this](FleeRules::Place const& from, float angle, float yards)
            { return Steering::FlightGroundFrom(bot, from.x, from.y, from.z, angle, yards); });
        flight.way = look.way;
        Steering::FlightWay round;
        if (canMove && !look.open && (!flight.searchMs || nowMs - *flight.searchMs >= FleeRules::SEARCH_AGAIN_MS))
        {
            flight.searchMs = nowMs;
            WayRound(foes.data(), foeCount, round);
        }
        // Without one the last one's end goes too: the bot runs the straight way again
        Steering::SetFlightWay(botAI, round);
    }
    std::array<SteeringRules::Entry, FleeRules::FLEE_ENTRIES_MAX> entries{};
    std::size_t const count =
        FleeRules::EntriesOf(at, *flight.way, foes.data(), foeCount, threats.data(), threatCount, entries);
    Steering::Set(botAI, Steering::Source::PvpFlight, entries.data(), count, ENTRIES_LAPSE_MS);
    // Its step now, not at the bot's next update: the first yards count most, and the answer is this check's
    Steering::Update(botAI, bot);
    SteeringRules::Report const* const step = Steering::Read(botAI);
    // Not free to move (rooted, stunned, feared) or nowhere to go (blocked all round; a lift's deck, where the layer
    // orders nothing): the bot may fight back where it stands. The entries stay, so it runs at the layer's first step
    // that finds a way
    if (!canMove || !step || step->state == SteeringRules::State::CannotMove || FleeRules::NowhereToGo(step->state))
        return false;

    // It runs: it attacks nobody meanwhile (a bot that could not move may have fought back)
    if (bot->GetVictim())
        bot->AttackStop();
    context->GetValue<Unit*>("current target")->Set(nullptr);
    return true;
}
